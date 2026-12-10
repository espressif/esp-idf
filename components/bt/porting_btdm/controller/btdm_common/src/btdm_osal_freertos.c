/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "btdm_osal_freertos.h"
#include "btdm_user_cfg.h"
#include "btdm_mempool.h"
#include "btdm_mem_debug.h"

#include "esp_mac.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_ipc.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

extern int esp_rom_printf(const char *fmt, ...);
#define BTDM_OSAL_ASSERT(con)                                                                      \
    do {                                                                                           \
        if (!(con)) {                                                                              \
            esp_rom_printf("assertion:%s\n", #con);                                                \
            esp_rom_printf("line:%d,function:%s\n", __LINE__, __func__);                           \
            assert(0);                                                                             \
        }                                                                                          \
    } while (0)

#if (!defined(SOC_ESP_NIMBLE_CONTROLLER) || !SOC_ESP_NIMBLE_CONTROLLER)
#error "not defined SOC_ESP_NIMBLE_CONTROLLER or SOC_ESP_NIMBLE_CONTROLLER is zero"
#endif

#define BTDM_OSAL_DYNAMIC_ALLOC (1)

struct btdm_intr_alloc_params {
    union {
        struct {
            int source;
            int flags;
            intr_handler_t handler;
            void *arg;
            intr_handle_t *ret_handle_in;
        } cp;
        int rsp;
    };
};

static const char *TAG __attribute__((unused)) = "BTDM OSAL";

struct btdm_mempool s_btdm_osal_ev_pool;
static btdm_membuf_t *s_btdm_osal_ev_buf = NULL;

struct btdm_mempool s_btdm_osal_co_pool;
static btdm_membuf_t *s_btdm_osal_co_buf = NULL;

static uint16_t s_btdm_osal_evtq_deepth = 0;
static DRAM_ATTR uint8_t s_btdm_osal_intr_nest[portNUM_PROCESSORS] = {0};
static DRAM_ATTR portMUX_TYPE s_btsm_osal_intr_mutex = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR portMUX_TYPE s_btdm_osal_eventq_mux = portMUX_INITIALIZER_UNLOCKED;

/*
 ***************************************************************************************************
 * Static Functions
 ***************************************************************************************************
 */
static inline bool IRAM_ATTR
in_isr(void)
{
    /* XXX hw specific! */
    return xPortInIsrContext() != 0;
}

static inline bool IRAM_ATTR
btdm_osal_can_block_or_yield(void)
{
    return !in_isr() && xPortCanYield() && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}

/*
 ***************************************************************************************************
 * BTDM OSAL Event Queue
 ***************************************************************************************************
 */
static bool IRAM_ATTR
btdm_osal_eventq_queued_get_isr(struct btdm_osal_event_freertos *event)
{
    bool queued;

    portENTER_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
    queued = event->queued;
    portEXIT_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
    return queued;
}

static bool IRAM_ATTR
btdm_osal_eventq_queued_get_task(struct btdm_osal_event_freertos *event)
{
    bool queued;

    portENTER_CRITICAL(&s_btdm_osal_eventq_mux);
    queued = event->queued;
    portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);
    return queued;
}

static void IRAM_ATTR
btdm_osal_eventq_lost_event_clear(struct btdm_osal_event *ev)
{
    struct btdm_osal_event_freertos *lost;

    if (ev == NULL) {
        return;
    }

    lost = (struct btdm_osal_event_freertos *)ev->event;
    if (lost == NULL) {
        return;
    }

    lost->queued = false;
}

static struct btdm_osal_event *IRAM_ATTR
btdm_osal_eventq_try_pop_task(struct btdm_osal_eventq_freertos *eventq)
{
    struct btdm_osal_event *ev = NULL;
    BaseType_t woken = pdFALSE;
    BaseType_t ret;

    portENTER_CRITICAL(&s_btdm_osal_eventq_mux);
    ret = xQueueReceiveFromISR(eventq->q, &ev, &woken);
    if (ret == pdPASS && ev != NULL) {
        struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;
        if (event) {
            event->queued = false;
        }
    } else {
        ev = NULL;
    }
    portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);

    if (woken == pdTRUE && btdm_osal_can_block_or_yield()) {
        taskYIELD();
    }

    return ev;
}

void
wr_btdm_osal_eventq_init(struct btdm_osal_eventq *evq)
{
    struct btdm_osal_eventq_freertos *eventq = (struct btdm_osal_eventq_freertos *)evq;
    QueueHandle_t q;

    static_assert(sizeof(struct btdm_osal_eventq_freertos) == sizeof(struct btdm_osal_eventq),
                  "size of btdm_osal_eventq_freertos and btdm_osal_eventq must be the same");

    portENTER_CRITICAL(&s_btdm_osal_eventq_mux);
    if (eventq->q) {
        portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);
        return;
    }
    portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);

    q = xQueueCreate(s_btdm_osal_evtq_deepth, sizeof(struct btdm_osal_event *));

    portENTER_CRITICAL(&s_btdm_osal_eventq_mux);
    if (eventq->q) {
        portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);
        if (q) {
            vQueueDelete(q);
        }
        return;
    }
    if (q) {
        memset(eventq, 0, sizeof(*eventq));
        eventq->q = q;
    }
    portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);

    BTDM_OSAL_ASSERT(q);
}

