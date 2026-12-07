/******************************************************************************
 *
 *  Copyright (C) 2014 Google, Inc.
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "osi/allocator.h"
#include "osi/list.h"
#include "osi/mutex.h"
#include "osi/semaphore.h"
#include "osi/slist.h"
#include "osi/thread.h"

/* Keep stacks out of LP/RTC: it has no MALLOC_CAP_DMA, so requiring DMA skips it. */
#define OSI_THREAD_INTERNAL_STACK_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA)

struct work_item {
    osi_thread_func_t func;
    void *context;
    /* Called when the drain discards an undelivered item; NULL means the
     * context is not queue-owned. */
    osi_thread_free_cb_t free_cb;
};

struct work_queue {
    QueueHandle_t queue;
    size_t capacity;
};

struct osi_thread {
  TaskHandle_t thread_handle;           /*!< Store the thread object */
  int  thread_id;                       /*!< May for some OS, such as Linux */
  bool stop;
  bool delete_with_caps;                /*!< Task created via xTaskCreatePinnedToCoreWithCaps */
  uint8_t work_queue_num;               /*!< Work queue number */
  struct work_queue **work_queues;      /*!< Point to queue array, and the priority inverse array index */
  osi_sem_t work_sem;
  osi_sem_t stop_sem;
#if (CONFIG_BT_BLUEDROID_TASK_STACK_IN_EXT_MEM)
  StackType_t *stack;
  StaticTask_t *task;
#endif
};

struct osi_thread_start_arg {
  osi_thread_t *thread;
  osi_sem_t start_sem;
  int error;
};

struct osi_event_core {
    struct work_item item;
    osi_mutex_t lock;
    osi_thread_t *thread;
    size_t ref_count;
    uint8_t flags;
    uint8_t queue_idx;
};

struct osi_event {
    struct osi_event_core core;
};

struct osi_dynamic_event {
    struct osi_event_core core;
};

#define OSI_EVENT_FLAG_QUEUED        (1U << 0)
#define OSI_EVENT_FLAG_DELETING      (1U << 1)
#define OSI_EVENT_FLAG_RUNNING       (1U << 2)

#define OSI_EVENT_HAS_FLAG(event, flag) (((event)->flags & (flag)) != 0)
#define OSI_EVENT_SET_FLAG(event, flag) ((event)->flags |= (uint8_t)(flag))
#define OSI_EVENT_CLEAR_FLAG(event, flag) ((event)->flags &= (uint8_t)(~(flag)))

static const size_t DEFAULT_WORK_QUEUE_CAPACITY = 100;
static list_t *s_osi_session_event_list;
static list_t *s_osi_dynamic_event_list;
static osi_mutex_t s_osi_event_lock;

#if OSI_THREAD_DEBUG
static void osi_thread_run_item(osi_thread_t *thread, int wq_idx, struct work_item *item);
#endif

static void osi_thread_generic_event_handler(void *context);
static void osi_thread_generic_event_drain(void *context);

static void osi_event_lock(void)
{
    assert(s_osi_event_lock != NULL);
    osi_mutex_lock(&s_osi_event_lock, OSI_MUTEX_MAX_TIMEOUT);
}

static void osi_event_unlock(void)
{
    osi_mutex_unlock(&s_osi_event_lock);
}

static struct work_queue *osi_work_queue_create(size_t capacity)
{
    if (capacity == 0) {
        return NULL;
    }

    struct work_queue *wq = (struct work_queue *)osi_malloc(sizeof(struct work_queue));
    if (wq != NULL) {
        wq->queue = xQueueCreate(capacity, sizeof(struct work_item));
        if (wq->queue != 0) {
            wq->capacity = capacity;
            return wq;
        } else {
            osi_free(wq);
        }
    }

    return NULL;
}

static void osi_work_queue_delete(struct work_queue *wq)
{
    if (wq != NULL) {
        if (wq->queue != 0) {
            vQueueDelete(wq->queue);
        }
        wq->queue = 0;
        wq->capacity = 0;
        osi_free(wq);
    }
    return;
}

static bool osi_thead_work_queue_get(struct work_queue *wq, struct work_item *item)
{
    assert (wq != NULL);
    assert (wq->queue != 0);
    assert (item != NULL);

    if (pdTRUE == xQueueReceive(wq->queue, item, 0)) {
        return true;
    } else {
        return false;
    }
}

