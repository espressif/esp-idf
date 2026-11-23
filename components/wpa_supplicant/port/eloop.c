/*
 * Event loop based on select() loop
 * Copyright (c) 2002-2009, Jouni Malinen <j@w1.fi>
 *
 * This software may be distributed under the terms of the BSD license.
 * See README for more details.
 */
/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "includes.h"

#include "common.h"
#include "list.h"
#include "eloop.h"
#include "esp_private/esp_supplicant_eloop.h"
#if CONFIG_ESP_WIFI_ENABLED || CONFIG_ESP_HOST_WIFI_ENABLED
#include "esp_wifi_driver.h"
#endif
#include "rom/ets_sys.h"
#include <stdatomic.h>
#include <stdint.h>

/* CONFIG_ESP_SUPPLICANT_SHARED_ELOOP adds Ethernet as a second eloop owner.
 * Without it, only the original Wi-Fi event loop is compiled. */

#if CONFIG_ESP_WIFI_ENABLED || CONFIG_ESP_HOST_WIFI_ENABLED
bool current_task_is_wifi_task(void);
#else
static bool current_task_is_wifi_task(void)
{
    return false;
}
#endif

enum eloop_state {
    ELOOP_STATE_STOPPED = 0,
    ELOOP_STATE_RUNNING,
    ELOOP_STATE_DESTROYING,
};

struct eloop_timeout {
    struct dl_list list;
    struct os_reltime time;
    void *eloop_data;
    void *user_data;
    eloop_timeout_handler handler;
    eloop_timeout_handler destroy_handler;
    eloop_blocking_timeout_handler blocking_handler;
    void *sync_semph;
    atomic_uint ref_count;
    int ret;
    bool blocking;
#ifdef ELOOP_DEBUG
    char func_name[100];
    int line;
#endif
};

struct eloop_data {
    struct dl_list timeout;
    ETSTimer eloop_timer;
    atomic_int state;
    atomic_uint dispatch_count;
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    atomic_bool fallback_task_running;
    void *fallback_signal;
    TaskHandle_t fallback_task;
#endif
};

#define ELOOP_LOCK() os_mutex_lock(eloop_data_lock)
#define ELOOP_UNLOCK() os_mutex_unlock(eloop_data_lock)

static void *eloop_data_lock = NULL;
static struct eloop_data eloop;
static atomic_bool eloop_lifecycle_busy = false;

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
static atomic_bool eloop_dispatch_busy = false;
static _Atomic(TaskHandle_t) eloop_dispatch_owner = NULL;
/* OS timer callbacks run outside the shared dispatcher gate. Last-user
 * teardown must join callbacks that observed RUNNING before lifecycle
 * resources (fallback semaphore/task state) are destroyed. */
static atomic_uint eloop_timer_callbacks = 0;
static atomic_uint eloop_wifi_users = 0;
static atomic_uint eloop_eth_users = 0;
/* Each fresh lifecycle gets a new generation. Queued Wi-Fi IPC dispatches
 * carry the generation that scheduled them so stale work cannot run against a
 * later lifecycle after destroy/re-init. */
static atomic_uint eloop_generation = 1;

#ifdef CONFIG_TESTING_OPTIONS
static atomic_bool s_test_fail_timeout_alloc;
static atomic_bool s_test_fail_fallback_signal_create;
static atomic_bool s_test_fail_fallback_task_create;
static atomic_bool s_test_fail_timer_entry_alloc;
static atomic_bool s_test_fail_timer_create;

void esp_supplicant_test_eloop_fail_next_timeout_alloc(void)
{
    atomic_store(&s_test_fail_timeout_alloc, true);
}

void esp_supplicant_test_eloop_fail_next_fallback_signal_create(void)
{
    atomic_store(&s_test_fail_fallback_signal_create, true);
}

void esp_supplicant_test_eloop_fail_next_fallback_task_create(void)
{
    atomic_store(&s_test_fail_fallback_task_create, true);
}

void esp_supplicant_test_eloop_fail_next_timer_entry_alloc(void)
{
    atomic_store(&s_test_fail_timer_entry_alloc, true);
}

void esp_supplicant_test_eloop_fail_next_timer_create(void)
{
    atomic_store(&s_test_fail_timer_create, true);
}
#endif
#endif /* CONFIG_ESP_SUPPLICANT_SHARED_ELOOP */

static void eloop_lifecycle_lock(void)
{
    bool expected = false;

    while (!atomic_compare_exchange_weak(&eloop_lifecycle_busy, &expected, true)) {
        expected = false;
        vTaskDelay(1);
    }
}

static void eloop_lifecycle_unlock(void)
{
    atomic_store(&eloop_lifecycle_busy, false);
}

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
static void eloop_dispatch_lock(void)
{
    bool expected = false;
    while (!atomic_compare_exchange_weak(&eloop_dispatch_busy, &expected, true)) {
        expected = false;
        vTaskDelay(1);
    }
    atomic_store(&eloop_dispatch_owner, xTaskGetCurrentTaskHandle());
}

static bool eloop_dispatch_owned_by_current(void)
{
    return atomic_load(&eloop_dispatch_owner) == xTaskGetCurrentTaskHandle();
}

static void eloop_dispatch_unlock(void)
{
    assert(eloop_dispatch_owned_by_current());
    atomic_store(&eloop_dispatch_owner, NULL);
    atomic_store(&eloop_dispatch_busy, false);
}

static void eloop_run_timer(void *args);
/*
 * The shared eloop must be usable before Wi-Fi is initialized. In Wi-Fi
 * builds, the generic os_timer_* wrappers route through wifi_funcs and that
 * timer service is not a valid lifecycle dependency for Ethernet-first use.
 * Keep shared eloop timing on the transport-neutral esp_timer backend.
 */
#define ELOOP_TIMER_DISARM() os_freertos_timer_disarm(&eloop.eloop_timer)
#define ELOOP_TIMER_ARM_MS(ms) \
    os_freertos_timer_arm_us(&eloop.eloop_timer, (uint64_t)(ms) * 1000ULL, false)
#define ELOOP_TIMER_DONE() os_freertos_timer_done(&eloop.eloop_timer)
#else
#define ELOOP_TIMER_DISARM() os_timer_disarm(&eloop.eloop_timer)
#define ELOOP_TIMER_ARM_MS(ms) os_timer_arm(&eloop.eloop_timer, (ms), 0)
#define ELOOP_TIMER_DONE() os_timer_done(&eloop.eloop_timer)
#endif /* CONFIG_ESP_SUPPLICANT_SHARED_ELOOP */

