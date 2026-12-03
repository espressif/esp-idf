/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*****************************************************************************
 *
 *  Filename:      btc_avk.c
 *
 *  Description:   AV implementation
 *
 *****************************************************************************/
#include "common/bt_target.h"
#include <string.h>
#include "common/bt_trace.h"
#include "common/bt_defs.h"
#include "osi/allocator.h"
#include "osi/mutex.h"
#include "stack/btu.h"
#include "stack/a2d_m24.h"
#include "stack/a2d_vendor.h"
#include "bta/bta_av_api.h"
#include "btc/btc_dm.h"
#include "btc/btc_common.h"
#include "btc/btc_manage.h"
#include "btc_av.h"
#include "btc_av_co.h"
#include "btc_a2dp_latm_raw.h"
#include "btc_avrc.h"
#include "btc/btc_util.h"
#include "btc/btc_profile_queue.h"
#include "btc_a2dp.h"
#include "btc_a2dp_control.h"
#include "btc_a2dp_sink.h"
#include "btc_a2dp_source.h"
#include "esp_a2dp_api.h"
#include "osi/alarm.h"

#if BTC_AV_INCLUDED

// global variable to indicate avrc is initialized with a2dp
bool g_av_with_rc;
// global variable to indicate a2dp is initialized
bool g_a2dp_on_init;
// global variable to indicate a2dp is deinitialized
bool g_a2dp_on_deinit = true;
// global variable to indicate a2dp source deinitialization is ongoing
bool g_a2dp_source_ongoing_deinit;
// global variable to indicate a2dp sink deinitialization is ongoing
bool g_a2dp_sink_ongoing_deinit;


/* reserve some bytes for media payload header (currently, only SBC, 1 byte) */
#define BTC_AV_AUDIO_MTU_RESERVE        1

/*****************************************************************************
**  Constants & Macros
******************************************************************************/
#define BTC_AV_SERVICE_NAME "Advanced Audio"

#define BTC_TIMEOUT_AV_OPEN_ON_RC_SECS  2
/* Max audio per 3-DH5 EDR packet: 23.2ms
  jitter buffer: 5(JITTER_BUFFER_WATER_LEVEL) */
#define BTC_DELAY_REPORT_DFT_VALUE      1200  // 120ms

typedef enum {
    BTC_AV_STATE_IDLE = 0x0,
    BTC_AV_STATE_OPENING,
    BTC_AV_STATE_OPENED,
    BTC_AV_STATE_STARTED,
    BTC_AV_STATE_CLOSING
} btc_av_state_t;

/* Should not need dedicated suspend state as actual actions are no
   different than open state. Suspend flags are needed however to prevent
   media task from trying to restart stream during remote suspend or while
   we are in the process of a local suspend */

#define BTC_AV_FLAG_LOCAL_SUSPEND_PENDING 0x1
#define BTC_AV_FLAG_REMOTE_SUSPEND        0x2
#define BTC_AV_FLAG_PENDING_START         0x4
#define BTC_AV_FLAG_PENDING_STOP          0x8

#define BTC_AV_SBC_CIE_OFFSET       3
#define BTC_AV_SBC_CIE_LEN          4
#define BTC_AV_M24_CIE_OFFSET       3
#define BTC_AV_M24_CIE_LEN          6

#define BTC_AV_SBC_SNK_HQ_BITPOOL   53
#define BTC_AV_SBC_CH_MODE_ALL      (ESP_A2D_SBC_CIE_CH_MODE_MONO | \
                                     ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL | \
                                     ESP_A2D_SBC_CIE_CH_MODE_STEREO | \
                                     ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO)
#define BTC_AV_SBC_CH_MODE_SRC_C1   (ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL | \
                                     ESP_A2D_SBC_CIE_CH_MODE_STEREO | \
                                     ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO)
#define BTC_AV_SBC_BLOCK_LEN_ALL    (ESP_A2D_SBC_CIE_BLOCK_LEN_4 | \
                                     ESP_A2D_SBC_CIE_BLOCK_LEN_8 | \
                                     ESP_A2D_SBC_CIE_BLOCK_LEN_12 | \
                                     ESP_A2D_SBC_CIE_BLOCK_LEN_16)
#define BTC_AV_SBC_NUM_SUBBANDS_ALL (ESP_A2D_SBC_CIE_NUM_SUBBANDS_4 | \
                                     ESP_A2D_SBC_CIE_NUM_SUBBANDS_8)
#define BTC_AV_SBC_ALLOC_MTHD_ALL   (ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR | \
                                     ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS)
#define BTC_AV_M24_CH_1_2           (ESP_A2D_M24_CIE_CH_1 | ESP_A2D_M24_CIE_CH_2)
/* Some phones re-Start shortly after a sink-initiated Pause/Suspend. While
 * another source is already rendered, suppress that bounce so the two peers
 * cannot ping-pong and end up both suspended. */
#define BTC_AV_DISPLACE_COOLDOWN_MS       1000

/*****************************************************************************
**  Local type definitions
******************************************************************************/

typedef struct {
    tBTA_AV_HNDL bta_handle;
    UINT16 mtu;
    bt_bdaddr_t peer_bda;
    btc_sm_handle_t sm_handle;
    UINT8 flags;
    tBTA_AV_EDR edr;
    UINT8   peer_sep;  /* sep type of peer device */
    UINT8   idx;       /* index of this control block in btc_av_cb_arr */
#if BTC_AV_SINK_INCLUDED
    /* Codec configuration of this connection, cached so that the shared decoder
     * can be re-configured when this connection becomes the active one. */
    UINT8   codec_info[AVDT_CODEC_SIZE];
    BOOLEAN codec_info_valid;
    /* osi boot-time ms when this peer was displaced; 0 = not in cooldown */
    UINT32  displace_ms;
#endif /* BTC_AV_SINK_INCLUDED */
#if BTC_AV_SRC_INCLUDED
    osi_alarm_t *tle_av_open_on_rc;
#endif /* BTC_AV_SRC_INCLUDED */
} btc_av_cb_t;

typedef struct {
    bt_bdaddr_t target_bda;
    uint16_t uuid;
} btc_av_connect_req_t;

typedef struct {
    bt_bdaddr_t target_bda;
} btc_av_disconn_req_t;

/* Profile-wide state. Local SEP capabilities are advertised the same way on
 * each link; the negotiated codec of a link stays in that connection's
 * codec_info. active_idx is the connection whose media is rendered. */
typedef struct {
    int service_id;
    int active_idx;
    BOOLEAN disabling;      /* TRUE once BTA has been asked to disable AV */
#if (BTC_AV_EXT_CODEC == TRUE)
#if A2D_DYNAMIC_MEMORY == FALSE
    tBTC_AV_CODEC_INFO codec_caps[BTA_AV_MAX_SEPS];
#else
    tBTC_AV_CODEC_INFO *codec_caps;
#endif
#endif
#if BTC_AV_SRC_INCLUDED
    tBTC_AV_CODEC_INFO pref_mcc;
#endif
} btc_av_common_t;

/*****************************************************************************
**  Static variables
******************************************************************************/

#if A2D_DYNAMIC_MEMORY == FALSE
static btc_av_cb_t btc_av_cb_inst[BTC_AV_MAX_CONN] = {0};
#define btc_av_cb_arr   btc_av_cb_inst
#define btc_av_cb_allocated()   (TRUE)
#else
static btc_av_cb_t *btc_av_cb_ptr = NULL;
#define btc_av_cb_arr   btc_av_cb_ptr
#define btc_av_cb_allocated()   (btc_av_cb_ptr != NULL)
#endif ///A2D_DYNAMIC_MEMORY == FALSE

static btc_av_common_t btc_av_common = {
    .active_idx = BTC_AV_IDX_INVALID,
};

#define btc_av_cb_idx(i)    (&btc_av_cb_arr[(i)])
/* the first control block, it always exists when A2DP is initialized */
#define btc_av_cb_first()   btc_av_cb_idx(0)
/* shorthand for the source role, which never uses more than one connection */
#define btc_av_cb           (*btc_av_cb_first())

/* The control block may be released at any time by the deinit procedure, while BTA
 * and the application can still push events in. Dereferencing it is only safe once
 * both the block itself and its state machine are there. */
#define btc_av_is_alive()   (btc_av_cb_allocated() && (btc_av_cb_first()->sm_handle != NULL))

#if (BTC_AV_EXT_CODEC == TRUE)
/* Configuration of the source stream, for the audio data path. Application tasks read it under
 * its own lock: the stack's global lock may be held while vendor codec callbacks run. */
static osi_mutex_t btc_av_src_cfg_lock;             /* created once, kept */
static tBTC_AV_CODEC_INFO btc_av_src_cfg;           /* id BTC_AV_CODEC_NONE: no stream */
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
static BOOLEAN btc_av_src_no_rtp_hdr;               /* the started stream goes without the RTP header */
#endif

/* p_codec NULL: the stream is gone */
static void btc_av_src_cfg_set(const UINT8 *p_codec)
{
    if (btc_av_src_cfg_lock == NULL) {
        return;
    }
    osi_mutex_lock(&btc_av_src_cfg_lock, OSI_MUTEX_MAX_TIMEOUT);
    if (p_codec != NULL) {
        btc_av_src_cfg.id = p_codec[BTA_AV_CODEC_TYPE_IDX];
        memcpy(btc_av_src_cfg.info, p_codec, AVDT_CODEC_SIZE);
    } else {
        btc_av_src_cfg.id = BTC_AV_CODEC_NONE;
    }
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    /* set again when this configuration's stream starts */
    btc_av_src_no_rtp_hdr = FALSE;
#endif
    osi_mutex_unlock(&btc_av_src_cfg_lock);
}

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
void btc_av_src_cfg_set_no_rtp_hdr(BOOLEAN no_rtp_hdr)
{
    if (btc_av_src_cfg_lock == NULL) {
        return;
    }
    osi_mutex_lock(&btc_av_src_cfg_lock, OSI_MUTEX_MAX_TIMEOUT);
    btc_av_src_no_rtp_hdr = no_rtp_hdr;
    osi_mutex_unlock(&btc_av_src_cfg_lock);
}

static BOOLEAN btc_av_src_cfg_no_rtp_hdr(void)
{
    BOOLEAN no_rtp_hdr = FALSE;

    if (btc_av_src_cfg_lock != NULL) {
        osi_mutex_lock(&btc_av_src_cfg_lock, OSI_MUTEX_MAX_TIMEOUT);
        no_rtp_hdr = btc_av_src_no_rtp_hdr;
        osi_mutex_unlock(&btc_av_src_cfg_lock);
    }
    return no_rtp_hdr;
}
#endif

/* The codec the audio data path uses: the source stream's; id BTC_AV_CODEC_NONE without a stream,
 * so that a buffer is never sent with another codec's layout */
static void btc_av_src_cfg_get(tBTC_AV_CODEC_INFO *p_info)
{
    if (btc_av_src_cfg_lock == NULL) {
        /* A2DP source never initialized */
        p_info->id = BTC_AV_CODEC_NONE;
        return;
    }
    osi_mutex_lock(&btc_av_src_cfg_lock, OSI_MUTEX_MAX_TIMEOUT);
    *p_info = btc_av_src_cfg;
    osi_mutex_unlock(&btc_av_src_cfg_lock);
}
#endif

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
static const esp_a2d_vendor_codec_ops_t *btc_av_vendor_ops;
#endif

/* both interface and media task needs to be ready to alloc incoming request */
#define CHECK_BTAV_INIT() do \
{ \
    if (!btc_av_is_alive()) { \
        BTC_TRACE_WARNING("%s: A2DP is not initialized\n", __FUNCTION__); \
        return; \
    } \
} while (0)

#define CHECK_BTAV_INIT_STATUS() do \
{ \
    if (!btc_av_is_alive()) { \
        BTC_TRACE_WARNING("%s: A2DP is not initialized\n", __FUNCTION__); \
        return BT_STATUS_NOT_READY; \
    } \
} while (0)


/* Helper macro to avoid code duplication in the state machine handlers */
#define CHECK_RC_EVENT(e, d) \
    case BTA_AV_RC_OPEN_EVT: \
    case BTA_AV_RC_CLOSE_EVT: \
    case BTA_AV_REMOTE_CMD_EVT: \
    case BTA_AV_VENDOR_CMD_EVT: \
    case BTA_AV_META_MSG_EVT: \
    case BTA_AV_RC_FEAT_EVT: \
    case BTA_AV_REMOTE_RSP_EVT: \
    case BTA_AV_CA_STATUS_EVT: \
    case BTA_AV_CA_DATA_EVT: \
    { \
         btc_rc_handler(e, d);\
    }break; \

static BOOLEAN btc_av_state_idle_handler(btc_sm_event_t event, void *data, void *user_data);
static BOOLEAN btc_av_state_opening_handler(btc_sm_event_t event, void *data, void *user_data);
static BOOLEAN btc_av_state_opened_handler(btc_sm_event_t event, void *data, void *user_data);
static BOOLEAN btc_av_state_started_handler(btc_sm_event_t event, void *data, void *user_data);
static BOOLEAN btc_av_state_closing_handler(btc_sm_event_t event, void *data, void *user_data);
static void clean_up(void);
static BOOLEAN btc_a2d_is_deinit_ongoing(void);
static void btc_a2d_drop_queued_connect(void);
static void btc_a2d_advance_queued_connect(btc_av_cb_t *p_cb);
#if BTC_AV_SINK_INCLUDED || BTC_AV_SRC_INCLUDED
static void btc_a2d_request_teardown(UINT8 rc_peer_sep);
#endif

#if BTC_AV_SRC_INCLUDED
static bt_status_t btc_a2d_src_init(void);
static void btc_a2d_src_set_pref_mcc(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_mcc_t *pref_mcc);
static bt_status_t btc_a2d_src_connect(bt_bdaddr_t *remote_bda);
static void btc_a2d_src_deinit(void);
#endif /* BTC_AV_SRC_INCLUDED */

#if BTC_AV_SINK_INCLUDED
static bt_status_t btc_a2d_sink_init(void);
static bt_status_t btc_a2d_sink_connect(bt_bdaddr_t *remote_bda);
static void btc_a2d_sink_set_delay_value(UINT16 delay_value);
static void btc_a2d_sink_get_delay_value(void);
static void btc_a2d_sink_deinit(void);
#endif /* BTC_AV_SINK_INCLUDED */

static const btc_sm_handler_t btc_av_state_handlers[] = {
    btc_av_state_idle_handler,
    btc_av_state_opening_handler,
    btc_av_state_opened_handler,
    btc_av_state_started_handler,
    btc_av_state_closing_handler
};

static void btc_av_event_free_data(btc_msg_t *msg);

/*************************************************************************
** Extern functions
*************************************************************************/

extern tBTA_AV_CO_FUNCTS bta_av_a2d_cos;
extern tBTA_AVRC_CO_FUNCTS bta_avrc_cos;
extern tA2D_SBC_CIE btc_av_sbc_default_config;
extern tA2D_M24_CIE btc_av_m24_default_config;
/*****************************************************************************
** Local helper functions
******************************************************************************/
static inline void btc_a2d_cb_to_app(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    esp_a2d_cb_t btc_a2d_cb = (esp_a2d_cb_t)btc_profile_cb_get(BTC_PID_A2DP);
    if (btc_a2d_cb) {
        btc_a2d_cb(event, param);
    }
}

UNUSED_ATTR static const char *dump_av_sm_state_name(btc_av_state_t state)
{
    switch (state) {
        CASE_RETURN_STR(BTC_AV_STATE_IDLE)
        CASE_RETURN_STR(BTC_AV_STATE_OPENING)
        CASE_RETURN_STR(BTC_AV_STATE_OPENED)
        CASE_RETURN_STR(BTC_AV_STATE_STARTED)
        CASE_RETURN_STR(BTC_AV_STATE_CLOSING)
    default: return "UNKNOWN_STATE";
    }
}

UNUSED_ATTR static const char *dump_av_sm_event_name(btc_av_sm_event_t event)
{
    switch ((int)event) {
        CASE_RETURN_STR(BTA_AV_ENABLE_EVT)
        CASE_RETURN_STR(BTA_AV_REGISTER_EVT)
        CASE_RETURN_STR(BTA_AV_OPEN_EVT)
        CASE_RETURN_STR(BTA_AV_CLOSE_EVT)
        CASE_RETURN_STR(BTA_AV_START_EVT)
        CASE_RETURN_STR(BTA_AV_STOP_EVT)
        CASE_RETURN_STR(BTA_AV_PROTECT_REQ_EVT)
        CASE_RETURN_STR(BTA_AV_PROTECT_RSP_EVT)
        CASE_RETURN_STR(BTA_AV_RC_OPEN_EVT)
        CASE_RETURN_STR(BTA_AV_RC_CLOSE_EVT)
        CASE_RETURN_STR(BTA_AV_REMOTE_CMD_EVT)
        CASE_RETURN_STR(BTA_AV_REMOTE_RSP_EVT)
        CASE_RETURN_STR(BTA_AV_VENDOR_CMD_EVT)
        CASE_RETURN_STR(BTA_AV_VENDOR_RSP_EVT)
        CASE_RETURN_STR(BTA_AV_RECONFIG_EVT)
        CASE_RETURN_STR(BTA_AV_SUSPEND_EVT)
        CASE_RETURN_STR(BTA_AV_PENDING_EVT)
        CASE_RETURN_STR(BTA_AV_INCOMING_CFG_EVT)
        CASE_RETURN_STR(BTA_AV_META_MSG_EVT)
        CASE_RETURN_STR(BTA_AV_REJECT_EVT)
        CASE_RETURN_STR(BTA_AV_RC_FEAT_EVT)
        CASE_RETURN_STR(BTA_AV_DISABLE_EVT)
        CASE_RETURN_STR(BTC_SM_ENTER_EVT)
        CASE_RETURN_STR(BTC_SM_EXIT_EVT)
        CASE_RETURN_STR(BTC_AV_CONNECT_REQ_EVT)
        CASE_RETURN_STR(BTC_AV_DISCONNECT_REQ_EVT)
        CASE_RETURN_STR(BTC_AV_START_STREAM_REQ_EVT)
        CASE_RETURN_STR(BTC_AV_SUSPEND_STREAM_REQ_EVT)
        CASE_RETURN_STR(BTC_AV_CONFIG_EVT)
    default: return "UNKNOWN_EVENT";
    }
}

/****************************************************************************
**  Local helper functions
*****************************************************************************/
#if BTC_AV_SRC_INCLUDED
/*******************************************************************************
**
** Function         btc_initiate_av_open_tmr_hdlr
**
** Description      Timer to trigger AV open if the remote headset establishes
**                  RC connection w/o AV connection. The timer is needed to IOP
**                  with headsets that do establish AV after RC connection.
**
** Returns          void
**
*******************************************************************************/
static void btc_initiate_av_open_tmr_hdlr(void *arg)
{
    UNUSED(arg);
    BD_ADDR peer_addr;
    btc_av_connect_req_t connect_req;
    /* is there at least one RC connection - There should be */
    if (btc_rc_get_connected_peer(peer_addr)) {
        BTC_TRACE_DEBUG("%s Issuing connect to the remote RC peer", __FUNCTION__);
        /* In case of AVRCP connection request, we will initiate SRC connection */
        memcpy(connect_req.target_bda.address, peer_addr, sizeof(bt_bdaddr_t));
        connect_req.uuid = UUID_SERVCLASS_AUDIO_SOURCE;
        btc_dispatch_sm_event(BTC_AV_CONNECT_REQ_EVT, &connect_req, sizeof(btc_av_connect_req_t));
    } else {
        BTC_TRACE_ERROR("%s No connected RC peers", __FUNCTION__);
    }
}

void btc_av_report_all_snk_codec_caps(tBTA_AV_HNDL hndl, esp_a2d_sep_mcc_t *sep_mcc, UINT8 sep_num)
{
    esp_a2d_cb_param_t param;

    if (sep_mcc == NULL || sep_num == 0) {
        return;
    }
    memset(&param, 0, sizeof(param));
    param.a2d_report_snk_all_codec_caps_stat.conn_hdl = hndl;
    param.a2d_report_snk_all_codec_caps_stat.sep_mcc = sep_mcc;
    param.a2d_report_snk_all_codec_caps_stat.sep_num = sep_num;
    btc_a2d_cb_to_app(ESP_A2D_REPORT_SNK_ALL_CODEC_CAPS_EVT, &param);
}
#endif /* BTC_AV_SRC_INCLUDED */

/*****************************************************************************
**  Static functions
******************************************************************************/

/*******************************************************************************
**
** Function         btc_av_find_cb_by_hndl
**
** Description      Look up the control block owning the given BTA AV handle
**
** Returns          Pointer to the control block, NULL if not found
**
*******************************************************************************/
static btc_av_cb_t *btc_av_find_cb_by_hndl(tBTA_AV_HNDL hndl)
{
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return NULL;
    }
#endif
    for (int i = 0; i < BTC_AV_MAX_CONN; i++) {
        if (btc_av_cb_idx(i)->sm_handle != NULL && btc_av_cb_idx(i)->bta_handle == hndl) {
            return btc_av_cb_idx(i);
        }
    }
    return NULL;
}

/*******************************************************************************
**
** Function         btc_av_find_cb_by_addr
**
** Description      Look up the control block currently bound to a peer address
**
** Returns          Pointer to the control block, NULL if not found
**
*******************************************************************************/
static btc_av_cb_t *btc_av_find_cb_by_addr(const bt_bdaddr_t *bd_addr)
{
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return NULL;
    }
