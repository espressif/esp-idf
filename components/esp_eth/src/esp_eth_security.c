/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_eth_security.c
 * @brief Internal Ethernet security datapath and readiness gate
 *
 * This is the esp_eth-side implementation object owned by the public
 * esp_eth_security_session_t. It supplies sublayer RX/TX hooks, the dedicated
 * EAPOL transport endpoint, controlled-port/SecY policy and derived readiness.
 *
 * Applications do not create this object directly. The physical Ethernet
 * driver remains security-agnostic.
 */

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_eth_driver.h"
#include "esp_eth_security.h"
#include "esp_private/esp_eth_security_internal.h"
#if CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER
#include "esp_private/esp_eth_sublayer_iodriver.h"
#include "sublayer/esp_eth_sublayer_core.h"
#endif

#if CONFIG_ETH_MACSEC_ENABLE
#include "esp_private/esp_eth_macsec_internal.h"
#endif

#if CONFIG_ETH_MACSEC_ENABLE && !CONFIG_ETH_SUBLAYER_TRANSMIT_MUTEX
/* The MACsec TX hook reuses per-context scratch buffers and relies on the
 * sublayer transmit mutex to serialize the hook and the driver transmit.
 * ETH_802_1X_ENABLE and ETH_MACSEC_MKA_ENABLE select it. */
#error "Ethernet MACsec security requires CONFIG_ETH_SUBLAYER_TRANSMIT_MUTEX"
#endif

static const char *TAG = "esp_eth_security";

/* Ethernet frame constants */
#define ETH_TYPE_OFFSET     12
#define EAPOL_HEADER_LEN    4
#define MACSEC_HEADROOM_SHIFT 32
#define SECURITY_GATE_RETRY_US 1000

ESP_EVENT_DEFINE_BASE(ETH_SECURITY_EVENT);
ESP_EVENT_DEFINE_BASE(ETH_SECURITY_GATE_EVENT);

static _Atomic uint32_t s_next_gate_event_id = 1;

#if CONFIG_ETH_MACSEC_TEST_ENABLE
static atomic_bool s_test_pause_ready_commit;
static atomic_bool s_test_ready_commit_entered;
#endif

static esp_err_t security_alloc_gate_event_ids(int32_t *ready_id, int32_t *unready_id)
{
    if (!ready_id || !unready_id) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t current = atomic_load(&s_next_gate_event_id);
    for (;;) {
        if (current > (uint32_t)INT32_MAX - 1U) {
            return ESP_ERR_NO_MEM;
        }
        uint32_t next = current + 2U;
        if (atomic_compare_exchange_weak(&s_next_gate_event_id, &current, next)) {
            *ready_id = (int32_t)current;
            *unready_id = (int32_t)(current + 1U);
            return ESP_OK;
        }
    }
}

/**
 * @brief Internal security context
 */
struct esp_eth_security_ctx_s {
    esp_eth_handle_t eth_handle;
    uint64_t session_id;
    _Atomic esp_eth_port_auth_state_t port_auth_state;
    bool enable_eap;
    bool enable_mka;
    _Atomic bool link_up;
    _Atomic bool physical_stopped;
    _Atomic bool eap_authorized;
    _Atomic bool controlled_port_enabled;
    _Atomic bool secy_operational;
    _Atomic bool protect_frames;
    _Atomic bool encrypt;
    _Atomic esp_eth_macsec_validate_t validate_frames;
    _Atomic bool ready;
    _Atomic esp_err_t last_reason;
    _Atomic bool gate_ready_delivered;
    /* gate_lock serializes link/auth/CP/SecY mutation with READY publication. */
    uint32_t link_generation;
    uint32_t auth_link_generation;
    bool auth_link_generation_valid;
    esp_timer_handle_t gate_retry_timer;
    SemaphoreHandle_t public_event_lock;
    bool public_event_pending;
    esp_eth_security_event_t public_event_id;
    esp_eth_security_event_data_t public_event_data;
    _Atomic bool shutting_down;
    _Atomic bool event_quiesced;
    _Atomic uint32_t event_callbacks_running;
    _Atomic uint32_t lifecycle_callbacks_running;
    _Atomic uint32_t eapol_callbacks_running;
    SemaphoreHandle_t gate_lock;
    SemaphoreHandle_t control_lock;
    int32_t gate_ready_event_id;
    int32_t gate_unready_event_id;
    void *macsec_ctx;
    esp_eth_security_eapol_rx_cb_t eapol_rx_cb;
    void *eapol_rx_priv;
#if CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER
    esp_eth_iodriver_io_fns_t eapol_io;
    bool eapol_io_valid;
#endif
#if CONFIG_ETH_MACSEC_ENABLE
    /* TX hook scratch; serialized by the sublayer transmit mutex. */
    uint8_t *tx_plain_scratch;
    size_t tx_plain_capacity;
    uint8_t *tx_cipher_scratch;
    size_t tx_cipher_capacity;
#endif

    esp_event_handler_instance_t start_evt;
    esp_event_handler_instance_t connected_evt;
    esp_event_handler_instance_t disconnected_evt;
    esp_event_handler_instance_t stop_evt;
    bool events_registered;
};

static bool security_event_matches_interface(esp_eth_security_ctx_t *ctx, void *event_data)
{
    return event_data != NULL && *(esp_eth_handle_t *)event_data == ctx->eth_handle;
}

static bool security_event_enter(esp_eth_security_ctx_t *ctx, void *event_data)
{
    atomic_fetch_add(&ctx->event_callbacks_running, 1);
    if (atomic_load(&ctx->shutting_down) ||
        atomic_load(&ctx->event_quiesced) ||
        !security_event_matches_interface(ctx, event_data)) {
        atomic_fetch_sub(&ctx->event_callbacks_running, 1);
        return false;
    }
    return true;
}

static void security_event_leave(esp_eth_security_ctx_t *ctx)
{
    atomic_fetch_sub(&ctx->event_callbacks_running, 1);
}

/* START/STOP observers intentionally remain registered after control-event
 * quiesce so the owning session can prove the physical STOP boundary. They
 * therefore need a separate lifetime fence that ignores event_quiesced but
 * still joins teardown and rejects callbacks after shutdown begins. */
static bool security_lifecycle_event_enter(esp_eth_security_ctx_t *ctx, void *event_data)
{
    atomic_fetch_add(&ctx->lifecycle_callbacks_running, 1);
    if (atomic_load(&ctx->shutting_down) ||
        !security_event_matches_interface(ctx, event_data)) {
        atomic_fetch_sub(&ctx->lifecycle_callbacks_running, 1);
        return false;
    }
    return true;
}

static void security_lifecycle_event_leave(esp_eth_security_ctx_t *ctx)
{
    atomic_fetch_sub(&ctx->lifecycle_callbacks_running, 1);
}

static void security_schedule_retry(esp_eth_security_ctx_t *ctx);

static void security_try_deliver_public_event_locked(esp_eth_security_ctx_t *ctx)
{
    if (!ctx->public_event_pending || atomic_load(&ctx->shutting_down)) {
        return;
    }

    esp_err_t ret = esp_event_post(ETH_SECURITY_EVENT, ctx->public_event_id,
                                   &ctx->public_event_data,
                                   sizeof(ctx->public_event_data), 0);
    if (ret == ESP_OK) {
        ctx->public_event_pending = false;
        return;
    }

    ESP_LOGW(TAG, "security event %d deferred: %s",
             ctx->public_event_id, esp_err_to_name(ret));
    security_schedule_retry(ctx);
}

static void security_post_public_event(esp_eth_security_ctx_t *ctx,
                                       esp_eth_security_event_t event_id,
                                       esp_err_t reason)
{
    if (!ctx->public_event_lock || atomic_load(&ctx->shutting_down)) {
        return;
    }

    if (reason != ESP_OK) {
        atomic_store(&ctx->last_reason, reason);
    } else if (event_id == ESP_ETH_SECURITY_EVENT_READY) {
        atomic_store(&ctx->last_reason, ESP_OK);
    }

    xSemaphoreTake(ctx->public_event_lock, portMAX_DELAY);
    ctx->public_event_id = event_id;
    ctx->public_event_data = (esp_eth_security_event_data_t) {
        .eth_handle = ctx->eth_handle,
        .session_id = ctx->session_id,
        .port_auth_state = atomic_load(&ctx->port_auth_state),
        .ready = atomic_load(&ctx->ready),
        .reason = reason,
    };
    ctx->public_event_pending = true;
    security_try_deliver_public_event_locked(ctx);
    xSemaphoreGive(ctx->public_event_lock);
}