void
wr_btdm_osal_eventq_deinit(struct btdm_osal_eventq *evq)
{
    struct btdm_osal_eventq_freertos *eventq = (struct btdm_osal_eventq_freertos *)evq;

    BTDM_OSAL_ASSERT(eventq->q);
    vQueueDelete(eventq->q);
    eventq->q = NULL;
}

struct btdm_osal_event *IRAM_ATTR
wr_btdm_osal_eventq_get(struct btdm_osal_eventq *evq, btdm_osal_time_t tmo)
{
    struct btdm_osal_event *ev = NULL;
    struct btdm_osal_eventq_freertos *eventq = (struct btdm_osal_eventq_freertos *)evq;
    BaseType_t woken = pdFALSE;
    BaseType_t ret;

    if (in_isr()) {
        BTDM_OSAL_ASSERT(tmo == 0);
        portENTER_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
        ret = xQueueReceiveFromISR(eventq->q, &ev, &woken);
        if (ret == pdPASS && ev != NULL) {
            struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;
            if (event) {
                event->queued = false;
            }
        } else {
            ev = NULL;
        }
        portEXIT_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
        BTDM_OSAL_ASSERT(ret == pdPASS || ret == errQUEUE_EMPTY);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
        return ev;
    }

    ev = btdm_osal_eventq_try_pop_task(eventq);
    if (ev != NULL || tmo == 0 || !btdm_osal_can_block_or_yield()) {
        return ev;
    }

    TimeOut_t timeout;
    TickType_t remaining = tmo;

    if (tmo != portMAX_DELAY) {
        vTaskSetTimeOutState(&timeout);
    }

    for (;;) {
        if (tmo == portMAX_DELAY) {
            ret = xQueuePeek(eventq->q, &ev, portMAX_DELAY);
        } else {
            if (xTaskCheckForTimeOut(&timeout, &remaining) != pdFALSE) {
                return btdm_osal_eventq_try_pop_task(eventq);
            }
            ret = xQueuePeek(eventq->q, &ev, remaining);
        }

        ev = btdm_osal_eventq_try_pop_task(eventq);
        if (ev != NULL) {
            return ev;
        }
        if (ret != pdPASS) {
            return NULL;
        }
    }
}

static void IRAM_ATTR
btdm_osal_eventq_put_common(struct btdm_osal_eventq *evq, struct btdm_osal_event *ev, bool to_front)
{
    BaseType_t woken = pdFALSE;
    BaseType_t ret;
    struct btdm_osal_eventq_freertos *eventq = (struct btdm_osal_eventq_freertos *)evq;
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;

    if (in_isr()) {
        portENTER_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
        if (event->queued) {
            portEXIT_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
            return;
        }
        ret = to_front ? xQueueSendToFrontFromISR(eventq->q, &ev, &woken)
                       : xQueueSendToBackFromISR(eventq->q, &ev, &woken);
        if (ret == pdPASS) {
            event->queued = true;
        }
        portEXIT_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
        BTDM_OSAL_ASSERT(ret == pdPASS);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
        return;
    }

    TimeOut_t timeout;
    TickType_t remaining = pdMS_TO_TICKS(1000) > 0 ? pdMS_TO_TICKS(1000) : 1;
    bool started = false;

    for (;;) {
        woken = pdFALSE;
        portENTER_CRITICAL(&s_btdm_osal_eventq_mux);
        if (event->queued) {
            portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);
            return;
        }
        ret = to_front ? xQueueSendToFrontFromISR(eventq->q, &ev, &woken)
                       : xQueueSendToBackFromISR(eventq->q, &ev, &woken);
        if (ret == pdPASS) {
            event->queued = true;
        }
        portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);

        if (ret == pdPASS) {
            if (woken == pdTRUE && btdm_osal_can_block_or_yield()) {
                taskYIELD();
            }
            return;
        }

        if (!btdm_osal_can_block_or_yield()) {
            BTDM_OSAL_ASSERT(ret == pdPASS);
            return;
        }

        if (!started) {
            vTaskSetTimeOutState(&timeout);
            started = true;
        } else if (xTaskCheckForTimeOut(&timeout, &remaining) != pdFALSE) {
            /* Fail fast after bounded wait rather than silently dropping events or stalling forever. */
            BTDM_OSAL_ASSERT(ret == pdPASS);
            return;
        }

        /* Queue is full: wait 1 tick with no locks held so the consumer can drain a slot. */
        vTaskDelay(1);
    }
}

void IRAM_ATTR
wr_btdm_osal_eventq_put(struct btdm_osal_eventq *evq, struct btdm_osal_event *ev)
{
    btdm_osal_eventq_put_common(evq, ev, false);
}

void IRAM_ATTR
wr_btdm_osal_eventq_put_to_front(struct btdm_osal_eventq *evq, struct btdm_osal_event *ev)
{
    btdm_osal_eventq_put_common(evq, ev, true);
}

