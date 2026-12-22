/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "esp_log.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bt_app_core_utils.h"
#include "bt_app_av.h"
#include "avrcp_utils_tags.h"
#include "avrcp_common_utils.h"
#include "avrcp_metadata_service.h"
#include "avrcp_metadata_utils.h"
#include "a2dp_utils_tags.h"
#include "a2dp_sink_common_utils.h"
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if !CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
#include "a2dp_sink_int_codec_utils.h"
#include "audio_sink_service.h"
#else
#include "a2dp_sink_ext_codec_utils.h"
#endif
#endif
#include "avrcp_cover_art_service.h"
#include "avrcp_cover_art_utils.h"

#ifdef CONFIG_BT_A2DP_SINK_MAX_CONN
#define BT_APP_A2D_MAX_PEERS    CONFIG_BT_A2DP_SINK_MAX_CONN
#else
#define BT_APP_A2D_MAX_PEERS    1
#endif

#if BT_APP_A2D_MAX_PEERS > 1
/* The stack resets its decoder on a rendering hand-over, but it does not send
 * ESP_A2D_AUDIO_CFG_EVT again. Keep the negotiated parameters so the shared
 * I2S output can be returned for the phone that is actually playing. */
typedef struct {
    esp_a2d_conn_hdl_t conn_hdl;
    esp_bd_addr_t bda;
    esp_a2d_mcc_t mcc;
    bool mcc_valid;
} bt_app_a2d_peer_t;

static bt_app_a2d_peer_t s_a2d_peers[BT_APP_A2D_MAX_PEERS];
static int s_a2d_peer_num;
/* Last rendered connection. esp_a2d_sink_get_active_device() only posts
 * ESP_A2D_SNK_ACTIVE_DEVICE_EVT; it does not return the handle. */
static esp_a2d_conn_hdl_t s_a2d_active_hdl = ESP_A2D_INVALID_CONN_HDL;
#endif

static bool bt_app_a2d_is_active(esp_avrc_conn_hdl_t conn_hdl);
#if BT_APP_A2D_MAX_PEERS > 1
static int bt_app_a2d_peer_find_by_bda(const esp_bd_addr_t bda);
#endif

/********************************
 * STATIC FUNCTION DEFINITIONS
 *******************************/

static void bt_app_avrc_ct_evt_hdl(uint16_t event, void *param)
{
    ESP_LOGD(BT_RC_CT_TAG, "%s event: %d", __func__, event);

    esp_avrc_ct_cb_param_t *rc = (esp_avrc_ct_cb_param_t *)(param);

    switch (event) {
    case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT:
    case ESP_AVRC_CT_PROF_STATE_EVT: {
        bt_avrc_common_ct_evt_def_hdl(event, param);
        break;
    }
    case ESP_AVRC_CT_CONNECTION_STATE_EVT: {
        bt_avrc_common_ct_set_conn_hdl(rc->conn_stat.connected ? rc->conn_stat.conn_hdl : ESP_AVRC_INVALID_CONN_HDL);
        bt_avrc_md_ct_evt_hdl(event, param);
        bt_avrc_ca_ct_evt_hdl(event, param);
        if (rc->conn_stat.connected) {
            /* get remote supported event_ids of peer AVRCP Target */
            bt_avrc_common_ct_get_peer_rn_cap_by_handle(rc->conn_stat.conn_hdl);
        } else {
            /* clear peer notification capability record */
            bt_avrc_common_ct_set_peer_rn_cap_by_handle(rc->conn_stat.conn_hdl, 0);
        }
        break;
    }
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT: {
        bt_avrc_md_ct_evt_hdl(event, param);
        bt_avrc_ca_ct_evt_hdl(event, param);
        bt_avrc_common_ct_notify_evt_handler_by_handle(rc->change_ntf.conn_hdl, rc->change_ntf.event_id,
                                                       &rc->change_ntf.event_parameter);
        /* Only the rendered source may update the LCD. A TRACK_CHANGE from the
         * phone we just paused must not overwrite the new artwork. */
        if (bt_app_a2d_is_active(rc->change_ntf.conn_hdl) &&
                (rc->change_ntf.event_id == ESP_AVRC_RN_TRACK_CHANGE ||
                 (rc->change_ntf.event_id == ESP_AVRC_RN_PLAY_STATUS_CHANGE &&
                  rc->change_ntf.event_parameter.playback == ESP_AVRC_PLAYBACK_PLAYING))) {
            avrc_cover_art_srv_show_peer(rc->change_ntf.conn_hdl);
        }
        break;
    }
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT: {
        bt_avrc_common_ct_set_peer_rn_cap_by_handle(rc->get_rn_caps_rsp.conn_hdl, rc->get_rn_caps_rsp.evt_set.bits);
        bt_avrc_common_ct_rn_track_changed_by_handle(rc->get_rn_caps_rsp.conn_hdl);
        bt_avrc_common_ct_rn_play_status_changed_by_handle(rc->get_rn_caps_rsp.conn_hdl);
        bt_avrc_common_ct_rn_play_pos_changed_by_handle(rc->get_rn_caps_rsp.conn_hdl);

        bt_avrc_md_ct_evt_hdl(event, param);
        bt_avrc_ca_ct_evt_hdl(event, param);
        break;
    }
    case ESP_AVRC_CT_METADATA_RSP_EVT: {
        if (rc->meta_rsp.attr_id == ESP_AVRC_MD_ATTR_COVER_ART) {
            bt_avrc_ca_ct_evt_hdl(event, param);
        } else {
            bt_avrc_md_ct_evt_hdl(event, param);
        }
        break;
    }
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT: {
        bt_avrc_ca_ct_evt_hdl(event, param);
        break;
    }
    case ESP_AVRC_CT_COVER_ART_STATE_EVT:
    case ESP_AVRC_CT_COVER_ART_DATA_EVT: {
        bt_avrc_ca_ct_evt_hdl(event, param);
        break;
    }
    default:
        ESP_LOGE(BT_RC_CT_TAG, "Invalid AVRC event: %d", event);
        break;
    }
}

