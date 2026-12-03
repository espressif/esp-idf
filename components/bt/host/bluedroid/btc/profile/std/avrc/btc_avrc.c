/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*****************************************************************************
 *
 *  Filename:      btc_avrc.c
 *
 *  Description:   Bluetooth AVRC implementation
 *
 *****************************************************************************/
#include "common/bt_target.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "bta/bta_api.h"
#include "bta/bta_av_api.h"
#include "stack/avrc_defs.h"
#include "btc/btc_common.h"
#include "btc/btc_util.h"
#include "btc_av.h"
#include "btc_avrc.h"
#include "btc/btc_manage.h"
#include "esp_avrc_api.h"
#include "osi/mutex.h"
#include "osi/allocator.h"
#include "osi/alarm.h"

#if BTC_AV_INCLUDED
/* AVRCP requires a Target response within 1000 ms. Reject a little earlier. */
#define BTC_RC_META_RSP_TIMEOUT_MS      800

_Static_assert(ESP_AVRC_RN_APP_SETTING_MAX <= AVRC_MAX_APP_SETTINGS,
               "ESP_AVRC_RN_APP_SETTING_MAX exceeds the notification parameter array");
_Static_assert(ESP_AVRC_PS_MAX_NUM == AVRC_MAX_APP_ATTR_SIZE,
               "ESP_AVRC_PS_MAX_NUM and AVRC_MAX_APP_ATTR_SIZE size pas_cmd_t.ids, meta_rsp_t.ids/vals and the player-application command arrays");
_Static_assert(ESP_AVRC_CHARSET_MAX_NUM == AVRC_MAX_CHARSET_SIZE,
               "ESP_AVRC_CHARSET_MAX_NUM and AVRC_MAX_CHARSET_SIZE size pas_cmd_t.charsets and tAVRC_INFORM_CHARSET_CMD.charsets");
_Static_assert(ESP_AVRC_MD_ATTR_MAX_NUM == AVRC_MAX_ELEM_ATTR_SIZE,
               "ESP_AVRC_MD_ATTR_MAX_NUM and AVRC_MAX_ELEM_ATTR_SIZE size get_elem_attr.attr_ids and tAVRC_GET_ELEM_ATTRS_CMD.attrs");
_Static_assert(sizeof(esp_avrc_set_app_value_param_t) == sizeof(tAVRC_APP_SETTING) &&
               offsetof(esp_avrc_set_app_value_param_t, attr_id) == offsetof(tAVRC_APP_SETTING, attr_id) &&
               offsetof(esp_avrc_set_app_value_param_t, attr_val) == offsetof(tAVRC_APP_SETTING, attr_val),
               "esp_avrc_set_app_value_param_t and tAVRC_APP_SETTING must share the same layout");

static UINT8 opcode_from_pdu(UINT8 pdu);
static BOOLEAN send_reject_response (UINT8 rc_handle, UINT8 label, UINT8 pdu, UINT8 status);
static void handle_rc_connect (tBTA_AV_RC_OPEN *p_rc_open);
static void handle_rc_disconnect (tBTA_AV_RC_CLOSE *p_rc_close);
static void handle_rc_passthrough_rsp ( tBTA_AV_REMOTE_RSP *p_remote_rsp);
static void handle_rc_metamsg_cmd ( tBTA_AV_META_MSG *p_meta_msg);
static void handle_rc_metamsg_rsp ( tBTA_AV_META_MSG *p_remote_rsp);
static void btc_rc_upstreams_evt(UINT16 event, tAVRC_COMMAND *pavrc_cmd, UINT8 ctype, UINT8 label,
                                 UINT8 rc_handle);

/*****************************************************************************
**  Static variables
******************************************************************************/

/* flag indicating whether TG/CT is initialized */
static uint32_t s_rc_ct_init;
static uint32_t s_rc_tg_init;

#if AVRC_DYNAMIC_MEMORY == FALSE
static btc_rc_cb_t btc_rc_cb_inst[BTC_RC_MAX_CONN];
#define btc_rc_cb_arr   btc_rc_cb_inst
#else
btc_rc_cb_t *btc_rc_cb_ptr;
#define btc_rc_cb_arr   btc_rc_cb_ptr
#endif ///AVRC_DYNAMIC_MEMORY == FALSE

/*******************************************************************************
**
** Function         btc_rc_find_cb_by_handle
**
** Description      Find the AVRCP control block owning an AVRCP handle
**
** Returns          Pointer to the control block, NULL when not found
**
*******************************************************************************/
static btc_rc_cb_t *btc_rc_find_cb_by_handle(UINT8 rc_handle)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return NULL;
    }
#endif
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (btc_rc_cb_arr[i].rc_connected && btc_rc_cb_arr[i].rc_handle == rc_handle) {
            return &btc_rc_cb_arr[i];
        }
    }
    return NULL;
}

/*******************************************************************************
**
** Function         btc_rc_find_cb_by_addr
**
** Description      Find the AVRCP control block connected to a peer
**
** Returns          Pointer to the control block, NULL when not found
**
*******************************************************************************/
static btc_rc_cb_t *btc_rc_find_cb_by_addr(const BD_ADDR peer_addr)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return NULL;
    }
#endif
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (btc_rc_cb_arr[i].rc_connected &&
                bdcmp(btc_rc_cb_arr[i].rc_addr, peer_addr) == 0) {
            return &btc_rc_cb_arr[i];
        }
    }
    return NULL;
}

/*******************************************************************************
**
** Function         btc_rc_find_cb_by_avrc_hdl
**
** Description      Find the AVRCP control block for an application AVRCP handle
**
** Returns          Pointer to the control block, NULL when not found
**
*******************************************************************************/
static btc_rc_cb_t *btc_rc_find_cb_by_avrc_hdl(esp_avrc_conn_hdl_t conn_hdl)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return NULL;
    }
#endif
    if (conn_hdl == ESP_AVRC_INVALID_CONN_HDL) {
        return NULL;
    }
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (btc_rc_cb_arr[i].rc_connected &&
                btc_rc_cb_arr[i].avrc_conn_hdl == conn_hdl) {
            return &btc_rc_cb_arr[i];
        }
    }
    return NULL;
}

/*******************************************************************************
**
** Function         btc_rc_alloc_cb
**
** Description      Get a free AVRCP control block for a new session
**
** Returns          Pointer to the control block, NULL when all are in use
**
*******************************************************************************/
static btc_rc_cb_t *btc_rc_alloc_cb(void)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return NULL;
    }
#endif
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (!btc_rc_cb_arr[i].rc_connected) {
            btc_rc_cb_arr[i].avrc_conn_hdl = (esp_avrc_conn_hdl_t)(i + 1);
            return &btc_rc_cb_arr[i];
        }
    }
    return NULL;
}

/*******************************************************************************
**
** Function         btc_rc_default_cb
**
** Description      The control block the AVRCP APIs without a target device act
**                  on. That is the session of the device whose audio is being
**                  rendered, or any connected one if none is rendering.
**
** Returns          Pointer to a control block, NULL only if btc_rc_cb_arr[0] is NULL
**
*******************************************************************************/
static btc_rc_cb_t *btc_rc_default_cb(void)
{
    esp_a2d_conn_hdl_t conn_hdl;
    esp_bd_addr_t active_addr;

    if (btc_av_get_active_peer(&conn_hdl) &&
            btc_a2d_conn_hdl_get_peer(conn_hdl, active_addr)) {
        btc_rc_cb_t *p_cb = btc_rc_find_cb_by_addr(active_addr);
        if (p_cb != NULL) {
            return p_cb;
        }
    }
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (btc_rc_cb_arr[i].rc_connected) {
            return &btc_rc_cb_arr[i];
        }
    }
    /* nothing connected, the caller's connection check will reject the request */
    return &btc_rc_cb_arr[0];
}


static void btc_rc_tg_meta_alarm_free(btc_rc_cb_t *p_cb)
{
    if (p_cb != NULL && p_cb->rc_meta_alarm != NULL) {
        osi_alarm_cancel(p_cb->rc_meta_alarm);
        osi_alarm_free(p_cb->rc_meta_alarm);
        p_cb->rc_meta_alarm = NULL;
    }
}

static void btc_rc_tg_meta_pending_clear(btc_rc_cb_t *p_cb)
{
    if (p_cb == NULL) {
        return;
    }
    btc_rc_tg_meta_alarm_free(p_cb);
    memset(p_cb->rc_pending_trans_id, 0, sizeof(p_cb->rc_pending_trans_id));
    memset(p_cb->rc_pending_pdu, 0, sizeof(p_cb->rc_pending_pdu));
    memset(p_cb->rc_pending_deadline, 0, sizeof(p_cb->rc_pending_deadline));
}

/*******************************************************************************
**
** Function         btc_rc_reset_all
**
** Description      Drop the state of every AVRCP session
**
** Returns          void
**
*******************************************************************************/
static void btc_rc_reset_all(void)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return;
    }
#endif
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        btc_rc_tg_meta_alarm_free(&btc_rc_cb_arr[i]);
    }
    memset(btc_rc_cb_arr, 0, sizeof(btc_rc_cb_t) * BTC_RC_MAX_CONN);
}

static void btc_rc_close_all(void)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return;
    }
#endif
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (btc_rc_cb_arr[i].rc_connected) {
            BTA_AvCloseRc(btc_rc_cb_arr[i].rc_handle);
        }
    }
}

/* the AVRCP APIs that carry no target device act on the active device */
#define btc_rc_cb   (*btc_rc_default_cb())

/*******************************************************************************
**
** Function         btc_rc_target_cb
**
** Description      Resolve the session an AVRCP command is addressed to.
**                  ESP_AVRC_INVALID_CONN_HDL means the caller used the legacy
**                  API that has no target device, which acts on the active one.
**
** Returns          Pointer to a connected control block, NULL when the target is
**                  not connected
**
*******************************************************************************/
static btc_rc_cb_t *btc_rc_target_cb(esp_avrc_conn_hdl_t conn_hdl)
{
    btc_rc_cb_t *p_cb;

#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return NULL;
    }
#endif
    /* Deprecated APIs pass an invalid handle and act on the active session. */
    if (conn_hdl == ESP_AVRC_INVALID_CONN_HDL) {
        p_cb = btc_rc_default_cb();
        return p_cb->rc_connected ? p_cb : NULL;
    }
    return btc_rc_find_cb_by_avrc_hdl(conn_hdl);
}

/* Resolve the session an AVRCP command targets, bailing out when it is not
 * connected. Mirrors CHECK_ESP_RC_CONNECTED for the addressed APIs. */
#define CHECK_ESP_RC_TARGET(_hdl, _p_cb)    do { \
        (_p_cb) = btc_rc_target_cb(_hdl); \
        if ((_p_cb) == NULL) { \
            BTC_TRACE_WARNING("AVRC cmd when RC not connected"); \
            return BT_STATUS_FAIL; \
        } \
    } while (0)

const static uint16_t cs_psth_allowed_cmd[8] = {
    0x0000, /* bit mask: 0=SELECT, 1=UP, 2=DOWN, 3=LEFT,
                         4=RIGHT, 5=RIGHT_UP, 6=RIGHT_DOWN, 7=LEFT_UP,
                         8=LEFT_DOWN, 9=ROOT_MENU, 10=SETUP_MENU, 11=CONT_MENU,
                         12=FAV_MENU, 13=EXIT */
    0x0000, /* not used */
    0x1FFF, /* bit mask: 0=0, 1=1, 2=2, 3=3,
                         4=4, 5=5, 6=6, 7=7,
                         8=8, 9=9, 10=DOT, 11=ENTER,
                         12=CLEAR */
    0x0078, /* bit mask: 0=CHAN_UP, 1=CHAN_DOWN, 2=PREV_CHAN, 3=SOUND_SEL,
                         4=INPUT_SEL, 5=DISP_INFO, 6=HELP, 7=PAGE_UP,
                         8=PAGE_DOWN */
    0x1b7F, /* bit mask: 0=POWER, 1=VOL_UP, 2=VOL_DOWN, 3=MUTE,
                         4=PLAY, 5=STOP, 6=PAUSE, 7=RECORD,
                         8=REWIND, 9=FAST_FOR, 10=EJECT, 11=FORWARD,
                         12=BACKWARD */
    0x0000, /* bit mask: 0=ANGLE, 1=SUBPICT */
    0x0000, /* not used */
    0x003E  /* bit mask: 0=not used, 1=F1, 2=F2, 3=F3,
                         4=F4, 5=F5 */
};

const static uint16_t cs_psth_dft_supported_cmd[8] = {0};
static uint16_t s_psth_supported_cmd[8];

const static uint16_t cs_rn_allowed_evt = \
        0x21FE; /* bit mask: 0=rsvd, 1=play_status, 2=track_chg, 3=reached_end,
                             4=reached_start, 5=pos_chg, 6=batt_status, 7=sys_status_chg,
                             8=player_app_setting, 9=now_playing_content, 10=avail_players, 11=addressed_player,
                             12=UID, 13=volume_chg */

const static uint16_t cs_rn_dft_supported_evt = 0;
static uint16_t s_rn_supported_evt;
static esp_avrc_tg_cfg_t s_tg_cfg;

// event ids supported to register as CT
const static uint16_t cs_ct_rn_supported_evt = \
        0x2126; /* bit mask: 0=rsvd, 1=play_status, 2=track_chg, 3=reached_end,
                             4=reached_start, 5=pos_chg, 6=batt_status, 7=sys_status_chg,
                             8=player_app_setting, 9=now_playing_content, 10=avail_players, 11=addressed_player,
                             12=UID, 13=volume_chg */

/*****************************************************************************
**  Externs
******************************************************************************/
const uint16_t *btc_avrc_tg_get_allowed_command(void)
{
    return cs_psth_allowed_cmd;
}

const uint16_t *btc_avrc_tg_get_supported_command(void)
{
    return s_psth_supported_cmd;
}

bool btc_avrc_tg_check_supported_command(const uint16_t *cmd_set)
{
    if (cmd_set == NULL) {
        return false;
    }

    // check if cmd_set is a subset of allowed command set
    bool ret = true;
    for (int i = 0; i < 8; ++i) {
        if (cs_psth_allowed_cmd[i] != (cmd_set[i] | cs_psth_allowed_cmd[i])) {
            ret = false;
            break;
        }
    }

    return ret;
}

uint16_t btc_avrc_tg_get_rn_allowed_evt(void)
{
    return cs_rn_allowed_evt;
}

uint16_t btc_avrc_tg_get_rn_supported_evt(void)
{
    return s_rn_supported_evt;
}

bool btc_avrc_tg_check_rn_supported_evt(uint16_t evt_set)
{
    uint16_t evt_super_set = evt_set | cs_rn_allowed_evt;
    if (evt_super_set == cs_rn_allowed_evt) {
        return true;
    } else {
        return false;
    }
}

bool btc_avrc_tg_rn_evt_supported(uint8_t event_id)
{
    if (event_id > MAX_RC_NOTIFICATIONS) {
        return false;
    }
    uint16_t event_bits = s_rn_supported_evt;
    return ((event_bits >> event_id) & 0x0001) ?
           true : false;
}

bool btc_avrc_ct_rn_evt_supported(uint8_t event_id)
{
    if (event_id > MAX_RC_NOTIFICATIONS) {
        return false;
    }
    uint16_t event_bits = cs_ct_rn_supported_evt;
    return ((event_bits >> event_id) & 0x0001) ?
           true : false;
}

bool btc_avrc_ct_check_cover_art_support_by_handle(esp_avrc_conn_hdl_t conn_hdl)
{
    btc_rc_cb_t *p_cb = btc_rc_target_cb(conn_hdl);
    return (p_cb != NULL && (p_cb->rc_features & BTA_AV_FEAT_COVER_ART));
}

bool btc_avrc_tg_init_p(void)
{
    return (s_rc_tg_init == BTC_RC_TG_INIT_MAGIC);
}

bool btc_avrc_tg_app_settings_enabled(void)
{
    return btc_avrc_tg_init_p() && s_tg_cfg.app_settings;
}

bool btc_avrc_ct_init_p(void)
{
    return (s_rc_ct_init == BTC_RC_CT_INIT_MAGIC);
}

bool btc_avrc_tg_connected_p(void)
{
    return (s_rc_tg_init == BTC_RC_TG_INIT_MAGIC) &&
           (btc_rc_cb.rc_connected == TRUE);
}

bool btc_avrc_ct_connected_by_handle(esp_avrc_conn_hdl_t conn_hdl)
{
    btc_rc_cb_t *p_cb = btc_rc_target_cb(conn_hdl);
    return (s_rc_ct_init == BTC_RC_CT_INIT_MAGIC) &&
           (p_cb != NULL) &&
           (p_cb->rc_connected == TRUE) &&
           (p_cb->rc_features & BTA_AV_FEAT_RCTG);
}

void btc_avrc_arg_deep_copy(btc_msg_t *msg, void *p_dest, void *p_src)
{
    btc_avrc_args_t *dst = (btc_avrc_args_t *)p_dest;
    btc_avrc_args_t *src = (btc_avrc_args_t *)p_src;
    size_t len;

    switch (msg->act) {
#if BTC_AV_CA_INCLUDED
    case BTC_AVRC_CT_API_COVER_ART_GET_IMAGE_EVT:
        len = src->ca_get_img.image_descriptor_len;
        dst->ca_get_img.image_descriptor = (uint8_t *)osi_malloc(len);
        if (dst->ca_get_img.image_descriptor) {
            memcpy(dst->ca_get_img.image_descriptor, src->ca_get_img.image_descriptor, len);
            dst->ca_get_img.image_descriptor_len = len;
        } else {
            BTC_TRACE_ERROR("%s %d no mem\n", __FUNCTION__, msg->act);
            dst->ca_get_img.image_descriptor_len = 0;
        }
        break;
#endif
    default:
        BTC_TRACE_DEBUG("%s Unhandled deep copy %d\n", __FUNCTION__, msg->act);
        UNUSED(dst);
        UNUSED(src);
        UNUSED(len);
        break;
    }
}

