/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_system.h"
#include "esp_log.h"

#include "esp_bt.h"
#include "bt_app_core.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"

/* log tags */
#define BT_AV_TAG             "BT_AV"
#define BT_RC_CT_TAG          "RC_CT"
#define BT_RC_TG_TAG          "RC_TG"

/* device name */
#define LOCAL_DEVICE_NAME     "ESP_A2DP_SRC"

/* AVRCP used transaction label */
#define APP_RC_CT_TL_GET_CAPS            (0)
#define APP_RC_CT_TL_RN_VOLUME_CHANGE    (1)

/* length of the simulated track reported to the AVRCP controller, in milliseconds */
#define APP_TRACK_LEN_MS                 (600000)

enum {
    BT_APP_STACK_UP_EVT   = 0x0000,    /* event for stack up */
    BT_APP_HEART_BEAT_EVT = 0xff00,    /* event for heart beat */
};

/* A2DP global states */
enum {
    APP_AV_STATE_IDLE,
    APP_AV_STATE_DISCOVERING,
    APP_AV_STATE_DISCOVERED,
    APP_AV_STATE_UNCONNECTED,
    APP_AV_STATE_CONNECTING,
    APP_AV_STATE_CONNECTED,
    APP_AV_STATE_DISCONNECTING,
};

/* sub states of APP_AV_STATE_CONNECTED */
enum {
    APP_AV_MEDIA_STATE_IDLE,
    APP_AV_MEDIA_STATE_STARTING,
    APP_AV_MEDIA_STATE_STARTED,
    APP_AV_MEDIA_STATE_STOPPING,
};

/*********************************
 * STATIC FUNCTION DECLARATIONS
 ********************************/

/* handler for bluetooth stack enabled events */
static void bt_av_hdl_stack_evt(uint16_t event, void *p_param);

/* avrc controller event handler */
static void bt_av_hdl_avrc_ct_evt(uint16_t event, void *p_param);

/* GAP callback function */
static void bt_app_gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);

/* callback function for A2DP source */
static void bt_app_a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param);

/* callback function for A2DP source audio data stream */
static int32_t bt_app_a2d_data_cb(uint8_t *data, int32_t len);

/* callback function for AVRCP controller */
static void bt_app_rc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param);

/* avrc target event handler */
static void bt_av_hdl_avrc_tg_evt(uint16_t event, void *p_param);

/* callback function for AVRCP target */
static void bt_app_rc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param);

/* report a local playback state change to the AVRCP controller */
static void bt_app_rc_tg_set_play_status(esp_avrc_playback_stat_t status);
static uint32_t bt_app_rc_tg_song_pos(void);
static void bt_app_rc_tg_pos_arm(void);
static void bt_app_rc_tg_pos_disarm(void);
static void bt_app_rc_tg_pos_due(uint16_t event, void *param);

/* handler for heart beat timer */
static void bt_app_a2d_heart_beat(TimerHandle_t arg);

/* A2DP application state machine */
static void bt_app_av_sm_hdlr(uint16_t event, void *param);

/* utils for transfer BLuetooth Deveice Address into string form */
static char *bda2str(esp_bd_addr_t bda, char *str, size_t size);

/* check preferred codec configuration against sink capabilities */
static bool check_pref_mcc_against_sink_caps(const esp_a2d_mcc_t *sink_caps, const esp_a2d_mcc_t *pref_mcc);

/* set preferred codec configuration */
static void bt_app_a2d_set_pref_mcc(esp_a2d_conn_hdl_t conn_hdl, const esp_a2d_mcc_t *sink_caps);

/* A2DP application state machine handler for each state */
static void bt_app_av_state_unconnected_hdlr(uint16_t event, void *param);
static void bt_app_av_state_connecting_hdlr(uint16_t event, void *param);
static void bt_app_av_state_connected_hdlr(uint16_t event, void *param);
static void bt_app_av_state_disconnecting_hdlr(uint16_t event, void *param);

/*********************************
 * STATIC VARIABLE DEFINITIONS
 ********************************/

static esp_bd_addr_t s_peer_bda = {0};                        /* Bluetooth Device Address of peer device*/
static esp_a2d_conn_hdl_t s_a2d_conn_hdl = ESP_A2D_INVALID_CONN_HDL;  /* A2DP connection handle of peer device*/
static esp_avrc_conn_hdl_t s_avrc_conn_hdl = ESP_AVRC_INVALID_CONN_HDL;  /* AVRCP connection handle of peer device*/
static uint8_t s_peer_bdname[ESP_BT_GAP_MAX_BDNAME_LEN + 1];  /* Bluetooth Device Name of peer device*/
static int s_a2d_state = APP_AV_STATE_IDLE;                   /* A2DP global state */
static int s_media_state = APP_AV_MEDIA_STATE_IDLE;           /* sub states of APP_AV_STATE_CONNECTED */
static int s_intv_cnt = 0;                                    /* count of heart beat intervals */
static int s_connecting_intv = 0;                             /* count of heart beat intervals for connecting */
static uint32_t s_pkt_cnt = 0;                                /* count of packets */
static esp_avrc_rn_evt_cap_mask_t s_avrc_peer_rn_cap;         /* AVRC target notification event capability bit mask */
static TimerHandle_t s_tmr;                                   /* handle of heart beat timer */

/* AVRCP target states, only accessed in the application task */
static esp_avrc_rn_evt_cap_mask_t s_tg_rn_registered;         /* notifications registered by the controller */
static esp_avrc_playback_stat_t s_tg_play_status = ESP_AVRC_PLAYBACK_STOPPED;
static TickType_t s_tg_play_start_tick;                       /* tick when the current playback started */
static uint8_t s_tg_repeat_mode = ESP_AVRC_PS_REPEAT_OFF;     /* the only player application setting supported */
static uint8_t s_tg_track_uid[8];                              /* current track id; last byte increments when playback starts */
static uint32_t s_tg_pos_interval_s = 0xFFFFFFFF;              /* playback-position interval in seconds; 0xFFFFFFFF means none */
static TimerHandle_t s_tg_pos_tmr;                             /* fires one PLAY_POS_CHANGED per registration */

/* media attributes of the simulated track, indexed by attribute ID - 1 */
static const char *s_tg_track_attrs[] = {
    "Random Noise",         /* title */
    "Espressif",            /* artist */
    "ESP-IDF Examples",     /* album */
    "1",                    /* track number */
    "1",                    /* total number of tracks */
    "Noise",                /* genre */
    "600000",               /* playing time in milliseconds, equals APP_TRACK_LEN_MS */
};
#define APP_TG_TRACK_ATTR_NUM  (sizeof(s_tg_track_attrs) / sizeof(s_tg_track_attrs[0]))

static const char remote_device_name[] = CONFIG_EXAMPLE_PEER_DEVICE_NAME;

/*********************************
 * STATIC FUNCTION DEFINITIONS
 ********************************/

static char *bda2str(esp_bd_addr_t bda, char *str, size_t size)
{
    if (bda == NULL || str == NULL || size < 18) {
        return NULL;
    }

    sprintf(str, "%02x:%02x:%02x:%02x:%02x:%02x",
            bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    return str;
}

static bool get_name_from_eir(uint8_t *eir, uint8_t *bdname, uint8_t *bdname_len)
{
    uint8_t *rmt_bdname = NULL;
    uint8_t rmt_bdname_len = 0;

    if (!eir) {
        return false;
    }

    /* get complete or short local name from eir data */
    rmt_bdname = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &rmt_bdname_len);
    if (!rmt_bdname) {
        rmt_bdname = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &rmt_bdname_len);
    }

    if (rmt_bdname) {
        if (rmt_bdname_len > ESP_BT_GAP_MAX_BDNAME_LEN) {
            rmt_bdname_len = ESP_BT_GAP_MAX_BDNAME_LEN;
        }

        if (bdname) {
            memcpy(bdname, rmt_bdname, rmt_bdname_len);
            bdname[rmt_bdname_len] = '\0';
        }
        if (bdname_len) {
            *bdname_len = rmt_bdname_len;
        }
        return true;
    }

    return false;
}

