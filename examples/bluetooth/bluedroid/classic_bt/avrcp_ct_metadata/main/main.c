/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <inttypes.h>

#include "esp_log.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"

#include "bt_app_core_utils.h"
#include "bredr_app_common_utils.h"
#include "a2dp_utils_tags.h"
#include "a2dp_sink_common_utils.h"
#include "avrcp_utils_tags.h"
#include "avrcp_common_utils.h"
#include "avrcp_metadata_utils.h"
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if !CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
#include "a2dp_sink_int_codec_utils.h"
#else
#include "a2dp_sink_ext_codec_utils.h"
#endif
#endif

/* device name */
static const char local_device_name[] = CONFIG_EXAMPLE_LOCAL_DEVICE_NAME;

/* event for stack up */
enum {
    BT_APP_EVT_STACK_UP = 0,
};

/********************************
 * STATIC FUNCTION DECLARATIONS
 *******************************/

/* Device callback function */
static void bt_app_dev_cb(esp_bt_dev_cb_event_t event, esp_bt_dev_cb_param_t *param);

/* GAP callback function */
static void bt_app_gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);

/* callback function for A2DP sink */
static void bt_app_a2d_evt_hdl(uint16_t event, void *param);
static void bt_app_a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param);

#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if !CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
/* callback function for A2DP sink audio data stream */
static void bt_app_a2d_data_cb(const uint8_t *data, uint32_t len);
#else
/* callback function for A2DP sink undecoded audio data */
static void bt_app_a2d_audio_data_cb(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_audio_buff_t *audio_buf);
#endif
#endif

/* handler for AVRCP controller events */
static void bt_app_avrc_ct_evt_hdl(uint16_t event, void *param);

/* callback function for AVRCP controller */
static void bt_app_rc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param);

/* callback function for AVRCP target */
static void bt_app_rc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param);

/* handler for bluetooth stack enabled events */
static void bt_av_hdl_stack_evt(uint16_t event, void *p_param);

/*******************************
 * STATIC FUNCTION DEFINITIONS
 ******************************/

static void bt_app_dev_cb(esp_bt_dev_cb_event_t event, esp_bt_dev_cb_param_t *param)
{
    bredr_app_dev_evt_def_hdl(event, param);
}

static void bt_app_gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    bredr_app_gap_evt_def_hdl(event, param);
}