#ifdef ELOOP_DEBUG
static void eloop_debug_log_timeout(const char *action,
                                    const struct eloop_timeout *timeout,
                                    const struct os_reltime *remaining)
{
    if (timeout->blocking) {
        if (remaining) {
            wpa_printf(MSG_DEBUG,
                       "ELOOP: %s blocking timer fn:%p scheduled by %s:%d "
                       "eloop_data=%p user_data=%p in %llu.%06d",
                       action, timeout->blocking_handler, timeout->func_name,
                       timeout->line, timeout->eloop_data, timeout->user_data,
                       (unsigned long long) remaining->sec,
                       (int) remaining->usec);
        } else {
            wpa_printf(MSG_DEBUG,
                       "ELOOP: %s blocking timer fn:%p scheduled by %s:%d "
                       "eloop_data=%p user_data=%p",
                       action, timeout->blocking_handler, timeout->func_name,
                       timeout->line, timeout->eloop_data, timeout->user_data);
        }
    } else {
        if (remaining) {
            wpa_printf(MSG_DEBUG,
                       "ELOOP: %s timer fn:%p scheduled by %s:%d "
                       "eloop_data=%p user_data=%p in %llu.%06d",
                       action, timeout->handler, timeout->func_name,
                       timeout->line, timeout->eloop_data, timeout->user_data,
                       (unsigned long long) remaining->sec,
                       (int) remaining->usec);
        } else {
            wpa_printf(MSG_DEBUG,
                       "ELOOP: %s timer fn:%p scheduled by %s:%d "
                       "eloop_data=%p user_data=%p",
                       action, timeout->handler, timeout->func_name,
                       timeout->line, timeout->eloop_data, timeout->user_data);
        }
    }
}
#endif

static bool eloop_is_running(void)
{
    return atomic_load(&eloop.state) == ELOOP_STATE_RUNNING;
}

static int eloop_get_reltime_now(struct os_reltime *time)
{
    return os_get_reltime(time);
}

static void *eloop_alloc(size_t len)
{
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP && defined(CONFIG_TESTING_OPTIONS)
    if (atomic_exchange(&s_test_fail_timeout_alloc, false)) {
        return NULL;
    }
#endif
    return os_zalloc(len);
}

static void *eloop_sync_sem_create(void)
{
    return os_semphr_create(1, 0);
}

static void eloop_timeout_get(struct eloop_timeout *timeout)
{
    atomic_fetch_add(&timeout->ref_count, 1);
}

static void eloop_timeout_put(struct eloop_timeout *timeout)
{
    if (atomic_fetch_sub(&timeout->ref_count, 1) != 1) {
        return;
    }

    if (timeout->sync_semph) {
        os_semphr_delete(timeout->sync_semph);
    }
    os_free(timeout);
}

static void eloop_remaining(const struct os_reltime *deadline,
                            const struct os_reltime *now,
                            struct os_reltime *remaining)
{
    if (os_reltime_before(now, deadline)) {
        os_reltime_sub(deadline, now, remaining);
    } else {
        remaining->sec = 0;
        remaining->usec = 0;
    }
}

static uint32_t eloop_reltime_to_ms_ceil(const struct os_reltime *remaining)
{
    uint64_t ms = remaining->sec * 1000;

    ms += ((uint32_t)remaining->usec + 999U) / 1000U;
    if (ms > UINT32_MAX) {
        return UINT32_MAX;
    }

    return (uint32_t)ms;
}

static int eloop_get_abs_timeout(unsigned int secs, unsigned int usecs,
                                 struct os_reltime *time)
{
    os_time_t now_sec;

    if (eloop_get_reltime_now(time) < 0) {
        return -1;
    }

    now_sec = time->sec;
    time->sec += secs;
    if (time->sec < now_sec) {
        return -1;
    }

    time->usec += usecs;
    while (time->usec >= 1000000) {
        time->sec++;
        time->usec -= 1000000;
    }

    if (time->sec < now_sec) {
        return -1;
    }

    return 0;
}

static int eloop_insert_timeout_locked(struct eloop_timeout *timeout)
{
    struct eloop_timeout *tmp;
    int count = 0;

    dl_list_for_each(tmp, &eloop.timeout, struct eloop_timeout, list) {
        if (os_reltime_before(&timeout->time, &tmp->time)) {
            dl_list_add(tmp->list.prev, &timeout->list);
            return count;
        }
        count++;
    }

    dl_list_add_tail(&eloop.timeout, &timeout->list);
    return count;
}

static void eloop_arm_next_locked(void)
{
    struct os_reltime now, remaining;
    struct eloop_timeout *timeout;
    uint32_t ms;

    ELOOP_TIMER_DISARM();
    if (!eloop_is_running()) {
#ifdef ELOOP_DEBUG
        wpa_printf(MSG_DEBUG, "ELOOP: timer arm skipped because eloop is not running");
#endif
        return;
    }

    if (dl_list_empty(&eloop.timeout)) {
#ifdef ELOOP_DEBUG
        wpa_printf(MSG_DEBUG, "ELOOP: timer arm skipped because timeout list is empty");
#endif
        return;
    }

    timeout = dl_list_first(&eloop.timeout, struct eloop_timeout, list);
    if (eloop_get_reltime_now(&now) < 0) {
        ELOOP_TIMER_ARM_MS(100);
        return;
    }

    eloop_remaining(&timeout->time, &now, &remaining);
    ms = eloop_reltime_to_ms_ceil(&remaining);
#ifdef ELOOP_DEBUG
    eloop_debug_log_timeout("arming next", timeout, &remaining);
#endif
    ELOOP_TIMER_ARM_MS(ms);
}

static bool eloop_timeout_matches(struct eloop_timeout *timeout,
                                  eloop_timeout_handler handler,
                                  void *eloop_data,
                                  void *user_data)
{
    if (timeout->blocking || timeout->handler != handler) {
        return false;
    }

    if (timeout->eloop_data != eloop_data && eloop_data != ELOOP_ALL_CTX) {
        return false;
    }

    if (timeout->user_data != user_data && user_data != ELOOP_ALL_CTX) {
        return false;
    }

    return true;
}

static void eloop_finish_blocking_timeout(struct eloop_timeout *timeout, int ret)
{
    timeout->ret = ret;
#ifdef ELOOP_DEBUG
    wpa_printf(MSG_DEBUG, "ELOOP: waking blocking timer scheduled by %s:%d with ret=%d",
               timeout->func_name, timeout->line, ret);
#endif
    os_semphr_give(timeout->sync_semph);
    eloop_timeout_put(timeout);
}

static void eloop_run_async_timeout(struct eloop_timeout *timeout,
                                    eloop_timeout_handler handler)
{
    if (handler) {
        handler(timeout->eloop_data, timeout->user_data);
    }
    eloop_timeout_put(timeout);
}

static void eloop_release_timeout_list(struct dl_list *timeouts)
{
    struct eloop_timeout *timeout, *prev;

    dl_list_for_each_safe(timeout, prev, timeouts, struct eloop_timeout, list) {
        dl_list_del(&timeout->list);
#ifdef ELOOP_DEBUG
        eloop_debug_log_timeout("releasing cancelled", timeout, NULL);
#endif
        eloop_timeout_put(timeout);
    }
}