static void security_schedule_retry(esp_eth_security_ctx_t *ctx)
{
    if (!ctx->gate_retry_timer || atomic_load(&ctx->shutting_down)) {
        return;
    }

    esp_err_t ret = esp_timer_start_once(ctx->gate_retry_timer, SECURITY_GATE_RETRY_US);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "failed to schedule security event retry: %s", esp_err_to_name(ret));
    }
}

static void security_try_deliver_gate_locked(esp_eth_security_ctx_t *ctx)
{
    if (atomic_load(&ctx->shutting_down)) {
        return;
    }

    bool desired = atomic_load(&ctx->ready);
    if (atomic_load(&ctx->gate_ready_delivered) == desired) {
        return;
    }

    int32_t gate_event_id = desired ? ctx->gate_ready_event_id : ctx->gate_unready_event_id;
    esp_err_t ret = esp_event_post(ETH_SECURITY_GATE_EVENT, gate_event_id,
                                   &ctx->eth_handle, sizeof(ctx->eth_handle), 0);
    if (ret == ESP_OK) {
        atomic_store(&ctx->gate_ready_delivered, desired);
        return;
    }

    ESP_LOGW(TAG, "security gate event %d deferred: %s",
             gate_event_id, esp_err_to_name(ret));
    security_schedule_retry(ctx);
}

static void security_try_deliver_gate(esp_eth_security_ctx_t *ctx)
{
    if (!ctx->gate_lock) {
        return;
    }
    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    security_try_deliver_gate_locked(ctx);
    xSemaphoreGive(ctx->gate_lock);
}

static void security_try_deliver_public_event(esp_eth_security_ctx_t *ctx)
{
    if (!ctx->public_event_lock) {
        return;
    }
    xSemaphoreTake(ctx->public_event_lock, portMAX_DELAY);
    security_try_deliver_public_event_locked(ctx);
    xSemaphoreGive(ctx->public_event_lock);
}

static void security_gate_retry_cb(void *arg)
{
    esp_eth_security_ctx_t *ctx = (esp_eth_security_ctx_t *)arg;
    if (!atomic_load(&ctx->shutting_down)) {
        security_try_deliver_gate(ctx);
        security_try_deliver_public_event(ctx);
    }
}

static void security_set_ready_locked(esp_eth_security_ctx_t *ctx, bool ready,
                                      esp_err_t reason)
{
    bool old_ready = atomic_exchange(&ctx->ready, ready);
    if (old_ready == ready) {
        /* A prior zero-timeout post may have been deferred. Recompute is also
         * an opportunity to retry the still-undelivered gate transition. */
        security_try_deliver_gate_locked(ctx);
        return;
    }

    /* gate_lock owns both the state snapshot and publication, so a link/CP/EAP
     * mutation cannot overtake an older READY decision. */
    security_try_deliver_gate_locked(ctx);
    security_post_public_event(ctx,
                               ready ? ESP_ETH_SECURITY_EVENT_READY : ESP_ETH_SECURITY_EVENT_UNREADY,
                               reason);
}

static void security_recompute_ready_locked(esp_eth_security_ctx_t *ctx,
                                            esp_err_t reason)
{
    bool link_up = atomic_load(&ctx->link_up);
    bool ready = false;

    if (ctx->enable_mka) {
        /* EAP-derived MKA has two independent authorization gates. A stale CP
         * callback must never make the session ready after EAP was withdrawn. */
        ready = link_up &&
                (!ctx->enable_eap || atomic_load(&ctx->eap_authorized)) &&
                atomic_load(&ctx->controlled_port_enabled) &&
                atomic_load(&ctx->secy_operational);
    } else if (ctx->enable_eap) {
        ready = link_up && atomic_load(&ctx->eap_authorized);
    } else {
        ready = link_up;
    }

#if CONFIG_ETH_MACSEC_TEST_ENABLE
    if (ready && atomic_load(&s_test_pause_ready_commit)) {
        atomic_store(&s_test_ready_commit_entered, true);
        while (atomic_load(&s_test_pause_ready_commit)) {
            vTaskDelay(1);
        }
    }
#endif
    security_set_ready_locked(ctx, ready, reason);
}

#if CONFIG_ETH_MACSEC_TEST_ENABLE
void esp_eth_security_test_pause_ready_commit(bool pause)
{
    if (pause) {
        atomic_store(&s_test_ready_commit_entered, false);
    }
    atomic_store(&s_test_pause_ready_commit, pause);
}

bool esp_eth_security_test_ready_commit_entered(void)
{
    return atomic_load(&s_test_ready_commit_entered);
}
#endif

/* -------------------------------------------------------------------------- */
/*  Internal event handlers — track physical link state                       */
/* -------------------------------------------------------------------------- */

static void security_on_started(void *arg, esp_event_base_t event_base,
                                int32_t event_id, void *event_data)
{
    esp_eth_security_ctx_t *ctx = (esp_eth_security_ctx_t *)arg;
    if (!security_lifecycle_event_enter(ctx, event_data)) {
        return;
    }
    atomic_store(&ctx->physical_stopped, false);
    security_lifecycle_event_leave(ctx);
    (void)event_base;
    (void)event_id;
}

