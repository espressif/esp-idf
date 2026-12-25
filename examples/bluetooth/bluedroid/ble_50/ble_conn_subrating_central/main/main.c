/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/****************************************************************************
*
* This demo showcases BLE Connection Subrating feature on Central side.
* It scans for BLE devices and connects to a peripheral device that supports
* Connection Subrating. After connection, it sets default subrate parameters
* and requests a subrate change to reduce power consumption.
*
****************************************************************************/

#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <stdio.h>
#include "nvs.h"
#include "nvs_flash.h"

#include "esp_bt.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_gatt_defs.h"
#include "esp_bt_main.h"
#include "esp_gatt_common_api.h"
#include "esp_bt_defs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "BLE_SUBRATING_CENTRAL"
#define PROFILE_NUM      1
#define PROFILE_A_APP_ID 0

static bool connect = false;
static uint16_t g_conn_handle = 0xFFFF;
static char remote_device_name[ESP_BLE_ADV_NAME_LEN_MAX] = "ESP_SUBRATE_PRH";

static esp_ble_ext_scan_params_t ext_scan_params = {
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .filter_policy = BLE_SCAN_FILTER_ALLOW_ALL,
    .scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE,
    .cfg_mask = ESP_BLE_GAP_EXT_SCAN_CFG_UNCODE_MASK,
    .uncoded_cfg = {BLE_SCAN_TYPE_ACTIVE, 0x40, 0x40},
    .coded_cfg = {BLE_SCAN_TYPE_ACTIVE, 0x40, 0x40},
};

// Connection parameters for different PHYs
static const esp_ble_conn_params_t phy_1m_conn_params = {
    .scan_interval = 0x40,
    .scan_window = 0x40,
    .interval_min = 0x18,   // 30ms
    .interval_max = 0x28,   // 50ms
    .latency = 0,
    .supervision_timeout = 0x1F4,  // 5s
    .min_ce_len = 0,
    .max_ce_len = 0,
};

static const esp_ble_conn_params_t phy_2m_conn_params = {
    .scan_interval = 0x40,
    .scan_window = 0x40,
    .interval_min = 0x18,
    .interval_max = 0x28,
    .latency = 0,
    .supervision_timeout = 0x1F4,
    .min_ce_len = 0,
    .max_ce_len = 0,
};

static const esp_ble_conn_params_t phy_coded_conn_params = {
    .scan_interval = 0x40,
    .scan_window = 0x40,
    .interval_min = 0x18,
    .interval_max = 0x28,
    .latency = 0,
    .supervision_timeout = 0x1F4,
    .min_ce_len = 0,
    .max_ce_len = 0,
};

struct gattc_profile_inst {
    esp_gattc_cb_t gattc_cb;
    uint16_t gattc_if;
    uint16_t app_id;
    uint16_t conn_id;
    esp_bd_addr_t remote_bda;
};

static struct gattc_profile_inst gl_profile_tab[PROFILE_NUM] = {
    [PROFILE_A_APP_ID] = {
        .gattc_cb = NULL,
        .gattc_if = ESP_GATT_IF_NONE,
    },
};

/** Clear connect-in-progress flag and restart indefinite extended scan (after failed open or disconnect). */
static void central_resume_ext_scan(void)
{
    connect = false;
    esp_err_t err = esp_ble_gap_start_ext_scan(0, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start ext scan failed, error = 0x%x", err);
    }
}

/**
 * @brief GATT client event handler
 */
