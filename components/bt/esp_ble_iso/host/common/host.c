/*
 * SPDX-FileCopyrightText: 2015-2016 Intel Corporation
 * SPDX-FileContributor: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zephyr/bluetooth/iso.h>

#include <../host/conn_internal.h>

#include "common/host.h"
#include "common/conn.h"
#include "common/app/gap.h"
#include "common/app/gatt.h"

#if CONFIG_BT_BLUEDROID_ENABLED
#include "bluedroid/gap.h"
#include "bluedroid/gatt.h"
#else
#include "nimble/gatt.h"
#endif

LOG_MODULE_REGISTER(ISO_HOST, CONFIG_BT_ISO_LOG_LEVEL);

static BT_ISO_CTRL_BSS_ATTR struct k_mutex host_mutex;
static BT_ISO_CTRL_BSS_ATTR bool host_initialized;
static BT_ISO_CTRL_BSS_ATTR bool host_stopping;
static BT_ISO_CTRL_BSS_ATTR bool host_init_claimed;

extern struct bt_conn iso_conns[CONFIG_BT_ISO_MAX_CHAN];

/* bt_le_host_lock() retries every HOST_LOCK_POLL_MS, logging LockFail with both
 * task names, and reboots once the wait reaches HOST_LOCK_ABORT_MS. Healthy
 * holds are microseconds, so 5s is unambiguous - and nothing else would notice:
 * both tasks are blocked rather than spinning, so idle keeps feeding the task
 * watchdog. Set HOST_LOCK_ABORT_MS 0 to keep a wedge alive for inspection. */
#define HOST_LOCK_POLL_MS   1000
#define HOST_LOCK_ABORT_MS  5000

#if HOST_LOCK_DEBUG
void bt_le_host_lock_debug(const char *func, int line)
#else /* HOST_LOCK_DEBUG */
void bt_le_host_lock(void)
#endif /* HOST_LOCK_DEBUG */
{
    /* LOG_DBG("%s: %d", func, line); */

    /* Never returns without the mutex: the caller's critical section would run
     * unprotected, trading a deadlock for silent state corruption, and this API
     * cannot report the failure anyway - it returns void, so every caller
     * proceeds as if it holds the mutex. Retries and warns instead, then
     * reboots - see HOST_LOCK_POLL_MS. */
    unsigned waited_ms = 0;

    while (k_mutex_lock(&host_mutex, HOST_LOCK_POLL_MS / portTICK_PERIOD_MS) != 0) {
        waited_ms += HOST_LOCK_POLL_MS;

        /* Usually an AB-BA inversion: two locks, two tasks, opposite orders.
         *
         *   iso_task: host_mutex held -> blocks on the application's lock
         *             (an app callback dispatched from under the mutex)
         *   app task: application's lock held -> blocks here on host_mutex
         *
         * Neither order is wrong by itself; the pair only deadlocks where the
         * two paths overlap, so it need not reproduce. k_mutex_lock's LockFail
         * on the line above names both tasks. */
        LOG_WRN("HostLockTimeout[%ums]", waited_ms);

#if HOST_LOCK_ABORT_MS
        if (waited_ms >= HOST_LOCK_ABORT_MS) {
            abort();
        }
#endif /* HOST_LOCK_ABORT_MS */
    }
}

int bt_le_host_lock_timeout(void)
{
    /* Permanent host_mutex: handle transitions NULL -> non-NULL once and is
     * never deleted, so checking handle before locking has no TOCTOU. */
    if (host_mutex.handle == NULL) {
        return -ESHUTDOWN;
    }

    /* The bounded variant, for callers that can report the failure upward - see
     * BT_LE_HOST_LOCK_OR_RETURN. Bounded by K_MUTEX_SHORT rather than
     * HOST_LOCK_ABORT_MS so that disabling the abort does not turn this into a
     * try-lock that fails on any contention. */
    if (k_mutex_lock(&host_mutex, K_MUTEX_SHORT) != 0) {
        return -EBUSY;
    }

    if (!host_initialized || host_stopping) {
        k_mutex_unlock(&host_mutex);
        return -ESHUTDOWN;
    }

    return 0;
}

