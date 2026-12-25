/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"

#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
#include "esp_log.h"
#include "esp_check.h"
#include "esp_ieee802154.h"
#include "esp_openthread_sleep.h"
#include "esp_pm.h"

static const char *TAG = "esp openthread sleep";
static esp_pm_lock_handle_t s_pm_lock = NULL;
static bool s_pm_lock_acquired = false;

esp_err_t esp_openthread_sleep_init(void)
{
    ESP_RETURN_ON_FALSE(s_pm_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "OpenThread PM lock already initialized");

    // Here we use APB_MAX because modem requires MODEM_REQUIRED_MIN_APB_CLK_FREQ.
    // No need for CPU_MAX to reduce current consumption during Rx window.
    ESP_RETURN_ON_ERROR(esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "ot_sleep", &s_pm_lock), TAG,
                        "Failed to create OpenThread PM lock");
    esp_err_t err = esp_pm_lock_acquire(s_pm_lock);
    if (err != ESP_OK) {
        esp_openthread_sleep_deinit();
        return err;
    }
    s_pm_lock_acquired = true;
    ESP_LOGI(TAG, "OpenThread PM lock initialized for light sleep");
    return ESP_OK;
}

esp_err_t esp_openthread_sleep_deinit(void)
{
    if (s_pm_lock != NULL) {
        if (s_pm_lock_acquired) {
            ESP_RETURN_ON_ERROR(esp_pm_lock_release(s_pm_lock), TAG, "Failed to release OpenThread PM lock");
            s_pm_lock_acquired = false;
        }
        ESP_RETURN_ON_ERROR(esp_pm_lock_delete(s_pm_lock), TAG, "Failed to delete OpenThread PM lock");
        s_pm_lock = NULL;
    }
    return ESP_OK;
}

void esp_openthread_sleep_process(void)
{
    assert(s_pm_lock != NULL);
    bool radio_sleeping = esp_ieee802154_get_state() == ESP_IEEE802154_RADIO_SLEEP;
    if (radio_sleeping && s_pm_lock_acquired) {
        ESP_RETURN_VOID_ON_ERROR(esp_pm_lock_release(s_pm_lock), TAG, "Failed to release OpenThread PM lock");
        s_pm_lock_acquired = false;
    } else if (!radio_sleeping && !s_pm_lock_acquired) {
        ESP_RETURN_VOID_ON_ERROR(esp_pm_lock_acquire(s_pm_lock), TAG, "Failed to acquire OpenThread PM lock");
        s_pm_lock_acquired = true;
    }
}
#endif // CONFIG_FREERTOS_USE_TICKLESS_IDLE
