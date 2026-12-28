/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/* The test app links with -Wl,--wrap=esp_event_post (main/CMakeLists.txt), so
 * every ESP_HTTP_CLIENT_EVENT the client posts to the default event loop ends
 * here, synchronously, instead of being queued; HTTP_EVENT_REDIRECT posts are
 * counted. Posts of other event bases go to the real esp_event_post(). */

/* Forgets every post counted so far. */
void test_event_post_reset(void);

/* The number of HTTP_EVENT_REDIRECT posts since the last reset. */
int test_event_post_redirect_count(void);

/* The status_code of the last HTTP_EVENT_REDIRECT posted, or -1 if none. */
int test_event_post_last_redirect_status(void);
