/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_eth_security_handler.c
 * @brief Deferred EAPOL dispatch and link event handler for wpa_supplicant
 *
 * This file handles the deferred dispatch of EAPOL frames (from the security
 * layer's EtherType handler) into the eloop task context, where EAP and MKA
 * can safely process them. It also handles link up/down events to auto-start
 * and auto-stop security protocols.
 *
 * Renamed from esp_eth_security.c to avoid name collision with the new
 * esp_eth_security.c in the esp_eth component.
 */

#include "sdkconfig.h"
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#if CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE

#include "utils/includes.h"
#include "utils/common.h"
#include "utils/eloop.h"
#include "esp_private/esp_supplicant_eloop.h"
#include "utils/wpa_debug.h"

#include "esp_event.h"
#include "esp_eth_driver.h"
#include "esp_eth_security.h"
#include "esp_private/esp_eth_security_internal.h"
#include "esp_private/esp_eth_security_handler.h"

#if CONFIG_ETH_802_1X_ENABLE
#include "esp_private/esp_eth_eap_client.h"
extern esp_err_t eth_eap_rx_handler(esp_eth_handle_t eth_handle, const uint8_t *buffer, uint32_t length);
#endif

#if CONFIG_ETH_MACSEC_MKA_ENABLE
#include "esp_private/esp_eth_mka.h"
#include "esp_eth_mka_i.h"
#endif

#define ETH_SECURITY_EAPOL_QUEUE_DEPTH 8

typedef struct {
    uint8_t *frame;
    uint32_t len;
    uint32_t link_generation;
} eth_security_eapol_slot_t;

typedef struct eth_security_handler_ctx {
    esp_eth_security_ctx_t *security_ctx;
    esp_eth_handle_t eth_handle;
    atomic_bool initialized;
    atomic_uint link_callbacks_running;
    atomic_uint link_generation;
    atomic_bool link_state_up;
    /* A physical DOWN is a mandatory security-generation boundary. Keep it
     * sticky until the current reconciler has actually stopped EAP/MKA so a
     * rapid DOWN->UP cannot coalesce away the teardown. */
    atomic_bool link_reset_pending;
    bool eapol_cb_registered;
    bool accepting_eapol;
    bool quiesced;
    bool eapol_drain_scheduled;
    atomic_bool eapol_drain_running;
    atomic_uint eapol_drops;
    SemaphoreHandle_t eapol_lock;
    eth_security_eapol_slot_t eapol_queue[ETH_SECURITY_EAPOL_QUEUE_DEPTH];
    size_t eapol_head;
    size_t eapol_tail;
    size_t eapol_count;
    esp_event_handler_instance_t connected_evt;
    esp_event_handler_instance_t disconnected_evt;
    esp_event_handler_instance_t stop_evt;

#if CONFIG_ETH_802_1X_ENABLE
    bool eap_enabled;
    bool eap_auto_start;
#endif

#if CONFIG_ETH_MACSEC_MKA_ENABLE
    bool mka_enabled;
#endif
    struct eth_security_handler_ctx *next;
} eth_security_handler_ctx_t;

static eth_security_handler_ctx_t *s_handler_ctx_list;
static _Atomic(void *) s_handler_lock = NULL;
static atomic_flag s_handler_lock_init = ATOMIC_FLAG_INIT;

static esp_err_t handler_ensure_lock(void)
{
    if (atomic_load(&s_handler_lock)) {
        return ESP_OK;
    }

    while (atomic_flag_test_and_set_explicit(&s_handler_lock_init, memory_order_acquire)) {
        os_sleep(0, 1000);
    }
    if (!atomic_load(&s_handler_lock)) {
        void *lock = os_mutex_create();
        if (!lock) {
            atomic_flag_clear_explicit(&s_handler_lock_init, memory_order_release);
            return ESP_ERR_NO_MEM;
        }
        atomic_store(&s_handler_lock, lock);
    }
    atomic_flag_clear_explicit(&s_handler_lock_init, memory_order_release);
    return ESP_OK;
}

static void handler_lock(void)
{
    os_mutex_lock(atomic_load(&s_handler_lock));
}

static void handler_unlock(void)
{
    os_mutex_unlock(atomic_load(&s_handler_lock));
}

static eth_security_handler_ctx_t *handler_find_locked(esp_eth_security_ctx_t *security_ctx)
{
    for (eth_security_handler_ctx_t *ctx = s_handler_ctx_list; ctx; ctx = ctx->next) {
        if (ctx->security_ctx == security_ctx) {
            return ctx;
        }
    }
    return NULL;
}

static bool eth_security_eapol_take(eth_security_handler_ctx_t *ctx,
                                    eth_security_eapol_slot_t *slot,
                                    bool clear_scheduled_when_empty)
{
    bool have = false;
    xSemaphoreTake(ctx->eapol_lock, portMAX_DELAY);
    if (ctx->eapol_count != 0) {
        *slot = ctx->eapol_queue[ctx->eapol_head];
        ctx->eapol_queue[ctx->eapol_head] = (eth_security_eapol_slot_t) {
            0
        };
        ctx->eapol_head = (ctx->eapol_head + 1) % ETH_SECURITY_EAPOL_QUEUE_DEPTH;
        ctx->eapol_count--;
        have = true;
    } else if (clear_scheduled_when_empty) {
        /* Clearing this flag under the same lock as the empty check closes the
         * enqueue-vs-drain race: a later enqueue either gets consumed by the
         * current drain or observes false and schedules the next one. */
        ctx->eapol_drain_scheduled = false;
    }
    xSemaphoreGive(ctx->eapol_lock);
    return have;
}

static void eth_security_release_slot(eth_security_handler_ctx_t *ctx,
                                      eth_security_eapol_slot_t *slot)
{
    if (slot->frame) {
        esp_eth_security_release_rx_buffer(ctx->security_ctx, slot->frame);
        slot->frame = NULL;
    }
}

static void eth_security_drop_queued_eapol(eth_security_handler_ctx_t *ctx)
{
    eth_security_eapol_slot_t slot;
    while (eth_security_eapol_take(ctx, &slot, true)) {
        atomic_fetch_add(&ctx->eapol_drops, 1);
        eth_security_release_slot(ctx, &slot);
    }
}

static void eth_security_eapol_drain(void *eloop_ctx, void *user_ctx)
{
    eth_security_handler_ctx_t *ctx = (eth_security_handler_ctx_t *)eloop_ctx;
    if (!ctx) {
        return;
    }

    atomic_store(&ctx->eapol_drain_running, true);
    for (;;) {
        eth_security_eapol_slot_t slot = {0};
        if (!eth_security_eapol_take(ctx, &slot, true)) {
            break;
        }

        uint32_t current_generation = atomic_load(&ctx->link_generation);
        if (atomic_load(&ctx->initialized) &&
                slot.link_generation == current_generation &&
                slot.frame && slot.len >= 18) {
            const uint8_t *frame = slot.frame;
            uint8_t eapol_type = frame[15];
            switch (eapol_type) {
#if CONFIG_ETH_MACSEC_MKA_ENABLE
            case 0x05:
                if (ctx->mka_enabled) {
                    esp_eth_eapol_rx_handler(ctx->eth_handle, frame, slot.len, NULL);
                }
                break;
#endif
#if CONFIG_ETH_802_1X_ENABLE
            case 0x00:
            case 0x01:
            case 0x02:
                if (ctx->eap_enabled) {
                    eth_eap_rx_handler(ctx->eth_handle, frame, slot.len);
                }
                break;
#endif
            default:
                wpa_printf(MSG_DEBUG, "ETH_SEC: Unknown EAPOL type %d", eapol_type);
                break;
            }
        } else if (slot.frame && slot.link_generation != current_generation) {
            atomic_fetch_add(&ctx->eapol_drops, 1);
            wpa_printf(MSG_DEBUG,
                       "ETH_SEC: dropping EAPOL from stale link generation %u (current %u)",
                       slot.link_generation, current_generation);
        }
        eth_security_release_slot(ctx, &slot);
    }
    atomic_store(&ctx->eapol_drain_running, false);
    (void)user_ctx;
}

static esp_err_t eth_security_eapol_rx(uint8_t *frame, uint32_t len, void *priv)
{
    eth_security_handler_ctx_t *ctx = (eth_security_handler_ctx_t *)priv;
    if (!frame || len < 18 || !ctx || !ctx->eapol_lock) {
        return ESP_ERR_INVALID_ARG;
    }

    bool schedule = false;
    xSemaphoreTake(ctx->eapol_lock, portMAX_DELAY);
    if (!ctx->accepting_eapol || ctx->eapol_count == ETH_SECURITY_EAPOL_QUEUE_DEPTH) {
        xSemaphoreGive(ctx->eapol_lock);
        atomic_fetch_add(&ctx->eapol_drops, 1);
        return ESP_ERR_NO_MEM;
    }

    ctx->eapol_queue[ctx->eapol_tail] = (eth_security_eapol_slot_t) {
        .frame = frame,
        .len = len,
        .link_generation = atomic_load(&ctx->link_generation),
    };
    ctx->eapol_tail = (ctx->eapol_tail + 1) % ETH_SECURITY_EAPOL_QUEUE_DEPTH;
    ctx->eapol_count++;
    if (!ctx->eapol_drain_scheduled) {
        ctx->eapol_drain_scheduled = true;
        schedule = true;
    }
    xSemaphoreGive(ctx->eapol_lock);

    if (schedule && eloop_register_timeout(0, 0, eth_security_eapol_drain, ctx, NULL) != 0) {
        wpa_printf(MSG_ERROR, "ETH_SEC: Failed to schedule EAPOL drain; dropping bounded queue");
        eth_security_drop_queued_eapol(ctx);
    }
    return ESP_OK; /* ownership transferred once queued */
}

static bool eth_security_link_event_is_current(eth_security_handler_ctx_t *ctx,
                                               bool link_up, void *user_ctx)
{
    uint32_t generation = (uint32_t)(uintptr_t)user_ctx;
    return ctx && atomic_load(&ctx->initialized) &&
           generation == atomic_load(&ctx->link_generation) &&
           atomic_load(&ctx->link_state_up) == link_up;
}

static void eth_security_stop_protocols(eth_security_handler_ctx_t *ctx)
{
#if CONFIG_ETH_802_1X_ENABLE
    if (ctx->eap_enabled) {
        esp_err_t ret = esp_eth_eap_stop(ctx->eth_handle);
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
            wpa_printf(MSG_ERROR, "ETH_SEC: EAP link-down stop failed: %s",
                       esp_err_to_name(ret));
        }
    }
#endif

#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (ctx->mka_enabled) {
        esp_err_t ret = esp_eth_mka_stop(ctx->eth_handle);
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
            wpa_printf(MSG_ERROR, "ETH_SEC: MKA link-down stop failed: %s",
                       esp_err_to_name(ret));
        }
    }
