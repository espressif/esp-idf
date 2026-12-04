/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <string.h>
#include "unity.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_private/esp_sleep_internal.h"
#include "esp_private/esp_pmu.h"
#include "test_utils.h"

#ifndef TEST_SUFFIX_STR
#define TEST_SUFFIX_STR "_0000"
#endif

#define TEST_DEFAULT_SSID "SSID_" CONFIG_IDF_TARGET TEST_SUFFIX_STR
#define TEST_DEFAULT_PWD "PASS_" CONFIG_IDF_TARGET TEST_SUFFIX_STR
#define TEST_DEFAULT_CHANNEL (6)
#define CONNECT_TIMEOUT_MS (15000)
#define SLEEP_SAMPLE_TIMEOUT_MS (5000)

#define GOT_IP_EVENT (BIT0)
#define WIFI_AP_STA_CONNECTED_EVENT (BIT1)

/*
 * Expected light-sleep PD for TOP / modem (1 = may power down, 0 = stays on).
 * Same for wifi idle (init/stop) and wifi started.
 */
#if CONFIG_MAC_BB_PD
#define EXPECT_PD_MODEM 1
#if CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP
#define EXPECT_PD_TOP   1
#else
#define EXPECT_PD_TOP   0
#endif
#else
#define EXPECT_PD_MODEM 0
#define EXPECT_PD_TOP 0
#endif

static const char *TAG = "wifi_ps";
static EventGroupHandle_t s_wifi_events;
static esp_netif_t *s_ap_netif;
static esp_netif_t *s_sta_netif;
static esp_sleep_context_t s_sleep_ctx;
static bool s_sta_auto_reconnect;

void test_wifi_ps_prepare(void)
{
    esp_sleep_set_sleep_context(&s_sleep_ctx);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;
    if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *event = (wifi_event_sta_disconnected_t *)event_data;
        ESP_LOGI(TAG, "sta disconnected, reason=%u", event->reason);
        if (s_sta_auto_reconnect) {
            TEST_ESP_OK(esp_wifi_connect());
        }
    } else if (event_id == WIFI_EVENT_AP_STACONNECTED && s_wifi_events) {
        xEventGroupSetBits(s_wifi_events, WIFI_AP_STA_CONNECTED_EVENT);
    }
}

static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;
    (void)event_data;
    if (event_id == IP_EVENT_STA_GOT_IP && s_wifi_events) {
        xEventGroupSetBits(s_wifi_events, GOT_IP_EVENT);
    }
}

static void event_init(void)
{
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, &ip_event_handler, NULL));
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_wifi_events == NULL) {
        s_wifi_events = xEventGroupCreate();
    }
    xEventGroupClearBits(s_wifi_events, 0x00ffffff);
}

static void event_deinit(void)
{
    ESP_ERROR_CHECK(esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler));
    ESP_ERROR_CHECK(esp_event_handler_unregister(IP_EVENT, ESP_EVENT_ANY_ID, &ip_event_handler));
    esp_netif_destroy_default_wifi(s_sta_netif);
    esp_netif_destroy_default_wifi(s_ap_netif);
    s_sta_netif = NULL;
    s_ap_netif = NULL;
    ESP_ERROR_CHECK(esp_event_loop_delete_default());
    if (s_wifi_events) {
        vEventGroupDelete(s_wifi_events);
        s_wifi_events = NULL;
    }
}

static void wifi_driver_init(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    TEST_ESP_OK(esp_wifi_init(&cfg));
}

/* A failed case can leave the default event loop in place. Drop it before the next case. */
static void release_previous(void)
{
    if (s_wifi_events == NULL) {
        return;
    }
    s_sta_auto_reconnect = false;
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_deinit();
    event_deinit();
}

static void wifi_driver_deinit(void)
{
    s_sta_auto_reconnect = false;
    TEST_ESP_OK(esp_wifi_stop());
    TEST_ESP_OK(esp_wifi_deinit());
}

static void start_softap(void)
{
    release_previous();
    wifi_config_t w_config = {
        .ap = {
            .ssid = TEST_DEFAULT_SSID,
            .password = TEST_DEFAULT_PWD,
            .ssid_len = strlen(TEST_DEFAULT_SSID),
            .channel = TEST_DEFAULT_CHANNEL,
            .authmode = WIFI_AUTH_WPA2_PSK,
            .max_connection = 4,
            .beacon_interval = 100,
        },
    };
    event_init();
    wifi_driver_init();
    TEST_ESP_OK(esp_wifi_set_mode(WIFI_MODE_AP));
    TEST_ESP_OK(esp_wifi_set_config(WIFI_IF_AP, &w_config));
    TEST_ESP_OK(esp_wifi_start());
}

static void start_sta(void)
{
    release_previous();
    event_init();
    wifi_driver_init();
    TEST_ESP_OK(esp_wifi_set_mode(WIFI_MODE_STA));
    TEST_ESP_OK(esp_wifi_start());
}