static void filter_inquiry_scan_result(esp_bt_gap_cb_param_t *param)
{
    char bda_str[18];
    uint32_t cod = 0;     /* class of device */
    int32_t rssi = -129;  /* invalid value */
    uint8_t *eir = NULL;
    esp_bt_gap_dev_prop_t *p;

    /* handle the discovery results */
    ESP_LOGI(BT_AV_TAG, "Scanned device: %s", bda2str(param->disc_res.bda, bda_str, 18));
    for (int i = 0; i < param->disc_res.num_prop; i++) {
        p = param->disc_res.prop + i;
        switch (p->type) {
        case ESP_BT_GAP_DEV_PROP_COD:
            cod = *(uint32_t *)(p->val);
            ESP_LOGI(BT_AV_TAG, "--Class of Device: 0x%"PRIx32, cod);
            break;
        case ESP_BT_GAP_DEV_PROP_RSSI:
            rssi = *(int8_t *)(p->val);
            ESP_LOGI(BT_AV_TAG, "--RSSI: %"PRId32, rssi);
            break;
        case ESP_BT_GAP_DEV_PROP_EIR:
            eir = (uint8_t *)(p->val);
            break;
        case ESP_BT_GAP_DEV_PROP_BDNAME:
        default:
            break;
        }
    }

    /* search for device with MAJOR service class as "rendering" in COD */
    if (!esp_bt_gap_is_valid_cod(cod) ||
            !(esp_bt_gap_get_cod_srvc(cod) & ESP_BT_COD_SRVC_RENDERING)) {
        return;
    }

    /* search for target device in its Extended Inqury Response */
    if (eir) {
        get_name_from_eir(eir, s_peer_bdname, NULL);
        if (strcmp((char *)s_peer_bdname, remote_device_name) == 0) {
            ESP_LOGI(BT_AV_TAG, "Found a target device, address %s, name %s", bda_str, s_peer_bdname);
            s_a2d_state = APP_AV_STATE_DISCOVERED;
            memcpy(s_peer_bda, param->disc_res.bda, ESP_BD_ADDR_LEN);
            ESP_LOGI(BT_AV_TAG, "Cancel device discovery ...");
            esp_bt_gap_cancel_discovery();
        }
    }
}

static void bt_app_gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    switch (event) {
    /* when device discovered a result, this event comes */
    case ESP_BT_GAP_DISC_RES_EVT: {
        if (s_a2d_state == APP_AV_STATE_DISCOVERING) {
            filter_inquiry_scan_result(param);
        }
        break;
    }
    /* when discovery state changed, this event comes */
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT: {
        if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
            if (s_a2d_state == APP_AV_STATE_DISCOVERED) {
                s_a2d_state = APP_AV_STATE_CONNECTING;
                ESP_LOGI(BT_AV_TAG, "Device discovery stopped.");
                ESP_LOGI(BT_AV_TAG, "a2dp connecting to peer: %s", s_peer_bdname);
                /* connect source to peer device specified by Bluetooth Device Address */
                esp_a2d_source_connect(s_peer_bda);
            } else {
                /* not discovered, continue to discover */
                ESP_LOGI(BT_AV_TAG, "Device discovery failed, continue to discover...");
                esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 10, 0);
            }
        } else if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED) {
            ESP_LOGI(BT_AV_TAG, "Discovery started.");
        }
        break;
    }
    /* when authentication completed, this event comes */
    case ESP_BT_GAP_AUTH_CMPL_EVT: {
        if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
            ESP_LOGI(BT_AV_TAG, "authentication success: %s", param->auth_cmpl.device_name);
            ESP_LOG_BUFFER_HEX(BT_AV_TAG, param->auth_cmpl.bda, ESP_BD_ADDR_LEN);
        } else {
            ESP_LOGE(BT_AV_TAG, "authentication failed, status: %d", param->auth_cmpl.stat);
        }
        break;
    }
    /* when Legacy Pairing pin code requested, this event comes */
    case ESP_BT_GAP_PIN_REQ_EVT: {
        ESP_LOGI(BT_AV_TAG, "ESP_BT_GAP_PIN_REQ_EVT min_16_digit: %d", param->pin_req.min_16_digit);
        if (param->pin_req.min_16_digit) {
            ESP_LOGI(BT_AV_TAG, "Input pin code: 0000 0000 0000 0000");
            esp_bt_pin_code_t pin_code = {0};
            esp_bt_gap_pin_reply(param->pin_req.bda, true, 16, pin_code);
        } else {
            ESP_LOGI(BT_AV_TAG, "Input pin code: 1234");
            esp_bt_pin_code_t pin_code;
            pin_code[0] = '1';
            pin_code[1] = '2';
            pin_code[2] = '3';
            pin_code[3] = '4';
            esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin_code);
        }
        break;
    }

#if (CONFIG_EXAMPLE_SSP_ENABLED == true)
    /* when Security Simple Pairing user confirmation requested, this event comes */
    case ESP_BT_GAP_CFM_REQ_EVT:
        ESP_LOGI(BT_AV_TAG, "ESP_BT_GAP_CFM_REQ_EVT Please compare the numeric value: %06"PRIu32, param->cfm_req.num_val);
        esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
        break;
    /* when Security Simple Pairing passkey notified, this event comes */
    case ESP_BT_GAP_KEY_NOTIF_EVT:
        ESP_LOGI(BT_AV_TAG, "ESP_BT_GAP_KEY_NOTIF_EVT passkey: %06"PRIu32, param->key_notif.passkey);
        break;
    /* when Security Simple Pairing passkey requested, this event comes */
    case ESP_BT_GAP_KEY_REQ_EVT:
        ESP_LOGI(BT_AV_TAG, "ESP_BT_GAP_KEY_REQ_EVT Please enter passkey!");
        break;
#endif

    /* when GAP mode changed, this event comes */
    case ESP_BT_GAP_MODE_CHG_EVT:
        ESP_LOGI(BT_AV_TAG, "ESP_BT_GAP_MODE_CHG_EVT mode: %d", param->mode_chg.mode);
        break;
    case ESP_BT_GAP_GET_DEV_NAME_CMPL_EVT:
        if (param->get_dev_name_cmpl.status == ESP_BT_STATUS_SUCCESS) {
            ESP_LOGI(BT_AV_TAG, "ESP_BT_GAP_GET_DEV_NAME_CMPL_EVT device name: %s", param->get_dev_name_cmpl.name);
        } else {
            ESP_LOGI(BT_AV_TAG, "ESP_BT_GAP_GET_DEV_NAME_CMPL_EVT failed, state: %d", param->get_dev_name_cmpl.status);
        }
        break;
    /* other */
    default: {
        ESP_LOGI(BT_AV_TAG, "event: %d", event);
        break;
    }
    }

    return;
}