#endif
}

static void eth_security_link_up_cb(void *eloop_ctx, void *user_ctx)
{
    eth_security_handler_ctx_t *ctx = (eth_security_handler_ctx_t *)eloop_ctx;

    if (!eth_security_link_event_is_current(ctx, true, user_ctx)) {
        return;
    }

    /* A newer UP may supersede a queued DOWN as the final physical level, but
     * it must not supersede the security teardown implied by that DOWN. */
    if (atomic_exchange(&ctx->link_reset_pending, false)) {
        wpa_printf(MSG_INFO, "ETH_SEC: Link recovered after down - retiring prior security generation");
        eth_security_stop_protocols(ctx);
    }

    wpa_printf(MSG_INFO, "ETH_SEC: Link up - starting security");

#if CONFIG_ETH_802_1X_ENABLE
    if (ctx->eap_enabled && ctx->eap_auto_start) {
        wpa_printf(MSG_INFO, "ETH_SEC: Starting EAP authentication (auto-start)");
        esp_err_t ret = esp_eth_eap_start(ctx->eth_handle);
        if (ret != ESP_OK) {
            wpa_printf(MSG_ERROR, "ETH_SEC: EAP auto-start failed: %s",
                       esp_err_to_name(ret));
        }
    }
#endif

#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (ctx->mka_enabled && esp_eth_mka_has_psk(ctx->eth_handle)) {
        wpa_printf(MSG_INFO, "ETH_SEC: Starting PSK-backed MKA");
        esp_err_t ret = esp_eth_mka_start(ctx->eth_handle);
        if (ret != ESP_OK) {
            wpa_printf(MSG_ERROR, "ETH_SEC: MKA auto-start failed: %s",
                       esp_err_to_name(ret));
        }
    }