static bool osi_thead_work_queue_put(struct work_queue *wq, const struct work_item *item, uint32_t timeout)
{
    assert (wq != NULL);
    assert (wq->queue != 0);
    assert (item != NULL);

    bool ret = true;
    if (timeout ==  OSI_SEM_MAX_TIMEOUT) {
        if (xQueueSend(wq->queue, item, portMAX_DELAY) != pdTRUE) {
            ret = false;
        }
    } else {
        if (xQueueSend(wq->queue, item, timeout / portTICK_PERIOD_MS) != pdTRUE) {
            ret = false;
        }
    }

    return ret;
}

static size_t osi_thead_work_queue_len(struct work_queue *wq)
{
    assert (wq != NULL);
    assert (wq->queue != 0);
    assert (wq->capacity != 0);

    size_t available_spaces = (size_t)uxQueueSpacesAvailable(wq->queue);

    if (available_spaces <= wq->capacity) {
        return wq->capacity - available_spaces;
    } else {
        assert (0);
    }
    return 0;
}

static void osi_thread_run(void *arg)
{
    struct osi_thread_start_arg *start = (struct osi_thread_start_arg *)arg;
    osi_thread_t *thread = start->thread;

    osi_sem_give(&start->start_sem);

    while (1) {
        int idx = 0;

        osi_sem_take(&thread->work_sem, OSI_SEM_MAX_TIMEOUT);

        if (thread->stop) {
            break;
        }

        struct work_item item;
        while (!thread->stop && idx < thread->work_queue_num) {
            if (osi_thead_work_queue_get(thread->work_queues[idx], &item) == true) {
                #if OSI_THREAD_DEBUG
                osi_thread_run_item(thread, idx, &item);
                #else
                item.func(item.context);
                #endif
                idx = 0;
                continue;
            } else {
                idx++;
            }
        }
    }

    osi_sem_give(&thread->stop_sem);

    vTaskSuspend(NULL);
}

static int osi_thread_join(osi_thread_t *thread, uint32_t wait_ms)
{
    assert(thread != NULL);
    return osi_sem_take(&thread->stop_sem, wait_ms);
}

static void osi_thread_stop(osi_thread_t *thread)
{
    int ret;

    assert(thread != NULL);

    //stop the thread
    thread->stop = true;
    osi_sem_give(&thread->work_sem);

    //join
    ret = osi_thread_join(thread, 1000); //wait 1000ms

    //delete the task here
    if (thread->thread_handle) {
        if (ret == 0) {
            while (eTaskGetState(thread->thread_handle) != eSuspended) {
                vTaskDelay(1);
            }
        }
        if (thread->delete_with_caps) {
            vTaskDeleteWithCaps(thread->thread_handle);
        } else {
            vTaskDelete(thread->thread_handle);
        }
        thread->thread_handle = NULL;
    }
}