static void bt_av_hdl_stack_evt(uint16_t event, void *p_param)
{
    ESP_LOGD(BT_AV_TAG, "%s event: %d", __func__, event);

    switch (event) {
    /* when stack up worked, this event comes */
    case BT_APP_STACK_UP_EVT: {
        char *dev_name = LOCAL_DEVICE_NAME;
        esp_bt_gap_set_device_name(dev_name);
        esp_bt_gap_register_callback(bt_app_gap_cb);

        esp_avrc_ct_init();
        esp_avrc_ct_register_callback(bt_app_rc_ct_cb);

        /* the target role lets the peer read track metadata, playback status, and player settings */
        esp_avrc_tg_cfg_t tg_cfg = ESP_AVRC_TG_CFG_DEFAULT();
        tg_cfg.app_settings = true;
        esp_avrc_tg_init_with_cfg(&tg_cfg);
        esp_avrc_tg_register_callback(bt_app_rc_tg_cb);
        esp_avrc_rn_evt_cap_mask_t evt_set = {0};
        esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &evt_set, ESP_AVRC_RN_PLAY_STATUS_CHANGE);
        esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &evt_set, ESP_AVRC_RN_TRACK_CHANGE);
        esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &evt_set, ESP_AVRC_RN_PLAY_POS_CHANGED);
        esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &evt_set, ESP_AVRC_RN_APP_SETTING_CHANGE);
        esp_avrc_tg_set_rn_evt_cap(&evt_set);

        esp_a2d_source_init();
        esp_a2d_register_callback(&bt_app_a2d_cb);
        esp_a2d_source_register_data_callback(bt_app_a2d_data_cb);

        /* Avoid the state error of s_a2d_state caused by the connection initiated by the peer device. */
        esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
        esp_bt_gap_get_device_name();

        ESP_LOGI(BT_AV_TAG, "Starting device discovery...");
        s_a2d_state = APP_AV_STATE_DISCOVERING;
        esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 10, 0);

        /* create and start heart beat timer */
        do {
            int tmr_id = 0;
            s_tmr = xTimerCreate("connTmr", (10000 / portTICK_PERIOD_MS),
                                 pdTRUE, (void *) &tmr_id, bt_app_a2d_heart_beat);
            xTimerStart(s_tmr, portMAX_DELAY);
        } while (0);
        break;
    }
    /* other */
    default: {
        ESP_LOGE(BT_AV_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
    }
}

static void bt_app_a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    bt_app_work_dispatch(bt_app_av_sm_hdlr, event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
}

/* generate some random noise to simulate source audio */
static int32_t bt_app_a2d_data_cb(uint8_t *data, int32_t len)
{
    if (data == NULL || len < 0) {
        return 0;
    }

    int16_t *p_buf = (int16_t *)data;
    for (int i = 0; i < (len >> 1); i++) {
        p_buf[i] = rand() % (1 << 16);
    }

    return len;
}

static void bt_app_a2d_heart_beat(TimerHandle_t arg)
{
    bt_app_work_dispatch(bt_app_av_sm_hdlr, BT_APP_HEART_BEAT_EVT, NULL, 0, NULL, NULL);
}

static void bt_app_av_sm_hdlr(uint16_t event, void *param)
{
    ESP_LOGI(BT_AV_TAG, "%s state: %d, event: 0x%x", __func__, s_a2d_state, event);

    /* select handler according to different states */
    switch (s_a2d_state) {
    case APP_AV_STATE_DISCOVERING:
    case APP_AV_STATE_DISCOVERED:
        break;
    case APP_AV_STATE_UNCONNECTED:
        bt_app_av_state_unconnected_hdlr(event, param);
        break;
    case APP_AV_STATE_CONNECTING:
        bt_app_av_state_connecting_hdlr(event, param);
        break;
    case APP_AV_STATE_CONNECTED:
        bt_app_av_state_connected_hdlr(event, param);
        break;
    case APP_AV_STATE_DISCONNECTING:
        bt_app_av_state_disconnecting_hdlr(event, param);
        break;
    default:
        ESP_LOGE(BT_AV_TAG, "%s invalid state: %d", __func__, s_a2d_state);
        break;
    }
}

static bool is_one_bit_set_u8(uint8_t v)
{
    return (v != 0) && ((v & (uint8_t)(v - 1)) == 0);
}

static bool check_pref_mcc_against_sink_caps(const esp_a2d_mcc_t *sink_caps, const esp_a2d_mcc_t *pref_mcc)
{
    const esp_a2d_cie_sbc_t *caps;
    const esp_a2d_cie_sbc_t *cfg;

    if (sink_caps == NULL || pref_mcc == NULL) {
        return false;
    }
    if (sink_caps->type != pref_mcc->type) {
        return false;
    }

    if (pref_mcc->type != ESP_A2D_MCT_SBC) {
        return false;
    }

    caps = &sink_caps->cie.sbc_info;
    cfg = &pref_mcc->cie.sbc_info;

    /* For preferred configuration, each field should select a single value (one bit) */
    if (!is_one_bit_set_u8(cfg->samp_freq) || ((cfg->samp_freq & caps->samp_freq) != cfg->samp_freq)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->ch_mode) || ((cfg->ch_mode & caps->ch_mode) != cfg->ch_mode)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->block_len) || ((cfg->block_len & caps->block_len) != cfg->block_len)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->num_subbands) || ((cfg->num_subbands & caps->num_subbands) != cfg->num_subbands)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->alloc_mthd) || ((cfg->alloc_mthd & caps->alloc_mthd) != cfg->alloc_mthd)) {
        return false;
    }

    if (cfg->min_bitpool < caps->min_bitpool || cfg->max_bitpool > caps->max_bitpool || cfg->min_bitpool > cfg->max_bitpool) {
        return false;
    }

    return true;
}

static void bt_app_a2d_set_pref_mcc(esp_a2d_conn_hdl_t conn_hdl, const esp_a2d_mcc_t *sink_caps)
{
    esp_a2d_mcc_t pref_mcc;

    memset(&pref_mcc, 0, sizeof(pref_mcc));
    pref_mcc.type = ESP_A2D_MCT_SBC;
    pref_mcc.cie.sbc_info.samp_freq    = ESP_A2D_SBC_CIE_SF_44K;
    pref_mcc.cie.sbc_info.ch_mode      = ESP_A2D_SBC_CIE_CH_MODE_MONO; // Joint Stereo --> Mono
    pref_mcc.cie.sbc_info.block_len    = ESP_A2D_SBC_CIE_BLOCK_LEN_16;
    pref_mcc.cie.sbc_info.num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_8;
    pref_mcc.cie.sbc_info.alloc_mthd   = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
    pref_mcc.cie.sbc_info.min_bitpool  = 2;
    pref_mcc.cie.sbc_info.max_bitpool  = 35; // 53 --> 35

    if (!check_pref_mcc_against_sink_caps(sink_caps, &pref_mcc)) {
        ESP_LOGW(BT_AV_TAG, "pref_mcc not supported by sink");
        return;
    }

    esp_err_t ret = esp_a2d_source_set_pref_mcc(conn_hdl, &pref_mcc);
    ESP_LOGD(BT_AV_TAG, "Set pref_mcc result: %s", esp_err_to_name(ret));
}

