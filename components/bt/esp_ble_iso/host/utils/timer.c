/*
 * SPDX-FileCopyrightText: 2016 Intel Corporation
 * SPDX-FileCopyrightText: 2016 Wind River Systems, Inc.
 * SPDX-FileContributor: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <assert.h>

#include "esp_timer.h"

#include <zephyr/kernel.h>
#include <zephyr/autoconf.h>
#include <zephyr/toolchain.h>
#include <zephyr/logging/log.h>

#include "common/host.h"

LOG_MODULE_REGISTER(ISO_TIMER, CONFIG_BT_ISO_LOG_LEVEL);

/* Generation tokens are unique across all works, so a timer event still queued on
 * iso_task never matches a later arming, even after the work is reset (deinit or a
 * memset by its owner) and initialized again. Never 0: that is the value of a reset
 * work, and an event carrying it is dropped. */
static uint32_t timer_gen;

static uint32_t timer_gen_next(void)
{
    uint32_t gen = __atomic_add_fetch(&timer_gen, 1U, __ATOMIC_RELAXED);

    if (gen == 0U) {
        gen = __atomic_add_fetch(&timer_gen, 1U, __ATOMIC_RELAXED);
    }

    return gen;
}

/* gen is the token iso_timer_cb() posts and bt_le_timer_handle_event() checks before
 * it reads timeout_us: publish it last, invalidate it first.
 * timeout_us: absolute deadline of a one-shot arming, 0 for a periodic one. */
static void timer_work_arm(struct k_work *work, int64_t timeout_us)
{
    work->timeout_us = timeout_us;
    __atomic_store_n(&work->gen, timer_gen_next(), __ATOMIC_RELAXED);
}

static void timer_work_disarm(struct k_work *work)
{
    __atomic_store_n(&work->gen, 0U, __ATOMIC_RELAXED);
    work->timeout_us = 0;
}

static void iso_timer_cb(void *arg)
{
    struct k_work *work = arg;
    int err;

    BT_LE_ASSERT(work);

    /* No asserts: a cancel/deinit may clear the work meanwhile; gen drops the event. */
    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_TIMER_EVENT, work,
                              __atomic_load_n(&work->gen, __ATOMIC_RELAXED));
    if (err) {
        ISO_POST_FAIL_LOG(err, "TimerCbPostFail[%d]", err);
    }
}

int k_work_submit(struct k_work *work)
{
    BT_LE_ASSERT(work);

    if (work->handler == NULL) {
        LOG_WRN("TimerSubmitHdlrNull");
        return -EINVAL;
    }

    work->handler(work);

    return 0;
}

bool k_work_is_pending(struct k_work *work)
{
    bool is_pending;

    BT_LE_ASSERT(work);

    if (work->handler == NULL) {
        LOG_WRN("TimerIsPendingHdlrNull");
        return false;
    }

    is_pending = (work->timer ? esp_timer_is_active(work->timer) : false);

    LOG_DBG("TimerIsPendingRet[%s]", is_pending ? "Is" : "Not");

    return is_pending;
}

void k_work_init(struct k_work *work, k_work_handler_t handler)
{
    BT_LE_ASSERT(work);

    /* Clear timer/timeout_us/gen too: callers must not have to zero-init */
    memset(work, 0, sizeof(*work));

    work->handler = handler;
}

struct k_work_delayable *k_work_delayable_from_work(struct k_work *work)
{
    BT_LE_ASSERT(work);
    return (struct k_work_delayable *)work;
}

void k_work_init_delayable(struct k_work_delayable *dwork,
                           k_work_handler_t handler)
{
    BT_LE_ASSERT(dwork);

    const esp_timer_create_args_t timer_args = {
        .callback = &iso_timer_cb,
        .arg = &dwork->work,
        .name = "IsoTimer",
    };
    int err;

    if (dwork->work.timer) {
        LOG_WRN("TimerInitAlreadyCreated");
        return;
    }

    err = esp_timer_create(&timer_args, (esp_timer_handle_t *)&dwork->work.timer);
    if (err) {
        LOG_ERR("TimerInitCreateFail[%d]", err);
        /* Reset handler so the object remains in a clean uninitialized state */
        dwork->work.handler = NULL;
        return;
    }

    dwork->work.handler = handler;
}

void k_work_deinit_delayable(struct k_work_delayable *dwork)
{
    int err;

    BT_LE_ASSERT(dwork);

    if (dwork->work.timer == NULL) {
        LOG_INF("TimerDeinitNotCreated");
        return;
    }

    timer_work_disarm(&dwork->work);

    if (bt_le_iso_task_is_current()) {
        /* Pooled dwork stays valid: gen/deadline checks drop a running callback's event.
         * Waiting could stall the iso task; esp_timer_delete() defers the free. */
        esp_timer_stop(dwork->work.timer);
    } else {
        /* The caller may free dwork next: wait for a running callback. */
        esp_timer_stop_blocking(dwork->work.timer, portMAX_DELAY);
    }

    err = esp_timer_delete(dwork->work.timer);
    if (err) {
        LOG_ERR("TimerDeinitDelFail[%d]", err);
        return;
    }

    memset(&dwork->work, 0, sizeof(dwork->work));
}

int k_work_cancel_delayable(struct k_work_delayable *dwork)
{
    BT_LE_ASSERT(dwork);

    if (dwork->work.timer == NULL) {
        LOG_INF("TimerCancelNotCreated");
        return -EINVAL;
    }

    /* Zero gen first: an in-flight callback's event is then dropped. */
    timer_work_disarm(&dwork->work);

    esp_timer_stop(dwork->work.timer);

    return 0;
}