#endif
}

static void eth_security_link_down_cb(void *eloop_ctx, void *user_ctx)
{
    eth_security_handler_ctx_t *ctx = (eth_security_handler_ctx_t *)eloop_ctx;

    if (!eth_security_link_event_is_current(ctx, false, user_ctx)) {
        return;
    }

    wpa_printf(MSG_INFO, "ETH_SEC: Link down - stopping security");
    (void)atomic_exchange(&ctx->link_reset_pending, false);
    eth_security_stop_protocols(ctx);
}

static void eth_security_schedule_link_state(eth_security_handler_ctx_t *ctx,
                                             bool link_up)
{
    /* Publish the reset requirement before the new generation. A callback for
     * an older UP may consume it early, but the later DOWN still stops again;
     * a newer UP can never miss the teardown requirement. */
    if (!link_up) {
        atomic_store(&ctx->link_reset_pending, true);
    }
    uint32_t generation = atomic_fetch_add(&ctx->link_generation, 1) + 1U;
    atomic_store(&ctx->link_state_up, link_up);
    eloop_timeout_handler callback = link_up ?
                                     eth_security_link_up_cb :
                                     eth_security_link_down_cb;
    void *token = (void *)(uintptr_t)generation;

    if (eloop_register_timeout(0, 0, callback, ctx, token) == 0) {
        return;
    }

    /* Match queued callback semantics on the allocation-failure path. Taking
     * the dispatcher gate here makes the direct reconciliation atomic with
     * already-queued link work; the generation check then rejects any stale
     * callback that runs after this transition. */
    wpa_printf(MSG_ERROR,
               "ETH_SEC: cannot queue link-%s transition; applying synchronously",
               link_up ? "up" : "down");
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    callback(ctx, token);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
}