static void eloop_fail_blocking_timeout_list(struct dl_list *timeouts)
{
    struct eloop_timeout *timeout, *prev;

    dl_list_for_each_safe(timeout, prev, timeouts, struct eloop_timeout, list) {
        dl_list_del(&timeout->list);
#ifdef ELOOP_DEBUG
        eloop_debug_log_timeout("failing pending destroy-time", timeout, NULL);
#endif
        eloop_finish_blocking_timeout(timeout, -1);
    }
}

static void eloop_run_destroy_timeout_list(struct dl_list *timeouts)
{
    struct eloop_timeout *timeout, *prev;

    dl_list_for_each_safe(timeout, prev, timeouts, struct eloop_timeout, list) {
        dl_list_del(&timeout->list);
#ifdef ELOOP_DEBUG
        wpa_printf(MSG_INFO, "ELOOP: destroying timer %p scheduled by %s:%d",
                   timeout->handler, timeout->func_name, timeout->line);
#endif
        eloop_run_async_timeout(timeout, timeout->destroy_handler);
    }
}

#ifdef ELOOP_DEBUG
static struct eloop_timeout *eloop_timeout_alloc(const char *func, int line)
#else
static struct eloop_timeout *eloop_timeout_alloc(void)
#endif
{
    struct eloop_timeout *timeout = eloop_alloc(sizeof(*timeout));

    if (!timeout) {
        return NULL;
    }

    atomic_init(&timeout->ref_count, 1);
#ifdef ELOOP_DEBUG
    os_strlcpy(timeout->func_name, func, sizeof(timeout->func_name));
    timeout->line = line;
#endif
    return timeout;
}

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
#if CONFIG_ESP_WIFI_ENABLED || CONFIG_ESP_HOST_WIFI_ENABLED
static int eloop_run_wrapper(void *data)
{
    uint32_t scheduled_generation = data ? *(const uint32_t *)data : 0;

    eloop_dispatch_lock();
    /*
     * Generation protects full destroy/re-init. The owner check additionally
     * protects the same-generation Wi-Fi -> Ethernet handoff: an async pptask
     * dispatch queued before the final Wi-Fi owner leaves must not consume
     * Ethernet-only callbacks after ownership has moved to the fallback task.
     */
    if (scheduled_generation == atomic_load(&eloop_generation) &&
            eloop_is_running() && atomic_load(&eloop_wifi_users) > 0) {
        eloop_run();
    }
    eloop_dispatch_unlock();
    return 0;
}
#endif

static void eloop_fallback_task(void *arg)
{
#ifdef CONFIG_TESTING_OPTIONS
    wpa_printf(MSG_INFO, "ELOOP_TEST: fallback task start wifi=%u eth=%u state=%d",
               atomic_load(&eloop_wifi_users), atomic_load(&eloop_eth_users),
               atomic_load(&eloop.state));
#endif
    while (eloop_is_running() && atomic_load(&eloop_eth_users) > 0) {
        if (os_semphr_take(eloop.fallback_signal, 100) == pdTRUE) {
#ifdef CONFIG_TESTING_OPTIONS
            wpa_printf(MSG_INFO, "ELOOP_TEST: fallback wake wifi=%u eth=%u state=%d",
                       atomic_load(&eloop_wifi_users), atomic_load(&eloop_eth_users),
                       atomic_load(&eloop.state));
#endif
            if (!eloop_is_running() || atomic_load(&eloop_eth_users) == 0) {
                break;
            }
            eloop_dispatch_lock();
#if CONFIG_ESP_WIFI_ENABLED || CONFIG_ESP_HOST_WIFI_ENABLED
            if (atomic_load(&eloop_wifi_users) > 0) {
                /* Wi-Fi became dispatcher owner after this fallback wake was
                 * queued. Shared Wi-Fi callbacks must run in pptask. */
                eloop_dispatch_unlock();
                eloop_run_timer(NULL);
                continue;
            }
#endif
            eloop_run();
            eloop_dispatch_unlock();
        }
    }

    /* Publish the handle clear before the terminal running=false state.
     * Destroy waits on fallback_task_running before allowing a new lifecycle;
     * once it observes false, the old task must never write shared eloop state
     * again or it could clobber a newly-created fallback task handle. */
    eloop.fallback_task = NULL;
    atomic_store(&eloop.fallback_task_running, false);
    os_task_delete(NULL);
}

static int eloop_ensure_fallback_task_locked(void)
{
    if (eloop.fallback_task) {
        return 0;
    }

    if (!eloop.fallback_signal) {
#ifdef CONFIG_TESTING_OPTIONS
        if (atomic_exchange(&s_test_fail_fallback_signal_create, false)) {
            wpa_printf(MSG_ERROR, "ELOOP: injected fallback signal allocation failure");
            return -1;
        }
#endif
        eloop.fallback_signal = os_semphr_create(1, 0);
        if (!eloop.fallback_signal) {
            wpa_printf(MSG_ERROR, "ELOOP: failed to create Ethernet fallback signal");
            return -1;
        }
    }

    atomic_store(&eloop.fallback_task_running, true);
#ifdef CONFIG_TESTING_OPTIONS
    if (atomic_exchange(&s_test_fail_fallback_task_create, false)) {
        atomic_store(&eloop.fallback_task_running, false);
        wpa_printf(MSG_ERROR, "ELOOP: injected fallback task allocation failure");
        os_semphr_delete(eloop.fallback_signal);
        eloop.fallback_signal = NULL;
        return -1;
    }
#endif
    if (os_task_create(eloop_fallback_task, "eloop_eth", 8192, NULL, 5,
                       &eloop.fallback_task) != pdPASS) {
        atomic_store(&eloop.fallback_task_running, false);
        wpa_printf(MSG_ERROR, "ELOOP: failed to create Ethernet fallback task");
        os_semphr_delete(eloop.fallback_signal);
        eloop.fallback_signal = NULL;
        return -1;
    }
#ifdef CONFIG_TESTING_OPTIONS
    wpa_printf(MSG_INFO, "ELOOP_TEST: fallback created task=%p signal=%p",
               eloop.fallback_task, eloop.fallback_signal);
#endif

    return 0;
}

static void eloop_stop_fallback_task_locked(void)
{
    if (atomic_load(&eloop.fallback_task_running)) {
        if (eloop.fallback_signal) {
            os_semphr_give(eloop.fallback_signal);
        }
        while (atomic_load(&eloop.fallback_task_running)) {
            vTaskDelay(1);
        }
    }

    /* A timer callback that started before Wi-Fi ownership was published may
     * already have selected the fallback-signal path. Join those callbacks
     * before freeing the semaphore. With the lifecycle lock held and Wi-Fi
     * ownership non-zero, callbacks that start afterwards use Wi-Fi IPC. */
    while (atomic_load(&eloop_timer_callbacks) != 0) {
        vTaskDelay(1);
    }

    if (eloop.fallback_signal) {
        os_semphr_delete(eloop.fallback_signal);
        eloop.fallback_signal = NULL;
    }
}