/* Acquire host_mutex only while host is initialized and not stopping;
 * returns -ESHUTDOWN without holding the lock otherwise. */
int bt_le_host_lock_if_active(void)
{
    if (host_mutex.handle == NULL) {
        return -ESHUTDOWN;
    }

    bt_le_host_lock();

    if (!host_initialized || host_stopping) {
        bt_le_host_unlock();
        return -ESHUTDOWN;
    }

    return 0;
}

#if HOST_LOCK_DEBUG
void bt_le_host_unlock_debug(const char *func, int line)
#else /* HOST_LOCK_DEBUG */
void bt_le_host_unlock(void)
#endif /* HOST_LOCK_DEBUG */
{
    /* LOG_DBG("%s: %d", func, line); */

    /* Defense-in-depth: bt_le_host_lock never returns without the mutex,
     * so this branch is unreachable in normal flow. Keep the check to
     * catch any unbalanced unlock (callers releasing without prior lock).
     */
    if (xSemaphoreGetMutexHolder(host_mutex.handle) != xTaskGetCurrentTaskHandle()) {
        LOG_WRN("HostUnlockNotHolder");
        return;
    }

    k_mutex_unlock(&host_mutex);
}

bool bt_le_host_is_stopping(void)
{
    return host_stopping;
}

static size_t host_count_busy_locked(void)
{
    struct bt_iso_chan *chan;
    size_t busy = 0;

    /* Only what ISO created; the application's adv sets, sync and ACL are
     * dropped by bt_le_host_deinit() rather than blocked on. Counts every
     * offender so one attempt tells the caller the whole list. */
    for (size_t i = 0; i < ARRAY_SIZE(iso_conns); i++) {
        chan = iso_conns[i].iso.chan;
        if (chan && chan->state != BT_ISO_STATE_DISCONNECTED) {
            LOG_ERR("DeinitBusyIsoChan[%u][state=%u]", i, chan->state);
            busy++;
        }
    }

    busy += bt_iso_report_busy();

#if CONFIG_BT_NIMBLE_ENABLED
    busy += bt_le_nimble_gattc_db_report_busy();
    busy += bt_le_nimble_gatt_nrp_report_busy();
#endif /* CONFIG_BT_NIMBLE_ENABLED */

    return busy;
}

int bt_le_host_stop_begin(void)
{
    if (host_mutex.handle == NULL) {
        return -EINVAL;
    }

    /* Atomically re-check busy and close admission for new NimBLE GATT
     * procedures before stopping iso_task, eliminating check_idle -> deinit
     * TOCTOU while leaving iso_task intact if a busy check rejects deinit. */
    bt_le_host_lock();

    if (!host_initialized) {
        bt_le_host_unlock();
        return -EINVAL;
    }

    if (host_count_busy_locked() != 0) {
        bt_le_host_unlock();
        return -EBUSY;
    }

    host_stopping = true;

    bt_le_host_unlock();

    return 0;
}

void bt_le_host_stop_abort(void)
{
    if (host_mutex.handle == NULL) {
        return;
    }

    /* Call only if stopping iso_task failed while iso_task is still alive;
     * once iso_task has exited, admission must stay closed. */
    bt_le_host_lock();

    if (host_initialized) {
        host_stopping = false;
    }

    bt_le_host_unlock();
}

int bt_le_host_check_idle(void)
{
    size_t busy;

    if (host_mutex.handle == NULL) {
        return -EINVAL;
    }

    bt_le_host_lock();

    if (!host_initialized) {
        bt_le_host_unlock();
        return -EINVAL;
    }

    /* A prior deinit already passed stop_begin() and stopped iso_task, and
     * timed out waiting on an admitted poster: let the retry through so it
     * reaches bt_le_iso_task_deinit() to resume teardown instead of getting
     * stuck on a channel left CONNECTING by the exiting task. */
    if (bt_le_iso_task_teardown_pending()) {
        bt_le_host_unlock();
        return 0;
    }

    busy = host_count_busy_locked();

    bt_le_host_unlock();

    return busy ? -EBUSY : 0;
}