static void eth_security_event_handler(void *arg, esp_event_base_t base,
                                       int32_t event_id, void *data)
{
    eth_security_handler_ctx_t *ctx = (eth_security_handler_ctx_t *)arg;
    if (!ctx) {
        return;
    }

    atomic_fetch_add(&ctx->link_callbacks_running, 1);
    if (!atomic_load(&ctx->initialized) || !data) {
        atomic_fetch_sub(&ctx->link_callbacks_running, 1);
        return;
    }

    esp_eth_handle_t *eth_handle = (esp_eth_handle_t *)data;
    if (*eth_handle != ctx->eth_handle) {
        atomic_fetch_sub(&ctx->link_callbacks_running, 1);
        return;
    }

    switch (event_id) {
    case ETHERNET_EVENT_CONNECTED:
        eth_security_schedule_link_state(ctx, true);
        break;
    case ETHERNET_EVENT_DISCONNECTED:
    case ETHERNET_EVENT_STOP:
        eth_security_schedule_link_state(ctx, false);
        break;
    default:
        break;
    }
    atomic_fetch_sub(&ctx->link_callbacks_running, 1);
    (void)base;
}

static esp_err_t eth_security_unregister_event(esp_event_handler_instance_t *instance,
                                               int32_t event_id)
{
    if (!*instance) {
        return ESP_OK;
    }

    esp_err_t ret = esp_event_handler_instance_unregister(ETH_EVENT, event_id,
                                                          *instance);
    if (ret == ESP_OK || ret == ESP_ERR_NOT_FOUND) {
        *instance = NULL;
        return ESP_OK;
    }
    return ret;
}