static void eloop_run_timer(void *args)
{
    atomic_fetch_add(&eloop_timer_callbacks, 1);

    /* A callback can already be dispatched when last-user teardown disarms
     * the one-shot timer. Callbacks that start after DESTROYING is published
     * must not touch lifecycle-owned resources. */
    if (!eloop_is_running()) {
        goto out;
    }
#ifdef CONFIG_TESTING_OPTIONS
    wpa_printf(MSG_INFO, "ELOOP_TEST: timer fired wifi=%u eth=%u signal=%p",
               atomic_load(&eloop_wifi_users), atomic_load(&eloop_eth_users),
               eloop.fallback_signal);
#endif

#if CONFIG_ESP_WIFI_ENABLED || CONFIG_ESP_HOST_WIFI_ENABLED
    if (atomic_load(&eloop_wifi_users) > 0) {
        /* Wi-Fi callbacks must run in pptask context. */
        uint32_t generation = atomic_load(&eloop_generation);
        wifi_ipc_config_t cfg = {
            .fn = eloop_run_wrapper,
            .arg = &generation,
            .arg_size = sizeof(generation),
        };
        int ret = esp_wifi_ipc_internal(&cfg, false);
        if (ret == 0) {
            goto out;
        }

        /* The one-shot OS timer has already fired. If pptask rejects the
         * asynchronous IPC request, keep the eloop timeout queued and retry
         * the dispatch instead of silently stranding all future timeouts. */
        wpa_printf(MSG_ERROR, "ELOOP: Wi-Fi IPC dispatch failed: %d", ret);
        if (atomic_load(&eloop_wifi_users) > 0) {
            ELOOP_LOCK();
            if (eloop_is_running() && atomic_load(&eloop_wifi_users) > 0) {
                ELOOP_TIMER_ARM_MS(1);
            }
            ELOOP_UNLOCK();
            goto out;
        }
        /* Wi-Fi may have been torn down concurrently with the failed IPC.
         * Fall through to the Ethernet dispatcher selected by that handoff. */
    }
#endif
    if (eloop.fallback_signal) {
        /* Ethernet-only operation is serialized in a dedicated task. */
        os_semphr_give(eloop.fallback_signal);
    } else {
        wpa_printf(MSG_ERROR, "ELOOP: no dispatcher available");
    }

out:
    atomic_fetch_sub(&eloop_timer_callbacks, 1);
    (void)args;
}

static int eloop_reset_state_locked(void)
{
#ifdef CONFIG_TESTING_OPTIONS
    /* Inject first-user construction faults before publishing RUNNING.
     * Both paths must leave the caller's resource rollback reachable. */
    if (atomic_exchange(&s_test_fail_timer_entry_alloc, false) ||
            atomic_exchange(&s_test_fail_timer_create, false)) {
        return -1;
    }
#endif
    atomic_fetch_add(&eloop_generation, 1);
    os_memset(&eloop, 0, sizeof(eloop));
    dl_list_init(&eloop.timeout);
    ELOOP_TIMER_DISARM();
    if (os_freertos_timer_setfn(&eloop.eloop_timer,
                                (ETSTimerFunc *)eloop_run_timer, NULL) != 0) {
        /* Keep STOPPED published; callers must not register timeouts until
         * the underlying transport-neutral timer is guaranteed to exist. */
        wpa_printf(MSG_ERROR, "ELOOP: failed to create backing OS timer");
        return -1;
    }
    atomic_store(&eloop.dispatch_count, 0);
    /* eloop_dispatch_busy deliberately survives lifecycle reset. A queued
     * stale Wi-Fi IPC wrapper may still own the dispatcher lock; generation
     * checking makes that work a no-op, and the next lifecycle must wait for
     * the wrapper to release the lock rather than force-unlocking it. */
    atomic_store(&eloop.fallback_task_running, false);
    atomic_store(&eloop.state, ELOOP_STATE_RUNNING);
    return 0;
}

static int eloop_init_common(bool ethernet)
{
#ifdef ELOOP_DEBUG
    bool initialized = false;
#endif
    atomic_uint *users = ethernet ? &eloop_eth_users : &eloop_wifi_users;
    bool wifi_dispatch_handoff = false;
    bool fresh_data_lock = false;

    eloop_lifecycle_lock();

    /* Wi-Fi has one logical supplicant owner. Preserve eloop_init()'s historic
     * idempotency instead of turning repeated Wi-Fi init into an unbalanced
     * reference that a single eloop_destroy() cannot release. */
    if (!ethernet && atomic_load(&eloop_wifi_users) > 0) {
        int current_state = atomic_load(&eloop.state);
        eloop_lifecycle_unlock();
        return current_state == ELOOP_STATE_RUNNING ? 0 : -1;
    }

    /* Publish first Wi-Fi ownership only after any Ethernet fallback dispatch
     * already in progress has completed. Once wifi_users becomes nonzero,
     * queued fallback wakes are forwarded to pptask instead of running here. */
    if (!ethernet && eloop_data_lock &&
            atomic_load(&eloop.state) == ELOOP_STATE_RUNNING &&
            atomic_load(&eloop_wifi_users) == 0 &&
            atomic_load(&eloop_eth_users) > 0) {
        eloop_dispatch_lock();
        wifi_dispatch_handoff = true;
    }

    atomic_fetch_add(users, 1);
#ifdef CONFIG_TESTING_OPTIONS
    wpa_printf(MSG_INFO, "ELOOP_TEST: init ethernet=%d wifi=%u eth=%u state=%d",
               ethernet, atomic_load(&eloop_wifi_users), atomic_load(&eloop_eth_users),
               atomic_load(&eloop.state));
#endif

    if (eloop_data_lock) {
        int current_state = atomic_load(&eloop.state);

        if (current_state == ELOOP_STATE_RUNNING) {
            /* Reserve Ethernet's dispatcher while initialization can still
             * report failure. In Wi-Fi-first coexistence this avoids deferring
             * task/semaphore allocation until the final Wi-Fi owner leaves,
             * where an allocation failure would otherwise strand live
             * Ethernet eloop timers with no executor. */
            if ((ethernet || atomic_load(&eloop_wifi_users) == 0) &&
                    eloop_ensure_fallback_task_locked() < 0) {
                atomic_fetch_sub(users, 1);
                if (wifi_dispatch_handoff) {
                    eloop_dispatch_unlock();
                }
                eloop_lifecycle_unlock();
                return -1;
            }
            if (wifi_dispatch_handoff) {
                eloop_dispatch_unlock();
            }
            eloop_lifecycle_unlock();
            return 0;
        }
        if (current_state == ELOOP_STATE_DESTROYING) {
            atomic_fetch_sub(users, 1);
            if (wifi_dispatch_handoff) {
                eloop_dispatch_unlock();
            }
            eloop_lifecycle_unlock();
            return -1;
        }

        if (wifi_dispatch_handoff) {
            eloop_dispatch_unlock();
            wifi_dispatch_handoff = false;
        }

        /* A stale Wi-Fi IPC wrapper may still be queued from the stopped
         * lifecycle. Serialize the generation bump + RUNNING publication with
         * the dispatch gate so an old wrapper cannot observe its old
         * generation and the new RUNNING state in separate reads and enter
         * the new lifecycle. */
        eloop_dispatch_lock();
        ELOOP_LOCK();
        int reset_ret = eloop_reset_state_locked();
        ELOOP_UNLOCK();
        eloop_dispatch_unlock();
        if (reset_ret != 0) {
            atomic_fetch_sub(users, 1);
            eloop_lifecycle_unlock();
            return -1;
        }
#ifdef ELOOP_DEBUG
        initialized = true;
#endif
    } else {
        eloop_data_lock = os_recursive_mutex_create();
        if (!eloop_data_lock) {
            atomic_fetch_sub(users, 1);
            wpa_printf(MSG_ERROR, "failed to create eloop data lock");
            eloop_lifecycle_unlock();
            return -1;
        }
        fresh_data_lock = true;

        ELOOP_LOCK();
        int reset_ret = eloop_reset_state_locked();
        ELOOP_UNLOCK();
        if (reset_ret != 0) {
            /* This was a fresh allocator-owned mutex. Unpublish it so a
             * later Ethernet init can allocate and retry cleanly. */
            os_mutex_delete(eloop_data_lock);
            eloop_data_lock = NULL;
            atomic_fetch_sub(users, 1);
            eloop_lifecycle_unlock();
            return -1;
        }
#ifdef ELOOP_DEBUG
        initialized = true;
#endif
    }

    if (atomic_load(&eloop_wifi_users) == 0 &&
            eloop_ensure_fallback_task_locked() < 0) {
        atomic_fetch_sub(users, 1);
        atomic_store(&eloop.state, ELOOP_STATE_STOPPED);
        /* The fallback task is a mandatory part of first-user Ethernet
         * construction. A failed init must release the already-created
         * OS timer, not strand it until a hypothetical later retry. */
        ELOOP_TIMER_DONE();
        if (fresh_data_lock) {
            os_mutex_delete(eloop_data_lock);
            eloop_data_lock = NULL;
        }
        if (wifi_dispatch_handoff) {
            eloop_dispatch_unlock();
        }
        eloop_lifecycle_unlock();
        return -1;
    }

    if (wifi_dispatch_handoff) {
        eloop_dispatch_unlock();
    }
    eloop_lifecycle_unlock();
#ifdef ELOOP_DEBUG
    if (initialized) {
        wpa_printf(MSG_DEBUG, "ELOOP: initialized");
    }
#endif
    return 0;
}