void IRAM_ATTR
wr_btdm_osal_eventq_remove(struct btdm_osal_eventq *evq, struct btdm_osal_event *ev)
{
    struct btdm_osal_event *tmp_ev;
    BaseType_t ret;
    int i;
    int count;
    bool removed;
    BaseType_t woken;
    struct btdm_osal_eventq_freertos *eventq = (struct btdm_osal_eventq_freertos *)evq;
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;

    /*
     * XXX We cannot extract element from inside FreeRTOS queue so as a quick
     * workaround we'll just remove all elements and add them back except the
     * one we need to remove. This is silly, but works for now - we probably
     * better use counting semaphore with os_queue to handle this in future.
     */

    if (in_isr()) {
        removed = false;
        woken = pdFALSE;

        portENTER_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
        if (!event->queued) {
            portEXIT_CRITICAL_ISR(&s_btdm_osal_eventq_mux);
            return;
        }
        count = uxQueueMessagesWaitingFromISR(eventq->q);
        for (i = 0; i < count; i++) {
            ret = xQueueReceiveFromISR(eventq->q, &tmp_ev, &woken);
            if (ret != pdPASS) {
                break;
            }

            if (tmp_ev == ev) {
                removed = true;
                continue;
            }

            ret = xQueueSendToBackFromISR(eventq->q, &tmp_ev, &woken);
            if (ret != pdPASS) {
                btdm_osal_eventq_lost_event_clear(tmp_ev);
                break;
            }
        }
        if (removed) {
            event->queued = false;
        }
        portEXIT_CRITICAL_ISR(&s_btdm_osal_eventq_mux);

        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    } else {
        removed = false;
        woken = pdFALSE;

        portENTER_CRITICAL(&s_btdm_osal_eventq_mux);
        if (!event->queued) {
            portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);
            return;
        }
        count = uxQueueMessagesWaitingFromISR(eventq->q);
        for (i = 0; i < count; i++) {
            ret = xQueueReceiveFromISR(eventq->q, &tmp_ev, &woken);
            if (ret != pdPASS) {
                break;
            }

            if (tmp_ev == ev) {
                removed = true;
                continue;
            }

            ret = xQueueSendToBackFromISR(eventq->q, &tmp_ev, &woken);
            if (ret != pdPASS) {
                btdm_osal_eventq_lost_event_clear(tmp_ev);
                break;
            }
        }
        if (removed) {
            event->queued = false;
        }
        portEXIT_CRITICAL(&s_btdm_osal_eventq_mux);

        if (woken == pdTRUE && btdm_osal_can_block_or_yield()) {
            taskYIELD();
        }
    }
}

bool IRAM_ATTR
wr_btdm_osal_eventq_is_empty(struct btdm_osal_eventq *evq)
{
    bool empty;
    struct btdm_osal_eventq_freertos *eventq = (struct btdm_osal_eventq_freertos *)evq;

    portENTER_CRITICAL_SAFE(&s_btdm_osal_eventq_mux);
    empty = xQueueIsQueueEmptyFromISR(eventq->q) != pdFALSE;
    portEXIT_CRITICAL_SAFE(&s_btdm_osal_eventq_mux);
    return empty;
}

/*
 ***************************************************************************************************
 * BTDM OSAL Event
 ***************************************************************************************************
 */
void IRAM_ATTR
wr_btdm_osal_event_run(struct btdm_osal_event *ev)
{
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;
    event->fn(ev);
}

void IRAM_ATTR
wr_btdm_osal_event_init(struct btdm_osal_event *ev, btdm_osal_event_fn *fn, void *arg)
{
    struct btdm_osal_event_freertos *event = NULL;

    if (!ev->event) {
        ev->event = btdm_memblock_get(&s_btdm_osal_ev_pool);
    }

#if BTDM_OSAL_DYNAMIC_ALLOC
    if (!ev->event) {
        ev->event =
            btdm_osal_malloc(sizeof(struct btdm_osal_event_freertos), 0);
    }
#endif // BTDM_OSAL_DYNAMIC_ALLOC

    event = (struct btdm_osal_event_freertos *)ev->event;
    BTDM_OSAL_ASSERT(event);

    memset(event, 0, sizeof(*event));
    event->fn = fn;
    event->arg = arg;
}

void IRAM_ATTR
wr_btdm_osal_event_deinit(struct btdm_osal_event *ev)
{
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;

    if (!event) {
        return;
    }

    ev->event = NULL;

#if BTDM_OSAL_DYNAMIC_ALLOC
    if (!btdm_memblock_from(&s_btdm_osal_ev_pool, event)) {
        btdm_osal_free(event);
        return;
    }
#endif

    btdm_memblock_put(&s_btdm_osal_ev_pool, event);
}

void IRAM_ATTR
wr_btdm_osal_event_reset(struct btdm_osal_event *ev)
{
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;
    BTDM_OSAL_ASSERT(event);
    portENTER_CRITICAL_SAFE(&s_btdm_osal_eventq_mux);
    event->queued = false;
    portEXIT_CRITICAL_SAFE(&s_btdm_osal_eventq_mux);
}

bool IRAM_ATTR
wr_btdm_osal_event_is_queued(struct btdm_osal_event *ev)
{
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;
    if (event) {
        return in_isr() ? btdm_osal_eventq_queued_get_isr(event)
                        : btdm_osal_eventq_queued_get_task(event);
    }
    return false;
}

void *IRAM_ATTR
wr_btdm_osal_event_get_arg(struct btdm_osal_event *ev)
{
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;
    return event->arg;
}

void IRAM_ATTR
wr_btdm_osal_event_set_arg(struct btdm_osal_event *ev, void *arg)
{
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)ev->event;
    event->arg = arg;
}

/*
 ***************************************************************************************************
 * BTDM OSAL Mutex
 ***************************************************************************************************
 */
btdm_osal_error_t
wr_btdm_osal_mutex_init(struct btdm_osal_mutex *mu)
{
    struct btdm_osal_mutex_freertos *mutex = (struct btdm_osal_mutex_freertos *)mu;
    static_assert(sizeof(struct btdm_osal_mutex_freertos) == sizeof(struct btdm_osal_mutex),
                  "size of btdm_osal_mutex_freertos and btdm_osal_mutex must be the same");

    mutex->handle = xSemaphoreCreateRecursiveMutex();

    if (!mutex->handle) {
        return BTDM_OSAL_ENOMEM;
    }
    return BTDM_OSAL_OK;
}