//in linux, the stack_size, priority and core may not be set here, the code will be ignore the arguments
osi_thread_t *osi_thread_create(const char *name, size_t stack_size, int priority, osi_thread_core_t core, uint8_t work_queue_num, const size_t work_queue_len[], bool in_psram)
{
    int ret;
    struct osi_thread_start_arg start_arg = {0};

    if (stack_size <= 0 ||
            core < OSI_THREAD_CORE_0 || core > OSI_THREAD_CORE_AFFINITY ||
            work_queue_num <= 0 || work_queue_len == NULL) {
        return NULL;
    }

    osi_thread_t *thread = (osi_thread_t *)osi_calloc(sizeof(osi_thread_t));
    if (thread == NULL) {
        goto _err;
    }

    thread->stop = false;
    thread->work_queues = (struct work_queue **)osi_calloc(sizeof(struct work_queue *) * work_queue_num);
    if (thread->work_queues == NULL) {
        goto _err;
    }
    thread->work_queue_num = work_queue_num;

    for (int i = 0; i < thread->work_queue_num; i++) {
        size_t queue_len = work_queue_len[i] ? work_queue_len[i] : DEFAULT_WORK_QUEUE_CAPACITY;
        thread->work_queues[i] = osi_work_queue_create(queue_len);
        if (thread->work_queues[i] == NULL) {
            goto _err;
        }
    }

    ret = osi_sem_new(&thread->work_sem, 1, 0);
    if (ret != 0) {
        goto _err;
    }

    ret = osi_sem_new(&thread->stop_sem, 1, 0);
    if (ret != 0) {
        goto _err;
    }

    start_arg.thread = thread;
    ret = osi_sem_new(&start_arg.start_sem, 1, 0);
    if (ret != 0) {
        goto _err;
    }
    if (in_psram) {
#if (CONFIG_BT_BLUEDROID_TASK_STACK_IN_EXT_MEM)
        thread->task = heap_caps_calloc(1, sizeof(StaticTask_t), OSI_THREAD_INTERNAL_STACK_CAPS);
        if (thread->task == NULL) {
            goto _err;
        }
        thread->stack = heap_caps_calloc_prefer(1, stack_size * sizeof(StackType_t),
                                                2, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT,
                                                OSI_THREAD_INTERNAL_STACK_CAPS);
        if (thread->stack == NULL) {
            goto _err;
        }
        thread->thread_handle = xTaskCreateStaticPinnedToCore(osi_thread_run, name,
                                                        stack_size, &start_arg,
                                                        priority, thread->stack,
                                                        thread->task, core);
        if (thread->thread_handle == NULL) {
            goto _err;
        }
#else
        goto _err;
#endif
    }else{
        if (xTaskCreatePinnedToCoreWithCaps(osi_thread_run, name, stack_size, &start_arg, priority,
                                            &thread->thread_handle, core, OSI_THREAD_INTERNAL_STACK_CAPS) != pdPASS) {
            goto _err;
        }
        thread->delete_with_caps = true;
    }

    osi_sem_take(&start_arg.start_sem, OSI_SEM_MAX_TIMEOUT);
    osi_sem_free(&start_arg.start_sem);

    return thread;

_err:

    if (thread) {
        if (start_arg.start_sem) {
            osi_sem_free(&start_arg.start_sem);
        }

        if (thread->thread_handle) {
            if (thread->delete_with_caps) {
                vTaskDeleteWithCaps(thread->thread_handle);
            } else {
                vTaskDelete(thread->thread_handle);
            }
            thread->thread_handle = NULL;
        }

        for (int i = 0; i < thread->work_queue_num; i++) {
            if (thread->work_queues && thread->work_queues[i]) {
                osi_work_queue_delete(thread->work_queues[i]);
                thread->work_queues[i] = NULL;
            }
        }

        if (thread->work_queues) {
            osi_free(thread->work_queues);
            thread->work_queues = NULL;
        }

        if (thread->work_sem) {
            osi_sem_free(&thread->work_sem);
        }

        if (thread->stop_sem) {
            osi_sem_free(&thread->stop_sem);
        }
#if (CONFIG_BT_BLUEDROID_TASK_STACK_IN_EXT_MEM)
        if (thread->stack) {
            heap_caps_free(thread->stack);
            thread->stack = NULL;
        }
        if (thread->task) {
            heap_caps_free(thread->task);
            thread->task = NULL;
        }
#endif

        osi_free(thread);
    }

    return NULL;
}

static slist_t *s_listener_list;
static osi_mutex_t s_listener_lock;

bool osi_thread_listener_register(struct osi_thread_listener_node *node)
{
    if (node == NULL || node->listener == NULL || s_listener_lock == NULL) {
        return false;
    }

    osi_mutex_lock(&s_listener_lock, OSI_MUTEX_MAX_TIMEOUT);
    if (slist_contains(s_listener_list, &node->node)) {
        osi_mutex_unlock(&s_listener_lock);
        return false;
    }
    slist_prepend(s_listener_list, &node->node);
    osi_mutex_unlock(&s_listener_lock);
    return true;
}

void osi_thread_listener_unregister(struct osi_thread_listener_node *node)
{
    if (node == NULL || s_listener_lock == NULL) {
        return;
    }

    osi_mutex_lock(&s_listener_lock, OSI_MUTEX_MAX_TIMEOUT);
    slist_delete(s_listener_list, &node->node);
    osi_mutex_unlock(&s_listener_lock);
}

/* The lock is held across callbacks. Listeners must not register, unregister,
 * or publish again. A concurrent unregister therefore waits until publish returns. */
static void osi_thread_listener_publish(osi_thread_t *thread, osi_thread_evt_t evt)
{
    if (s_listener_lock == NULL) {
        return;
    }

    osi_mutex_lock(&s_listener_lock, OSI_MUTEX_MAX_TIMEOUT);
    for (slist_node_t *list_node = slist_begin(s_listener_list);
            list_node != slist_end(s_listener_list);
            list_node = slist_next(list_node)) {
        struct osi_thread_listener_node *node = (struct osi_thread_listener_node *)list_node;
        node->listener(thread, evt);
    }
    osi_mutex_unlock(&s_listener_lock);
}