static void security_on_connected(void *arg, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    esp_eth_security_ctx_t *ctx = (esp_eth_security_ctx_t *)arg;
    if (!security_event_enter(ctx, event_data)) {
        return;
    }

    atomic_store(&ctx->physical_stopped, false);
    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    ctx->link_generation++;
    ctx->auth_link_generation_valid = false;
    atomic_store(&ctx->link_up, true);
    if (ctx->enable_eap || ctx->enable_mka) {
        atomic_store(&ctx->eap_authorized, false);
        atomic_store(&ctx->controlled_port_enabled, false);
        atomic_store(&ctx->secy_operational, false);
        atomic_store(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
        security_recompute_ready_locked(ctx, ESP_OK);
        ESP_LOGD(TAG, "Link up: controlled port remains closed until security is ready");
    }
    xSemaphoreGive(ctx->gate_lock);
    security_event_leave(ctx);
    (void)event_base;
    (void)event_id;
}

static void security_on_stopped(void *arg, esp_event_base_t event_base,
                                int32_t event_id, void *event_data)
{
    esp_eth_security_ctx_t *ctx = (esp_eth_security_ctx_t *)arg;
    if (!security_lifecycle_event_enter(ctx, event_data)) {
        return;
    }

    bool quiesced = atomic_load(&ctx->event_quiesced);

    /* If STOP occurs outside the owning quiesce sequence, preserve the normal
     * fail-closed security semantics as well. */
    if (!quiesced && security_event_enter(ctx, event_data)) {
        xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
        ctx->link_generation++;
        ctx->auth_link_generation_valid = false;
        atomic_store(&ctx->link_up, false);
        atomic_store(&ctx->eap_authorized, false);
        atomic_store(&ctx->controlled_port_enabled, false);
        atomic_store(&ctx->secy_operational, false);
        if (ctx->enable_eap || ctx->enable_mka) {
            atomic_store(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
            security_recompute_ready_locked(ctx, ESP_ERR_INVALID_STATE);
        }
        xSemaphoreGive(ctx->gate_lock);
        security_event_leave(ctx);
    } else {
        /* Teardown may quiesce control callbacks before STOP. Keep the link
         * observation fail-closed even though no control event is published. */
        xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
        ctx->link_generation++;
        ctx->auth_link_generation_valid = false;
        atomic_store(&ctx->link_up, false);
        xSemaphoreGive(ctx->gate_lock);
    }

    /* Publish STOP only after every other callback access to ctx is complete.
     * session teardown may free ctx as soon as it observes this flag. */
    atomic_store_explicit(&ctx->physical_stopped, true, memory_order_release);
    security_lifecycle_event_leave(ctx);
    (void)event_base;
    (void)event_id;
}

static void security_on_disconnected(void *arg, esp_event_base_t event_base,
                                     int32_t event_id, void *event_data)
{
    esp_eth_security_ctx_t *ctx = (esp_eth_security_ctx_t *)arg;
    if (!security_event_enter(ctx, event_data)) {
        return;
    }

    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    ctx->link_generation++;
    ctx->auth_link_generation_valid = false;
    atomic_store(&ctx->link_up, false);
    atomic_store(&ctx->eap_authorized, false);
    atomic_store(&ctx->controlled_port_enabled, false);
    atomic_store(&ctx->secy_operational, false);

    /* Link loss and STOP are hard fail-closed session boundaries. */
    if (ctx->enable_eap || ctx->enable_mka) {
        atomic_store(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
        security_recompute_ready_locked(ctx, ESP_ERR_INVALID_STATE);
    }
    xSemaphoreGive(ctx->gate_lock);
    security_event_leave(ctx);
    (void)event_base;
    (void)event_id;
}

/* -------------------------------------------------------------------------- */
/*  Lifecycle                                                                 */
/* -------------------------------------------------------------------------- */

static esp_err_t security_unregister_event(esp_event_handler_instance_t *instance,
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

esp_err_t esp_eth_security_init(esp_eth_handle_t eth_handle,
                                const esp_eth_security_config_t *config,
                                esp_eth_security_ctx_t **out_ctx)
{
    esp_err_t ret = ESP_OK;
    bool event_cleanup_failed = false;
    ESP_RETURN_ON_FALSE(eth_handle && config && out_ctx, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");

    esp_eth_security_ctx_t *ctx = calloc(1, sizeof(esp_eth_security_ctx_t));
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_NO_MEM, TAG, "failed to allocate security context");

    ctx->eth_handle = eth_handle;
    ctx->session_id = config->session_id;
    ctx->enable_eap = config->enable_eap;
    ctx->enable_mka = config->enable_mka;
    atomic_init(&ctx->link_up, false);
    /* Session/sublayer construction is required before esp_eth_start(). */
    atomic_init(&ctx->physical_stopped, true);
    atomic_init(&ctx->eap_authorized, false);
    atomic_init(&ctx->controlled_port_enabled, false);
    atomic_init(&ctx->secy_operational, false);
    atomic_init(&ctx->protect_frames, ctx->enable_mka);
    atomic_init(&ctx->encrypt, ctx->enable_mka && !config->macsec_integrity_only);
    atomic_init(&ctx->validate_frames, ESP_ETH_MACSEC_VALIDATE_STRICT);
    atomic_init(&ctx->ready, false);
    atomic_init(&ctx->last_reason, ESP_OK);
    atomic_init(&ctx->gate_ready_delivered, false);
    ctx->link_generation = 0;
    ctx->auth_link_generation = 0;
    ctx->auth_link_generation_valid = false;
    atomic_init(&ctx->shutting_down, false);
    atomic_init(&ctx->event_quiesced, false);
    atomic_init(&ctx->event_callbacks_running, 0);
    atomic_init(&ctx->lifecycle_callbacks_running, 0);
    atomic_init(&ctx->eapol_callbacks_running, 0);
    ctx->control_lock = xSemaphoreCreateMutex();
    if (!ctx->control_lock) {
        free(ctx);
        return ESP_ERR_NO_MEM;
    }
    ctx->gate_lock = xSemaphoreCreateMutex();
    if (!ctx->gate_lock) {
        vSemaphoreDelete(ctx->control_lock);
        free(ctx);
        return ESP_ERR_NO_MEM;
    }
    ctx->public_event_lock = xSemaphoreCreateMutex();
    if (!ctx->public_event_lock) {
        vSemaphoreDelete(ctx->gate_lock);
        vSemaphoreDelete(ctx->control_lock);
        free(ctx);
        return ESP_ERR_NO_MEM;
    }
    ret = security_alloc_gate_event_ids(&ctx->gate_ready_event_id,
                                        &ctx->gate_unready_event_id);
    if (ret != ESP_OK) {
        vSemaphoreDelete(ctx->public_event_lock);
        vSemaphoreDelete(ctx->gate_lock);
        vSemaphoreDelete(ctx->control_lock);
        free(ctx);
        return ret;
    }
    ctx->macsec_ctx = NULL;

    const esp_timer_create_args_t gate_timer_args = {
        .callback = security_gate_retry_cb,
        .arg = ctx,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "eth_sec_gate",
        .skip_unhandled_events = true,
    };
    ret = esp_timer_create(&gate_timer_args, &ctx->gate_retry_timer);
    if (ret != ESP_OK) {
        vSemaphoreDelete(ctx->public_event_lock);
        vSemaphoreDelete(ctx->gate_lock);
        vSemaphoreDelete(ctx->control_lock);
        free(ctx);
        return ret;
    }

    /* Set initial port auth state */
    if (ctx->enable_eap || ctx->enable_mka) {
        atomic_init(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
        ESP_LOGD(TAG, "Security enabled: port blocked until auth complete");
    } else {
        atomic_init(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_DISABLED);
    }

#if CONFIG_ETH_MACSEC_ENABLE
    /* Initialize MACsec driver (same component, no circular dep) */
    if (config->enable_mka) {
        ESP_LOGI(TAG, "Initializing MACsec driver");
        esp_eth_macsec_config_t macsec_cfg = ESP_ETH_MACSEC_DEFAULT_CONFIG();
        /* KaY requests always_include_sci for the integrated point-to-point SecY. */
        macsec_cfg.always_include_sci = true;
        ret = esp_eth_macsec_init(&macsec_cfg, (esp_eth_macsec_ctx_t **)&ctx->macsec_ctx);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "MACsec init failed: %s", esp_err_to_name(ret));
            esp_timer_delete(ctx->gate_retry_timer);
            ctx->gate_retry_timer = NULL;
            vSemaphoreDelete(ctx->public_event_lock);
            vSemaphoreDelete(ctx->gate_lock);
            vSemaphoreDelete(ctx->control_lock);
            free(ctx);
            return ret;
        }
    }
#endif

    /* Register lifecycle separately from link events. START/STOP stay active
     * through control quiesce so sublayer deletion can prove STOP occurred. */
    ESP_GOTO_ON_ERROR(
        esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_START,
                                            security_on_started, ctx, &ctx->start_evt),
        err_cleanup, TAG, "register START handler failed");

    ESP_GOTO_ON_ERROR(
        esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                                            security_on_connected, ctx, &ctx->connected_evt),
        err_unregister_events, TAG, "register CONNECTED handler failed");

    ESP_GOTO_ON_ERROR(
        esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                                            security_on_disconnected, ctx, &ctx->disconnected_evt),
        err_unregister_events, TAG, "register DISCONNECTED handler failed");

    ESP_GOTO_ON_ERROR(
        esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_STOP,
                                            security_on_stopped, ctx, &ctx->stop_evt),
        err_unregister_events, TAG, "register STOP handler failed");

    ctx->events_registered = true;
    *out_ctx = ctx;
    ESP_LOGI(TAG, "Security layer initialized (eap=%d, mka=%d)", ctx->enable_eap, ctx->enable_mka);
    return ESP_OK;

err_unregister_events:
    atomic_store(&ctx->shutting_down, true);
    if (security_unregister_event(&ctx->stop_evt, ETHERNET_EVENT_STOP) != ESP_OK) {
        event_cleanup_failed = true;
    }
    if (security_unregister_event(&ctx->disconnected_evt,
                                  ETHERNET_EVENT_DISCONNECTED) != ESP_OK) {
        event_cleanup_failed = true;
    }
    if (security_unregister_event(&ctx->connected_evt,
                                  ETHERNET_EVENT_CONNECTED) != ESP_OK) {
        event_cleanup_failed = true;
    }
    if (security_unregister_event(&ctx->start_evt, ETHERNET_EVENT_START) != ESP_OK) {
        event_cleanup_failed = true;
    }
