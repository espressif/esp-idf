/*
 * wpa_supplicant/hostapd / Internal implementation of OS specific functions
 * Copyright (c) 2005-2006, Jouni Malinen <j@w1.fi>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Alternatively, this software may be distributed under the terms of BSD
 * license.
 *
 * See README and COPYING for more details.
 *
 * This file is an example of operating system specific  wrapper functions.
 * This version implements many of the functions internally, so it can be used
 * to fill in missing functions from the target system C libraries.
 *
 * Some of the functions are using standard C library calls in order to keep
 * this file in working condition to allow the functions to be tested on a
 * Linux target. Please note that OS_NO_C_LIB_DEFINES needs to be defined for
 * this file to work correctly. Note that these implementations are only
 * examples and are not optimized for speed.
 */

#include "os.h"
#include <stdlib.h>
#include <unistd.h>
#include <sys/time.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "utils/common.h"
#include "utils/const_time.h"
#include "mbedtls/platform_util.h"

int os_memcmp_const_impl(const void *a, const void *b, size_t len)
{
    return const_time_memcmp(a, b, len);
}

int os_get_time(struct os_time *t)
{
    struct timeval tv;
    int ret = gettimeofday(&tv, NULL);
    t->sec = (os_time_t) tv.tv_sec;
    t->usec = tv.tv_usec;
    return ret;
}

#if !CONFIG_ESP_WIFI_ENABLED && !CONFIG_ESP_HOST_WIFI_ENABLED
int os_get_reltime(struct os_reltime *t)
{
    int64_t usec = esp_timer_get_time();
    t->sec = (os_time_t)(usec / 1000000);
    t->usec = (suseconds_t)(usec % 1000000);
    return 0;
}
#endif

unsigned long os_random(void)
{
    return esp_random();
}

int os_get_random(unsigned char *buf, size_t len)
{
    esp_fill_random(buf, len);
    return 0;
}

void os_sleep(os_time_t sec, os_time_t usec)
{
    if (sec) {
        sleep(sec);
    }
    if (usec) {
        usleep(usec);
    }
}

#ifdef CONFIG_CRYPTO_MBEDTLS
void forced_memzero(void *ptr, size_t len)
{
    mbedtls_platform_zeroize(ptr, len);
}
#endif

#if !CONFIG_ESP_WIFI_ENABLED && !CONFIG_ESP_HOST_WIFI_ENABLED
typedef struct {
    SemaphoreHandle_t handle;
    bool recursive;
} os_freertos_mutex_t;

void *os_freertos_mutex_create(bool recursive)
{
    os_freertos_mutex_t *mutex = calloc(1, sizeof(*mutex));
    if (!mutex) {
        return NULL;
    }
    mutex->recursive = recursive;
    mutex->handle = recursive ? xSemaphoreCreateRecursiveMutex() : xSemaphoreCreateMutex();
    if (!mutex->handle) {
        free(mutex);
        return NULL;
    }
    return mutex;
}

int os_freertos_mutex_lock(void *opaque)
{
    os_freertos_mutex_t *mutex = (os_freertos_mutex_t *)opaque;
    if (!mutex || !mutex->handle) {
        return pdFALSE;
    }
    return mutex->recursive ?
           xSemaphoreTakeRecursive(mutex->handle, portMAX_DELAY) :
           xSemaphoreTake(mutex->handle, portMAX_DELAY);
}

int os_freertos_mutex_unlock(void *opaque)
{
    os_freertos_mutex_t *mutex = (os_freertos_mutex_t *)opaque;
    if (!mutex || !mutex->handle) {
        return pdFALSE;
    }
    return mutex->recursive ?
           xSemaphoreGiveRecursive(mutex->handle) :
           xSemaphoreGive(mutex->handle);
}

void os_freertos_mutex_delete(void *opaque)
{
    os_freertos_mutex_t *mutex = (os_freertos_mutex_t *)opaque;
    if (!mutex) {
        return;
    }
    if (mutex->handle) {
        vSemaphoreDelete(mutex->handle);
    }
    free(mutex);
}

void *os_freertos_semphr_create(unsigned max_count, unsigned init_count)
{
    if (max_count == 0 || init_count > max_count) {
        return NULL;
    }
    return xSemaphoreCreateCounting(max_count, init_count);
}
#endif /* !CONFIG_ESP_WIFI_ENABLED && !CONFIG_ESP_HOST_WIFI_ENABLED */

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
typedef struct os_freertos_timer_entry {
    void *key;
    esp_timer_handle_t timer;
    uint32_t users; /* protected by s_timer_map_lock */
    struct os_freertos_timer_entry *next;
} os_freertos_timer_entry_t;