/********************************
 * EXTERNAL FUNCTION DEFINITIONS
 *******************************/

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

static bool bt_app_a2d_is_active(esp_avrc_conn_hdl_t conn_hdl)
{
    if (conn_hdl == ESP_AVRC_INVALID_CONN_HDL) {
        return false;
    }
#if BT_APP_A2D_MAX_PEERS > 1
    esp_bd_addr_t remote_bda;
    int idx;

    if (!avrc_cover_art_srv_get_peer_bda(conn_hdl, remote_bda)) {
        return false;
    }
    idx = bt_app_a2d_peer_find_by_bda(remote_bda);
    if (idx < 0) {
        return false;
    }
    /* One source does not get an active-device event. Until a selection is
     * reported, that single peer is the one being rendered. */
    if (s_a2d_active_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return s_a2d_peer_num <= 1;
    }
    return s_a2d_peers[idx].conn_hdl == s_a2d_active_hdl;
#else
    return true;
#endif
}

#if BT_APP_A2D_MAX_PEERS > 1
static int bt_app_a2d_peer_find_by_bda(const esp_bd_addr_t bda)
{
    for (int i = 0; i < s_a2d_peer_num; i++) {
        if (memcmp(s_a2d_peers[i].bda, bda, sizeof(esp_bd_addr_t)) == 0) {
            return i;
        }
    }
    return -1;
}

static int bt_app_a2d_peer_find_by_hdl(esp_a2d_conn_hdl_t conn_hdl)
{
    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return -1;
    }
    for (int i = 0; i < s_a2d_peer_num; i++) {
        if (s_a2d_peers[i].conn_hdl == conn_hdl) {
            return i;
        }
    }
    return -1;
}

static bt_app_a2d_peer_t *bt_app_a2d_peer_get_or_add(esp_a2d_conn_hdl_t conn_hdl, const esp_bd_addr_t bda)
{
    int idx = bt_app_a2d_peer_find_by_hdl(conn_hdl);

    if (idx < 0) {
        idx = bt_app_a2d_peer_find_by_bda(bda);
    }
    if (idx < 0) {
        if (s_a2d_peer_num >= BT_APP_A2D_MAX_PEERS) {
            return NULL;
        }
        idx = s_a2d_peer_num++;
        memset(&s_a2d_peers[idx], 0, sizeof(bt_app_a2d_peer_t));
    }
    s_a2d_peers[idx].conn_hdl = conn_hdl;
    memcpy(s_a2d_peers[idx].bda, bda, sizeof(esp_bd_addr_t));
    return &s_a2d_peers[idx];
}

static void bt_app_a2d_peer_remove(const esp_bd_addr_t bda)
{
    int idx = bt_app_a2d_peer_find_by_bda(bda);

    if (idx < 0) {
        return;
    }
    if (s_a2d_peers[idx].conn_hdl == s_a2d_active_hdl) {
        s_a2d_active_hdl = ESP_A2D_INVALID_CONN_HDL;
    }
    s_a2d_peer_num--;
    if (idx != s_a2d_peer_num) {
        s_a2d_peers[idx] = s_a2d_peers[s_a2d_peer_num];
    }
    memset(&s_a2d_peers[s_a2d_peer_num], 0, sizeof(bt_app_a2d_peer_t));
}