int eloop_init(void)
{
    return eloop_init_common(false);
}

int eloop_init_ethernet(void)
{
    return eloop_init_common(true);
}
#else
static int eloop_run_wrapper(void *data)
{
    eloop_run();
    return 0;
}

static void eloop_run_timer(void *args)
{
    /* Execute timers in pptask context to make it thread safe */
    wifi_ipc_config_t cfg;

    cfg.fn = eloop_run_wrapper;
    cfg.arg = NULL;
    cfg.arg_size = 0;
    esp_wifi_ipc_internal(&cfg, false);
}

static void eloop_reset_state_locked(void)
{
    os_memset(&eloop, 0, sizeof(eloop));
    dl_list_init(&eloop.timeout);
    ELOOP_TIMER_DISARM();
    os_timer_setfn(&eloop.eloop_timer, (ETSTimerFunc *)eloop_run_timer, NULL);
    atomic_store(&eloop.dispatch_count, 0);
    atomic_store(&eloop.state, ELOOP_STATE_RUNNING);
}

int eloop_init(void)
{
#ifdef ELOOP_DEBUG
    bool initialized = false;
#endif

    eloop_lifecycle_lock();
    if (eloop_data_lock) {
        int current_state = atomic_load(&eloop.state);

        if (current_state == ELOOP_STATE_RUNNING) {
            eloop_lifecycle_unlock();
            return 0;
        }
        if (current_state == ELOOP_STATE_DESTROYING) {
            eloop_lifecycle_unlock();
            return -1;
        }

        ELOOP_LOCK();
        eloop_reset_state_locked();
        ELOOP_UNLOCK();
#ifdef ELOOP_DEBUG
        initialized = true;
#endif
    } else {
        eloop_data_lock = os_recursive_mutex_create();
        if (!eloop_data_lock) {
            wpa_printf(MSG_ERROR, "failed to create eloop data lock");
            eloop_lifecycle_unlock();
            return -1;
        }

        ELOOP_LOCK();
        eloop_reset_state_locked();
        ELOOP_UNLOCK();
#ifdef ELOOP_DEBUG
        initialized = true;
#endif
    }
    eloop_lifecycle_unlock();
#ifdef ELOOP_DEBUG
    if (initialized) {
        wpa_printf(MSG_DEBUG, "ELOOP: initialized");
    }
#endif
    return 0;
}
#endif /* CONFIG_ESP_SUPPLICANT_SHARED_ELOOP */

#ifdef ELOOP_DEBUG
int eloop_register_timeout_debug(unsigned int secs, unsigned int usecs,
                                 eloop_timeout_handler handler, void *eloop_data,
                                 void *user_data, const char *func, int line)
#else
int eloop_register_timeout(unsigned int secs, unsigned int usecs,
                           eloop_timeout_handler handler,
                           void *eloop_data, void *user_data)
#endif
{
    struct eloop_timeout *timeout;
#ifdef ELOOP_DEBUG
    int count = 0;
#endif

    if (!eloop_is_running()) {
        return -1;
    }

#ifdef ELOOP_DEBUG
    timeout = eloop_timeout_alloc(func, line);
#else
    timeout = eloop_timeout_alloc();
#endif
    if (!timeout) {
        return -1;
    }

    if (eloop_get_abs_timeout(secs, usecs, &timeout->time) < 0) {
        wpa_printf(MSG_DEBUG,
                   "ELOOP: Too long timeout (secs=%u usecs=%u) to ever happen - ignore it",
                   secs, usecs);
        eloop_timeout_put(timeout);
        return -1;
    }

    timeout->eloop_data = eloop_data;
    timeout->user_data = user_data;
    timeout->handler = handler;
    /* Destroy callbacks must be explicitly opt-in to avoid side effects during teardown. */
    timeout->destroy_handler = NULL;

    ELOOP_LOCK();
    if (!eloop_is_running()) {
        ELOOP_UNLOCK();
        eloop_timeout_put(timeout);
        return -1;
    }
#ifdef ELOOP_DEBUG
    count = eloop_insert_timeout_locked(timeout);
    wpa_printf(MSG_DEBUG, "ELOOP: Added timer from %s:%d to call %p, current order=%d",
               timeout->func_name, timeout->line, timeout->handler, count);
#else
    eloop_insert_timeout_locked(timeout);
#endif
    eloop_arm_next_locked();
    ELOOP_UNLOCK();

    return 0;
}