btdm_osal_error_t
wr_btdm_osal_mutex_deinit(struct btdm_osal_mutex *mu)
{
    struct btdm_osal_mutex_freertos *mutex = (struct btdm_osal_mutex_freertos *)mu;

    if (!mutex->handle) {
        return BTDM_OSAL_INVALID_PARM;
    }

    vSemaphoreDelete(mutex->handle);
    mutex->handle = NULL;

    return BTDM_OSAL_OK;
}

btdm_osal_error_t IRAM_ATTR
wr_btdm_osal_mutex_pend(struct btdm_osal_mutex *mu, btdm_osal_time_t timeout)
{
    BaseType_t ret;
    struct btdm_osal_mutex_freertos *mutex = (struct btdm_osal_mutex_freertos *)mu;

    if (!mutex->handle) {
        return BTDM_OSAL_INVALID_PARM;
    }

    if (in_isr()) {
        ret = pdFAIL;
        BTDM_OSAL_ASSERT(0);
    } else {
        ret = xSemaphoreTakeRecursive(mutex->handle, timeout);
    }

    return ret == pdPASS ? BTDM_OSAL_OK : BTDM_OSAL_TIMEOUT;
}

btdm_osal_error_t IRAM_ATTR
wr_btdm_osal_mutex_release(struct btdm_osal_mutex *mu)
{
    struct btdm_osal_mutex_freertos *mutex = (struct btdm_osal_mutex_freertos *)mu;

    if (!mutex->handle) {
        return BTDM_OSAL_INVALID_PARM;
    }

    if (in_isr()) {
        BTDM_OSAL_ASSERT(0);
    } else {
        if (xSemaphoreGiveRecursive(mutex->handle) != pdPASS) {
            return BTDM_OSAL_BAD_MUTEX;
        }
    }

    return BTDM_OSAL_OK;
}

/*
 ***************************************************************************************************
 * BTDM OSAL Sem
 ***************************************************************************************************
 */
btdm_osal_error_t
wr_btdm_osal_sem_init(struct btdm_osal_sem *sem, uint16_t tokens)
{
    struct btdm_osal_sem_freertos *semaphore = (struct btdm_osal_sem_freertos *)sem;

    static_assert(sizeof(struct btdm_osal_sem_freertos) == sizeof(struct btdm_osal_sem),
                  "size of btdm_osal_sem_freertos and btdm_osal_sem must be the same");

    semaphore->handle = xSemaphoreCreateCounting(128, tokens);
    if (!semaphore->handle) {
        return BTDM_OSAL_ENOMEM;
    }

    return BTDM_OSAL_OK;
}

btdm_osal_error_t
wr_btdm_osal_sem_deinit(struct btdm_osal_sem *sem)
{
    struct btdm_osal_sem_freertos *semaphore = (struct btdm_osal_sem_freertos *)sem;

    if (!semaphore->handle) {
        return BTDM_OSAL_INVALID_PARM;
    }

    vSemaphoreDelete(semaphore->handle);
    semaphore->handle = NULL;

    return BTDM_OSAL_OK;
}

btdm_osal_error_t IRAM_ATTR
wr_btdm_osal_sem_pend(struct btdm_osal_sem *sem, btdm_osal_time_t timeout)
{
    BaseType_t woken;
    BaseType_t ret;
    struct btdm_osal_sem_freertos *semaphore = (struct btdm_osal_sem_freertos *)sem;

    if (!semaphore->handle) {
        return BTDM_OSAL_INVALID_PARM;
    }

    if (in_isr()) {
        BTDM_OSAL_ASSERT(timeout == 0);
        ret = xSemaphoreTakeFromISR(semaphore->handle, &woken);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    } else {
        ret = xSemaphoreTake(semaphore->handle, timeout);
    }

    return ret == pdPASS ? BTDM_OSAL_OK : BTDM_OSAL_TIMEOUT;
}

btdm_osal_error_t IRAM_ATTR
wr_btdm_osal_sem_release(struct btdm_osal_sem *sem)
{
    BaseType_t ret;
    BaseType_t woken;
    struct btdm_osal_sem_freertos *semaphore = (struct btdm_osal_sem_freertos *)sem;

    if (!semaphore->handle) {
        return BTDM_OSAL_INVALID_PARM;
    }

    if (in_isr()) {
        ret = xSemaphoreGiveFromISR(semaphore->handle, &woken);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    } else {
        ret = xSemaphoreGive(semaphore->handle);
    }

    BTDM_OSAL_ASSERT(ret == pdPASS);
    return BTDM_OSAL_OK;
}

uint16_t IRAM_ATTR
wr_btdm_osal_sem_get_count(struct btdm_osal_sem *sem)
{
    struct btdm_osal_sem_freertos *semaphore = (struct btdm_osal_sem_freertos *)sem;
    return uxSemaphoreGetCount(semaphore->handle);
}

/*
 ***************************************************************************************************
 * BTDM OSAL Callout
 ***************************************************************************************************
 */