void btc_avrc_arg_deep_free(btc_msg_t *msg)
{
    btc_avrc_args_t *arg = (btc_avrc_args_t *)msg->arg;

    switch (msg->act) {
#if BTC_AV_CA_INCLUDED
    case BTC_AVRC_CT_API_COVER_ART_GET_IMAGE_EVT:
        if (arg->ca_get_img.image_descriptor) {
            osi_free(arg->ca_get_img.image_descriptor);
        }
        break;
#endif
    default:
        BTC_TRACE_DEBUG("%s Unhandled deep free %d\n", __FUNCTION__, msg->act);
        UNUSED(arg);
        break;
    }
}

/* The entries and the strings they point to are packed into one allocation, freed with a single osi_free. */
static esp_avrc_app_setting_text_t *btc_avrc_tg_copy_app_setting_texts(const esp_avrc_app_setting_text_t *src, uint8_t num)
{
    size_t total = num * sizeof(esp_avrc_app_setting_text_t);
    for (int i = 0; i < num; i++) {
        total += src[i].len;
    }

    esp_avrc_app_setting_text_t *dst = (esp_avrc_app_setting_text_t *)osi_malloc(total);
    if (dst == NULL) {
        return NULL;
    }
    uint8_t *p_str = (uint8_t *)&dst[num];
    for (int i = 0; i < num; i++) {
        dst[i] = src[i];
        if (src[i].len > 0) {
            memcpy(p_str, src[i].p_text, src[i].len);
        }
        dst[i].p_text = p_str;
        p_str += src[i].len;
    }
    return dst;
}

static esp_avrc_tg_elem_attr_t *btc_avrc_tg_copy_elem_attrs(const esp_avrc_tg_elem_attr_t *src, uint8_t num)
{
    size_t total = num * sizeof(esp_avrc_tg_elem_attr_t);
    for (int i = 0; i < num; i++) {
        total += src[i].len;
    }

    esp_avrc_tg_elem_attr_t *dst = (esp_avrc_tg_elem_attr_t *)osi_malloc(total);
    if (dst == NULL) {
        return NULL;
    }
    uint8_t *p_str = (uint8_t *)&dst[num];
    for (int i = 0; i < num; i++) {
        dst[i] = src[i];
        if (src[i].len > 0) {
            memcpy(p_str, src[i].p_value, src[i].len);
        }
        dst[i].p_value = p_str;
        p_str += src[i].len;
    }
    return dst;
}

void btc_avrc_tg_arg_deep_copy(btc_msg_t *msg, void *p_dest, void *p_src)
{
    btc_avrc_tg_args_t *dst = (btc_avrc_tg_args_t *) p_dest;
    btc_avrc_tg_args_t *src = (btc_avrc_tg_args_t *)p_src;
    size_t len;

    switch (msg->act) {
    case BTC_AVRC_TG_API_SET_PSTH_SUPPORTED_CMD_EVT:
        len = 8 * sizeof(uint16_t);
        dst->set_psth_cmd = (uint16_t *)osi_malloc(len);
        if (dst->set_psth_cmd) {
            memcpy(dst->set_psth_cmd, src->set_psth_cmd, len);
        } else {
            BTC_TRACE_ERROR("%s %d no mem\n", __FUNCTION__, msg->act);
        }
        break;
    case BTC_AVRC_TG_API_SEND_META_RSP_EVT:
        if (src->meta_rsp.status != AVRC_STS_NO_ERROR || src->meta_rsp.num == 0) {
            break;
        }
        if (src->meta_rsp.pdu == AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT ||
                src->meta_rsp.pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT) {
            dst->meta_rsp.texts = btc_avrc_tg_copy_app_setting_texts(src->meta_rsp.texts, src->meta_rsp.num);
            if (dst->meta_rsp.texts == NULL) {
                BTC_TRACE_ERROR("%s %d no mem\n", __FUNCTION__, msg->act);
            }
        } else if (src->meta_rsp.pdu == AVRC_PDU_GET_ELEMENT_ATTR) {
            dst->meta_rsp.elem_attrs = btc_avrc_tg_copy_elem_attrs(src->meta_rsp.elem_attrs, src->meta_rsp.num);
            if (dst->meta_rsp.elem_attrs == NULL) {
                BTC_TRACE_ERROR("%s %d no mem\n", __FUNCTION__, msg->act);
            }
        }
        break;
    default:
        BTC_TRACE_DEBUG("%s Unhandled deep copy %d\n", __FUNCTION__, msg->act);
        break;
    }
}

void btc_avrc_tg_arg_deep_free(btc_msg_t *msg)
{
    btc_avrc_tg_args_t *arg = (btc_avrc_tg_args_t *)msg->arg;

    switch (msg->act) {
    case BTC_AVRC_TG_API_SET_PSTH_SUPPORTED_CMD_EVT:
        if (arg->set_psth_cmd) {
            osi_free(arg->set_psth_cmd);
        }
        break;
    case BTC_AVRC_TG_API_SEND_META_RSP_EVT:
        if (arg->meta_rsp.status != AVRC_STS_NO_ERROR || arg->meta_rsp.num == 0) {
            break;
        }
        if (arg->meta_rsp.pdu == AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT ||
                arg->meta_rsp.pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT) {
            if (arg->meta_rsp.texts) {
                osi_free(arg->meta_rsp.texts);
            }
        } else if (arg->meta_rsp.pdu == AVRC_PDU_GET_ELEMENT_ATTR) {
            if (arg->meta_rsp.elem_attrs) {
                osi_free(arg->meta_rsp.elem_attrs);
            }
        }
        break;
    default:
        BTC_TRACE_DEBUG("%s Unhandled deep free %d\n", __FUNCTION__, msg->act);
        break;
    }
}

/*****************************************************************************
**  Static functions
******************************************************************************/
static bool btc_avrc_tg_set_supported_command(const uint16_t *cmd_set)
{
    if (!btc_avrc_tg_init_p()) {
        BTC_TRACE_WARNING("%s failed: AVRC TG not yet initialized\n", __FUNCTION__);
        return false;
    }
    if (!btc_avrc_tg_check_supported_command(cmd_set)) {
        return false;
    } else {
        memcpy(s_psth_supported_cmd, cmd_set, sizeof(s_psth_supported_cmd));
        return true;
    }
}

static bool btc_avrc_tg_set_rn_supported_evt(uint16_t evt_set)
{
    if (!btc_avrc_tg_init_p()) {
        BTC_TRACE_WARNING("%s failed: AVRC TG not yet initialized\n", __FUNCTION__);
        return false;
    }

    if (btc_avrc_tg_check_rn_supported_evt(evt_set)) {
        s_rn_supported_evt = evt_set;
        return true;
    } else {
        return false;
    }
}

static inline void btc_avrc_ct_cb_to_app(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    esp_avrc_ct_cb_t btc_avrc_ct_cb = (esp_avrc_ct_cb_t)btc_profile_cb_get(BTC_PID_AVRC_CT);
    if (btc_avrc_ct_cb) {
        btc_avrc_ct_cb(event, param);
    }
}

static inline void btc_avrc_tg_cb_to_app(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param)
{
    esp_avrc_tg_cb_t btc_avrc_tg_cb = (esp_avrc_tg_cb_t)btc_profile_cb_get(BTC_PID_AVRC_TG);
    if (btc_avrc_tg_cb) {
        btc_avrc_tg_cb(event, param);
    }
}

/***************************************************************************
 *  Function       send_metamsg_rsp
 *
 *  - Argument:
 *                  rc_handle     RC handle corresponding to the connected RC
 *                  label            Label of the RC response
 *                  code            Response type
 *                  p_meta_rsp      Vendor response
 *
 *  - Description: Remote control metamsg response handler (AVRCP 1.3)
 *
 ***************************************************************************/
static BOOLEAN send_metamsg_rsp (UINT8 rc_handle, UINT8 label, tBTA_AV_CODE code,
                                 tAVRC_RESPONSE *p_meta_rsp)
{
    UINT8 ctype;

    if (!p_meta_rsp) {
        BTC_TRACE_WARNING("%s: Invalid response received from application", __FUNCTION__);
        return FALSE;
    }

    BTC_TRACE_EVENT("%s: rc_handle: %d, label: %d, code: 0x%02x, pdu: %d", __FUNCTION__,
                    rc_handle, label, code, p_meta_rsp->rsp.pdu);

    if (p_meta_rsp->rsp.status != AVRC_STS_NO_ERROR) {
        ctype = AVRC_RSP_REJ;
    } else {
        if (code < AVRC_RSP_NOT_IMPL) {
            if (code == AVRC_CMD_NOTIF) {
                ctype = AVRC_RSP_INTERIM;
            } else if (code == AVRC_CMD_STATUS) {
                ctype = AVRC_RSP_IMPL_STBL;
            } else {
                ctype = AVRC_RSP_ACCEPT;
            }
        } else {
            ctype = code;
        }
    }

    /* if response is for register_notification, make sure the rc has actually registered for this */
    if ((p_meta_rsp->rsp.pdu == AVRC_PDU_REGISTER_NOTIFICATION) && (code == AVRC_RSP_CHANGED)) {
        UINT8   event_id = p_meta_rsp->reg_notif.event_id;
        btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(rc_handle);
        if (event_id == 0 || event_id > MAX_RC_NOTIFICATIONS) {
            BTC_TRACE_WARNING("snd_metamsg_rsp: EINVAL reg_ntf evt_id 0x%x", event_id);
        } else if (p_cb == NULL) {
            BTC_TRACE_WARNING("snd_metamsg_rsp: unknown rc_handle %d", rc_handle);
        } else {
            BOOLEAN notify = p_cb->rc_ntf[event_id - 1].registered;

            /* de-register this notification for a CHANGED response */
            p_cb->rc_ntf[event_id - 1].registered = FALSE;
            BTC_TRACE_DEBUG("rc_handle: %d. event_id: 0x%02d deregistered",
                            rc_handle, event_id);
            if (notify) {
                BT_HDR *p_msg = NULL;
                tAVRC_STS status = AVRC_BldResponse(rc_handle, p_meta_rsp, &p_msg);

                if (status == AVRC_STS_NO_ERROR) {
                    BTC_TRACE_DEBUG("Sending notification to rc_handle: %d. event_id: 0x%02d",
                                    rc_handle, event_id);
                    BTA_AvMetaRsp(rc_handle, p_cb->rc_ntf[event_id - 1].label, ctype, p_msg);
                    return TRUE;
                } else {
                    BTC_TRACE_WARNING("snd_metamsg_rsp: bld_rsp failed stat: 0x%02x", status);
                }
            }
        }
        return FALSE;
    } else {
        // send response
        BT_HDR *p_msg = NULL;
        tAVRC_STS status;

        status = AVRC_BldResponse(rc_handle, p_meta_rsp, &p_msg);

        if (status == AVRC_STS_NO_ERROR) {
            BTA_AvMetaRsp(rc_handle, label, ctype, p_msg);
            return TRUE;
        } else {
            BTC_TRACE_ERROR("%s: failed to build metamsg response. status: 0x%02x",
                            __FUNCTION__, status);
            return FALSE;
        }
    }
}


static UINT8 opcode_from_pdu(UINT8 pdu)
{
    UINT8 opcode = 0;

    switch (pdu) {
    case AVRC_PDU_NEXT_GROUP:
    case AVRC_PDU_PREV_GROUP: /* pass thru */
        opcode  = AVRC_OP_PASS_THRU;
        break;

    default: /* vendor */
        opcode  = AVRC_OP_VENDOR;
        break;
    }

    return opcode;
}

/* Generic reject response */
static BOOLEAN send_reject_response (UINT8 rc_handle, UINT8 label, UINT8 pdu, UINT8 status)
{
    UINT8 ctype = AVRC_RSP_REJ;
    tAVRC_RESPONSE avrc_rsp;
    BT_HDR *p_msg = NULL;
    memset (&avrc_rsp, 0, sizeof(tAVRC_RESPONSE));

    avrc_rsp.rsp.opcode = opcode_from_pdu(pdu);
    avrc_rsp.rsp.pdu    = pdu;
    avrc_rsp.rsp.status = status;

    if (AVRC_STS_NO_ERROR == (status = AVRC_BldResponse(rc_handle, &avrc_rsp, &p_msg)) ) {
        BTC_TRACE_DEBUG("%s: Sending error notification to handle:%d. pdu:%s,status:0x%02x",
                        __FUNCTION__, rc_handle, dump_rc_pdu(pdu), status);
        BTA_AvMetaRsp(rc_handle, label, ctype, p_msg);
        return TRUE;
    }
    return FALSE;
}

static void btc_rc_tg_meta_timeout(void *data);

/* Cycling 12-bit sequence in bits [15:4] (never 0) + 4-bit AVCTP label in bits [3:0].
 * Accessed only on the BTC task. */
static uint16_t s_rc_tg_trans_seq;

static uint16_t btc_rc_tg_next_trans_id(UINT8 label)
{
    s_rc_tg_trans_seq = (s_rc_tg_trans_seq + 1) & 0x0FFFU;
    if (s_rc_tg_trans_seq == 0) {
        s_rc_tg_trans_seq = 1;
    }
    return (uint16_t)((s_rc_tg_trans_seq << 4) | (label & 0x0FU));
}

static esp_avrc_tg_cb_event_t btc_rc_tg_pdu_to_evt(UINT8 pdu)
{
    switch (pdu) {
    case AVRC_PDU_LIST_PLAYER_APP_ATTR:
        return ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT;
    case AVRC_PDU_LIST_PLAYER_APP_VALUES:
        return ESP_AVRC_TG_LIST_PLAYER_APP_VALUES_EVT;
    case AVRC_PDU_GET_CUR_PLAYER_APP_VALUE:
        return ESP_AVRC_TG_GET_CUR_PLAYER_APP_VALUE_EVT;
    case AVRC_PDU_SET_PLAYER_APP_VALUE:
        return ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT;
    case AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT:
        return ESP_AVRC_TG_GET_PLAYER_APP_ATTR_TEXT_EVT;
    case AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT:
        return ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT;
    case AVRC_PDU_GET_PLAY_STATUS:
        return ESP_AVRC_TG_GET_PLAY_STATUS_EVT;
    case AVRC_PDU_GET_ELEMENT_ATTR:
        return ESP_AVRC_TG_GET_ELEM_ATTR_EVT;
    default:
        return (esp_avrc_tg_cb_event_t)0;
    }
}

static void btc_rc_tg_meta_rsp_to_app(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id,
                                      UINT8 pdu, esp_avrc_tg_rsp_stat_t status)
{
    esp_avrc_tg_cb_param_t param;

    memset(&param, 0, sizeof(param));
    param.meta_rsp_stat.status = status;
    param.meta_rsp_stat.cmd_evt = btc_rc_tg_pdu_to_evt(pdu);
    param.meta_rsp_stat.trans_id = trans_id;
    param.meta_rsp_stat.conn_hdl = conn_hdl;
    btc_avrc_tg_cb_to_app(ESP_AVRC_TG_SEND_META_RSP_EVT, &param);
}

/* Point the one-shot alarm at the earliest pending deadline, or stop it. */
static void btc_rc_tg_meta_arm(btc_rc_cb_t *p_cb)
{
    UINT32 now;
    UINT32 wait = 0xFFFFFFFF;
    BOOLEAN any = FALSE;
    int idx;

    if (p_cb == NULL) {
        return;
    }
    now = osi_time_get_os_boottime_ms();
    for (int i = 0; i < BTC_RC_NUM_LABELS; i++) {
        UINT32 deadline;
        UINT32 delta;

        if (p_cb->rc_pending_trans_id[i] == 0) {
            continue;
        }
        deadline = p_cb->rc_pending_deadline[i];
        if (deadline == 0) {
            continue;
        }
        any = TRUE;
        delta = deadline - now;
        if ((int32_t)delta <= 0) {
            wait = 0;
            break;
        }
        if (delta < wait) {
            wait = delta;
        }
    }
    if (!any) {
        if (p_cb->rc_meta_alarm != NULL) {
            osi_alarm_cancel(p_cb->rc_meta_alarm);
        }
        return;
    }
    if (p_cb->rc_meta_alarm == NULL) {
#if AVRC_DYNAMIC_MEMORY == TRUE
        if (btc_rc_cb_arr == NULL) {
            return;
        }
#endif
        idx = (int)(p_cb - btc_rc_cb_arr);
        p_cb->rc_meta_alarm = osi_alarm_new("rc_meta", btc_rc_tg_meta_timeout,
                                            (void *)(uintptr_t)idx, NULL);
        if (p_cb->rc_meta_alarm == NULL) {
            BTC_TRACE_ERROR("%s: no alarm for metadata response timeout", __FUNCTION__);
            return;
        }
    } else {
        osi_alarm_cancel(p_cb->rc_meta_alarm);
    }
    if (wait == 0) {
        wait = 1;
    }
    if (osi_alarm_set(p_cb->rc_meta_alarm, wait) != OSI_ALARM_ERR_PASS) {
        BTC_TRACE_ERROR("%s: failed to arm metadata response timeout", __FUNCTION__);
    }
}

/* Drop one pending label and retarget the alarm at whatever is still waiting. */
static void btc_rc_tg_meta_cmd_end(btc_rc_cb_t *p_cb, UINT8 tl)
{
    if (p_cb == NULL || tl >= BTC_RC_NUM_LABELS) {
        return;
    }
    p_cb->rc_pending_trans_id[tl] = 0;
    p_cb->rc_pending_deadline[tl] = 0;
    btc_rc_tg_meta_arm(p_cb);
}

/* Runs on the BTC thread. Rejects every label whose deadline has passed. */
static void btc_rc_tg_meta_timeout(void *data)
{
    uintptr_t idx = (uintptr_t)data;
    btc_rc_cb_t *p_cb;
    UINT32 now;

#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return;
    }