#ifdef ELOOP_DEBUG
int eloop_register_timeout_blocking_debug(eloop_blocking_timeout_handler handler,
                                          void *eloop_data, void *user_data,
                                          const char *func, int line)
#else
int eloop_register_timeout_blocking(eloop_blocking_timeout_handler handler,
                                    void *eloop_data, void *user_data)
#endif
{
    struct eloop_timeout *timeout;
#ifdef ELOOP_DEBUG
    int count = 0;
#endif
    int ret;

    if (!eloop_is_running()) {
        return -1;
    }

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    /* Direct WPA callbacks are guaranteed to execute on the Wi-Fi task, and
     * eloop callbacks execute while the dispatcher gate is owned. Blocking in
     * either context would wait for the same executor and deadlock.
     * current_task_is_wifi_task() is only usable once Wi-Fi is initialized. */
    if (eloop_dispatch_owned_by_current() ||
            (atomic_load(&eloop_wifi_users) > 0 && current_task_is_wifi_task())) {
        wpa_printf(MSG_ERROR, "ELOOP: blocking timeout requested from dispatcher task");
        return -1;
    }
#else
    if (current_task_is_wifi_task()) {
        assert(false);
        return -1;
    }
#endif

#ifdef ELOOP_DEBUG
    timeout = eloop_timeout_alloc(func, line);
#else
    timeout = eloop_timeout_alloc();
#endif
    if (!timeout) {
        return -1;
    }

    if (eloop_get_abs_timeout(0, 0, &timeout->time) < 0) {
        eloop_timeout_put(timeout);
        return -1;
    }

    timeout->eloop_data = eloop_data;
    timeout->user_data = user_data;
    timeout->blocking_handler = handler;
    timeout->blocking = true;
    timeout->sync_semph = eloop_sync_sem_create();
    if (!timeout->sync_semph) {
        wpa_printf(MSG_INFO, "ELOOP: sync semphr not available");
        eloop_timeout_put(timeout);
        return -1;
    }

    /* Keep one ref for the waiting caller and one ref for eloop ownership. */
    eloop_timeout_get(timeout);

    ELOOP_LOCK();
    if (!eloop_is_running()) {
        ELOOP_UNLOCK();
        /* Drop both refs: caller-held ref + eloop-owned ref acquired above. */
        eloop_timeout_put(timeout);
        eloop_timeout_put(timeout);
        return -1;
    }
#ifdef ELOOP_DEBUG
    count = eloop_insert_timeout_locked(timeout);
    wpa_printf(MSG_DEBUG, "ELOOP: Added blocking timer from %s:%d to call %p, current order=%d",
               timeout->func_name, timeout->line, timeout->blocking_handler, count);
#else
    eloop_insert_timeout_locked(timeout);
#endif
    eloop_arm_next_locked();
    ELOOP_UNLOCK();

#ifdef ELOOP_DEBUG
    eloop_debug_log_timeout("waiting on", timeout, NULL);
#endif
    os_semphr_take(timeout->sync_semph, OS_BLOCK);
    ret = timeout->ret;
#ifdef ELOOP_DEBUG
    wpa_printf(MSG_DEBUG, "ELOOP: blocking timer scheduled by %s:%d completed with ret=%d",
               timeout->func_name, timeout->line, ret);
#endif
    eloop_timeout_put(timeout);
    return ret;
}

#ifdef ELOOP_DEBUG
int eloop_cancel_timeout_debug(eloop_timeout_handler handler, void *eloop_data,
                               void *user_data, const char *func, int line)
#else
int eloop_cancel_timeout(eloop_timeout_handler handler,
                         void *eloop_data, void *user_data)
#endif
{
    struct dl_list removed;
    struct eloop_timeout *timeout, *prev;
    int removed_count = 0;

    if (!eloop_data_lock) {
        return 0;
    }

    dl_list_init(&removed);

    ELOOP_LOCK();
    dl_list_for_each_safe(timeout, prev, &eloop.timeout,
                          struct eloop_timeout, list) {
        if (!eloop_timeout_matches(timeout, handler, eloop_data, user_data)) {
            continue;
        }

        dl_list_del(&timeout->list);
        dl_list_add_tail(&removed, &timeout->list);
        removed_count++;
    }
    if (removed_count) {
        eloop_arm_next_locked();
    }
    ELOOP_UNLOCK();

#ifdef ELOOP_DEBUG
    wpa_printf(MSG_DEBUG, "ELOOP: %s:%d removed timer handler=%p count=%d",
               func, line, handler, removed_count);
#endif

    eloop_release_timeout_list(&removed);
    return removed_count;
}

int eloop_cancel_timeout_one(eloop_timeout_handler handler,
                             void *eloop_data, void *user_data,
                             struct os_reltime *remaining)
{
    struct eloop_timeout *timeout, *prev, *removed = NULL;
    struct os_reltime now;

    if (!eloop_data_lock) {
        remaining->sec = remaining->usec = 0;
        return 0;
    }

    remaining->sec = remaining->usec = 0;
    if (eloop_get_reltime_now(&now) < 0) {
        return 0;
    }

    ELOOP_LOCK();
    dl_list_for_each_safe(timeout, prev, &eloop.timeout,
                          struct eloop_timeout, list) {
        if (!eloop_timeout_matches(timeout, handler, eloop_data, user_data)) {
            continue;
        }

        eloop_remaining(&timeout->time, &now, remaining);
        dl_list_del(&timeout->list);
        removed = timeout;
        eloop_arm_next_locked();
        break;
    }
    ELOOP_UNLOCK();

    if (removed) {
#ifdef ELOOP_DEBUG
        eloop_debug_log_timeout("removed single", removed, remaining);
#endif
        eloop_timeout_put(removed);
        return 1;
    }

    return 0;
}

int eloop_is_timeout_registered(eloop_timeout_handler handler,
                                void *eloop_data, void *user_data)
{
    struct eloop_timeout *timeout;
    int registered = 0;

    if (!eloop_data_lock) {
        return 0;
    }

    ELOOP_LOCK();
    dl_list_for_each(timeout, &eloop.timeout, struct eloop_timeout, list) {
        if (!eloop_timeout_matches(timeout, handler, eloop_data, user_data)) {
            continue;
        }

        registered = 1;
        break;
    }
    ELOOP_UNLOCK();

    return registered;
}

