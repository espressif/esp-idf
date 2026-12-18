/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log_write.h"
#include "unity.h"

static const char *TAG = "TEST_CPP";

static char s_log[256];
static size_t s_log_len;

static int capture_vprintf(const char *fmt, va_list args)
{
    if (s_log_len + 1 >= sizeof(s_log)) {
        return 0;
    }
    int wrote = vsnprintf(s_log + s_log_len, sizeof(s_log) - s_log_len, fmt, args);
    if (wrote > 0) {
        size_t take = (size_t)wrote;
        if (s_log_len + take >= sizeof(s_log)) {
            take = sizeof(s_log) - s_log_len - 1;
        }
        s_log_len += take;
        s_log[s_log_len] = '\0';
    }
    return wrote;
}

static void log_reset(void)
{
    s_log_len = 0;
    s_log[0] = '\0';
}

static void return_void_on_false_no_args(bool cond, bool *reached_end)
{
    ESP_RETURN_VOID_ON_FALSE(cond, TAG, "condition failed");
    *reached_end = true;
}

static void return_void_on_false_with_args(bool cond, int code, bool *reached_end)
{
    (void)code;
    ESP_RETURN_VOID_ON_FALSE(cond, TAG, "condition failed: %d", code);
    *reached_end = true;
}

static void return_void_on_false_isr_no_args(bool cond, bool *reached_end)
{
    ESP_RETURN_VOID_ON_FALSE_ISR(cond, TAG, "isr condition failed");
    *reached_end = true;
}

static void return_void_on_false_isr_with_args(bool cond, int code, bool *reached_end)
{
    (void)code;
    ESP_RETURN_VOID_ON_FALSE_ISR(cond, TAG, "isr condition failed: %d", code);
    *reached_end = true;
}

TEST_CASE("ESP_RETURN_VOID_ON_FALSE works in C++20", "[esp_check]")
{
    bool reached = false;
    vprintf_like_t prev = esp_log_set_vprintf(capture_vprintf);

    log_reset();
    return_void_on_false_no_args(true, &reached);
    TEST_ASSERT_TRUE(reached);
    TEST_ASSERT_EQUAL_UINT(0, s_log_len);

    reached = false;
    log_reset();
    return_void_on_false_no_args(false, &reached);
    TEST_ASSERT_FALSE(reached);
#if !defined(CONFIG_COMPILER_OPTIMIZATION_CHECKS_SILENT) && \
    !defined(CONFIG_COMPILER_OPTIMIZATION_CHECK_LEVEL_SILENT) && \
    !defined(CONFIG_COMPILER_OPTIMIZATION_CHECKS_ADDRESS_ONLY)
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(s_log, TAG), s_log);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(s_log, "condition failed"), s_log);
#endif

    reached = false;
    log_reset();
    return_void_on_false_with_args(true, 42, &reached);
    TEST_ASSERT_TRUE(reached);
    TEST_ASSERT_EQUAL_UINT(0, s_log_len);

    reached = false;
    log_reset();
    return_void_on_false_with_args(false, 42, &reached);
    TEST_ASSERT_FALSE(reached);
#if !defined(CONFIG_COMPILER_OPTIMIZATION_CHECKS_SILENT) && \
    !defined(CONFIG_COMPILER_OPTIMIZATION_CHECK_LEVEL_SILENT) && \
    !defined(CONFIG_COMPILER_OPTIMIZATION_CHECKS_ADDRESS_ONLY)
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(s_log, TAG), s_log);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(s_log, "condition failed: 42"), s_log);
#endif

    esp_log_set_vprintf(prev);

    reached = false;
    return_void_on_false_isr_no_args(true, &reached);
    TEST_ASSERT_TRUE(reached);

    reached = false;
    return_void_on_false_isr_no_args(false, &reached);
    TEST_ASSERT_FALSE(reached);

    reached = false;
    return_void_on_false_isr_with_args(true, 7, &reached);
    TEST_ASSERT_TRUE(reached);

    reached = false;
    return_void_on_false_isr_with_args(false, 7, &reached);
    TEST_ASSERT_FALSE(reached);
}
