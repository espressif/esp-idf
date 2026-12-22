/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "common/bt_target.h"
#include <string.h>
#include "esp_err.h"
#include "esp_a2dp_api.h"
#include "esp_bt_main.h"
#include "btc/btc_manage.h"
#include "btc_av.h"

#if BTC_AV_INCLUDED

// indicate the first time to call the register SEP function (for sink)
static bool s_a2dp_sink_first_call_reg_sep[ESP_A2D_MAX_SEPS] = { [0 ... (ESP_A2D_MAX_SEPS - 1)] = true };
// indicate the first time to call the register SEP function (for source)
static bool s_a2dp_src_first_call_reg_sep[ESP_A2D_MAX_SEPS] = { [0 ... (ESP_A2D_MAX_SEPS - 1)] = true };
// indicate the first time to call the get delay value function
static bool s_a2dp_first_call_get_delay = true;

esp_a2d_audio_buff_t *esp_a2d_audio_buff_alloc(uint16_t size)
{
    if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED) {
        return NULL;
    }

    if (size == 0) {
        return NULL;
    }

    uint8_t *p_buf = NULL, *p_data = NULL;
    btc_av_audio_buff_alloc(size, &p_buf, &p_data);
    if (p_buf == NULL) {
        return NULL;
    }

    esp_a2d_audio_buff_t *audio_buf = (esp_a2d_audio_buff_t *)p_buf;
    audio_buf->buff_size = size;
    audio_buf->data_len = 0;
    audio_buf->data = p_data;
    return audio_buf;
}

void esp_a2d_audio_buff_free(esp_a2d_audio_buff_t *audio_buf)
{
    if (audio_buf == NULL) {
        return;
    }
    btc_av_audio_buff_free((uint8_t *)audio_buf);
}

#if BTC_AV_SINK_INCLUDED
esp_err_t esp_a2d_sink_init(void)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_init || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_INIT_EVT;

    bt_status_t stat = btc_transfer_context(&msg, NULL, 0, NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_sink_register_stream_endpoint(uint8_t seid, const esp_a2d_mcc_t *mcc)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

#if BTC_AV_EXT_CODEC == FALSE
    /* Without an external codec the endpoints come from the internal SBC
     * capability, so btc_av_reg_sep() is not built and there is nothing to
     * check the arguments against. Reject the request outright. */
    (void)seid;
    (void)mcc;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (mcc == NULL || seid >= ESP_A2D_MAX_SEPS) {
        return ESP_ERR_INVALID_ARG;
    }

    /* To be compatible with the legacy usage methods,
       use a flag indicating whether this is the first time the function has been called. */
    if (s_a2dp_sink_first_call_reg_sep[seid]) {
        s_a2dp_sink_first_call_reg_sep[seid] = false;
        if (g_a2dp_sink_ongoing_deinit) {
            return ESP_ERR_INVALID_STATE;
        }
    } else if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_REG_SEP_EVT;

    btc_av_args_t arg = {0};
    arg.reg_sep.seid = seid;
    memcpy(&arg.reg_sep.mcc, mcc, sizeof(esp_a2d_mcc_t));

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
#endif
}

esp_err_t esp_a2d_sink_deinit(void)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_DEINIT_EVT;

    bt_status_t stat = btc_transfer_context(&msg, NULL, 0, NULL, NULL);
    if (stat == BT_STATUS_SUCCESS) {
        for (int i = 0; i < ESP_A2D_MAX_SEPS; i++) {
            s_a2dp_sink_first_call_reg_sep[i] = false;
        }
        s_a2dp_first_call_get_delay = false;
        return ESP_OK;
    } else {
        return ESP_FAIL;
    }
}

esp_err_t esp_a2d_sink_register_data_callback(esp_a2d_sink_data_cb_t callback)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

#if BTC_AV_EXT_CODEC == TRUE
    /* No internal decoder is built with the external codec, so no decoded PCM
     * is ever produced. Reject the call instead of accepting a callback that
     * would never be invoked. */
    (void)callback;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_REG_DATA_CB_EVT;

    btc_av_args_t arg = {0};
    arg.data_cb = callback;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
#endif
}

esp_err_t esp_a2d_sink_register_audio_data_callback(esp_a2d_sink_audio_data_cb_t callback)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

#if BTC_AV_EXT_CODEC == FALSE
    /* Encoded frames are only delivered on the external codec path, where the
     * stack has no decoder. With the internal codec the decoded PCM goes to the
     * data callback instead. */
    (void)callback;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_REG_AUDIO_DATA_CB_EVT;

    btc_av_args_t arg = {0};
    arg.audio_data_cb = callback;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
#endif
}