esp_err_t esp_eth_security_handler_init(esp_eth_security_ctx_t *security_ctx,
                                        bool enable_eap, bool eap_auto_start,
                                        bool enable_mka)
{
    bool event_cleanup_failed = false;

    if (!security_ctx) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_eth_handle_t eth_handle = esp_eth_security_get_eth_handle(security_ctx);
    if (!eth_handle) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t lock_ret = handler_ensure_lock();
    if (lock_ret != ESP_OK) {
        return lock_ret;
    }

    handler_lock();
    eth_security_handler_ctx_t *existing = handler_find_locked(security_ctx);
    if (existing) {
#if CONFIG_ETH_802_1X_ENABLE
        existing->eap_enabled = existing->eap_enabled || enable_eap;
        if (enable_eap) {
            existing->eap_auto_start = eap_auto_start;
        }
#endif
#if CONFIG_ETH_MACSEC_MKA_ENABLE
        existing->mka_enabled = existing->mka_enabled || enable_mka;
#endif
        handler_unlock();
        return ESP_OK;
    }

    /*
     * Keep the registry lock across construction. set_eapol_rx_cb() supports
     * only one consumer; allowing two initializers to construct concurrently
     * lets the losing initializer clear the winner's callback during rollback.
     * Initialization is rare, so serializing it is preferable to a second
     * reservation state and makes first-owner publication atomic.
     */
    eth_security_handler_ctx_t *ctx = os_zalloc(sizeof(*ctx));
    if (!ctx) {
        handler_unlock();
        return ESP_ERR_NO_MEM;
    }
    ctx->security_ctx = security_ctx;
    ctx->eth_handle = eth_handle;
    ctx->eapol_lock = xSemaphoreCreateMutex();
    if (!ctx->eapol_lock) {
        os_free(ctx);
        handler_unlock();
        return ESP_ERR_NO_MEM;
    }
    ctx->accepting_eapol = true;
    atomic_init(&ctx->initialized, false);
    atomic_init(&ctx->link_callbacks_running, 0);
    atomic_init(&ctx->link_generation, 0);
    atomic_init(&ctx->link_state_up, false);
    atomic_init(&ctx->link_reset_pending, false);
    atomic_init(&ctx->eapol_drain_running, false);
    atomic_init(&ctx->eapol_drops, 0);
#if CONFIG_ETH_802_1X_ENABLE
    ctx->eap_enabled = enable_eap;
    ctx->eap_auto_start = eap_auto_start;
#endif
#if CONFIG_ETH_MACSEC_MKA_ENABLE
    ctx->mka_enabled = enable_mka;
#endif

#if CONFIG_ESP_WIFI_ENABLED || CONFIG_ESP_HOST_WIFI_ENABLED
    /* Preserve the legacy Wi-Fi OSI bootstrap only when Wi-Fi is actually
     * part of this build. Ethernet-only uses the FreeRTOS backend in os.h. */
    extern const wifi_osi_funcs_t *wifi_funcs;
    if (wifi_funcs == NULL) {
        wifi_funcs = WIFI_OSI_FUNCS_INITIALIZER();
    }
#endif

    if (eloop_init_ethernet() < 0) {
        vSemaphoreDelete(ctx->eapol_lock);
        os_free(ctx);
        handler_unlock();
        return ESP_FAIL;
    }

    if (esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                                            eth_security_event_handler, ctx,
                                            &ctx->connected_evt) != ESP_OK) {
        goto err_eloop;
    }
    if (esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                                            eth_security_event_handler, ctx,
                                            &ctx->disconnected_evt) != ESP_OK) {
        goto err_unregister_events;
    }
    if (esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_STOP,
                                            eth_security_event_handler, ctx,
                                            &ctx->stop_evt) != ESP_OK) {
        goto err_unregister_events;
    }

    if (esp_eth_security_set_eapol_rx_cb(security_ctx, eth_security_eapol_rx, ctx) != ESP_OK) {
        goto err_unregister_events;
    }

    ctx->eapol_cb_registered = true;
    atomic_store(&ctx->initialized, true);

    ctx->next = s_handler_ctx_list;
    s_handler_ctx_list = ctx;
    handler_unlock();
    return ESP_OK;

err_unregister_events:
    atomic_store(&ctx->initialized, false);
    if (eth_security_unregister_event(&ctx->stop_evt, ETHERNET_EVENT_STOP) != ESP_OK) {
        event_cleanup_failed = true;
    }
    if (eth_security_unregister_event(&ctx->disconnected_evt,
                                      ETHERNET_EVENT_DISCONNECTED) != ESP_OK) {
        event_cleanup_failed = true;
    }
    if (eth_security_unregister_event(&ctx->connected_evt,
                                      ETHERNET_EVENT_CONNECTED) != ESP_OK) {
        event_cleanup_failed = true;
    }
err_eloop:
    eloop_destroy_ethernet();
    vSemaphoreDelete(ctx->eapol_lock);
    ctx->eapol_lock = NULL;
    if (!event_cleanup_failed) {
        os_free(ctx);
    } else {
        /*
         * A same-loop queue-full failure leaves the esp_event handler
         * registered. Keep only its inert context alive rather than creating a
         * use-after-free. No owner is returned on init failure, so this
         * double-fault path can only be reclaimed by event-loop destruction.
         */
        wpa_printf(MSG_ERROR, "Ethernet security handler cleanup deferred; preserving inert context");
    }
    handler_unlock();
    return ESP_FAIL;
}