#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE && CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC == FALSE
static void bt_app_a2d_apply_render_mcc(esp_a2d_mcc_t *mcc)
{
    audio_sink_srv_codec_info_update(mcc);
    /* codec_info_update() disables I2S and does not enable it again. */
    audio_sink_srv_start();
}
#endif

/* Stay visible until every A2DP slot is taken. The codec handler turns the
 * device invisible on every connection; undo that while a slot is free. */
static void bt_app_a2d_multi_evt_hdl(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = (esp_a2d_cb_param_t *)(param);

    if (event == ESP_A2D_SNK_ACTIVE_DEVICE_EVT) {
        uint8_t *bda = a2d->a2d_snk_active_device.remote_bda;

        /* A failed set-active does not change the current selection. */
        if (a2d->a2d_snk_active_device.status != ESP_BT_STATUS_SUCCESS) {
            ESP_LOGW(BT_AV_TAG, "A2DP set active failed, status %d, [%02x:%02x:%02x:%02x:%02x:%02x]",
                     a2d->a2d_snk_active_device.status,
                     bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
            return;
        }
        if (a2d->a2d_snk_active_device.active) {
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE && CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC == FALSE
            esp_a2d_conn_hdl_t prev_hdl = s_a2d_active_hdl;
#endif
            s_a2d_active_hdl = a2d->a2d_snk_active_device.conn_hdl;
            ESP_LOGI(BT_AV_TAG, "A2DP rendering [%02x:%02x:%02x:%02x:%02x:%02x], other sources suspended",
                     bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
            /* LCD follows the rendered source, not whichever phone last notified.
             * Cover Art is keyed by the AVRCP handle, so match this A2DP peer by address. */
            avrc_cover_art_srv_show_peer_bda(bda);
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE && CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC == FALSE
            /* The same peer's AUDIO_CFG already configured I2S. Applying it
             * again disables the channel that is still playing. */
            if (prev_hdl != s_a2d_active_hdl) {
                int idx = bt_app_a2d_peer_find_by_hdl(s_a2d_active_hdl);

                if (idx < 0) {
                    idx = bt_app_a2d_peer_find_by_bda(bda);
                }
                if (idx >= 0 && s_a2d_peers[idx].mcc_valid) {
                    bt_app_a2d_apply_render_mcc(&s_a2d_peers[idx].mcc);
                }
            }
#endif
        } else {
            s_a2d_active_hdl = ESP_A2D_INVALID_CONN_HDL;
            ESP_LOGI(BT_AV_TAG, "A2DP no source is being rendered");
        }
        return;
    }

#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE && CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC == FALSE
    if (event == ESP_A2D_AUDIO_CFG_EVT) {
        bt_app_a2d_peer_t *peer = bt_app_a2d_peer_get_or_add(a2d->audio_cfg.conn_hdl,
                                                            a2d->audio_cfg.remote_bda);

        if (peer != NULL) {
            peer->mcc = a2d->audio_cfg.mcc;
            peer->mcc_valid = true;
        }
        /* One source does not get an active-device event, so its first
         * configuration claims the output. Another phone only caches its
         * parameters until it becomes the rendered source. */
        if (s_a2d_active_hdl != ESP_A2D_INVALID_CONN_HDL &&
                a2d->audio_cfg.conn_hdl != s_a2d_active_hdl) {
            ESP_LOGI(BT_AV_TAG, "A2DP audio cfg cached for conn %u, codec %d (not rendered)",
                     (unsigned)a2d->audio_cfg.conn_hdl, a2d->audio_cfg.mcc.type);
            return;
        }
        if (s_a2d_active_hdl == ESP_A2D_INVALID_CONN_HDL) {
            s_a2d_active_hdl = a2d->audio_cfg.conn_hdl;
        }
        bt_app_a2d_apply_render_mcc(&a2d->audio_cfg.mcc);
        return;
    }
#endif

    if (event == ESP_A2D_CONNECTION_STATE_EVT) {
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
            bt_app_a2d_peer_get_or_add(a2d->conn_stat.conn_hdl, a2d->conn_stat.remote_bda);
        } else if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE && CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC == FALSE
            int gone = bt_app_a2d_peer_find_by_bda(a2d->conn_stat.remote_bda);
            /* peer_remove clears the rendered handle, so remember it first. */
            bool rendered_left = (gone >= 0 && s_a2d_peers[gone].conn_hdl == s_a2d_active_hdl);
#endif
            bt_app_a2d_peer_remove(a2d->conn_stat.remote_bda);
            if (s_a2d_peer_num == 0) {
                s_a2d_active_hdl = ESP_A2D_INVALID_CONN_HDL;
            }
            if (s_a2d_peer_num > 0) {
                esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE && CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC == FALSE
                /* The remaining link does not get a new AUDIO_CFG. Retune only
                 * when the phone that was playing left; closing another phone
                 * must not stop the channel that is still in use. */
                if (rendered_left) {
                    for (int i = 0; i < s_a2d_peer_num; i++) {
                        if (!s_a2d_peers[i].mcc_valid) {
                            continue;
                        }
                        s_a2d_active_hdl = s_a2d_peers[i].conn_hdl;
                        bt_app_a2d_apply_render_mcc(&s_a2d_peers[i].mcc);
                        avrc_cover_art_srv_show_peer_bda(s_a2d_peers[i].bda);
                        break;
                    }
                }
#endif
#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
                /* another source is still connected, leave its audio path alone */
                return;
#endif
            }
        }
    }

#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC == FALSE
    bt_a2d_evt_int_codec_hdl(event, param);
#else
    bt_a2d_evt_ext_codec_hdl(event, param);
#endif
#else
    bt_a2d_evt_def_hdl(event, param);
#endif

    if (event == ESP_A2D_CONNECTION_STATE_EVT && s_a2d_peer_num < BT_APP_A2D_MAX_PEERS) {
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
    }
}
#endif /* BT_APP_A2D_MAX_PEERS > 1 */