#endif
    if (bd_addr == NULL) {
        return NULL;
    }
    for (int i = 0; i < BTC_AV_MAX_CONN; i++) {
        btc_av_cb_t *p_cb = btc_av_cb_idx(i);
        if (p_cb->sm_handle == NULL) {
            continue;
        }
        if (btc_sm_get_state(p_cb->sm_handle) != BTC_AV_STATE_IDLE &&
                memcmp(&p_cb->peer_bda, bd_addr, sizeof(bt_bdaddr_t)) == 0) {
            return p_cb;
        }
    }
    return NULL;
}

/*******************************************************************************
**
** Function         btc_av_acquire_cb
**
** Description      Get the control block handling this peer, allocating an idle
**                  one when the peer is not connected yet.
**
** Returns          Pointer to the control block, NULL when all are in use
**
*******************************************************************************/
static btc_av_cb_t *btc_av_acquire_cb(const bt_bdaddr_t *bd_addr)
{
    btc_av_cb_t *p_cb = btc_av_find_cb_by_addr(bd_addr);

    if (p_cb != NULL) {
        return p_cb;
    }
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return NULL;
    }
#endif
    for (int i = 0; i < BTC_AV_MAX_CONN; i++) {
        p_cb = btc_av_cb_idx(i);
        if (p_cb->sm_handle != NULL && btc_sm_get_state(p_cb->sm_handle) == BTC_AV_STATE_IDLE) {
            return p_cb;
        }
    }
    return NULL;
}

/*******************************************************************************
**
** Function         btc_av_active_cb
**
** Description      Get the control block whose stream is currently rendered
**
** Returns          Pointer to the control block, NULL when no stream is active
**
*******************************************************************************/
static btc_av_cb_t *btc_av_active_cb(void)
{
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return NULL;
    }
#endif
    if (btc_av_common.active_idx < 0 || btc_av_common.active_idx >= BTC_AV_MAX_CONN) {
        return NULL;
    }
    return btc_av_cb_idx(btc_av_common.active_idx);
}

/*******************************************************************************
**
** Function         btc_av_any_connected_cb
**
** Description      Get a control block that has an open connection, preferring
**                  the active one. Used to keep the legacy single connection
**                  APIs working when the application does not track devices.
**
** Returns          Pointer to the control block, NULL when nothing is connected
**
*******************************************************************************/
static btc_av_cb_t *btc_av_any_connected_cb(void)
{
    btc_av_cb_t *p_cb = btc_av_active_cb();

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return NULL;
    }
#endif
    if (p_cb != NULL) {
        return p_cb;
    }
    for (int i = 0; i < BTC_AV_MAX_CONN; i++) {
        p_cb = btc_av_cb_idx(i);
        if (p_cb->sm_handle == NULL) {
            continue;
        }
        btc_sm_state_t state = btc_sm_get_state(p_cb->sm_handle);
        if (state == BTC_AV_STATE_OPENED || state == BTC_AV_STATE_STARTED) {
            return p_cb;
        }
    }
    return NULL;
}

static void btc_report_connection_state(btc_av_cb_t *p_cb, esp_a2d_connection_state_t state,
                                        bt_bdaddr_t *bd_addr, uint16_t mtu, int disc_rsn)
{
    // todo: add callback for SRC
    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));

    param.conn_stat.state = state;
    if (bd_addr) {
        memcpy(param.conn_stat.remote_bda, bd_addr, sizeof(esp_bd_addr_t));
        if (p_cb != NULL && memcmp(bd_addr, &(p_cb->peer_bda), sizeof(bt_bdaddr_t)) == 0) {
            param.conn_stat.conn_hdl = p_cb->bta_handle;
        }
    }
    if (state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
        param.conn_stat.audio_mtu = mtu;
        if (p_cb != NULL) {
            p_cb->mtu = mtu;
        }
    }
    else if (state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
        param.conn_stat.disc_rsn = (disc_rsn == 0) ? ESP_A2D_DISC_RSN_NORMAL :
                                   ESP_A2D_DISC_RSN_ABNORMAL;
    }
    btc_a2d_cb_to_app(ESP_A2D_CONNECTION_STATE_EVT, &param);
}

static void btc_report_audio_state(btc_av_cb_t *p_cb, esp_a2d_audio_state_t state, bt_bdaddr_t *bd_addr)
{
    // todo: add callback for SRC
    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));

    param.audio_stat.state = state;
    if (bd_addr) {
        memcpy(param.audio_stat.remote_bda, bd_addr, sizeof(esp_bd_addr_t));
        if (p_cb != NULL && memcmp(bd_addr, &(p_cb->peer_bda), sizeof(bt_bdaddr_t)) == 0) {
            param.audio_stat.conn_hdl = p_cb->bta_handle;
        }
    }
    btc_a2d_cb_to_app(ESP_A2D_AUDIO_STATE_EVT, &param);
}

#if BTC_AV_SINK_INCLUDED
/*******************************************************************************
**
** Function         btc_av_connected_count
**
** Description      Number of sink links that are up (opened or started).
**
** Returns          The number of connections
**
*******************************************************************************/
static int btc_av_connected_count(void)
{
    int count = 0;

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return 0;
    }
#endif
    for (int i = 0; i < BTC_AV_MAX_CONN; i++) {
        btc_av_cb_t *p_cb = btc_av_cb_idx(i);
        btc_sm_state_t state;

        if (p_cb->sm_handle == NULL) {
            continue;
        }
        state = btc_sm_get_state(p_cb->sm_handle);
        if (state == BTC_AV_STATE_OPENED || state == BTC_AV_STATE_STARTED) {
            count++;
        }
    }
    return count;
}

/*******************************************************************************
**
** Function         btc_av_report_active_device
**
** Description      Tell the application which peer is selected for rendering.
**                  A NULL control block means no peer is selected any more.
**                  Unsolicited reports (stream start/stop) are skipped while
**                  only one sink link is up; get/set replies always go out.
**
** Returns          void
**
*******************************************************************************/
static void btc_av_report_active_device(btc_av_cb_t *p_cb, BOOLEAN force)
{
    esp_a2d_cb_param_t param;

    if (!force && btc_av_connected_count() < 2) {
        return;
    }

    memset(&param, 0, sizeof(esp_a2d_cb_param_t));
    if (p_cb != NULL) {
        memcpy(param.a2d_snk_active_device.remote_bda, &p_cb->peer_bda, sizeof(esp_bd_addr_t));
        param.a2d_snk_active_device.conn_hdl = p_cb->bta_handle;
        param.a2d_snk_active_device.active = true;
    }
    param.a2d_snk_active_device.status = ESP_BT_STATUS_SUCCESS;
    btc_a2d_cb_to_app(ESP_A2D_SNK_ACTIVE_DEVICE_EVT, &param);
}

/*******************************************************************************
**
** Function         btc_av_set_active
**
** Description      Make the given connection the one whose media stream is
**                  decoded and rendered. The shared decoder is re-configured
**                  with the codec of the new active connection and the receive
**                  path is unblocked. Passing NULL clears the active stream.
**
** Returns          void
**
*******************************************************************************/
static void btc_av_set_active(btc_av_cb_t *p_cb, BOOLEAN force)
{
    int new_idx = (p_cb != NULL) ? (int)p_cb->idx : BTC_AV_IDX_INVALID;

    if (new_idx == btc_av_common.active_idx) {
        return;
    }

    btc_av_common.active_idx = new_idx;

    if (p_cb == NULL) {
        btc_a2dp_sink_set_rx_flush(TRUE);
        BTC_TRACE_DEBUG("no active a2dp sink stream");
    } else {
#if (BTC_AV_EXT_CODEC == FALSE)
        if (p_cb->codec_info_valid) {
            btc_a2dp_sink_reset_decoder(p_cb->codec_info);
        }
#endif
#if (BTC_AV_EXT_CODEC == TRUE)
        if (p_cb->sm_handle != NULL &&
                btc_sm_get_state(p_cb->sm_handle) == BTC_AV_STATE_STARTED) {
            btc_a2dp_control_set_datachnl_stat(TRUE);
        }
#endif
        btc_a2dp_sink_set_rx_flush(FALSE);
        BTC_TRACE_DEBUG("active a2dp sink stream is h:0x%x", p_cb->bta_handle);
    }
    btc_av_report_active_device(p_cb, force);
}

/*******************************************************************************
**
** Function         btc_av_mark_displaced
**
** Description      Remember when a peer was forced off the rendered path so a
**                  quick spurious re-Start can be suppressed.
**
** Returns          void
**
*******************************************************************************/
static void btc_av_mark_displaced(btc_av_cb_t *p_cb)
{
    if (p_cb == NULL) {
        return;
    }
    p_cb->displace_ms = osi_time_get_os_boottime_ms();
    if (p_cb->displace_ms == 0) {
        p_cb->displace_ms = 1;
    }
}

/*******************************************************************************
**
** Function         btc_av_in_displace_cooldown
**
** Description      TRUE when this peer was displaced recently enough that its
**                  Start should not steal the rendered path back.
**
** Returns          BOOLEAN
**
*******************************************************************************/
static BOOLEAN btc_av_in_displace_cooldown(btc_av_cb_t *p_cb)
{
    UINT32 now;
    UINT32 elapsed;

    if (p_cb == NULL || p_cb->displace_ms == 0) {
        return FALSE;
    }
    now = osi_time_get_os_boottime_ms();
    elapsed = now - p_cb->displace_ms;
    return (elapsed < BTC_AV_DISPLACE_COOLDOWN_MS);
}

/*******************************************************************************
**
** Function         btc_av_suspend_stream
**
** Description      Ask a started peer to stop sending media: AVRCP Pause (when
**                  CT is available) plus a local AVDT Suspend. The peer stays
**                  connected so it can resume later without reconnecting.
**
** Returns          void
**
*******************************************************************************/
static void btc_av_suspend_stream(btc_av_cb_t *p_cb)
{
    if (p_cb == NULL || p_cb->sm_handle == NULL) {
        return;
    }
    if (btc_sm_get_state(p_cb->sm_handle) != BTC_AV_STATE_STARTED) {
        return;
    }
    btc_av_mark_displaced(p_cb);
    /* Prefer Pause so the phone UI also stops; Suspend stops the RF stream.
     * Some phones still bounce with a Start after this pair of commands — the
     * displace cooldown in btc_av_arbitrate_on_start absorbs that. */
    btc_rc_pause_peer(p_cb->peer_bda.address);
    btc_sm_dispatch(p_cb->sm_handle, BTC_AV_SUSPEND_STREAM_REQ_EVT, NULL);
}

/*******************************************************************************
**
** Function         btc_av_take_over_active
**
** Description      Make p_cb the rendered stream and suspend the previously
**                  active one. Switching the active index first prevents the
**                  subsequent Suspend path from clearing the new active via
**                  btc_av_arbitrate_on_stop.
**
** Returns          void
**
*******************************************************************************/
static void btc_av_take_over_active(btc_av_cb_t *p_cb, BOOLEAN force)
{
    btc_av_cb_t *p_prev = btc_av_active_cb();

    if (p_cb == NULL || p_prev == p_cb) {
        return;
    }

    if (p_prev != NULL) {
        BTC_TRACE_WARNING("h:0x%x takes over from h:0x%x, suspending previous",
                          p_cb->bta_handle, p_prev->bta_handle);
        /* drop whatever is still queued from the stream being displaced */
        btc_a2dp_sink_set_rx_flush(TRUE);
        btc_a2dp_on_stopped(NULL);
#if BTC_A2DP_AUDIO_STATS
        btc_a2dp_audio_stats_stop(p_prev->bta_handle);
#endif
        btc_av_common.active_idx = BTC_AV_IDX_INVALID;
    }
    p_cb->displace_ms = 0;
    btc_av_set_active(p_cb, force);

    if (p_prev != NULL) {
        btc_av_suspend_stream(p_prev);
    }
}

/*******************************************************************************
**
** Function         btc_av_arbitrate_on_start
**
** Description      A stream just started. The most recently started source
**                  becomes the rendered one; any previously active source is
**                  suspended so it stops sending media over the air. Keeping
**                  both streams STARTED would contend for ACL bandwidth and
**                  cause audible glitches on the rendered path.
**
** Returns          TRUE when this Start is accepted and the SM may enter
**                  STARTED. FALSE when the Start is suppressed: the caller
**                  must stay in OPENED and must not report AUDIO_STATE_STARTED.
**
*******************************************************************************/
static BOOLEAN btc_av_arbitrate_on_start(btc_av_cb_t *p_cb)
{
    btc_av_cb_t *p_active = btc_av_active_cb();

    /* Hold the rendered path when:
     * - this peer was just displaced and is bouncing with a quick re-Start, or
     * - the application selected another connected peer that has not started
     *   yet. */
    if (p_active != NULL && p_active != p_cb &&
            (btc_av_in_displace_cooldown(p_cb) ||
             btc_sm_get_state(p_active->sm_handle) != BTC_AV_STATE_STARTED)) {
        BTC_TRACE_WARNING("h:0x%x start suppressed, re-suspending; active stays h:0x%x",
                          p_cb->bta_handle, p_active->bta_handle);
        btc_av_mark_displaced(p_cb);
        p_cb->flags |= BTC_AV_FLAG_LOCAL_SUSPEND_PENDING;
        p_cb->flags &= ~BTC_AV_FLAG_REMOTE_SUSPEND;
        BTA_AvStopByHndl(p_cb->bta_handle, TRUE);
        return FALSE;
    }

    if (p_active == NULL || p_active == p_cb) {
        p_cb->displace_ms = 0;
        btc_av_set_active(p_cb, FALSE);
    } else {
        btc_av_take_over_active(p_cb, FALSE);
    }
    return TRUE;
}

/*******************************************************************************
**
** Function         btc_av_arbitrate_on_stop
**
** Description      A stream stopped, was suspended or got closed. When it was
**                  the rendered one, hand the audio path over to another stream
**                  that is still started, so that it can be heard without having
**                  to reconnect.
**
** Returns          void
**
*******************************************************************************/
static void btc_av_arbitrate_on_stop(btc_av_cb_t *p_cb)
{
    if (btc_av_common.active_idx != (int)p_cb->idx) {
        return;
    }

    /* drop whatever is still queued from the stream that just went away */
    btc_a2dp_sink_set_rx_flush(TRUE);
    btc_a2dp_on_stopped(NULL);
    btc_av_common.active_idx = BTC_AV_IDX_INVALID;

    for (int i = 0; i < BTC_AV_MAX_CONN; i++) {
        btc_av_cb_t *p_other = btc_av_cb_idx(i);
        if (p_other == p_cb || p_other->sm_handle == NULL) {
            continue;
        }
        if (btc_sm_get_state(p_other->sm_handle) == BTC_AV_STATE_STARTED) {
            btc_av_set_active(p_other, FALSE);
            return;
        }
    }
    btc_av_report_active_device(NULL, FALSE);
}
#endif /* BTC_AV_SINK_INCLUDED */

/*******************************************************************************
**
** Function         btc_av_close_rc_if_needed
**
** Description      Tear down the AVRCP session of this A2DP peer. The close
**                  API needs the RC handle, not the stream handle.
**
** Returns          void
**
*******************************************************************************/
static void btc_av_close_rc_if_needed(btc_av_cb_t *p_cb)
{
    if (p_cb == NULL || g_av_with_rc != true) {
        return;
    }
    btc_rc_close_peer(p_cb->peer_bda.address);
}

/*****************************************************************************
**
** Function     btc_av_state_idle_handler
**
** Description  State managing disconnected AV link
**
** Returns      TRUE if event was processed, FALSE otherwise
**
*******************************************************************************/

static BOOLEAN btc_av_state_idle_handler(btc_sm_event_t event, void *p_data, void *user_data)
{
    btc_av_cb_t *p_cb = (btc_av_cb_t *)user_data;
    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));

    BTC_TRACE_DEBUG("idx %d event: %s flags %x\n", p_cb->idx,
              dump_av_sm_event_name(event), p_cb->flags);

    switch (event) {
    case BTC_SM_ENTER_EVT:
        /* clear the peer_bda */
        memset(&p_cb->peer_bda, 0, sizeof(bt_bdaddr_t));
        p_cb->flags = 0;
        p_cb->edr = 0;
#if BTC_AV_SINK_INCLUDED
        p_cb->codec_info_valid = FALSE;
        p_cb->displace_ms = 0;
#endif
        /* The media path is shared: only tear it down when this connection
         * owned it. Skip that during deinit; clean_up releases the path. */
        if (!btc_a2d_is_deinit_ongoing() &&
                (btc_av_common.active_idx == BTC_AV_IDX_INVALID ||
                 btc_av_common.active_idx == (int)p_cb->idx)) {
            btc_a2dp_on_idle();
#if (BTC_AV_EXT_CODEC == TRUE)
            btc_av_src_cfg_set(NULL);
#endif
        }
        break;

    case BTC_SM_EXIT_EVT:
        break;

    case BTA_AV_DISABLE_EVT:
        /* Releases every state machine. Nothing after the switch uses them. */
        clean_up();
        break;

    case BTA_AV_ENABLE_EVT:
        break;

    case BTA_AV_REGISTER_EVT:
        /* p_cb was chosen by hdi decoded from hndl (see btc_av_route_cb_event) */
        p_cb->bta_handle = ((tBTA_AV *)p_data)->registr.hndl;
        break;
    case BTA_AV_SEP_REG_EVT:
        param.a2d_sep_reg_stat.seid = ((tBTA_AV *)p_data)->sep_reg.seid;
        param.a2d_sep_reg_stat.reg_state = (((tBTA_AV *)p_data)->sep_reg.reg_state == BTA_AV_SUCCESS) ? ESP_A2D_SEP_REG_SUCCESS :
                                           ESP_A2D_SEP_REG_FAIL;
        btc_a2d_cb_to_app(ESP_A2D_SEP_REG_STATE_EVT, &param);
        break;

    case BTA_AV_PENDING_EVT:
    case BTC_AV_CONNECT_REQ_EVT: {
        if (btc_a2d_is_deinit_ongoing()) {
            BTC_TRACE_WARNING("%s: drop connect request while deinit is ongoing", __func__);
            if (event == BTC_AV_CONNECT_REQ_EVT) {
                btc_a2d_drop_queued_connect();
            } else {
                BTA_AvDisconnect(((tBTA_AV *)p_data)->pend.bd_addr);
            }
            break;
        }
        if (event == BTC_AV_CONNECT_REQ_EVT) {
            memcpy(&p_cb->peer_bda, &((btc_av_connect_req_t *)p_data)->target_bda,
                   sizeof(bt_bdaddr_t));
            if (g_av_with_rc) {
                BTA_AvOpen(p_cb->peer_bda.address, p_cb->bta_handle,
                        TRUE, BTA_SEC_AUTHENTICATE, ((btc_av_connect_req_t *)p_data)->uuid);
            } else {
                BTA_AvOpen(p_cb->peer_bda.address, p_cb->bta_handle,
                        FALSE, BTA_SEC_AUTHENTICATE, ((btc_av_connect_req_t *)p_data)->uuid);
            }
        } else if (event == BTA_AV_PENDING_EVT) {
            bdcpy(p_cb->peer_bda.address, ((tBTA_AV *)p_data)->pend.bd_addr);
            UINT16 uuid = (btc_av_common.service_id == BTA_A2DP_SOURCE_SERVICE_ID) ? UUID_SERVCLASS_AUDIO_SOURCE :
                UUID_SERVCLASS_AUDIO_SINK;
            if (g_av_with_rc) {
                BTA_AvOpen(p_cb->peer_bda.address, p_cb->bta_handle,
                        TRUE, BTA_SEC_AUTHENTICATE, uuid);
            } else {
                BTA_AvOpen(p_cb->peer_bda.address, p_cb->bta_handle,
                       FALSE, BTA_SEC_AUTHENTICATE, uuid);
            }
        }
        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_OPENING);
    } break;

    case BTA_AV_INCOMING_CFG_EVT: {
        if (btc_a2d_is_deinit_ongoing()) {
            BTC_TRACE_WARNING("%s: drop incoming config while deinit is ongoing", __func__);
            BTA_AvDisconnect(((tBTA_AV *)p_data)->incoming.bd_addr);
        } else {
            /* Upper layer notification that incoming CONFIG_IND was received while stream SSM was in INIT
             * and BTA force-switched to INCOMING. BTC should move to OPENING so upcoming CONFIG/OPEN/START
             * can be handled in the correct state, but MUST NOT call BTA_AvOpen() here to avoid
             * restarting discovery/open procedure while config is already in progress. */
            bdcpy(p_cb->peer_bda.address, ((tBTA_AV *)p_data)->incoming.bd_addr);
            btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_OPENING);
        }
        break;
    }

    case BTC_AV_DISCONNECT_REQ_EVT:
        BTC_TRACE_WARNING("No Link At All.");
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTED, &((btc_av_disconn_req_t *)p_data)->target_bda, 0, 0);
        break;

    case BTA_AV_RC_OPEN_EVT:
        /* IOP_FIX: Jabra 620 only does RC open without AV open whenever it connects. So
         * as per the AV WP, an AVRC connection cannot exist without an AV connection. Therefore,
         * we initiate an AV connection if an RC_OPEN_EVT is received when we are in AV_CLOSED state.
         * We initiate the AV connection after a small 3s timeout to avoid any collisions from the
         * headsets, as some headsets initiate the AVRC connection first and then
         * immediately initiate the AV connection
         *
         * TODO: We may need to do this only on an AVRCP Play. FixMe
         */