static void bt_app_av_state_unconnected_hdlr(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = NULL;
    /* handle the events of interest in unconnected state */
    switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT:
    case ESP_A2D_AUDIO_STATE_EVT:
    case ESP_A2D_AUDIO_CFG_EVT:
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
        break;
    case BT_APP_HEART_BEAT_EVT: {
        uint8_t *bda = s_peer_bda;
        ESP_LOGI(BT_AV_TAG, "a2dp connecting to peer: %02x:%02x:%02x:%02x:%02x:%02x",
                 bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
        esp_a2d_source_connect(s_peer_bda);
        s_a2d_state = APP_AV_STATE_CONNECTING;
        s_connecting_intv = 0;
        break;
    }
    case ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        ESP_LOGI(BT_AV_TAG, "%s, delay value: %u * 1/10 ms", __func__, a2d->a2d_report_delay_value_stat.delay_value);
        break;
    }
    default: {
        ESP_LOGE(BT_AV_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
    }
}

static void bt_app_av_state_connecting_hdlr(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = NULL;

    /* handle the events of interest in connecting state */
    switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
            ESP_LOGI(BT_AV_TAG, "a2dp connected");
            s_a2d_state =  APP_AV_STATE_CONNECTED;
            s_media_state = APP_AV_MEDIA_STATE_IDLE;
            s_a2d_conn_hdl = a2d->conn_stat.conn_hdl;
        } else if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            s_a2d_conn_hdl = ESP_A2D_INVALID_CONN_HDL;
            s_a2d_state =  APP_AV_STATE_UNCONNECTED;
        }
        break;
    }
    case ESP_A2D_AUDIO_STATE_EVT:
    case ESP_A2D_AUDIO_CFG_EVT:
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
        break;
    case BT_APP_HEART_BEAT_EVT:
        /**
         * Switch state to APP_AV_STATE_UNCONNECTED
         * when connecting lasts more than 2 heart beat intervals.
         */
        if (++s_connecting_intv >= 2) {
            s_a2d_state = APP_AV_STATE_UNCONNECTED;
            s_connecting_intv = 0;
        }
        break;
    case ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        ESP_LOGI(BT_AV_TAG, "%s, delay value: %u * 1/10 ms", __func__, a2d->a2d_report_delay_value_stat.delay_value);
        break;
    }
    default:
        ESP_LOGE(BT_AV_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
}

static void bt_app_av_media_proc(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = NULL;

    switch (s_media_state) {
    case APP_AV_MEDIA_STATE_IDLE: {
        if (event == BT_APP_HEART_BEAT_EVT) {
            ESP_LOGI(BT_AV_TAG, "a2dp media ready checking ...");
            esp_a2d_media_ctrl_by_handle(s_a2d_conn_hdl, ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
        } else if (event == ESP_A2D_MEDIA_CTRL_ACK_EVT) {
            a2d = (esp_a2d_cb_param_t *)(param);
            if (a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
                    a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                ESP_LOGI(BT_AV_TAG, "a2dp media ready, starting ...");
                esp_a2d_media_ctrl_by_handle(s_a2d_conn_hdl, ESP_A2D_MEDIA_CTRL_START);
                s_media_state = APP_AV_MEDIA_STATE_STARTING;
            }
        }
        break;
    }
    case APP_AV_MEDIA_STATE_STARTING: {
        if (event == ESP_A2D_MEDIA_CTRL_ACK_EVT) {
            a2d = (esp_a2d_cb_param_t *)(param);
            if (a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_START &&
                    a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                ESP_LOGI(BT_AV_TAG, "a2dp media start successfully.");
                s_intv_cnt = 0;
                s_media_state = APP_AV_MEDIA_STATE_STARTED;
                bt_app_rc_tg_set_play_status(ESP_AVRC_PLAYBACK_PLAYING);
            } else {
                /* not started successfully, transfer to idle state */
                ESP_LOGI(BT_AV_TAG, "a2dp media start failed.");
                s_media_state = APP_AV_MEDIA_STATE_IDLE;
            }
        }
        break;
    }
    case APP_AV_MEDIA_STATE_STARTED: {
        if (event == BT_APP_HEART_BEAT_EVT) {
            /* stop media after 10 heart beat intervals */
            if (++s_intv_cnt >= 10) {
                ESP_LOGI(BT_AV_TAG, "a2dp media suspending...");
                esp_a2d_media_ctrl_by_handle(s_a2d_conn_hdl, ESP_A2D_MEDIA_CTRL_SUSPEND);
                s_media_state = APP_AV_MEDIA_STATE_STOPPING;
                s_intv_cnt = 0;
            }
        }
        break;
    }
    case APP_AV_MEDIA_STATE_STOPPING: {
        if (event == ESP_A2D_MEDIA_CTRL_ACK_EVT) {
            a2d = (esp_a2d_cb_param_t *)(param);
            if (a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_SUSPEND &&
                    a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                ESP_LOGI(BT_AV_TAG, "a2dp media suspend successfully, disconnecting...");
                s_media_state = APP_AV_MEDIA_STATE_IDLE;
                bt_app_rc_tg_set_play_status(ESP_AVRC_PLAYBACK_STOPPED);
                esp_a2d_source_disconnect_by_handle(s_a2d_conn_hdl);
                s_a2d_state = APP_AV_STATE_DISCONNECTING;
            } else {
                ESP_LOGI(BT_AV_TAG, "a2dp media suspending...");
                esp_a2d_media_ctrl_by_handle(s_a2d_conn_hdl, ESP_A2D_MEDIA_CTRL_SUSPEND);
            }
        }
        break;
    }
    default: {
        break;
    }
    }
}

static void bt_app_av_state_connected_hdlr(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = NULL;

    /* handle the events of interest in connected state */
    switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            ESP_LOGI(BT_AV_TAG, "a2dp disconnected");
            s_a2d_conn_hdl = ESP_A2D_INVALID_CONN_HDL;
            s_a2d_state = APP_AV_STATE_UNCONNECTED;
            s_tg_play_status = ESP_AVRC_PLAYBACK_STOPPED;
        }
        break;
    }
    case ESP_A2D_AUDIO_STATE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        if (ESP_A2D_AUDIO_STATE_STARTED == a2d->audio_stat.state) {
            s_pkt_cnt = 0;
        }
        break;
    }
    case ESP_A2D_AUDIO_CFG_EVT:
        // not supposed to occur for A2DP source
        break;
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
    case BT_APP_HEART_BEAT_EVT: {
        bt_app_av_media_proc(event, param);
        break;
    }
    case ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        ESP_LOGI(BT_AV_TAG, "%s, delay value: %u * 1/10 ms", __func__, a2d->a2d_report_delay_value_stat.delay_value);
        break;
    }
    case ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        esp_a2d_mcc_t *sink_mcc = &a2d->a2d_report_snk_codec_caps_stat.mcc;
        ESP_LOGI(BT_AV_TAG, "sink codec type: %d", sink_mcc->type);
        /* for now only SBC stream is supported */
        if (sink_mcc->type == ESP_A2D_MCT_SBC) {
            ESP_LOGI(BT_AV_TAG, "sink codec capabilities: 0x%x-0x%x-0x%x-0x%x-0x%x-%d-%d",
                     sink_mcc->cie.sbc_info.samp_freq,
                     sink_mcc->cie.sbc_info.ch_mode,
                     sink_mcc->cie.sbc_info.block_len,
                     sink_mcc->cie.sbc_info.num_subbands,
                     sink_mcc->cie.sbc_info.alloc_mthd,
                     sink_mcc->cie.sbc_info.min_bitpool,
                     sink_mcc->cie.sbc_info.max_bitpool);
        }
        bt_app_a2d_set_pref_mcc(a2d->a2d_report_snk_codec_caps_stat.conn_hdl, sink_mcc);
        break;
    }
    case ESP_A2D_SRC_SET_PREF_MCC_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        ESP_LOGI(BT_AV_TAG, "Set preferred media codec config result: conn_hdl: %d, set_status: %d",
                 a2d->a2d_set_pref_mcc_stat.conn_hdl, a2d->a2d_set_pref_mcc_stat.set_status);
        break;
    }
    default: {
        ESP_LOGE(BT_AV_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
    }
}