#endif
    if (!btc_avrc_tg_init_p() || idx >= BTC_RC_MAX_CONN) {
        return;
    }
    p_cb = &btc_rc_cb_arr[idx];
    if (!p_cb->rc_connected) {
        return;
    }
    now = osi_time_get_os_boottime_ms();
    for (int i = 0; i < BTC_RC_NUM_LABELS; i++) {
        UINT8 pdu;
        UINT16 trans_id = p_cb->rc_pending_trans_id[i];
        UINT32 deadline = p_cb->rc_pending_deadline[i];

        if (trans_id == 0 || deadline == 0) {
            continue;
        }
        if ((int32_t)(deadline - now) > 0) {
            continue;
        }
        pdu = p_cb->rc_pending_pdu[i];
        p_cb->rc_pending_trans_id[i] = 0;
        p_cb->rc_pending_deadline[i] = 0;
        BTC_TRACE_WARNING("%s: pdu 0x%x label %d (trans_id 0x%04x) not answered, reject",
                          __FUNCTION__, pdu, i, trans_id);
        send_reject_response(p_cb->rc_handle, (UINT8)i, pdu, AVRC_STS_INTERNAL_ERR);
        btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, pdu, ESP_AVRC_TG_RSP_REJECTED_TIMEOUT);
    }
    btc_rc_tg_meta_arm(p_cb);
}

static void handle_rc_features(btc_rc_cb_t *p_cb)
{
    if ((p_cb->rc_features & BTA_AV_FEAT_RCTG) &&
        (p_cb->rc_tg_features != 0)) {
        esp_avrc_ct_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
        param.rmt_feats.feat_mask = p_cb->rc_features;
        param.rmt_feats.tg_feat_flag = p_cb->rc_tg_features;
        memcpy(param.rmt_feats.remote_bda, p_cb->rc_addr, sizeof(esp_bd_addr_t));
        param.rmt_feats.conn_hdl = p_cb->avrc_conn_hdl;
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_REMOTE_FEATURES_EVT, &param);
    }

    if ((p_cb->rc_features & BTA_AV_FEAT_RCCT) &&
        (p_cb->rc_ct_features != 0)) {
        esp_avrc_tg_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));
        param.rmt_feats.feat_mask = p_cb->rc_features;
        param.rmt_feats.ct_feat_flag = p_cb->rc_ct_features;
        memcpy(param.rmt_feats.remote_bda, p_cb->rc_addr, sizeof(esp_bd_addr_t));
        param.rmt_feats.conn_hdl = p_cb->avrc_conn_hdl;
        btc_avrc_tg_cb_to_app(ESP_AVRC_TG_REMOTE_FEATURES_EVT, &param);
    }
}


/***************************************************************************
 *  Function       handle_rc_connect
 *
 *  - Argument:    tBTA_AV_RC_OPEN  RC open data structure
 *
 *  - Description: RC connection event handler
 *
 ***************************************************************************/
static void handle_rc_connect (tBTA_AV_RC_OPEN *p_rc_open)
{
    BTC_TRACE_DEBUG("%s: rc_handle: %d", __FUNCTION__, p_rc_open->rc_handle);
    bt_bdaddr_t rc_addr;
    btc_rc_cb_t *p_cb;

    if (p_rc_open->status == BTA_AV_SUCCESS) {
        p_cb = btc_rc_find_cb_by_addr(p_rc_open->peer_addr);
        if (p_cb != NULL) {
            if (p_cb->rc_handle != p_rc_open->rc_handle) {
                /* same device reconnected with new handle - close stale one.
                 * The close is queued, so the old RC_CLOSE cannot find this block
                 * once rc_handle is replaced. Drop the unanswered queries here. */
                BTC_TRACE_DEBUG("Peer reconnected with rc_handle %d, closing stale %d",
                                p_rc_open->rc_handle, p_cb->rc_handle);
#if BTC_AV_CA_INCLUDED
                p_cb->rc_cover_art_connected = FALSE;
#endif
                BTA_AvCloseRc(p_cb->rc_handle);
                btc_rc_tg_meta_pending_clear(p_cb);
            }
        } else {
            p_cb = btc_rc_alloc_cb();
            if (p_cb == NULL) {
                BTC_TRACE_WARNING("No free AVRCP session, rejecting rc_handle %d",
                                  p_rc_open->rc_handle);
                BTA_AvCloseRc(p_rc_open->rc_handle);
                return;
            }
        }
        memcpy(p_cb->rc_addr, p_rc_open->peer_addr, sizeof(BD_ADDR));
        p_cb->rc_features = p_rc_open->peer_features;
        p_cb->rc_connected = TRUE;
        p_cb->rc_handle = p_rc_open->rc_handle;
        p_cb->stack_pt_ms = 0;

        bdcpy(rc_addr.address, p_cb->rc_addr);
        // callback to application
        if (p_rc_open->peer_features & BTA_AV_FEAT_RCTG) {
            esp_avrc_ct_cb_param_t param;
            memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
            param.conn_stat.connected = true;
            memcpy(param.conn_stat.remote_bda, rc_addr.address, sizeof(esp_bd_addr_t));
            param.conn_stat.conn_hdl = p_cb->avrc_conn_hdl;
            btc_avrc_ct_cb_to_app(ESP_AVRC_CT_CONNECTION_STATE_EVT, &param);
        }

        if (btc_avrc_tg_init_p()) {
            esp_avrc_tg_cb_param_t param;
            memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));
            param.conn_stat.connected = true;
            memcpy(param.conn_stat.remote_bda, rc_addr.address, sizeof(esp_bd_addr_t));
            param.conn_stat.conn_hdl = p_cb->avrc_conn_hdl;
            btc_avrc_tg_cb_to_app(ESP_AVRC_TG_CONNECTION_STATE_EVT, &param);
        }

        /* on locally initiated connection we will get remote features as part of connect */
        if (p_rc_open->sdp_disc_done == TRUE) {
            p_cb->rc_ct_features = p_rc_open->peer_ct_features;
            p_cb->rc_tg_features = p_rc_open->peer_tg_features;
            handle_rc_features(p_cb);
        }
    } else {
        BTC_TRACE_WARNING("%s Connect failed with error code: %d",
                        __FUNCTION__, p_rc_open->status);
        /* only clear the session the failure belongs to */
        p_cb = btc_rc_find_cb_by_handle(p_rc_open->rc_handle);
        if (p_cb == NULL) {
            p_cb = btc_rc_find_cb_by_addr(p_rc_open->peer_addr);
        }
        if (p_cb != NULL) {
            p_cb->rc_connected = FALSE;
            p_cb->stack_pt_ms = 0;
            /* Nothing is left to answer the queries recorded for this session.
             * Drop them here as the disconnect path does, otherwise their
             * deadlines fire on the next session that reuses this block. */
            btc_rc_tg_meta_pending_clear(p_cb);
        }
    }
}

/***************************************************************************
 *  Function       handle_rc_disconnect
 *
 *  - Argument:    tBTA_AV_RC_CLOSE     RC close data structure
 *
 *  - Description: RC disconnection event handler
 *
 ***************************************************************************/
static void handle_rc_disconnect (tBTA_AV_RC_CLOSE *p_rc_close)
{
    BTC_TRACE_DEBUG("%s: rc_handle: %d", __FUNCTION__, p_rc_close->rc_handle);
    btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(p_rc_close->rc_handle);

    if (p_cb == NULL) {
        /* a superseded handle of a device that reconnected, or a device that was
         * never accepted */
        BTC_TRACE_WARNING("Got disconnect for unknown rc_handle %d", p_rc_close->rc_handle);
        return;
    }

    BD_ADDR peer_bda;
    esp_avrc_conn_hdl_t avrc_conn_hdl = p_cb->avrc_conn_hdl;

    memcpy(peer_bda, p_cb->rc_addr, sizeof(BD_ADDR));

    tBTA_AV_FEAT rc_features = p_cb->rc_features;

    // clean up the state
    p_cb->rc_handle = 0;
    p_cb->rc_connected = FALSE;
#if BTC_AV_CA_INCLUDED
    bool cover_art_connected = p_cb->rc_cover_art_connected;
    p_cb->rc_cover_art_connected = FALSE;
#endif
    p_cb->rc_features = 0;
    p_cb->rc_ct_features = 0;
    p_cb->rc_tg_features = 0;
    p_cb->stack_pt_ms = 0;
    memset(p_cb->rc_addr, 0, sizeof(BD_ADDR));
    memset(p_cb->rc_ntf, 0, sizeof(p_cb->rc_ntf));
    btc_rc_tg_meta_pending_clear(p_cb);

#if BTC_AV_CA_INCLUDED
    /* report connection state */
    if (cover_art_connected) {
        /* if rc disconnect, cover art disconnect too */
        esp_avrc_ct_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
        param.cover_art_state.state = ESP_AVRC_COVER_ART_DISCONNECTED;
        param.cover_art_state.reason = BT_STATUS_FAIL;
        memcpy(param.cover_art_state.remote_bda, peer_bda, sizeof(esp_bd_addr_t));
        param.cover_art_state.conn_hdl = avrc_conn_hdl;
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_COVER_ART_STATE_EVT, &param);
    }
#endif

    if (rc_features & BTA_AV_FEAT_RCTG) {
        esp_avrc_ct_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
        param.conn_stat.connected = false;
        memcpy(param.conn_stat.remote_bda, peer_bda, sizeof(esp_bd_addr_t));
        param.conn_stat.conn_hdl = avrc_conn_hdl;
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_CONNECTION_STATE_EVT, &param);
    }

    if (btc_avrc_tg_init_p()) {
        esp_avrc_tg_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));
        param.conn_stat.connected = false;
        memcpy(param.conn_stat.remote_bda, peer_bda, sizeof(esp_bd_addr_t));
        param.conn_stat.conn_hdl = avrc_conn_hdl;
        btc_avrc_tg_cb_to_app(ESP_AVRC_TG_CONNECTION_STATE_EVT, &param);
    }
}

void btc_rc_drop_connection(void)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_arr == NULL) {
        return;
    }
#endif
    /* Same path as BTA_AV_RC_CLOSE_EVT. Do not touch CT/TG init magic.
     * Walk a snapshot of handles: disconnect clears rc_connected. */
    UINT8 handles[BTC_RC_MAX_CONN];
    int n = 0;

    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (btc_rc_cb_arr[i].rc_connected) {
            handles[n++] = btc_rc_cb_arr[i].rc_handle;
        }
    }
    for (int i = 0; i < n; i++) {
        tBTA_AV_RC_CLOSE rc_close;

        memset(&rc_close, 0, sizeof(rc_close));
        rc_close.rc_handle = handles[i];
        handle_rc_disconnect(&rc_close);
    }
}

static void handle_rc_attributes_rsp (tAVRC_MSG_VENDOR *vendor_msg, btc_rc_cb_t *p_cb)
{
    uint8_t attr_count = 0;
    int attr_index = 5;
    int attr_length = 0;
    uint32_t attr_id = 0;
    esp_avrc_ct_cb_param_t *param = NULL;

    if (!vendor_msg || !vendor_msg->p_vendor_data ||
        (vendor_msg->vendor_len < AVRC_GET_ELEMENT_ATTR_RSP_SIZE_MIN)) {
        return;
    }

    //Check if there are any attributes
    if ((attr_count = vendor_msg->p_vendor_data[AVRC_RSP_PARAM_VALUE_OFFSET]) < 1) {
        return;
    }


    param = (esp_avrc_ct_cb_param_t *)osi_calloc(attr_count * sizeof(esp_avrc_ct_cb_param_t));
    if (param == NULL) {
        BTC_TRACE_ERROR("handle_rc_attributes_rsp ENOMEM");
        return;
    }

    for (int i = 0; i < attr_count; i++) {
        if (vendor_msg->vendor_len < attr_index + 8) {
            goto error;
        }

        attr_length = (int)(((uint16_t)vendor_msg->p_vendor_data[7 + attr_index]) |
                             ((uint16_t)vendor_msg->p_vendor_data[6 + attr_index] << 8));

        if (vendor_msg->vendor_len < attr_index + attr_length + 8) {
            goto error;
        }

        //Received attribute text is not null terminated, so it's useful to know it's length
        param[i].meta_rsp.attr_length = attr_length;
        param[i].meta_rsp.attr_text = &vendor_msg->p_vendor_data[8 + attr_index];

        attr_id = ((uint32_t)vendor_msg->p_vendor_data[3 + attr_index]) |
                  ((uint32_t)vendor_msg->p_vendor_data[2 + attr_index] << 8) |
                  ((uint32_t)vendor_msg->p_vendor_data[1 + attr_index] << 16) |
                  ((uint32_t)vendor_msg->p_vendor_data[attr_index] << 24);

        if (!AVRC_IS_VALID_MEDIA_ATTRIBUTE(attr_id)) {
            BTC_TRACE_WARNING("invalid attr_id 0x%x, skip", attr_id);
            attr_index += attr_length + 8;
            continue;
        }

        //Convert to mask id
        param[i].meta_rsp.attr_id = (1 << (attr_id - 1));
        param[i].meta_rsp.conn_hdl = p_cb->avrc_conn_hdl;

        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_METADATA_RSP_EVT, &param[i]);

        attr_index += attr_length + 8;
    }

error:
    osi_free(param);
}

static void handle_rc_notification_rsp (tAVRC_MSG_VENDOR *vendor_msg, btc_rc_cb_t *p_cb)
{
    esp_avrc_ct_cb_param_t param;
    memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));

    if (!vendor_msg || !vendor_msg->p_vendor_data ||
        (vendor_msg->vendor_len < AVRC_REGISTER_NOTIFICATION_RSP_SIZE_MIN)) {
        return;
    }

    param.change_ntf.event_id = vendor_msg->p_vendor_data[AVRC_RSP_PARAM_VALUE_OFFSET];

    uint8_t *data = &vendor_msg->p_vendor_data[AVRC_RSP_PARAM_VALUE_OFFSET + 1];
    if (!btc_avrc_ct_rn_evt_supported(param.change_ntf.event_id)) {
        BTC_TRACE_WARNING("%s unsupported notification on CT, event id 0x%x", __FUNCTION__,
                          param.change_ntf.event_id);
        return;
    }


    bool notif = false;
    switch (param.change_ntf.event_id) {
    case ESP_AVRC_RN_PLAY_STATUS_CHANGE:
        if (vendor_msg->vendor_len >= AVRC_RN_PLAY_STATUS_CHANGE_EVT_SIZE) {
            BE_STREAM_TO_UINT8(param.change_ntf.event_parameter.playback, data);
            notif = true;
        }
        break;
    case ESP_AVRC_RN_TRACK_CHANGE:
        if (vendor_msg->vendor_len >= AVRC_RN_TRACK_CHANGE_EVT_SIZE) {
            memcpy(param.change_ntf.event_parameter.elm_id, data, 8);
            notif = true;
        }
        break;
    case ESP_AVRC_RN_PLAY_POS_CHANGED:
        if (vendor_msg->vendor_len >= AVRC_RN_PLAY_POS_CHANGED_EVT_SIZE) {
            BE_STREAM_TO_UINT32(param.change_ntf.event_parameter.play_pos, data);
            notif = true;
        }
        break;
    case ESP_AVRC_RN_BATTERY_STATUS_CHANGE:
        if (vendor_msg->vendor_len >= AVRC_RN_BATTERY_STATUS_CHANGE_EVT_SIZE) {
            BE_STREAM_TO_UINT8(param.change_ntf.event_parameter.batt, data);
            notif = true;
        }
        break;
    case ESP_AVRC_RN_VOLUME_CHANGE:
        if (vendor_msg->vendor_len >= AVRC_RN_VOLUME_CHANGE_EVT_SIZE) {
            BE_STREAM_TO_UINT8(param.change_ntf.event_parameter.volume, data);
            notif = true;
        }
        break;
    case ESP_AVRC_RN_APP_SETTING_CHANGE: {
        uint8_t num = 0;
        if (vendor_msg->vendor_len < AVRC_RSP_PARAM_VALUE_OFFSET + 2) {
            break;
        }
        BE_STREAM_TO_UINT8(num, data);
        /* Report the full list or nothing. A clamped count would look like a complete change. */
        if (num > ESP_AVRC_RN_APP_SETTING_MAX ||
                vendor_msg->vendor_len < (uint16_t)(AVRC_RSP_PARAM_VALUE_OFFSET + 2 + (uint16_t)num * 2)) {
            BTC_TRACE_WARNING("%s app setting notification dropped, num %u len %u", __FUNCTION__,
                              num, vendor_msg->vendor_len);
            break;
        }
        param.change_ntf.event_parameter.app_setting.num_attr = num;
        for (uint8_t i = 0; i < num; i++) {
            BE_STREAM_TO_UINT8(param.change_ntf.event_parameter.app_setting.attrs[i].attr_id, data);
            BE_STREAM_TO_UINT8(param.change_ntf.event_parameter.app_setting.attrs[i].attr_val, data);
        }
        notif = true;
        break;
    }
    // for non-parameter event response
    case ESP_AVRC_RN_TRACK_REACHED_END:
    case ESP_AVRC_RN_TRACK_REACHED_START:
        break;
    // for other unsupported event:
    case ESP_AVRC_RN_SYSTEM_STATUS_CHANGE:
    case ESP_AVRC_RN_NOW_PLAYING_CHANGE:
    case ESP_AVRC_RN_AVAILABLE_PLAYERS_CHANGE:
    case ESP_AVRC_RN_ADDRESSED_PLAYER_CHANGE:
    case ESP_AVRC_RN_UIDS_CHANGE:
    default:
        BTC_TRACE_WARNING("%s RC unhandled notification response, event id 0x%x", __FUNCTION__,
                          param.change_ntf.event_id);
        break;
    }

    if (notif) {
        param.change_ntf.conn_hdl = p_cb->avrc_conn_hdl;
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_CHANGE_NOTIFY_EVT, &param);
    }
}

static void handle_rc_get_caps_rsp (tAVRC_GET_CAPS_RSP *rsp, btc_rc_cb_t *p_cb)
{
    if (rsp->capability_id == AVRC_CAP_EVENTS_SUPPORTED) {
        esp_avrc_ct_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
        param.get_rn_caps_rsp.cap_count = rsp->count;
        for (int i = 0; i < rsp->count; ++i) {
            esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &param.get_rn_caps_rsp.evt_set,
                                               rsp->param.event_id[i]);
        }
        param.get_rn_caps_rsp.conn_hdl = p_cb->avrc_conn_hdl;
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT, &param);
    } else {
        // ignore other capability_id
        BTC_TRACE_WARNING("AVRC unhandled event, CapabilityID: 0x%x", rsp->capability_id);
        return;
    }
}