err_cleanup:
#if CONFIG_ETH_MACSEC_ENABLE
    free(ctx->tx_plain_scratch);
    free(ctx->tx_cipher_scratch);
    if (ctx->macsec_ctx) {
        esp_eth_macsec_deinit((esp_eth_macsec_ctx_t *)ctx->macsec_ctx);
    }
#endif
    if (ctx->gate_retry_timer) {
        (void)esp_timer_stop(ctx->gate_retry_timer);
        (void)esp_timer_delete(ctx->gate_retry_timer);
        ctx->gate_retry_timer = NULL;
    }
    if (ctx->public_event_lock) {
        vSemaphoreDelete(ctx->public_event_lock);
        ctx->public_event_lock = NULL;
    }
    if (ctx->gate_lock) {
        vSemaphoreDelete(ctx->gate_lock);
        ctx->gate_lock = NULL;
    }
    if (ctx->control_lock) {
        vSemaphoreDelete(ctx->control_lock);
        ctx->control_lock = NULL;
    }
    if (!event_cleanup_failed) {
        free(ctx);
    } else {
        /*
         * A same-loop queue-full failure leaves an esp_event handler
         * registered. Its callbacks see shutting_down and remain inert, so
         * retain the context rather than freeing memory still referenced by
         * the event loop. This only applies to an init failure with no owner
         * available for a later retry.
         */
        ESP_LOGE(TAG, "event cleanup failed during init; preserving inert context");
    }
    return ret;
}

esp_err_t esp_eth_security_quiesce_events(esp_eth_security_ctx_t *ctx)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "ctx is NULL");

    if (atomic_load(&ctx->event_quiesced)) {
        return ESP_OK;
    }

    if (ctx->events_registered) {
        /* Stop new link/auth transitions, but keep lifecycle START/STOP
         * observers alive until deinit so STOP can still be proven. */
        esp_err_t ret = security_unregister_event(&ctx->connected_evt,
                                                  ETHERNET_EVENT_CONNECTED);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = security_unregister_event(&ctx->disconnected_evt,
                                        ETHERNET_EVENT_DISCONNECTED);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    while (atomic_load(&ctx->event_callbacks_running) != 0) {
        vTaskDelay(1);
    }
    atomic_store(&ctx->event_quiesced, true);
    return ESP_OK;
}

esp_err_t esp_eth_security_deinit(esp_eth_security_ctx_t *ctx)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "ctx is NULL");

    atomic_store(&ctx->shutting_down, true);
    esp_err_t ret = esp_eth_security_quiesce_events(ctx);
    if (ret != ESP_OK) {
        return ret;
    }

    if (ctx->events_registered) {
        ret = security_unregister_event(&ctx->start_evt, ETHERNET_EVENT_START);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = security_unregister_event(&ctx->stop_evt, ETHERNET_EVENT_STOP);
        if (ret != ESP_OK) {
            return ret;
        }
        ctx->events_registered = false;
    }
    while (atomic_load(&ctx->event_callbacks_running) != 0 ||
           atomic_load(&ctx->lifecycle_callbacks_running) != 0) {
        vTaskDelay(1);
    }

    if (ctx->gate_retry_timer) {
        /* This is called from application/task teardown, not from the timer
         * callback. Do not free ctx unless the one-shot is both joined and
         * deleted: either failure is retryable and otherwise risks a timer
         * callback retaining a pointer to freed session state. */
        ret = esp_timer_stop_blocking(ctx->gate_retry_timer, portMAX_DELAY);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = esp_timer_delete(ctx->gate_retry_timer);
        if (ret != ESP_OK) {
            return ret;
        }
        ctx->gate_retry_timer = NULL;
    }

    while (atomic_load(&ctx->eapol_callbacks_running) != 0) {
        vTaskDelay(1);
    }

#if CONFIG_ETH_MACSEC_ENABLE
    /* The TX hook is detached from the sublayer before deinit, so no
     * transmit can still be using the scratch buffers. */
    free(ctx->tx_plain_scratch);
    ctx->tx_plain_scratch = NULL;
    ctx->tx_plain_capacity = 0;
    free(ctx->tx_cipher_scratch);
    ctx->tx_cipher_scratch = NULL;
    ctx->tx_cipher_capacity = 0;
    if (ctx->macsec_ctx) {
        esp_eth_macsec_deinit((esp_eth_macsec_ctx_t *)ctx->macsec_ctx);
        ctx->macsec_ctx = NULL;
    }
#endif

    if (ctx->public_event_lock) {
        vSemaphoreDelete(ctx->public_event_lock);
        ctx->public_event_lock = NULL;
    }
    if (ctx->gate_lock) {
        vSemaphoreDelete(ctx->gate_lock);
        ctx->gate_lock = NULL;
    }
    if (ctx->control_lock) {
        vSemaphoreDelete(ctx->control_lock);
        ctx->control_lock = NULL;
    }
    ESP_LOGI(TAG, "Security layer deinitialized");
    free(ctx);
    return ESP_OK;
}

/* -------------------------------------------------------------------------- */
/*  Control-plane (internal API)                                              */
/* -------------------------------------------------------------------------- */

esp_err_t esp_eth_security_set_port_auth(esp_eth_security_ctx_t *ctx,
                                         esp_eth_port_auth_state_t state)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "ctx is NULL");
    ESP_RETURN_ON_FALSE(state >= ESP_ETH_PORT_AUTH_DISABLED &&
                        state <= ESP_ETH_PORT_AUTH_AUTHORIZED,
                        ESP_ERR_INVALID_ARG, TAG, "invalid auth state");

    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);

    if (state == ESP_ETH_PORT_AUTH_AUTHENTICATING) {
        ctx->auth_link_generation = ctx->link_generation;
        ctx->auth_link_generation_valid = atomic_load(&ctx->link_up);
    } else if (state == ESP_ETH_PORT_AUTH_UNAUTHORIZED ||
               state == ESP_ETH_PORT_AUTH_DISABLED) {
        ctx->auth_link_generation_valid = false;
    }

    if (ctx->enable_mka) {
        if (state == ESP_ETH_PORT_AUTH_AUTHORIZED) {
            atomic_store(&ctx->eap_authorized, true);
        } else if (state == ESP_ETH_PORT_AUTH_AUTHENTICATING ||
                   state == ESP_ETH_PORT_AUTH_UNAUTHORIZED ||
                   state == ESP_ETH_PORT_AUTH_DISABLED) {
            atomic_store(&ctx->eap_authorized, false);
            /* Closed reauthentication: once EAP restarts or stops, controlled
             * data and the previous SecY readiness are withdrawn immediately.
             * EAPOL remains available through the uncontrolled path. */
            atomic_store(&ctx->controlled_port_enabled, false);
            atomic_store(&ctx->secy_operational, false);
        }
        /* In MKA modes CP may open the controlled port, but EAP-derived
         * sessions additionally require current EAP authorization and link. */
        bool authorized = atomic_load(&ctx->link_up) &&
                          atomic_load(&ctx->controlled_port_enabled) &&
                          (!ctx->enable_eap || atomic_load(&ctx->eap_authorized));
        atomic_store(&ctx->port_auth_state,
                     authorized ? ESP_ETH_PORT_AUTH_AUTHORIZED : ESP_ETH_PORT_AUTH_UNAUTHORIZED);
    } else {
        bool authorize = state == ESP_ETH_PORT_AUTH_AUTHORIZED &&
                         atomic_load(&ctx->link_up);
        esp_eth_port_auth_state_t committed_state = state;
        if (state == ESP_ETH_PORT_AUTH_AUTHORIZED && !authorize) {
            committed_state = ESP_ETH_PORT_AUTH_UNAUTHORIZED;
        }
        atomic_store(&ctx->port_auth_state, committed_state);
        atomic_store(&ctx->eap_authorized, authorize);
    }

    if (state == ESP_ETH_PORT_AUTH_AUTHENTICATING) {
        atomic_store(&ctx->eap_authorized, false);
    }

    /* Commit a withdrawal before publishing AUTH_START so the event snapshot
     * cannot carry READY from the previous authorization generation. */
    security_recompute_ready_locked(ctx, ESP_OK);
    if (state == ESP_ETH_PORT_AUTH_AUTHENTICATING) {
        security_post_public_event(ctx, ESP_ETH_SECURITY_EVENT_AUTH_START, ESP_OK);
    }
    xSemaphoreGive(ctx->gate_lock);
    return ESP_OK;
}