void osi_thread_free(osi_thread_t *thread)
{
    if (!thread)
        return;

    osi_thread_listener_publish(thread, OSI_THREAD_EVT_PRE_STOP);
    osi_thread_stop(thread);
    /* Queues and the thread object are still valid. */
    osi_thread_listener_publish(thread, OSI_THREAD_EVT_STOPPED);

    /* The thread has stopped, so any work items still queued will never be
     * drained by osi_thread_run. We must reclaim them here before the queues
     * are destroyed, but we MUST NOT blindly execute their handlers:
     *
     *  - Event work items (func == osi_thread_generic_event_handler) hold a
     *    reference on their osi_event. If that reference is never released the
     *    osi_event leaks. We reclaim it via osi_thread_generic_event_drain(),
     *    which only drops the queued reference (and frees the event if it was
     *    already deleted) WITHOUT running the user callback. This is safe on
     *    every shutdown path, including ones where the osi_event subsystem has
     *    already been torn down (osi_thread_event_deinit() freed
     *    s_osi_event_lock): the release path uses the per-event lock only and
     *    never touches the global s_osi_event_lock.
     *
     *  - Any other work item was posted directly via osi_thread_post() with an
     *    arbitrary handler (e.g. btu_hci_msg_process, bta_sys_event, alarm
     *    handlers). Running such a handler here would dispatch into
     *    protocol-stack state (L2CAP/BTA/...) that may already have been freed
     *    by the caller before osi_thread_free() (btc_deinit() runs
     *    btc_gap_ble_deinit() and btc_deinit_mem() first), turning the drain
     *    into a use-after-free.
     *    These items are therefore discarded, except those posted with a
     *    free_cb, which reclaims the owned context. */
    for (int i = 0; i < thread->work_queue_num; i++) {
        struct work_item item;
        while (thread->work_queues[i] &&
               osi_thead_work_queue_get(thread->work_queues[i], &item) == true) {
            if (item.func == osi_thread_generic_event_handler) {
                osi_thread_generic_event_drain(item.context);
            } else if (item.free_cb != NULL) {
                /* Owned item: reclaim the context instead of leaking it. */
                item.free_cb(item.context);
            }
        }
    }

    osi_thread_listener_publish(thread, OSI_THREAD_EVT_PRE_FREE);

    for (int i = 0; i < thread->work_queue_num; i++) {
        if (thread->work_queues[i]) {
            osi_work_queue_delete(thread->work_queues[i]);
            thread->work_queues[i] = NULL;
        }
    }

    if (thread->work_queues) {
        osi_free(thread->work_queues);
        thread->work_queues = NULL;
    }

    if (thread->work_sem) {
        osi_sem_free(&thread->work_sem);
    }

    if (thread->stop_sem) {
        osi_sem_free(&thread->stop_sem);
    }
#if (CONFIG_BT_BLUEDROID_TASK_STACK_IN_EXT_MEM)
    if (thread->stack) {
        heap_caps_free(thread->stack);
        thread->stack = NULL;
    }
    if (thread->task) {
        heap_caps_free(thread->task);
        thread->task = NULL;
    }
#endif


    osi_free(thread);
}

bool osi_thread_post(osi_thread_t *thread, osi_thread_func_t func, void *context,
                     osi_thread_free_cb_t free_cb, int queue_idx, uint32_t timeout)
{
    struct work_item item;

    assert(thread != NULL);
    assert(func != NULL);

    if (queue_idx >= thread->work_queue_num) {
        return false;
    }

    item.func = func;
    item.context = context;
    item.free_cb = free_cb;

    if (osi_thead_work_queue_put(thread->work_queues[queue_idx], &item, timeout) == false) {
        return false;
    }

    osi_sem_give(&thread->work_sem);

    return true;
}

bool osi_thread_set_priority(osi_thread_t *thread, int priority)
{
    assert(thread != NULL);

    vTaskPrioritySet(thread->thread_handle, priority);
    return true;
}

const char *osi_thread_name(osi_thread_t *thread)
{
    assert(thread != NULL);

    return pcTaskGetName(thread->thread_handle);
}

int osi_thread_queue_wait_size(osi_thread_t *thread, int wq_idx)
{
    if (wq_idx < 0 || wq_idx >= thread->work_queue_num) {
        return -1;
    }

    return (int)(osi_thead_work_queue_len(thread->work_queues[wq_idx]));
}


static struct osi_event_core *osi_event_core_new(size_t size, osi_thread_func_t func, void *context)
{
    struct osi_event_core *event = osi_calloc(size);

    if (event == NULL) {
        return NULL;
    }
    if (osi_mutex_new(&event->lock) != 0) {
        osi_free(event);
        return NULL;
    }