#if BTC_AV_SRC_INCLUDED
        /* Source-only IOP. Sink init leaves service_id as sink; starting this
         * timer there opens AVDTP as Audio Source and rejects a phone's SEPs. */
       if (btc_av_common.service_id == BTA_A2DP_SOURCE_SERVICE_ID) {
            BTC_TRACE_DEBUG("BTA_AV_RC_OPEN_EVT received w/o AV");
            if (p_cb->tle_av_open_on_rc) {
                osi_alarm_free(p_cb->tle_av_open_on_rc);
                p_cb->tle_av_open_on_rc = NULL;
            }
            p_cb->tle_av_open_on_rc = osi_alarm_new("AVconn", btc_initiate_av_open_tmr_hdlr, NULL, NULL);
            osi_alarm_set(p_cb->tle_av_open_on_rc, BTC_TIMEOUT_AV_OPEN_ON_RC_SECS * 1000);
        }
#endif /* BTC_AV_SRC_INCLUDED */
        btc_rc_handler(event, p_data);
        break;

    case BTA_AV_REMOTE_CMD_EVT:
    case BTA_AV_VENDOR_CMD_EVT:
    case BTA_AV_META_MSG_EVT:
    case BTA_AV_RC_FEAT_EVT:
    case BTA_AV_REMOTE_RSP_EVT:
    case BTA_AV_CA_STATUS_EVT:
    case BTA_AV_CA_DATA_EVT:
        btc_rc_handler(event, (tBTA_AV *)p_data);
        break;

    case BTA_AV_RC_CLOSE_EVT:
#if BTC_AV_SRC_INCLUDED
        if (p_cb->tle_av_open_on_rc) {
            osi_alarm_free(p_cb->tle_av_open_on_rc);
            p_cb->tle_av_open_on_rc = NULL;
        }
#endif /* BTC_AV_SRC_INCLUDED */
        btc_rc_handler(event, p_data);
        break;

    case BTA_AV_SNK_PSC_CFG_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_psc_cfg_stat.psc_mask = ((tBTA_AV *)p_data)->psc.psc_mask;
        btc_a2d_cb_to_app(ESP_A2D_SNK_PSC_CFG_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;
    case BTA_AV_SET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_set_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        param.a2d_set_delay_value_stat.set_state = ((tBTA_AV *)p_data)->delay.status;
        btc_a2d_cb_to_app(ESP_A2D_SNK_SET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;
    case BTA_AV_GET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_get_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        btc_a2d_cb_to_app(ESP_A2D_SNK_GET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    default:
        BTC_TRACE_WARNING("%s : unhandled event:%s\n", __FUNCTION__,
                 dump_av_sm_event_name(event));
        return FALSE;
    }

    return TRUE;
}
/*****************************************************************************
**
** Function        btc_av_state_opening_handler
**
** Description     Intermediate state managing events during establishment
**                 of avdtp channel
**
** Returns         TRUE if event was processed, FALSE otherwise
**
*******************************************************************************/

static BOOLEAN btc_av_state_opening_handler(btc_sm_event_t event, void *p_data, void *user_data)
{
    btc_av_cb_t *p_cb = (btc_av_cb_t *)user_data;
    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));

    BTC_TRACE_DEBUG("idx %d event: %s flags %x\n", p_cb->idx,
              dump_av_sm_event_name(event), p_cb->flags);

    switch (event) {
    case BTC_SM_ENTER_EVT:
        /* inform the application that we are entering connecting state */
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_CONNECTING, &(p_cb->peer_bda), 0, 0);
        break;

    case BTC_SM_EXIT_EVT:
        break;

    case BTA_AV_DISABLE_EVT:
        /* Releases every state machine. Nothing after the switch uses them. */
        clean_up();
        break;

    case BTA_AV_REJECT_EVT:
        BTC_TRACE_WARNING(" Received  BTA_AV_REJECT_EVT \n");
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTED, &(p_cb->peer_bda), 0, 0);
        /* Only the outgoing connect for this peer and profile owns the busy
         * queue head. An incoming setconfig reject does not match it. */
        btc_a2d_advance_queued_connect(p_cb);
        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_IDLE);
        break;

    case BTA_AV_CLOSE_EVT: {
        /* The link went down before the stream was opened, otherwise the state
         * machine would stay in opening and never reach idle again. */
        tBTA_AV_CLOSE *close = (tBTA_AV_CLOSE *)p_data;
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTED, &(p_cb->peer_bda), 0,
                                    close->disc_rsn);
        btc_a2d_advance_queued_connect(p_cb);
        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_IDLE);
        break;
    }

    case BTA_AV_OPEN_EVT: {
        tBTA_AV *p_bta_data = (tBTA_AV *)p_data;
        esp_a2d_connection_state_t conn_stat;
        btc_sm_state_t av_state;
        uint16_t mtu = 0;
        BTC_TRACE_DEBUG("status:%d, edr 0x%x, peer sep %d\n", p_bta_data->open.status,
                        p_bta_data->open.edr, p_bta_data->open.sep);

        if (p_bta_data->open.status == BTA_AV_SUCCESS) {
            p_cb->edr = p_bta_data->open.edr;
            p_cb->peer_sep = p_bta_data->open.sep;
            mtu = (p_bta_data->open.mtu > BTC_AV_AUDIO_MTU_RESERVE) ?
                  (p_bta_data->open.mtu - BTC_AV_AUDIO_MTU_RESERVE) : 0;
            conn_stat = ESP_A2D_CONNECTION_STATE_CONNECTED;
            av_state = BTC_AV_STATE_OPENED;
        } else {
            BTC_TRACE_WARNING("BTA_AV_OPEN_EVT::FAILED status: %d\n", p_bta_data->open.status);

            conn_stat = ESP_A2D_CONNECTION_STATE_DISCONNECTED;
            av_state = BTC_AV_STATE_IDLE;
        }
        /* inform the application of the event */
        btc_report_connection_state(p_cb, conn_stat, &(p_cb->peer_bda), mtu, 0);
        /* An incoming OPEN is not queued. Only retire the queue head when it
         * is the active outgoing request for this exact peer and profile. */
        btc_a2d_advance_queued_connect(p_cb);
        /* change state to open/idle based on the status */
        btc_sm_change_state(p_cb->sm_handle, av_state);

        if (p_bta_data->open.status == BTA_AV_SUCCESS && !btc_a2d_is_deinit_ongoing()) {
            if (p_cb->peer_sep == AVDT_TSEP_SRC) {
                /* Bring up AVRCP connection too if AVRC Initialized */
                if(g_av_with_rc) {
                    BTA_AvOpenRc(p_cb->bta_handle);
                } else {
                    BTC_TRACE_WARNING("AVRC not Init, not using it.");
                }
            } else if (p_cb->peer_sep == AVDT_TSEP_SNK) {
                /* For A2DP source, report sink codec capabilities after connection established */
                UINT8 codec_caps[AVDT_CODEC_SIZE];
                UINT8 codec_type;

                if (bta_av_co_get_peer_sink_caps(p_cb->bta_handle, codec_caps, &codec_type)) {
                    switch (codec_type) {
                        /* Currently only support SBC/AAC */
                        case BTA_AV_CODEC_SBC: {
                            param.a2d_report_snk_codec_caps_stat.conn_hdl = p_cb->bta_handle;
                            param.a2d_report_snk_codec_caps_stat.mcc.type = ESP_A2D_MCT_SBC;
                            memcpy(&param.a2d_report_snk_codec_caps_stat.mcc.cie, (uint8_t *)codec_caps + BTC_AV_SBC_CIE_OFFSET, BTC_AV_SBC_CIE_LEN);
                            btc_a2d_cb_to_app(ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT, &param);
                            break;
                        }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
                        case BTA_AV_CODEC_M24: {
                            param.a2d_report_snk_codec_caps_stat.conn_hdl = p_cb->bta_handle;
                            param.a2d_report_snk_codec_caps_stat.mcc.type = ESP_A2D_MCT_M24;
                            memcpy(&param.a2d_report_snk_codec_caps_stat.mcc.cie, (uint8_t *)codec_caps + BTC_AV_M24_CIE_OFFSET, BTC_AV_M24_CIE_LEN);
                            btc_a2d_cb_to_app(ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT, &param);
                            break;
                        }
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
                        case BTA_AV_CODEC_NON_A2DP: {
                            param.a2d_report_snk_codec_caps_stat.conn_hdl = p_cb->bta_handle;
                            btc_av_vendor_info_to_mcc(codec_caps, &param.a2d_report_snk_codec_caps_stat.mcc);
                            btc_a2d_cb_to_app(ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT, &param);
                            break;
                        }
#endif

                        default: {
                            BTC_TRACE_WARNING("Unsupported codec type %d", codec_type);
                            break;
                        }
                    }
                } else {
                    BTC_TRACE_WARNING("No sink capabilities available yet");
                }
            }
        }
    } break;

    case BTC_AV_CONFIG_EVT: {
        esp_a2d_cb_param_t param;
        memset(&param, 0, sizeof(esp_a2d_cb_param_t));
        param.audio_cfg.conn_hdl = p_cb->bta_handle;
        memcpy(param.audio_cfg.remote_bda, &p_cb->peer_bda, sizeof(esp_bd_addr_t));
        memcpy(&param.audio_cfg.mcc, &((btc_av_args_t *)p_data)->config.mcc, sizeof(esp_a2d_mcc_t));
        btc_a2d_cb_to_app(ESP_A2D_AUDIO_CFG_EVT, &param);
    } break;

    case BTC_AV_CONNECT_REQ_EVT: {
        /* This control block is already busy opening a link to this very device.
         * Requests targeting another device are routed to a free control block
         * before they reach the state machine. */
        if (btc_a2d_is_deinit_ongoing()) {
            btc_a2d_drop_queued_connect();
            break;
        }
        BTC_TRACE_DEBUG("Same device moved to Opening state, ignore Connect Req\n");
        btc_a2d_advance_queued_connect(p_cb);
        break;
    }

    case BTA_AV_PENDING_EVT:
        if (btc_a2d_is_deinit_ongoing()) {
            BTA_AvDisconnect(((tBTA_AV *)p_data)->pend.bd_addr);
        } else {
            BTC_TRACE_DEBUG("Same device moved to Opening state, ignore Pending Req\n");
        }
        break;

    CHECK_RC_EVENT(event, p_data);

    case BTA_AV_SNK_PSC_CFG_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_psc_cfg_stat.psc_mask = ((tBTA_AV *)p_data)->psc.psc_mask;
        btc_a2d_cb_to_app(ESP_A2D_SNK_PSC_CFG_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;
    case BTA_AV_SET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_set_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        param.a2d_set_delay_value_stat.set_state = ((tBTA_AV *)p_data)->delay.status;
        btc_a2d_cb_to_app(ESP_A2D_SNK_SET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTA_AV_GET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_get_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        btc_a2d_cb_to_app(ESP_A2D_SNK_GET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    default:
        BTC_TRACE_WARNING("%s : unhandled event:%s\n", __FUNCTION__, dump_av_sm_event_name(event));
        return FALSE;
    }
    return TRUE;
}


#if BTC_A2DP_AUDIO_STATS
static void btc_av_audio_stats_post(btc_av_cb_t *p_cb, bool reset)
{
    if (p_cb == NULL) {
        return;
    }
#if (BTC_AV_SRC_INCLUDED == TRUE) && (BTC_AV_EXT_CODEC == FALSE)
    if (p_cb->peer_sep == AVDT_TSEP_SNK) {
        if (reset) {
            btc_a2dp_source_audio_stats_reset(p_cb->bta_handle);
        } else {
            btc_a2dp_source_audio_stats_stop(p_cb->bta_handle);
        }
        return;
    }
#endif
#if (BTC_AV_SINK_INCLUDED == TRUE) && (BTC_AV_EXT_CODEC == FALSE)
    if (p_cb->peer_sep == AVDT_TSEP_SRC) {
        if (reset) {
            btc_a2dp_sink_audio_stats_reset(p_cb->bta_handle);
        } else {
            btc_a2dp_sink_audio_stats_stop(p_cb->bta_handle);
        }
        return;
    }
#endif
    if (reset) {
        btc_a2dp_audio_stats_reset(p_cb->bta_handle);
    } else {
        btc_a2dp_audio_stats_stop(p_cb->bta_handle);
    }
}
#endif /* BTC_A2DP_AUDIO_STATS */

/*****************************************************************************
**
** Function        btc_av_state_closing_handler
**
** Description     Intermediate state managing events during closing
**                 of avdtp channel
**
** Returns         TRUE if event was processed, FALSE otherwise
**
*******************************************************************************/

static BOOLEAN btc_av_state_closing_handler(btc_sm_event_t event, void *p_data, void *user_data)
{
    btc_av_cb_t *p_cb = (btc_av_cb_t *)user_data;
    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));

    BTC_TRACE_DEBUG("idx %d event: %s flags %x\n", p_cb->idx,
              dump_av_sm_event_name(event), p_cb->flags);

    switch (event) {
    case BTC_SM_ENTER_EVT:
#if BTC_A2DP_AUDIO_STATS
        btc_av_audio_stats_post(p_cb, false);
#endif
#if BTC_AV_SRC_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SNK) {
            /* immediately stop transmission of frames */
            btc_a2dp_source_set_tx_flush(TRUE);
            /* wait for audioflinger to stop a2dp */
        }
#endif /* BTC_AV_SRC_INCLUDED */
#if BTC_AV_SINK_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_arbitrate_on_stop(p_cb);
        }
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTA_AV_STOP_EVT:
#if BTC_AV_SRC_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SNK) {
            /* immediately flush any pending tx frames while suspend is pending */
            btc_a2dp_source_set_tx_flush(TRUE);
            btc_a2dp_on_stopped(NULL);
        }
#endif /* BTC_AV_SRC_INCLUDED */
#if BTC_AV_SINK_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_arbitrate_on_stop(p_cb);
        }
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTC_SM_EXIT_EVT:
        break;

    case BTA_AV_DISABLE_EVT:
        /* Releases every state machine. Nothing after the switch uses them. */
        clean_up();
        break;

    case BTA_AV_CLOSE_EVT: {
        tBTA_AV_CLOSE *close = (tBTA_AV_CLOSE *)p_data;
        /* inform the application that we are disconnecting */
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTED, &(p_cb->peer_bda), 0, close->disc_rsn);
        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_IDLE);
        break;
    }

    /* Handle the RC_CLOSE event for the cleanup */
    case BTA_AV_RC_CLOSE_EVT:
        btc_rc_handler(event, (tBTA_AV *)p_data);
        break;

    case BTA_AV_SNK_PSC_CFG_EVT:
        break;
    case BTA_AV_SET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_set_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        param.a2d_set_delay_value_stat.set_state = ((tBTA_AV *)p_data)->delay.status;
        btc_a2d_cb_to_app(ESP_A2D_SNK_SET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTA_AV_GET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_get_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        btc_a2d_cb_to_app(ESP_A2D_SNK_GET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTC_AV_CONNECT_REQ_EVT:
        /* Closing cannot take another open. The close is still in progress,
         * so the disconnect is reported once by BTA_AV_CLOSE_EVT. Only release
         * the busy queue head here. */
        btc_a2d_advance_queued_connect(p_cb);
        break;

    default:
        BTC_TRACE_WARNING("%s : unhandled event:%s\n", __FUNCTION__, dump_av_sm_event_name(event));
        return FALSE;
    }
    return TRUE;
}

/*****************************************************************************
**
** Function     btc_av_state_opened_handler
**
** Description  Handles AV events while AVDTP is in OPEN state
**
** Returns      TRUE if event was processed, FALSE otherwise
**
*******************************************************************************/
static BOOLEAN btc_av_state_opened_handler(btc_sm_event_t event, void *p_data, void *user_data)
{
    btc_av_cb_t *p_cb = (btc_av_cb_t *)user_data;
    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));
    tBTA_AV *p_av = (tBTA_AV *)p_data;

    BTC_TRACE_DEBUG("idx %d event: %s flags %x\n", p_cb->idx,
              dump_av_sm_event_name(event), p_cb->flags);

    if ( (event == BTA_AV_REMOTE_CMD_EVT) && (p_cb->flags & BTC_AV_FLAG_REMOTE_SUSPEND) &&
            (p_av->remote_cmd.rc_id == BTA_AV_RC_PLAY) ) {
        BTC_TRACE_DEBUG("%s: Resetting remote suspend flag on RC PLAY\n", __FUNCTION__);
        p_cb->flags &= ~BTC_AV_FLAG_REMOTE_SUSPEND;
    }

    switch (event) {
    case BTC_SM_ENTER_EVT:
        p_cb->flags &= ~BTC_AV_FLAG_PENDING_STOP;
        p_cb->flags &= ~BTC_AV_FLAG_PENDING_START;
        break;

    case BTC_SM_EXIT_EVT:
        p_cb->flags &= ~BTC_AV_FLAG_PENDING_START;
        break;

    case BTA_AV_DISABLE_EVT:
        /* Releases every state machine. Nothing after the switch uses them. */
        clean_up();
        break;

    case BTC_AV_START_STREAM_REQ_EVT:
#if BTC_AV_SRC_INCLUDED
        if (p_cb->peer_sep != AVDT_TSEP_SRC) {
#if (BTC_AV_EXT_CODEC == FALSE)
            btc_a2dp_source_setup_codec();
#endif
        }
#endif  /* BTC_AV_SRC_INCLUDED */
        BTA_AvStartByHndl(p_cb->bta_handle);
        p_cb->flags |= BTC_AV_FLAG_PENDING_START;
        break;

    case BTA_AV_START_EVT: {
        BTC_TRACE_DEBUG("BTA_AV_START_EVT status %d, suspending %d, init %d\n",
                 p_av->start.status, p_av->start.suspending, p_av->start.initiator);

        if ((p_av->start.status == BTA_SUCCESS) && (p_av->start.suspending == TRUE)) {
            return TRUE;
        }
#if BTC_AV_SRC_INCLUDED
        /* if remote tries to start a2dp when DUT is a2dp source
         * then suspend. In case a2dp is sink and call is active
         * then disconnect the AVDTP channel
         */
        if (!(p_cb->flags & BTC_AV_FLAG_PENDING_START)) {
            if (p_cb->peer_sep == AVDT_TSEP_SNK) {
                BTC_TRACE_EVENT("%s: trigger suspend as remote initiated!!", __FUNCTION__);
                esp_a2d_conn_hdl_t suspend_hdl = p_cb->bta_handle;
                btc_dispatch_sm_event(BTC_AV_SUSPEND_STREAM_REQ_EVT, &suspend_hdl,
                                      sizeof(suspend_hdl));
            }
        }
        /*  In case peer is A2DP SRC we do not want to ack commands on UIPC*/
        if (p_cb->peer_sep == AVDT_TSEP_SNK) {
            if (btc_a2dp_on_started(&p_av->start,
                                    ((p_cb->flags & BTC_AV_FLAG_PENDING_START) != 0))) {
                /* only clear pending flag after acknowledgement */
                p_cb->flags &= ~BTC_AV_FLAG_PENDING_START;
            }
        }
#endif /* BTC_AV_SRC_INCLUDED */
        /* remain in open state if status failed */
        if (p_av->start.status != BTA_AV_SUCCESS) {
            return FALSE;
        }
#if BTC_AV_SINK_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            /* last-started wins: render this stream and suspend any previous one */
            if (!btc_av_arbitrate_on_start(p_cb)) {
                /* stay OPENED; the Stop/Suspend completion is handled below */
                break;
            }
        }
#endif /* BTC_AV_SINK_INCLUDED */
#if BTC_AV_SRC_INCLUDED
        /* change state to started, send acknowledgement if start is pending */
        if (p_cb->flags & BTC_AV_FLAG_PENDING_START) {
            if (p_cb->peer_sep == AVDT_TSEP_SNK) {
                btc_a2dp_on_started(NULL, TRUE);
            }
            /* pending start flag will be cleared when exit current state */
        }
#endif /* BTC_AV_SRC_INCLUDED */
        /* wait for audio path to open */
        btc_a2dp_control_datapath_ctrl(BTC_AV_DATAPATH_OPEN_EVT);

        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_STARTED);

    } break;

    case BTA_AV_SUSPEND_EVT:
    case BTA_AV_STOP_EVT:
        /* A suppressed Start is stopped while we stay OPENED. Clear the
         * local-suspend flag; do not report AUDIO_STATE_STARTED/SUSPEND. */
        p_cb->flags &= ~BTC_AV_FLAG_LOCAL_SUSPEND_PENDING;
        break;

    case BTC_AV_DISCONNECT_REQ_EVT:
        BTA_AvClose(p_cb->bta_handle);
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_close_rc_if_needed(p_cb);
        }

        /* inform the application that we are disconnecting */
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTING, &(p_cb->peer_bda), 0, 0);
        break;

    case BTA_AV_CLOSE_EVT: {
        /* avdtp link is closed */
#if BTC_AV_SINK_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_arbitrate_on_stop(p_cb);
        } else
#endif /* BTC_AV_SINK_INCLUDED */
        {
            btc_a2dp_on_stopped(NULL);
        }
