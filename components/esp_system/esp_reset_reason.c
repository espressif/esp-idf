/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include "esp_system.h"
#include "esp_private/system_internal.h"
#include "rom/rtc.h"

static esp_reset_reason_t s_reset_reason;

/* The reset reason hint is stored in RTC_RESET_CAUSE_REG, an RTC store register which keeps its value across
 * software resets. On most targets the same register holds the deep sleep wake stub entry address
 * (RTC_ENTRY_ADDR_REG). Sharing it is safe because the wake stub is only used after a deep sleep reset, and the
 * hint is only used after a software reset.
 *
 * The hint is replicated in the low and high half-words. In addition to that, MSB is set to 1, which doesn't
 * happen when the register contains a deep sleep wake stub address.
 */
#define RST_REASON_BIT  0x80000000
#define RST_REASON_MASK 0x7FFF
#define RST_REASON_SHIFT 16

/* in IRAM, can be called from panic handler */
void esp_reset_reason_set_hint(esp_reset_reason_t hint)
{
    assert((hint & (~RST_REASON_MASK)) == 0);
    uint32_t val = hint | (hint << RST_REASON_SHIFT) | RST_REASON_BIT;
    REG_WRITE(RTC_RESET_CAUSE_REG, val);
}

/* in IRAM, can be called from panic handler */
esp_reset_reason_t esp_reset_reason_get_hint(void)
{
    uint32_t reset_reason_hint = REG_READ(RTC_RESET_CAUSE_REG);
    uint32_t high = (reset_reason_hint >> RST_REASON_SHIFT) & RST_REASON_MASK;
    uint32_t low = reset_reason_hint & RST_REASON_MASK;
    if ((reset_reason_hint & RST_REASON_BIT) == 0 || high != low) {
        return ESP_RST_UNKNOWN;
    }
    return (esp_reset_reason_t) low;
}

static void esp_reset_reason_clear_hint(void)
{
    REG_WRITE(RTC_RESET_CAUSE_REG, 0);
}

static esp_reset_reason_t resolve_reset_reason(esp_reset_reason_t hw_reason, esp_reset_reason_t hint)
{
    /* Panics, watchdogs and brownouts handled in software restart the chip with a software reset.
     * The hint set before the restart tells them apart from a plain esp_restart(). */
    if (hw_reason == ESP_RST_SW &&
            (hint == ESP_RST_PANIC ||
             hint == ESP_RST_BROWNOUT ||
             hint == ESP_RST_TASK_WDT ||
             hint == ESP_RST_INT_WDT)) {
        return hint;
    }
    return hw_reason;
}

static void __attribute__((constructor)) esp_reset_reason_init(void)
{
    esp_reset_reason_t hint = esp_reset_reason_get_hint();
    s_reset_reason = resolve_reset_reason(esp_reset_reason_get_hw_reason(), hint);
    if (hint != ESP_RST_UNKNOWN) {
        esp_reset_reason_clear_hint();
    }
}

esp_reset_reason_t esp_reset_reason(void)
{
    return s_reset_reason;
}