    event->item.func = func;
    event->item.context = context;
    /* Session events hold a registry pin; dynamic events hold an owner ref. */
    event->ref_count = 1;
    return event;
}

static void osi_event_core_free(struct osi_event_core *event)
{
    if (event != NULL) {
        osi_mutex_free(&event->lock);
        memset(event, 0, sizeof(*event));
        osi_free(event);
    }
}

static bool osi_event_is_idle(const struct osi_event_core *event)
{
    return !OSI_EVENT_HAS_FLAG(event, OSI_EVENT_FLAG_QUEUED) &&
           !OSI_EVENT_HAS_FLAG(event, OSI_EVENT_FLAG_RUNNING);
}

static bool osi_event_should_free(const struct osi_event_core *event)
{
    return OSI_EVENT_HAS_FLAG(event, OSI_EVENT_FLAG_DELETING) &&
           osi_event_is_idle(event);
}

static bool osi_event_can_bind_locked(const struct osi_event_core *event, osi_thread_t *thread, int queue_idx)
{
    return !OSI_EVENT_HAS_FLAG(event, OSI_EVENT_FLAG_DELETING) &&
           event->thread == NULL &&
           thread != NULL &&
           queue_idx >= 0 &&
           queue_idx < thread->work_queue_num;
}

static bool osi_event_can_post_locked(const struct osi_event_core *event)
{
    if (event->thread == NULL || event->queue_idx >= event->thread->work_queue_num) {
        OSI_TRACE_EVENT("%s deny ev=%p flags=0x%x qidx=%u",
                        __func__, event, event ? event->flags : 0,
                        event ? event->queue_idx : 0);
        return false;
    }

    if (OSI_EVENT_HAS_FLAG(event, OSI_EVENT_FLAG_DELETING) ||
            event->item.func == NULL ||
            OSI_EVENT_HAS_FLAG(event, OSI_EVENT_FLAG_QUEUED)) {
        OSI_TRACE_EVENT("%s deny ev=%p flags=0x%x qidx=%u wq_len=%d",
                        __func__, event, event->flags, event->queue_idx,
                        osi_thread_queue_wait_size(event->thread, event->queue_idx));
        return false;
    }

    /* QUEUED alone prevents double-queueing. Do not gate on RUNNING: the
     * generic handler clears QUEUED before invoking the user callback, and a
     * concurrent post after that is a legitimate re-post of work that arrived
     * while the handler was draining. */
    return true;
}

/* Caller holds event->lock. Drops one reference. Returns true if the caller
 * must free the event AFTER unlocking; never destroy the mutex while held. */
static bool osi_event_release_locked(struct osi_event_core *event)
{
    assert(event->ref_count > 0);
    event->ref_count--;
    if (event->ref_count != 0) {
        return false;
    }
    return osi_event_should_free(event);
}

static void osi_event_unlock_and_maybe_free(struct osi_event_core *event, bool should_free)
{
    osi_mutex_unlock(&event->lock);
    if (should_free) {
        osi_event_core_free(event);
    }
}

static void osi_event_mark_deleting_locked(struct osi_event_core *event)
{
    OSI_EVENT_SET_FLAG(event, OSI_EVENT_FLAG_DELETING);
    event->item.func = NULL;
    event->item.context = NULL;
}

struct osi_event *osi_event_create(osi_thread_func_t func, void *context)
{
    struct osi_event *event = (struct osi_event *)osi_event_core_new(sizeof(*event), func, context);
    bool added = false;

    if (event == NULL) {
        return NULL;
    }

    osi_event_lock();
    if (s_osi_session_event_list != NULL) {
        added = list_append(s_osi_session_event_list, event);
    }
    osi_event_unlock();
    if (!added) {
        osi_event_core_free(&event->core);
        return NULL;
    }
    return event;
}

void osi_event_delete(struct osi_event *event)
{
    if (event == NULL) {
        return;
    }

    /* The registry pin keeps session-event storage valid until subsystem
     * deinit, so delete is only a logical, idempotent operation. */
    osi_mutex_lock(&event->core.lock, OSI_MUTEX_MAX_TIMEOUT);
    osi_event_mark_deleting_locked(&event->core);
    osi_mutex_unlock(&event->core.lock);
}