static void handle_rc_set_absolute_volume_rsp(tAVRC_SET_VOLUME_RSP *rsp, btc_rc_cb_t *p_cb)
{
    esp_avrc_ct_cb_param_t param;
    memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));

    param.set_volume_rsp.volume = rsp->volume;
    param.set_volume_rsp.conn_hdl = p_cb->avrc_conn_hdl;

    btc_avrc_ct_cb_to_app(ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT, &param);
}

static void handle_rc_get_play_status_rsp(tAVRC_GET_PLAY_STATUS_RSP *rsp, btc_rc_cb_t *p_cb)
{
    esp_avrc_ct_cb_param_t param;
    memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));

    param.play_status_rsp.song_length = rsp->song_len;
    param.play_status_rsp.song_position = rsp->song_pos;
    param.play_status_rsp.play_status = rsp->play_status;
    param.play_status_rsp.conn_hdl = p_cb->avrc_conn_hdl;

    btc_avrc_ct_cb_to_app(ESP_AVRC_CT_PLAY_STATUS_RSP_EVT, &param);
}

static BOOLEAN btc_rc_tg_is_gated_pdu(UINT8 pdu)
{
    switch (pdu) {
    case AVRC_PDU_LIST_PLAYER_APP_ATTR:
    case AVRC_PDU_LIST_PLAYER_APP_VALUES:
    case AVRC_PDU_GET_CUR_PLAYER_APP_VALUE:
    case AVRC_PDU_SET_PLAYER_APP_VALUE:
    case AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT:
    case AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT:
    case AVRC_PDU_INFORM_DISPLAY_CHARSET:
    case AVRC_PDU_GET_PLAY_STATUS:
    case AVRC_PDU_GET_ELEMENT_ATTR:
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOLEAN btc_rc_tg_cmd_enabled(UINT8 pdu)
{
    if (!btc_avrc_tg_init_p()) {
        return FALSE;
    }
    switch (pdu) {
    case AVRC_PDU_LIST_PLAYER_APP_ATTR:
    case AVRC_PDU_LIST_PLAYER_APP_VALUES:
    case AVRC_PDU_GET_CUR_PLAYER_APP_VALUE:
    case AVRC_PDU_SET_PLAYER_APP_VALUE:
    case AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT:
    case AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT:
        return s_tg_cfg.app_settings;
    case AVRC_PDU_GET_PLAY_STATUS:
    case AVRC_PDU_GET_ELEMENT_ATTR:
    case AVRC_PDU_INFORM_DISPLAY_CHARSET:
        return TRUE;
    default:
        return FALSE;
    }
}

/***************************************************************************
 *  Function       handle_rc_metamsg_cmd
 *
 *  - Argument:    tBTA_AV_VENDOR Structure containing the received
 *                          metamsg command
 *
 *  - Description: Remote control metamsg command handler (AVRCP 1.3)
 *
 ***************************************************************************/
static void handle_rc_metamsg_cmd (tBTA_AV_META_MSG *p_meta_msg)
{
    BTC_TRACE_DEBUG("%s, opcode 0x%x, len %d, code %d", __FUNCTION__, p_meta_msg->p_msg->hdr.opcode, p_meta_msg->len, p_meta_msg->code);

    if (p_meta_msg->p_msg->hdr.opcode != AVRC_OP_VENDOR) {
        BTC_TRACE_WARNING("Invalid opcode: %x", p_meta_msg->p_msg->hdr.opcode);
        return;
    }
    if (p_meta_msg->len < 3) {
        BTC_TRACE_WARNING("Invalid length.Opcode: 0x%x, len: 0x%x", p_meta_msg->p_msg->hdr.opcode,
                          p_meta_msg->len);
        return;
    }

    if (p_meta_msg->code >= AVRC_RSP_NOT_IMPL) {
#if (AVRC_ADV_CTRL_INCLUDED == TRUE)
        handle_rc_metamsg_rsp(p_meta_msg);
#else
        BTC_TRACE_WARNING("%s:Received vendor dependent rsp. code: %d len: %d. Not processing it.",
                          __FUNCTION__, p_meta_msg->code, p_meta_msg->len);
#endif
        return;
    }

#define RC_CMD_PRS_BUF_LEN  (512)
    uint8_t *buf = (uint8_t *)osi_calloc(RC_CMD_PRS_BUF_LEN);
    tAVRC_COMMAND avrc_command = {0};
    tAVRC_STS status;

    status = AVRC_ParsCommand(p_meta_msg->p_msg, &avrc_command, buf, RC_CMD_PRS_BUF_LEN);
    BTC_TRACE_DEBUG("Rcv vendor cmd: code %d, PDU 0x%x, label %d", p_meta_msg->code,
                    avrc_command.cmd.pdu, p_meta_msg->label);

    if (status != AVRC_STS_NO_ERROR) {
        if (btc_rc_tg_is_gated_pdu(avrc_command.pdu) && !btc_rc_tg_cmd_enabled(avrc_command.pdu)) {
            status = AVRC_STS_BAD_CMD;
        }
        /* return error */
        BTC_TRACE_WARNING("%s: Error in parsing vendor command. status: 0x%02x",
                          __FUNCTION__, status);
        send_reject_response(p_meta_msg->rc_handle, p_meta_msg->label, avrc_command.pdu, status);
    } else {
        btc_rc_upstreams_evt(avrc_command.cmd.pdu, &avrc_command, p_meta_msg->code, p_meta_msg->label,
                             p_meta_msg->rc_handle);
    }
    osi_free(buf);
}

/*******************************************************************************
**
** Function         btc_rc_tg_meta_cmd_begin
**
** Description      Record a metadata query that the application has to answer
**                  through one of the esp_avrc_tg_send_xxx_rsp() APIs.
**
** Returns          FALSE if nobody can answer it and it should be rejected
**
*******************************************************************************/
static BOOLEAN btc_rc_tg_meta_cmd_begin(btc_rc_cb_t *p_cb, UINT8 label, UINT8 pdu, UINT16 *out_trans_id)
{
    UINT16 trans_id;

    if (p_cb == NULL || label >= BTC_RC_NUM_LABELS || out_trans_id == NULL ||
            !btc_rc_tg_cmd_enabled(pdu) || btc_profile_cb_get(BTC_PID_AVRC_TG) == NULL) {
        return FALSE;
    }
    if (p_cb->rc_pending_trans_id[label] != 0) {
        BTC_TRACE_WARNING("%s: label %d reused before pdu 0x%x (trans_id 0x%04x) was answered",
                          __FUNCTION__, label, p_cb->rc_pending_pdu[label],
                          p_cb->rc_pending_trans_id[label]);
    }
    trans_id = btc_rc_tg_next_trans_id(label);
    p_cb->rc_pending_trans_id[label] = trans_id;
    p_cb->rc_pending_pdu[label] = pdu;
    p_cb->rc_pending_deadline[label] = osi_time_get_os_boottime_ms() + BTC_RC_META_RSP_TIMEOUT_MS;
    if (p_cb->rc_pending_deadline[label] == 0) {
        p_cb->rc_pending_deadline[label] = 1;
    }
    btc_rc_tg_meta_arm(p_cb);
    *out_trans_id = trans_id;
    return TRUE;
}

static void btc_rc_tg_meta_cmd_to_app(btc_rc_cb_t *p_cb, tAVRC_COMMAND *pavrc_cmd, UINT16 trans_id)
{
    esp_avrc_tg_cb_param_t param;
    esp_avrc_tg_cb_event_t event;
    memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));

    switch (pavrc_cmd->pdu) {
    case AVRC_PDU_LIST_PLAYER_APP_ATTR:
        event = ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT;
        param.list_app_attr.trans_id = trans_id;
        param.list_app_attr.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    case AVRC_PDU_LIST_PLAYER_APP_VALUES:
        event = ESP_AVRC_TG_LIST_PLAYER_APP_VALUES_EVT;
        param.list_app_values.trans_id = trans_id;
        param.list_app_values.attr_id = pavrc_cmd->list_app_values.attr_id;
        param.list_app_values.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    case AVRC_PDU_GET_CUR_PLAYER_APP_VALUE:
        event = ESP_AVRC_TG_GET_CUR_PLAYER_APP_VALUE_EVT;
        param.get_cur_app_value.trans_id = trans_id;
        param.get_cur_app_value.num_attr = pavrc_cmd->get_cur_app_val.num_attr;
        memcpy(param.get_cur_app_value.attr_ids, pavrc_cmd->get_cur_app_val.attrs,
               pavrc_cmd->get_cur_app_val.num_attr);
        param.get_cur_app_value.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    case AVRC_PDU_SET_PLAYER_APP_VALUE:
        event = ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT;
        param.set_app_value.trans_id = trans_id;
        param.set_app_value.num_val = pavrc_cmd->set_app_val.num_val;
        param.set_app_value.p_vals = (esp_avrc_set_app_value_param_t *)pavrc_cmd->set_app_val.p_vals;
        param.set_app_value.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    case AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT:
        event = ESP_AVRC_TG_GET_PLAYER_APP_ATTR_TEXT_EVT;
        param.get_app_attr_text.trans_id = trans_id;
        param.get_app_attr_text.num_attr = pavrc_cmd->get_app_attr_txt.num_attr;
        memcpy(param.get_app_attr_text.attr_ids, pavrc_cmd->get_app_attr_txt.attrs,
               pavrc_cmd->get_app_attr_txt.num_attr);
        param.get_app_attr_text.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    case AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT:
        event = ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT;
        param.get_app_value_text.trans_id = trans_id;
        param.get_app_value_text.attr_id = pavrc_cmd->get_app_val_txt.attr_id;
        param.get_app_value_text.num_val = pavrc_cmd->get_app_val_txt.num_val;
        memcpy(param.get_app_value_text.val_ids, pavrc_cmd->get_app_val_txt.vals,
               pavrc_cmd->get_app_val_txt.num_val);
        param.get_app_value_text.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    case AVRC_PDU_GET_PLAY_STATUS:
        event = ESP_AVRC_TG_GET_PLAY_STATUS_EVT;
        param.get_play_status.trans_id = trans_id;
        param.get_play_status.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    case AVRC_PDU_GET_ELEMENT_ATTR:
        event = ESP_AVRC_TG_GET_ELEM_ATTR_EVT;
        param.get_elem_attr.trans_id = trans_id;
        param.get_elem_attr.num_attr = pavrc_cmd->get_elem_attrs.num_attr;
        memcpy(param.get_elem_attr.attr_ids, pavrc_cmd->get_elem_attrs.attrs,
               pavrc_cmd->get_elem_attrs.num_attr * sizeof(uint32_t));
        param.get_elem_attr.conn_hdl = p_cb->avrc_conn_hdl;
        break;
    default:
        return;
    }
    btc_avrc_tg_cb_to_app(event, &param);
}

/*******************************************************************************
**
** Function         btc_rc_upstreams_evt
**
** Description      Executes AVRC UPSTREAMS events in btc context.
**
** Returns          void
**
*******************************************************************************/
static void btc_rc_upstreams_evt(UINT16 event, tAVRC_COMMAND *pavrc_cmd, UINT8 ctype, UINT8 label,
                                 UINT8 rc_handle)
{
    btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(rc_handle);

    BTC_TRACE_EVENT("%s pdu: 0x%x handle: 0x%x ctype:%x label:%x", __FUNCTION__,
                    pavrc_cmd->pdu, rc_handle, ctype, label);

    switch (event) {
    case AVRC_PDU_SET_ABSOLUTE_VOLUME: {
        // set up response
        tAVRC_RESPONSE avrc_rsp;
        BTC_TRACE_EVENT("%s() AVRC_PDU_SET_ABSOLUTE_VOLUME", __FUNCTION__);
        memset(&(avrc_rsp.volume), 0, sizeof(tAVRC_RSP));
        avrc_rsp.volume.opcode = opcode_from_pdu(AVRC_PDU_SET_ABSOLUTE_VOLUME);
        avrc_rsp.volume.pdu = AVRC_PDU_SET_ABSOLUTE_VOLUME;
        avrc_rsp.volume.status = AVRC_STS_NO_ERROR;
        avrc_rsp.volume.volume = pavrc_cmd->volume.volume;
        send_metamsg_rsp(rc_handle, label, ctype, &avrc_rsp);

        // set up callback
        esp_avrc_tg_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));
        param.set_abs_vol.volume = pavrc_cmd->volume.volume;
        if (p_cb != NULL) {
            param.set_abs_vol.conn_hdl = p_cb->avrc_conn_hdl;
        }
        btc_avrc_tg_cb_to_app(ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT, &param);
    }
    break;
    case AVRC_PDU_INFORM_DISPLAY_CHARSET: {
        if (!btc_rc_tg_cmd_enabled(AVRC_PDU_INFORM_DISPLAY_CHARSET)) {
            send_reject_response(rc_handle, label, pavrc_cmd->pdu, AVRC_STS_BAD_CMD);
            break;
        }
        tAVRC_RESPONSE avrc_rsp;
        memset(&avrc_rsp, 0, sizeof(tAVRC_RESPONSE));
        avrc_rsp.inform_charset.opcode = opcode_from_pdu(AVRC_PDU_INFORM_DISPLAY_CHARSET);
        avrc_rsp.inform_charset.pdu = AVRC_PDU_INFORM_DISPLAY_CHARSET;
        avrc_rsp.inform_charset.status = AVRC_STS_NO_ERROR;
        send_metamsg_rsp(rc_handle, label, ctype, &avrc_rsp);

        esp_avrc_tg_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));
        param.inform_charset.num_charset = pavrc_cmd->inform_charset.num_id;
        memcpy(param.inform_charset.charsets, pavrc_cmd->inform_charset.charsets,
               pavrc_cmd->inform_charset.num_id * sizeof(uint16_t));
        if (p_cb != NULL) {
            param.inform_charset.conn_hdl = p_cb->avrc_conn_hdl;
        }
        btc_avrc_tg_cb_to_app(ESP_AVRC_TG_INFORM_DISPLAY_CHARSET_EVT, &param);
    }
    break;
    case AVRC_PDU_LIST_PLAYER_APP_ATTR:
    case AVRC_PDU_LIST_PLAYER_APP_VALUES:
    case AVRC_PDU_GET_CUR_PLAYER_APP_VALUE:
    case AVRC_PDU_SET_PLAYER_APP_VALUE:
    case AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT:
    case AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT:
    case AVRC_PDU_GET_PLAY_STATUS:
    case AVRC_PDU_GET_ELEMENT_ATTR: {
        UINT16 trans_id;
        if (!btc_rc_tg_meta_cmd_begin(p_cb, label, pavrc_cmd->pdu, &trans_id)) {
            send_reject_response(rc_handle, label, pavrc_cmd->pdu, AVRC_STS_BAD_CMD);
            break;
        }
        btc_rc_tg_meta_cmd_to_app(p_cb, pavrc_cmd, trans_id);
    }
    break;
    case AVRC_PDU_REGISTER_NOTIFICATION: {
        UINT8 event_id = pavrc_cmd->reg_notif.event_id;
        if (event_id == 0 || event_id > MAX_RC_NOTIFICATIONS) {
            BTC_TRACE_WARNING("Invalid event_id: 0x%x", event_id);
            break;
        }

        if (p_cb == NULL) {
            BTC_TRACE_WARNING("Notification registration on unknown rc_handle %d", rc_handle);
            send_reject_response(rc_handle, label, pavrc_cmd->pdu, AVRC_STS_BAD_CMD);
            break;
        }
        p_cb->rc_ntf[event_id - 1].registered = TRUE;
        p_cb->rc_ntf[event_id - 1].label = label;
        BTC_TRACE_EVENT("%s: New registered notification: event_id:0x%x, label:0x%x",
                        __FUNCTION__, event_id, label);

        // set up callback
        esp_avrc_tg_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));
        param.reg_ntf.event_id = pavrc_cmd->reg_notif.event_id;
        param.reg_ntf.event_parameter = pavrc_cmd->reg_notif.param;
        param.reg_ntf.conn_hdl = p_cb->avrc_conn_hdl;
        btc_avrc_tg_cb_to_app(ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT, &param);
    }
    break;
    default: {
        send_reject_response (rc_handle, label, pavrc_cmd->pdu,
                              (pavrc_cmd->pdu == AVRC_PDU_SEARCH) ? AVRC_STS_SEARCH_NOT_SUP : AVRC_STS_BAD_CMD);
    }
    break;
    }
    return;
}

/***************************************************************************
 *  Function       handle_rc_metamsg_rsp
 *
 *  - Argument:    tBTA_AV_META_MSG metadata command response
 *
 *  - Description: Vendor metadata response handler
 *
 ***************************************************************************/
static void btc_rc_fill_peer(esp_avrc_conn_hdl_t *conn_hdl, const uint8_t *addr)
{
    btc_rc_cb_t *p_cb = (addr != NULL) ? btc_rc_find_cb_by_addr(addr) : NULL;

    if (conn_hdl != NULL) {
        *conn_hdl = (p_cb != NULL) ? p_cb->avrc_conn_hdl : ESP_AVRC_INVALID_CONN_HDL;
    }
}

static uint8_t btc_avrc_ct_pas_fail_status(uint8_t rsp_code, const uint8_t *param, uint16_t param_len)
{
    if (rsp_code == AVRC_RSP_REJ && param_len >= 1 && param[0] != 0) {
        return param[0];
    }
    return 0xFF;
}

static uint8_t btc_avrc_ct_utf8_char_len(const uint8_t *text, uint8_t text_len, uint8_t offset)
{
    uint8_t first = text[offset];
    uint8_t char_len = 1;

    if (first < 0x80) {
        return char_len;
    }
    if ((first & 0xE0) == 0xC0) {
        char_len = 2;
    } else if ((first & 0xF0) == 0xE0) {
        char_len = 3;
    } else if ((first & 0xF8) == 0xF0) {
        char_len = 4;
    } else {
        return 1;
    }
    if ((uint16_t)offset + char_len > text_len) {
        return 1;
    }
    for (uint8_t i = 1; i < char_len; i++) {
        if ((text[offset + i] & 0xC0) != 0x80) {
            return 1;
        }
    }
    return char_len;
}