static void bt_app_av_state_disconnecting_hdlr(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = NULL;

    /* handle the events of interest in disconnecing state */
    switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            ESP_LOGI(BT_AV_TAG, "a2dp disconnected");
            s_a2d_conn_hdl = ESP_A2D_INVALID_CONN_HDL;
            s_a2d_state =  APP_AV_STATE_UNCONNECTED;
            s_tg_play_status = ESP_AVRC_PLAYBACK_STOPPED;
        }
        break;
    }
    case ESP_A2D_AUDIO_STATE_EVT:
    case ESP_A2D_AUDIO_CFG_EVT:
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
    case BT_APP_HEART_BEAT_EVT:
        break;
    case ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT: {
        a2d = (esp_a2d_cb_param_t *)(param);
        ESP_LOGI(BT_AV_TAG, "%s, delay value: 0x%u * 1/10 ms", __func__, a2d->a2d_report_delay_value_stat.delay_value);
        break;
    }
    default: {
        ESP_LOGE(BT_AV_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
    }
}

/* callback function for AVRCP controller */
static void bt_app_rc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
    case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT:
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
    case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT:
    case ESP_AVRC_CT_PROF_STATE_EVT: {
        bt_app_work_dispatch(bt_av_hdl_avrc_ct_evt, event, param, sizeof(esp_avrc_ct_cb_param_t), NULL, NULL);
        break;
    }
    default: {
        ESP_LOGE(BT_RC_CT_TAG, "Invalid AVRC event: %d", event);
        break;
    }
    }
}

static void bt_av_volume_changed(void)
{
    if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_avrc_peer_rn_cap,
                                           ESP_AVRC_RN_VOLUME_CHANGE)) {
        esp_avrc_ct_send_register_notification_cmd_by_handle(s_avrc_conn_hdl, APP_RC_CT_TL_RN_VOLUME_CHANGE, ESP_AVRC_RN_VOLUME_CHANGE, 0);
    }
}

void bt_av_notify_evt_handler(uint8_t event_id, esp_avrc_rn_param_t *event_parameter)
{
    switch (event_id) {
    /* when volume changed locally on target, this event comes */
    case ESP_AVRC_RN_VOLUME_CHANGE: {
        ESP_LOGI(BT_RC_CT_TAG, "Volume changed: %d", event_parameter->volume);
        ESP_LOGI(BT_RC_CT_TAG, "Set absolute volume: volume %d", event_parameter->volume + 5);
        esp_avrc_ct_send_set_absolute_volume_cmd_by_handle(s_avrc_conn_hdl, APP_RC_CT_TL_RN_VOLUME_CHANGE, event_parameter->volume + 5);
        bt_av_volume_changed();
        break;
    }
    /* other */
    default:
        break;
    }
}

/* AVRC controller event handler */
static void bt_av_hdl_avrc_ct_evt(uint16_t event, void *p_param)
{
    ESP_LOGD(BT_RC_CT_TAG, "%s evt %d", __func__, event);
    esp_avrc_ct_cb_param_t *rc = (esp_avrc_ct_cb_param_t *)(p_param);

    switch (event) {
    /* when connection state changed, this event comes */
    case ESP_AVRC_CT_CONNECTION_STATE_EVT: {
        uint8_t *bda = rc->conn_stat.remote_bda;
        ESP_LOGI(BT_RC_CT_TAG, "AVRC conn_state event: state %d, [%02x:%02x:%02x:%02x:%02x:%02x]",
                 rc->conn_stat.connected, bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);

        s_avrc_conn_hdl = rc->conn_stat.connected ? rc->conn_stat.conn_hdl : ESP_AVRC_INVALID_CONN_HDL;
        if (rc->conn_stat.connected) {
            esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle(s_avrc_conn_hdl, APP_RC_CT_TL_GET_CAPS);
        } else {
            s_avrc_peer_rn_cap.bits = 0;
        }
        break;
    }
    /* when passthrough responded, this event comes */
    case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "AVRC passthrough response: key_code 0x%x, key_state %d, rsp_code %d", rc->psth_rsp.key_code,
                    rc->psth_rsp.key_state, rc->psth_rsp.rsp_code);
        break;
    }
    /* when notification changed, this event comes */
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "AVRC event notification: %d", rc->change_ntf.event_id);
        bt_av_notify_evt_handler(rc->change_ntf.event_id, &rc->change_ntf.event_parameter);
        break;
    }
    /* when indicate feature of remote device, this event comes */
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "AVRC remote features %"PRIx32", TG features %x", rc->rmt_feats.feat_mask, rc->rmt_feats.tg_feat_flag);
        break;
    }
    /* when get supported notification events capability of peer device, this event comes */
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "remote rn_cap: count %d, bitmask 0x%x", rc->get_rn_caps_rsp.cap_count,
                 rc->get_rn_caps_rsp.evt_set.bits);
        s_avrc_peer_rn_cap.bits = rc->get_rn_caps_rsp.evt_set.bits;

        bt_av_volume_changed();
        break;
    }
    /* when set absolute volume responded, this event comes */
    case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "Set absolute volume response: volume %d", rc->set_volume_rsp.volume);
        break;
    }
    /* when avrcp controller init or deinit completed, this event comes */
    case ESP_AVRC_CT_PROF_STATE_EVT: {
        if (ESP_AVRC_INIT_SUCCESS == rc->avrc_ct_init_stat.state) {
            ESP_LOGI(BT_RC_CT_TAG, "AVRCP CT STATE: Init Complete");
        } else if (ESP_AVRC_DEINIT_SUCCESS == rc->avrc_ct_init_stat.state) {
            ESP_LOGI(BT_RC_CT_TAG, "AVRCP CT STATE: Deinit Complete");
        } else {
            ESP_LOGE(BT_RC_CT_TAG, "AVRCP CT STATE error: %d", rc->avrc_ct_init_stat.state);
        }
        break;
    }
    /* other */
    default: {
        ESP_LOGE(BT_RC_CT_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
    }
}

/* deep copy and free callbacks for ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT */
static void bt_app_rc_tg_copy_set_app_value(void *p_dest, void *p_src, int len)
{
    esp_avrc_tg_cb_param_t *p_dest_rc = (esp_avrc_tg_cb_param_t *)p_dest;
    esp_avrc_tg_cb_param_t *p_src_rc = (esp_avrc_tg_cb_param_t *)p_src;
    size_t vals_size = p_src_rc->set_app_value.num_val * sizeof(esp_avrc_set_app_value_param_t);

    (void)len;
    p_dest_rc->set_app_value.p_vals = NULL;
    if (p_src_rc->set_app_value.p_vals != NULL && vals_size > 0) {
        p_dest_rc->set_app_value.p_vals = malloc(vals_size);
        if (p_dest_rc->set_app_value.p_vals != NULL) {
            memcpy(p_dest_rc->set_app_value.p_vals, p_src_rc->set_app_value.p_vals, vals_size);
        } else {
            ESP_LOGE(BT_RC_TG_TAG, "%s malloc failed", __func__);
        }
    }
}

static void bt_app_rc_tg_free_set_app_value(void *p_param)
{
    esp_avrc_tg_cb_param_t *rc = (esp_avrc_tg_cb_param_t *)p_param;

    if (rc != NULL && rc->set_app_value.p_vals != NULL) {
        free(rc->set_app_value.p_vals);
        rc->set_app_value.p_vals = NULL;
    }
}