static void gattc_profile_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param)
{
    if (param == NULL) {
        ESP_LOGE(TAG, "GATTC event handler received NULL param");
        return;
    }

    esp_ble_gattc_cb_param_t *p_data = (esp_ble_gattc_cb_param_t *)param;

    switch (event) {
    case ESP_GATTC_REG_EVT:
        ESP_LOGI(TAG, "GATT client register, status %d, app_id %d, gattc_if %d",
                 p_data->reg.status, p_data->reg.app_id, gattc_if);
        if (p_data->reg.status != ESP_GATT_OK) {
            ESP_LOGE(TAG, "GATT client register failed, status %d", p_data->reg.status);
            break;
        }
        gl_profile_tab[PROFILE_A_APP_ID].gattc_if = gattc_if;
        esp_err_t feat_ret = esp_ble_gap_set_host_feature(ESP_BLE_HOST_FEATURE_CONN_SUBRATING_HOST_SUPPORT, 1);
        if (feat_ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set Connection Subrating host feature, error = 0x%x", feat_ret);
        }
        // Set default subrate parameters
        esp_ble_default_subrate_param_t default_subrate_params = {
            .subrate_min = 0x0001,  // Minimum subrate factor
            .subrate_max = 0x000a,  // Maximum subrate factor (10x slower)
            .max_latency = 0x0009,  // Allow 9 intervals of latency
            .continuation_number = 0x0008, // Continuation number
            .supervision_timeout = 1000,  // 10 seconds (1000 * 10ms)
        };
        esp_err_t ret = esp_ble_gap_set_default_subrate(&default_subrate_params);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set default subrate, error = 0x%x", ret);
        }
        break;
    case ESP_GATTC_CONNECT_EVT:
        ESP_LOGI(TAG, "Connected, conn_id %d, remote "ESP_BD_ADDR_STR"",
                p_data->connect.conn_id, ESP_BD_ADDR_HEX(p_data->connect.remote_bda));
        gl_profile_tab[PROFILE_A_APP_ID].conn_id = p_data->connect.conn_id;
        memcpy(gl_profile_tab[PROFILE_A_APP_ID].remote_bda, p_data->connect.remote_bda, sizeof(esp_bd_addr_t));
        g_conn_handle = p_data->connect.conn_handle;
        // Request subrate change after setting default parameters
        esp_ble_subrate_req_param_t subrate_req_params = {
            .conn_handle = g_conn_handle,
            .subrate_min = 0x0001,  // Minimum subrate factor
            .subrate_max = 0x0003,  // Maximum subrate factor (3x slower)
            .max_latency = 0x0001,  // Allow 1 interval of latency
            .continuation_number = 0x0002,  // Continuation number
            .supervision_timeout = 3000,  // 30 seconds (3000 * 10ms)
        };
        esp_err_t subrate_ret = esp_ble_gap_subrate_request(&subrate_req_params);
        if (subrate_ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to request subrate, error = 0x%x", subrate_ret);
        } else {
            ESP_LOGI(TAG, "Subrate request sent successfully");
        }
        break;
    case ESP_GATTC_OPEN_EVT:
        if (p_data->open.status != ESP_GATT_OK) {
            ESP_LOGE(TAG, "Open failed, status %d", p_data->open.status);
            central_resume_ext_scan();
            break;
        }
        ESP_LOGI(TAG, "GATT open OK, conn_id %d, MTU %u", p_data->open.conn_id, p_data->open.mtu);
        break;
    case ESP_GATTC_DISCONNECT_EVT:
        g_conn_handle = 0xFFFF;
        ESP_LOGI(TAG, "Disconnected, remote "ESP_BD_ADDR_STR", reason 0x%02x",
                 ESP_BD_ADDR_HEX(p_data->disconnect.remote_bda), p_data->disconnect.reason);
        central_resume_ext_scan();
        break;
    default:
        break;
    }
}

/**
 * @brief GAP event handler
 */