#if BTC_A2DP_AUDIO_STATS
        btc_a2dp_audio_stats_stop(p_cb->bta_handle);
#endif
        tBTA_AV_CLOSE *close = (tBTA_AV_CLOSE *)p_data;
        /* inform the application that we are disconnected */
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTED, &(p_cb->peer_bda), 0,
                                    close->disc_rsn);

        if (p_cb->flags & BTC_AV_FLAG_PENDING_START) {
            btc_a2dp_control_command_ack(ESP_A2D_MEDIA_CTRL_ACK_FAILURE);
            /* pending start flag will be cleared when exit current state */
        }

        /* Check if this connection has a pending preferred config change */
        if (bta_av_co_audio_pref_mcc_reconfig_initiated(p_cb->bta_handle)) {
            bta_av_co_audio_pref_mcc_reconfig_clear(p_cb->bta_handle);
            param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_FAIL;
            param.a2d_set_pref_mcc_stat.conn_hdl = p_cb->bta_handle;
            btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
            BTC_TRACE_DEBUG("pref cfg pending, closed, h:0x%x", p_cb->bta_handle);
        }

        /* change state to idle, send acknowledgement if start is pending */
        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_IDLE);
        break;
    }

    case BTC_AV_CONFIG_EVT: {
        param.audio_cfg.conn_hdl = p_cb->bta_handle;
        memcpy(param.audio_cfg.remote_bda, &p_cb->peer_bda, sizeof(esp_bd_addr_t));
        memcpy(&param.audio_cfg.mcc, &((btc_av_args_t *)p_data)->config.mcc, sizeof(esp_a2d_mcc_t));
        btc_a2d_cb_to_app(ESP_A2D_AUDIO_CFG_EVT, &param);
    } break;

    case BTA_AV_RECONFIG_EVT:
        if ((p_cb->flags & BTC_AV_FLAG_PENDING_START) &&
                (p_av->reconfig.status == BTA_AV_SUCCESS)) {
            BTC_TRACE_WARNING("reconfig done BTA_AVstart()\n");
            BTA_AvStartByHndl(p_cb->bta_handle);
        } else if (p_cb->flags & BTC_AV_FLAG_PENDING_START) {
            p_cb->flags &= ~BTC_AV_FLAG_PENDING_START;
            btc_a2dp_control_command_ack(ESP_A2D_MEDIA_CTRL_ACK_FAILURE);
        }

        /* Handle user-initiated preferred codec config change.
         * Check if this reconfig was triggered by preferred codec config change */
        if (bta_av_co_audio_pref_mcc_reconfig_initiated(p_av->reconfig.hndl)) {
            bta_av_co_audio_pref_mcc_reconfig_clear(p_av->reconfig.hndl);

            if (p_av->reconfig.status == BTA_AV_SUCCESS) {
                param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_SUCCESS;
                BTC_TRACE_DEBUG("pref cfg reconfig ok, h:0x%x", p_av->reconfig.hndl);
            } else {
                param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_FAIL;
                BTC_TRACE_DEBUG("pref cfg reconfig fail, h:0x%x st:%d",
                                  p_av->reconfig.hndl, p_av->reconfig.status);
                bta_av_co_audio_clear_pref_mcc(p_av->reconfig.hndl);
            }
            param.a2d_set_pref_mcc_stat.conn_hdl = p_av->reconfig.hndl;
            btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
        }
        break;

    case BTC_AV_CONNECT_REQ_EVT: {
        /* requests for another device are routed to a free control block before
         * they reach the state machine, so this can only be the same device */
        if (btc_a2d_is_deinit_ongoing()) {
            btc_a2d_drop_queued_connect();
            break;
        }
        BTC_TRACE_DEBUG("Ignore BTC_AVCONNECT_REQ_EVT for same device\n");
        btc_a2d_advance_queued_connect(p_cb);
        break;
    }

    case BTA_AV_REJECT_EVT:
        /* A second phone may SetConfig an idle codec SEP that still belongs to
         * this already-open SCB (AAC+SBC on one stream). The reject does not
         * drop the current connection. */
        BTC_TRACE_WARNING("BTA_AV_REJECT_EVT in opened, ignore (idx %d)", p_cb->idx);
        break;

    CHECK_RC_EVENT(event, p_data);

    case BTA_AV_SNK_PSC_CFG_EVT:
        break;
    case BTA_AV_SET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_set_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        param.a2d_set_delay_value_stat.set_state = ((tBTA_AV *)p_data)->delay.status;
        btc_a2d_cb_to_app(ESP_A2D_SNK_SET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTA_AV_GET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_get_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        btc_a2d_cb_to_app(ESP_A2D_SNK_GET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    default:
        BTC_TRACE_WARNING("%s : unhandled event:%s\n", __FUNCTION__,
                 dump_av_sm_event_name(event));
        return FALSE;

    }
    return TRUE;
}

/*****************************************************************************
**
** Function     btc_av_state_started_handler
**
** Description  Handles AV events while A2DP stream is started
**
** Returns      TRUE if event was processed, FALSE otherwise
**
*******************************************************************************/

static BOOLEAN btc_av_state_started_handler(btc_sm_event_t event, void *p_data, void *user_data)
{
    btc_av_cb_t *p_cb = (btc_av_cb_t *)user_data;
    tBTA_AV *p_av = (tBTA_AV *)p_data;
    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));

    BTC_TRACE_DEBUG("idx %d event: %s flags %x\n", p_cb->idx,
              dump_av_sm_event_name(event), p_cb->flags);

    switch (event) {
    case BTC_SM_ENTER_EVT:

        /* we are again in started state, clear any remote suspend flags */
        p_cb->flags &= ~BTC_AV_FLAG_REMOTE_SUSPEND;

#if BTC_A2DP_AUDIO_STATS
        btc_av_audio_stats_post(p_cb, true);
#endif
        btc_report_audio_state(p_cb, ESP_A2D_AUDIO_STATE_STARTED, &(p_cb->peer_bda));

        /* increase the a2dp consumer task priority temporarily when start
        ** audio playing, to avoid overflow the audio packet queue. */
        // adjust_priority_a2dp(TRUE);

        break;

    case BTC_SM_EXIT_EVT:
        /* restore the a2dp consumer task priority when stop audio playing. */
        // adjust_priority_a2dp(FALSE);

        break;

    case BTA_AV_DISABLE_EVT:
        /* Releases every state machine. Nothing after the switch uses them. */
        clean_up();
        break;

    case BTC_AV_START_STREAM_REQ_EVT:
#if BTC_AV_SRC_INCLUDED
        /* we were remotely started, just ack back the local request */
        if (p_cb->peer_sep == AVDT_TSEP_SNK) {
            btc_a2dp_on_started(NULL, TRUE);
        }
#endif /* BTC_AV_SRC_INCLUDED */
        break;

    case BTC_AV_SUSPEND_STREAM_REQ_EVT:

        /* set pending flag to ensure btc task is not trying to restart
           stream while suspend is in progress */
        p_cb->flags |= BTC_AV_FLAG_LOCAL_SUSPEND_PENDING;

        /* if we were remotely suspended but suspend locally, local suspend
           always overrides */
        p_cb->flags &= ~BTC_AV_FLAG_REMOTE_SUSPEND;
#if BTC_AV_SRC_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SNK) {
            /* immediately stop transmission of frames while suspend is pending */
            btc_a2dp_source_set_tx_flush(TRUE);
        }
#endif /* BTC_AV_SRC_INCLUDED */
        BTA_AvStopByHndl(p_cb->bta_handle, TRUE);
        break;

    case BTC_AV_DISCONNECT_REQ_EVT:

        /* request avdtp to close */
        BTA_AvClose(p_cb->bta_handle);
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_close_rc_if_needed(p_cb);
        }

        /* inform the application that we are disconnecting */
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTING, &(p_cb->peer_bda), 0, 0);

        /* wait in closing state until fully closed */
        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_CLOSING);
        break;

    case BTA_AV_SUSPEND_EVT:

        BTC_TRACE_DEBUG("BTA_AV_SUSPEND_EVT status %d, init %d\n",
                 p_av->suspend.status, p_av->suspend.initiator);

        /* a2dp suspended, stop media task until resumed */
        if (btc_av_common.active_idx == BTC_AV_IDX_INVALID || btc_av_common.active_idx == (int)p_cb->idx) {
            btc_a2dp_on_suspended(&p_av->suspend);
        }

        /* if not successful, remain in current state */
        if (p_av->suspend.status != BTA_AV_SUCCESS) {
            p_cb->flags &= ~BTC_AV_FLAG_LOCAL_SUSPEND_PENDING;
#if BTC_AV_SRC_INCLUDED
            if (p_cb->peer_sep == AVDT_TSEP_SNK) {
                /* suspend failed, reset back tx flush state */
                btc_a2dp_source_set_tx_flush(FALSE);
            }
#endif /* BTC_AV_SRC_INCLUDED */
            return FALSE;
        }

#if BTC_A2DP_AUDIO_STATS
        btc_a2dp_audio_stats_stop(p_cb->bta_handle);
#endif

        if (p_av->suspend.initiator != TRUE) {
            /* remote suspend, notify HAL and await audioflinger to
               suspend/stop stream */

            /* set remote suspend flag to block media task from restarting
               stream only if we did not already initiate a local suspend */
            if ((p_cb->flags & BTC_AV_FLAG_LOCAL_SUSPEND_PENDING) == 0) {
                p_cb->flags |= BTC_AV_FLAG_REMOTE_SUSPEND;
            }

        }
        btc_report_audio_state(p_cb, ESP_A2D_AUDIO_STATE_SUSPEND, &(p_cb->peer_bda));

        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_OPENED);

#if BTC_AV_SINK_INCLUDED
        /* the peer stopped feeding us, let another connected source be heard */
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_arbitrate_on_stop(p_cb);
        }
#endif /* BTC_AV_SINK_INCLUDED */

        /* suspend completed and state changed, clear pending status */
        p_cb->flags &= ~BTC_AV_FLAG_LOCAL_SUSPEND_PENDING;
        break;

    case BTA_AV_STOP_EVT:

        p_cb->flags |= BTC_AV_FLAG_PENDING_STOP;
#if BTC_AV_SINK_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_arbitrate_on_stop(p_cb);
        } else
#endif /* BTC_AV_SINK_INCLUDED */
        {
            btc_a2dp_on_stopped(&p_av->suspend);
        }

        btc_report_audio_state(p_cb, ESP_A2D_AUDIO_STATE_SUSPEND, &(p_cb->peer_bda));

        /* if stop was successful, change state to open */
        if (p_av->suspend.status == BTA_AV_SUCCESS) {
#if BTC_A2DP_AUDIO_STATS
            btc_a2dp_audio_stats_stop(p_cb->bta_handle);
#endif
            btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_OPENED);
        }
        break;

    case BTA_AV_CLOSE_EVT:
        p_cb->flags |= BTC_AV_FLAG_PENDING_STOP;

        /* avdtp link is closed */
#if BTC_AV_SINK_INCLUDED
        if (p_cb->peer_sep == AVDT_TSEP_SRC) {
            btc_av_arbitrate_on_stop(p_cb);
        } else
#endif /* BTC_AV_SINK_INCLUDED */
        {
            btc_a2dp_on_stopped(NULL);
        }
#if BTC_A2DP_AUDIO_STATS
        btc_a2dp_audio_stats_stop(p_cb->bta_handle);
#endif
        tBTA_AV_CLOSE *close = (tBTA_AV_CLOSE *)p_data;
        /* inform the application that we are disconnected */
        btc_report_connection_state(p_cb, ESP_A2D_CONNECTION_STATE_DISCONNECTED, &(p_cb->peer_bda), 0,
                                    close->disc_rsn);
        btc_sm_change_state(p_cb->sm_handle, BTC_AV_STATE_IDLE);

        break;

    CHECK_RC_EVENT(event, p_data);

    case BTA_AV_SNK_PSC_CFG_EVT:
        break;
    case BTA_AV_SET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_set_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        param.a2d_set_delay_value_stat.set_state = ((tBTA_AV *)p_data)->delay.status;
        btc_a2d_cb_to_app(ESP_A2D_SNK_SET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTA_AV_GET_DELAY_VALUE_EVT:
#if BTC_AV_SINK_INCLUDED
        param.a2d_get_delay_value_stat.delay_value = ((tBTA_AV *)p_data)->delay.delay_value;
        btc_a2d_cb_to_app(ESP_A2D_SNK_GET_DELAY_VALUE_EVT, &param);
#endif /* BTC_AV_SINK_INCLUDED */
        break;

    case BTC_AV_CONNECT_REQ_EVT:
        /* Streaming cannot take another open. The link stays up, so do not
         * report it disconnected. Only release the busy queue head. */
        btc_a2d_advance_queued_connect(p_cb);
        break;

    default:
        BTC_TRACE_WARNING("%s : unhandled event:%s\n", __FUNCTION__,
                 dump_av_sm_event_name(event));
        return FALSE;

    }
    return TRUE;
}

/*****************************************************************************
**  Local event handlers
******************************************************************************/

void btc_av_event_deep_copy(btc_msg_t *msg, void *p_dest, void *p_src)
{
    tBTA_AV *av_src = (tBTA_AV *)p_src;
    tBTA_AV *av_dest = (tBTA_AV *)p_dest;

    // First copy the structure
    memcpy(p_dest, p_src, sizeof(tBTA_AV));

    switch (msg->act) {
    case BTA_AV_META_MSG_EVT:
        if (av_src->meta_msg.p_data && av_src->meta_msg.len) {
            av_dest->meta_msg.p_data = osi_calloc(av_src->meta_msg.len);
            assert(av_dest->meta_msg.p_data);
            memcpy(av_dest->meta_msg.p_data, av_src->meta_msg.p_data, av_src->meta_msg.len);
        }

        if (av_src->meta_msg.p_msg) {
            av_dest->meta_msg.p_msg = osi_calloc(sizeof(tAVRC_MSG));
            assert(av_dest->meta_msg.p_msg);
            memcpy(av_dest->meta_msg.p_msg, av_src->meta_msg.p_msg, sizeof(tAVRC_MSG));

            if (av_src->meta_msg.p_msg->vendor.p_vendor_data &&
                    av_src->meta_msg.p_msg->vendor.vendor_len) {
                av_dest->meta_msg.p_msg->vendor.p_vendor_data = osi_calloc(
                            av_src->meta_msg.p_msg->vendor.vendor_len);
                assert(av_dest->meta_msg.p_msg->vendor.p_vendor_data);
                memcpy(av_dest->meta_msg.p_msg->vendor.p_vendor_data,
                       av_src->meta_msg.p_msg->vendor.p_vendor_data,
                       av_src->meta_msg.p_msg->vendor.vendor_len);
            }
        }
        break;

    default:
        break;
    }
}

static void btc_av_event_free_data(btc_msg_t *msg)
{
    switch (msg->act) {
    case BTA_AV_META_MSG_EVT: {
        tBTA_AV *av = (tBTA_AV *)msg->arg;
        if (av->meta_msg.p_data) {
            osi_free(av->meta_msg.p_data);
        }

        if (av->meta_msg.p_msg) {
            if (av->meta_msg.p_msg->vendor.p_vendor_data) {
                osi_free(av->meta_msg.p_msg->vendor.p_vendor_data);
            }
            osi_free(av->meta_msg.p_msg);
        }
    }
    break;

    default:
        break;
    }
}

/*******************************************************************************
**
** Function         btc_av_init
**
** Description      Initializes btc AV if not already done
**
** Returns          bt_status_t
**
*******************************************************************************/
static bt_status_t btc_av_init(int service_id)
{
    /* the source role never uses more than one connection */
    UINT8 conn_num = (service_id == BTA_A2DP_SINK_SERVICE_ID) ? BTC_AV_MAX_CONN : 1;

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_ptr != NULL) {
        return BT_STATUS_FAIL;
    }
#if (BTC_AV_EXT_CODEC == TRUE)
    if (btc_av_common.codec_caps != NULL) {
        return BT_STATUS_FAIL;
    }
#endif

    if ((btc_av_cb_ptr = (btc_av_cb_t *)osi_malloc(sizeof(btc_av_cb_t) * BTC_AV_MAX_CONN)) == NULL) {
        APPL_TRACE_ERROR("%s malloc failed!", __func__);
        return BT_STATUS_NOMEM;
    }
    memset((void *)btc_av_cb_ptr, 0, sizeof(btc_av_cb_t) * BTC_AV_MAX_CONN);
#if (BTC_AV_EXT_CODEC == TRUE)
    btc_av_common.codec_caps =
        (tBTC_AV_CODEC_INFO *)osi_malloc(sizeof(tBTC_AV_CODEC_INFO) * BTA_AV_MAX_SEPS);
    if (btc_av_common.codec_caps == NULL) {
        APPL_TRACE_ERROR("%s codec caps malloc failed!", __func__);
        osi_free(btc_av_cb_ptr);
        btc_av_cb_ptr = NULL;
        return BT_STATUS_NOMEM;
    }
    memset(btc_av_common.codec_caps, 0, sizeof(tBTC_AV_CODEC_INFO) * BTA_AV_MAX_SEPS);
#endif
#endif

    btc_av_common.active_idx = BTC_AV_IDX_INVALID;
    for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
        btc_av_cb_idx(i)->idx = i;
    }
#if (BTC_AV_EXT_CODEC == TRUE)
    {
        UINT8 index;
        UINT8 tsep = (service_id == BTA_A2DP_SINK_SERVICE_ID) ? AVDT_TSEP_SNK : AVDT_TSEP_SRC;
        /* A2DP mandates SBC: fill every SEID with the default SBC capability.
         * The application may then overwrite a SEID (e.g. seid 0 with AAC)
         * as long as at least one SBC SEP remains. One copy is enough: every
         * connection advertises this same SEP list. */
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            if (bta_av_co_audio_build_sbc_default(tsep,
                                                  &btc_av_common.codec_caps[index].id,
                                                  btc_av_common.codec_caps[index].info) != TRUE) {
                BTC_TRACE_ERROR("%s: failed to build default SBC for seid %d", __func__, index);
                btc_av_common.codec_caps[index].id = BTC_AV_CODEC_NONE;
                memset(btc_av_common.codec_caps[index].info, 0, AVDT_CODEC_SIZE);
            }
        }
    }
    if (btc_av_src_cfg_lock == NULL && osi_mutex_new(&btc_av_src_cfg_lock) != 0) {
        BTC_TRACE_ERROR("%s: no mutex for the stream config", __func__);
#if A2D_DYNAMIC_MEMORY == TRUE
        osi_free(btc_av_common.codec_caps);
        btc_av_common.codec_caps = NULL;
        osi_free(btc_av_cb_ptr);
        btc_av_cb_ptr = NULL;
#endif
        return BT_STATUS_NOMEM;
    }
    btc_av_src_cfg.id = BTC_AV_CODEC_NONE;
#endif

    if (btc_av_cb_first()->sm_handle == NULL) {
        bool stat = false;
        if (service_id == BTA_A2DP_SOURCE_SERVICE_ID) {
#if BTC_AV_SRC_INCLUDED
            stat = btc_a2dp_source_startup();
#endif
        } else if (service_id == BTA_A2DP_SINK_SERVICE_ID) {
#if BTC_AV_SINK_INCLUDED
            stat = btc_a2dp_sink_startup();
#endif
        }

        if (!stat) {
#if A2D_DYNAMIC_MEMORY == TRUE
#if (BTC_AV_EXT_CODEC == TRUE)
            osi_free(btc_av_common.codec_caps);
            btc_av_common.codec_caps = NULL;
#endif
            osi_free(btc_av_cb_ptr);
            btc_av_cb_ptr = NULL;
#endif
            g_a2dp_on_init = false;
            g_a2dp_on_deinit = true;
            g_a2dp_source_ongoing_deinit = false;
            g_a2dp_sink_ongoing_deinit = false;
            btc_av_common.disabling = FALSE;
            goto av_init_fail;
        }

        /* Also initialize the AV state machines, one per connection */
        btc_av_common.service_id = service_id;
#if BTC_AV_SRC_INCLUDED
        memset(&btc_av_common.pref_mcc, 0, sizeof(btc_av_common.pref_mcc));
#endif
        for (UINT8 i = 0; i < conn_num; i++) {
            btc_av_cb_idx(i)->sm_handle =
                btc_sm_init((const btc_sm_handler_t *)btc_av_state_handlers, BTC_AV_STATE_IDLE,
                            btc_av_cb_idx(i));
        }

        /* Init co CB before BTA_AvRegister: Register can run on BTA first, and a
         * zeroed pref cfg (id 0) is mistaken for SBC → "unsupported pref cfg". */
        btc_a2dp_on_init();

        if (service_id == BTA_A2DP_SINK_SERVICE_ID) {
            btc_dm_enable_service(BTA_A2DP_SINK_SERVICE_ID);
        } else {
            btc_dm_enable_service(BTA_A2DP_SOURCE_SERVICE_ID);
        }

        btc_a2dp_audio_stats_init();
        g_a2dp_on_init = true;
        g_a2dp_on_deinit = false;
        g_a2dp_source_ongoing_deinit = false;
        g_a2dp_sink_ongoing_deinit = false;
        btc_av_common.disabling = FALSE;

        esp_a2d_cb_param_t param;
        memset(&param, 0, sizeof(esp_a2d_cb_param_t));
        param.a2d_prof_stat.init_state = ESP_A2D_INIT_SUCCESS;
        btc_a2d_cb_to_app(ESP_A2D_PROF_STATE_EVT, &param);
        return BT_STATUS_SUCCESS;
    }