#if BTDM_OSAL_USE_ESP_TIMER
static void IRAM_ATTR
btdm_osal_event_fn_wrapper(void *arg)
{
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)arg;
    BTDM_OSAL_ASSERT(callout);

    if (callout->evq) {
        btdm_osal_eventq_put(callout->evq, &callout->ev);
    } else {
        struct btdm_osal_event_freertos *event =
            (struct btdm_osal_event_freertos *)callout->ev.event;
        event->fn(&callout->ev);
    }
}

static IRAM_ATTR btdm_osal_error_t
esp_err_to_npl_error(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_INVALID_ARG:
        return BTDM_OSAL_INVALID_PARM;

    case ESP_ERR_INVALID_STATE:
        return BTDM_OSAL_EINVAL;

    case ESP_OK:
        return BTDM_OSAL_OK;

    default:
        return BTDM_OSAL_ERROR;
    }
}
#else
static void IRAM_ATTR
os_callout_timer_cb(TimerHandle_t timer)
{
    struct btdm_osal_callout_freertos *callout;

    callout = pvTimerGetTimerID(timer);
    BTDM_OSAL_ASSERT(callout);

    if (callout->evq) {
        btdm_osal_eventq_put(callout->evq, &callout->ev);
    } else {
        struct btdm_osal_event_freertos *event =
            (struct btdm_osal_event_freertos *)callout->ev.event;
        event->fn(&callout->ev);
    }
}
#endif

int
wr_btdm_osal_callout_init(struct btdm_osal_callout *co, struct btdm_osal_eventq *evq,
                          btdm_osal_event_fn *ev_cb, void *ev_arg)
{
    struct btdm_osal_callout_freertos *callout = NULL;

    if (!co->co) {
        co->co = btdm_memblock_get(&s_btdm_osal_co_pool);
        callout = (struct btdm_osal_callout_freertos *)co->co;
        if (callout) {
            memset(callout, 0, sizeof(struct btdm_osal_callout_freertos));
        }
    }

#if BTDM_OSAL_DYNAMIC_ALLOC
    if (!co->co) {
        co->co = btdm_osal_malloc(sizeof(struct btdm_osal_callout_freertos),
                                  0);
        callout = (struct btdm_osal_callout_freertos *)co->co;
        if (callout) {
            memset(callout, 0, sizeof(struct btdm_osal_callout_freertos));
        }
    }
#endif

    callout = (struct btdm_osal_callout_freertos *)co->co;
    if (!callout) {
        return BTDM_OSAL_ENOMEM;
    }

    btdm_osal_event_init(&callout->ev, ev_cb, ev_arg);
    callout->evq = evq;

    if (callout->handle) {
        return BTDM_OSAL_OK;
    }

#if BTDM_OSAL_USE_ESP_TIMER
    esp_timer_create_args_t create_args = {
        .callback = btdm_osal_event_fn_wrapper,
        .arg = callout,
        .name = "btdm_timer"
    };

    if (esp_timer_create(&create_args, &callout->handle) != ESP_OK) {
        btdm_osal_callout_deinit(co);
        return BTDM_OSAL_ENOMEM;
    }
#else // BTDM_OSAL_USE_ESP_TIMER
    callout->handle = xTimerCreate("co", 1, pdFALSE, callout, os_callout_timer_cb);

    if (!callout->handle) {
        btdm_osal_callout_deinit(co);
        return BTDM_OSAL_ENOMEM;
    }
#endif // BTDM_OSAL_USE_ESP_TIMER

    return BTDM_OSAL_OK;
}

void
wr_btdm_osal_callout_deinit(struct btdm_osal_callout *co)
{
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;

    /* Since we dynamically deinit timers, function can be called for NULL timers. Return for such
     * scenarios */
    if (!callout) {
        return;
    }

    if (callout->handle) {
#if BTDM_OSAL_USE_ESP_TIMER
        esp_err_t err = esp_timer_stop(callout->handle);

        if (err != ESP_OK) {
            /* ESP_ERR_INVALID_STATE is expected when timer is already stopped */
            if (err != ESP_ERR_INVALID_STATE) {
                ESP_LOGD(TAG, "Timer not stopped");
            }
        }
        err = esp_timer_delete(callout->handle);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Timer not deleted");
        }
#else
        xTimerDelete(callout->handle, portMAX_DELAY);
#endif // BTDM_OSAL_USE_ESP_TIMER
    }

    btdm_osal_event_deinit(&callout->ev);
    co->co = NULL;

#if BTDM_OSAL_DYNAMIC_ALLOC
    if (!btdm_memblock_from(&s_btdm_osal_co_pool, callout)) {
        btdm_osal_free((void *)callout);
        return;
    }
#endif

    btdm_memblock_put(&s_btdm_osal_co_pool, callout);
}