int bt_le_host_init(void)
{
    int err;

    LOG_DBG("HostInit");

    /* Claim init before touching host_mutex: two tasks entering with handle == NULL
     * would otherwise both run k_mutex_create() and the whole unlocked init body. */
    if (__atomic_exchange_n(&host_init_claimed, true, __ATOMIC_ACQ_REL)) {
        LOG_ERR("HostInitRace");
        return -EALREADY;
    }

    if (host_mutex.handle == NULL) {
        k_mutex_create(&host_mutex);
    }

    /* Still set after a failed deinit (it returns before clearing it), or on a
     * second init: refuse rather than reset what may still be in use. The caller
     * retries deinit until it succeeds, see bt_le_iso_task_deinit(). */
    bt_le_host_lock();

    if (host_initialized) {
        bt_le_host_unlock();
        LOG_ERR("HostInitNotDeinit");
        __atomic_store_n(&host_init_claimed, false, __ATOMIC_RELEASE);
        return -EALREADY;
    }

    host_stopping = true;

    bt_le_host_unlock();

    bt_le_conn_init();

    bt_le_gatt_init();

    bt_iso_state_init();

    err = bt_le_scan_init();
    if (err) {
        goto init_fail;
    }

#if CONFIG_BT_BLUEDROID_ENABLED
    err = bt_le_bluedroid_gap_init();
    if (err) {
        goto deinit_scan;
    }

    err = bt_le_bluedroid_gatt_init();
    if (err) {
        goto deinit_gatt;
    }
#else
    bt_le_nimble_gap_init();
    bt_le_nimble_gatt_init();
#endif /* CONFIG_BT_BLUEDROID_ENABLED */

    err = bt_le_iso_init();
    if (err) {
        goto deinit_gatt;
    }

    err = bt_le_iso_task_init();
    if (err) {
        goto deinit_iso;
    }

    bt_le_host_lock();
    host_stopping = false;
    host_initialized = true;
    bt_le_host_unlock();

    __atomic_store_n(&host_init_claimed, false, __ATOMIC_RELEASE);

    return 0;

deinit_iso:
    bt_le_iso_deinit();
deinit_gatt:
#if CONFIG_BT_BLUEDROID_ENABLED
    bt_le_bluedroid_gatt_deinit();
deinit_scan:
#endif /* CONFIG_BT_BLUEDROID_ENABLED */
    bt_le_scan_deinit();
init_fail:
    bt_le_host_lock();
    host_initialized = false;
    host_stopping = true;
    bt_le_host_unlock();

    __atomic_store_n(&host_init_claimed, false, __ATOMIC_RELEASE);

    return err;
}

int bt_le_host_deinit(void)
{
    int err;

    LOG_DBG("HostDeinit");

    if (host_mutex.handle == NULL) {
        return -EINVAL;
    }

    bt_le_host_lock();

    if (!host_initialized) {
        bt_le_host_unlock();
        return -EINVAL;
    }

    bt_le_host_unlock();

    /* bt_le_iso_task_deinit() closes GATT admission under host_lock before
     * stopping the task, so callers that invoke it directly (e.g. the BLE
     * Audio wrapper) share the same busy re-check and stop gate. Bail out
     * while the task is still alive rather than free state underneath it. */
    err = bt_le_iso_task_deinit();
    if (err) {
        return err;
    }

    bt_le_iso_deinit();
#if CONFIG_BT_BLUEDROID_ENABLED
    /* No gap_deinit: BTM_BleGapRegisterCallback refuses NULL, so the callback
     * stays. Harmless - task_post rejects once the task is gone. */
    bt_le_bluedroid_gatt_deinit();
#endif /* CONFIG_BT_BLUEDROID_ENABLED */
    bt_le_scan_deinit();

    /* Locked: NimBLE GATT callbacks walk gatt_db / client DB / NRP on the
     * NimBLE host task. Keep host_mutex permanently allocated so residual
     * NimBLE callbacks and post-deinit API calls synchronize on it safely. */
    bt_le_host_lock();

#if CONFIG_BT_NIMBLE_ENABLED
    bt_le_nimble_gatt_deinit();
#endif /* CONFIG_BT_NIMBLE_ENABLED */
    bt_le_gatt_deinit();

    host_initialized = false;
    host_stopping = true;

    bt_le_host_unlock();

    return 0;
}
