/*
 * SPDX-FileCopyrightText: 2020-2024 Nordic Semiconductor ASA
 * SPDX-FileContributor: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/bluetooth/uuid.h>

#include "esp_ble_audio_micp_api.h"

#if CONFIG_BT_MICP_MIC_DEV
esp_err_t esp_ble_audio_micp_mic_dev_register(esp_ble_audio_micp_mic_dev_register_param_t *param)
{
    esp_err_t ret = ESP_OK;
    int err;

    if (param == NULL ||
            (CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT && param->aics_param == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

#if BLE_AUDIO_SVC_DEFERRED_ADD
    if (!bt_le_audio_svc_add_allowed(BT_UUID_MICS_VAL)) {
        ret = ESP_ERR_INVALID_STATE;
        goto end;
    }
#endif /* BLE_AUDIO_SVC_DEFERRED_ADD */

    err = bt_micp_mic_dev_register(param);
    if (err) {
        ret = ESP_FAIL;
        goto end;
    }

#if BLE_AUDIO_SVC_DEFERRED_ADD
    err = bt_le_micp_mic_dev_init();
    if (err) {
        /* TODO: rollback register once lib exposes an unregister API;
         * retry will hit -EALREADY on unexpected GATT init failure.
         */
        ret = (err == -EBUSY) ? ESP_ERR_INVALID_STATE : ESP_FAIL;
        goto end;
    }
#endif /* BLE_AUDIO_SVC_DEFERRED_ADD */

end:
    bt_le_host_unlock();
    return ret;
}

esp_err_t esp_ble_audio_micp_mic_dev_included_get(esp_ble_audio_micp_included_t *included)
{
    int err;

    if (included == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(included, 0, sizeof(*included));

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_dev_included_get(included);

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t esp_ble_audio_micp_mic_dev_unmute(void)
{
    int err;

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_dev_unmute();

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t esp_ble_audio_micp_mic_dev_mute(void)
{
    int err;

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_dev_mute();

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t esp_ble_audio_micp_mic_dev_mute_disable(void)
{
    int err;

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_dev_mute_disable();

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t esp_ble_audio_micp_mic_dev_mute_get(void)
{
    int err;

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_dev_mute_get();

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}
#endif /* CONFIG_BT_MICP_MIC_DEV */

#if CONFIG_BT_MICP_MIC_CTLR
#if CONFIG_BT_MICP_MIC_CTLR_AICS
esp_err_t esp_ble_audio_micp_mic_ctlr_included_get(esp_ble_audio_micp_mic_ctlr_t *mic_ctlr,
                                                   esp_ble_audio_micp_included_t *included)
{
    int err;

    if (mic_ctlr == NULL || included == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_ctlr_included_get(mic_ctlr, included);

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}
#endif /* CONFIG_BT_MICP_MIC_CTLR_AICS */

esp_ble_audio_micp_mic_ctlr_t *esp_ble_audio_micp_mic_ctlr_get_by_conn(uint16_t conn_handle)
{
    esp_ble_audio_micp_mic_ctlr_t *ret = NULL;
    void *conn;

    BT_LE_HOST_LOCK_OR_RETURN(NULL);

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL) {
        goto unlock;
    }

    ret = bt_micp_mic_ctlr_get_by_conn(conn);

unlock:
    bt_le_host_unlock();
    return ret;
}

esp_err_t esp_ble_audio_micp_mic_ctlr_discover(uint16_t conn_handle,
                                               esp_ble_audio_micp_mic_ctlr_t **mic_ctlr)
{
    esp_err_t ret = ESP_OK;
    void *conn;
    int err;

    if (mic_ctlr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL) {
        ret = ESP_ERR_NOT_FOUND;
        goto unlock;
    }

    err = bt_micp_mic_ctlr_discover(conn, mic_ctlr);
    if (err) {
        ret = ESP_FAIL;
    }

unlock:
    bt_le_host_unlock();
    return ret;
}

esp_err_t esp_ble_audio_micp_mic_ctlr_unmute(esp_ble_audio_micp_mic_ctlr_t *mic_ctlr)
{
    int err;

    if (mic_ctlr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_ctlr_unmute(mic_ctlr);

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t esp_ble_audio_micp_mic_ctlr_mute(esp_ble_audio_micp_mic_ctlr_t *mic_ctlr)
{
    int err;

    if (mic_ctlr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_ctlr_mute(mic_ctlr);

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t esp_ble_audio_micp_mic_ctlr_mute_get(esp_ble_audio_micp_mic_ctlr_t *mic_ctlr)
{
    int err;

    if (mic_ctlr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_ctlr_mute_get(mic_ctlr);

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t esp_ble_audio_micp_mic_ctlr_cb_register(esp_ble_audio_micp_mic_ctlr_cb_t *cb)
{
    int err;

    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    BT_LE_HOST_LOCK_OR_RETURN_ERROR();

    err = bt_micp_mic_ctlr_cb_register(cb);

    bt_le_host_unlock();

    if (err) {
        return ESP_FAIL;
    }

    return ESP_OK;
}
#endif /* CONFIG_BT_MICP_MIC_CTLR */