av_init_fail:
    return BT_STATUS_FAIL;
}

/*******************************************************************************
**
** Function         connect
**
** Description      Establishes the AV signalling channel with the remote headset
**
** Returns          bt_status_t
**
*******************************************************************************/

static bt_status_t connect_int(bt_bdaddr_t *bd_addr, uint16_t uuid)
{
    btc_av_connect_req_t connect_req;
    btc_av_cb_t *p_cb = btc_av_acquire_cb(bd_addr);

    if (p_cb == NULL) {
        BTC_TRACE_WARNING("all a2dp connections are in use");
        btc_report_connection_state(NULL, ESP_A2D_CONNECTION_STATE_DISCONNECTED, bd_addr, 0, 0);
        /* This function is the queued connect callback. A non-success return
         * makes the queue retire this head once. Do not also advance here. */
        return BT_STATUS_BUSY;
    }

    memcpy(&connect_req.target_bda, bd_addr, sizeof(bt_bdaddr_t));
    connect_req.uuid = uuid;

    btc_sm_dispatch(p_cb->sm_handle, BTC_AV_CONNECT_REQ_EVT, (char *)&connect_req);

    return BT_STATUS_SUCCESS;
}

static BOOLEAN btc_a2d_is_deinit_ongoing(void)
{
    return (g_a2dp_sink_ongoing_deinit || g_a2dp_source_ongoing_deinit);
}

static void btc_a2d_drop_queued_connect(void)
{
    uint16_t uuid = (btc_av_common.service_id == BTA_A2DP_SINK_SERVICE_ID) ?
                    UUID_SERVCLASS_AUDIO_SINK : UUID_SERVCLASS_AUDIO_SOURCE;
    btc_queue_remove_uuid(uuid);
}

static void btc_a2d_advance_queued_connect(btc_av_cb_t *p_cb)
{
    uint16_t uuid = (btc_av_common.service_id == BTA_A2DP_SINK_SERVICE_ID) ?
                    UUID_SERVCLASS_AUDIO_SINK : UUID_SERVCLASS_AUDIO_SOURCE;

    btc_queue_advance_busy_connect(uuid, &p_cb->peer_bda);
}

#if BTC_AV_SINK_INCLUDED || BTC_AV_SRC_INCLUDED
/* A connect this stack cannot attempt is reported the way the other A2DP
 * refusal paths do, but stay quiet for a peer that already has a link or an
 * open attempt: a DISCONNECTED there would look like a dropped link. */
static void btc_a2d_report_rejected_connect(bt_bdaddr_t *bd_addr)
{
    if (btc_a2d_is_deinit_ongoing() || btc_av_find_cb_by_addr(bd_addr) != NULL) {
        return;
    }
    btc_report_connection_state(NULL, ESP_A2D_CONNECTION_STATE_DISCONNECTED, bd_addr, 0, 0);
}

/* Abort any in-progress AVDT/AVCTP link and ask BTA to disable immediately.
 * Do not wait for IDLE: BTA_AvDisable already closes remaining streams, and
 * waiting for CLOSE_EVT can stall deinit if the peer never answers. Nothing is
 * released here, because BTA may still be holding references to this module and
 * can keep reporting events until it answers with BTA_AV_DISABLE_EVT. */
static void btc_a2d_request_teardown(UINT8 rc_peer_sep)
{
    bt_bdaddr_t zero_bda;

    if (btc_av_common.disabling) {
        return;
    }

    memset(&zero_bda, 0, sizeof(zero_bda));
    for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
        btc_av_cb_t *p_cb = btc_av_cb_idx(i);
        btc_sm_state_t state;

        if (p_cb->sm_handle == NULL) {
            continue;
        }
        state = btc_sm_get_state(p_cb->sm_handle);
        if (state == BTC_AV_STATE_IDLE) {
            continue;
        }
        if (state != BTC_AV_STATE_CLOSING) {
            BTA_AvClose(p_cb->bta_handle);
            if (p_cb->peer_sep == rc_peer_sep) {
                btc_av_close_rc_if_needed(p_cb);
            }
        }
        if (memcmp(&p_cb->peer_bda, &zero_bda, sizeof(bt_bdaddr_t)) != 0) {
            BTA_AvDisconnect(p_cb->peer_bda.address);
        }
    }

    btc_av_common.disabling = TRUE;
    btc_dm_disable_service(btc_av_common.service_id);
}
#endif /* BTC_AV_SINK_INCLUDED || BTC_AV_SRC_INCLUDED */

/*******************************************************************************
**
** Function         clean_up
**
** Description      Second half of the shutdown, run on BTA_AV_DISABLE_EVT. BTA
**                  has detached from us at that point, so no callback can reach
**                  the control block anymore and everything can be released.
**
** Returns          None
**
*******************************************************************************/
static void clean_up(void)
{
    BTC_TRACE_DEBUG("%s\n", __FUNCTION__);

    if (btc_av_common.service_id == BTA_A2DP_SOURCE_SERVICE_ID) {
#if BTC_AV_SRC_INCLUDED
        btc_a2dp_source_shutdown();
        for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
            if (btc_av_cb_idx(i)->tle_av_open_on_rc) {
                osi_alarm_free(btc_av_cb_idx(i)->tle_av_open_on_rc);
                btc_av_cb_idx(i)->tle_av_open_on_rc = NULL;
            }
        }
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
        osi_mutex_global_lock();
        btc_av_vendor_ops = NULL;   /* the application may free them once ESP_A2D_DEINIT_SUCCESS is reported */
        osi_mutex_global_unlock();
#endif
#endif /* BTC_AV_SRC_INCLUDED */
    }

    if (btc_av_common.service_id == BTA_A2DP_SINK_SERVICE_ID) {
#if BTC_AV_SINK_INCLUDED
        btc_a2dp_sink_shutdown();
#endif /* BTC_AV_SINK_INCLUDED */
    }

    /* Drop only this profile's pending connect request, leave HFP/etc. in the queue */
    if (btc_av_common.service_id == BTA_A2DP_SINK_SERVICE_ID ||
            btc_av_common.service_id == BTA_A2DP_SOURCE_SERVICE_ID) {
        btc_a2d_drop_queued_connect();
    }

    /* Disable closes every RC channel. If that close is dropped after the
     * AV callback is detached, rc_connected would stay set. Clear it here. */
    btc_rc_drop_connection();

    /* Also shut down the AV state machines */
    for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
        if (btc_av_cb_idx(i)->sm_handle != NULL) {
            btc_sm_shutdown(btc_av_cb_idx(i)->sm_handle);
            btc_av_cb_idx(i)->sm_handle = NULL;
        }
        btc_av_cb_idx(i)->bta_handle = 0;
    }
    /* the common block is static, so it has to be left ready for the next init */
    btc_av_common.disabling = FALSE;
    btc_av_common.active_idx = BTC_AV_IDX_INVALID;
    btc_av_common.service_id = 0;
#if (BTC_AV_EXT_CODEC == TRUE)
#if A2D_DYNAMIC_MEMORY == TRUE
    osi_free(btc_av_common.codec_caps);
    btc_av_common.codec_caps = NULL;
#else
    memset(btc_av_common.codec_caps, 0, sizeof(btc_av_common.codec_caps));
#endif
    btc_av_src_cfg_set(NULL);
#endif
#if BTC_AV_SRC_INCLUDED
    memset(&btc_av_common.pref_mcc, 0, sizeof(btc_av_common.pref_mcc));
#endif

    btc_a2dp_audio_stats_deinit();

#if A2D_DYNAMIC_MEMORY == TRUE
    osi_free(btc_av_cb_ptr);
    btc_av_cb_ptr = NULL;
#endif
    g_a2dp_on_init = false;
    g_a2dp_on_deinit = true;
    g_a2dp_source_ongoing_deinit = false;
    g_a2dp_sink_ongoing_deinit = false;

    esp_a2d_cb_param_t param;
    memset(&param, 0, sizeof(esp_a2d_cb_param_t));
    param.a2d_prof_stat.init_state = ESP_A2D_DEINIT_SUCCESS;
    btc_a2d_cb_to_app(ESP_A2D_PROF_STATE_EVT, &param);
}

/*******************************************************************************
**
** Function         btc_av_get_sm_handle
**
** Description      Fetches current av SM handle
**
** Returns          None
**
*******************************************************************************/

btc_sm_handle_t btc_av_get_sm_handle(void)
{
    btc_av_cb_t *p_cb = btc_av_any_connected_cb();

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return NULL;
    }
#endif
    return (p_cb != NULL) ? p_cb->sm_handle : btc_av_cb_first()->sm_handle;
}

/*******************************************************************************
**
** Function         btc_av_cb_stream_ready
**
** Description      Checks whether AV is ready for starting a stream
**
** Returns          None
**
*******************************************************************************/

static BOOLEAN btc_av_cb_stream_ready(btc_av_cb_t *p_cb)
{
    btc_sm_state_t state;

    if (p_cb == NULL || p_cb->sm_handle == NULL) {
        return FALSE;
    }

    state = btc_sm_get_state(p_cb->sm_handle);

    BTC_TRACE_DEBUG("btc_av_cb_stream_ready : sm hdl %d, state %d, flags %x\n",
              (int)p_cb->sm_handle, state, p_cb->flags);

    /* check if we are remotely suspended or stop is pending */
    if (p_cb->flags & BTC_AV_FLAG_PENDING_STOP) {
        return FALSE;
    }

    return (state == BTC_AV_STATE_OPENED);
}

BOOLEAN btc_av_conn_stream_ready(esp_a2d_conn_hdl_t conn_hdl)
{
    return btc_av_cb_stream_ready(btc_av_find_cb_by_hndl(conn_hdl));
}

/*******************************************************************************
**
** Function         btc_av_cb_stream_started_ready
**
** Description      Checks whether AV ready for media start in streaming state
**
** Returns          None
**
*******************************************************************************/

static BOOLEAN btc_av_cb_stream_started_ready(btc_av_cb_t *p_cb)
{
    btc_sm_state_t state;

    if (p_cb == NULL || p_cb->sm_handle == NULL) {
        return FALSE;
    }

    state = btc_sm_get_state(p_cb->sm_handle);

    BTC_TRACE_DEBUG("btc_av_stream_started : sm hdl %d, state %d, flags %x\n",
              (int)p_cb->sm_handle, state, p_cb->flags);

    /* disallow media task to start if we have pending actions */
    if (p_cb->flags & (BTC_AV_FLAG_LOCAL_SUSPEND_PENDING
                       | BTC_AV_FLAG_PENDING_STOP)) {
        return FALSE;
    }

    return (state == BTC_AV_STATE_STARTED);
}

BOOLEAN btc_av_conn_stream_started_ready(esp_a2d_conn_hdl_t conn_hdl)
{
    return btc_av_cb_stream_started_ready(btc_av_find_cb_by_hndl(conn_hdl));
}

BOOLEAN btc_av_conn_is_connected(esp_a2d_conn_hdl_t conn_hdl)
{
    btc_av_cb_t *p_cb = btc_av_find_cb_by_hndl(conn_hdl);

    if (p_cb == NULL || p_cb->sm_handle == NULL) {
        return FALSE;
    }
    return (btc_sm_get_state(p_cb->sm_handle) != BTC_AV_STATE_IDLE);
}

/*******************************************************************************
**
** Function         btc_dispatch_sm_event
**
** Description      Send event to AV statemachine
**
** Returns          None
**
*******************************************************************************/

/* used to pass events to AV statemachine from other tasks */
void btc_dispatch_sm_event(btc_av_sm_event_t event, void *p_data, int len)
{
    btc_msg_t msg;
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_A2DP;
    msg.act = event;
    btc_transfer_context(&msg, p_data, len, NULL, NULL);
}

static void bte_av_callback(tBTA_AV_EVT event, tBTA_AV *p_data)
{
    bt_status_t stat;
    btc_msg_t msg;
    int arg_len = (int)sizeof(tBTA_AV);

    /* DISABLE has no payload. btc_transfer_context accepts NULL only with length 0. */
    if (event == BTA_AV_DISABLE_EVT) {
        p_data = NULL;
        arg_len = 0;
    }

    msg.sig = BTC_SIG_API_CB;
    msg.pid = BTC_PID_A2DP;
    msg.act = (uint8_t) event;
    stat = btc_transfer_context(&msg, p_data, arg_len,
                                    btc_av_event_deep_copy, btc_av_event_free_data);

    if (stat) {
        BTC_TRACE_ERROR("%s transfer failed\n", __func__);
    }
}

#if BTC_AV_SINK_INCLUDED
/*******************************************************************************
**
** Function         bte_av_media_sink_cback_impl
**
** Description      Media callback shared by every sink connection. The stream
**                  index comes from the thin wrapper that BTA calls, which is
**                  how a media packet gets its connection identity.
**
** Returns          void
**
*******************************************************************************/
static void bte_av_media_sink_cback_impl(UINT8 idx, tBTA_AV_EVT event, tBTA_AV_MEDIA *p_data)
{
    btc_av_cb_t *p_cb;
    btc_sm_state_t state;
    UINT8 que_len;
    tA2D_STATUS a2d_status;

    /* Runs in the BTA context, where the control block may already be gone */
    if (!btc_av_is_alive()) {
        if (event == BTA_AV_MEDIA_DATA_EVT) {
            osi_free(p_data);
        }
        BTC_TRACE_WARNING("%s : A2DP is not initialized, event %u\n", __func__, event);
        return;
    }
    p_cb = btc_av_cb_idx(idx);

    if (event == BTA_AV_MEDIA_DATA_EVT) { /* Switch to BTC_MEDIA context */
        state = (p_cb->sm_handle != NULL) ? btc_sm_get_state(p_cb->sm_handle) : BTC_AV_STATE_IDLE;
        /* only the active connection is rendered, packets of the other one are
         * dropped so that its source stays connected but stays silent */
        if (btc_av_common.active_idx == (int)idx &&
                ((state == BTC_AV_STATE_STARTED) || /* send SBC packets only in Started State */
                 (state == BTC_AV_STATE_OPENED))) {
            /* stamp the stream handle so dequeue parse/cb use this peer, not
             * whoever happens to be active when the media task runs */
            ((BT_HDR *)p_data)->event = p_cb->bta_handle;
            que_len = btc_a2dp_sink_enque_buf((BT_HDR *)p_data);
            BTC_TRACE_DEBUG(" Packets in Que %d\n", que_len);
        } else {
            osi_free(p_data);
            return;
        }
    }

    if (event == BTA_AV_MEDIA_CFG_EVT) {
        UINT8 *p_codec = (UINT8 *)p_data;
        btc_msg_t msg;
        btc_av_args_t arg;

        /* Decoder reset runs on BTC with CONFIG_EVT (same task as decode). */

        msg.sig = BTC_SIG_API_CB;
        msg.pid = BTC_PID_A2DP;
        msg.act = BTC_AV_CONFIG_EVT;
        memset(&arg, 0, sizeof(btc_av_args_t));
        arg.config.hndl = p_cb->bta_handle;
        /* Published on the BTC task. A CLOSE already in that queue clears the
         * snapshot, and this event, queued after it, stores the new one. */
        arg.config.has_codec = TRUE;
        memcpy(arg.config.codec_info, p_codec, AVDT_CODEC_SIZE);

        if (p_codec[BTA_AV_CODEC_TYPE_IDX] == A2D_MEDIA_CT_SBC) {
            tA2D_SBC_CIE sbc_cie;
            a2d_status = A2D_ParsSbcInfo(&sbc_cie, p_codec, FALSE);
            if (a2d_status == A2D_SUCCESS) {
                arg.config.mcc.type = ESP_A2D_MCT_SBC;
                memcpy(&arg.config.mcc.cie.sbc_info, p_codec + BTC_AV_SBC_CIE_OFFSET, BTC_AV_SBC_CIE_LEN);
                btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
            } else {
                BTC_TRACE_ERROR("A2D_ParsSbcInfo fail:%d", a2d_status);
            }
        }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
        else if (p_codec[BTA_AV_CODEC_TYPE_IDX] == A2D_MEDIA_CT_M24) {
            tA2D_M24_CIE m24_cie;
            a2d_status = A2D_ParsM24Info(&m24_cie, p_codec, FALSE);
            if (a2d_status == A2D_SUCCESS) {
                arg.config.mcc.type = ESP_A2D_MCT_M24;
                memcpy(&arg.config.mcc.cie.m24_info, p_codec + BTC_AV_M24_CIE_OFFSET, BTC_AV_M24_CIE_LEN);
                btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
            } else {
                BTC_TRACE_ERROR("A2D_ParsM24Info fail:%d", a2d_status);
            }
        }
#endif
        else {
            BTC_TRACE_ERROR("bte_av_media_sink_callback: unsup_codec 0x%02x", p_codec[BTA_AV_CODEC_TYPE_IDX]);
        }
    }
    UNUSED(que_len);
}

static void bte_av_media_sink_cback_0(tBTA_AV_EVT event, tBTA_AV_MEDIA *p_data)
{
    bte_av_media_sink_cback_impl(0, event, p_data);
}

#if (BTC_AV_MAX_CONN > 1)
static void bte_av_media_sink_cback_1(tBTA_AV_EVT event, tBTA_AV_MEDIA *p_data)
{
    bte_av_media_sink_cback_impl(1, event, p_data);
}
#endif

/* one media callback per stream, entries beyond BTC_AV_MAX_CONN stay unused */
static tBTA_AV_DATA_CBACK * const btc_av_sink_data_cbacks[BTA_AV_NUM_STRS] = {
    bte_av_media_sink_cback_0,
#if (BTC_AV_MAX_CONN > 1)
    bte_av_media_sink_cback_1,
#else
    NULL,
#endif
};
#else
static void bte_av_media_sink_cback_0(tBTA_AV_EVT event, tBTA_AV_MEDIA *p_data)
{
    UNUSED(event);
    UNUSED(p_data);
    BTC_TRACE_WARNING("%s : event %u\n", __func__, event);
}

static tBTA_AV_DATA_CBACK * const btc_av_sink_data_cbacks[BTA_AV_NUM_STRS] = {
    bte_av_media_sink_cback_0,
    NULL,
};
#endif

#if BTC_AV_SRC_INCLUDED
static void bte_av_media_source_callback(tBTA_AV_EVT event, tBTA_AV_MEDIA *p_data)
{
    tA2D_STATUS a2d_status;

    /* Runs in the BTA context, where the control block may already be gone */
    if (!btc_av_is_alive()) {
        BTC_TRACE_WARNING("%s : A2DP is not initialized, event %u\n", __func__, event);
        return;
    }

    if (event == BTA_AV_MEDIA_CFG_EVT) {
        UINT8 *p_codec = (UINT8 *)p_data;
        btc_msg_t msg = {0};
        btc_av_args_t arg = {0};

        if (p_codec[BTA_AV_CODEC_TYPE_IDX] == A2D_MEDIA_CT_SBC) {
            tA2D_SBC_CIE sbc_cie;
            a2d_status = A2D_ParsSbcInfo(&sbc_cie, p_codec, FALSE);
            if (a2d_status != A2D_SUCCESS) {
                BTC_TRACE_ERROR("A2D_ParsSbcInfo fail:%d", a2d_status);
                return;
            }
            arg.config.mcc.type = ESP_A2D_MCT_SBC;
            memcpy(&arg.config.mcc.cie.sbc_info, p_codec + BTC_AV_SBC_CIE_OFFSET, BTC_AV_SBC_CIE_LEN);
        }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
        else if (p_codec[BTA_AV_CODEC_TYPE_IDX] == A2D_MEDIA_CT_M24) {
            tA2D_M24_CIE m24_cie;
            a2d_status = A2D_ParsM24Info(&m24_cie, p_codec, FALSE);
            if (a2d_status != A2D_SUCCESS) {
                BTC_TRACE_ERROR("A2D_ParsM24Info fail:%d", a2d_status);
                return;
            }
            arg.config.mcc.type = ESP_A2D_MCT_M24;
            memcpy(&arg.config.mcc.cie.m24_info, p_codec + BTC_AV_M24_CIE_OFFSET, BTC_AV_M24_CIE_LEN);
        }
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
        else if (p_codec[BTA_AV_CODEC_TYPE_IDX] == A2D_MEDIA_CT_NON_A2DP) {
            btc_av_vendor_info_to_mcc(p_codec, &arg.config.mcc);
        }
#endif
        else {
            BTC_TRACE_WARNING("bte_av_media_source_callback: unsup_codec 0x%02x", p_codec[BTA_AV_CODEC_TYPE_IDX]);
            return;
        }

#if (BTC_AV_EXT_CODEC == TRUE)
        btc_av_src_cfg_set(p_codec);
#endif
        msg.sig = BTC_SIG_API_CB;
        msg.pid = BTC_PID_A2DP;
        msg.act = BTC_AV_CONFIG_EVT;
        arg.config.hndl = btc_av_cb.bta_handle;
        btc_transfer_context(&msg, &arg, sizeof(btc_av_args_t), NULL, NULL);
    }
}
#else
static void bte_av_media_source_callback(tBTA_AV_EVT event, tBTA_AV_MEDIA *p_data)
{
    UNUSED(event);
    UNUSED(p_data);
    BTC_TRACE_WARNING("%s : event %u\n", __func__, event);
}
#endif