int eloop_deplete_timeout(unsigned int req_secs, unsigned int req_usecs,
                          eloop_timeout_handler handler, void *eloop_data,
                          void *user_data)
{
    struct os_reltime now, requested, remaining, new_time;
    struct eloop_timeout *timeout;
    int ret = -1;

    if (!eloop_data_lock) {
        return -1;
    }

    requested.sec = req_secs;
    requested.usec = req_usecs;

    ELOOP_LOCK();
    if (eloop_get_reltime_now(&now) < 0) {
        ELOOP_UNLOCK();
        return -1;
    }
    dl_list_for_each(timeout, &eloop.timeout, struct eloop_timeout, list) {
        if (!eloop_timeout_matches(timeout, handler, eloop_data, user_data)) {
            continue;
        }

        eloop_remaining(&timeout->time, &now, &remaining);
        ret = 0;
        if (os_reltime_before(&requested, &remaining)) {
            if (eloop_get_abs_timeout(requested.sec, requested.usec, &new_time) < 0) {
                ret = -1;
                break;
            }

            dl_list_del(&timeout->list);
            timeout->time = new_time;
            eloop_insert_timeout_locked(timeout);
            eloop_arm_next_locked();
            ret = 1;
#ifdef ELOOP_DEBUG
            eloop_debug_log_timeout("depleted", timeout, &requested);
#endif
        }
#ifdef ELOOP_DEBUG
        if (ret == 0) {
            eloop_debug_log_timeout("deplete left unchanged", timeout, &remaining);
        }
#endif
        break;
    }
    ELOOP_UNLOCK();

#ifdef ELOOP_DEBUG
    if (ret == -1) {
        wpa_printf(MSG_DEBUG, "ELOOP: deplete could not find timer fn:%p eloop_data=%p user_data=%p",
                   handler, eloop_data, user_data);
    }
#endif
    return ret;
}

int eloop_replenish_timeout(unsigned int req_secs, unsigned int req_usecs,
                            eloop_timeout_handler handler, void *eloop_data,
                            void *user_data)
{
    struct os_reltime now, requested, remaining, new_time;
    struct eloop_timeout *timeout;
    int ret = -1;

    if (!eloop_data_lock) {
        return -1;
    }

    requested.sec = req_secs;
    requested.usec = req_usecs;

    ELOOP_LOCK();
    if (eloop_get_reltime_now(&now) < 0) {
        ELOOP_UNLOCK();
        return -1;
    }
    dl_list_for_each(timeout, &eloop.timeout, struct eloop_timeout, list) {
        if (!eloop_timeout_matches(timeout, handler, eloop_data, user_data)) {
            continue;
        }

        eloop_remaining(&timeout->time, &now, &remaining);
        ret = 0;
        if (os_reltime_before(&remaining, &requested)) {
            if (eloop_get_abs_timeout(requested.sec, requested.usec, &new_time) < 0) {
                ret = -1;
                break;
            }

            dl_list_del(&timeout->list);
            timeout->time = new_time;
            eloop_insert_timeout_locked(timeout);
            eloop_arm_next_locked();
            ret = 1;
#ifdef ELOOP_DEBUG
            eloop_debug_log_timeout("replenished", timeout, &requested);
#endif
        }
#ifdef ELOOP_DEBUG
        if (ret == 0) {
            eloop_debug_log_timeout("replenish left unchanged", timeout, &remaining);
        }
#endif
        break;
    }
    ELOOP_UNLOCK();

#ifdef ELOOP_DEBUG
    if (ret == -1) {
        wpa_printf(MSG_DEBUG, "ELOOP: replenish could not find timer fn:%p eloop_data=%p user_data=%p",
                   handler, eloop_data, user_data);
    }
#endif
    return ret;
}

void eloop_run(void)
{
    if (!eloop_is_running()) {
        return;
    }

    while (eloop_is_running()) {
        struct eloop_timeout *timeout;
        struct os_reltime now;

        ELOOP_LOCK();
        if (!eloop_is_running()) {
            ELOOP_UNLOCK();
            break;
        }

        if (dl_list_empty(&eloop.timeout)) {
            ELOOP_TIMER_DISARM();
            ELOOP_UNLOCK();
            break;
        }

        timeout = dl_list_first(&eloop.timeout, struct eloop_timeout, list);
        if (eloop_get_reltime_now(&now) < 0) {
            eloop_arm_next_locked();
            ELOOP_UNLOCK();
            break;
        }
        if (os_reltime_before(&now, &timeout->time)) {
#ifdef ELOOP_DEBUG
            struct os_reltime remaining;

            eloop_remaining(&timeout->time, &now, &remaining);
            eloop_debug_log_timeout("not ready, deferring", timeout, &remaining);
#endif
            eloop_arm_next_locked();
            ELOOP_UNLOCK();
            break;
        }

        dl_list_del(&timeout->list);
        atomic_fetch_add(&eloop.dispatch_count, 1);
        ELOOP_UNLOCK();

        if (timeout->blocking) {
#ifdef ELOOP_DEBUG
            wpa_printf(MSG_DEBUG, "ELOOP: Running blocking timer fn:%p scheduled by %s:%d",
                       timeout->blocking_handler, timeout->func_name, timeout->line);
#endif
            eloop_finish_blocking_timeout(timeout,
                                          timeout->blocking_handler(timeout->eloop_data,
                                                                    timeout->user_data));
        } else {
#ifdef ELOOP_DEBUG
            wpa_printf(MSG_DEBUG, "ELOOP: Running timer fn:%p scheduled by %s:%d",
                       timeout->handler, timeout->func_name, timeout->line);
#endif
            eloop_run_async_timeout(timeout, timeout->handler);
        }

        atomic_fetch_sub(&eloop.dispatch_count, 1);
    }
}

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
void eloop_wait_for_callbacks(void)
{
    while (atomic_load(&eloop.dispatch_count) != 0) {
        vTaskDelay(1);
    }
}

void eloop_dispatch_acquire(void)
{
    eloop_dispatch_lock();
}

bool eloop_dispatch_is_current(void)
{
    return eloop_dispatch_owned_by_current();
}

void eloop_dispatch_release(void)
{
    eloop_dispatch_unlock();
}

/*
 * Drop one owner with the lifecycle lock held. Returns true when that was the
 * last owner and the loop itself must be destroyed.
 */