static void bt_app_a2d_evt_hdl(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = (esp_a2d_cb_param_t *)(param);

    switch (event) {
    /* when a2dp init or deinit completed, this event comes */
    case ESP_A2D_PROF_STATE_EVT: {
        if (ESP_A2D_INIT_SUCCESS == a2d->a2d_prof_stat.init_state) {
            ESP_LOGI(BT_AV_TAG, "A2DP PROF STATE: Init Complete");
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
            esp_a2d_mcc_t mcc = {0};
            mcc.type = ESP_A2D_MCT_SBC;
            mcc.cie.sbc_info.samp_freq = ESP_A2D_SBC_CIE_SF_16K |
                                         ESP_A2D_SBC_CIE_SF_32K |
                                         ESP_A2D_SBC_CIE_SF_44K |
                                         ESP_A2D_SBC_CIE_SF_48K;
            mcc.cie.sbc_info.ch_mode = ESP_A2D_SBC_CIE_CH_MODE_MONO |
                                       ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL |
                                       ESP_A2D_SBC_CIE_CH_MODE_STEREO |
                                       ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO;
            mcc.cie.sbc_info.block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_4 |
                                         ESP_A2D_SBC_CIE_BLOCK_LEN_8 |
                                         ESP_A2D_SBC_CIE_BLOCK_LEN_12 |
                                         ESP_A2D_SBC_CIE_BLOCK_LEN_16;
            mcc.cie.sbc_info.num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_4 | ESP_A2D_SBC_CIE_NUM_SUBBANDS_8;
            mcc.cie.sbc_info.alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR | ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
            mcc.cie.sbc_info.max_bitpool = 250;
            mcc.cie.sbc_info.min_bitpool = 2;
            ESP_ERROR_CHECK(esp_a2d_sink_register_stream_endpoint(0, &mcc));
#endif
#endif
            /* Get the default value of the delay value */
            esp_a2d_sink_get_delay_value();
        } else {
            ESP_LOGI(BT_AV_TAG, "A2DP PROF STATE: Deinit Complete");
        }
        break;
    }
    /* others */
    default:
        ESP_LOGE(BT_AV_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
}

static void bt_app_a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    switch (event) {
    case ESP_A2D_PROF_STATE_EVT: {
        bt_app_work_dispatch(bt_app_a2d_evt_hdl, event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
        break;
    }
    case ESP_A2D_SNK_PSC_CFG_EVT:
    case ESP_A2D_SNK_SET_DELAY_VALUE_EVT:
    case ESP_A2D_SNK_GET_DELAY_VALUE_EVT: {
        bt_app_work_dispatch(bt_a2d_evt_def_hdl, event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
        break;
    }
    case ESP_A2D_CONNECTION_STATE_EVT:
    case ESP_A2D_AUDIO_STATE_EVT:
    case ESP_A2D_AUDIO_CFG_EVT:
    case ESP_A2D_SEP_REG_STATE_EVT: {
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if !CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
        bt_app_work_dispatch(bt_a2d_evt_int_codec_hdl, event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
#else
        bt_app_work_dispatch(bt_a2d_evt_ext_codec_hdl, event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
#endif
#else
        bt_app_work_dispatch(bt_a2d_evt_def_hdl, event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
#endif
        break;
    }
    default:
        ESP_LOGE(BT_AV_TAG, "Invalid A2DP event: %d", event);
        break;
    }
}

#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if !CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
static void bt_app_a2d_data_cb(const uint8_t *data, uint32_t len)
{
    bt_a2d_data_hdl(data, len);
}
#else
static void bt_app_a2d_audio_data_cb(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_audio_buff_t *audio_buf)
{
    bt_a2d_audio_data_hdl(conn_hdl, audio_buf);
}
#endif
#endif

static uint8_t s_ct_query_attr_id;
static bool s_ct_set_repeat;

static void bt_app_rc_ct_log_ids(const char *what, uint8_t status, uint8_t num, const uint8_t *ids)
{
    ESP_LOGI(BT_RC_CT_TAG, "%s: status 0x%x, count %d", what, status, num);
    for (int i = 0; i < num; i++) {
        ESP_LOGI(BT_RC_CT_TAG, "  id 0x%x", ids[i]);
    }
}

static void bt_app_rc_ct_query_player_settings(esp_avrc_conn_hdl_t conn_hdl)
{
    uint16_t charset = ESP_AVRC_CHARSET_UTF8;

    esp_avrc_ct_send_get_play_status_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl());
    esp_avrc_ct_send_inform_display_charset_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(), 1, &charset);
    esp_avrc_ct_send_list_player_app_attr_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl());
}

static void bt_app_rc_ct_query_attr(esp_avrc_conn_hdl_t conn_hdl, uint8_t attr_id)
{
    s_ct_query_attr_id = attr_id;
    esp_avrc_ct_send_list_player_app_values_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(), attr_id);
    esp_avrc_ct_send_get_cur_player_app_value_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(), 1, &attr_id);
    esp_avrc_ct_send_get_player_app_attr_text_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(), 1, &attr_id);
}

static void bt_app_rc_ct_query_values(esp_avrc_conn_hdl_t conn_hdl, uint8_t attr_id, uint8_t num, const uint8_t *vals)
{
    bool has_single = false;

    esp_avrc_ct_send_get_player_app_value_text_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(), attr_id, num, vals);
    if (s_ct_set_repeat || attr_id != ESP_AVRC_PS_REPEAT_MODE) {
        return;
    }
    for (int i = 0; i < num; i++) {
        if (vals[i] == ESP_AVRC_PS_REPEAT_SINGLE) {
            has_single = true;
            break;
        }
    }
    if (!has_single) {
        return;
    }
    s_ct_set_repeat = true;
    esp_avrc_ct_send_set_player_value_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(),
                                                    ESP_AVRC_PS_REPEAT_MODE, ESP_AVRC_PS_REPEAT_SINGLE);
}