bool osi_event_bind(struct osi_event *event, osi_thread_t *thread, int queue_idx)
{
    bool ret = false;

    if (event == NULL) {
        return false;
    }

    osi_mutex_lock(&event->core.lock, OSI_MUTEX_MAX_TIMEOUT);
    if (osi_event_can_bind_locked(&event->core, thread, queue_idx)) {
        event->core.thread = thread;
        event->core.queue_idx = (uint8_t)queue_idx;
        ret = true;
    }
    osi_mutex_unlock(&event->core.lock);
    return ret;
}

struct osi_dynamic_event *osi_dynamic_event_create(osi_thread_func_t func, void *context)
{
    struct osi_dynamic_event *event =
        (struct osi_dynamic_event *)osi_event_core_new(sizeof(*event), func, context);
    bool added = false;

    if (event == NULL) {
        return NULL;
    }

    osi_event_lock();
    if (s_osi_dynamic_event_list != NULL) {
        added = list_append(s_osi_dynamic_event_list, event);
    }
    osi_event_unlock();
    if (!added) {
        osi_event_core_free(&event->core);
        return NULL;
    }
    return event;
}

/* The global alive list is the ownership boundary for dynamic events. Never
 * dereference event until list membership is confirmed under the global lock.
 * Lock nesting is always global-lock-outer, event-lock-inner.
 * On success: drops the global lock and returns holding event->core.lock with
 * an extra reference; the caller must unlock (and maybe free) via
 * osi_event_unlock_and_maybe_free after osi_event_release_locked. */
static bool osi_dynamic_event_acquire_locked(struct osi_dynamic_event *event)
{
    if (event == NULL) {
        return false;
    }

    osi_event_lock();
    if (s_osi_dynamic_event_list == NULL ||
            !list_contains(s_osi_dynamic_event_list, event)) {
        osi_event_unlock();
        return false;
    }

    osi_mutex_lock(&event->core.lock, OSI_MUTEX_MAX_TIMEOUT);
    assert(event->core.ref_count > 0);
    event->core.ref_count++;
    osi_event_unlock();
    return true;
}

bool osi_dynamic_event_bind(struct osi_dynamic_event *event, osi_thread_t *thread, int queue_idx)
{
    bool ret = false;
    bool should_free;

    if (!osi_dynamic_event_acquire_locked(event)) {
        return false;
    }
    if (osi_event_can_bind_locked(&event->core, thread, queue_idx)) {
        event->core.thread = thread;
        event->core.queue_idx = (uint8_t)queue_idx;
        ret = true;
    }
    should_free = osi_event_release_locked(&event->core);
    osi_event_unlock_and_maybe_free(&event->core, should_free);
    return ret;
}

void osi_dynamic_event_delete(struct osi_dynamic_event *event)
{
    bool removed = false;
    bool should_free;

    if (event == NULL) {
        return;
    }

    osi_event_lock();
    if (s_osi_dynamic_event_list != NULL) {
        removed = list_delete(s_osi_dynamic_event_list, event);
    }
    osi_event_unlock();
    if (!removed) {
        return;
    }

    osi_mutex_lock(&event->core.lock, OSI_MUTEX_MAX_TIMEOUT);
    osi_event_mark_deleting_locked(&event->core);
    should_free = osi_event_release_locked(&event->core);
    osi_event_unlock_and_maybe_free(&event->core, should_free);
}

static void osi_thread_generic_event_handler(void *context)
{
    struct osi_event_core *event = (struct osi_event_core *)context;
    osi_thread_func_t func = NULL;
    void *func_context = NULL;
    bool should_free = false;

    if (event == NULL) {
        return;
    }

    osi_mutex_lock(&event->lock, OSI_MUTEX_MAX_TIMEOUT);
    OSI_EVENT_CLEAR_FLAG(event, OSI_EVENT_FLAG_QUEUED);
    if (OSI_EVENT_HAS_FLAG(event, OSI_EVENT_FLAG_DELETING)) {
        should_free = osi_event_release_locked(event);
        osi_event_unlock_and_maybe_free(event, should_free);
        return;
    }
    OSI_EVENT_SET_FLAG(event, OSI_EVENT_FLAG_RUNNING);
    func = event->item.func;
    func_context = event->item.context;
    osi_mutex_unlock(&event->lock);

    if (func != NULL) {
        func(func_context);
    }

    osi_mutex_lock(&event->lock, OSI_MUTEX_MAX_TIMEOUT);
    OSI_EVENT_CLEAR_FLAG(event, OSI_EVENT_FLAG_RUNNING);
    should_free = osi_event_release_locked(event);
    osi_event_unlock_and_maybe_free(event, should_free);
}

/* Reclaim a queued event work item during thread teardown WITHOUT invoking the
 * user callback. The release path only uses the per-event lock and remains
 * valid after the global event subsystem has been deinitialized. */
