/*
 * SPDX-FileCopyrightText: 2020 Intel Corporation
 * SPDX-FileCopyrightText: 2020-2024 Nordic Semiconductor ASA
 * SPDX-FileContributor: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <zephyr/logging/log.h>

#include "esp_ble_audio_common_api.h"

LOG_MODULE_REGISTER(LEA_API, CONFIG_BT_ISO_LOG_LEVEL);

esp_err_t esp_ble_audio_data_parse(const uint8_t ltv[], size_t size,
                                   bool (*func)(uint8_t type,
                                                const uint8_t *data,
                                                uint8_t data_len,
                                                void *user_data),
                                   void *user_data)
{
    return esp_ble_iso_data_parse(ltv, size, func, user_data);
}

esp_err_t esp_ble_audio_data_get_val(const uint8_t ltv_data[],
                                     size_t size, uint8_t type,
                                     const uint8_t **data,
                                     uint8_t *data_len)
{
    int ret;

    if (ltv_data == NULL || data == NULL || data_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    ret = bt_audio_data_get_val(ltv_data, size, type, data);
    if (ret < 0) {
        return ESP_FAIL;
    }

    *data_len = ret;

    return ESP_OK;
}

uint8_t esp_ble_audio_get_chan_count(esp_ble_audio_location_t chan_allocation)
{
    return bt_audio_get_chan_count(chan_allocation);
}

esp_err_t esp_ble_audio_gattc_disc_start(uint16_t conn_handle)
{
    int err;

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_gattc_disc_start(conn_handle);

    bt_le_host_unlock();

    /* -EALREADY means disc already in progress for this conn (e.g. peer sent
     * MTU exchange twice triggering two gatt_mtu_change events). The
     * caller's goal is already true, treat as success.
     */
    if (err && err != -EALREADY) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

void esp_ble_audio_gap_app_post_event(uint16_t type, void *param)
{
    bt_le_gap_app_post_event(type, param);
}

#if !CONFIG_BT_BLUEDROID_ENABLED
void esp_ble_audio_gatt_app_post_event(uint8_t type, void *param)
{
    bt_le_gatt_app_post_event(type, param);
}
#endif /* !CONFIG_BT_BLUEDROID_ENABLED */

esp_err_t esp_ble_audio_common_init(esp_ble_audio_init_info_t *info)
{
    bool gap_cb_registered = false;
    bool gatt_cb_registered = false;
    int err;

    if (info) {
        if (info->gap_cb) {
            err = bt_le_gap_app_cb_register(info->gap_cb);
            if (err) {
                return ESP_FAIL;
            }

            gap_cb_registered = true;
        }

        if (info->gatt_cb) {
            err = bt_le_gatt_app_cb_register(info->gatt_cb);
            if (err) {
                goto unregister_gap;
            }

            gatt_cb_registered = true;
        }
    }

    err = bt_le_host_init();
    if (err) {
        goto unregister_gatt;
    }

    /* bt_le_host_init() creates iso_task last, so it runs unlocked; audio_init
     * runs with the task already alive, appending to conn_cbs and filling the
     * lib's ext_cfgs/ext_funcs - both read under this mutex. One lock for the
     * whole sequence so the task never sees a half-registered service table. */
    if (bt_le_host_lock_timeout() != 0) {
        bt_le_host_deinit();
        goto unregister_gatt;
    }

    err = bt_le_audio_init();

    bt_le_host_unlock();

    if (err) {
        bt_le_host_deinit();
        goto unregister_gatt;
    }

    return ESP_OK;

unregister_gatt:
    if (gatt_cb_registered) {
        bt_le_gatt_app_cb_unregister();
    }
unregister_gap:
    if (gap_cb_registered) {
        bt_le_gap_app_cb_unregister();
    }
    return ESP_FAIL;
}

esp_err_t esp_ble_audio_common_deinit(const esp_ble_iso_deinit_info_t *info)
{
    bool reset_ext_adv = true;
    bool reset_pa_sync = true;
    int err;

    if (info) {
        if (!info->reset_acl_conn) {
            LOG_WRN("ConnKeepUnsupported");
            return ESP_ERR_NOT_SUPPORTED;
        }

        reset_ext_adv = info->reset_ext_adv;
        reset_pa_sync = info->reset_pa_sync;
    }

    if (bt_le_host_check_idle()) {
        return ESP_ERR_INVALID_STATE;
    }

    err = bt_le_iso_task_deinit();
    if (err) {
        return (err == -EBUSY || err == -EINVAL) ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
    }

    bt_le_audio_deinit();

    err = bt_le_host_deinit();
    if (err) {
        return (err == -EBUSY || err == -EINVAL) ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
    }

    if (reset_ext_adv) {
        bt_le_ext_adv_state_reset();
    }

    if (reset_pa_sync) {
        bt_le_per_adv_sync_state_reset();
    }

    bt_le_gatt_app_cb_unregister();
    bt_le_gap_app_cb_unregister();

    return ESP_OK;
}

esp_err_t esp_ble_audio_common_start(esp_ble_audio_start_info_t *info)
{
    int err;

    if (info) {
#if CONFIG_BT_CSIP_SET_MEMBER
        uint8_t cas_included = 0;

        for (size_t i = 0; i < ARRAY_SIZE(info->csis_insts); i++) {
            if (info->csis_insts[i].svc_inst &&
                    info->csis_insts[i].included_by_cas) {
                cas_included++;
            }
        }

        /* From CAS Spec:
         * The CAS shall include no more than one instance of CSIS.
         */
        if (cas_included > 1) {
            return ESP_ERR_INVALID_ARG;
        }
#endif /* CONFIG_BT_CSIP_SET_MEMBER */
    }

    /* One lock for the whole start rather than one per service registration:
     * iso_task must not see a half-registered GATT table. See common_init. */
    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_le_audio_start(info);

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

#if CONFIG_BT_BLUEDROID_ENABLED
uint8_t esp_ble_audio_bluedroid_get_gattc_if(void)
{
    return bt_le_bluedroid_gattc_get_if();
}
#endif /* CONFIG_BT_BLUEDROID_ENABLED */
