/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_event.h"
#include "esp_http_client.h"
#include "test_http_client_event_post.h"

/* Posts come from the task that runs the test (perform() posts synchronously),
 * so the counters need no lock. */
static int s_redirect_posts;
static int s_last_redirect_status = -1;

esp_err_t __real_esp_event_post(esp_event_base_t event_base, int32_t event_id,
                                const void *event_data, size_t event_data_size, TickType_t ticks_to_wait);

esp_err_t __wrap_esp_event_post(esp_event_base_t event_base, int32_t event_id,
                                const void *event_data, size_t event_data_size, TickType_t ticks_to_wait)
{
    if (event_base != ESP_HTTP_CLIENT_EVENT) {
        return __real_esp_event_post(event_base, event_id, event_data, event_data_size, ticks_to_wait);
    }
    if (event_id != HTTP_EVENT_REDIRECT) {
        return ESP_OK;
    }
    s_redirect_posts++;
    if (event_data != NULL && event_data_size == sizeof(esp_http_client_redirect_event_data_t)) {
        s_last_redirect_status = ((const esp_http_client_redirect_event_data_t *)event_data)->status_code;
    }
    return ESP_OK;
}

void test_event_post_reset(void)
{
    s_redirect_posts = 0;
    s_last_redirect_status = -1;
}

int test_event_post_redirect_count(void)
{
    return s_redirect_posts;
}

int test_event_post_last_redirect_status(void)
{
    return s_last_redirect_status;
}