btdm_osal_error_t IRAM_ATTR
wr_btdm_osal_callout_reset(struct btdm_osal_callout *co, btdm_osal_time_t ticks)
{
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;
#if BTDM_OSAL_USE_ESP_TIMER
    esp_timer_stop(callout->handle);
    if (callout->evq) {
        btdm_osal_eventq_remove(callout->evq, &callout->ev);
    }

    return esp_err_to_npl_error(esp_timer_start_once(callout->handle, ticks * 1000));
#else

    BaseType_t woken1, woken2, woken3;

    if (ticks == 0) {
        ticks = 1;
    }
    if (in_isr()) {
        xTimerStopFromISR(callout->handle, &woken1);
        if (callout->evq) {
            btdm_osal_eventq_remove(callout->evq, &callout->ev);
        }
        xTimerChangePeriodFromISR(callout->handle, ticks, &woken2);
        xTimerResetFromISR(callout->handle, &woken3);

        if (woken1 == pdTRUE || woken2 == pdTRUE || woken3 == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    } else {
        xTimerStop(callout->handle, portMAX_DELAY);
        if (callout->evq) {
            btdm_osal_eventq_remove(callout->evq, &callout->ev);
        }
        xTimerChangePeriod(callout->handle, ticks, portMAX_DELAY);
        xTimerReset(callout->handle, portMAX_DELAY);
    }

    return BTDM_OSAL_OK;
#endif
}

void
wr_btdm_osal_callout_mem_reset(struct btdm_osal_callout *co)
{
  struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;

  btdm_osal_event_reset(&callout->ev);
}

void IRAM_ATTR
wr_btdm_osal_callout_stop(struct btdm_osal_callout *co)
{
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;

    if (!callout) {
        return;
    }

#if BTDM_OSAL_USE_ESP_TIMER
    esp_timer_stop(callout->handle);
#else
    xTimerStop(callout->handle, portMAX_DELAY);
#endif

    if (callout->evq) {
        btdm_osal_eventq_remove(callout->evq, &callout->ev);
    }
}

bool IRAM_ATTR
wr_btdm_osal_callout_is_active(struct btdm_osal_callout *co)
{
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;
#if BTDM_OSAL_USE_ESP_TIMER
    return esp_timer_is_active(callout->handle);
#else
    return xTimerIsTimerActive(callout->handle) == pdTRUE;
#endif
}

btdm_osal_time_t IRAM_ATTR
wr_btdm_osal_callout_get_ticks(struct btdm_osal_callout *co)
{
#if BTDM_OSAL_USE_ESP_TIMER

    uint32_t exp = 0;

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    uint64_t expiry = 0;
    esp_err_t err;

    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;

    // Fetch expiry time in microseconds
    err = esp_timer_get_expiry_time((esp_timer_handle_t)(callout->handle), &expiry);
    if (err != ESP_OK) {
        // Error. Could not fetch the expiry time
        return 0;
    }

    // Convert microseconds to ticks
    btdm_osal_time_ms_to_ticks((uint32_t)(expiry / 1000), &exp);
#else
    // esp_timer_get_expiry_time() is only available from IDF 5.0 onwards
    /* Returning 0 from here should not cause any effect.
     * Drawback of this approach is that existing code to reset timer would be called
     * more often (since the if condition to invoke reset timer would always succeed if
     * timer is active).
     */
    exp = 0;
#endif // ESP_IDF_VERSION

    return exp;
#else
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;
    return xTimerGetExpiryTime(callout->handle);
#endif
}

btdm_osal_time_t IRAM_ATTR
wr_btdm_osal_callout_remaining_ticks(struct btdm_osal_callout *co, btdm_osal_time_t now)
{
    btdm_osal_time_t rt;
    uint32_t exp = 0;

    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;

#if BTDM_OSAL_USE_ESP_TIMER
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    uint64_t expiry = 0;
    esp_err_t err;

    // Fetch expiry time in microseconds
    err = esp_timer_get_expiry_time((esp_timer_handle_t)(callout->handle), &expiry);
    if (err != ESP_OK) {
        // Error. Could not fetch the expiry time
        return 0;
    }

    // Convert microseconds to ticks
    btdm_osal_time_ms_to_ticks((uint32_t)(expiry / 1000), &exp);
#else
    // esp_timer_get_expiry_time() is only available from IDF 5.0 onwards
    // Set expiry to 0
    exp = 0;
#endif // ESP_IDF_VERSION
#else
    exp = xTimerGetExpiryTime(callout->handle);
#endif

    if (exp > now) {
        rt = exp - now;
    } else {
        rt = 0;
    }

    return rt;
}

void IRAM_ATTR
wr_btdm_osal_callout_set_arg(struct btdm_osal_callout *co, void *arg)
{
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;
    struct btdm_osal_event_freertos *event = (struct btdm_osal_event_freertos *)callout->ev.event;
    event->arg = arg;
}

#if 0
void IRAM_ATTR
wr_btdm_osal_callout_mem_reset(struct btdm_osal_callout *co)
{
    struct btdm_osal_callout_freertos *callout = (struct btdm_osal_callout_freertos *)co->co;

    BTDM_OSAL_ASSERT(callout);
    BTDM_OSAL_ASSERT(callout->handle);

    btdm_osal_event_reset(&callout->ev);
}
#endif

/*
 ***************************************************************************************************
 * BTDM OSAL Time
 ***************************************************************************************************
 */
uint32_t IRAM_ATTR
wr_btdm_osal_time_get(void)
{
#if BTDM_OSAL_USE_ESP_TIMER
    return esp_timer_get_time() / 1000;
#else
    return xTaskGetTickCountFromISR();
#endif
}

btdm_osal_error_t IRAM_ATTR
wr_btdm_osal_time_ms_to_ticks(uint32_t ms, btdm_osal_time_t *out_ticks)
{
    uint64_t ticks;
#if BTDM_OSAL_USE_ESP_TIMER
    ticks = (uint64_t)ms;
#else
    ticks = ((uint64_t)ms * configTICK_RATE_HZ) / 1000;
#endif
    if (ticks > UINT32_MAX) {
        return BTDM_OSAL_EINVAL;
    }

    *out_ticks = ticks;

    return 0;
}

btdm_osal_error_t IRAM_ATTR
btdm_osal_time_ticks_to_ms(btdm_osal_time_t ticks, uint32_t *out_ms)
{
    uint64_t ms;
#if BTDM_OSAL_USE_ESP_TIMER
    ms = ((uint64_t)ticks);
#else
    ms = ((uint64_t)ticks * 1000) / configTICK_RATE_HZ;
#endif
    if (ms > UINT32_MAX) {
        return BTDM_OSAL_EINVAL;
    }

    *out_ms = ms;

    return 0;
}

btdm_osal_time_t IRAM_ATTR
wr_btdm_osal_time_ms_to_ticks32(uint32_t ms)
{
#if BTDM_OSAL_USE_ESP_TIMER
    return ms;
#else
    return ms * configTICK_RATE_HZ / 1000;
#endif
}

uint32_t IRAM_ATTR
wr_btdm_osal_time_ticks_to_ms32(btdm_osal_time_t ticks)
{
#if BTDM_OSAL_USE_ESP_TIMER
    return ticks;
#else
    return ticks * 1000 / configTICK_RATE_HZ;
#endif
}

uint32_t IRAM_ATTR
wr_btdm_osal_get_time_forever(void)
{
    return portMAX_DELAY;
}

/*
 ***************************************************************************************************
 * BTDM OSAL Hw Critical
 ***************************************************************************************************
 */
uint32_t IRAM_ATTR
wr_btdm_osal_hw_enter_critical(void)
{
    BaseType_t core;

    portENTER_CRITICAL_SAFE(&s_btsm_osal_intr_mutex);
    core = xPortGetCoreID();
    if (core >= 0 && core < portNUM_PROCESSORS) {
        ++s_btdm_osal_intr_nest[core];
    }
    return 0;
}

uint8_t IRAM_ATTR
wr_btdm_osal_hw_is_in_critical(void)
{
    UBaseType_t ps = portSET_INTERRUPT_MASK_FROM_ISR();
    BaseType_t core = xPortGetCoreID();
    uint8_t nest = (core >= 0 && core < portNUM_PROCESSORS) ? s_btdm_osal_intr_nest[core] : 0;

    portCLEAR_INTERRUPT_MASK_FROM_ISR(ps);
    return nest;
}

void IRAM_ATTR
wr_btdm_osal_hw_exit_critical(uint32_t ctx)
{
    BaseType_t core;

    ESP_UNUSED(ctx);
    core = xPortGetCoreID();
    if (core >= 0 && core < portNUM_PROCESSORS && s_btdm_osal_intr_nest[core] > 0) {
        --s_btdm_osal_intr_nest[core];
    }
    portEXIT_CRITICAL_SAFE(&s_btsm_osal_intr_mutex);
}

/*
 ***************************************************************************************************
 * BTDM OSAL Task
 ***************************************************************************************************
 */
int
wr_btdm_osal_task_create(btdm_osal_task_fn *fn, const char *name, uint32_t stack_size, void *arg,
                         uint32_t priority, btdm_osal_task_handle_t *task_handle, uint32_t core_id)
{
    return xTaskCreatePinnedToCore(fn, name, stack_size, arg, priority, (TaskHandle_t *)task_handle,
                                   (core_id < portNUM_PROCESSORS ? core_id : tskNO_AFFINITY)) ==
                   pdPASS
               ? BTDM_OSAL_OK
               : BTDM_OSAL_ERROR;
}

void
wr_btdm_osal_task_delete(btdm_osal_task_handle_t task_handle)
{
    vTaskDelete(task_handle);
}

/*
 ***************************************************************************************************
 * BTDM OSAL Interrupt
 ***************************************************************************************************
 */
static void
interrupt_alloc_ipc_func(struct btdm_intr_alloc_params *params)
{
    params->rsp = esp_intr_alloc(params->cp.source, params->cp.flags, params->cp.handler,
                                 params->cp.arg, params->cp.ret_handle_in);
}

int
wr_btdm_osal_intr_alloc(int src, int flags, btdm_osal_intr_fn *fn, void *arg,
                        btdm_osal_intr_handle_t *intr_handle)
{
    struct btdm_intr_alloc_params params = {
        .cp.source = src,
        .cp.flags = ESP_INTR_FLAG_LEVEL3,
        .cp.handler = (intr_handler_t)fn,
        .cp.arg = arg,
        .cp.ret_handle_in = (intr_handle_t *)intr_handle,
    };

    if (!flags) {
        params.cp.flags |= ESP_INTR_FLAG_IRAM;
    }

#if !CONFIG_FREERTOS_UNICORE
    esp_ipc_call_blocking(CONFIG_BT_CTRL_PINNED_TO_CORE, (esp_ipc_func_t)interrupt_alloc_ipc_func,
                          &params);
#else
    interrupt_alloc_ipc_func(&params);
#endif

    return params.rsp;
}

int
wr_btdm_osal_intr_free(btdm_osal_intr_handle_t intr_handle)
{
    return esp_intr_free(intr_handle);
}

/*
 ***************************************************************************************************
 * BTDM OSAL Malloc
 ***************************************************************************************************
 */
void *
wr_btdm_osal_malloc(uint32_t size, btdm_osal_malloc_flag_t flags)
{
    void *ptr;

#if UC_BT_CTRL_ALLOW_MALLOC_FROM_SPIRAM
    if (flags & BTDM_OSAL_MALLOC_F_ALLOW_SPIRAM) {
        ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    } else
#endif // UC_BT_CTRL_ALLOW_MALLOC_FROM_SPIRAM
    {
        ptr = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA);
    }

#if BTDM_MEM_DEBUG
    if (ptr) {
        btdm_mem_debug_record(ptr, size);
    }
#endif // BTDM_MEM_DEBUG

    return ptr;
}