esp_err_t esp_eth_security_get_status(esp_eth_security_ctx_t *ctx,
                                      esp_eth_port_auth_state_t *port_state,
                                      bool *ready,
                                      bool *link_up,
                                      esp_err_t *last_reason)
{
    ESP_RETURN_ON_FALSE(ctx && port_state && ready && link_up && last_reason,
                        ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    *port_state = atomic_load(&ctx->port_auth_state);
    *ready = atomic_load(&ctx->ready);
    *link_up = atomic_load(&ctx->link_up);
    *last_reason = atomic_load(&ctx->last_reason);
    xSemaphoreGive(ctx->gate_lock);
    return ESP_OK;
}

esp_err_t esp_eth_security_get_port_auth(esp_eth_security_ctx_t *ctx,
                                         esp_eth_port_auth_state_t *state)
{
    ESP_RETURN_ON_FALSE(ctx && state, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    *state = atomic_load(&ctx->port_auth_state);
    return ESP_OK;
}

esp_err_t esp_eth_security_notify_auth_done(esp_eth_security_ctx_t *ctx, bool success)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "ctx is NULL");

    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);

    if (success &&
            (!atomic_load(&ctx->link_up) ||
             !ctx->auth_link_generation_valid ||
             ctx->auth_link_generation != ctx->link_generation)) {
        /* A terminal EAP result belongs to the link generation on which the
         * attempt began. Link loss/reconnect invalidates that generation even
         * if the EAP callback was already admitted on the dispatcher. */
        atomic_store(&ctx->eap_authorized, false);
        if (ctx->enable_mka) {
            atomic_store(&ctx->controlled_port_enabled, false);
            atomic_store(&ctx->secy_operational, false);
        }
        atomic_store(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
        security_recompute_ready_locked(ctx, ESP_ERR_INVALID_STATE);
        xSemaphoreGive(ctx->gate_lock);
        ESP_LOGW(TAG, "Ignoring EAP success from stale/down link generation");
        return ESP_ERR_INVALID_STATE;
    }

    atomic_store(&ctx->eap_authorized, success);
    if (!success) {
        ctx->auth_link_generation_valid = false;
        /* Authentication failure is a hard fail-closed boundary. Do not rely
         * on a caller having already withdrawn CP/SecY state. */
        if (ctx->enable_mka) {
            atomic_store(&ctx->controlled_port_enabled, false);
            atomic_store(&ctx->secy_operational, false);
        }
        atomic_store(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
        /* Fail-close readiness before publishing the terminal failure
         * snapshot. Consumers must never see AUTH_FAILURE with READY=true. */
        security_recompute_ready_locked(ctx, ESP_FAIL);
        security_post_public_event(ctx, ESP_ETH_SECURITY_EVENT_AUTH_FAILURE, ESP_FAIL);
        xSemaphoreGive(ctx->gate_lock);
        return ESP_OK;
    }

    if (ctx->enable_mka) {
        bool authorized = atomic_load(&ctx->link_up) &&
                          atomic_load(&ctx->controlled_port_enabled);
        atomic_store(&ctx->port_auth_state,
                     authorized ? ESP_ETH_PORT_AUTH_AUTHORIZED : ESP_ETH_PORT_AUTH_UNAUTHORIZED);
    } else {
        atomic_store(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_AUTHORIZED);
    }
    /* AUTH_SUCCESS describes the committed EAP/controlled-port state, while
     * READY remains a later, separate transition when all configured security
     * prerequisites have converged. */
    security_post_public_event(ctx, ESP_ETH_SECURITY_EVENT_AUTH_SUCCESS, ESP_OK);
    security_recompute_ready_locked(ctx, ESP_OK);
    xSemaphoreGive(ctx->gate_lock);
    return ESP_OK;
}

esp_err_t esp_eth_security_set_controlled_port(esp_eth_security_ctx_t *ctx, bool enabled)
{
    ESP_RETURN_ON_FALSE(ctx && ctx->enable_mka, ESP_ERR_INVALID_ARG, TAG, "MKA session required");

    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    atomic_store(&ctx->controlled_port_enabled, enabled);
    bool authorized = atomic_load(&ctx->link_up) &&
                      enabled &&
                      (!ctx->enable_eap || atomic_load(&ctx->eap_authorized));
    atomic_store(&ctx->port_auth_state,
                 authorized ? ESP_ETH_PORT_AUTH_AUTHORIZED : ESP_ETH_PORT_AUTH_UNAUTHORIZED);
    security_recompute_ready_locked(ctx, authorized ? ESP_OK : ESP_ERR_INVALID_STATE);
    xSemaphoreGive(ctx->gate_lock);
    return ESP_OK;
}

esp_err_t esp_eth_security_set_secy_policy(esp_eth_security_ctx_t *ctx,
                                           bool protect_frames,
                                           esp_eth_macsec_validate_t validate_frames,
                                           bool encrypt)
{
    ESP_RETURN_ON_FALSE(ctx && ctx->enable_mka, ESP_ERR_INVALID_ARG, TAG, "MKA session required");
    ESP_RETURN_ON_FALSE(validate_frames >= ESP_ETH_MACSEC_VALIDATE_STRICT &&
                        validate_frames <= ESP_ETH_MACSEC_VALIDATE_DISABLED,
                        ESP_ERR_INVALID_ARG, TAG, "invalid validateFrames policy");

    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    atomic_store(&ctx->protect_frames, protect_frames);
    atomic_store(&ctx->validate_frames, validate_frames);
    atomic_store(&ctx->encrypt, encrypt);
    if (!protect_frames) {
        /* Integrated MKA never opens an unprotected top-level mode. */
        atomic_store(&ctx->secy_operational, false);
    }
    security_recompute_ready_locked(ctx, ESP_OK);
    xSemaphoreGive(ctx->gate_lock);
    return ESP_OK;
}

esp_err_t esp_eth_security_set_secy_operational(esp_eth_security_ctx_t *ctx, bool operational)
{
    ESP_RETURN_ON_FALSE(ctx && ctx->enable_mka, ESP_ERR_INVALID_ARG, TAG, "MKA session required");

    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    atomic_store(&ctx->secy_operational, operational);
    security_recompute_ready_locked(ctx, operational ? ESP_OK : ESP_ERR_INVALID_STATE);
    xSemaphoreGive(ctx->gate_lock);
    return ESP_OK;
}

esp_err_t esp_eth_security_fail_session(esp_eth_security_ctx_t *ctx, esp_err_t reason)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "ctx is NULL");

    xSemaphoreTake(ctx->gate_lock, portMAX_DELAY);
    ctx->auth_link_generation_valid = false;
    atomic_store(&ctx->eap_authorized, false);
    if (ctx->enable_mka) {
        atomic_store(&ctx->controlled_port_enabled, false);
        atomic_store(&ctx->secy_operational, false);
    }
    if (ctx->enable_eap || ctx->enable_mka) {
        atomic_store(&ctx->port_auth_state, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
    }
    security_recompute_ready_locked(ctx, reason == ESP_OK ? ESP_FAIL : reason);
    security_post_public_event(ctx, ESP_ETH_SECURITY_EVENT_SESSION_FAILURE,
                               reason == ESP_OK ? ESP_FAIL : reason);
    xSemaphoreGive(ctx->gate_lock);
    return ESP_OK;
}

/* -------------------------------------------------------------------------- */
/*  Dedicated EAPOL ownership/transport                                       */
/* -------------------------------------------------------------------------- */