static void bt_app_avrc_ct_evt_hdl(uint16_t event, void *param)
{
    ESP_LOGD(BT_RC_CT_TAG, "%s event: %d", __func__, event);

    esp_avrc_ct_cb_param_t *rc = (esp_avrc_ct_cb_param_t *)(param);

    switch (event) {
    case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT:
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
    case ESP_AVRC_CT_PROF_STATE_EVT: {
        bt_avrc_common_ct_evt_def_hdl(event, param);
        break;
    }
    case ESP_AVRC_CT_CONNECTION_STATE_EVT: {
        bt_avrc_common_ct_set_conn_hdl(rc->conn_stat.connected ? rc->conn_stat.conn_hdl : ESP_AVRC_INVALID_CONN_HDL);
        bt_avrc_md_ct_evt_hdl(event, param);
        if (rc->conn_stat.connected) {
            /* get remote supported event_ids of peer AVRCP Target */
            bt_avrc_common_ct_get_peer_rn_cap();
        } else {
            /* clear peer notification capability record */
            bt_avrc_common_ct_set_peer_rn_cap(0);
            s_ct_query_attr_id = 0;
            s_ct_set_repeat = false;
        }
        break;
    }
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT: {
        bt_avrc_md_ct_evt_hdl(event, param);
        bt_avrc_common_ct_notify_evt_handler(rc->change_ntf.event_id, &rc->change_ntf.event_parameter);
        break;
    }
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT: {
        /* set peer notification capability record */
        bt_avrc_common_ct_set_peer_rn_cap(rc->get_rn_caps_rsp.evt_set.bits);
        bt_avrc_common_ct_rn_track_changed();
        bt_avrc_common_ct_rn_play_status_changed();
        bt_avrc_common_ct_rn_play_pos_changed();
        bt_avrc_common_ct_rn_app_setting_changed_by_handle(rc->get_rn_caps_rsp.conn_hdl);
        bt_app_rc_ct_query_player_settings(rc->get_rn_caps_rsp.conn_hdl);

        bt_avrc_md_ct_evt_hdl(event, param);
        break;
    }
    case ESP_AVRC_CT_METADATA_RSP_EVT: {
        bt_avrc_md_ct_evt_hdl(event, param);
        break;
    }
    case ESP_AVRC_CT_PLAY_STATUS_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "GetPlayStatus: length %"PRIu32" ms, position %"PRIu32" ms, status 0x%x",
                 rc->play_status_rsp.song_length, rc->play_status_rsp.song_position, rc->play_status_rsp.play_status);
        break;
    }
    case ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT: {
        bt_app_rc_ct_log_ids("ListPlayerAppAttr", rc->list_app_attr_rsp.status, rc->list_app_attr_rsp.num,
                             rc->list_app_attr_rsp.ids);
        if (rc->list_app_attr_rsp.status == 0 && rc->list_app_attr_rsp.num > 0) {
            bt_app_rc_ct_query_attr(rc->list_app_attr_rsp.conn_hdl, rc->list_app_attr_rsp.ids[0]);
        }
        break;
    }
    case ESP_AVRC_CT_LIST_APP_VALUES_RSP_EVT: {
        bt_app_rc_ct_log_ids("ListPlayerAppValues", rc->list_app_values_rsp.status, rc->list_app_values_rsp.num,
                             rc->list_app_values_rsp.ids);
        if (rc->list_app_values_rsp.status == 0 && rc->list_app_values_rsp.num > 0) {
            bt_app_rc_ct_query_values(rc->list_app_values_rsp.conn_hdl, s_ct_query_attr_id,
                                      rc->list_app_values_rsp.num, rc->list_app_values_rsp.ids);
        }
        break;
    }
    case ESP_AVRC_CT_GET_CUR_APP_VALUE_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "GetCurPlayerAppValue: status 0x%x, count %d",
                 rc->cur_app_value_rsp.status, rc->cur_app_value_rsp.num);
        for (int i = 0; i < rc->cur_app_value_rsp.num; i++) {
            ESP_LOGI(BT_RC_CT_TAG, "  attr %d = %d", rc->cur_app_value_rsp.vals[i].attr_id,
                     rc->cur_app_value_rsp.vals[i].attr_val);
        }
        break;
    }
    case ESP_AVRC_CT_GET_APP_ATTR_TEXT_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "GetAppAttrText: tl %d, status 0x%x, count %d",
                 rc->app_attr_text_rsp.tl, rc->app_attr_text_rsp.status, rc->app_attr_text_rsp.num);
        const esp_avrc_app_setting_text_rsp_t *texts = rc->app_attr_text_rsp.texts;
        for (int i = 0; i < rc->app_attr_text_rsp.num && texts != NULL; i++) {
            const esp_avrc_app_setting_text_rsp_t *text = &texts[i];
            ESP_LOGI(BT_RC_CT_TAG, "  id %d, charset 0x%x, truncated %d, text %.*s",
                     text->id, text->charset, text->truncated, text->text_len, text->text);
        }
        break;
    }
    case ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "GetAppValueText: tl %d, status 0x%x, count %d",
                 rc->app_value_text_rsp.tl, rc->app_value_text_rsp.status, rc->app_value_text_rsp.num);
        const esp_avrc_app_setting_text_rsp_t *texts = rc->app_value_text_rsp.texts;
        for (int i = 0; i < rc->app_value_text_rsp.num && texts != NULL; i++) {
            const esp_avrc_app_setting_text_rsp_t *text = &texts[i];
            ESP_LOGI(BT_RC_CT_TAG, "  id %d, charset 0x%x, truncated %d, text %.*s",
                     text->id, text->charset, text->truncated, text->text_len, text->text);
        }
        break;
    }
    case ESP_AVRC_CT_INFORM_CHARSET_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "InformDisplayCharset: status 0x%x", rc->ps_cmd_rsp.status);
        break;
    }
    case ESP_AVRC_CT_SET_PLAYER_APP_VALUE_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "SetPlayerAppValue: status 0x%x", rc->ps_cmd_rsp.status);
        break;
    }
    default:
        ESP_LOGE(BT_RC_CT_TAG, "Invalid AVRC event: %d", event);
        break;
    }
}