static void btc_avrc_ct_copy_text(esp_avrc_app_setting_text_rsp_t *text_rsp,
                                  uint16_t charset, const uint8_t *text, uint8_t text_len)
{
    uint8_t copy_len = text_len;

    text_rsp->charset = charset;
    if (copy_len > sizeof(text_rsp->text) - 1) {
        copy_len = sizeof(text_rsp->text) - 1;
        if (charset == ESP_AVRC_CHARSET_UTF8) {
            copy_len = 0;
            while (copy_len < text_len) {
                uint8_t char_len = btc_avrc_ct_utf8_char_len(text, text_len, copy_len);
                if ((uint16_t)copy_len + char_len > sizeof(text_rsp->text) - 1) {
                    break;
                }
                copy_len += char_len;
            }
        }
        text_rsp->truncated = true;
    }
    if (text != NULL && copy_len > 0) {
        memcpy(text_rsp->text, text, copy_len);
    }
    text_rsp->text_len = copy_len;
}

static void btc_avrc_ct_pas_text_rsp(esp_avrc_ct_cb_event_t event, uint8_t status, uint8_t tl,
                                     const BD_ADDR peer_addr)
{
    esp_avrc_ct_cb_param_t param = {0};
    struct avrc_ct_app_text_rsp_param *text_rsp;

    text_rsp = (event == ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT) ? &param.app_value_text_rsp : &param.app_attr_text_rsp;
    text_rsp->tl = tl;
    text_rsp->status = status;
    btc_rc_fill_peer(&text_rsp->conn_hdl, peer_addr);
    btc_avrc_ct_cb_to_app(event, &param);
}

/* One callback for a query that will not yield a usable list. status is non-zero. */
static void btc_avrc_ct_pas_query_fail(uint8_t pdu, uint8_t status, uint8_t tl, const BD_ADDR peer_addr)
{
    esp_avrc_ct_cb_param_t cb_param;

    if (pdu == AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT || pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT) {
        btc_avrc_ct_pas_text_rsp((pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT) ?
                                 ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT : ESP_AVRC_CT_GET_APP_ATTR_TEXT_RSP_EVT,
                                 status, tl, peer_addr);
        return;
    }

    memset(&cb_param, 0, sizeof(cb_param));
    if (pdu == AVRC_PDU_GET_CUR_PLAYER_APP_VALUE) {
        cb_param.cur_app_value_rsp.tl = tl;
        cb_param.cur_app_value_rsp.status = status;
        btc_rc_fill_peer(&cb_param.cur_app_value_rsp.conn_hdl, peer_addr);
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_GET_CUR_APP_VALUE_RSP_EVT, &cb_param);
    } else if (pdu == AVRC_PDU_LIST_PLAYER_APP_VALUES) {
        cb_param.list_app_values_rsp.tl = tl;
        cb_param.list_app_values_rsp.status = status;
        btc_rc_fill_peer(&cb_param.list_app_values_rsp.conn_hdl, peer_addr);
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_LIST_APP_VALUES_RSP_EVT, &cb_param);
    } else {
        cb_param.list_app_attr_rsp.tl = tl;
        cb_param.list_app_attr_rsp.status = status;
        btc_rc_fill_peer(&cb_param.list_app_attr_rsp.conn_hdl, peer_addr);
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT, &cb_param);
    }
}

static void handle_rc_pas_rsp(uint8_t pdu, uint8_t rsp_code, uint8_t tl,
                              tAVRC_MSG_VENDOR *vendor_msg, const BD_ADDR peer_addr)
{
    esp_avrc_ct_cb_param_t cb_param;
    const uint8_t *param = NULL;
    uint16_t param_len = 0;
    bool accepted = (rsp_code == AVRC_RSP_IMPL_STBL || rsp_code == AVRC_RSP_ACCEPT);

    memset(&cb_param, 0, sizeof(cb_param));
    if (vendor_msg->vendor_len >= AVRC_RSP_PARAM_VALUE_OFFSET) {
        param = &vendor_msg->p_vendor_data[AVRC_RSP_PARAM_VALUE_OFFSET];
        param_len = vendor_msg->vendor_len - AVRC_RSP_PARAM_VALUE_OFFSET;
    }

    if (pdu == AVRC_PDU_INFORM_DISPLAY_CHARSET || pdu == AVRC_PDU_SET_PLAYER_APP_VALUE) {
        cb_param.ps_cmd_rsp.tl = tl;
        cb_param.ps_cmd_rsp.status = accepted ? 0 : btc_avrc_ct_pas_fail_status(rsp_code, param, param_len);
        btc_rc_fill_peer(&cb_param.ps_cmd_rsp.conn_hdl, peer_addr);
        btc_avrc_ct_cb_to_app((pdu == AVRC_PDU_INFORM_DISPLAY_CHARSET) ?
                              ESP_AVRC_CT_INFORM_CHARSET_RSP_EVT : ESP_AVRC_CT_SET_PLAYER_APP_VALUE_RSP_EVT,
                              &cb_param);
        return;
    }

    if (!accepted) {
        btc_avrc_ct_pas_query_fail(pdu, btc_avrc_ct_pas_fail_status(rsp_code, param, param_len), tl, peer_addr);
        return;
    }

    if (param == NULL || param_len < 1) {
        btc_avrc_ct_pas_query_fail(pdu, 0xFF, tl, peer_addr);
        return;
    }

    if (pdu == AVRC_PDU_LIST_PLAYER_APP_ATTR || pdu == AVRC_PDU_LIST_PLAYER_APP_VALUES) {
        struct avrc_ct_ps_id_list_rsp_param *list = (pdu == AVRC_PDU_LIST_PLAYER_APP_VALUES) ?
                                                    &cb_param.list_app_values_rsp : &cb_param.list_app_attr_rsp;
        uint8_t num = param[0];
        esp_avrc_ct_cb_event_t event = (pdu == AVRC_PDU_LIST_PLAYER_APP_VALUES) ?
                                       ESP_AVRC_CT_LIST_APP_VALUES_RSP_EVT : ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT;
        if (num > ESP_AVRC_PS_MAX_NUM || param_len < (uint16_t)(1 + num)) {
            btc_avrc_ct_pas_query_fail(pdu, 0xFF, tl, peer_addr);
            return;
        }
        list->tl = tl;
        list->num = num;
        memcpy(list->ids, param + 1, num);
        btc_rc_fill_peer(&list->conn_hdl, peer_addr);
        btc_avrc_ct_cb_to_app(event, &cb_param);
        return;
    }

    if (pdu == AVRC_PDU_GET_CUR_PLAYER_APP_VALUE) {
        uint8_t num = param[0];
        if (num > ESP_AVRC_PS_MAX_NUM || param_len < (uint16_t)(1 + (uint16_t)num * 2)) {
            btc_avrc_ct_pas_query_fail(pdu, 0xFF, tl, peer_addr);
            return;
        }
        cb_param.cur_app_value_rsp.tl = tl;
        cb_param.cur_app_value_rsp.num = num;
        for (uint8_t i = 0; i < num; i++) {
            cb_param.cur_app_value_rsp.vals[i].attr_id = param[1 + i * 2];
            cb_param.cur_app_value_rsp.vals[i].attr_val = param[2 + i * 2];
        }
        btc_rc_fill_peer(&cb_param.cur_app_value_rsp.conn_hdl, peer_addr);
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_GET_CUR_APP_VALUE_RSP_EVT, &cb_param);
        return;
    }

    if (pdu == AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT || pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT) {
        uint8_t num = param[0];
        uint16_t offset = 1;
        esp_avrc_ct_cb_event_t event = (pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT) ?
                                       ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT : ESP_AVRC_CT_GET_APP_ATTR_TEXT_RSP_EVT;
        struct avrc_ct_app_text_rsp_param *text_rsp = (pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT) ?
                                                       &cb_param.app_value_text_rsp : &cb_param.app_attr_text_rsp;
        /* AVRCP 1.6.3 Table 6.19 / 6.21: the entry count is 1-255. */
        if (num == 0 || num > ESP_AVRC_PS_MAX_NUM) {
            btc_avrc_ct_pas_query_fail(pdu, 0xFF, tl, peer_addr);
            return;
        }
        for (uint8_t i = 0; i < num; i++) {
            uint8_t text_len;
            if (param_len < offset || (uint16_t)(param_len - offset) < 4) {
                btc_avrc_ct_pas_query_fail(pdu, 0xFF, tl, peer_addr);
                return;
            }
            text_len = param[offset + 3];
            if ((uint16_t)(param_len - offset) < (uint16_t)(4 + text_len)) {
                btc_avrc_ct_pas_query_fail(pdu, 0xFF, tl, peer_addr);
                return;
            }
            offset = (uint16_t)(offset + 4 + text_len);
        }
        esp_avrc_app_setting_text_rsp_t *texts = osi_calloc(num * sizeof(*texts));
        if (texts == NULL) {
            btc_avrc_ct_pas_query_fail(pdu, 0xFF, tl, peer_addr);
            return;
        }
        text_rsp->tl = tl;
        text_rsp->num = num;
        text_rsp->texts = texts;
        offset = 1;
        for (uint8_t i = 0; i < num; i++) {
            uint16_t charset = ((uint16_t)param[offset + 1] << 8) | param[offset + 2];
            uint8_t text_len = param[offset + 3];
            texts[i].id = param[offset];
            btc_avrc_ct_copy_text(&texts[i], charset, param + offset + 4, text_len);
            offset = (uint16_t)(offset + 4 + text_len);
        }
        btc_rc_fill_peer(&text_rsp->conn_hdl, peer_addr);
        btc_avrc_ct_cb_to_app(event, &cb_param);
        osi_free(texts);
    }
}

static void handle_rc_metamsg_rsp (tBTA_AV_META_MSG *p_meta_msg)
{
    tAVRC_RESPONSE avrc_response = {0};
    tAVRC_STS status;
    tAVRC_MSG_VENDOR *vendor_msg;

    if (p_meta_msg == NULL || p_meta_msg->p_msg == NULL) {
        BTC_TRACE_WARNING("handle_rc_metamsg_rsp: EINVAL p_meta_msg");
        return;
    }

    vendor_msg = &p_meta_msg->p_msg->vendor;
    if (vendor_msg->p_vendor_data == NULL ||
        vendor_msg->vendor_len <= AVRC_RSP_OPCODE_OFFSET) {
        BTC_TRACE_WARNING("handle_rc_metamsg_rsp: EINVAL vendor_data (%u)", vendor_msg->vendor_len);
        return;
    }

    btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(p_meta_msg->rc_handle);
    if (p_cb == NULL) {
        BTC_TRACE_WARNING("handle_rc_metamsg_rsp: unknown rc_handle %d", p_meta_msg->rc_handle);
        return;
    }

    BTC_TRACE_DEBUG("%s: opcode %d, pdu 0x%x, code %d", __FUNCTION__, p_meta_msg->p_msg->hdr.opcode, vendor_msg->p_vendor_data[AVRC_RSP_OPCODE_OFFSET],
                    p_meta_msg->code);
    if ( p_meta_msg->p_msg->hdr.opcode != AVRC_OP_VENDOR) {
        return;
    }
    if (p_meta_msg->code != AVRC_RSP_CHANGED &&
            p_meta_msg->code != AVRC_RSP_INTERIM &&
            p_meta_msg->code != AVRC_RSP_ACCEPT &&
            p_meta_msg->code != AVRC_RSP_REJ &&
            p_meta_msg->code != AVRC_RSP_NOT_IMPL &&
            p_meta_msg->code != AVRC_RSP_IMPL_STBL) {
        return;
    }

    // handle GET_ELEMENT_ATTR response
    if (p_meta_msg->code == AVRC_RSP_IMPL_STBL &&
            vendor_msg->p_vendor_data[AVRC_RSP_OPCODE_OFFSET] == AVRC_PDU_GET_ELEMENT_ATTR) {
        handle_rc_attributes_rsp(vendor_msg, p_cb);
        return;
    }

    {
        uint8_t pas_pdu = vendor_msg->p_vendor_data[AVRC_RSP_OPCODE_OFFSET];
        if (pas_pdu == AVRC_PDU_LIST_PLAYER_APP_ATTR ||
                pas_pdu == AVRC_PDU_LIST_PLAYER_APP_VALUES ||
                pas_pdu == AVRC_PDU_GET_CUR_PLAYER_APP_VALUE ||
                pas_pdu == AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT ||
                pas_pdu == AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT ||
                pas_pdu == AVRC_PDU_INFORM_DISPLAY_CHARSET ||
                pas_pdu == AVRC_PDU_SET_PLAYER_APP_VALUE) {
            handle_rc_pas_rsp(pas_pdu, p_meta_msg->code, p_meta_msg->label, vendor_msg, p_cb->rc_addr);
            return;
        }
    }

    status = AVRC_ParsResponse(p_meta_msg->p_msg, &avrc_response);
    if (status != AVRC_STS_NO_ERROR) {
        BTC_TRACE_WARNING("%s: code %d error 0x%x", __FUNCTION__, p_meta_msg->code, status);
        return;
    }

    tAVRC_MSG *avrc_msg = p_meta_msg->p_msg;
    vendor_msg = &avrc_msg->vendor;
    switch (avrc_response.rsp.pdu) {
    case AVRC_PDU_REGISTER_NOTIFICATION:
        if (vendor_msg->hdr.ctype == AVRC_RSP_CHANGED) {
            handle_rc_notification_rsp(vendor_msg, p_cb);
        } else if (vendor_msg->hdr.ctype == AVRC_RSP_INTERIM) {
            // ignore this response
        }
        break;
    case AVRC_PDU_GET_ELEMENT_ATTR:
        // todo: handle this PDU here
        break;
    case AVRC_PDU_GET_CAPABILITIES:
        if (vendor_msg->hdr.ctype == AVRC_RSP_IMPL_STBL) {
            handle_rc_get_caps_rsp(&avrc_response.get_caps, p_cb);
        }
        break;
    case AVRC_PDU_SET_ABSOLUTE_VOLUME:
        if (vendor_msg->hdr.ctype == AVRC_RSP_ACCEPT) {
            handle_rc_set_absolute_volume_rsp(&avrc_response.volume, p_cb);
        }
        break;
    case AVRC_PDU_GET_PLAY_STATUS:
        handle_rc_get_play_status_rsp(&avrc_response.get_play_status, p_cb);
        break;
    default:
        BTC_TRACE_WARNING("%s: unhandled meta rsp: pdu 0x%x", __FUNCTION__, avrc_response.rsp.pdu);
    }
}

/***************************************************************************
 *  Function       handle_rc_passthrough_rsp
 *
 *  - Argument:    tBTA_AV_REMOTE_RSP passthrough command response
 *
 *  - Description: Remote control passthrough response handler
 *
 ***************************************************************************/
static void handle_rc_passthrough_rsp ( tBTA_AV_REMOTE_RSP *p_remote_rsp)
{
#if (AVRC_CTLR_INCLUDED == TRUE)
    const char *status;
    btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(p_remote_rsp->rc_handle);

    if (p_cb == NULL) {
        BTC_TRACE_WARNING("passthrough rsp on unknown rc_handle %d",
                          p_remote_rsp->rc_handle);
        return;
    }

    if (p_remote_rsp->label == ESP_AVRC_PLAY_RELEASED_LABEL &&
            (p_remote_rsp->rc_id == BTA_AV_RC_PLAY || p_remote_rsp->rc_id == BTA_AV_RC_PAUSE)) {
        p_cb->stack_pt_ms = 0;
    }
    if (p_cb->rc_features & BTA_AV_FEAT_RCTG) {
        int key_state;
        if (p_remote_rsp->key_state == AVRC_STATE_RELEASE) {
            status = "released";
            key_state = 1;
        } else {
            status = "pressed";
            key_state = 0;
        }

        BTC_TRACE_DEBUG("%s: rc_id=%d status=%s", __FUNCTION__, p_remote_rsp->rc_id, status);

        do {
            esp_avrc_ct_cb_param_t param;
            memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
            param.psth_rsp.tl = p_remote_rsp->label;
            param.psth_rsp.key_code = p_remote_rsp->rc_id;
            param.psth_rsp.key_state = key_state;
            param.psth_rsp.rsp_code = p_remote_rsp->rsp_code;
            param.psth_rsp.conn_hdl = p_cb->avrc_conn_hdl;
            btc_avrc_ct_cb_to_app(ESP_AVRC_CT_PASSTHROUGH_RSP_EVT, &param);
        } while (0);
    } else {
        BTC_TRACE_ERROR("%s DUT does not support AVRCP controller role", __FUNCTION__);
    }

    UNUSED(status);
#else
    BTC_TRACE_ERROR("%s AVRCP controller role is not enabled", __FUNCTION__);
#endif
}

/***************************************************************************
 *  Function       handle_rc_passthrough_cmd
 *
 *  - Argument:    tBTA_AV_RC rc_id   remote control command ID
 *                 tBTA_AV_STATE key_state status of key press
 *
 *  - Description: Remote control command handler
 *
 ***************************************************************************/
void handle_rc_passthrough_cmd ( tBTA_AV_REMOTE_CMD *p_remote_cmd)
{
    esp_avrc_tg_cb_param_t param;
    btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(p_remote_cmd->rc_handle);

    if (p_cb == NULL) {
        BTC_TRACE_WARNING("passthrough cmd on unknown rc_handle %d",
                          p_remote_cmd->rc_handle);
        return;
    }
    memset(&param, 0, sizeof(esp_avrc_tg_cb_param_t));
    param.psth_cmd.key_code = p_remote_cmd->rc_id;
    param.psth_cmd.key_state = p_remote_cmd->key_state;
    param.psth_cmd.conn_hdl = p_cb->avrc_conn_hdl;
    btc_avrc_tg_cb_to_app(ESP_AVRC_TG_PASSTHROUGH_CMD_EVT, &param);
}