/* the source role only ever uses a single stream */
static tBTA_AV_DATA_CBACK * const btc_av_source_data_cbacks[BTA_AV_NUM_STRS] = {
    bte_av_media_source_callback,
    NULL,
};

#if (BTC_AV_EXT_CODEC == TRUE)

tBTC_AV_CODEC_INFO *btc_av_codec_cap_get(void)
{
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_common.codec_caps == NULL) {
        return NULL;
    }
#endif
    return btc_av_common.codec_caps;
}

static BOOLEAN btc_av_sep_mcc_caps_valid(BOOLEAN is_sink, const esp_a2d_mcc_t *mcc)
{
    /* Mandatory bits per A2DP v1.4.1 Get All Capabilities (Tables 4.2–4.7, 4.14–4.20). */
    if (mcc->type == ESP_A2D_MCT_SBC) {
        const esp_a2d_cie_sbc_t *sbc = &mcc->cie.sbc_info;
        if (!sbc->samp_freq || !sbc->ch_mode || !sbc->block_len ||
            !sbc->num_subbands || !sbc->alloc_mthd ||
            sbc->min_bitpool < A2D_SBC_IE_MIN_BITPOOL || sbc->max_bitpool > A2D_SBC_IE_MAX_BITPOOL ||
            sbc->max_bitpool < sbc->min_bitpool) {
            return FALSE;
        }
        /* Table 4.4: block length 4/8/12/16 mandatory for SRC and SNK. */
        if ((sbc->block_len & BTC_AV_SBC_BLOCK_LEN_ALL) != BTC_AV_SBC_BLOCK_LEN_ALL) {
            return FALSE;
        }
        if (is_sink) {
            /* Tables 4.2, 4.3, 4.5, 4.6, 4.7: 44.1+48, all channel modes,
             * both subbands, SNR+Loudness, min bitpool 2, max >= HQ JS 44.1. */
            return ((sbc->samp_freq & (ESP_A2D_SBC_CIE_SF_44K | ESP_A2D_SBC_CIE_SF_48K)) ==
                    (ESP_A2D_SBC_CIE_SF_44K | ESP_A2D_SBC_CIE_SF_48K)) &&
                   ((sbc->ch_mode & BTC_AV_SBC_CH_MODE_ALL) == BTC_AV_SBC_CH_MODE_ALL) &&
                   ((sbc->num_subbands & BTC_AV_SBC_NUM_SUBBANDS_ALL) == BTC_AV_SBC_NUM_SUBBANDS_ALL) &&
                   ((sbc->alloc_mthd & BTC_AV_SBC_ALLOC_MTHD_ALL) == BTC_AV_SBC_ALLOC_MTHD_ALL) &&
                   (sbc->min_bitpool == A2D_SBC_IE_MIN_BITPOOL) &&
                   (sbc->max_bitpool >= BTC_AV_SBC_SNK_HQ_BITPOOL);
        }
        /* SRC: Table 4.2 C1 (44.1 or 48), Table 4.3 Mono + C1 stereo family,
         * Table 4.5 subbands 8, Table 4.6 Loudness. */
        return ((sbc->samp_freq & (ESP_A2D_SBC_CIE_SF_44K | ESP_A2D_SBC_CIE_SF_48K)) != 0) &&
               (sbc->ch_mode & ESP_A2D_SBC_CIE_CH_MODE_MONO) &&
               (sbc->ch_mode & BTC_AV_SBC_CH_MODE_SRC_C1) &&
               (sbc->num_subbands & ESP_A2D_SBC_CIE_NUM_SUBBANDS_8) &&
               (sbc->alloc_mthd & ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS);
    }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    if (mcc->type == ESP_A2D_MCT_M24) {
        const esp_a2d_cie_m24_t *m24 = &mcc->cie.m24_info;
        /* Table 4.14: MPEG-2 AAC LC mandatory. Table 4.16: DRC not with MPEG-2 AAC LC only. */
        if (!(m24->obj_type & ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC) ||
            !(m24->samp_freq1 | m24->samp_freq2) || !m24->ch) {
            return FALSE;
        }
        if (m24->obj_type == ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC && m24->drc) {
            return FALSE;
        }
        if (is_sink) {
            /* Tables 4.17, 4.18, 4.20: 44.1+48, ch 1+2, VBR. */
            return (m24->samp_freq1 & ESP_A2D_M24_CIE_SF1_44K) &&
                   (m24->samp_freq2 & ESP_A2D_M24_CIE_SF2_48K) &&
                   ((m24->ch & BTC_AV_M24_CH_1_2) == BTC_AV_M24_CH_1_2) &&
                   m24->vbr;
        }
        /* SRC: Table 4.17 C1 (44.1 or 48), Table 4.18 C1 (1 or 2 ch). */
        return ((m24->samp_freq1 & ESP_A2D_M24_CIE_SF1_44K) ||
                (m24->samp_freq2 & ESP_A2D_M24_CIE_SF2_48K)) &&
               (m24->ch & BTC_AV_M24_CH_1_2);
    }
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    if (mcc->type == ESP_A2D_MCT_NON_A2DP) {
        /* Source only; the application checks its own value octets. */
        return !is_sink && mcc->cie.vendor_info.value_len <= ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX;
    }
#endif
    return FALSE;
}

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
/* In BTC. The ops are read and called under the global lock (btc_av_vendor_*()), so a new pointer
 * applies from the next call on. */
static void btc_a2d_src_reg_vendor_codec_ops(const esp_a2d_vendor_codec_ops_t *ops)
{
    if (!btc_av_is_alive() || btc_av_common.service_id != BTA_A2DP_SOURCE_SERVICE_ID) {
        BTC_TRACE_WARNING("%s: A2DP source is not initialized", __func__);
        return;
    }
    osi_mutex_global_lock();
    btc_av_vendor_ops = ops;
    osi_mutex_global_unlock();
}

_Static_assert(ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX == A2D_VENDOR_VALUE_LEN_MAX,
               "ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX must match A2D_VENDOR_VALUE_LEN_MAX");

BOOLEAN btc_av_vendor_mcc_to_info(const esp_a2d_mcc_t *mcc, UINT8 *info)
{
    const esp_a2d_cie_vendor_t *v = &mcc->cie.vendor_info;
    tA2D_VENDOR_CIE cie;

    if (mcc->type != ESP_A2D_MCT_NON_A2DP || v->value_len > ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX) {
        return FALSE;
    }
    const UINT8 *p = v->vendor_id;
    STREAM_TO_UINT32(cie.vendor_id, p);
    p = v->codec_id;
    STREAM_TO_UINT16(cie.codec_id, p);
    cie.value_len = v->value_len;
    memcpy(cie.value, v->value, v->value_len);
    /* zero-padded, so that equal configurations compare equal over AVDT_CODEC_SIZE */
    memset(info, 0, AVDT_CODEC_SIZE);
    return A2D_BldVendorInfo(AVDT_MEDIA_AUDIO, &cie, info) == A2D_SUCCESS;
}

void btc_av_vendor_info_to_mcc(const UINT8 *info, esp_a2d_mcc_t *mcc)
{
    esp_a2d_cie_vendor_t *v = &mcc->cie.vendor_info;
    tA2D_VENDOR_CIE cie;

    memset(mcc, 0, sizeof(*mcc));
    mcc->type = ESP_A2D_MCT_NON_A2DP;
    if (A2D_ParsVendorInfo(&cie, info) != A2D_SUCCESS) {
        return;
    }
    UINT8 *p = v->vendor_id;
    UINT32_TO_STREAM(p, cie.vendor_id);
    p = v->codec_id;
    UINT16_TO_STREAM(p, cie.codec_id);
    v->value_len = cie.value_len;
    memcpy(v->value, cie.value, cie.value_len);
}

BOOLEAN btc_av_vendor_info_len_ok(const UINT8 *info)
{
    return info[0] >= A2D_VENDOR_VALUE_IDX - 1 && info[0] + 1 <= AVDT_CODEC_SIZE;
}

BOOLEAN btc_av_vendor_same_codec(const UINT8 *a, const UINT8 *b)
{
    return a[BTA_AV_CODEC_TYPE_IDX] == A2D_MEDIA_CT_NON_A2DP && b[BTA_AV_CODEC_TYPE_IDX] == A2D_MEDIA_CT_NON_A2DP &&
           btc_av_vendor_info_len_ok(a) && btc_av_vendor_info_len_ok(b) &&
           memcmp(a + A2D_VENDOR_ID_IDX, b + A2D_VENDOR_ID_IDX, A2D_VENDOR_IDS_LEN) == 0;
}

/* Default check: every value octet is a bit mask. The config has as many value octets as the
 * capability and sets no bit the capability lacks. */
static BOOLEAN btc_av_vendor_bits_in_caps(const UINT8 *p_caps, const UINT8 *p_cfg)
{
    if (p_cfg[0] != p_caps[0]) {
        return FALSE;
    }
    for (UINT8 i = A2D_VENDOR_VALUE_IDX; i <= p_cfg[0]; i++) {
        if (p_cfg[i] & ~p_caps[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

BOOLEAN btc_av_vendor_cfg_in_caps(const UINT8 *p_local_caps, const UINT8 *p_cfg)
{
    if (!btc_av_vendor_same_codec(p_local_caps, p_cfg)) {
        return FALSE;
    }
    /* The ops stay valid until ESP_A2D_DEINIT_SUCCESS: copy the callback and its arguments under
     * the lock, and call it after unlocking */
    bool (*cfg_in_caps)(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *cfg) = NULL;
    esp_a2d_mcc_t local_caps, cfg;
    BOOLEAN fits = FALSE;

    osi_mutex_global_lock();
    if (btc_av_vendor_ops != NULL && btc_av_vendor_ops->cfg_in_caps != NULL) {
        cfg_in_caps = btc_av_vendor_ops->cfg_in_caps;
        btc_av_vendor_info_to_mcc(p_local_caps, &local_caps);
        btc_av_vendor_info_to_mcc(p_cfg, &cfg);
    } else {
        fits = btc_av_vendor_bits_in_caps(p_local_caps, p_cfg);
    }
    osi_mutex_global_unlock();

    if (cfg_in_caps != NULL) {
        fits = cfg_in_caps(&local_caps, &cfg);
    }
    return fits;
}

BOOLEAN btc_av_vendor_select_cfg(const UINT8 *p_local_caps, const UINT8 *p_peer_caps, UINT8 *p_cfg)
{
    if (!btc_av_vendor_same_codec(p_local_caps, p_peer_caps) || !btc_av_vendor_same_codec(p_local_caps, p_cfg)) {
        return FALSE;
    }
    /* as in btc_av_vendor_cfg_in_caps(): the callback runs after unlocking */
    bool (*select_cfg)(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *peer_caps, esp_a2d_mcc_t *cfg) = NULL;
    esp_a2d_mcc_t local_caps, peer_caps, cfg;
    BOOLEAN selected = FALSE;

    osi_mutex_global_lock();
    if (btc_av_vendor_ops != NULL && btc_av_vendor_ops->select_cfg != NULL) {
        select_cfg = btc_av_vendor_ops->select_cfg;
        btc_av_vendor_info_to_mcc(p_local_caps, &local_caps);
        btc_av_vendor_info_to_mcc(p_peer_caps, &peer_caps);
        btc_av_vendor_info_to_mcc(p_cfg, &cfg);
    } else {
        selected = btc_av_vendor_bits_in_caps(p_peer_caps, p_cfg);
    }
    osi_mutex_global_unlock();

    if (select_cfg != NULL) {
        UINT8 info[AVDT_CODEC_SIZE];

        selected = select_cfg(&local_caps, &peer_caps, &cfg) && btc_av_vendor_mcc_to_info(&cfg, info) &&
                   btc_av_vendor_same_codec(p_local_caps, info);
        if (selected) {
            memcpy(p_cfg, info, AVDT_CODEC_SIZE);
        }
    }
    return selected;
}

BOOLEAN btc_av_vendor_no_rtp_hdr(const UINT8 *p_cfg)
{
    BOOLEAN no_rtp_hdr = FALSE;
    if (!btc_av_vendor_info_len_ok(p_cfg)) {
        return FALSE;
    }
    /* as in btc_av_vendor_cfg_in_caps(): the callback runs after unlocking */
    bool (*no_rtp_hdr_cb)(const esp_a2d_mcc_t *cfg) = NULL;
    esp_a2d_mcc_t cfg;

    osi_mutex_global_lock();
    if (btc_av_vendor_ops != NULL && btc_av_vendor_ops->no_rtp_hdr != NULL) {
        no_rtp_hdr_cb = btc_av_vendor_ops->no_rtp_hdr;
        btc_av_vendor_info_to_mcc(p_cfg, &cfg);
    }
    osi_mutex_global_unlock();

    if (no_rtp_hdr_cb != NULL) {
        no_rtp_hdr = no_rtp_hdr_cb(&cfg);
    }
    return no_rtp_hdr;
}
#endif

static void btc_av_reg_sep(uint8_t tsep, uint8_t seid, esp_a2d_mcc_t *mcc)
{
    tBTA_AV_DATA_CBACK * const *pp_data_cback = NULL;
    esp_a2d_cb_param_t param;
    tBTA_AV_CODEC codec_type = ESP_A2D_MCT_NON_A2DP;
    UINT8 index;
    tBTC_AV_CODEC_INFO *codec_caps;

    param.a2d_sep_reg_stat.seid = seid;
    if (!btc_av_is_alive() ||
            btc_sm_get_state(btc_av_cb_first()->sm_handle) != BTC_AV_STATE_IDLE) {
        param.a2d_sep_reg_stat.reg_state = ESP_A2D_SEP_REG_INVALID_STATE;
        btc_a2d_cb_to_app(ESP_A2D_SEP_REG_STATE_EVT, &param);
        BTC_TRACE_WARNING("%s: try to reg sep when a2dp not init or connected", __func__);
        return;
    }

    if (!btc_av_sep_mcc_caps_valid((tsep == AVDT_TSEP_SNK), mcc)) {
        param.a2d_sep_reg_stat.reg_state = ESP_A2D_SEP_REG_UNSUPPORTED;
        btc_a2d_cb_to_app(ESP_A2D_SEP_REG_STATE_EVT, &param);
        BTC_TRACE_WARNING("%s: refuse seid %d codec 0x%02x, A2DP capability check failed",
                          __func__, seid, mcc->type);
        return;
    }

    /*
     * A2DP requires at least one SBC SEP. Reject a non-SBC registration that
     * would overwrite the last remaining SBC capability.
     */
    if (mcc->type != ESP_A2D_MCT_SBC) {
        BOOLEAN has_other_sbc = FALSE;
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            if (index != seid && btc_av_common.codec_caps[index].id == BTC_AV_CODEC_SBC) {
                has_other_sbc = TRUE;
                break;
            }
        }
        if (!has_other_sbc) {
            param.a2d_sep_reg_stat.reg_state = ESP_A2D_SEP_REG_SBC_REQUIRED;
            btc_a2d_cb_to_app(ESP_A2D_SEP_REG_STATE_EVT, &param);
            BTC_TRACE_WARNING("%s: refuse seid %d codec 0x%02x, at least one SBC SEP is required",
                              __func__, seid, mcc->type);
            return;
        }
    }

    if (tsep == AVDT_TSEP_SNK) {
        pp_data_cback = btc_av_sink_data_cbacks;
    }
    else {
        pp_data_cback = btc_av_source_data_cbacks;
    }

    codec_caps = btc_av_common.codec_caps;

    switch (mcc->type) {
        case ESP_A2D_MCT_SBC: {
            codec_type = BTA_AV_CODEC_SBC;
            codec_caps[seid].id = BTC_AV_CODEC_SBC;
            A2D_BldSbcInfo(A2D_MEDIA_TYPE_AUDIO, (tA2D_SBC_CIE *)&btc_av_sbc_default_config, codec_caps[seid].info);
            /* overwrite sbc cie */
            memcpy(codec_caps[seid].info + A2D_SBC_CIE_OFF, &mcc->cie, A2D_SBC_CIE_LEN);
            break;
        }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
        case ESP_A2D_MCT_M24: {
            codec_type = BTA_AV_CODEC_M24;
            codec_caps[seid].id = BTC_AV_CODEC_M24;
            A2D_BldM24Info(A2D_MEDIA_TYPE_AUDIO, (tA2D_M24_CIE *)&btc_av_m24_default_config, codec_caps[seid].info);
            /* overwrite m24 cie */
            memcpy(codec_caps[seid].info + A2D_M24_CIE_OFF, &mcc->cie, A2D_M24_CIE_LEN);
            break;
        }
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
        case ESP_A2D_MCT_NON_A2DP:
            /* btc_av_sep_mcc_caps_valid() already checked what this needs */
            (void)btc_av_vendor_mcc_to_info(mcc, codec_caps[seid].info);
            codec_type = BTA_AV_CODEC_NON_A2DP;
            codec_caps[seid].id = BTC_AV_CODEC_NON_A2DP;
            break;
#endif
        default: {
            param.a2d_sep_reg_stat.reg_state = ESP_A2D_SEP_REG_UNSUPPORTED;
            btc_a2d_cb_to_app(ESP_A2D_SEP_REG_STATE_EVT, &param);
            BTC_TRACE_WARNING("%s: unsupported codec type %d", __func__, mcc->type);
            return;
        }
    }
    BTA_AvRegSEP(BTA_AV_CHNL_AUDIO, seid, tsep, codec_type, codec_caps[seid].info, pp_data_cback);
}

#endif

/*******************************************************************************
**
** Function         btc_av_execute_service
**
** Description      Initializes/Shuts down the service
**
** Returns          BT_STATUS_SUCCESS on success, BT_STATUS_FAIL otherwise
**
*******************************************************************************/
bt_status_t btc_av_execute_service(BOOLEAN b_enable, UINT8 tsep)
{
    tBTA_AV_DATA_CBACK * const *pp_data_cback;
    /* the source role never uses more than one connection */
    UINT8 conn_num = (tsep == AVDT_TSEP_SNK) ? BTC_AV_MAX_CONN : 1;

    if (b_enable) {
        if (tsep == AVDT_TSEP_SNK) {
            pp_data_cback = btc_av_sink_data_cbacks;
        }
        else {
            pp_data_cback = btc_av_source_data_cbacks;
        }
        /* TODO: Removed BTA_SEC_AUTHORIZE since the Java/App does not
         * handle this request in order to allow incoming connections to succeed.
         * We need to put this back once support for this is added */

        /* Added BTA_AV_FEAT_NO_SCO_SSPD - this ensures that the BTA does not
         * auto-suspend av streaming on AG events(SCO or Call). The suspend shall
         * be initiated by the app/audioflinger layers */
        if (g_av_with_rc) {
            tBTA_AV_FEAT av_feat = BTA_AV_FEAT_NO_SCO_SSPD |
                                   BTA_AV_FEAT_RCTG | BTA_AV_FEAT_METADATA | BTA_AV_FEAT_VENDOR |
                                   BTA_AV_FEAT_RCCT | BTA_AV_FEAT_ADV_CTRL | BTA_AV_FEAT_DELAY_RPT;
            if (btc_avrc_tg_app_settings_enabled()) {
                av_feat |= BTA_AV_FEAT_APP_SETTING;
            }
            BTC_TRACE_WARNING("A2DP Enable with AVRC")
            BTA_AvEnable(BTA_SEC_AUTHENTICATE, av_feat, bte_av_callback);
        } else {
            BTC_TRACE_WARNING("A2DP Enable without AVRC")
            BTA_AvEnable(BTA_SEC_AUTHENTICATE, BTA_AV_FEAT_NO_SCO_SSPD | BTA_AV_FEAT_DELAY_RPT, bte_av_callback);
        }
        /* Register one stream per simultaneous connection. Each gets its own
         * media callback, which is how received media packets are attributed to
         * a connection later on. */
        for (UINT8 i = 0; i < conn_num; i++) {
            BTA_AvRegister(BTA_AV_CHNL_AUDIO, BTC_AV_SERVICE_NAME, 0, pp_data_cback[i],
                           &bta_av_a2d_cos, g_av_with_rc ? &bta_avrc_cos : NULL, tsep);
        }
    } else {
        if (!btc_av_cb_allocated()) {
            return BT_STATUS_FAIL;
        }
        for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
            if (btc_av_cb_idx(i)->bta_handle != 0) {
                BTA_AvDeregister(btc_av_cb_idx(i)->bta_handle);
            }
        }
        BTA_AvDisable();
    }
    return BT_STATUS_SUCCESS;
}

/*******************************************************************************
**
** Function         btc_av_source_execute_service
**
** Description      Initializes/Shuts down the A2DP source service
**
** Returns          BT_STATUS_SUCCESS on success, BT_STATUS_FAIL otherwise
**
*******************************************************************************/
bt_status_t btc_av_source_execute_service(BOOLEAN b_enable)
{
    return btc_av_execute_service(b_enable, AVDT_TSEP_SRC);
}

/*******************************************************************************
**
** Function         btc_av_sink_execute_service
**
** Description      Initializes/Shuts down the service
**
** Returns          BT_STATUS_SUCCESS on success, BT_STATUS_FAIL otherwise
**
*******************************************************************************/
bt_status_t btc_av_sink_execute_service(BOOLEAN b_enable)
{
    bt_status_t ret = btc_av_execute_service(b_enable, AVDT_TSEP_SNK);
    if (ret != BT_STATUS_SUCCESS) {
        return ret;
    }
#if (BTA_AV_SINK_INCLUDED == TRUE)
    BTA_AvEnable_Sink(b_enable);
#endif
    return BT_STATUS_SUCCESS;
}

BOOLEAN btc_av_is_started(void)
{
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return FALSE;
    }
#endif
    for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
        if (btc_av_cb_idx(i)->sm_handle != NULL &&
                btc_sm_get_state(btc_av_cb_idx(i)->sm_handle) == BTC_AV_STATE_STARTED) {
            return TRUE;
        }
    }
    return FALSE;
}