static void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    if (param == NULL) {
        ESP_LOGE(TAG, "GAP event handler received NULL param");
        return;
    }

    uint8_t *adv_name = NULL;
    uint8_t adv_name_len = 0;

    switch (event) {
    case ESP_GAP_BLE_SET_EXT_SCAN_PARAMS_COMPLETE_EVT:
        ESP_LOGI(TAG, "Extended scan parameters set, starting scan...");
        esp_ble_gap_start_ext_scan(0, 0);  // Scan indefinitely
        break;
    case ESP_GAP_BLE_EXT_SCAN_START_COMPLETE_EVT:
        if (param->ext_scan_start.status != ESP_BT_STATUS_SUCCESS) {
            ESP_LOGE(TAG, "Extended scan start failed, status %x", param->ext_scan_start.status);
            break;
        }
        ESP_LOGI(TAG, "Extended scan started successfully");
        break;
    case ESP_GAP_BLE_EXT_ADV_REPORT_EVT: {
        adv_name = esp_ble_resolve_adv_data_by_type(param->ext_adv_report.params.adv_data,
                                                    param->ext_adv_report.params.adv_data_len,
                                                    ESP_BLE_AD_TYPE_NAME_CMPL,
                                                    &adv_name_len);
        if (adv_name != NULL && adv_name_len > 0) {
            ESP_LOGI(TAG, "Found device: "ESP_BD_ADDR_STR", name: %.*s",
                     ESP_BD_ADDR_HEX(param->ext_adv_report.params.addr), adv_name_len, adv_name);

            if (!connect && adv_name_len == strlen(remote_device_name) &&
                strncmp((char *)adv_name, remote_device_name, adv_name_len) == 0) {
                ESP_LOGI(TAG, "Target device found, connecting...");
                connect = true;
                esp_ble_gap_stop_ext_scan();
                esp_ble_gatt_creat_conn_params_t creat_conn_params = {0};
                memcpy(&creat_conn_params.remote_bda, param->ext_adv_report.params.addr, ESP_BD_ADDR_LEN);
                creat_conn_params.remote_addr_type = param->ext_adv_report.params.addr_type;
                creat_conn_params.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
                creat_conn_params.is_direct = true;
                creat_conn_params.is_aux = true;
                creat_conn_params.phy_mask = ESP_BLE_PHY_1M_PREF_MASK | ESP_BLE_PHY_2M_PREF_MASK | ESP_BLE_PHY_CODED_PREF_MASK;
                creat_conn_params.phy_1m_conn_params = &phy_1m_conn_params;
                creat_conn_params.phy_2m_conn_params = &phy_2m_conn_params;
                creat_conn_params.phy_coded_conn_params = &phy_coded_conn_params;
                if (esp_ble_gattc_enh_open(gl_profile_tab[PROFILE_A_APP_ID].gattc_if, &creat_conn_params) != ESP_OK) {
                    ESP_LOGE(TAG, "Failed to open connection");
                    central_resume_ext_scan();
                }
            }
        }
        break;
    }
    case ESP_GAP_BLE_EXT_SCAN_STOP_COMPLETE_EVT:
        ESP_LOGI(TAG, "Extended scan stopped");
        break;
    case ESP_GAP_BLE_SET_DEFAULT_SUBRATE_COMPLETE_EVT:
        ESP_LOGI(TAG, "Set default subrate complete, status %d", param->set_default_subrate_evt.status);
        if (param->set_default_subrate_evt.status == ESP_BT_STATUS_SUCCESS) {
            esp_err_t scan_ret = esp_ble_gap_set_ext_scan_params(&ext_scan_params);
            if (scan_ret) {
                ESP_LOGE(TAG, "set ext scan params error, error code = %x", scan_ret);
            }
        }

        break;
    case ESP_GAP_BLE_SUBRATE_REQUEST_COMPLETE_EVT:
        ESP_LOGI(TAG, "Subrate request complete, status %d", param->subrate_req_cmpl_evt.status);
        break;
    case ESP_GAP_BLE_SUBRATE_CHANGE_EVT:
        ESP_LOGI(TAG, "Connection subrating update, status %d, conn_hdl %d, subrate_factor %d latency %d, continuation_number %d, timeout %d",
                  param->subrate_change_evt.status,
                  param->subrate_change_evt.conn_handle,
                  param->subrate_change_evt.subrate_factor,
                  param->subrate_change_evt.peripheral_latency,
                  param->subrate_change_evt.continuation_number,
                  param->subrate_change_evt.supervision_timeout);
        break;
    default:
        break;
    }
}

void app_main(void)
{
    esp_err_t ret;

    // Initialize NVS
    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Initialize Bluetooth Controller
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));
    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ret = esp_bt_controller_init(&bt_cfg);
    if (ret) {
        ESP_LOGE(TAG, "Bluetooth controller init failed, error = %x", ret);
        return;
    }

    ret = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (ret) {
        ESP_LOGE(TAG, "Bluetooth controller enable failed, error = %x", ret);
        return;
    }

    // Initialize Bluedroid
    esp_bluedroid_config_t cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    ret = esp_bluedroid_init_with_cfg(&cfg);
    if (ret) {
        ESP_LOGE(TAG, "Bluedroid init failed, error = %x", ret);
        return;
    }

    ret = esp_bluedroid_enable();
    if (ret) {
        ESP_LOGE(TAG, "Bluedroid enable failed, error = %x", ret);
        return;
    }

#if CONFIG_EXAMPLE_CI_ID && CONFIG_EXAMPLE_CI_PIPELINE_ID
    memcpy(remote_device_name, esp_bluedroid_get_example_name(), sizeof(remote_device_name));
    ESP_LOGI(TAG, "DeviceName:%s, CIID:%02X, PipelineID:%05X, ChipID:%02X",
             remote_device_name, CONFIG_EXAMPLE_CI_ID, CONFIG_EXAMPLE_CI_PIPELINE_ID, CONFIG_IDF_FIRMWARE_CHIP_ID);
    ext_scan_params.scan_duplicate = BLE_SCAN_DUPLICATE_ENABLE;
#endif

    // Register callbacks
    ret = esp_ble_gap_register_callback(gap_event_handler);
    if (ret) {
        ESP_LOGE(TAG, "GAP register callback failed, error = %x", ret);
        return;
    }

    ret = esp_ble_gattc_register_callback(gattc_profile_event_handler);
    if (ret) {
        ESP_LOGE(TAG, "GATTC register callback failed, error = %x", ret);
        return;
    }

    ret = esp_ble_gattc_app_register(PROFILE_A_APP_ID);
    if (ret) {
        ESP_LOGE(TAG, "GATTC app register failed, error = %x", ret);
        return;
    }

    ESP_LOGI(TAG, "BLE Connection Subrating Central example started");
}