static portMUX_TYPE s_timer_map_lock = portMUX_INITIALIZER_UNLOCKED;
static os_freertos_timer_entry_t *s_timer_map;

static os_freertos_timer_entry_t *timer_find_locked(void *key)
{
    for (os_freertos_timer_entry_t *entry = s_timer_map; entry; entry = entry->next) {
        if (entry->key == key) {
            return entry;
        }
    }
    return NULL;
}

static os_freertos_timer_entry_t *timer_entry_acquire(void *key)
{
    os_freertos_timer_entry_t *entry = NULL;
    portENTER_CRITICAL(&s_timer_map_lock);
    entry = timer_find_locked(key);
    if (entry) {
        entry->users++;
    }
    portEXIT_CRITICAL(&s_timer_map_lock);
    return entry;
}

static void timer_entry_release(os_freertos_timer_entry_t *entry)
{
    if (!entry) {
        return;
    }
    portENTER_CRITICAL(&s_timer_map_lock);
    if (entry->users > 0) {
        entry->users--;
    }
    portEXIT_CRITICAL(&s_timer_map_lock);
}

static void timer_entry_wait_unused(os_freertos_timer_entry_t *entry)
{
    for (;;) {
        portENTER_CRITICAL(&s_timer_map_lock);
        uint32_t users = entry->users;
        portEXIT_CRITICAL(&s_timer_map_lock);
        if (users == 0) {
            return;
        }
        vTaskDelay(1);
    }
}

void os_freertos_timer_done(void *ptimer)
{
    if (!ptimer) {
        return;
    }

    os_freertos_timer_entry_t *entry = NULL;
    portENTER_CRITICAL(&s_timer_map_lock);
    os_freertos_timer_entry_t **prev = &s_timer_map;
    while (*prev) {
        if ((*prev)->key == ptimer) {
            entry = *prev;
            *prev = entry->next;
            break;
        }
        prev = &(*prev)->next;
    }
    portEXIT_CRITICAL(&s_timer_map_lock);

    if (entry) {
        /*
         * Once removed from s_timer_map no new arm/disarm operation can
         * acquire this entry. Wait for operations that already hold a
         * lifetime reference, then synchronously quiesce an in-flight
         * callback before returning ownership of its argument to the caller.
         */
        timer_entry_wait_unused(entry);
        esp_err_t stop_ret = esp_timer_stop_blocking(entry->timer, portMAX_DELAY);
        if (stop_ret != ESP_OK && stop_ret != ESP_ERR_INVALID_STATE) {
            /* TIMER_TASK self-stop is non-blocking by design; esp_timer_delete()
             * still defers storage reclamation until the callback epilogue. */
        }
        (void)esp_timer_delete(entry->timer);
        free(entry);
    }
}

int os_freertos_timer_setfn(void *ptimer, void *pfunction, void *parg)
{
    if (!ptimer || !pfunction) {
        return -1;
    }

    /* setfn is lifecycle/configuration, not a rearm operation. Replace any
     * prior mapping so the callback/argument pair has one unambiguous owner. */
    os_freertos_timer_done(ptimer);

    os_freertos_timer_entry_t *entry = calloc(1, sizeof(*entry));
    if (!entry) {
        return -1;
    }

    esp_timer_create_args_t args = {
        .callback = (esp_timer_cb_t)pfunction,
        .arg = parg,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wpa_eloop",
        .skip_unhandled_events = false,
    };
    if (esp_timer_create(&args, &entry->timer) != ESP_OK) {
        free(entry);
        return -1;
    }
    entry->key = ptimer;

    portENTER_CRITICAL(&s_timer_map_lock);
    entry->next = s_timer_map;
    s_timer_map = entry;
    portEXIT_CRITICAL(&s_timer_map_lock);
    return 0;
}

void os_freertos_timer_disarm(void *ptimer)
{
    os_freertos_timer_entry_t *entry = timer_entry_acquire(ptimer);
    if (!entry) {
        return;
    }

    (void)esp_timer_stop(entry->timer);
    timer_entry_release(entry);
}

void os_freertos_timer_arm_us(void *ptimer, uint64_t usec, bool repeat_flag)
{
    os_freertos_timer_entry_t *entry = timer_entry_acquire(ptimer);
    if (!entry) {
        return;
    }

    (void)esp_timer_stop(entry->timer);
    if (usec == 0) {
        usec = 1;
    }
    if (repeat_flag) {
        (void)esp_timer_start_periodic(entry->timer, usec);
    } else {
        (void)esp_timer_start_once(entry->timer, usec);
    }
    timer_entry_release(entry);
}
#endif /* CONFIG_ESP_SUPPLICANT_SHARED_ELOOP */