/*******************************************************************************
 *
 * Function         btc_av_get_service_id
 *
 * Description      Get the current AV service ID.
 *
 * Returns          The stream endpoint type: either BTA_A2DP_SOURCE_SERVICE_ID or
 *                  BTA_A2DP_SINK_SERVICE_ID.
 *
 ******************************************************************************/
uint8_t btc_av_get_service_id(void)
{
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return 0;
    }
#endif
    return btc_av_common.service_id;
}

/*******************************************************************************
 *
 * Function         btc_av_get_peer_sep
 *
 * Description      Get the stream endpoint type.
 *
 * Returns          The stream endpoint type: either AVDT_TSEP_SRC or
 *                  AVDT_TSEP_SNK.
 *
 ******************************************************************************/

/*******************************************************************************
**
** Function         btc_av_get_active_peer
**
** Description      Get the connection handle of the peer selected for rendering
**
** Returns          TRUE when a peer is selected
**
*******************************************************************************/
BOOLEAN btc_av_get_active_peer(esp_a2d_conn_hdl_t *conn_hdl)
{
    btc_av_cb_t *p_cb = btc_av_active_cb();

    if (p_cb == NULL || conn_hdl == NULL || p_cb->bta_handle == ESP_A2D_INVALID_CONN_HDL) {
        return FALSE;
    }
    *conn_hdl = p_cb->bta_handle;
    return TRUE;
}

#if BTC_AV_SINK_INCLUDED
/*******************************************************************************
**
** Function         btc_a2d_sink_get_active_device
**
** Description      Report the peer currently selected for rendering. Runs in
**                  the BTC task so the snapshot is not taken from the API task.
**
** Returns          void
**
*******************************************************************************/
static void btc_a2d_sink_get_active_device(void)
{
    btc_av_cb_t *p_cb = NULL;
    esp_a2d_conn_hdl_t conn_hdl;

    if (btc_av_get_active_peer(&conn_hdl)) {
        p_cb = btc_av_find_cb_by_hndl(conn_hdl);
    }
    btc_av_report_active_device(p_cb, TRUE);
}
#endif /* BTC_AV_SINK_INCLUDED */

/*******************************************************************************
**
** Function         btc_av_set_active_peer
**
** Description      Choose which connected peer gets rendered. The peer only
**                  needs to be connected (OPENED or STARTED). A started peer
**                  on the other connection is paused/suspended. An idle
**                  (OPENED) target is sent AVRCP Play so it can start. If a
**                  stack Play/Pause pair for either peer is still outstanding,
**                  the request is rejected and the selection stays as it is.
**
** Returns          TRUE when the peer became the active one
**
*******************************************************************************/
BOOLEAN btc_av_set_active_peer(esp_a2d_conn_hdl_t conn_hdl)
{
#if BTC_AV_SINK_INCLUDED
    btc_av_cb_t *p_cb = NULL;
    btc_av_cb_t *p_prev = NULL;
    btc_sm_state_t state;
    esp_bt_status_t status;

    /* Sink-only API */
    if (btc_av_get_service_id() != BTA_A2DP_SINK_SERVICE_ID) {
        BTC_TRACE_WARNING("local service is not the sink role, reject set-active");
        status = ESP_BT_STATUS_FAIL;
        goto _error;
    }

    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        status = ESP_BT_STATUS_PARM_INVALID;
        goto _error;
    }

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        status =  ESP_BT_STATUS_NOT_READY;
        goto _error;
    }
#endif
    p_cb = btc_av_find_cb_by_hndl(conn_hdl);
    if (p_cb == NULL || p_cb->sm_handle == NULL) {
        BTC_TRACE_WARNING("peer is not connected, cannot make it active");
        status =  ESP_BT_STATUS_FAIL;
        goto _error;
    }
    state = btc_sm_get_state(p_cb->sm_handle);
    if (state != BTC_AV_STATE_OPENED && state != BTC_AV_STATE_STARTED) {
        BTC_TRACE_WARNING("peer is not connected, cannot make it active");
        status =  ESP_BT_STATUS_FAIL;
        goto _error;
    }
    /* Do not change the selection while a stack Play/Pause pair is still
     * outstanding. A failure status leaves the current device rendered, and
     * the caller can retry. No AVRCP session is not busy: those commands
     * stay a silent skip. */
    if (state != BTC_AV_STATE_STARTED &&
            btc_rc_stack_pt_busy_peer(p_cb->peer_bda.address)) {
        BTC_TRACE_WARNING("stack Play/Pause still outstanding, reject set-active");
        status = ESP_BT_STATUS_BUSY;
        goto _error;
    }
    if (btc_av_common.active_idx != (int)p_cb->idx) {
        p_prev = btc_av_active_cb();

        if (p_prev != NULL && p_prev->sm_handle != NULL &&
                btc_sm_get_state(p_prev->sm_handle) == BTC_AV_STATE_STARTED &&
                btc_rc_stack_pt_busy_peer(p_prev->peer_bda.address)) {
            BTC_TRACE_WARNING("stack Play/Pause still outstanding, reject set-active");
            status = ESP_BT_STATUS_BUSY;
            goto _error;
        }
        btc_av_take_over_active(p_cb, TRUE);
    } else {
        /* already the rendered peer; still ack the set-active request */
        btc_av_report_active_device(p_cb, TRUE);
    }
    /* Idle source: AVRCP Play asks the phone to start. Other Starts stay
     * suppressed until this peer enters STARTED. */
    if (state != BTC_AV_STATE_STARTED) {
        btc_rc_play_peer(p_cb->peer_bda.address);
    }
    return TRUE;
#else
    UNUSED(conn_hdl);
    return FALSE;
#endif /* BTC_AV_SINK_INCLUDED */

_error:
#if BTC_AV_SINK_INCLUDED
    {
        esp_a2d_cb_param_t param;
        memset(&param, 0, sizeof(esp_a2d_cb_param_t));

        param.a2d_snk_active_device.status = status;
        param.a2d_snk_active_device.conn_hdl = conn_hdl;
        if (p_cb != NULL) {
            memcpy(param.a2d_snk_active_device.remote_bda, p_cb->peer_bda.address,
                   sizeof(esp_bd_addr_t));
        }
        btc_a2d_cb_to_app(ESP_A2D_SNK_ACTIVE_DEVICE_EVT, &param);
    }
#endif
    return FALSE;
}

uint8_t btc_av_get_peer_sep(void)
{
    btc_av_cb_t *p_cb = btc_av_any_connected_cb();

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return AVDT_TSEP_SRC;
    }
#endif
    return (p_cb != NULL) ? p_cb->peer_sep : btc_av_cb_first()->peer_sep;
}
/*******************************************************************************
**
** Function         btc_av_is_peer_edr
**
** Description      Check if the connected a2dp device supports
**                  EDR or not. Only when connected this function
**                  will accurately provide a true capability of
**                  remote peer. If not connected it will always be false.
**
** Returns          TRUE if remote device is capable of EDR
**
*******************************************************************************/
BOOLEAN btc_av_is_peer_edr(void)
{
    btc_av_cb_t *p_cb = btc_av_any_connected_cb();

    BTC_ASSERTC(p_cb != NULL, "No active a2dp connection\n", 0);

    if (p_cb != NULL && p_cb->edr) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/******************************************************************************
**
** Function        btc_av_clear_remote_suspend_flag
**
** Description     Clears BTC_AV_FLAG_REMOTE_SUSPEND on every connection
**
** Returns          void
******************************************************************************/
void btc_av_clear_remote_suspend_flag(void)
{
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return;
    }
#endif
    for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
        BTC_TRACE_DEBUG("idx %d flag :%x\n", i, btc_av_cb_idx(i)->flags);
        btc_av_cb_idx(i)->flags &= ~BTC_AV_FLAG_REMOTE_SUSPEND;
    }
}

static void btc_av_disconnect_req(esp_a2d_conn_hdl_t conn_hdl)
{
    btc_av_cb_t *p_cb;
    btc_av_disconn_req_t disconn_req;

    CHECK_BTAV_INIT();

    p_cb = btc_av_find_cb_by_hndl(conn_hdl);
    if (p_cb == NULL || p_cb->sm_handle == NULL ||
            btc_sm_get_state(p_cb->sm_handle) == BTC_AV_STATE_IDLE) {
        BTC_TRACE_WARNING("%s: bad conn hndl %u or no link\n", __func__, conn_hdl);
        return;
    }

    memcpy(&disconn_req.target_bda, &p_cb->peer_bda, sizeof(bt_bdaddr_t));
    btc_sm_dispatch(p_cb->sm_handle, BTC_AV_DISCONNECT_REQ_EVT, &disconn_req);
}

static void btc_av_disconnect_evt(esp_a2d_conn_hdl_t conn_hdl, bt_bdaddr_t *bda)
{
    /* TODO: sentinel for deprecated esp_a2d_sink_disconnect() /
     * esp_a2d_source_disconnect(). Remove this branch when those APIs are
     * deleted; a disconnect must already carry a real handle.
     */
    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        conn_hdl = btc_a2d_conn_hdl_get_by_bda(bda->address);
        if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
            BTC_TRACE_WARNING("%s: peer is not connected\n", __func__);
            /* No link: report the requested address. Another peer is connected:
             * do not report DISCONNECTED for this address.
             */
            if (btc_av_any_connected_cb() == NULL) {
                btc_report_connection_state(NULL, ESP_A2D_CONNECTION_STATE_DISCONNECTED, bda, 0, 0);
            }
            return;
        }
    }
    btc_av_disconnect_req(conn_hdl);
}

void btc_a2dp_call_handler(btc_msg_t *msg)
{
    btc_av_args_t *arg = (btc_av_args_t *)(msg->arg);
    switch (msg->act) {
#if BTC_AV_SINK_INCLUDED
    case BTC_AV_SINK_API_INIT_EVT: {
        btc_a2d_sink_init();
        // todo: callback to application
        break;
    }
#if (BTC_AV_EXT_CODEC == TRUE)
    case BTC_AV_SINK_API_REG_SEP_EVT: {
        btc_av_reg_sep(AVDT_TSEP_SNK, arg->reg_sep.seid, &arg->reg_sep.mcc);
        break;
    }
#endif
    case BTC_AV_SINK_API_DEINIT_EVT: {
        btc_a2d_sink_deinit();
        // todo: callback to application
        break;
    }
    case BTC_AV_SINK_API_CONNECT_EVT: {
        btc_a2d_sink_connect(&arg->connect);
        // todo: callback to application
        break;
    }
    case BTC_AV_SINK_API_DISCONNECT_EVT: {
        btc_av_disconnect_evt(arg->disconn.conn_hdl, &arg->disconn.bda);
        break;
    }
#if (BTC_AV_EXT_CODEC == TRUE)
    case BTC_AV_SINK_API_REG_AUDIO_DATA_CB_EVT: {
        btc_a2dp_sink_reg_audio_data_cb(arg->audio_data_cb);
        break;
    }
#else
    case BTC_AV_SINK_API_REG_DATA_CB_EVT: {
        btc_a2dp_sink_reg_data_cb(arg->data_cb);
        break;
    }
#endif
    case BTC_AV_SINK_API_SET_DELAY_VALUE_EVT: {
        btc_a2d_sink_set_delay_value(arg->delay_value);
        break;
    }
    case BTC_AV_SINK_API_GET_DELAY_VALUE_EVT: {
        btc_a2d_sink_get_delay_value();
        break;
    }
    case BTC_AV_SINK_API_GET_ACTIVE_DEVICE_EVT: {
        btc_a2d_sink_get_active_device();
        break;
    }
    case BTC_AV_SINK_API_SET_ACTIVE_DEVICE_EVT: {
        CHECK_BTAV_INIT();
        btc_av_set_active_peer(arg->set_active);
        break;
    }
#endif /* BTC_AV_SINK_INCLUDED */
#if BTC_AV_SRC_INCLUDED
    case BTC_AV_SRC_API_INIT_EVT: {
        btc_a2d_src_init();
        break;
    }
    case BTC_AV_SRC_API_SET_PREF_MCC_EVT: {
        btc_a2d_src_set_pref_mcc(arg->set_pref_mcc.conn_hdl, &arg->set_pref_mcc.pref_mcc);
        break;
    }
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    case BTC_AV_SRC_API_REG_VENDOR_OPS_EVT: {
        btc_a2d_src_reg_vendor_codec_ops(arg->vendor_ops);
        break;
    }
#endif
#if (BTC_AV_EXT_CODEC == TRUE)
    case BTC_AV_SRC_API_REG_SEP_EVT: {
        btc_av_reg_sep(AVDT_TSEP_SRC, arg->reg_sep.seid, &arg->reg_sep.mcc);
        break;
    }
#endif
    case BTC_AV_SRC_API_DEINIT_EVT: {
        btc_a2d_src_deinit();
        break;
    }
    case BTC_AV_SRC_API_CONNECT_EVT: {
        btc_a2d_src_connect(&arg->src_connect);
        break;
    }
    case BTC_AV_SRC_API_DISCONNECT_EVT: {
        btc_av_disconnect_evt(arg->src_disconn.conn_hdl, &arg->src_disconn.bda);
        break;
    }
#if (BTC_AV_EXT_CODEC == FALSE)
    case BTC_AV_SRC_API_REG_DATA_CB_EVT: {
        btc_a2dp_src_reg_data_cb(arg->src_data_cb);
        break;
    }
#endif
#endif /* BTC_AV_SRC_INCLUDED */
    case BTC_AV_API_MEDIA_CTRL_EVT: {
        esp_a2d_conn_hdl_t conn_hdl;

        CHECK_BTAV_INIT();
        conn_hdl = arg->media_ctrl.conn_hdl;
        /* TODO: sentinel for deprecated esp_a2d_media_ctrl(). Remove this
         * branch when that API is deleted; the message must already carry a
         * real handle.
         */
        if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
            conn_hdl = btc_a2d_conn_handle_get();
        }
        btc_a2dp_control_media_ctrl(arg->media_ctrl.ctrl, conn_hdl);
        break;
    }
#if BTC_A2DP_AUDIO_STATS
    case BTC_AV_API_AUDIO_STATS_GET_EVT: {
        esp_a2d_cb_param_t param = {0};
#if (BTC_AV_EXT_CODEC == TRUE)
        btc_av_cb_t *p_cb = btc_av_find_cb_by_hndl(arg->audio_stats_conn_hdl);
        /* External-codec source returns the buffer to the caller instead of dropping it. */
        if (p_cb != NULL && p_cb->peer_sep == AVDT_TSEP_SNK) {
            param.audio_stats.status = ESP_ERR_NOT_SUPPORTED;
        } else
#endif
        {
            param.audio_stats.status = btc_a2dp_audio_stats_get(arg->audio_stats_conn_hdl, &param.audio_stats.stats);
        }
        btc_a2d_cb_to_app(ESP_A2D_AUDIO_STATS_EVT, &param);
        break;
    }
#endif
    case BTC_AV_CONNECT_REQ_EVT: {
        btc_av_connect_req_t *connect_req = (btc_av_connect_req_t *)msg->arg;
        btc_av_cb_t *p_cb;

        CHECK_BTAV_INIT();
        if (btc_a2d_is_deinit_ongoing()) {
            btc_a2d_drop_queued_connect();
            break;
        }
        p_cb = btc_av_acquire_cb(&connect_req->target_bda);
        if (p_cb == NULL) {
            BTC_TRACE_WARNING("all a2dp connections are in use");
            btc_report_connection_state(NULL, ESP_A2D_CONNECTION_STATE_DISCONNECTED,
                                        &connect_req->target_bda, 0, 0);
            /* This request was not placed on the shared connect queue. */
            break;
        }
        btc_sm_dispatch(p_cb->sm_handle, msg->act, (char *)msg->arg);
        break;
    }
    // case BTC_AV_DISCONNECT_REQ_EVT:
    case BTC_AV_START_STREAM_REQ_EVT:
    case BTC_AV_SUSPEND_STREAM_REQ_EVT: {
        esp_a2d_conn_hdl_t conn_hdl = ESP_A2D_INVALID_CONN_HDL;
        btc_av_cb_t *p_cb;

        CHECK_BTAV_INIT();
        memcpy(&conn_hdl, msg->arg, sizeof(conn_hdl));
        p_cb = btc_av_find_cb_by_hndl(conn_hdl);
        if (p_cb == NULL || p_cb->sm_handle == NULL) {
            BTC_TRACE_WARNING("stream req: bad conn hndl %u", conn_hdl);
            break;
        }
        btc_sm_dispatch(p_cb->sm_handle, msg->act, NULL);
        break;
    }
    default:
        BTC_TRACE_WARNING("%s : unhandled event: %d\n", __FUNCTION__, msg->act);
    }
}

/*******************************************************************************
**
** Function         btc_av_route_cb_event
**
** Description      Find the control block a BTA AV callback event belongs to.
**                  Most events carry the stream handle, connection requests only
**                  carry the peer address and therefore may need a free control
**                  block to be assigned.
**
** Returns          Pointer to the control block, NULL when the event has to be
**                  dropped because no control block can take it
**
*******************************************************************************/
static btc_av_cb_t *btc_av_route_cb_event(uint8_t act, tBTA_AV *p_data)
{
    btc_av_cb_t *p_cb = NULL;
    bt_bdaddr_t bd_addr;

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return NULL;
    }
#endif

    switch (act) {
    case BTA_AV_DISABLE_EVT:
        /* no payload; any live state machine can release the profile */
        p_cb = btc_av_cb_first();
        return (p_cb->sm_handle != NULL) ? p_cb : NULL;

    case BTC_AV_CONFIG_EVT:
        /* posted by the media callback, which knows the stream it belongs to */
        return btc_av_find_cb_by_hndl(((btc_av_args_t *)p_data)->config.hndl);

    case BTA_AV_REGISTER_EVT: {
        /* hndl = (hdi + 1) | chnl. Map by hdi so the BTC slot index matches
         * the media cback index (cback_N was bound to that SCB at Register),
         * independent of REGISTER callback arrival order. */
        UINT8 hdi;

        if (p_data->registr.status != BTA_AV_SUCCESS) {
            return NULL;
        }
        hdi = (UINT8)(p_data->registr.hndl & BTA_AV_HNDL_MSK);
        if (hdi == 0 || hdi > BTC_AV_MAX_CONN) {
            BTC_TRACE_ERROR("REGISTER hndl 0x%x out of range (max %d)",
                            p_data->registr.hndl, BTC_AV_MAX_CONN);
            return NULL;
        }
        hdi--;
        p_cb = btc_av_cb_idx(hdi);
        if (p_cb->sm_handle == NULL) {
            BTC_TRACE_ERROR("REGISTER hndl 0x%x has no state machine at idx %d",
                            p_data->registr.hndl, hdi);
            return NULL;
        }
        return p_cb;
    }

    case BTA_AV_OPEN_EVT:
        return btc_av_find_cb_by_hndl(p_data->open.hndl);
    case BTA_AV_CLOSE_EVT:
        return btc_av_find_cb_by_hndl(p_data->close.hndl);
    case BTA_AV_START_EVT:
        return btc_av_find_cb_by_hndl(p_data->start.hndl);
    case BTA_AV_STOP_EVT:
    case BTA_AV_SUSPEND_EVT:
        return btc_av_find_cb_by_hndl(p_data->suspend.hndl);
    case BTA_AV_RECONFIG_EVT:
        return btc_av_find_cb_by_hndl(p_data->reconfig.hndl);
    case BTA_AV_REJECT_EVT:
        p_cb = btc_av_find_cb_by_hndl(p_data->reject.hndl);
        if (p_cb == NULL) {
            bdcpy(bd_addr.address, p_data->reject.bd_addr);
            p_cb = btc_av_find_cb_by_addr(&bd_addr);
        }
        return p_cb;

    case BTA_AV_PENDING_EVT:
        bdcpy(bd_addr.address, p_data->pend.bd_addr);
        p_cb = btc_av_acquire_cb(&bd_addr);
        if (p_cb == NULL) {
            /* every connection is taken, turn the incoming request down */
            BTC_TRACE_WARNING("no free a2dp connection, rejecting peer");
            BTA_AvDisconnect(p_data->pend.bd_addr);
        }
        return p_cb;

    case BTA_AV_INCOMING_CFG_EVT:
        bdcpy(bd_addr.address, p_data->incoming.bd_addr);
        return btc_av_acquire_cb(&bd_addr);

    case BTA_AV_RC_OPEN_EVT:
        bdcpy(bd_addr.address, p_data->rc_open.peer_addr);
        p_cb = btc_av_find_cb_by_addr(&bd_addr);
        break;
    case BTA_AV_RC_CLOSE_EVT:
        bdcpy(bd_addr.address, p_data->rc_close.peer_addr);
        p_cb = btc_av_find_cb_by_addr(&bd_addr);
        break;
    case BTA_AV_REMOTE_CMD_EVT:
    case BTA_AV_REMOTE_RSP_EVT:
    case BTA_AV_VENDOR_CMD_EVT:
    case BTA_AV_VENDOR_RSP_EVT:
    case BTA_AV_META_MSG_EVT:
    case BTA_AV_RC_FEAT_EVT:
    case BTA_AV_CA_STATUS_EVT:
    case BTA_AV_CA_DATA_EVT:
        /* AVRCP / Cover Art messages only carry the AVRCP handle, ask the
         * AVRCP layer which peer it belongs to so the matching A2DP state
         * machine sees it. rc_handle is the first field of these structs. */
        if (btc_rc_get_peer_by_handle(p_data->remote_cmd.rc_handle, bd_addr.address)) {
            p_cb = btc_av_find_cb_by_addr(&bd_addr);
        }
        break;

    default:
        break;
    }

    /* events without connection identity: the state machine only forwards them,
     * hand them to a connected control block if there is one */
    if (p_cb == NULL) {
        p_cb = btc_av_any_connected_cb();
    }
    if (p_cb == NULL) {
        p_cb = btc_av_cb_first();
    }
    return (p_cb->sm_handle != NULL) ? p_cb : NULL;
}