esp_err_t esp_a2d_sink_connect(esp_bd_addr_t remote_bda)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (remote_bda == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_CONNECT_EVT;

    btc_av_args_t arg = {0};
    memcpy(&(arg.connect), remote_bda, sizeof(bt_bdaddr_t));

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_sink_disconnect(esp_bd_addr_t remote_bda)
{
    /* NULL returns ESP_ERR_INVALID_ARG. Resolve the address on the BTC task;
     * this task does not read btc_av_cb.
     */
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (remote_bda == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_DISCONNECT_EVT;

    btc_av_args_t arg = {0};
    /* conn_hdl stays ESP_A2D_INVALID_CONN_HDL: resolve from bda on the BTC task */
    arg.disconn.conn_hdl = ESP_A2D_INVALID_CONN_HDL;
    memcpy(&arg.disconn.bda, remote_bda, sizeof(bt_bdaddr_t));

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_sink_disconnect_by_handle(esp_a2d_conn_hdl_t conn_hdl)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_DISCONNECT_EVT;

    btc_av_args_t arg = {0};
    arg.disconn.conn_hdl = conn_hdl;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_sink_set_delay_value(uint16_t delay_value)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_SET_DELAY_VALUE_EVT;

    btc_av_args_t arg = {0};
    arg.delay_value = delay_value;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_sink_get_delay_value(void)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    /* To be compatible with the legacy usage methods,
       use a flag indicating whether this is the first time the function has been called. */
    if (s_a2dp_first_call_get_delay) {
        s_a2dp_first_call_get_delay = false;
        if (g_a2dp_sink_ongoing_deinit) {
            return ESP_ERR_INVALID_STATE;
        }
    } else if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_GET_DELAY_VALUE_EVT;

    bt_status_t stat = btc_transfer_context(&msg, NULL, 0, NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_sink_get_active_device(void)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_GET_ACTIVE_DEVICE_EVT;

    bt_status_t stat = btc_transfer_context(&msg, NULL, 0, NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_sink_set_active_device(esp_a2d_conn_hdl_t conn_hdl)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SINK_API_SET_ACTIVE_DEVICE_EVT;

    btc_av_args_t arg = {0};
    arg.set_active = conn_hdl;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}
#endif /* BTC_AV_SINK_INCLUDED */

esp_err_t esp_a2d_register_callback(esp_a2d_cb_t callback)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_sink_ongoing_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (callback == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    int ret = btc_profile_cb_set(BTC_PID_A2DP, callback);
    return (ret == 0) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_media_ctrl(esp_a2d_media_ctrl_t ctrl)
{
    /* Keep the historical return set. The current handle is read on the BTC task.
     * A bad command still returns ESP_ERR_INVALID_ARG, as this function did before.
     */
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (ctrl <= ESP_A2D_MEDIA_CTRL_NONE || ctrl > ESP_A2D_MEDIA_CTRL_SUSPEND) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_API_MEDIA_CTRL_EVT;

    btc_av_args_t arg = {0};
    arg.media_ctrl.ctrl = ctrl;
    /* conn_hdl stays ESP_A2D_INVALID_CONN_HDL: take the current handle on the BTC task */
    arg.media_ctrl.conn_hdl = ESP_A2D_INVALID_CONN_HDL;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_media_ctrl_by_handle(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_media_ctrl_t ctrl)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_sink_ongoing_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (ctrl <= ESP_A2D_MEDIA_CTRL_NONE || ctrl > ESP_A2D_MEDIA_CTRL_SUSPEND) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_API_MEDIA_CTRL_EVT;

    btc_av_args_t arg = {0};
    arg.media_ctrl.ctrl = ctrl;
    arg.media_ctrl.conn_hdl = conn_hdl;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_get_profile_status(esp_a2d_profile_status_t *profile_status)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);
    if (profile_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(profile_status, 0, sizeof(esp_a2d_profile_status_t));
    btc_a2dp_get_profile_status(profile_status);

    return ESP_OK;
}

#if BTC_AV_SRC_INCLUDED
esp_err_t esp_a2d_source_init(void)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_init || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_INIT_EVT;

    bt_status_t stat = btc_transfer_context(&msg, NULL, 0, NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_source_set_pref_mcc(esp_a2d_conn_hdl_t conn_hdl, const esp_a2d_mcc_t *pref_mcc)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL || pref_mcc == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_SET_PREF_MCC_EVT;

    btc_av_args_t arg = {0};
    arg.set_pref_mcc.conn_hdl = conn_hdl;
    memcpy(&arg.set_pref_mcc.pref_mcc, pref_mcc, sizeof(esp_a2d_mcc_t));

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_source_register_stream_endpoint(uint8_t seid, const esp_a2d_mcc_t *mcc)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

#if BTC_AV_EXT_CODEC == FALSE
    /* Without an external codec the endpoints come from the internal SBC
     * capability, so btc_av_reg_sep() is not built and there is nothing to
     * check the arguments against. Reject the request outright. */
    (void)seid;
    (void)mcc;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (mcc == NULL || seid >= ESP_A2D_MAX_SEPS) {
        return ESP_ERR_INVALID_ARG;
    }

    /* To be compatible with the legacy usage methods,
       use a flag indicating whether this is the first time the function has been called. */
    if (s_a2dp_src_first_call_reg_sep[seid]) {
        s_a2dp_src_first_call_reg_sep[seid] = false;
        if (g_a2dp_source_ongoing_deinit) {
            return ESP_ERR_INVALID_STATE;
        }
    } else if (g_a2dp_on_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_REG_SEP_EVT;

    btc_av_args_t arg = {0};
    arg.reg_sep.seid = seid;
    memcpy(&arg.reg_sep.mcc, mcc, sizeof(esp_a2d_mcc_t));

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
#endif
}

esp_err_t esp_a2d_source_register_vendor_codec_ops(const esp_a2d_vendor_codec_ops_t *ops)
{
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    /* no g_a2dp_on_deinit check: it is cleared only once BTC has run the source init this may
     * follow, and BTC checks the source is initialized when it gets this */
    if (g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_REG_VENDOR_OPS_EVT;

    btc_av_args_t arg = {0};
    arg.vendor_ops = ops;

    /* Switch to BTC context */
    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
#else
    (void)ops;
    LOG_WARN("A2DP vendor codecs are disabled. Enable CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED first");
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_a2d_source_deinit(void)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_DEINIT_EVT;

    bt_status_t stat = btc_transfer_context(&msg, NULL, 0, NULL, NULL);
    if (stat == BT_STATUS_SUCCESS) {
        for (int i = 0; i < ESP_A2D_MAX_SEPS; i++) {
            s_a2dp_src_first_call_reg_sep[i] = false;
        }
        return ESP_OK;
    } else {
        return ESP_FAIL;
    }
}

esp_err_t esp_a2d_source_connect(esp_bd_addr_t remote_bda)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (remote_bda == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    bt_status_t stat;
    btc_av_args_t arg;

    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_CONNECT_EVT;

    memset(&arg, 0, sizeof(btc_av_args_t));

    /* Switch to BTC context */
    memcpy(&(arg.src_connect), remote_bda, sizeof(bt_bdaddr_t));
    stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_source_disconnect(esp_bd_addr_t remote_bda)
{
    /* NULL returns ESP_ERR_INVALID_ARG. Resolve the address on the BTC task;
     * this task does not read btc_av_cb.
     */
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (remote_bda == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_DISCONNECT_EVT;

    btc_av_args_t arg = {0};
    /* conn_hdl stays ESP_A2D_INVALID_CONN_HDL: resolve from bda on the BTC task */
    arg.src_disconn.conn_hdl = ESP_A2D_INVALID_CONN_HDL;
    memcpy(&arg.src_disconn.bda, remote_bda, sizeof(bt_bdaddr_t));

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_source_disconnect_by_handle(esp_a2d_conn_hdl_t conn_hdl)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_DISCONNECT_EVT;

    btc_av_args_t arg = {0};
    arg.src_disconn.conn_hdl = conn_hdl;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t esp_a2d_source_register_data_callback(esp_a2d_source_data_cb_t callback)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

#if BTC_AV_EXT_CODEC == TRUE
    /* The internal SBC encoder is not built with the external codec, so the
     * stack never pulls PCM from the application. Reject the call instead of
     * accepting a callback that would never be invoked. */
    (void)callback;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (g_a2dp_source_ongoing_deinit) {
        return ESP_ERR_INVALID_STATE;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_SRC_API_REG_DATA_CB_EVT;

    btc_av_args_t arg = {0};
    arg.src_data_cb = callback;

    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
#endif
}

esp_err_t esp_a2d_source_audio_data_send(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_audio_buff_t *audio_buf)
{
    ESP_BLUEDROID_STATUS_CHECK(ESP_BLUEDROID_STATUS_ENABLED);

    if (g_a2dp_on_deinit || g_a2dp_source_ongoing_deinit || !btc_av_is_started()) {
        return ESP_ERR_INVALID_STATE;
    }

    if (audio_buf == NULL || audio_buf->data_len == 0 || conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!btc_a2d_src_audio_mtu_check(audio_buf->data_len)) {
        return ESP_ERR_INVALID_SIZE;
    }

    bt_status_t stat = btc_a2d_src_audio_data_send(conn_hdl, audio_buf);
    if (stat == BT_STATUS_NOT_READY) {
        return ESP_ERR_INVALID_STATE;
    }
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
}

#endif /* BTC_AV_SRC_INCLUDED */

esp_err_t esp_a2d_get_audio_stats(esp_a2d_conn_hdl_t conn_hdl)
{
#if BTC_A2DP_AUDIO_STATS
    if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED) {
        return ESP_ERR_INVALID_STATE;
    }

    if (conn_hdl == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    btc_msg_t msg = {0};
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = BTC_AV_API_AUDIO_STATS_GET_EVT;

    btc_av_args_t arg = {0};
    arg.audio_stats_conn_hdl = conn_hdl;

    /* Switch to BTC context */
    bt_status_t stat = btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    return (stat == BT_STATUS_SUCCESS) ? ESP_OK : ESP_FAIL;
#else
    (void)conn_hdl;
    LOG_WARN("A2DP audio stats are disabled. Enable CONFIG_BT_A2DP_AUDIO_STATS first");
    return ESP_ERR_NOT_SUPPORTED;
#endif /* BTC_A2DP_AUDIO_STATS */
}

#endif /* #if BTC_AV_INCLUDED */