/***************************************************************************
 **
 ** Function       btc_rc_handler
 **
 ** Description    RC event handler
 **
 ***************************************************************************/
void btc_rc_handler(tBTA_AV_EVT event, tBTA_AV *p_data)
{
    BTC_TRACE_DEBUG ("%s event:%s", __FUNCTION__, dump_rc_event(event));
    switch (event) {
    case BTA_AV_RC_OPEN_EVT: {
        BTC_TRACE_DEBUG("RC open, peer_features:%x", p_data->rc_open.peer_features);
        handle_rc_connect( &(p_data->rc_open) );
    } break;

    case BTA_AV_RC_CLOSE_EVT: {
        handle_rc_disconnect( &(p_data->rc_close) );
    } break;

#if (AVRC_CTLR_INCLUDED == TRUE)
    case BTA_AV_REMOTE_RSP_EVT: {
        BTC_TRACE_DEBUG("RSP: rc_id:0x%x key_state:%d", p_data->remote_rsp.rc_id,
                        p_data->remote_rsp.key_state);
        handle_rc_passthrough_rsp( (&p_data->remote_rsp) );
    }
    break;
#endif
    case BTA_AV_RC_FEAT_EVT: {
        BTC_TRACE_DEBUG("Peer_features:%x", p_data->rc_feat.peer_features);
        btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(p_data->rc_feat.rc_handle);
        if (p_cb == NULL) {
            BTC_TRACE_WARNING("Got features for unknown rc_handle %d", p_data->rc_feat.rc_handle);
            break;
        }
        // report connection state if connection state wasn't reported on BTA_AV_RC_OPEN_EVT
        if ((p_data->rc_feat.peer_features & BTA_AV_FEAT_RCTG) &&
            !(p_cb->rc_features & BTA_AV_FEAT_RCTG)) {
            esp_avrc_ct_cb_param_t param;
            memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
            param.conn_stat.connected = true;
            memcpy(param.conn_stat.remote_bda, p_cb->rc_addr, sizeof(esp_bd_addr_t));
            param.conn_stat.conn_hdl = p_cb->avrc_conn_hdl;
            btc_avrc_ct_cb_to_app(ESP_AVRC_CT_CONNECTION_STATE_EVT, &param);
        }
        /**
         * @note ESP_AVRC_TG_CONNECTION_STATE_EVT has been reported on rc connect/disconnect event,
         * it doesn't rely on the SDP results.
         */
        p_cb->rc_features = p_data->rc_feat.peer_features;
        p_cb->rc_ct_features = p_data->rc_feat.peer_ct_features;
        p_cb->rc_tg_features = p_data->rc_feat.peer_tg_features;
        handle_rc_features(p_cb);
    }
    break;

    case BTA_AV_META_MSG_EVT: {
        handle_rc_metamsg_cmd(&(p_data->meta_msg));
    }
    break;
    case BTA_AV_REMOTE_CMD_EVT: {
        BTC_TRACE_DEBUG("rc_id:0x%x key_state:%d", p_data->remote_cmd.rc_id,
                        p_data->remote_cmd.key_state);
        handle_rc_passthrough_cmd(&p_data->remote_cmd);
    }
    break;
#if BTC_AV_CA_INCLUDED
    case BTA_AV_CA_STATUS_EVT: {
        btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(p_data->ca_status.rc_handle);
        if (p_cb == NULL) {
            BTC_TRACE_WARNING("CA status on unknown rc_handle %d", p_data->ca_status.rc_handle);
            break;
        }
        p_cb->rc_cover_art_connected = p_data->ca_status.connected;
        esp_avrc_ct_cb_param_t param;
        memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
        if (p_data->ca_status.connected) {
            param.cover_art_state.state = ESP_AVRC_COVER_ART_CONNECTED;
        }
        else {
            param.cover_art_state.state = ESP_AVRC_COVER_ART_DISCONNECTED;
        }
        param.cover_art_state.reason = p_data->ca_status.reason;
        memcpy(param.cover_art_state.remote_bda, p_cb->rc_addr, sizeof(esp_bd_addr_t));
        param.cover_art_state.conn_hdl = p_cb->avrc_conn_hdl;
        btc_avrc_ct_cb_to_app(ESP_AVRC_CT_COVER_ART_STATE_EVT, &param);
    }
    break;
    case BTA_AV_CA_DATA_EVT: {
        btc_rc_cb_t *p_cb = btc_rc_find_cb_by_handle(p_data->ca_data.rc_handle);
        if (p_cb == NULL) {
            BTC_TRACE_WARNING("CA data on unknown rc_handle %d", p_data->ca_data.rc_handle);
        } else {
            esp_avrc_ct_cb_param_t param;
            memset(&param, 0, sizeof(esp_avrc_ct_cb_param_t));
            param.cover_art_data.status = p_data->ca_data.status;
            param.cover_art_data.final = p_data->ca_data.final;
            param.cover_art_data.data_len = p_data->ca_data.data_len;
            param.cover_art_data.p_data = p_data->ca_data.p_data;
            memcpy(param.cover_art_data.remote_bda, p_cb->rc_addr, sizeof(esp_bd_addr_t));
            param.cover_art_data.conn_hdl = p_cb->avrc_conn_hdl;
            btc_avrc_ct_cb_to_app(ESP_AVRC_CT_COVER_ART_DATA_EVT, &param);
        }
        /* free the data packet now */
        if (p_data->ca_data.p_hdr != NULL) {
            osi_free(p_data->ca_data.p_hdr);
        }
    }
    break;
#endif /* BTC_AV_CA_INCLUDED */
    default:
        BTC_TRACE_DEBUG("Unhandled RC event : 0x%x", event);
    }
}

/***************************************************************************
 **
 ** Function       btc_rc_get_connected_peer
 **
 ** Description    Fetches the connected headset's BD_ADDR if any
 **
 ***************************************************************************/
BOOLEAN btc_rc_get_connected_peer(BD_ADDR peer_addr)
{
#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_ptr == NULL) {
        return FALSE;
    }
#endif
    for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
        if (btc_rc_cb_arr[i].rc_connected) {
            bdcpy(peer_addr, btc_rc_cb_arr[i].rc_addr);
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 **
 ** Function       btc_rc_get_peer_by_handle
 **
 ** Description    Fetches the peer an AVRCP handle belongs to
 **
 ***************************************************************************/
BOOLEAN btc_rc_get_peer_by_handle(UINT8 rc_handle, BD_ADDR peer_addr)
{
    btc_rc_cb_t *p_cb;

#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_ptr == NULL) {
        return FALSE;
    }
#endif
    if ((p_cb = btc_rc_find_cb_by_handle(rc_handle)) == NULL) {
        return FALSE;
    }
    bdcpy(peer_addr, p_cb->rc_addr);
    return TRUE;
}

#if (AVRC_CTLR_INCLUDED == TRUE)
/* How long a stack Play/Pause pair may stay outstanding without a release
 * response. The next send after this treats the pair as lost and may proceed. */
#define BTC_RC_STACK_PT_TIMEOUT_MS      1000

static BOOLEAN btc_rc_stack_pt_busy(btc_rc_cb_t *p_cb)
{
    UINT32 now;
    UINT32 elapsed;

    if (p_cb->stack_pt_ms == 0) {
        return FALSE;
    }
    now = osi_time_get_os_boottime_ms();
    elapsed = now - p_cb->stack_pt_ms;
    if (elapsed >= BTC_RC_STACK_PT_TIMEOUT_MS) {
        p_cb->stack_pt_ms = 0;
        return FALSE;
    }
    return TRUE;
}

static void btc_rc_stack_pt_mark(btc_rc_cb_t *p_cb)
{
    p_cb->stack_pt_ms = osi_time_get_os_boottime_ms();
    if (p_cb->stack_pt_ms == 0) {
        p_cb->stack_pt_ms = 1;
    }
}
#endif

/*******************************************************************************
**
** Function         btc_rc_stack_pt_busy_peer
**
** Description      See btc_avrc.h.
**
** Returns          BOOLEAN
**
*******************************************************************************/
BOOLEAN btc_rc_stack_pt_busy_peer(const BD_ADDR peer_addr)
{
#if (AVRC_CTLR_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    if (peer_addr == NULL) {
        return FALSE;
    }
    p_cb = btc_rc_find_cb_by_addr(peer_addr);
    if (p_cb == NULL || !(p_cb->rc_features & BTA_AV_FEAT_RCTG)) {
        return FALSE;
    }
    return btc_rc_stack_pt_busy(p_cb);
#else
    UNUSED(peer_addr);
    return FALSE;
#endif
}

/*******************************************************************************
**
** Function         btc_rc_pause_peer
**
** Description      Send AVRCP PAUSE (press + release) to a peer so its player
**                  UI also stops when another A2DP source takes over.
**
** Returns          TRUE when the commands were sent
**
*******************************************************************************/
BOOLEAN btc_rc_pause_peer(const BD_ADDR peer_addr)
{
#if (AVRC_CTLR_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    if (peer_addr == NULL) {
        return FALSE;
    }
    p_cb = btc_rc_find_cb_by_addr(peer_addr);
    if (p_cb == NULL || !(p_cb->rc_features & BTA_AV_FEAT_RCTG)) {
        return FALSE;
    }
    if (btc_rc_stack_pt_busy(p_cb)) {
        BTC_TRACE_DEBUG("stack Play/Pause still outstanding, skip pause");
        return FALSE;
    }

    btc_rc_stack_pt_mark(p_cb);
    BTA_AvRemoteCmd(p_cb->rc_handle, ESP_AVRC_PAUSE_PRESSED_LABEL, BTA_AV_RC_PAUSE, BTA_AV_STATE_PRESS);
    BTA_AvRemoteCmd(p_cb->rc_handle, ESP_AVRC_PAUSE_RELEASED_LABEL, BTA_AV_RC_PAUSE, BTA_AV_STATE_RELEASE);
    return TRUE;
#else
    UNUSED(peer_addr);
    return FALSE;
#endif
}

/*******************************************************************************
**
** Function         btc_rc_play_peer
**
** Description      Send AVRCP PLAY (press + release) to a peer so it starts
**                  streaming after being selected as the rendered source.
**
** Returns          TRUE when the commands were sent
**
*******************************************************************************/
BOOLEAN btc_rc_play_peer(const BD_ADDR peer_addr)
{
#if (AVRC_CTLR_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    if (peer_addr == NULL) {
        return FALSE;
    }
    p_cb = btc_rc_find_cb_by_addr(peer_addr);
    if (p_cb == NULL || !(p_cb->rc_features & BTA_AV_FEAT_RCTG)) {
        return FALSE;
    }
    if (btc_rc_stack_pt_busy(p_cb)) {
        BTC_TRACE_DEBUG("stack Play/Pause still outstanding, skip play");
        return FALSE;
    }
    /* Labels 14/15 are reserved for the stack; application APIs only accept 0-13. */
    btc_rc_stack_pt_mark(p_cb);
    BTA_AvRemoteCmd(p_cb->rc_handle, ESP_AVRC_PLAY_PRESSED_LABEL, BTA_AV_RC_PLAY, BTA_AV_STATE_PRESS);
    BTA_AvRemoteCmd(p_cb->rc_handle, ESP_AVRC_PLAY_RELEASED_LABEL, BTA_AV_RC_PLAY, BTA_AV_STATE_RELEASE);
    return TRUE;
#else
    UNUSED(peer_addr);
    return FALSE;
#endif
}

/*******************************************************************************
**
** Function         btc_rc_close_peer
**
** Description      Close the AVRCP session belonging to peer_addr. The BTA
**                  close API takes the RC handle (RCB index), not the A2DP
**                  stream handle.
**
** Returns          TRUE when a close was issued
**
*******************************************************************************/
BOOLEAN btc_rc_close_peer(const BD_ADDR peer_addr)
{
    btc_rc_cb_t *p_cb;

    if (peer_addr == NULL) {
        return FALSE;
    }
    p_cb = btc_rc_find_cb_by_addr(peer_addr);
    if (p_cb == NULL) {
        return FALSE;
    }
    BTA_AvCloseRc(p_cb->rc_handle);
    return TRUE;
}

/************************************************************************************
**  AVRCP API Functions
************************************************************************************/

/*******************************************************************************
**
** Function         btc_avrc_ct_init
**
** Description      Initializes the AVRC Controller interface
**
** Returns          esp_err_t
**
*******************************************************************************/
static void btc_avrc_ct_init(void)
{
    esp_avrc_init_state_t state = ESP_AVRC_INIT_SUCCESS;

    BTC_TRACE_DEBUG("## %s ##", __FUNCTION__);

    do {

        if (s_rc_ct_init == BTC_RC_CT_INIT_MAGIC) {
            BTC_TRACE_WARNING("%s already initialized", __FUNCTION__);
            state = ESP_AVRC_INIT_ALREADY;
            break;
        }

        /// initialize CT-TG shared resources
        if (s_rc_tg_init != BTC_RC_TG_INIT_MAGIC) {
            if (g_a2dp_on_init) {
                BTC_TRACE_WARNING("AVRC Controller is expected to be initialized in advance of A2DP !!!");
                state = ESP_AVRC_INIT_FAIL;
                break;
            }
            btc_rc_reset_all();

            if (!g_av_with_rc) {
                g_av_with_rc = true;
            }
        }

        /// initialize CT-specific resources
        s_rc_ct_init = BTC_RC_CT_INIT_MAGIC;
    } while (0);

    esp_avrc_ct_cb_param_t param = {0};
    param.avrc_ct_init_stat.state = state;
    btc_avrc_ct_cb_to_app(ESP_AVRC_CT_PROF_STATE_EVT, &param);
}


/***************************************************************************
**
** Function         btc_avrc_ct_deinit
**
** Description      Closes the AVRC Controller interface
**
** Returns          void
**
***************************************************************************/
static void btc_avrc_ct_deinit(void)
{
    esp_avrc_init_state_t state = ESP_AVRC_DEINIT_SUCCESS;

    BTC_TRACE_API("## %s ##", __FUNCTION__);

    do {
        if (g_a2dp_on_deinit) {
            BTC_TRACE_WARNING("A2DP already deinit, AVRC CT should deinit in advance of A2DP !!!");
        }

        if (s_rc_ct_init != BTC_RC_CT_INIT_MAGIC) {
            BTC_TRACE_WARNING("%s not initialized", __FUNCTION__);
            state = ESP_AVRC_DEINIT_ALREADY;
            break;
        }

        /// deinit CT-specific resources
        s_rc_ct_init = 0;

        /// deinit CT-TG shared resources
        if (s_rc_tg_init != BTC_RC_TG_INIT_MAGIC) {
            btc_rc_close_all();
            btc_rc_reset_all();
            if (g_av_with_rc) {
                g_av_with_rc = false;
            }
        }
        BTC_TRACE_API("## %s ## completed", __FUNCTION__);
    } while (0);

    esp_avrc_ct_cb_param_t param = {0};
    param.avrc_ct_init_stat.state = state;
    btc_avrc_ct_cb_to_app(ESP_AVRC_CT_PROF_STATE_EVT, &param);
}

static bt_status_t btc_avrc_ct_send_set_player_value_cmd(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t attr_id, uint8_t value_id)
{
    bt_status_t ret = BT_STATUS_UNSUPPORTED;

#if (AVRC_METADATA_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    CHECK_ESP_RC_TARGET(conn_hdl, p_cb);

    tAVRC_COMMAND avrc_cmd = {0};
    BT_HDR *p_msg = NULL;
    tAVRC_APP_SETTING values = {0};
    tAVRC_STS cmd_status;

    values.attr_id = attr_id;
    values.attr_val = value_id;

    avrc_cmd.set_app_val.opcode = AVRC_OP_VENDOR;
    avrc_cmd.set_app_val.status = AVRC_STS_NO_ERROR;
    avrc_cmd.set_app_val.num_val = 1;
    avrc_cmd.set_app_val.p_vals = &values;
    avrc_cmd.set_app_val.pdu = AVRC_PDU_SET_PLAYER_APP_VALUE;

    if (p_cb->rc_features & BTA_AV_FEAT_METADATA) {
        cmd_status = AVRC_BldCommand(&avrc_cmd, &p_msg);
        if (cmd_status == AVRC_STS_NO_ERROR) {
            BTA_AvMetaCmd(p_cb->rc_handle, tl, BTA_AV_CMD_CTRL, p_msg);
            ret = BT_STATUS_SUCCESS;
        } else {
            ret = BT_STATUS_FAIL;
        }
    } else {
        ret = BT_STATUS_FAIL;
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
    }

#else
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return ret;
}

static bt_status_t btc_avrc_ct_send_get_rn_caps_cmd(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl)
{
    bt_status_t ret = BT_STATUS_UNSUPPORTED;

#if (AVRC_METADATA_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    CHECK_ESP_RC_TARGET(conn_hdl, p_cb);

    tAVRC_COMMAND avrc_cmd = {0};
    BT_HDR *p_msg = NULL;
    tAVRC_STS cmd_status;

    avrc_cmd.get_caps.opcode = AVRC_OP_VENDOR;
    avrc_cmd.get_caps.status = AVRC_STS_NO_ERROR;
    avrc_cmd.get_caps.pdu = AVRC_PDU_GET_CAPABILITIES;
    avrc_cmd.get_caps.capability_id = AVRC_CAP_EVENTS_SUPPORTED;

    if (p_cb->rc_features & BTA_AV_FEAT_METADATA) {
        cmd_status = AVRC_BldCommand(&avrc_cmd, &p_msg);
        if (cmd_status == AVRC_STS_NO_ERROR) {
            BTA_AvMetaCmd(p_cb->rc_handle, tl, AVRC_CMD_STATUS, p_msg);
            ret = BT_STATUS_SUCCESS;
        } else {
            ret = BT_STATUS_FAIL;
        }
    } else {
        ret = BT_STATUS_FAIL;
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
    }

#else
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return ret;
}