static bool security_acquire_eapol_cb(esp_eth_security_ctx_t *ctx,
                                      esp_eth_security_eapol_rx_cb_t *cb,
                                      void **priv)
{
    bool acquired = false;
    xSemaphoreTake(ctx->control_lock, portMAX_DELAY);
    if (!atomic_load(&ctx->shutting_down) && ctx->eapol_rx_cb) {
        *cb = ctx->eapol_rx_cb;
        *priv = ctx->eapol_rx_priv;
        atomic_fetch_add(&ctx->eapol_callbacks_running, 1);
        acquired = true;
    }
    xSemaphoreGive(ctx->control_lock);
    return acquired;
}

static void security_release_eapol_cb(esp_eth_security_ctx_t *ctx)
{
    atomic_fetch_sub(&ctx->eapol_callbacks_running, 1);
}

esp_err_t esp_eth_security_set_eapol_rx_cb(esp_eth_security_ctx_t *ctx,
                                           esp_eth_security_eapol_rx_cb_t cb,
                                           void *priv)
{
    ESP_RETURN_ON_FALSE(ctx && ctx->control_lock, ESP_ERR_INVALID_ARG, TAG, "ctx is NULL");

    xSemaphoreTake(ctx->control_lock, portMAX_DELAY);
    if (cb && (atomic_load(&ctx->shutting_down) ||
               (ctx->eapol_rx_cb &&
                (ctx->eapol_rx_cb != cb || ctx->eapol_rx_priv != priv)))) {
        xSemaphoreGive(ctx->control_lock);
        return ESP_ERR_INVALID_STATE;
    }
    ctx->eapol_rx_cb = cb;
    ctx->eapol_rx_priv = cb ? priv : NULL;
    xSemaphoreGive(ctx->control_lock);

    if (!cb) {
        /* No new RX callback can acquire after the pointer was cleared. Wait
         * until any callback which already captured the consumer has returned. */
        while (atomic_load(&ctx->eapol_callbacks_running) != 0) {
            vTaskDelay(1);
        }
    }
    return ESP_OK;
}

#if CONFIG_ETH_SUBLAYER_SUPPORT && CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER
bool esp_eth_security_sublayer_matches_binding(esp_eth_security_ctx_t *ctx,
                                                esp_eth_sublayer_handle_t sublayer)
{
    return ctx && sublayer &&
           esp_eth_sublayer_get_eth_handle(sublayer) == ctx->eth_handle &&
           eth_sublayer_binding_matches(sublayer,
                                        esp_eth_security_rx_hook,
                                        esp_eth_security_tx_hook,
                                        NULL,
                                        ctx,
                                        ETH_SECURITY_GATE_EVENT, ctx->gate_ready_event_id,
                                        ETH_SECURITY_GATE_EVENT, ctx->gate_unready_event_id);
}