static void connect_sta(void)
{
    wifi_config_t w_config = {
        .sta = {
            .ssid = TEST_DEFAULT_SSID,
            .password = TEST_DEFAULT_PWD,
        },
    };
    TEST_ESP_OK(esp_wifi_set_config(WIFI_IF_STA, &w_config));
    s_sta_auto_reconnect = true;
    xEventGroupClearBits(s_wifi_events, GOT_IP_EVENT);
    TEST_ESP_OK(esp_wifi_connect());
    EventBits_t bits = xEventGroupWaitBits(s_wifi_events, GOT_IP_EVENT, pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
    s_sta_auto_reconnect = false;
    TEST_ASSERT(bits & GOT_IP_EVENT);
}

static void stop_wifi(void)
{
    wifi_driver_deinit();
    event_deinit();
    vTaskDelay(pdMS_TO_TICKS(200));
}

/* Wait until one light sleep completes and return its sleep_flags. */
static uint32_t sample_sleep_flags(void)
{
    uint32_t start = s_sleep_ctx.lightsleep_cnt;
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(SLEEP_SAMPLE_TIMEOUT_MS);
    while (s_sleep_ctx.lightsleep_cnt == start && xTaskGetTickCount() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    TEST_ASSERT_MESSAGE(s_sleep_ctx.lightsleep_cnt != start, "light sleep did not run");
    return s_sleep_ctx.sleep_flags;
}

static void assert_pd(uint32_t flags, int top, int modem)
{
    TEST_ASSERT_EQUAL(top ? PMU_SLEEP_PD_TOP : 0, flags & PMU_SLEEP_PD_TOP);
    TEST_ASSERT_EQUAL(modem ? PMU_SLEEP_PD_MODEM : 0, flags & PMU_SLEEP_PD_MODEM);
}

static void assert_no_light_sleep(void)
{
    uint32_t slept = s_sleep_ctx.lightsleep_cnt;
    vTaskDelay(pdMS_TO_TICKS(SLEEP_SAMPLE_TIMEOUT_MS));
    TEST_ASSERT_EQUAL_UINT32(slept, s_sleep_ctx.lightsleep_cnt);
}

static void host_softap(void)
{
    start_softap();
    unity_send_signal("AP_STARTED");
    EventBits_t bits = xEventGroupWaitBits(s_wifi_events, WIFI_AP_STA_CONNECTED_EVENT, pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
    TEST_ASSERT(bits & WIFI_AP_STA_CONNECTED_EVENT);
    /* Keep the SoftAP up until the STA finishes sampling sleep flags. */
    unity_wait_for_signal("STA_DONE");
    stop_wifi();
}

static void run_sta_connected_case(wifi_ps_type_t ps, bool expect_light_sleep)
{
    start_sta();
    unity_wait_for_signal("AP_STARTED");
    connect_sta();
    TEST_ESP_OK(esp_wifi_set_ps(ps));
    if (expect_light_sleep) {
        assert_pd(sample_sleep_flags(), EXPECT_PD_TOP, EXPECT_PD_MODEM);
    } else {
        assert_no_light_sleep();
    }
    unity_send_signal("STA_DONE");
    stop_wifi();
}

/* WiFi initialized, not started. */
TEST_CASE("wifi_ps after wifi init", "[wifi_power_save]")
{
    wifi_driver_init();
#if CONFIG_ESP_WIFI_ENHANCED_LIGHT_SLEEP
    /* Enhanced light sleep skips light sleep until esp_wifi_start() sets phy_link_done. */
    assert_no_light_sleep();
#else
    assert_pd(sample_sleep_flags(), EXPECT_PD_TOP, EXPECT_PD_MODEM);
#endif
    TEST_ESP_OK(esp_wifi_deinit());
}

static void sta_connected_min_modem(void)
{
    run_sta_connected_case(WIFI_PS_MIN_MODEM, true);
}

static void sta_connected_max_modem(void)
{
    run_sta_connected_case(WIFI_PS_MAX_MODEM, true);
}

/* STA connected, WIFI_PS_NONE. Light sleep does not run. */
static void sta_connected_none_ps(void)
{
    run_sta_connected_case(WIFI_PS_NONE, false);
}

/* STA connected with min modem, stopped, slept, then restarted and reconnected. */
static void sta_after_stop(void)
{
    start_sta();
    unity_wait_for_signal("AP_STARTED");
    connect_sta();
    TEST_ESP_OK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    assert_pd(sample_sleep_flags(), EXPECT_PD_TOP, EXPECT_PD_MODEM);
    TEST_ESP_OK(esp_wifi_stop());
    assert_pd(sample_sleep_flags(), EXPECT_PD_TOP, EXPECT_PD_MODEM);
    TEST_ESP_OK(esp_wifi_start());
    connect_sta();
    TEST_ESP_OK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    assert_pd(sample_sleep_flags(), EXPECT_PD_TOP, EXPECT_PD_MODEM);
    unity_send_signal("STA_DONE");
    stop_wifi();
}

/* STA connected, WIFI_PS_MIN_MODEM. */
TEST_CASE_MULTIPLE_DEVICES("wifi_ps sta connected min modem", "[wifi_power_save][timeout=90]",
                           sta_connected_min_modem, host_softap);

/* STA connected, WIFI_PS_MAX_MODEM. */
TEST_CASE_MULTIPLE_DEVICES("wifi_ps sta connected max modem", "[wifi_power_save][timeout=90]",
                           sta_connected_max_modem, host_softap);

/* STA connected, WIFI_PS_NONE. */
TEST_CASE_MULTIPLE_DEVICES("wifi_ps sta connected ps none", "[wifi_power_save][timeout=90]",
                           sta_connected_none_ps, host_softap);

/* STA after esp_wifi_stop. */
TEST_CASE_MULTIPLE_DEVICES("wifi_ps after wifi stop", "[wifi_power_save][timeout=90]",
                           sta_after_stop, host_softap);