static bt_status_t btc_avrc_ct_send_register_notification_cmd(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t event_id, uint32_t event_parameter)
{
    bt_status_t ret = BT_STATUS_UNSUPPORTED;

#if (AVRC_METADATA_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    CHECK_ESP_RC_TARGET(conn_hdl, p_cb);

    tAVRC_COMMAND avrc_cmd = {0};
    BT_HDR *p_msg = NULL;
    tAVRC_STS cmd_status;

    avrc_cmd.reg_notif.opcode = AVRC_OP_VENDOR;
    avrc_cmd.reg_notif.status = AVRC_STS_NO_ERROR;
    avrc_cmd.reg_notif.event_id = event_id;
    avrc_cmd.reg_notif.param = event_parameter;
    avrc_cmd.reg_notif.pdu = AVRC_PDU_REGISTER_NOTIFICATION;

    if (p_cb->rc_features & BTA_AV_FEAT_METADATA) {
        cmd_status = AVRC_BldCommand(&avrc_cmd, &p_msg);
        if (cmd_status == AVRC_STS_NO_ERROR) {
            BTA_AvMetaCmd(p_cb->rc_handle, tl, AVRC_CMD_NOTIF, p_msg);
            ret = BT_STATUS_SUCCESS;
        } else {
            ret = BT_STATUS_FAIL;
        }
    } else {
        ret = BT_STATUS_FAIL;
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
    }

#else
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return ret;
}

static bt_status_t btc_avrc_ct_send_set_absolute_volume_cmd(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t volume)
{
    bt_status_t ret = BT_STATUS_UNSUPPORTED;

#if (AVRC_METADATA_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    CHECK_ESP_RC_TARGET(conn_hdl, p_cb);

    tAVRC_COMMAND avrc_cmd = {0};
    BT_HDR *p_msg = NULL;
    tAVRC_STS cmd_status;

    avrc_cmd.volume.opcode = AVRC_OP_VENDOR;
    avrc_cmd.volume.status = AVRC_STS_NO_ERROR;
    avrc_cmd.volume.volume = volume;
    avrc_cmd.volume.pdu = AVRC_PDU_SET_ABSOLUTE_VOLUME;

    if (p_cb->rc_features & BTA_AV_FEAT_METADATA) {
        cmd_status = AVRC_BldCommand(&avrc_cmd, &p_msg);
        if (cmd_status == AVRC_STS_NO_ERROR) {
            BTA_AvMetaCmd(p_cb->rc_handle, tl, AVRC_CMD_CTRL, p_msg);
            ret = BT_STATUS_SUCCESS;
        } else {
            ret = BT_STATUS_FAIL;
        }
    } else {
        ret = BT_STATUS_FAIL;
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
    }

#else
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return ret;
}

static bt_status_t btc_avrc_ct_send_metadata_cmd (esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t attr_mask)
{
    bt_status_t ret = BT_STATUS_UNSUPPORTED;

#if (AVRC_METADATA_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    CHECK_ESP_RC_TARGET(conn_hdl, p_cb);
    uint32_t index = 0;

    tAVRC_COMMAND avrc_cmd = {0};
    BT_HDR *p_msg = NULL;
    tAVRC_STS cmd_status;

    avrc_cmd.get_elem_attrs.opcode = AVRC_OP_VENDOR;
    avrc_cmd.get_elem_attrs.status = AVRC_STS_NO_ERROR;
    avrc_cmd.get_elem_attrs.pdu = AVRC_PDU_GET_ELEMENT_ATTR;

    for (int count = 0; count < AVRC_MAX_ELEM_ATTR_SIZE; count++) {
        if ((attr_mask & (1 << count)) > 0) {
            avrc_cmd.get_elem_attrs.attrs[index] = count + 1;
            index++;
        }
    }

    avrc_cmd.get_elem_attrs.num_attr = index;

    if (p_cb->rc_features & BTA_AV_FEAT_METADATA) {
        cmd_status = AVRC_BldCommand(&avrc_cmd, &p_msg);
        if (cmd_status == AVRC_STS_NO_ERROR) {
            BTA_AvMetaCmd(p_cb->rc_handle, tl, AVRC_CMD_STATUS, p_msg);
            ret = BT_STATUS_SUCCESS;
        } else {
            ret = BT_STATUS_FAIL;
        }
    } else {
        ret = BT_STATUS_FAIL;
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
    }

#else
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return ret;
}

static bt_status_t btc_avrc_ct_send_get_play_status_cmd(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl)
{
    bt_status_t ret = BT_STATUS_UNSUPPORTED;

#if (AVRC_METADATA_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    CHECK_ESP_RC_TARGET(conn_hdl, p_cb);

    tAVRC_COMMAND avrc_cmd = {0};
    BT_HDR *p_msg = NULL;
    tAVRC_STS cmd_status;

    avrc_cmd.get_play_status.opcode = AVRC_OP_VENDOR;
    avrc_cmd.get_play_status.status = AVRC_STS_NO_ERROR;
    avrc_cmd.get_play_status.pdu = AVRC_PDU_GET_PLAY_STATUS;

    if (p_cb->rc_features & BTA_AV_FEAT_METADATA) {
        cmd_status = AVRC_BldCommand(&avrc_cmd, &p_msg);
        if (cmd_status == AVRC_STS_NO_ERROR) {
            BTA_AvMetaCmd(p_cb->rc_handle, tl, AVRC_CMD_STATUS, p_msg);
            ret = BT_STATUS_SUCCESS;
        } else {
            ret = BT_STATUS_FAIL;
        }
    } else {
        ret = BT_STATUS_FAIL;
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
    }

#else
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return ret;
}

static bt_status_t btc_avrc_ct_send_pas_cmd(const pas_cmd_t *cmd)
{
    bt_status_t ret = BT_STATUS_UNSUPPORTED;

#if (AVRC_METADATA_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;
    tAVRC_COMMAND avrc_cmd = {0};
    BT_HDR *p_msg = NULL;
    tAVRC_STS cmd_status;
    uint8_t ctype = AVRC_CMD_STATUS;
    uint8_t num;

    CHECK_ESP_RC_TARGET(cmd->conn_hdl, p_cb);
    if ((p_cb->rc_features & BTA_AV_FEAT_METADATA) == 0) {
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
        return BT_STATUS_FAIL;
    }

    num = cmd->num;
    avrc_cmd.cmd.opcode = AVRC_OP_VENDOR;
    avrc_cmd.cmd.status = AVRC_STS_NO_ERROR;
    avrc_cmd.cmd.pdu = cmd->pdu;

    switch (cmd->pdu) {
    case AVRC_PDU_LIST_PLAYER_APP_ATTR:
        break;
    case AVRC_PDU_LIST_PLAYER_APP_VALUES:
        avrc_cmd.list_app_values.attr_id = cmd->attr_id;
        break;
    case AVRC_PDU_GET_CUR_PLAYER_APP_VALUE:
        if (num == 0 || num > AVRC_MAX_APP_ATTR_SIZE) {
            return BT_STATUS_PARM_INVALID;
        }
        avrc_cmd.get_cur_app_val.num_attr = num;
        memcpy(avrc_cmd.get_cur_app_val.attrs, cmd->ids, num);
        break;
    case AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT:
        if (num == 0 || num > AVRC_MAX_APP_ATTR_SIZE) {
            return BT_STATUS_PARM_INVALID;
        }
        avrc_cmd.get_app_attr_txt.num_attr = num;
        memcpy(avrc_cmd.get_app_attr_txt.attrs, cmd->ids, num);
        break;
    case AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT:
        if (num == 0 || num > AVRC_MAX_APP_ATTR_SIZE) {
            return BT_STATUS_PARM_INVALID;
        }
        avrc_cmd.get_app_val_txt.attr_id = cmd->attr_id;
        avrc_cmd.get_app_val_txt.num_val = num;
        memcpy(avrc_cmd.get_app_val_txt.vals, cmd->ids, num);
        break;
    case AVRC_PDU_INFORM_DISPLAY_CHARSET:
        if (num == 0 || num > AVRC_MAX_CHARSET_SIZE) {
            return BT_STATUS_PARM_INVALID;
        }
        ctype = AVRC_CMD_CTRL;
        avrc_cmd.inform_charset.num_id = num;
        memcpy(avrc_cmd.inform_charset.charsets, cmd->charsets, num * sizeof(uint16_t));
        break;
    default:
        return BT_STATUS_PARM_INVALID;
    }

    cmd_status = AVRC_BldCommand(&avrc_cmd, &p_msg);
    if (cmd_status == AVRC_STS_NO_ERROR) {
        BTA_AvMetaCmd(p_cb->rc_handle, cmd->tl, ctype, p_msg);
        ret = BT_STATUS_SUCCESS;
    } else {
        ret = BT_STATUS_FAIL;
    }
#else
    UNUSED(cmd);
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return ret;
}

static bt_status_t btc_avrc_ct_send_passthrough_cmd(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t key_code, uint8_t key_state)
{
    tAVRC_STS status = BT_STATUS_UNSUPPORTED;

#if (AVRC_CTLR_INCLUDED == TRUE)
    btc_rc_cb_t *p_cb;

    CHECK_ESP_RC_TARGET(conn_hdl, p_cb);
    BTC_TRACE_DEBUG("%s: key-code: %d, key-state: %d", __FUNCTION__,
                    key_code, key_state);
    if (p_cb->rc_features & BTA_AV_FEAT_RCTG) {
        BTA_AvRemoteCmd(p_cb->rc_handle, tl,
                        (tBTA_AV_RC)key_code, (tBTA_AV_STATE)key_state);
        status =  BT_STATUS_SUCCESS;
        BTC_TRACE_API("%s: successfully sent passthrough command to BTA", __FUNCTION__);
    } else {
        status = BT_STATUS_FAIL;
        BTC_TRACE_DEBUG("%s: feature not supported", __FUNCTION__);
    }
#else
    BTC_TRACE_DEBUG("%s: feature not enabled", __FUNCTION__);
#endif

    return status;
}

#if BTC_AV_CA_INCLUDED

static void btc_avrc_ct_cover_art_connect(esp_avrc_conn_hdl_t conn_hdl, UINT16 mtu)
{
    btc_rc_cb_t *p_cb = btc_rc_target_cb(conn_hdl);

    if (p_cb == NULL || !(p_cb->rc_features & BTA_AV_FEAT_COVER_ART)) {
        BTC_TRACE_WARNING("%s: cover art not supported on this peer", __FUNCTION__);
        return;
    }
    if (!p_cb->rc_cover_art_connected) {
        BTA_AvCaOpen(p_cb->rc_handle, mtu);
    }
    else {
        BTC_TRACE_WARNING("%s: cover art already connected", __FUNCTION__);
    }
}

static void btc_avrc_ct_cover_art_disconnect(esp_avrc_conn_hdl_t conn_hdl)
{
    btc_rc_cb_t *p_cb = btc_rc_target_cb(conn_hdl);

    if (p_cb == NULL) {
        BTC_TRACE_WARNING("%s: RC not connected", __FUNCTION__);
        return;
    }
    /* Close even while OPENING/CONNECTING so a hung BIP attempt can be aborted
     * before opening Cover Art toward another peer. */
    BTA_AvCaClose(p_cb->rc_handle);
}

static void btc_avrc_ct_cover_art_get_image_properties(esp_avrc_conn_hdl_t conn_hdl, UINT8 *image_handle)
{
    btc_rc_cb_t *p_cb = btc_rc_target_cb(conn_hdl);

    if (p_cb != NULL && p_cb->rc_cover_art_connected) {
        BTA_AvCaGet(p_cb->rc_handle, BTA_AV_CA_GET_IMAGE_PROPERTIES, image_handle, NULL, 0);
    }
    else {
        BTC_TRACE_WARNING("%s: cover art not connected", __FUNCTION__);
    }
}

static void btc_avrc_ct_cover_art_get_image(esp_avrc_conn_hdl_t conn_hdl, UINT8 *image_handle,
                                            UINT8 *image_descriptor, UINT16 image_descriptor_len)
{
    btc_rc_cb_t *p_cb;

    if (image_descriptor == NULL || image_descriptor_len == 0) {
        return;
    }
    p_cb = btc_rc_target_cb(conn_hdl);
    if (p_cb != NULL && p_cb->rc_cover_art_connected) {
        BTA_AvCaGet(p_cb->rc_handle, BTA_AV_CA_GET_IMAGE, image_handle, image_descriptor, image_descriptor_len);
    }
    else {
        BTC_TRACE_WARNING("%s: cover art not connected", __FUNCTION__);
    }
}

static void btc_avrc_ct_cover_art_get_linked_thumbnail(esp_avrc_conn_hdl_t conn_hdl, UINT8 *image_handle)
{
    btc_rc_cb_t *p_cb = btc_rc_target_cb(conn_hdl);

    if (p_cb != NULL && p_cb->rc_cover_art_connected) {
        BTA_AvCaGet(p_cb->rc_handle, BTA_AV_CA_GET_LINKED_THUMBNAIL, image_handle, NULL, 0);
    }
    else {
        BTC_TRACE_WARNING("%s: cover art not connected", __FUNCTION__);
    }
}

#endif /* BTC_AV_CA_INCLUDED */

/*******************************************************************************
**
** Function         btc_avrc_tg_init
**
** Description      Initializes the AVRC Target interface
**
** Returns          esp_err_t
**
*******************************************************************************/
static void btc_avrc_tg_init(const esp_avrc_tg_cfg_t *cfg)
{
    esp_avrc_init_state_t state = ESP_AVRC_INIT_SUCCESS;

    BTC_TRACE_DEBUG("## %s ##", __FUNCTION__);

    do {
        if (s_rc_tg_init == BTC_RC_TG_INIT_MAGIC) {
            BTC_TRACE_WARNING("%s already initialized", __FUNCTION__);
            state = ESP_AVRC_INIT_ALREADY;
            break;
        }

        if (g_a2dp_on_init && (s_rc_ct_init != BTC_RC_CT_INIT_MAGIC || (cfg != NULL && cfg->app_settings))) {
            BTC_TRACE_WARNING("AVRC Target is expected to be initialized in advance of A2DP !!!");
            state = ESP_AVRC_INIT_FAIL;
            break;
        }

        /// initialize CT-TG shared resources
        if (s_rc_ct_init != BTC_RC_CT_INIT_MAGIC) {
            btc_rc_reset_all();

            if (!g_av_with_rc) {
                g_av_with_rc = true;
            }
        }

        /// initialize TG-specific resources
        memcpy(s_psth_supported_cmd, cs_psth_dft_supported_cmd, sizeof(s_psth_supported_cmd));
        s_rn_supported_evt = cs_rn_dft_supported_evt;
        if (cfg != NULL) {
            s_tg_cfg = *cfg;
        } else {
            memset(&s_tg_cfg, 0, sizeof(s_tg_cfg));
        }

        s_rc_tg_init = BTC_RC_TG_INIT_MAGIC;
    } while (0);

    esp_avrc_tg_cb_param_t param = {0};
    param.avrc_tg_init_stat.state = state;
    btc_avrc_tg_cb_to_app(ESP_AVRC_TG_PROF_STATE_EVT, &param);
}


/***************************************************************************
**
** Function         btc_avrc_tg_deinit
**
** Description      Closes the AVRC Target interface
**
** Returns          void
**
***************************************************************************/
static void btc_avrc_tg_deinit(void)
{
    esp_avrc_init_state_t state = ESP_AVRC_DEINIT_SUCCESS;

    BTC_TRACE_API("## %s ##", __FUNCTION__);

    do {
        if (g_a2dp_on_deinit) {
            BTC_TRACE_WARNING("A2DP already deinit, AVRC TG should deinit in advance of A2DP !!!");
        }

        if (s_rc_tg_init != BTC_RC_TG_INIT_MAGIC) {
            BTC_TRACE_WARNING("%s not initialized", __FUNCTION__);
            state = ESP_AVRC_DEINIT_ALREADY;
            break;
        }

        /// deinit TG-specific resources
        memset(s_psth_supported_cmd, 0, sizeof(s_psth_supported_cmd));
        s_rn_supported_evt = 0;
        memset(&s_tg_cfg, 0, sizeof(s_tg_cfg));
        s_rc_tg_init = 0;
#if AVRC_DYNAMIC_MEMORY == TRUE
        if (btc_rc_cb_arr != NULL)
#endif
        {
            for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
                btc_rc_tg_meta_pending_clear(&btc_rc_cb_arr[i]);
            }
        }

        /// deinit CT-TG shared resources
        if (s_rc_ct_init != BTC_RC_CT_INIT_MAGIC) {
            btc_rc_close_all();
            btc_rc_reset_all();
            if (g_av_with_rc) {
                g_av_with_rc = false;
            }
        }

        BTC_TRACE_API("## %s ## completed", __FUNCTION__);
    } while (0);

    esp_avrc_tg_cb_param_t param = {0};
    param.avrc_tg_init_stat.state = state;
    btc_avrc_tg_cb_to_app(ESP_AVRC_TG_PROF_STATE_EVT, &param);
}