bool k_work_cancel_delayable_sync(struct k_work_delayable *dwork,
                                  struct k_work_sync *sync)
{
    BT_LE_ASSERT(dwork);

    ARG_UNUSED(sync);

    if (dwork->work.timer == NULL) {
        LOG_INF("TimerCancelSyncNotCreated");
        return false;
    }

    timer_work_disarm(&dwork->work);

    esp_timer_stop(dwork->work.timer);

    /* TODO: check the return result */
    return false;
}

int k_work_schedule(struct k_work_delayable *dwork, k_timeout_t ms)
{
    int err;

    BT_LE_ASSERT(dwork);

    if (dwork->work.timer == NULL) {
        LOG_WRN("TimerSchNotCreated");
        return -EINVAL;
    }

    esp_timer_stop(dwork->work.timer);

    if (ms == K_NO_WAIT) {
        timer_work_disarm(&dwork->work);
        k_work_submit(&dwork->work);
        return 0;
    }

    /* Sample the deadline before arming so it never exceeds the real alarm time. */
    timer_work_arm(&dwork->work, esp_timer_get_time() + (int64_t)ms * 1000LL);

    err = esp_timer_start_once(dwork->work.timer, (uint64_t)ms * 1000ULL);
    if (err) {
        LOG_ERR("TimerSchStartFail[%d]", err);
        /* See k_work_schedule_periodic_us(). */
        timer_work_disarm(&dwork->work);
        return -EIO;
    }

    return 0;
}

int k_work_reschedule(struct k_work_delayable *dwork, k_timeout_t ms)
{
    int err;

    BT_LE_ASSERT(dwork);

    if (dwork->work.timer == NULL) {
        LOG_WRN("TimerReschNotCreated");
        return -EINVAL;
    }

    esp_timer_stop(dwork->work.timer);

    if (ms == K_NO_WAIT) {
        timer_work_disarm(&dwork->work);
        k_work_submit(&dwork->work);
        return 0;
    }

    /* Sample the deadline before arming so it never exceeds the real alarm time. */
    timer_work_arm(&dwork->work, esp_timer_get_time() + (int64_t)ms * 1000LL);

    err = esp_timer_start_once(dwork->work.timer, (uint64_t)ms * 1000ULL);
    if (err) {
        LOG_ERR("TimerReschStartFail[%d]", err);
        /* See k_work_schedule_periodic_us(). */
        timer_work_disarm(&dwork->work);
        return -EIO;
    }

    return 0;
}

int k_work_schedule_periodic_us(struct k_work_delayable *dwork, uint64_t period_us)
{
    int err;

    BT_LE_ASSERT(dwork);
    BT_LE_ASSERT(period_us > 0);

    if (dwork->work.timer == NULL) {
        LOG_WRN("TimerPeriodicNotCreated");
        return -EINVAL;
    }

    esp_timer_stop(dwork->work.timer);

    timer_work_arm(&dwork->work, 0);

    err = esp_timer_start_periodic(dwork->work.timer, period_us);
    if (err) {
        LOG_ERR("TimerPeriodicStartFail[%d]", err);
        /* Not paired with the arm: nothing runs, so invalidate gen. A running callback
         * of the previous arming (esp_timer_stop() does not wait) may post it. */
        timer_work_disarm(&dwork->work);
        return -EIO;
    }

    return 0;
}

int k_work_schedule_periodic(struct k_work_delayable *dwork, k_timeout_t period_ms)
{
    /* Sub-millisecond ISO SDU intervals (e.g. 7500, 8163, 10884 us) lose
     * precision when forced to whole milliseconds; callers that need the exact
     * interval should use k_work_schedule_periodic_us(). */
    return k_work_schedule_periodic_us(dwork, (uint64_t)period_ms * 1000);
}

k_timeout_t k_work_delayable_remaining_get(struct k_work_delayable *dwork)
{
    k_timeout_t timeout;
    int64_t delta_us;

    BT_LE_ASSERT(dwork);

    if (dwork->work.timer == NULL) {
        LOG_WRN("TimerRemainingNotCreated");
        return 0;
    }

    if (dwork->work.timeout_us == 0 ||
            !esp_timer_is_active(dwork->work.timer)) {
        LOG_DBG("TimerRemainingTimeoutZero");
        return 0;
    }

    delta_us = dwork->work.timeout_us - esp_timer_get_time();

    timeout = (delta_us > 0 ? (k_timeout_t)(delta_us / 1000) : 0);

    LOG_DBG("TimerRemaining[%u]", timeout);

    return timeout;
}

void bt_le_timer_handle_event(void *arg, size_t gen)
{
    struct k_work *work = arg;

    bt_le_host_lock();

    /* Drop the event if the work was re-armed or cancelled after it fired, or if the
     * callback read gen after a reset (0, which no arming uses) */
    if ((uint32_t)gen != 0U &&
            (uint32_t)gen == __atomic_load_n(&work->gen, __ATOMIC_RELAXED)) {
        if (work->timeout_us == 0) {
            /* Periodic arming: every tick carries the same gen. */
            k_work_submit(work);
        } else if (esp_timer_get_time() >= work->timeout_us) {
            /* One-shot. esp_timer_stop() does not wait for a running callback:
             *   1. callback of the previous arming starts
             *   2. k_work_reschedule() writes a new gen
             *   3. that callback reads and posts the new gen (early)
             *   4. the new arming expires and posts it again
             * 3 is dropped below as early; consume the arming so 4 runs once. */
            timer_work_disarm(work);
            k_work_submit(work);
        } else {
            /* Step 3 above: the real expiry is still to come. */
            LOG_DBG("TimerEvtEarly[%u]", (uint32_t)gen);
        }
    }

    bt_le_host_unlock();
}