/* callback function for AVRCP target */
static void bt_app_rc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT:
        bt_app_work_dispatch(bt_av_hdl_avrc_tg_evt, event, param, sizeof(esp_avrc_tg_cb_param_t),
                             bt_app_rc_tg_copy_set_app_value, bt_app_rc_tg_free_set_app_value);
        break;
    case ESP_AVRC_TG_CONNECTION_STATE_EVT:
    case ESP_AVRC_TG_REMOTE_FEATURES_EVT:
    case ESP_AVRC_TG_PASSTHROUGH_CMD_EVT:
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
    case ESP_AVRC_TG_PROF_STATE_EVT:
    case ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT:
    case ESP_AVRC_TG_LIST_PLAYER_APP_VALUES_EVT:
    case ESP_AVRC_TG_GET_CUR_PLAYER_APP_VALUE_EVT:
    case ESP_AVRC_TG_GET_PLAYER_APP_ATTR_TEXT_EVT:
    case ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT:
    case ESP_AVRC_TG_INFORM_DISPLAY_CHARSET_EVT:
    case ESP_AVRC_TG_GET_PLAY_STATUS_EVT:
    case ESP_AVRC_TG_GET_ELEM_ATTR_EVT:
    case ESP_AVRC_TG_SEND_META_RSP_EVT:
        bt_app_work_dispatch(bt_av_hdl_avrc_tg_evt, event, param, sizeof(esp_avrc_tg_cb_param_t), NULL, NULL);
        break;
    default:
        ESP_LOGE(BT_RC_TG_TAG, "Invalid AVRC event: %d", event);
        break;
    }
}

/* send the current value of a notification, a CHANGED response is only sent if the controller registered for it */
static void bt_app_rc_tg_notify(esp_avrc_conn_hdl_t conn_hdl, esp_avrc_rn_event_ids_t event_id, esp_avrc_rn_rsp_t rsp)
{
    esp_avrc_rn_param_t rn_param;
    memset(&rn_param, 0, sizeof(rn_param));

    switch (event_id) {
    case ESP_AVRC_RN_PLAY_STATUS_CHANGE:
        rn_param.playback = s_tg_play_status;
        break;
    case ESP_AVRC_RN_TRACK_CHANGE:
        memcpy(rn_param.elm_id, s_tg_track_uid, sizeof(rn_param.elm_id));
        break;
    case ESP_AVRC_RN_PLAY_POS_CHANGED:
        rn_param.play_pos = bt_app_rc_tg_song_pos();
        break;
    case ESP_AVRC_RN_APP_SETTING_CHANGE:
        rn_param.app_setting.num_attr = 1;
        rn_param.app_setting.attrs[0].attr_id = ESP_AVRC_PS_REPEAT_MODE;
        rn_param.app_setting.attrs[0].attr_val = s_tg_repeat_mode;
        break;
    default:
        ESP_LOGW(BT_RC_TG_TAG, "Unsupported notification event: %d", event_id);
        return;
    }

    if (rsp == ESP_AVRC_RN_RSP_CHANGED) {
        if (!esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_tg_rn_registered, event_id)) {
            return;
        }
        /* a CHANGED response ends the registration */
        esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_CLEAR, &s_tg_rn_registered, event_id);
    } else {
        esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &s_tg_rn_registered, event_id);
    }
    esp_avrc_tg_send_rn_rsp_by_handle(conn_hdl, event_id, rsp, &rn_param);
}

static void bt_app_rc_tg_set_play_status(esp_avrc_playback_stat_t status)
{
    if (status == ESP_AVRC_PLAYBACK_PLAYING) {
        s_tg_play_start_tick = xTaskGetTickCount();
    }
    if (s_tg_play_status != status) {
        bool started = (status == ESP_AVRC_PLAYBACK_PLAYING);
        s_tg_play_status = status;
        bt_app_rc_tg_notify(s_avrc_conn_hdl, ESP_AVRC_RN_PLAY_STATUS_CHANGE, ESP_AVRC_RN_RSP_CHANGED);
        if (started) {
            /* The new id is current from this point, so a later INTERIM and this CHANGED agree. */
            s_tg_track_uid[7]++;
            ESP_LOGI(BT_RC_TG_TAG, "track started, uid byte %u", s_tg_track_uid[7]);
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_tg_rn_registered,
                                                   ESP_AVRC_RN_TRACK_CHANGE)) {
                bt_app_rc_tg_notify(s_avrc_conn_hdl, ESP_AVRC_RN_TRACK_CHANGE, ESP_AVRC_RN_RSP_CHANGED);
            }
            bt_app_rc_tg_pos_arm();
        } else {
            bt_app_rc_tg_pos_disarm();
        }
    }
}

static uint32_t bt_app_rc_tg_song_pos(void)
{
    if (s_tg_play_status != ESP_AVRC_PLAYBACK_PLAYING) {
        return 0;
    }
    uint32_t pos = (xTaskGetTickCount() - s_tg_play_start_tick) * portTICK_PERIOD_MS;
    return (pos < APP_TRACK_LEN_MS) ? pos : APP_TRACK_LEN_MS;
}

/* 0 and 0xFFFFFFFF are the spec values for "target chooses" and "do not report periodically". */
static uint32_t bt_app_rc_tg_pos_interval_ms(void)
{
    if (s_tg_pos_interval_s == 0xFFFFFFFF) {
        return 0;
    }
    if (s_tg_pos_interval_s == 0 || s_tg_pos_interval_s > 600) {
        return (s_tg_pos_interval_s == 0) ? 1000 : 600000;
    }
    return s_tg_pos_interval_s * 1000;
}

static void bt_app_rc_tg_pos_disarm(void)
{
    if (s_tg_pos_tmr != NULL) {
        xTimerStop(s_tg_pos_tmr, 0);
    }
}

static void bt_app_rc_tg_pos_timer_cb(TimerHandle_t arg)
{
    (void)arg;
    if (!bt_app_work_dispatch(bt_app_rc_tg_pos_due, 0, NULL, 0, NULL, NULL) && s_tg_pos_tmr != NULL) {
        xTimerStart(s_tg_pos_tmr, 0);
    }
}

static void bt_app_rc_tg_pos_arm(void)
{
    uint32_t interval_ms = bt_app_rc_tg_pos_interval_ms();

    if (interval_ms == 0 || s_tg_play_status != ESP_AVRC_PLAYBACK_PLAYING ||
            !esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_tg_rn_registered,
                                                ESP_AVRC_RN_PLAY_POS_CHANGED)) {
        bt_app_rc_tg_pos_disarm();
        return;
    }
    if (s_tg_pos_tmr == NULL) {
        s_tg_pos_tmr = xTimerCreate("tgPos", pdMS_TO_TICKS(interval_ms), pdFALSE, NULL, bt_app_rc_tg_pos_timer_cb);
    }
    if (s_tg_pos_tmr != NULL) {
        xTimerChangePeriod(s_tg_pos_tmr, pdMS_TO_TICKS(interval_ms), 0);
    }
}

static void bt_app_rc_tg_pos_due(uint16_t event, void *param)
{
    (void)event;
    (void)param;
    if (s_tg_play_status != ESP_AVRC_PLAYBACK_PLAYING ||
            !esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_tg_rn_registered,
                                                ESP_AVRC_RN_PLAY_POS_CHANGED)) {
        return;
    }
    ESP_LOGI(BT_RC_TG_TAG, "notify play position %"PRIu32" ms", bt_app_rc_tg_song_pos());
    bt_app_rc_tg_notify(s_avrc_conn_hdl, ESP_AVRC_RN_PLAY_POS_CHANGED, ESP_AVRC_RN_RSP_CHANGED);
}