static void btc_avrc_tg_send_rn_rsp(esp_avrc_conn_hdl_t conn_hdl, esp_avrc_rn_event_ids_t event_id,
                                    esp_avrc_rn_rsp_t rsp, const esp_avrc_rn_param_t *param)
{
    tAVRC_RESPONSE avrc_rsp;
    btc_rc_cb_t *p_cb;

    if (!btc_avrc_tg_init_p() || (p_cb = btc_rc_target_cb(conn_hdl)) == NULL) {
        BTC_TRACE_WARNING("%s, RC unconnected, operation fail, event_id 0x%x", __FUNCTION__, event_id);
        return;
    }

    if (event_id == 0 || event_id > MAX_RC_NOTIFICATIONS) {
        BTC_TRACE_ERROR("btc_avrc_tg_send_rn_rsp: EINVAL evt_id 0x%x", event_id);
        return;
    }

    if (p_cb->rc_ntf[event_id - 1].registered == FALSE) {
        BTC_TRACE_ERROR("Event id not registered: event_id = %x", event_id);
        return;
    }
    memset(&(avrc_rsp.reg_notif), 0, sizeof(tAVRC_REG_NOTIF_RSP));
    avrc_rsp.reg_notif.event_id = event_id;

    switch (event_id) {
    case ESP_AVRC_RN_PLAY_STATUS_CHANGE:
        avrc_rsp.reg_notif.param.play_status = (tAVRC_PLAYSTATE)param->playback;
        break;
    case ESP_AVRC_RN_TRACK_CHANGE:
        memcpy(avrc_rsp.reg_notif.param.track, param->elm_id, AVRC_UID_SIZE);
        break;
    case ESP_AVRC_RN_TRACK_REACHED_END:
    case ESP_AVRC_RN_TRACK_REACHED_START:
        break;
    case ESP_AVRC_RN_PLAY_POS_CHANGED:
        avrc_rsp.reg_notif.param.play_pos = param->play_pos;
        break;
    case ESP_AVRC_RN_BATTERY_STATUS_CHANGE:
        avrc_rsp.reg_notif.param.battery_status = (tAVRC_BATTERY_STATUS)param->batt;
        break;
    case ESP_AVRC_RN_SYSTEM_STATUS_CHANGE:
        avrc_rsp.reg_notif.param.system_status = (tAVRC_SYSTEMSTATE)param->sys_status;
        break;
    case ESP_AVRC_RN_APP_SETTING_CHANGE: {
        tAVRC_PLAYER_APP_PARAM *p_setting = &avrc_rsp.reg_notif.param.player_setting;
        if (param->app_setting.num_attr > AVRC_MAX_APP_SETTINGS) {
            BTC_TRACE_ERROR("%s too many app settings: %u", __FUNCTION__, param->app_setting.num_attr);
            return;
        }
        p_setting->num_attr = param->app_setting.num_attr;
        for (int i = 0; i < p_setting->num_attr; i++) {
            p_setting->attr_id[i] = param->app_setting.attrs[i].attr_id;
            p_setting->attr_value[i] = param->app_setting.attrs[i].attr_val;
        }
        break;
    }
    case ESP_AVRC_RN_VOLUME_CHANGE:
        avrc_rsp.reg_notif.param.volume = param->volume;
        break;
    default:
        BTC_TRACE_WARNING("%s : Unhandled event ID : 0x%x", __FUNCTION__, event_id);
        return;
    }

    avrc_rsp.reg_notif.pdu = AVRC_PDU_REGISTER_NOTIFICATION;
    avrc_rsp.reg_notif.opcode = opcode_from_pdu(AVRC_PDU_REGISTER_NOTIFICATION);
    avrc_rsp.reg_notif.status = AVRC_STS_NO_ERROR;

    /* Send the response. */
    send_metamsg_rsp(p_cb->rc_handle, p_cb->rc_ntf[event_id - 1].label,
                     ((rsp == ESP_AVRC_RN_RSP_INTERIM) ? AVRC_CMD_NOTIF : AVRC_RSP_CHANGED), &avrc_rsp);
    return;
}

static void btc_avrc_tg_send_meta_rsp(meta_rsp_t *rsp)
{
    tAVRC_RESPONSE avrc_rsp;
    btc_rc_cb_t *p_cb;
    tAVRC_APP_SETTING app_vals[AVRC_MAX_APP_ATTR_SIZE];
    tAVRC_APP_SETTING_TEXT *p_texts = NULL;
    tAVRC_ATTR_ENTRY *p_attrs = NULL;
    tAVRC_ATTR_ENTRY empty_attr = {0};
    esp_avrc_tg_rsp_stat_t rsp_stat;
    uint16_t trans_id = rsp->trans_id;
    uint8_t tl = (uint8_t)(trans_id & 0x0FU);

    if (!btc_avrc_tg_init_p()) {
        BTC_TRACE_WARNING("%s, TG not initialized, pdu 0x%x", __FUNCTION__, rsp->pdu);
        btc_rc_tg_meta_rsp_to_app(rsp->conn_hdl, trans_id, rsp->pdu, ESP_AVRC_TG_RSP_INVALID);
        return;
    }
    p_cb = btc_rc_target_cb(rsp->conn_hdl);
    if (p_cb == NULL) {
        BTC_TRACE_WARNING("%s, RC unconnected, conn_hdl %u trans_id 0x%04x",
                          __FUNCTION__, rsp->conn_hdl, trans_id);
        btc_rc_tg_meta_rsp_to_app(rsp->conn_hdl, trans_id, rsp->pdu, ESP_AVRC_TG_RSP_STALE);
        return;
    }
    if (tl >= BTC_RC_NUM_LABELS || p_cb->rc_pending_trans_id[tl] != trans_id) {
        BTC_TRACE_WARNING("%s, trans_id 0x%04x not pending on label %d (current 0x%04x)",
                          __FUNCTION__, trans_id, tl,
                          (tl < BTC_RC_NUM_LABELS) ? p_cb->rc_pending_trans_id[tl] : 0);
        btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, rsp->pdu, ESP_AVRC_TG_RSP_STALE);
        return;
    }
    /* a reject carries no pdu and answers whatever is pending on this trans_id */
    if (rsp->status != AVRC_STS_NO_ERROR) {
        rsp->pdu = p_cb->rc_pending_pdu[tl];
    } else if (p_cb->rc_pending_pdu[tl] != rsp->pdu) {
        BTC_TRACE_WARNING("%s, trans_id 0x%04x is pending on pdu 0x%x, not 0x%x",
                          __FUNCTION__, trans_id, p_cb->rc_pending_pdu[tl], rsp->pdu);
        btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, rsp->pdu, ESP_AVRC_TG_RSP_INVALID);
        return;
    }
    if (rsp->status != AVRC_STS_NO_ERROR) {
        if (send_reject_response(p_cb->rc_handle, tl, rsp->pdu, rsp->status)) {
            btc_rc_tg_meta_cmd_end(p_cb, tl);
            rsp_stat = ESP_AVRC_TG_RSP_ACCEPTED;
        } else {
            rsp_stat = ESP_AVRC_TG_RSP_INTERNAL_ERR;
        }
        btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, rsp->pdu, rsp_stat);
        return;
    }

    memset(&avrc_rsp, 0, sizeof(tAVRC_RESPONSE));
    avrc_rsp.rsp.pdu = rsp->pdu;
    avrc_rsp.rsp.opcode = opcode_from_pdu(rsp->pdu);
    avrc_rsp.rsp.status = AVRC_STS_NO_ERROR;

    switch (rsp->pdu) {
    case AVRC_PDU_LIST_PLAYER_APP_ATTR:
        avrc_rsp.list_app_attr.num_attr = rsp->num;
        memcpy(avrc_rsp.list_app_attr.attrs, rsp->ids, rsp->num);
        break;
    case AVRC_PDU_LIST_PLAYER_APP_VALUES:
        avrc_rsp.list_app_values.num_val = rsp->num;
        memcpy(avrc_rsp.list_app_values.vals, rsp->ids, rsp->num);
        break;
    case AVRC_PDU_GET_CUR_PLAYER_APP_VALUE:
        for (int i = 0; i < rsp->num; i++) {
            app_vals[i].attr_id = rsp->vals[i].attr_id;
            app_vals[i].attr_val = rsp->vals[i].attr_val;
        }
        avrc_rsp.get_cur_app_val.num_val = rsp->num;
        avrc_rsp.get_cur_app_val.p_vals = app_vals;
        break;
    case AVRC_PDU_SET_PLAYER_APP_VALUE:
        break;
    case AVRC_PDU_GET_PLAYER_APP_ATTR_TEXT:
    case AVRC_PDU_GET_PLAYER_APP_VALUE_TEXT:
        if (rsp->texts == NULL ||
                (p_texts = (tAVRC_APP_SETTING_TEXT *)osi_malloc(rsp->num * sizeof(tAVRC_APP_SETTING_TEXT))) == NULL) {
            if (send_reject_response(p_cb->rc_handle, tl, rsp->pdu, AVRC_STS_INTERNAL_ERR)) {
                btc_rc_tg_meta_cmd_end(p_cb, tl);
            }
            btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, rsp->pdu, ESP_AVRC_TG_RSP_INTERNAL_ERR);
            return;
        }
        for (int i = 0; i < rsp->num; i++) {
            p_texts[i].attr_id = rsp->texts[i].id;
            p_texts[i].charset_id = rsp->texts[i].charset;
            p_texts[i].str_len = rsp->texts[i].len;
            p_texts[i].p_str = (UINT8 *)rsp->texts[i].p_text;
        }
        /* get_app_attr_txt and get_app_val_txt have the same layout */
        avrc_rsp.get_app_attr_txt.num_attr = rsp->num;
        avrc_rsp.get_app_attr_txt.p_attrs = p_texts;
        break;
    case AVRC_PDU_GET_PLAY_STATUS:
        avrc_rsp.get_play_status.song_len = rsp->play_status.song_len;
        avrc_rsp.get_play_status.song_pos = rsp->play_status.song_pos;
        avrc_rsp.get_play_status.play_status = rsp->play_status.play_status;
        break;
    case AVRC_PDU_GET_ELEMENT_ATTR:
        if (rsp->num > 0) {
            if (rsp->elem_attrs == NULL ||
                    (p_attrs = (tAVRC_ATTR_ENTRY *)osi_malloc(rsp->num * sizeof(tAVRC_ATTR_ENTRY))) == NULL) {
                if (send_reject_response(p_cb->rc_handle, tl, rsp->pdu, AVRC_STS_INTERNAL_ERR)) {
                    btc_rc_tg_meta_cmd_end(p_cb, tl);
                }
                btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, rsp->pdu, ESP_AVRC_TG_RSP_INTERNAL_ERR);
                return;
            }
            for (int i = 0; i < rsp->num; i++) {
                p_attrs[i].attr_id = rsp->elem_attrs[i].attr_id;
                p_attrs[i].name.charset_id = rsp->elem_attrs[i].charset;
                p_attrs[i].name.str_len = rsp->elem_attrs[i].len;
                p_attrs[i].name.p_str = (UINT8 *)rsp->elem_attrs[i].p_value;
            }
            avrc_rsp.get_elem_attrs.p_attrs = p_attrs;
        } else {
            /* the builder rejects a NULL list, an empty one is valid */
            avrc_rsp.get_elem_attrs.p_attrs = &empty_attr;
        }
        avrc_rsp.get_elem_attrs.num_attr = rsp->num;
        break;
    default:
        BTC_TRACE_WARNING("%s, unexpected pdu 0x%x", __FUNCTION__, rsp->pdu);
        btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, rsp->pdu, ESP_AVRC_TG_RSP_INVALID);
        return;
    }

    if (send_metamsg_rsp(p_cb->rc_handle, tl,
                         (rsp->pdu == AVRC_PDU_SET_PLAYER_APP_VALUE) ? AVRC_CMD_CTRL : AVRC_CMD_STATUS,
                         &avrc_rsp)) {
        btc_rc_tg_meta_cmd_end(p_cb, tl);
        rsp_stat = ESP_AVRC_TG_RSP_ACCEPTED;
    } else if (send_reject_response(p_cb->rc_handle, tl, rsp->pdu, AVRC_STS_INTERNAL_ERR)) {
        btc_rc_tg_meta_cmd_end(p_cb, tl);
        rsp_stat = ESP_AVRC_TG_RSP_ACCEPTED;
    } else {
        rsp_stat = ESP_AVRC_TG_RSP_INTERNAL_ERR;
    }

    if (p_texts) {
        osi_free(p_texts);
    }
    if (p_attrs) {
        osi_free(p_attrs);
    }
    btc_rc_tg_meta_rsp_to_app(p_cb->avrc_conn_hdl, trans_id, rsp->pdu, rsp_stat);
}

void btc_avrc_ct_call_handler(btc_msg_t *msg)
{
    btc_avrc_args_t *arg = (btc_avrc_args_t *)(msg->arg);
    switch (msg->act) {
    case BTC_AVRC_CT_API_INIT_EVT: {
        btc_avrc_ct_init();
        // todo: callback to application
        break;
    }
    case BTC_AVRC_CT_API_DEINIT_EVT: {
        btc_avrc_ct_deinit();
        // todo: callback to application
        break;
    }
    case BTC_AVRC_CTRL_API_SND_PTCMD_EVT: {
        btc_avrc_ct_send_passthrough_cmd(arg->pt_cmd.conn_hdl, arg->pt_cmd.tl, arg->pt_cmd.key_code, arg->pt_cmd.key_state);
        // todo: callback to application
        break;
    }
    case BTC_AVRC_STATUS_API_SND_META_EVT: {
        btc_avrc_ct_send_metadata_cmd(arg->md_cmd.conn_hdl, arg->md_cmd.tl, arg->md_cmd.attr_mask);
        break;
    }
    case BTC_AVRC_STATUS_API_SND_GET_PLAY_STATUS_EVT: {
        btc_avrc_ct_send_get_play_status_cmd(arg->get_play_status_cmd.conn_hdl, arg->get_play_status_cmd.tl);
        break;
    }
    case BTC_AVRC_CT_API_SND_PAS_CMD_EVT: {
        btc_avrc_ct_send_pas_cmd(&arg->pas_cmd);
        break;
    }
    case BTC_AVRC_STATUS_API_SND_GET_RN_CAPS_EVT: {
        btc_avrc_ct_send_get_rn_caps_cmd(arg->get_caps_cmd.conn_hdl, arg->get_caps_cmd.tl);
        break;
    }
    case BTC_AVRC_NOTIFY_API_SND_REG_NOTIFY_EVT: {
        btc_avrc_ct_send_register_notification_cmd(arg->rn_cmd.conn_hdl, arg->rn_cmd.tl, arg->rn_cmd.event_id, arg->rn_cmd.event_parameter);
        break;
    }
    case BTC_AVRC_CTRL_API_SND_SET_PLAYER_SETTING_EVT: {
        btc_avrc_ct_send_set_player_value_cmd(arg->ps_cmd.conn_hdl, arg->ps_cmd.tl, arg->ps_cmd.attr_id, arg->ps_cmd.value_id);
        break;
    }
    case BTC_AVRC_CTRL_API_SND_SET_ABSOLUTE_VOLUME_EVT: {
        btc_avrc_ct_send_set_absolute_volume_cmd(arg->set_abs_vol_cmd.conn_hdl, arg->set_abs_vol_cmd.tl, arg->set_abs_vol_cmd.volume);
        break;
    }
#if BTC_AV_CA_INCLUDED
    case BTC_AVRC_CT_API_COVER_ART_CONNECT_EVT: {
        btc_avrc_ct_cover_art_connect(arg->ca_conn.conn_hdl, arg->ca_conn.mtu);
        break;
    }
    case BTC_AVRC_CT_API_COVER_ART_DISCONNECT_EVT: {
        btc_avrc_ct_cover_art_disconnect(arg->ca_conn.conn_hdl);
        break;
    }
    case BTC_AVRC_CT_API_COVER_ART_GET_IMAGE_PROPERTIES_EVT: {
        btc_avrc_ct_cover_art_get_image_properties(arg->ca_get_img_prop.conn_hdl,
                                                   arg->ca_get_img_prop.image_handle);
        break;
    }
    case BTC_AVRC_CT_API_COVER_ART_GET_IMAGE_EVT: {
        btc_avrc_ct_cover_art_get_image(arg->ca_get_img.conn_hdl, arg->ca_get_img.image_handle,
                                        arg->ca_get_img.image_descriptor, arg->ca_get_img.image_descriptor_len);
        break;
    }
    case BTC_AVRC_CT_API_COVER_ART_GET_LINKED_THUMBNAIL_EVT: {
        btc_avrc_ct_cover_art_get_linked_thumbnail(arg->ca_get_lk_thn.conn_hdl,
                                                   arg->ca_get_lk_thn.image_handle);
        break;
    }
#endif
    default:
        BTC_TRACE_WARNING("%s : unhandled event: %d\n", __FUNCTION__, msg->act);
    }

    btc_avrc_arg_deep_free(msg);
}

void btc_avrc_tg_call_handler(btc_msg_t *msg)
{
    btc_avrc_tg_args_t *arg = (btc_avrc_tg_args_t *)(msg->arg);
    switch (msg->act) {
    case BTC_AVRC_TG_API_INIT_EVT: {
        btc_avrc_tg_init(arg != NULL ? &arg->init_cfg : NULL);
        break;
    }
    case BTC_AVRC_TG_API_DEINIT_EVT: {
        btc_avrc_tg_deinit();
        break;
    }
    case BTC_AVRC_TG_API_SET_RN_SUPPORTED_EVT: {
        btc_avrc_tg_set_rn_supported_evt(arg->set_rn_evt);
        break;
    }
    case BTC_AVRC_TG_API_SET_PSTH_SUPPORTED_CMD_EVT: {
        btc_avrc_tg_set_supported_command(arg->set_psth_cmd);
        break;
    }
    case BTC_AVRC_TG_API_SEND_RN_RSP_EVT: {
        btc_avrc_tg_send_rn_rsp(arg->rn_rsp.conn_hdl, arg->rn_rsp.event_id, arg->rn_rsp.rsp,
                                &arg->rn_rsp.param);
        break;
    }
    case BTC_AVRC_TG_API_SEND_META_RSP_EVT: {
        btc_avrc_tg_send_meta_rsp(&arg->meta_rsp);
        break;
    }
    default:
        BTC_TRACE_WARNING("%s : unhandled event: %d\n", __FUNCTION__, msg->act);
    }

    btc_avrc_tg_arg_deep_free(msg);
}

void btc_avrc_get_profile_status(esp_avrc_profile_status_t *param)
{
    param->avrc_ct_inited = false;
    param->avrc_tg_inited = false;

#if AVRC_DYNAMIC_MEMORY == TRUE
    if (btc_rc_cb_ptr)
#endif
    {
        if (btc_avrc_tg_init_p()) {
            param->avrc_tg_inited = true;
        }
        if (btc_avrc_ct_init_p()) {
            param->avrc_ct_inited = true;
        }
#if BTC_AV_CA_INCLUDED
        for (int i = 0; i < BTC_RC_MAX_CONN; i++) {
            if (btc_rc_cb_arr[i].rc_cover_art_connected) {
                param->ct_cover_art_conn_num++;
            }
        }
#endif
    }
}

#endif /* #if BTC_AV_INCLUDED */