void btc_a2dp_cb_handler(btc_msg_t *msg)
{
    btc_av_cb_t *p_cb = btc_av_route_cb_event(msg->act, (tBTA_AV *)msg->arg);

    if (p_cb != NULL) {
#if BTC_AV_SINK_INCLUDED
        if (msg->act == BTC_AV_CONFIG_EVT) {
            btc_av_args_t *arg = (btc_av_args_t *)msg->arg;

            /* Before the state machine: IDLE entered by an earlier CLOSE must
             * not be the last writer of this connection's codec snapshot. */
            if (arg->config.has_codec) {
                memcpy(p_cb->codec_info, arg->config.codec_info, AVDT_CODEC_SIZE);
                p_cb->codec_info_valid = TRUE;
#if (BTC_AV_EXT_CODEC == FALSE)
                /* Same task as SBC decode; skip non-active peers. */
                if (btc_av_common.active_idx == BTC_AV_IDX_INVALID ||
                    btc_av_common.active_idx == (int)p_cb->idx) {
                    btc_a2dp_sink_reset_decoder(p_cb->codec_info);
                }
#endif
            }
        }
#endif
        btc_sm_dispatch(p_cb->sm_handle, msg->act, (void *)(msg->arg));
    } else {
        BTC_TRACE_WARNING("dropped event %d, no matching connection", msg->act);
    }
    btc_av_event_free_data(msg);
}

void btc_a2dp_get_profile_status(esp_a2d_profile_status_t *param)
{
    // Not initialized by default
    param->a2d_snk_inited = false;
    param->a2d_src_inited = false;

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_ptr)
#endif
    {
        if (btc_av_cb_first()->sm_handle) {
            if (btc_av_common.service_id == BTA_A2DP_SINK_SERVICE_ID) {
                param->a2d_src_inited = false;
                param->a2d_snk_inited = true;
            } else if (btc_av_common.service_id == BTA_A2DP_SOURCE_SERVICE_ID) {
                param->a2d_src_inited = true;
                param->a2d_snk_inited = false;
            } else {
                param->a2d_snk_inited = false;
                param->a2d_src_inited = false;
                return;
            }
            for (UINT8 i = 0; i < BTC_AV_MAX_CONN; i++) {
                btc_av_cb_t *p_cb = btc_av_cb_idx(i);
                if (p_cb->sm_handle == NULL) {
                    continue;
                }
                btc_sm_state_t state = btc_sm_get_state(p_cb->sm_handle);
                if (state == BTC_AV_STATE_OPENED || state == BTC_AV_STATE_STARTED) {
                    param->conn_num++;
                }
            }
        }
    }
}

#if BTC_AV_SINK_INCLUDED

/*******************************************************************************
**
** Function         init_sink
**
** Description      Initializes the AV interface for sink mode
**
** Returns          bt_status_t
**
*******************************************************************************/
static bt_status_t btc_a2d_sink_init(void)
{
    BTC_TRACE_DEBUG("%s()\n", __func__);

    return btc_av_init(BTA_A2DP_SINK_SERVICE_ID);
}

static bt_status_t btc_a2d_sink_connect(bt_bdaddr_t *remote_bda)
{
    BTC_TRACE_DEBUG("%s\n", __FUNCTION__);
    CHECK_BTAV_INIT_STATUS();

    /* Only the role this stack was initialized for can be opened. A request for
     * the other UUID would be queued but never retired: the OPENED, REJECT and
     * CLOSE paths all retire the head by the initialized role's UUID. */
    if (btc_av_common.service_id != BTA_A2DP_SINK_SERVICE_ID) {
        BTC_TRACE_WARNING("%s: A2DP sink is not initialized\n", __FUNCTION__);
        btc_a2d_report_rejected_connect(remote_bda);
        return BT_STATUS_FAIL;
    }

    return btc_queue_connect(UUID_SERVCLASS_AUDIO_SINK, remote_bda, connect_int);
}

static void btc_a2d_sink_set_delay_value(UINT16 delay_value)
{
    esp_a2d_cb_param_t param;

    if (delay_value <= BTC_DELAY_REPORT_DFT_VALUE) {
        param.a2d_set_delay_value_stat.delay_value = 0;
        param.a2d_set_delay_value_stat.set_state = ESP_A2D_SET_INVALID_PARAMS;
        btc_a2d_cb_to_app(ESP_A2D_SNK_SET_DELAY_VALUE_EVT, &param);
    } else {
        BTA_SetDelayValue(delay_value);
    }
}

static void btc_a2d_sink_get_delay_value(void)
{
    BTA_GetDelayValue();
}

static void btc_a2d_sink_deinit(void)
{
    CHECK_BTAV_INIT();

    g_a2dp_sink_ongoing_deinit = true;
    btc_a2d_request_teardown(AVDT_TSEP_SRC);
}

#endif /* BTC_AV_SINK_INCLUDED */

#if BTC_AV_SRC_INCLUDED

/*******************************************************************************
**
** Function         btc_a2d_src_init
**
** Description      Initializes the AV interface for source mode
**
** Returns          bt_status_t
**
*******************************************************************************/
static bt_status_t btc_a2d_src_init(void)
{
    BTC_TRACE_DEBUG("%s()\n", __func__);

    return btc_av_init(BTA_A2DP_SOURCE_SERVICE_ID);
}

static void btc_a2d_src_deinit(void)
{
    CHECK_BTAV_INIT();

    g_a2dp_source_ongoing_deinit = true;
    btc_a2d_request_teardown(AVDT_TSEP_SNK);
}

static void btc_a2d_src_set_pref_mcc(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_mcc_t *pref_mcc)
{
    UNUSED(conn_hdl);
    UNUSED(pref_mcc);
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_ptr)
#endif
    {
        esp_a2d_cb_param_t param;

        if (btc_av_cb.sm_handle == NULL || btc_sm_get_state(btc_av_cb.sm_handle) != BTC_AV_STATE_OPENED) {
            param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_NOT_READY;
            param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
            BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc not ready");
            btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
            return;
        }

        if (conn_hdl != btc_av_cb.bta_handle) {
            param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_UNSUPPORTED;
            param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
            BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc bad hndl %d", conn_hdl);
            btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
            return;
        }

        if (bta_av_co_audio_pref_mcc_reconfig_initiated(conn_hdl)) {
            param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_BUSY;
            param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
            BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc reconfig busy");
            btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
            return;
        }

        switch (pref_mcc->type) {
            case ESP_A2D_MCT_SBC: {
                btc_av_common.pref_mcc.id = BTC_AV_CODEC_SBC;
                if (A2D_BldSbcInfo(A2D_MEDIA_TYPE_AUDIO, (tA2D_SBC_CIE *)&btc_av_sbc_default_config, btc_av_common.pref_mcc.info) == A2D_SUCCESS) {
                    /* overwrite sbc cie */
                    memcpy(btc_av_common.pref_mcc.info + A2D_SBC_CIE_OFF, &pref_mcc->cie, A2D_SBC_CIE_LEN);
                    goto set_pref_mcc;
                } else {
                    param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_FAIL;
                    param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
                    BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc build SBC info failed");
                    btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
                }
                break;
            }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
            case ESP_A2D_MCT_M24: {
                btc_av_common.pref_mcc.id = BTC_AV_CODEC_M24;
                if (A2D_BldM24Info(A2D_MEDIA_TYPE_AUDIO, (tA2D_M24_CIE *)&btc_av_m24_default_config, btc_av_common.pref_mcc.info) == A2D_SUCCESS) {
                    /* overwrite m24 cie */
                    memcpy(btc_av_common.pref_mcc.info + A2D_M24_CIE_OFF, &pref_mcc->cie, A2D_M24_CIE_LEN);
                    goto set_pref_mcc;
                } else {
                    param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_FAIL;
                    param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
                    BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc build M24 info failed");
                    btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
                }
                break;
            }
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
            case ESP_A2D_MCT_NON_A2DP: {
                btc_av_common.pref_mcc.id = BTC_AV_CODEC_NON_A2DP;
                if (btc_av_vendor_mcc_to_info(pref_mcc, btc_av_common.pref_mcc.info)) {
                    goto set_pref_mcc;
                }
                param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_FAIL;
                param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
                BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc build vendor info failed");
                btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
                break;
            }
#endif

            default: {
                param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_UNSUPPORTED;
                param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
                BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc bad codec type %d", pref_mcc->type);
                btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
                break;
            }
        }
        return;

set_pref_mcc:
        /* Note: Return value only indicates if the config is supported and reconfig is initiated.
         * Actual success/failure will be reported via ESP_A2D_SRC_SET_PREF_MCC_EVT
         * when BTA_AV_RECONFIG_EVT is received. */
        if (!btc_a2dp_source_set_pref_mcc(conn_hdl, &btc_av_common.pref_mcc)) {
            param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_UNSUPPORTED;
            param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
            BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc bad params");
            btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
        } else {
            /* Check if reconfig was actually initiated */
            if (!bta_av_co_audio_pref_mcc_reconfig_initiated(conn_hdl)) {
                /* Configuration unchanged, no reconfig needed.
                 * Preferred config is already in use, notify success immediately. */
                param.a2d_set_pref_mcc_stat.set_status = ESP_BT_STATUS_SUCCESS;
                param.a2d_set_pref_mcc_stat.conn_hdl = btc_av_cb.bta_handle;
                BTC_TRACE_DEBUG("btc_a2d_src_set_pref_mcc already active");
                btc_a2d_cb_to_app(ESP_A2D_SRC_SET_PREF_MCC_EVT, &param);
            }
        }
    }
}

static bt_status_t btc_a2d_src_connect(bt_bdaddr_t *remote_bda)
{
    BTC_TRACE_DEBUG("%s\n", __FUNCTION__);
    CHECK_BTAV_INIT_STATUS();

    /* See btc_a2d_sink_connect(). */
    if (btc_av_common.service_id != BTA_A2DP_SOURCE_SERVICE_ID) {
        BTC_TRACE_WARNING("%s: A2DP source is not initialized\n", __FUNCTION__);
        btc_a2d_report_rejected_connect(remote_bda);
        return BT_STATUS_FAIL;
    }

    return btc_queue_connect(UUID_SERVCLASS_AUDIO_SOURCE, remote_bda, connect_int);
}

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
/* A vendor codec payload already carries any codec-specific header, so it may also use the octet
 * btc_av_cb.mtu keeps for the SBC header, and the RTP header's octets when the stream goes without
 * it. The SCMS-T octet goes in front of it. */
static uint16_t btc_av_vendor_payload_max(void)
{
    return btc_av_cb.mtu + BTC_AV_AUDIO_MTU_RESERVE + (btc_av_src_cfg_no_rtp_hdr() ? AVDT_MEDIA_HDR_SIZE : 0) -
           (bta_av_co_cp_is_active() ? 1 : 0);
}
#endif

BOOLEAN btc_a2d_src_audio_mtu_check(uint16_t data_len)
{
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    tBTC_AV_CODEC_INFO cur_codec_info;

    btc_av_src_cfg_get(&cur_codec_info);
    if (cur_codec_info.id == BTC_AV_CODEC_NON_A2DP) {
        return (data_len <= btc_av_vendor_payload_max());
    }
#endif
    return (data_len <= btc_av_cb.mtu);
}

bt_status_t btc_a2d_src_audio_data_send(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_audio_buff_t *audio_buf)
{
#if (BTC_AV_EXT_CODEC == TRUE)
    if (conn_hdl != btc_av_cb.bta_handle) {
        return BT_STATUS_FAIL;
    }
    BT_HDR *p_buf = (BT_HDR *)audio_buf;
    uint16_t buf_offset = BTC_AUDIO_BUFF_OFFSET;
    uint16_t data_len = 0;
    tBTC_AV_CODEC_INFO cur_codec_info;

    btc_av_src_cfg_get(&cur_codec_info);
    if (cur_codec_info.id == BTC_AV_CODEC_NONE) {
        /* the stream is gone: drop the buffer rather than send it with another codec's layout */
        return BT_STATUS_NOT_READY;
    }

    switch (cur_codec_info.id) {
        case BTC_AV_CODEC_SBC:
            buf_offset += BTA_AV_SBC_HDR_SIZE;
            data_len = audio_buf->data_len;
            break;
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
        case BTC_AV_CODEC_M24: {
            uint8_t *p_latm_buf = (uint8_t *)(p_buf + 1) + buf_offset;
            uintptr_t data_addr = (uintptr_t)audio_buf->data;
            uintptr_t latm_addr = (uintptr_t)p_latm_buf;
            uint16_t latm_hdr_cap;
            uint16_t latm_hdr_len;
            uint8_t *p_latm_hdr;

            if (data_addr <= latm_addr || (data_addr - latm_addr) > UINT16_MAX) {
                return BT_STATUS_FAIL;
            }
            data_len = audio_buf->data_len;
            /* Right-align LATM prefix against AAC when the alloc gap is larger than
             * this frame's header so unused reserved bytes stay before offset. */
            latm_hdr_cap = (uint16_t)(data_addr - latm_addr);
            latm_hdr_len = btc_a2dp_latm_au_prefix_bytes(cur_codec_info.info, data_len);
            if (latm_hdr_len == 0U || latm_hdr_len > latm_hdr_cap || data_len + latm_hdr_len > btc_av_cb.mtu) {
                return BT_STATUS_FAIL;
            }
            p_latm_hdr = audio_buf->data - latm_hdr_len;
            buf_offset = (uint16_t)(p_latm_hdr - (uint8_t *)(p_buf + 1));
            if (!btc_a2dp_latm_build_hdr(cur_codec_info.info, data_len, p_latm_hdr, latm_hdr_len)) {
                return BT_STATUS_FAIL;
            }
            data_len += latm_hdr_len;
            break;
        }
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
        case BTC_AV_CODEC_NON_A2DP:
            /* the payload carries its codec header; btc_a2d_src_audio_mtu_check() checked its size */
            data_len = audio_buf->data_len;
            break;
#endif

        default:
            return BT_STATUS_UNSUPPORTED;
    }

    assert((uintptr_t)audio_buf->data >= (uintptr_t)(p_buf + 1) + buf_offset);
    /* since p_buf and audio_buf point to the same memory, backup those value before modify p_buf */
    uint16_t saved_number_frame = audio_buf->number_frame;
    uint32_t saved_timestamp = audio_buf->timestamp;
    uint16_t saved_data_len = audio_buf->data_len;
    p_buf->offset = buf_offset;
    p_buf->layer_specific = saved_number_frame;
    p_buf->len = data_len;
    *((UINT32 *) (p_buf + 1)) = saved_timestamp;

    if (btc_a2dp_source_enqueue_audio_frame(p_buf)) {
        return BT_STATUS_SUCCESS;
    }

    audio_buf->number_frame = saved_number_frame;
    audio_buf->timestamp = saved_timestamp;
    audio_buf->data_len = saved_data_len;
#endif
    return BT_STATUS_FAIL;
}

#endif /* BTC_AV_SRC_INCLUDED */

esp_a2d_conn_hdl_t btc_a2d_conn_handle_get(void)
{
    btc_av_cb_t *p_cb;

#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return ESP_A2D_INVALID_CONN_HDL;
    }
#endif
    /* Media parse / data cb must follow the stream being rendered, not
     * whichever connection happens to be first in the table. */
    p_cb = btc_av_active_cb();
    if (p_cb != NULL && p_cb->bta_handle != ESP_A2D_INVALID_CONN_HDL) {
        return p_cb->bta_handle;
    }
    p_cb = btc_av_any_connected_cb();
    return (p_cb != NULL) ? p_cb->bta_handle : ESP_A2D_INVALID_CONN_HDL;
}

bool btc_a2d_conn_hdl_is_valid(esp_a2d_conn_hdl_t conn_hdl)
{
    if (conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return false;
    }
    return btc_av_conn_is_connected(conn_hdl) == TRUE;
}

esp_a2d_conn_hdl_t btc_a2d_conn_hdl_get_by_bda(const esp_bd_addr_t remote_bda)
{
    bt_bdaddr_t bd_addr;
    btc_av_cb_t *p_cb;
    const uint8_t zero_bda[sizeof(bt_bdaddr_t)] = {0};

    if (remote_bda == NULL || memcmp(remote_bda, zero_bda, sizeof(bt_bdaddr_t)) == 0) {
        return ESP_A2D_INVALID_CONN_HDL;
    }
    memcpy(bd_addr.address, remote_bda, sizeof(bt_bdaddr_t));
    p_cb = btc_av_find_cb_by_addr(&bd_addr);
    if (p_cb == NULL || p_cb->bta_handle == ESP_A2D_INVALID_CONN_HDL) {
        return ESP_A2D_INVALID_CONN_HDL;
    }
    return p_cb->bta_handle;
}

bool btc_a2d_conn_hdl_get_peer(esp_a2d_conn_hdl_t conn_hdl, esp_bd_addr_t remote_bda)
{
    btc_av_cb_t *p_cb;

    if (remote_bda == NULL || conn_hdl == ESP_A2D_INVALID_CONN_HDL) {
        return false;
    }
    p_cb = btc_av_find_cb_by_hndl(conn_hdl);
    if (p_cb == NULL || p_cb->sm_handle == NULL ||
            btc_sm_get_state(p_cb->sm_handle) == BTC_AV_STATE_IDLE) {
        return false;
    }
    memcpy(remote_bda, p_cb->peer_bda.address, sizeof(esp_bd_addr_t));
    return true;
}

#if BTC_AV_SINK_INCLUDED
BOOLEAN btc_av_get_sink_codec_info(uint16_t hndl, tBTC_AV_CODEC_INFO *out)
{
    btc_av_cb_t *p_cb;

    if (out == NULL) {
        return FALSE;
    }
#if A2D_DYNAMIC_MEMORY == TRUE
    if (btc_av_cb_arr == NULL) {
        return FALSE;
    }
#endif
    p_cb = btc_av_find_cb_by_hndl((tBTA_AV_HNDL)hndl);
    if (p_cb == NULL || !p_cb->codec_info_valid) {
        return FALSE;
    }
    out->id = p_cb->codec_info[BTA_AV_CODEC_TYPE_IDX];
    memcpy(out->info, p_cb->codec_info, AVDT_CODEC_SIZE);
    return TRUE;
}
#endif

void btc_av_audio_buff_alloc(uint16_t size, uint8_t **pp_buff, uint8_t **pp_data)
{
    uint8_t buf_offset = BTC_AUDIO_BUFF_OFFSET;

    if (pp_buff == NULL || pp_data == NULL) {
        return;
    }

    *pp_buff = NULL;
    *pp_data = NULL;

#if (BTC_AV_EXT_CODEC == TRUE)
    tBTC_AV_CODEC_INFO cur_codec_info;

    if (btc_av_common.service_id == BTA_A2DP_SOURCE_SERVICE_ID) {
        /* the started stream's layout; none (no buffer) without a stream */
        btc_av_src_cfg_get(&cur_codec_info);
    } else {
        bta_av_co_get_cur_codec_info(&cur_codec_info);
    }

    switch (cur_codec_info.id) {
        case BTC_AV_CODEC_SBC:
            buf_offset += BTA_AV_SBC_HDR_SIZE;
            break;
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE) && (BTC_AV_SRC_INCLUDED == TRUE)
        case BTC_AV_CODEC_M24: {
            uint8_t latm_hdr = btc_a2dp_latm_au_prefix_bytes(cur_codec_info.info, size);

            if (latm_hdr == 0U) {
                return;
            }
            buf_offset += latm_hdr;
            break;
        }
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
        case BTC_AV_CODEC_NON_A2DP:
            break;
#endif

        default:
            return;
    }
#endif
    BT_HDR *p_buf = (BT_HDR *)osi_calloc(sizeof(BT_HDR) + buf_offset + size);
    if (p_buf != NULL) {
        *pp_buff = (uint8_t *)p_buf;
        *pp_data = (uint8_t *)(p_buf + 1) + buf_offset;
    }
}

void btc_av_audio_buff_free(uint8_t *p_buf)
{
    osi_free(p_buf);
}

#endif /* #if BTC_AV_INCLUDED */