static void bt_app_rc_tg_send_elem_attr(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t num_req, const uint32_t *req_ids)
{
    esp_avrc_tg_elem_attr_t attrs[ESP_AVRC_MD_ATTR_MAX_NUM];
    uint8_t num = 0;

    /* an empty request asks for all attributes */
    uint8_t total = (num_req == 0) ? APP_TG_TRACK_ATTR_NUM : num_req;
    for (int i = 0; i < total && num < ESP_AVRC_MD_ATTR_MAX_NUM; i++) {
        uint32_t attr_id = (num_req == 0) ? (uint32_t)(i + 1) : req_ids[i];
        if (attr_id == 0 || attr_id > APP_TG_TRACK_ATTR_NUM) {
            /* unknown attributes, including the cover art handle, are left out */
            continue;
        }
        attrs[num].attr_id = attr_id;
        attrs[num].charset = ESP_AVRC_CHARSET_UTF8;
        attrs[num].len = strlen(s_tg_track_attrs[attr_id - 1]);
        attrs[num].p_value = (const uint8_t *)s_tg_track_attrs[attr_id - 1];
        num++;
    }
    esp_avrc_tg_send_elem_attr_rsp(conn_hdl, trans_id, num, attrs);
}

static void bt_app_rc_tg_send_value_text(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t attr_id,
                                         uint8_t num_val, const uint8_t *val_ids)
{
    esp_avrc_app_setting_text_t texts[ESP_AVRC_PS_MAX_NUM];

    if (attr_id != ESP_AVRC_PS_REPEAT_MODE) {
        esp_avrc_tg_send_meta_reject(conn_hdl, trans_id, ESP_AVRC_META_STS_BAD_PARAM);
        return;
    }
    for (int i = 0; i < num_val; i++) {
        const char *text;
        if (val_ids[i] == ESP_AVRC_PS_REPEAT_OFF) {
            text = "Off";
        } else if (val_ids[i] == ESP_AVRC_PS_REPEAT_SINGLE) {
            text = "Single Track";
        } else {
            esp_avrc_tg_send_meta_reject(conn_hdl, trans_id, ESP_AVRC_META_STS_BAD_PARAM);
            return;
        }
        texts[i].id = val_ids[i];
        texts[i].charset = ESP_AVRC_CHARSET_UTF8;
        texts[i].len = strlen(text);
        texts[i].p_text = (const uint8_t *)text;
    }
    esp_avrc_tg_send_app_value_text_rsp(conn_hdl, trans_id, num_val, texts);
}

/* true if every requested player application setting attribute is supported */
static bool bt_app_rc_tg_attrs_supported(uint8_t num_attr, const uint8_t *attr_ids)
{
    for (int i = 0; i < num_attr; i++) {
        if (attr_ids[i] != ESP_AVRC_PS_REPEAT_MODE) {
            return false;
        }
    }
    return num_attr > 0;
}