/* Both text responses share one union member, so either field names the same buffer. */
static struct avrc_ct_app_text_rsp_param *bt_app_rc_ct_text_rsp(esp_avrc_ct_cb_param_t *rc)
{
    return &rc->app_attr_text_rsp;
}

static void bt_app_rc_ct_copy_app_text(void *p_dest, void *p_src, int len)
{
    struct avrc_ct_app_text_rsp_param *dst = bt_app_rc_ct_text_rsp(p_dest);
    struct avrc_ct_app_text_rsp_param *src = bt_app_rc_ct_text_rsp(p_src);
    size_t bytes;

    (void)len;
    dst->texts = NULL;
    if (src->num == 0 || src->texts == NULL) {
        return;
    }
    bytes = (size_t)src->num * sizeof(esp_avrc_app_setting_text_rsp_t);
    dst->texts = malloc(bytes);
    if (dst->texts == NULL) {
        dst->num = 0;
        return;
    }
    memcpy(dst->texts, src->texts, bytes);
}

static void bt_app_rc_ct_free_app_text(void *p_param)
{
    struct avrc_ct_app_text_rsp_param *text_rsp = bt_app_rc_ct_text_rsp(p_param);

    free(text_rsp->texts);
    text_rsp->texts = NULL;
}

static void bt_app_rc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_CT_METADATA_RSP_EVT: {
        if (!bt_app_work_dispatch(bt_app_avrc_ct_evt_hdl, event, param, sizeof(esp_avrc_ct_cb_param_t),
                                  bt_avrc_common_copy_metadata, bt_avrc_common_free_metadata)) {
            ESP_LOGE(BT_RC_CT_TAG, "CT event %d dispatch failed", event);
        }
        break;
    }
    case ESP_AVRC_CT_GET_APP_ATTR_TEXT_RSP_EVT:
    case ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT: {
        if (!bt_app_work_dispatch(bt_app_avrc_ct_evt_hdl, event, param, sizeof(esp_avrc_ct_cb_param_t),
                                  bt_app_rc_ct_copy_app_text, bt_app_rc_ct_free_app_text)) {
            ESP_LOGE(BT_RC_CT_TAG, "CT event %d dispatch failed", event);
        }
        break;
    }
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
    case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT:
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
    case ESP_AVRC_CT_PROF_STATE_EVT:
    case ESP_AVRC_CT_PLAY_STATUS_RSP_EVT:
    case ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT:
    case ESP_AVRC_CT_LIST_APP_VALUES_RSP_EVT:
    case ESP_AVRC_CT_GET_CUR_APP_VALUE_RSP_EVT:
    case ESP_AVRC_CT_INFORM_CHARSET_RSP_EVT:
    case ESP_AVRC_CT_SET_PLAYER_APP_VALUE_RSP_EVT:
        if (!bt_app_work_dispatch(bt_app_avrc_ct_evt_hdl, event, param, sizeof(esp_avrc_ct_cb_param_t), NULL, NULL)) {
            ESP_LOGE(BT_RC_CT_TAG, "CT event %d dispatch failed", event);
        }
        break;
    default:
        ESP_LOGE(BT_RC_CT_TAG, "Invalid AVRC event: %d", event);
        break;
    }
}