esp_err_t esp_eth_security_attach_sublayer(esp_eth_security_ctx_t *ctx,
                                           esp_eth_sublayer_handle_t sublayer)
{
    ESP_RETURN_ON_FALSE(ctx && sublayer, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    ESP_RETURN_ON_FALSE(esp_eth_security_sublayer_matches_binding(ctx, sublayer),
                        ESP_ERR_INVALID_STATE, TAG,
                        "sublayer does not match this security binding");
    esp_eth_iodriver_provider_base_t *provider = (esp_eth_iodriver_provider_base_t *)sublayer;
    ESP_RETURN_ON_FALSE(provider->get_io_fns, ESP_ERR_NOT_SUPPORTED, TAG, "sublayer IO provider unavailable");

    esp_eth_iodriver_io_fns_t io = {0};
    esp_err_t ret = provider->get_io_fns(sublayer, ctx->eth_handle, &io);
    ESP_RETURN_ON_ERROR(ret, TAG, "security endpoint cannot be represented by sublayer provider");
    ESP_RETURN_ON_FALSE(io.iodriver_transmit && io.iodriver_free_rx_buffer,
                        ESP_ERR_NOT_SUPPORTED, TAG, "incomplete sublayer IO provider");

    xSemaphoreTake(ctx->control_lock, portMAX_DELAY);
    if (atomic_load(&ctx->shutting_down) || ctx->eapol_io_valid) {
        xSemaphoreGive(ctx->control_lock);
        return ESP_ERR_INVALID_STATE;
    }
    ctx->eapol_io = io;
    ctx->eapol_io_valid = true;
    xSemaphoreGive(ctx->control_lock);
    return ESP_OK;
}

void esp_eth_security_detach_sublayer(esp_eth_security_ctx_t *ctx)
{
    if (!ctx || !ctx->control_lock) {
        return;
    }
    xSemaphoreTake(ctx->control_lock, portMAX_DELAY);
    ctx->eapol_io_valid = false;
    memset(&ctx->eapol_io, 0, sizeof(ctx->eapol_io));
    xSemaphoreGive(ctx->control_lock);
}

esp_err_t esp_eth_security_send_eapol(esp_eth_security_ctx_t *ctx, void *frame, size_t len)
{
    ESP_RETURN_ON_FALSE(ctx && ctx->control_lock && frame &&
                        len >= ETH_HEADER_LEN + EAPOL_HEADER_LEN,
                        ESP_ERR_INVALID_ARG, TAG, "invalid EAPOL frame");

    const uint8_t *bytes = (const uint8_t *)frame;
    uint16_t ethertype = ((uint16_t)bytes[ETH_TYPE_OFFSET] << 8) | bytes[ETH_TYPE_OFFSET + 1];
    ESP_RETURN_ON_FALSE(ethertype == ESP_ETH_SECURITY_EAPOL_ETHERTYPE, ESP_ERR_INVALID_ARG, TAG, "not an EAPOL frame");

    xSemaphoreTake(ctx->control_lock, portMAX_DELAY);
    if (atomic_load(&ctx->shutting_down) || !ctx->eapol_io_valid ||
        !ctx->eapol_io.iodriver_transmit) {
        xSemaphoreGive(ctx->control_lock);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ctx->eapol_io.iodriver_transmit(ctx->eapol_io.io_handle, frame, len);
    xSemaphoreGive(ctx->control_lock);
    return ret;
}

void esp_eth_security_release_rx_buffer(esp_eth_security_ctx_t *ctx, void *buffer)
{
    if (!ctx || !ctx->control_lock || !buffer) {
        return;
    }

    xSemaphoreTake(ctx->control_lock, portMAX_DELAY);
    if (ctx->eapol_io_valid && ctx->eapol_io.iodriver_free_rx_buffer) {
        ctx->eapol_io.iodriver_free_rx_buffer(ctx->eapol_io.io_handle, buffer);
    }
    xSemaphoreGive(ctx->control_lock);
}
#elif CONFIG_ETH_SUBLAYER_SUPPORT
esp_err_t esp_eth_security_attach_sublayer(esp_eth_security_ctx_t *ctx,
                                           esp_eth_sublayer_handle_t sublayer)
{
    (void)ctx;
    (void)sublayer;
    return ESP_ERR_NOT_SUPPORTED;
}
void esp_eth_security_detach_sublayer(esp_eth_security_ctx_t *ctx) { (void)ctx; }
esp_err_t esp_eth_security_send_eapol(esp_eth_security_ctx_t *ctx, void *frame, size_t len)
{
    (void)ctx; (void)frame; (void)len;
    return ESP_ERR_NOT_SUPPORTED;
}
void esp_eth_security_release_rx_buffer(esp_eth_security_ctx_t *ctx, void *buffer)
{
    (void)ctx; (void)buffer;
}
#endif

/* -------------------------------------------------------------------------- */
/*  MACsec context + utility                                                  */
/* -------------------------------------------------------------------------- */

esp_err_t esp_eth_security_get_macsec_ctx(esp_eth_security_ctx_t *ctx, void **macsec_ctx)
{
    ESP_RETURN_ON_FALSE(ctx && macsec_ctx, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    *macsec_ctx = ctx->macsec_ctx;
    return ESP_OK;
}

#if CONFIG_ETH_MACSEC_ENABLE
esp_err_t esp_eth_security_get_macsec_stats(esp_eth_security_ctx_t *ctx,
                                            esp_eth_macsec_stats_t *stats)
{
    ESP_RETURN_ON_FALSE(ctx && stats, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    ESP_RETURN_ON_FALSE(ctx->macsec_ctx, ESP_ERR_INVALID_STATE, TAG,
                        "MACsec backend is not initialized");
    return esp_eth_macsec_get_stats((esp_eth_macsec_ctx_t *)ctx->macsec_ctx, stats);
}
#endif

esp_eth_handle_t esp_eth_security_get_eth_handle(esp_eth_security_ctx_t *ctx)
{
    return ctx ? ctx->eth_handle : NULL;
}

bool esp_eth_security_is_link_up(const esp_eth_security_ctx_t *ctx)
{
    return ctx && atomic_load(&ctx->link_up);
}

bool esp_eth_security_is_physical_stopped(const esp_eth_security_ctx_t *ctx)
{
    return ctx && atomic_load_explicit(&ctx->physical_stopped, memory_order_acquire);
}

#if CONFIG_ETH_SUBLAYER_SUPPORT
esp_err_t esp_eth_security_rx_hook(esp_eth_handle_t eth, uint8_t **buf, uint32_t *len,
                                   esp_eth_sublayer_rx_info_t *info, void *ctx)
{
    (void)eth;
    esp_eth_security_ctx_t *sec_ctx = (esp_eth_security_ctx_t *)ctx;
    if (!sec_ctx || !buf || !*buf || !len || !info || !info->l2_buffer) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t *frame = *buf;
    uint32_t length = *len;
    if (length < ETH_HEADER_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint16_t ethertype = ((uint16_t)frame[ETH_TYPE_OFFSET] << 8) | frame[ETH_TYPE_OFFSET + 1];
#if CONFIG_ETH_MACSEC_ENABLE
    bool was_macsec_protected = false;
#endif

    /* 1. EAPOL is the only uncontrolled protocol. Normally the bounded
     * consumer takes ownership of the driver's original RX allocation.
     * Leading-tag switch demux may advance frame past that allocation base:
     * copy only this small, validated EAPOL frame, and keep ownership of the
     * original base separate so the driver allocation is freed exactly once. */
    if (ethertype == ESP_ETH_SECURITY_EAPOL_ETHERTYPE) {
        if (length < ETH_HEADER_LEN + EAPOL_HEADER_LEN || length > 2048) {
            return ESP_ERR_INVALID_SIZE;
        }
        uint16_t eapol_body_len = ((uint16_t)frame[ETH_HEADER_LEN + 2] << 8) |
                                  frame[ETH_HEADER_LEN + 3];
        if ((size_t)ETH_HEADER_LEN + EAPOL_HEADER_LEN + eapol_body_len > length) {
            return ESP_ERR_INVALID_SIZE;
        }

        const bool relocated = frame != info->l2_buffer;
        uint8_t *owned_frame = info->l2_buffer;
        if (relocated) {
            owned_frame = malloc(length);
            if (!owned_frame) {
                return ESP_ERR_NO_MEM;
            }
            memcpy(owned_frame, frame, length);
        }

        esp_eth_security_eapol_rx_cb_t cb = NULL;
        void *cb_priv = NULL;
        if (!security_acquire_eapol_cb(sec_ctx, &cb, &cb_priv)) {
            if (relocated) {
                free(owned_frame);
            }
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t ret = cb(owned_frame, length, cb_priv);
        security_release_eapol_cb(sec_ctx);

        if (ret == ESP_OK) {
#if CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER
            if (relocated) {
                /* The queued copy is freed later via the IO provider;
                 * the original driver-owned base is freed right now. */
                esp_eth_security_release_rx_buffer(sec_ctx, info->l2_buffer);
            }
#endif
            *len = 0;
            return ESP_OK;
        }

        if (relocated) {
            free(owned_frame);
        }
#if CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER
        /* Queue overflow consumes/drops the original allocation. */
        esp_eth_security_release_rx_buffer(sec_ctx, info->l2_buffer);
        *len = 0;
        return ESP_OK;
#else
        return ret;
#endif
    }

    /* READY is the single admission decision for controlled traffic. This is
     * deliberately stronger than the 802.1X controlled-port state: in MKA
     * modes CP can be authorized while SecY policy/associations are still
     * converging or being withdrawn. EAPOL above remains the sole
     * uncontrolled protocol. */
    if (!atomic_load_explicit(&sec_ctx->ready, memory_order_acquire)) {
        return ESP_FAIL;
    }

#if CONFIG_ETH_MACSEC_ENABLE
    /* 2. MACsec is never an uncontrolled exemption. */
    if (ethertype == ESP_ETH_P_MACSEC) {
        if (!atomic_load(&sec_ctx->secy_operational) || sec_ctx->macsec_ctx == NULL) {
            return ESP_ERR_INVALID_STATE;
        }
        size_t decrypted_len = 0;
        esp_err_t ret = esp_eth_macsec_decrypt((esp_eth_macsec_ctx_t *)sec_ctx->macsec_ctx,
                                                frame, length, &decrypted_len);
        if (ret != ESP_OK) {
            /* Replay, policy, SCI/AN and GCM failures are all fail-closed
             * receives. The MACsec driver logs/classifies the specific cause. */
            ESP_LOGW(TAG, "MACsec: protected RX frame rejected (ret=%d)", ret);
            return ESP_FAIL;
        }

        if (decrypted_len < ETH_HEADER_LEN) {
            ESP_LOGW(TAG, "MACsec: authenticated plaintext is shorter than an Ethernet header");
            return ESP_FAIL;
        }

        was_macsec_protected = true;
        /* Update length and ethertype after decryption */
        *len = decrypted_len;
        length = decrypted_len;
        ethertype = ((uint16_t)frame[ETH_TYPE_OFFSET] << 8) | frame[ETH_TYPE_OFFSET + 1];
    }
#endif

    /* 3. Every non-EAPOL frame is controlled traffic after any MACsec
     * decapsulation and must pass the controlled-port gate. */
    esp_eth_port_auth_state_t port_state = atomic_load(&sec_ctx->port_auth_state);
    if (port_state != ESP_ETH_PORT_AUTH_AUTHORIZED) {
        ESP_LOGD(TAG, "Dropping RX frame: controlled port closed (state=%d)", port_state);
        return ESP_FAIL;
    }

#if CONFIG_ETH_MACSEC_ENABLE
    if (sec_ctx->enable_mka && !was_macsec_protected &&
        atomic_load(&sec_ctx->protect_frames) &&
        atomic_load(&sec_ctx->validate_frames) == ESP_ETH_MACSEC_VALIDATE_STRICT) {
        ESP_LOGD(TAG, "Dropping plaintext RX frame under strict SecY validation");
        return ESP_FAIL;
    }
#endif
    return ESP_OK;
}

esp_err_t esp_eth_security_tx_hook(esp_eth_handle_t eth, esp_eth_sublayer_tx_bufs_t *tx_bufs, void *ctx)
{
    (void)eth;
    esp_eth_security_ctx_t *sec_ctx = (esp_eth_security_ctx_t *)ctx;
    if (!sec_ctx || !tx_bufs || !tx_bufs->bufs || !tx_bufs->buf_count || *tx_bufs->buf_count == 0) {
        return ESP_OK;
    }

    esp_eth_buf_desc_t *bufs = tx_bufs->bufs;
    size_t count = *tx_bufs->buf_count;
    uint8_t header[ETH_HEADER_LEN];
    size_t header_len = 0;
    size_t total_len = 0;

    for (size_t i = 0; i < count; i++) {
        if (bufs[i].len > SIZE_MAX - total_len) {
            return ESP_ERR_INVALID_SIZE;
        }
        total_len += bufs[i].len;
        if (header_len < sizeof(header)) {
            size_t take = bufs[i].len;
            if (take > sizeof(header) - header_len) {
                take = sizeof(header) - header_len;
            }
            if (take) {
                memcpy(header + header_len, bufs[i].buf, take);
                header_len += take;
            }
        }
    }

    if (header_len < ETH_HEADER_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint16_t ethertype = ((uint16_t)header[ETH_TYPE_OFFSET] << 8) | header[ETH_TYPE_OFFSET + 1];

    esp_eth_port_auth_state_t port_state = atomic_load(&sec_ctx->port_auth_state);
    if (ethertype != ESP_ETH_SECURITY_EAPOL_ETHERTYPE &&
            (!atomic_load_explicit(&sec_ctx->ready, memory_order_acquire) ||
             !atomic_load(&sec_ctx->link_up) ||
             port_state != ESP_ETH_PORT_AUTH_AUTHORIZED)) {
        *tx_bufs->buf_count = 0;
        return ESP_OK;
    }

#if CONFIG_ETH_MACSEC_ENABLE
    if (sec_ctx->enable_mka && ethertype != ESP_ETH_SECURITY_EAPOL_ETHERTYPE) {
        /* The standard Ethernet frame allowance includes one 802.1Q tag.
         * Reserve the full explicit-SCI MACsec expansion before handing the
         * transformed frame to the physical driver, independent of L3 MTU
         * configuration or later runtime MTU changes. */
        const size_t max_plain_frame = ETH_MAX_PACKET_SIZE - ETH_CRC_LEN - ESP_ETH_MACSEC_OVERHEAD;
        if (total_len > max_plain_frame) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (!atomic_load(&sec_ctx->protect_frames) ||
            !atomic_load(&sec_ctx->secy_operational)) {
            *tx_bufs->buf_count = 0;
            return ESP_OK;
        }
        if (!sec_ctx->macsec_ctx) {
            return ESP_ERR_INVALID_STATE;
        }

        /* The scratch buffers below are per security context. They need no
         * lock of their own: this hook only runs from eth_sublayer_transmit(),
         * which holds the sublayer transmit mutex (required for MACsec, see
         * the check at the top of this file) from this hook through the
         * driver transmit, so the cipher buffer stays valid until it is sent. */
        if (sec_ctx->tx_plain_capacity < total_len) {
            uint8_t *new_plain = realloc(sec_ctx->tx_plain_scratch, total_len);
            if (!new_plain) {
                return ESP_ERR_NO_MEM;
            }
            sec_ctx->tx_plain_scratch = new_plain;
            sec_ctx->tx_plain_capacity = total_len;
        }

        if (total_len > SIZE_MAX - ESP_ETH_MACSEC_OVERHEAD) {
            return ESP_ERR_INVALID_SIZE;
        }
        size_t cipher_needed = total_len + ESP_ETH_MACSEC_OVERHEAD;
        if (sec_ctx->tx_cipher_capacity < cipher_needed) {
            uint8_t *new_cipher = realloc(sec_ctx->tx_cipher_scratch, cipher_needed);
            if (!new_cipher) {
                return ESP_ERR_NO_MEM;
            }
            sec_ctx->tx_cipher_scratch = new_cipher;
            sec_ctx->tx_cipher_capacity = cipher_needed;
        }

        size_t off = 0;
        for (size_t i = 0; i < count; i++) {
            memcpy(sec_ctx->tx_plain_scratch + off, bufs[i].buf, bufs[i].len);
            off += bufs[i].len;
        }

        size_t encrypted_len = 0;
        esp_err_t ret = esp_eth_macsec_encrypt_copy((esp_eth_macsec_ctx_t *)sec_ctx->macsec_ctx,
                                                     sec_ctx->tx_plain_scratch, total_len,
                                                     sec_ctx->tx_cipher_scratch, &encrypted_len);
        if (ret != ESP_OK) {
            return ret;
        }

        bufs[0].buf = sec_ctx->tx_cipher_scratch;
        bufs[0].len = encrypted_len;
        *tx_bufs->buf_count = 1;
    }
#endif

    return ESP_OK;
}

static bool security_sublayer_config_has_hooks(const esp_eth_sublayer_config_t *c)
{
    return c->rx_hook || c->tx_hook || c->post_tx_hook || c->hook_ctx ||
           c->connect_confirm_event.base || c->connect_confirm_event.event_id != 0 ||
           c->connect_confirm_event.event_data ||
           c->disconnect_trigger_event.base || c->disconnect_trigger_event.event_id != 0 ||
           c->disconnect_trigger_event.event_data;
}

static void security_fill_sublayer_config(esp_eth_security_ctx_t *sec_ctx, esp_eth_sublayer_config_t *sub_config)
{
    sub_config->rx_hook = esp_eth_security_rx_hook;
    sub_config->tx_hook = esp_eth_security_tx_hook;
    sub_config->hook_ctx = sec_ctx;

#if CONFIG_ETH_MACSEC_ENABLE
    if (sec_ctx->enable_mka && sub_config->netif_mtu_overhead < ESP_ETH_MACSEC_OVERHEAD) {
        /* Integrated MKA always includes SCI, so the software SecY can add the
         * full 32-byte SecTAG/ICV expansion. Reserve that expansion from every
         * child netif MTU; the sublayer never raises a smaller application MTU. */
        sub_config->netif_mtu_overhead = ESP_ETH_MACSEC_OVERHEAD;
    }
#endif

    if (sec_ctx->enable_eap || sec_ctx->enable_mka) {
        sub_config->connect_confirm_event.base = ETH_SECURITY_GATE_EVENT;
        sub_config->connect_confirm_event.event_id = sec_ctx->gate_ready_event_id;
        sub_config->disconnect_trigger_event.base = ETH_SECURITY_GATE_EVENT;
        sub_config->disconnect_trigger_event.event_id = sec_ctx->gate_unready_event_id;
    }
}

esp_err_t esp_eth_security_bind_sublayer(esp_eth_security_ctx_t *sec_ctx, esp_eth_sublayer_config_t *sub_config)
{
    ESP_RETURN_ON_FALSE(sec_ctx && sub_config, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    ESP_RETURN_ON_FALSE(sub_config->eth_handle == sec_ctx->eth_handle,
                        ESP_ERR_NOT_SUPPORTED, TAG,
                        "security session must bind the sublayer's physical Ethernet handle");
    ESP_RETURN_ON_FALSE(!security_sublayer_config_has_hooks(sub_config),
                        ESP_ERR_INVALID_STATE, TAG,
                        "security binding cannot replace existing hooks/gates");
    security_fill_sublayer_config(sec_ctx, sub_config);
    return ESP_OK;
}

#if CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER
esp_err_t esp_eth_security_install_on_sublayer(esp_eth_security_ctx_t *sec_ctx,
                                               esp_eth_sublayer_handle_t sublayer)
{
    ESP_RETURN_ON_FALSE(sec_ctx && sublayer, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    ESP_RETURN_ON_FALSE(esp_eth_sublayer_get_eth_handle(sublayer) == sec_ctx->eth_handle,
                        ESP_ERR_INVALID_ARG, TAG,
                        "sublayer is bound to a different Ethernet driver");

    esp_eth_sublayer_config_t c = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    c.eth_handle = sec_ctx->eth_handle;
    security_fill_sublayer_config(sec_ctx, &c);
    const eth_sublayer_hooks_t hooks = {
        .connect_confirm_event = c.connect_confirm_event,
        .disconnect_trigger_event = c.disconnect_trigger_event,
        .tx_hook = c.tx_hook,
        .post_tx_hook = c.post_tx_hook,
        .rx_hook = c.rx_hook,
        .hook_ctx = c.hook_ctx,
        .netif_mtu_overhead = c.netif_mtu_overhead,
    };
    ESP_RETURN_ON_ERROR(eth_sublayer_install_hooks(sublayer, &hooks), TAG,
                        "failed to install security hooks on the sublayer");

    esp_err_t ret = esp_eth_security_attach_sublayer(sec_ctx, sublayer);
    if (ret != ESP_OK) {
        (void)eth_sublayer_uninstall_hooks(sublayer, sec_ctx);
    }
    return ret;
}

esp_err_t esp_eth_security_uninstall_from_sublayer(esp_eth_security_ctx_t *sec_ctx,
                                                   esp_eth_sublayer_handle_t sublayer)
{
    ESP_RETURN_ON_FALSE(sec_ctx && sublayer, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    esp_eth_security_detach_sublayer(sec_ctx);
    return eth_sublayer_uninstall_hooks(sublayer, sec_ctx);
}
#endif /* CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER */
#endif