/* AVRC target event handler */
static void bt_av_hdl_avrc_tg_evt(uint16_t event, void *p_param)
{
    ESP_LOGD(BT_RC_TG_TAG, "%s evt %d", __func__, event);
    esp_avrc_tg_cb_param_t *rc = (esp_avrc_tg_cb_param_t *)(p_param);

    switch (event) {
    /* when connection state changed, this event comes */
    case ESP_AVRC_TG_CONNECTION_STATE_EVT: {
        uint8_t *bda = rc->conn_stat.remote_bda;
        ESP_LOGI(BT_RC_TG_TAG, "AVRC conn_state event: state %d, [%02x:%02x:%02x:%02x:%02x:%02x]",
                 rc->conn_stat.connected, bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
        s_avrc_conn_hdl = rc->conn_stat.connected ? rc->conn_stat.conn_hdl : ESP_AVRC_INVALID_CONN_HDL;
        if (!rc->conn_stat.connected) {
            s_tg_rn_registered.bits = 0;
            s_tg_pos_interval_s = 0xFFFFFFFF;
            bt_app_rc_tg_pos_disarm();
        }
        break;
    }
    /* when indicate feature of remote device, this event comes */
    case ESP_AVRC_TG_REMOTE_FEATURES_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "AVRC remote features: 0x%"PRIx32", CT features: 0x%x",
                 rc->rmt_feats.feat_mask, rc->rmt_feats.ct_feat_flag);
        break;
    }
    /* when passthrough commanded, this event comes */
    case ESP_AVRC_TG_PASSTHROUGH_CMD_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "AVRC passthrough cmd: key_code 0x%x, key_state %d",
                 rc->psth_cmd.key_code, rc->psth_cmd.key_state);
        break;
    }
    /* when the controller registers a notification, report the current value right away */
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "AVRC register notification: event_id 0x%x, param %"PRIu32,
                 rc->reg_ntf.event_id, rc->reg_ntf.event_parameter);
        if (rc->reg_ntf.event_id == ESP_AVRC_RN_PLAY_POS_CHANGED) {
            s_tg_pos_interval_s = rc->reg_ntf.event_parameter;
        }
        bt_app_rc_tg_notify(rc->reg_ntf.conn_hdl, rc->reg_ntf.event_id, ESP_AVRC_RN_RSP_INTERIM);
        if (rc->reg_ntf.event_id == ESP_AVRC_RN_PLAY_POS_CHANGED) {
            bt_app_rc_tg_pos_arm();
        }
        break;
    }
    /* when the controller changes a player application setting, this event comes */
    case ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT: {
        if (rc->set_app_value.num_val > 0 && rc->set_app_value.p_vals == NULL) {
            esp_avrc_tg_send_meta_reject(rc->set_app_value.conn_hdl, rc->set_app_value.trans_id,
                                         ESP_AVRC_META_STS_INTERNAL_ERR);
            break;
        }
        bool valid = (rc->set_app_value.num_val > 0);
        uint8_t new_repeat = s_tg_repeat_mode;

        for (int i = 0; i < rc->set_app_value.num_val; i++) {
            const esp_avrc_set_app_value_param_t *val = &rc->set_app_value.p_vals[i];
            ESP_LOGI(BT_RC_TG_TAG, "AVRC set player app value: attr %d, value %d", val->attr_id, val->attr_val);
            if (val->attr_id != ESP_AVRC_PS_REPEAT_MODE ||
                    (val->attr_val != ESP_AVRC_PS_REPEAT_OFF && val->attr_val != ESP_AVRC_PS_REPEAT_SINGLE)) {
                valid = false;
                break;
            }
            new_repeat = val->attr_val;
        }
        if (!valid) {
            esp_avrc_tg_send_meta_reject(rc->set_app_value.conn_hdl, rc->set_app_value.trans_id,
                                         ESP_AVRC_META_STS_BAD_PARAM);
            break;
        }
        esp_avrc_tg_send_set_app_value_rsp(rc->set_app_value.conn_hdl, rc->set_app_value.trans_id);
        if (new_repeat != s_tg_repeat_mode) {
            s_tg_repeat_mode = new_repeat;
            bt_app_rc_tg_notify(rc->set_app_value.conn_hdl, ESP_AVRC_RN_APP_SETTING_CHANGE, ESP_AVRC_RN_RSP_CHANGED);
        }
        break;
    }
    case ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "list player app attributes");
        uint8_t attr_ids[] = {ESP_AVRC_PS_REPEAT_MODE};
        esp_avrc_tg_send_list_app_attr_rsp(rc->list_app_attr.conn_hdl, rc->list_app_attr.trans_id,
                                           sizeof(attr_ids), attr_ids);
        break;
    }
    case ESP_AVRC_TG_LIST_PLAYER_APP_VALUES_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "list player app values: attr %d", rc->list_app_values.attr_id);
        if (rc->list_app_values.attr_id != ESP_AVRC_PS_REPEAT_MODE) {
            esp_avrc_tg_send_meta_reject(rc->list_app_values.conn_hdl, rc->list_app_values.trans_id,
                                         ESP_AVRC_META_STS_BAD_PARAM);
            break;
        }
        uint8_t val_ids[] = {ESP_AVRC_PS_REPEAT_OFF, ESP_AVRC_PS_REPEAT_SINGLE};
        esp_avrc_tg_send_list_app_values_rsp(rc->list_app_values.conn_hdl, rc->list_app_values.trans_id,
                                             sizeof(val_ids), val_ids);
        break;
    }
    case ESP_AVRC_TG_GET_CUR_PLAYER_APP_VALUE_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "get current player app value: %d attrs", rc->get_cur_app_value.num_attr);
        if (!bt_app_rc_tg_attrs_supported(rc->get_cur_app_value.num_attr, rc->get_cur_app_value.attr_ids)) {
            esp_avrc_tg_send_meta_reject(rc->get_cur_app_value.conn_hdl, rc->get_cur_app_value.trans_id,
                                         ESP_AVRC_META_STS_BAD_PARAM);
            break;
        }
        esp_avrc_set_app_value_param_t val = {
            .attr_id = ESP_AVRC_PS_REPEAT_MODE,
            .attr_val = s_tg_repeat_mode,
        };
        esp_avrc_tg_send_cur_app_value_rsp(rc->get_cur_app_value.conn_hdl, rc->get_cur_app_value.trans_id, 1, &val);
        break;
    }
    case ESP_AVRC_TG_GET_PLAYER_APP_ATTR_TEXT_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "get player app attribute text: %d attrs", rc->get_app_attr_text.num_attr);
        if (!bt_app_rc_tg_attrs_supported(rc->get_app_attr_text.num_attr, rc->get_app_attr_text.attr_ids)) {
            esp_avrc_tg_send_meta_reject(rc->get_app_attr_text.conn_hdl, rc->get_app_attr_text.trans_id,
                                         ESP_AVRC_META_STS_BAD_PARAM);
            break;
        }
        static const char repeat_text[] = "Repeat";
        esp_avrc_app_setting_text_t text = {
            .id = ESP_AVRC_PS_REPEAT_MODE,
            .charset = ESP_AVRC_CHARSET_UTF8,
            .len = sizeof(repeat_text) - 1,
            .p_text = (const uint8_t *)repeat_text,
        };
        esp_avrc_tg_send_app_attr_text_rsp(rc->get_app_attr_text.conn_hdl, rc->get_app_attr_text.trans_id, 1, &text);
        break;
    }
    case ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "get player app value text: attr %d, %d values",
                 rc->get_app_value_text.attr_id, rc->get_app_value_text.num_val);
        bt_app_rc_tg_send_value_text(rc->get_app_value_text.conn_hdl, rc->get_app_value_text.trans_id,
                                     rc->get_app_value_text.attr_id, rc->get_app_value_text.num_val,
                                     rc->get_app_value_text.val_ids);
        break;
    }
    /* the stack has accepted the command, all texts in this example are UTF-8 anyway */
    case ESP_AVRC_TG_INFORM_DISPLAY_CHARSET_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "AVRC controller supports %d character sets", rc->inform_charset.num_charset);
        break;
    }
    case ESP_AVRC_TG_GET_PLAY_STATUS_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "get play status");
        esp_avrc_tg_send_play_status_rsp(rc->get_play_status.conn_hdl, rc->get_play_status.trans_id,
                                         APP_TRACK_LEN_MS, bt_app_rc_tg_song_pos(), s_tg_play_status);
        break;
    }
    case ESP_AVRC_TG_GET_ELEM_ATTR_EVT: {
        ESP_LOGI(BT_RC_TG_TAG, "get element attributes: %d", rc->get_elem_attr.num_attr);
        bt_app_rc_tg_send_elem_attr(rc->get_elem_attr.conn_hdl, rc->get_elem_attr.trans_id,
                                    rc->get_elem_attr.num_attr, rc->get_elem_attr.attr_ids);
        break;
    }
    case ESP_AVRC_TG_SEND_META_RSP_EVT: {
        if (rc->meta_rsp_stat.status != ESP_AVRC_TG_RSP_ACCEPTED) {
            ESP_LOGW(BT_RC_TG_TAG, "meta rsp status %d for cmd_evt %d trans_id 0x%04x",
                     rc->meta_rsp_stat.status, rc->meta_rsp_stat.cmd_evt, rc->meta_rsp_stat.trans_id);
        }
        break;
    }
    /* when avrcp target init or deinit completed, this event comes */
    case ESP_AVRC_TG_PROF_STATE_EVT: {
        if (ESP_AVRC_INIT_SUCCESS == rc->avrc_tg_init_stat.state) {
            ESP_LOGI(BT_RC_TG_TAG, "AVRCP TG STATE: Init Complete");
        } else if (ESP_AVRC_DEINIT_SUCCESS == rc->avrc_tg_init_stat.state) {
            ESP_LOGI(BT_RC_TG_TAG, "AVRCP TG STATE: Deinit Complete");
        } else {
            ESP_LOGE(BT_RC_TG_TAG, "AVRCP TG STATE error: %d", rc->avrc_tg_init_stat.state);
        }
        break;
    }
    /* other */
    default: {
        ESP_LOGE(BT_RC_TG_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
    }
}

/*********************************
 * MAIN ENTRY POINT
 ********************************/

void app_main(void)
{
    char bda_str[18] = {0};
    /* initialize NVS — it is used to store PHY calibration data */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /*
     * This example only uses the functions of Classical Bluetooth.
     * So release the controller memory for Bluetooth Low Energy.
     */
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_BLE));

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    if (esp_bt_controller_init(&bt_cfg) != ESP_OK) {
        ESP_LOGE(BT_AV_TAG, "%s initialize controller failed", __func__);
        return;
    }
    if (esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT) != ESP_OK) {
        ESP_LOGE(BT_AV_TAG, "%s enable controller failed", __func__);
        return;
    }

    esp_bluedroid_config_t bluedroid_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
#if (CONFIG_EXAMPLE_SSP_ENABLED == false)
    bluedroid_cfg.ssp_en = false;
#endif
    if ((ret = esp_bluedroid_init_with_cfg(&bluedroid_cfg)) != ESP_OK) {
        ESP_LOGE(BT_AV_TAG, "%s initialize bluedroid failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    if (esp_bluedroid_enable() != ESP_OK) {
        ESP_LOGE(BT_AV_TAG, "%s enable bluedroid failed", __func__);
        return;
    }

#if (CONFIG_EXAMPLE_SSP_ENABLED == true)
    /* set default parameters for Secure Simple Pairing */
    esp_bt_sp_param_t param_type = ESP_BT_SP_IOCAP_MODE;
    esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_IO;
    esp_bt_gap_set_security_param(param_type, &iocap, sizeof(uint8_t));
#endif

    /*
     * Set default parameters for Legacy Pairing
     * Use variable pin, input pin code when pairing
     */
    esp_bt_pin_type_t pin_type = ESP_BT_PIN_TYPE_VARIABLE;
    esp_bt_pin_code_t pin_code;
    esp_bt_gap_set_pin(pin_type, 0, pin_code);

    ESP_LOGI(BT_AV_TAG, "Own address:[%s]", bda2str((uint8_t *)esp_bt_dev_get_address(), bda_str, sizeof(bda_str)));
    bt_app_task_start_up();
    /* Bluetooth device name, connection mode and profile set up */
    bt_app_work_dispatch(bt_av_hdl_stack_evt, BT_APP_STACK_UP_EVT, NULL, 0, NULL, NULL);
}