static void bt_app_rc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_TG_CONNECTION_STATE_EVT:
    case ESP_AVRC_TG_REMOTE_FEATURES_EVT:
    case ESP_AVRC_TG_PASSTHROUGH_CMD_EVT:
    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT:
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
    case ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT:
    case ESP_AVRC_TG_PROF_STATE_EVT:
        if (!bt_app_work_dispatch(bt_avrc_common_tg_evt_def_hdl, event, param, sizeof(esp_avrc_tg_cb_param_t), NULL, NULL)) {
            ESP_LOGE(BT_RC_TG_TAG, "TG event %d dispatch failed", event);
        }
        break;
    default:
        ESP_LOGE(BT_RC_TG_TAG, "Invalid AVRC event: %d", event);
        break;
    }
}

static void bt_av_hdl_stack_evt(uint16_t event, void *p_param)
{
    ESP_LOGD(BT_AV_TAG, "%s event: %d", __func__, event);

    switch (event) {
    /* when do the stack up, this event comes */
    case BT_APP_EVT_STACK_UP: {
        esp_bt_gap_set_device_name(local_device_name);
        esp_bt_dev_register_callback(bt_app_dev_cb);
        esp_bt_gap_register_callback(bt_app_gap_cb);

        esp_avrc_ct_register_callback(bt_app_rc_ct_cb);
        assert(esp_avrc_ct_init() == ESP_OK);
        esp_avrc_tg_register_callback(bt_app_rc_tg_cb);
        esp_avrc_tg_cfg_t tg_cfg = ESP_AVRC_TG_CFG_DEFAULT();
        assert(esp_avrc_tg_init_with_cfg(&tg_cfg) == ESP_OK);

        esp_a2d_register_callback(&bt_app_a2d_cb);
        assert(esp_a2d_sink_init() == ESP_OK);

#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if !CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
        esp_a2d_sink_register_data_callback(bt_app_a2d_data_cb);
#else
        esp_a2d_sink_register_audio_data_callback(bt_app_a2d_audio_data_cb);
#endif
#endif

        /* Get local device name */
        esp_bt_gap_get_device_name();

        /* set discoverable and connectable mode, wait to be connected */
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
        break;
    }
    /* others */
    default:
        ESP_LOGE(BT_AV_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
}

/*******************************
 * MAIN ENTRY POINT
 ******************************/

void app_main(void)
{
    ESP_ERROR_CHECK(bredr_app_common_init());

    bt_app_task_start_up();
    /* bluetooth device name, connection mode and profile set up */
    bt_app_work_dispatch(bt_av_hdl_stack_evt, BT_APP_EVT_STACK_UP, NULL, 0, NULL, NULL);
}