static bool eloop_release_owner_locked(bool ethernet)
{
    atomic_uint *users = ethernet ? &eloop_eth_users : &eloop_wifi_users;
    if (atomic_load(users) == 0) {
        return false;
    }

    /* When the final Wi-Fi owner leaves while Ethernet remains, construct the
     * fallback dispatcher before publishing wifi_users == 0. Otherwise an
     * already-fired OS timer can observe Ethernet ownership in the small
     * window where no fallback semaphore/task exists and lose the wakeup. */
    bool wifi_to_eth_handoff = !ethernet &&
                               atomic_load(&eloop_wifi_users) == 1 &&
                               atomic_load(&eloop_eth_users) > 0;
    bool fallback_ready = false;
    bool wifi_dispatch_handoff = false;
    if (wifi_to_eth_handoff) {
        fallback_ready = eloop_ensure_fallback_task_locked() == 0;
        if (!fallback_ready) {
            wpa_printf(MSG_ERROR, "ELOOP: Ethernet fallback dispatcher unavailable");
        }

        /*
         * Serialize publication of wifi_users == 0 with Wi-Fi dispatch.
         * A wrapper that already passed its Wi-Fi-owner check finishes before
         * the transition; wrappers queued behind this gate observe zero and
         * leave the pending timeout for the Ethernet fallback dispatcher.
         */
        eloop_dispatch_lock();
        wifi_dispatch_handoff = true;
    }

    atomic_fetch_sub(users, 1);

    if (atomic_load(&eloop_wifi_users) + atomic_load(&eloop_eth_users) > 0) {
        if (atomic_load(&eloop_wifi_users) == 0) {
            if (!wifi_to_eth_handoff) {
                fallback_ready = eloop_ensure_fallback_task_locked() == 0;
                if (!fallback_ready) {
                    wpa_printf(MSG_ERROR, "ELOOP: Ethernet fallback dispatcher unavailable");
                }
            }
            if (fallback_ready && eloop.fallback_signal) {
                /* Wi-Fi may have stopped after the one-shot OS timer handed
                 * dispatch to pptask. Wake Ethernet immediately so pending
                 * eloop timeouts are processed/re-armed even if that IPC is
                 * discarded during Wi-Fi teardown. */
                os_semphr_give(eloop.fallback_signal);
            }
        } else if (ethernet && atomic_load(&eloop_eth_users) == 0) {
            /* The fallback dispatcher belongs to Ethernet. Do not retain its
             * task, stack, semaphore, or periodic wakeups after the last
             * Ethernet owner leaves while Wi-Fi keeps the shared eloop alive.
             * The lifecycle lock prevents a new Ethernet owner from arriving
             * until the old fallback task has exited and its signal is freed. */
            eloop_stop_fallback_task_locked();
        }
        if (wifi_dispatch_handoff) {
            eloop_dispatch_unlock();
        }
        return false;
    }

    return true;
}

static bool eloop_has_active_work(void)
{
    return atomic_load(&eloop.dispatch_count) != 0 ||
           atomic_load(&eloop.fallback_task_running) ||
           atomic_load(&eloop_timer_callbacks) != 0;
}

static void eloop_destroy_common(bool ethernet)
#else
static bool eloop_has_active_work(void)
{
    return atomic_load(&eloop.dispatch_count) != 0;
}

void eloop_destroy(void)
#endif /* CONFIG_ESP_SUPPLICANT_SHARED_ELOOP */
{
    struct dl_list pending_timeouts;
    struct dl_list pending_waiters;
    struct eloop_timeout *timeout, *prev;
    uint32_t wait_loops = 0;
    const uint32_t wait_step_ms = 100;
    const uint32_t wait_warn_loops = 5000 / wait_step_ms;
    int old_state;
#ifdef ELOOP_DEBUG
    int async_count = 0;
    int blocking_count = 0;
#endif

    eloop_lifecycle_lock();
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    if (!eloop_release_owner_locked(ethernet)) {
        eloop_lifecycle_unlock();
        return;
    }
#endif
    if (!eloop_data_lock) {
        eloop_lifecycle_unlock();
        return;
    }

    old_state = atomic_exchange(&eloop.state, ELOOP_STATE_DESTROYING);
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    if (eloop.fallback_signal) {
        os_semphr_give(eloop.fallback_signal);
    }
#endif
    if (old_state == ELOOP_STATE_STOPPED) {
        atomic_store(&eloop.state, ELOOP_STATE_STOPPED);
        eloop_lifecycle_unlock();
        return;
    }
    if (old_state == ELOOP_STATE_DESTROYING) {
        eloop_lifecycle_unlock();
        return;
    }

#ifdef ELOOP_DEBUG
    wpa_printf(MSG_DEBUG, "ELOOP: destroy requested");
#endif
    dl_list_init(&pending_timeouts);
    dl_list_init(&pending_waiters);

    ELOOP_LOCK();
    ELOOP_TIMER_DISARM();
    dl_list_for_each_safe(timeout, prev, &eloop.timeout, struct eloop_timeout, list) {
#ifdef ELOOP_DEBUG
        struct os_reltime now, remaining;

        if (eloop_get_reltime_now(&now) < 0) {
            remaining.sec = 0;
            remaining.usec = 0;
        } else {
            eloop_remaining(&timeout->time, &now, &remaining);
        }
        wpa_printf(MSG_INFO, "ELOOP: remaining timeout: %llu.%06d eloop_data=%p user_data=%p handler=%p",
                   remaining.sec, remaining.usec, timeout->eloop_data,
                   timeout->user_data, timeout->handler);
#endif
        dl_list_del(&timeout->list);
        if (timeout->blocking) {
#ifdef ELOOP_DEBUG
            blocking_count++;
            eloop_debug_log_timeout("moving pending destroy-time", timeout, NULL);
#endif
            dl_list_add_tail(&pending_waiters, &timeout->list);
        } else {
#ifdef ELOOP_DEBUG
            async_count++;
            eloop_debug_log_timeout("moving pending destroy-time", timeout, NULL);
#endif
            dl_list_add_tail(&pending_timeouts, &timeout->list);
        }
    }
    ELOOP_UNLOCK();

#ifdef ELOOP_DEBUG
    wpa_printf(MSG_DEBUG, "ELOOP: waiting for %u in-flight dispatches before destroy",
               atomic_load(&eloop.dispatch_count));
#endif
    while (eloop_has_active_work()) {
        if (++wait_loops >= wait_warn_loops) {
            wpa_printf(MSG_ERROR,
                       "ELOOP: destroy still waiting for %u in-flight dispatches after %u ms",
                       atomic_load(&eloop.dispatch_count), wait_warn_loops * wait_step_ms);
            wait_loops = 0;
        }
        vTaskDelay(wait_step_ms / portTICK_PERIOD_MS);
    }

#ifdef ELOOP_DEBUG
    wpa_printf(MSG_DEBUG, "ELOOP: destroy draining %d async timers and %d blocking waiters",
               async_count, blocking_count);
#endif
    eloop_fail_blocking_timeout_list(&pending_waiters);
    eloop_run_destroy_timeout_list(&pending_timeouts);

    ELOOP_TIMER_DISARM();
    ELOOP_TIMER_DONE();

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    if (eloop.fallback_signal) {
        os_semphr_delete(eloop.fallback_signal);
        eloop.fallback_signal = NULL;
    }
#endif

    ELOOP_LOCK();
    os_memset(&eloop, 0, sizeof(eloop));
    dl_list_init(&eloop.timeout);
    ELOOP_UNLOCK();
    eloop_lifecycle_unlock();
#ifdef ELOOP_DEBUG
    wpa_printf(MSG_DEBUG, "ELOOP: destroyed");
#endif
}

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
void eloop_destroy(void)
{
    eloop_destroy_common(false);
}

void eloop_destroy_ethernet(void)
{
    eloop_destroy_common(true);
}
#endif /* CONFIG_ESP_SUPPLICANT_SHARED_ELOOP */