static void osi_thread_generic_event_drain(void *context)
{
    struct osi_event_core *event = (struct osi_event_core *)context;
    bool should_free = false;

    if (event == NULL) {
        return;
    }

    osi_mutex_lock(&event->lock, OSI_MUTEX_MAX_TIMEOUT);
    OSI_EVENT_CLEAR_FLAG(event, OSI_EVENT_FLAG_QUEUED);
    should_free = osi_event_release_locked(event);
    osi_event_unlock_and_maybe_free(event, should_free);
}

bool osi_thread_post_event(struct osi_event *event, uint32_t timeout)
{
    struct osi_event_core *core;
    osi_thread_t *thread;
    uint8_t queue_idx;
    bool ret;
    bool should_free = false;

    if (event == NULL) {
        return false;
    }
    core = &event->core;

    /* Session-event storage is pinned until subsystem deinit, so the hot path
     * needs only the per-event lock and a queue reference. */
    osi_mutex_lock(&core->lock, OSI_MUTEX_MAX_TIMEOUT);
    if (!osi_event_can_post_locked(core)) {
        OSI_TRACE_EVENT("%s post fail ev=%p qidx=%u wq_len=%d", __func__, event, core->queue_idx,
                        core->thread ? osi_thread_queue_wait_size(core->thread, core->queue_idx) : -1);
        osi_mutex_unlock(&core->lock);
        return false;
    }
    OSI_EVENT_SET_FLAG(core, OSI_EVENT_FLAG_QUEUED);
    core->ref_count++;
    thread = core->thread;
    queue_idx = core->queue_idx;
    osi_mutex_unlock(&core->lock);

    ret = osi_thread_post(thread, osi_thread_generic_event_handler, core, NULL, queue_idx, timeout);

    osi_mutex_lock(&core->lock, OSI_MUTEX_MAX_TIMEOUT);
    if (!ret) {
        OSI_TRACE_EVENT("%s enqueue fail ev=%p qidx=%u wq_len=%d", __func__, event, queue_idx,
                        osi_thread_queue_wait_size(thread, queue_idx));
        /* Clear QUEUED on post failure so a later post may enqueue. */
        OSI_EVENT_CLEAR_FLAG(core, OSI_EVENT_FLAG_QUEUED);
        should_free = osi_event_release_locked(core);
    }
    osi_event_unlock_and_maybe_free(core, should_free);
    return ret;
}

bool osi_event_is_queued(struct osi_event *event)
{
    bool queued;

    if (event == NULL) {
        return false;
    }

    osi_mutex_lock(&event->core.lock, OSI_MUTEX_MAX_TIMEOUT);
    queued = OSI_EVENT_HAS_FLAG(&event->core, OSI_EVENT_FLAG_QUEUED);
    osi_mutex_unlock(&event->core.lock);
    return queued;
}

bool osi_dynamic_event_post(struct osi_dynamic_event *event, uint32_t timeout)
{
    struct osi_event_core *core;
    osi_thread_t *thread;
    uint8_t queue_idx;
    bool ret;
    bool should_free = false;

    if (!osi_dynamic_event_acquire_locked(event)) {
        return false;
    }
    core = &event->core;

    if (!osi_event_can_post_locked(core)) {
        OSI_TRACE_EVENT("%s post fail ev=%p qidx=%u wq_len=%d", __func__, event, core->queue_idx,
                        core->thread ? osi_thread_queue_wait_size(core->thread, core->queue_idx) : -1);
        should_free = osi_event_release_locked(core);
        osi_event_unlock_and_maybe_free(core, should_free);
        return false;
    }

    OSI_EVENT_SET_FLAG(core, OSI_EVENT_FLAG_QUEUED);
    core->ref_count++;
    thread = core->thread;
    queue_idx = core->queue_idx;
    osi_mutex_unlock(&core->lock);

    ret = osi_thread_post(thread, osi_thread_generic_event_handler, core, NULL, queue_idx, timeout);

    osi_mutex_lock(&core->lock, OSI_MUTEX_MAX_TIMEOUT);
    if (!ret) {
        OSI_TRACE_EVENT("%s enqueue fail ev=%p qidx=%u wq_len=%d", __func__, event, queue_idx,
                        osi_thread_queue_wait_size(thread, queue_idx));
        /* Drop the queue ownership taken above; handler will never run. */
        OSI_EVENT_CLEAR_FLAG(core, OSI_EVENT_FLAG_QUEUED);
        should_free = osi_event_release_locked(core);
    }
    /* Always drop the acquire reference from osi_dynamic_event_acquire_locked. */
    if (osi_event_release_locked(core)) {
        should_free = true;
    }
    osi_event_unlock_and_maybe_free(core, should_free);

    return ret;
}