void
wr_btdm_osal_free(void *ptr)
{
#if BTDM_MEM_DEBUG
    btdm_mem_debug_clear(ptr);
#endif // BTDM_MEM_DEBUG

    heap_caps_free(ptr);
}

#if !CONFIG_BT_CTRL_MULTI_LINK_ENABLED
void *
wr_btdm_osal_mmgmt_block_malloc(uint32_t size)
{
    uint32_t *addr;

    // TODO: Only ble controller uses this function
    addr = btdm_osal_malloc(size + 4, 0);
    if (!addr) {
        return NULL;
    }

    *addr = (5 << 29) | ((size + 4) >> 2);

    return (void *)((uint32_t)addr + 4);
}
void
wr_btdm_osal_mmgmt_block_free(void *ptr)
{
    void *actual_addr;

    // TODO: Only ble controller uses this function
    actual_addr = (void *)ptr - 4;
    return btdm_osal_free(actual_addr);
}

void
wr_btdm_osal_mmgmt_block_copy(void *dst, const void *src, uint16_t size)
{
    // TODO: Only ble controller uses this function
    extern void r_ble_lll_mmgmt_block_copy(void *addr0, void *addr1, uint16_t size);
    r_ble_lll_mmgmt_block_copy((void *)dst, (void *)src, size);
}
#endif /* !CONFIG_BT_CTRL_MULTI_LINK_ENABLED */