void bt_app_a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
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
    case ESP_A2D_SEP_REG_STATE_EVT:
    case ESP_A2D_SNK_ACTIVE_DEVICE_EVT:
#if BT_APP_A2D_MAX_PEERS > 1
    {
        bt_app_work_dispatch(bt_app_a2d_multi_evt_hdl, event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
        break;
    }
#else
    {
        if (event == ESP_A2D_SNK_ACTIVE_DEVICE_EVT) {
            break;
        }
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
#endif
    default:
        ESP_LOGE(BT_AV_TAG, "Invalid A2DP event: %d", event);
        break;
    }
}

#if CONFIG_EXAMPLE_A2DP_SINK_STREAM_ENABLE
#if !CONFIG_EXAMPLE_A2DP_SINK_USE_EXTERNAL_CODEC
void bt_app_a2d_data_cb(const uint8_t *data, uint32_t len)
{
    bt_a2d_data_hdl(data, len);
}
#else
void bt_app_a2d_audio_data_cb(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_audio_buff_t *audio_buf)
{
    bt_a2d_audio_data_hdl(conn_hdl, audio_buf);
}
#endif
#endif

void bt_app_rc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_CT_METADATA_RSP_EVT: {
        bt_app_work_dispatch(bt_app_avrc_ct_evt_hdl, event, param, sizeof(esp_avrc_ct_cb_param_t),
                             bt_avrc_common_copy_metadata, bt_avrc_common_free_metadata);
        break;
    }
    case ESP_AVRC_CT_COVER_ART_DATA_EVT: {
        /* we must handle ESP_AVRC_CT_COVER_ART_DATA_EVT in avrcp controller callback, */
        /* copy image data to other buff before return if need */
        if (param->cover_art_data.status == ESP_BT_STATUS_SUCCESS) {
            avrc_cover_art_srv_save_image_data(param->cover_art_data.conn_hdl,
                                               param->cover_art_data.p_data, param->cover_art_data.data_len);
        } else {
            ESP_LOGE(BT_RC_CT_TAG, "Cover Art Client get operation failed");
        }
        /* Always dispatch, including failures, so an in-flight GET can be retired
         * and a newer image handle fetched. p_data is only valid in this callback. */
        bt_app_work_dispatch(bt_app_avrc_ct_evt_hdl, event, param, sizeof(esp_avrc_ct_cb_param_t), NULL, NULL);
        break;
    }
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
    case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT:
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
    case ESP_AVRC_CT_COVER_ART_STATE_EVT:
    case ESP_AVRC_CT_PROF_STATE_EVT:
        bt_app_work_dispatch(bt_app_avrc_ct_evt_hdl, event, param, sizeof(esp_avrc_ct_cb_param_t), NULL, NULL);
        break;
    default:
        ESP_LOGE(BT_RC_CT_TAG, "Invalid AVRC event: %d", event);
        break;
    }
}

void bt_app_rc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_TG_CONNECTION_STATE_EVT:
    case ESP_AVRC_TG_REMOTE_FEATURES_EVT:
    case ESP_AVRC_TG_PASSTHROUGH_CMD_EVT:
    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT:
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
    case ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT:
    case ESP_AVRC_TG_PROF_STATE_EVT:
        bt_app_work_dispatch(bt_avrc_common_tg_evt_def_hdl, event, param, sizeof(esp_avrc_tg_cb_param_t), NULL, NULL);
        break;
    default:
        ESP_LOGE(BT_RC_TG_TAG, "Invalid AVRC event: %d", event);
        break;
    }
}