static void osi_event_retire(struct osi_event_core *event)
{
    bool should_free;

    osi_mutex_lock(&event->lock, OSI_MUTEX_MAX_TIMEOUT);
    osi_event_mark_deleting_locked(event);
    should_free = osi_event_release_locked(event);
    osi_event_unlock_and_maybe_free(event, should_free);
}

int osi_thread_event_init(void)
{
    if (osi_mutex_new(&s_osi_event_lock) != 0) {
        return -1;
    }
    if (osi_mutex_new(&s_listener_lock) != 0) {
        osi_mutex_free(&s_osi_event_lock);
        return -1;
    }

    s_listener_list = slist_new(NULL);
    s_osi_session_event_list = list_new(NULL);
    s_osi_dynamic_event_list = list_new(NULL);
    if (s_listener_list == NULL || s_osi_session_event_list == NULL ||
            s_osi_dynamic_event_list == NULL) {
        slist_free(s_listener_list);
        list_free(s_osi_session_event_list);
        list_free(s_osi_dynamic_event_list);
        s_listener_list = NULL;
        s_osi_session_event_list = NULL;
        s_osi_dynamic_event_list = NULL;
        osi_mutex_free(&s_listener_lock);
        osi_mutex_free(&s_osi_event_lock);
        return -1;
    }
    return 0;
}

void osi_thread_event_deinit(void)
{
    if (s_osi_event_lock == NULL) {
        return;
    }

    assert(slist_is_empty(s_listener_list));

    osi_event_lock();
    while (s_osi_session_event_list != NULL && !list_is_empty(s_osi_session_event_list)) {
        struct osi_event *event = (struct osi_event *)list_front(s_osi_session_event_list);
        list_delete(s_osi_session_event_list, event);
        osi_event_retire(&event->core);
    }
    while (s_osi_dynamic_event_list != NULL && !list_is_empty(s_osi_dynamic_event_list)) {
        struct osi_dynamic_event *event =
            (struct osi_dynamic_event *)list_front(s_osi_dynamic_event_list);
        list_delete(s_osi_dynamic_event_list, event);
        osi_event_retire(&event->core);
    }
    list_free(s_osi_session_event_list);
    list_free(s_osi_dynamic_event_list);
    s_osi_session_event_list = NULL;
    s_osi_dynamic_event_list = NULL;
    osi_event_unlock();
    slist_free(s_listener_list);
    s_listener_list = NULL;
    osi_mutex_free(&s_osi_event_lock);
    osi_mutex_free(&s_listener_lock);
}

#if OSI_THREAD_DEBUG
static void osi_thread_run_item(osi_thread_t *thread, int wq_idx, struct work_item *item)
{
    uint32_t pre_time;
    uint32_t pre_msg_cnt;
    uint32_t cur_time;
    uint32_t cur_msg_cnt;

    pre_time = esp_log_timestamp();
    pre_msg_cnt = uxQueueMessagesWaiting(thread->work_queues[wq_idx]->queue);
    item->func(item->context);
    cur_time = esp_log_timestamp();
    cur_msg_cnt = uxQueueMessagesWaiting(thread->work_queues[wq_idx]->queue);
    if ((cur_time - pre_time) >= OSI_THREAD_BLOCK_TIME ||
        (cur_msg_cnt > pre_msg_cnt && (cur_msg_cnt - pre_msg_cnt) >= OSI_THREAD_BLOCK_MSG)) {
        OSI_TRACE_ERROR("%s was blocked while running item: %p exec_time=[%u %u] msg_inc=[%u %u]",
            pcTaskGetName(thread->thread_handle), item->func, cur_time, pre_time, cur_msg_cnt, pre_msg_cnt);
        assert(0);
    }
}

void osi_thread_workqueue_dump(osi_thread_t *thread)
{
    int idx = 0;
    struct work_item item;

    vTaskSuspendAll();

    while (idx < thread->work_queue_num) {
        if (osi_thead_work_queue_get(thread->work_queues[idx], &item) == true) {
            esp_rom_printf("[%u] %p %p\n", idx, item.func, item.context);
            idx = 0;
            continue;
        } else {
            idx++;
        }
    }

    xTaskResumeAll();
}
#endif // OSI_THREAD_DEBUG