/*
 ***************************************************************************************************
 * BTDM OSAL Efuse
 ***************************************************************************************************
 */
int
wr_btdm_osal_read_efuse_mac(uint8_t *mac)
{
    ESP_ERROR_CHECK(esp_read_mac((uint8_t *)mac, ESP_MAC_BT));
    return 0;
}

/*
 ***************************************************************************************************
 * BTDM OSAL Rand
 ***************************************************************************************************
 */
void
wr_btdm_osal_srand(uint32_t seed)
{
    srand(seed);
}

int
wr_btdm_osal_rand(void)
{
#if CONFIG_SOC_RNG_SUPPORTED
    return (int)esp_random();
#else
    static bool first = true;

    if (first) {
        uint8_t mac[6];
        uint32_t seed;

        ESP_LOGW(TAG, "Hardware RNG not supported; using insecure software random instead.");
        first = false;
        btdm_osal_read_efuse_mac(mac);
        seed = (mac[2] << 24) | (mac[3] << 16) | (mac[4] << 8) | mac[5];
        srand(seed);
    }

    return rand();
#endif // CONFIG_SOC_RNG_SUPPORTED
}

/*
 ***************************************************************************************************
 * BTDM OSAL Initialization
 ***************************************************************************************************
 */
int
btdm_osal_elem_mempool_init(btdm_osal_elem_num_t *elem_num)
{
    int rc;

    s_btdm_osal_evtq_deepth = elem_num->evt_count;

    if (elem_num->evt_count) {
        s_btdm_osal_ev_buf = btdm_osal_malloc(
            BTDM_MEMPOOL_SIZE(elem_num->evt_count, sizeof(struct btdm_osal_event_freertos)) *
                sizeof(btdm_membuf_t),
            0);
        if (!s_btdm_osal_ev_buf) {
            return -1;
        }
        rc = btdm_mempool_init(&s_btdm_osal_ev_pool, elem_num->evt_count,
                               sizeof(struct btdm_osal_event_freertos), s_btdm_osal_ev_buf,
                               "s_btdm_osal_ev_pool");
        if (rc) {
            return -2;
        }
        btdm_mempool_flags_set(&s_btdm_osal_ev_pool, BTDM_MEMPOOL_F_CONTROLLER);
    }

    if (elem_num->co_count) {
        s_btdm_osal_co_buf = btdm_osal_malloc(
            BTDM_MEMPOOL_SIZE(elem_num->co_count, sizeof(struct btdm_osal_callout_freertos)) *
                sizeof(btdm_membuf_t),
            0);
        if (!s_btdm_osal_co_buf) {
            return -3;
        }
        rc = btdm_mempool_init(&s_btdm_osal_co_pool, elem_num->co_count,
                               sizeof(struct btdm_osal_callout_freertos), s_btdm_osal_co_buf,
                               "s_btdm_osal_co_pool");
        if (rc) {
            return -4;
        }
        btdm_mempool_flags_set(&s_btdm_osal_co_pool, BTDM_MEMPOOL_F_CONTROLLER);
    }

    return 0;
}

void
btdm_osal_elem_mempool_deinit(void)
{
    if (s_btdm_osal_ev_buf) {
        BTDM_OSAL_ASSERT(s_btdm_osal_ev_pool.mp_num_free == s_btdm_osal_ev_pool.mp_num_blocks);
        btdm_mempool_deinit(&s_btdm_osal_ev_pool);
        btdm_osal_free(s_btdm_osal_ev_buf);
        s_btdm_osal_ev_buf = NULL;
    }


    if (s_btdm_osal_co_buf) {
        BTDM_OSAL_ASSERT(s_btdm_osal_co_pool.mp_num_free == s_btdm_osal_co_pool.mp_num_blocks);
        btdm_mempool_deinit(&s_btdm_osal_co_pool);
        btdm_osal_free(s_btdm_osal_co_buf);
        s_btdm_osal_co_buf = NULL;
    }
}