static esp_err_t eth_security_handler_quiesce_ctx(eth_security_handler_ctx_t *ctx)
{
    if (!ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    if (ctx->quiesced) {
        return ESP_OK;
    }

    atomic_store(&ctx->initialized, false);
    xSemaphoreTake(ctx->eapol_lock, portMAX_DELAY);
    ctx->accepting_eapol = false;
    xSemaphoreGive(ctx->eapol_lock);

    if (ctx->eapol_cb_registered) {
        (void)esp_eth_security_set_eapol_rx_cb(ctx->security_ctx, NULL, NULL);
        ctx->eapol_cb_registered = false;
    }

    /*
     * esp_event defers self-unregistration through its queue. If this function
     * is called from a default-loop callback and that queue is full, the
     * unregister fails and the handler remains registered. Keep ctx alive and
     * the instance handle intact so teardown can be retried after the callback
     * returns instead of freeing memory still reachable by esp_event.
     */
    esp_err_t ret = eth_security_unregister_event(&ctx->connected_evt,
                                                  ETHERNET_EVENT_CONNECTED);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = eth_security_unregister_event(&ctx->disconnected_evt,
                                        ETHERNET_EVENT_DISCONNECTED);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = eth_security_unregister_event(&ctx->stop_evt, ETHERNET_EVENT_STOP);
    if (ret != ESP_OK) {
        return ret;
    }

    while (atomic_load(&ctx->link_callbacks_running) != 0) {
        vTaskDelay(1);
    }

    eloop_cancel_timeout(eth_security_link_up_cb, ctx, ELOOP_ALL_CTX);
    eloop_cancel_timeout(eth_security_link_down_cb, ctx, ELOOP_ALL_CTX);
    eloop_cancel_timeout(eth_security_eapol_drain, ctx, NULL);

    while (atomic_load(&ctx->eapol_drain_running)) {
        vTaskDelay(1);
    }
    eth_security_drop_queued_eapol(ctx);
    ctx->quiesced = true;
    return ESP_OK;
}

esp_err_t esp_eth_security_handler_quiesce(esp_eth_security_ctx_t *security_ctx)
{
    if (!atomic_load(&s_handler_lock) || !security_ctx) {
        return ESP_ERR_INVALID_STATE;
    }

    handler_lock();
    eth_security_handler_ctx_t *ctx = handler_find_locked(security_ctx);
    if (!ctx) {
        handler_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    /* Keep the registry lock held while quiescing so deinit cannot unlink and
     * free this context after lookup but before the drain completes. */
    esp_err_t ret = eth_security_handler_quiesce_ctx(ctx);
    handler_unlock();
    return ret;
}

static void eth_security_handler_free(eth_security_handler_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }

    /* eloop_cancel_timeout() removes queued work but cannot join a callback
     * already dequeued for dispatch. Unified session teardown already fences
     * the dispatcher before reaching here; direct/private handler teardown
     * needs the same guarantee before freeing ctx. Do not hold the dispatch
     * gate across eloop_destroy_ethernet(), since last-user destroy joins the
     * Ethernet fallback task and could otherwise wait on the current owner. */
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        eloop_dispatch_release();
    }

    eloop_destroy_ethernet();
    vSemaphoreDelete(ctx->eapol_lock);
    os_free(ctx);
}

esp_err_t esp_eth_security_handler_deinit(esp_eth_security_ctx_t *security_ctx)
{
    if (!atomic_load(&s_handler_lock) || !security_ctx) {
        return ESP_ERR_INVALID_STATE;
    }

    handler_lock();
    eth_security_handler_ctx_t **link = &s_handler_ctx_list;
    while (*link && (*link)->security_ctx != security_ctx) {
        link = &(*link)->next;
    }
    if (!*link) {
        handler_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    eth_security_handler_ctx_t *ctx = *link;
    esp_err_t ret = eth_security_handler_quiesce_ctx(ctx);
    if (ret != ESP_OK) {
        handler_unlock();
        return ret;
    }

    *link = ctx->next;
    handler_unlock();

    eth_security_handler_free(ctx);
    return ESP_OK;
}

bool esp_eth_security_handler_is_active(esp_eth_security_ctx_t *security_ctx)
{
    if (!atomic_load(&s_handler_lock) || !security_ctx) {
        return false;
    }
    handler_lock();
    eth_security_handler_ctx_t *ctx = handler_find_locked(security_ctx);
    bool active = ctx && atomic_load(&ctx->initialized);
    handler_unlock();
    return active;
}

void esp_eth_security_protocol_dispatch_acquire(void)
{
    eloop_dispatch_acquire();
}

void esp_eth_security_protocol_dispatch_release(void)
{
    eloop_dispatch_release();
}

#endif /* CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE */
