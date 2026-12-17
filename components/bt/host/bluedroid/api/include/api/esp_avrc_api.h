/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef __ESP_AVRC_API_H__
#define __ESP_AVRC_API_H__

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_bt_defs.h"
#include "esp_a2dp_api.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ESP_AVRC_TRANS_LABEL_MAX        15                              /*!< protocol max transaction label (0 to 15) */
#define ESP_USER_AVRC_TRANS_LABEL_MAX   (ESP_AVRC_TRANS_LABEL_MAX - 2)  /*!< max transaction label for *_by_handle APIs (0 to 13); 14 and 15 are reserved for stack-initiated Play/Pause */

#define ESP_AVRC_PLAY_PRESSED_LABEL     14                              /*!< transaction label reserved for stack */
#define ESP_AVRC_PLAY_RELEASED_LABEL    15                              /*!< transaction label reserved for stack */
#define ESP_AVRC_PAUSE_PRESSED_LABEL    ESP_AVRC_PLAY_PRESSED_LABEL     /*!< transaction label reserved for stack */
#define ESP_AVRC_PAUSE_RELEASED_LABEL   ESP_AVRC_PLAY_RELEASED_LABEL    /*!< transaction label reserved for stack */

#define ESP_AVRC_CA_IMAGE_HANDLE_LEN    7                               /*!< The image handle length is fixed to 7, specified by Basic Image Profile */
#define ESP_AVRC_CA_MTU_MIN             255                             /*!< Minimal MTU can be used in Cover Art OBEX connection */
#define ESP_AVRC_CA_MTU_MAX             1691                            /*!< Maximum MTU can be used in Cover Art OBEX connection */

typedef uint16_t esp_avrc_conn_hdl_t;            /*!< Connection handle, associate with specific device that connected */
#define ESP_AVRC_INVALID_CONN_HDL    (0)         /*!< Invalid AVRCP connection handle */

#define ESP_AVRC_PS_MAX_NUM             16                              /*!< max number of player application setting attributes or values in one PDU */
#define ESP_AVRC_RN_APP_SETTING_MAX     8                               /*!< max attributes reported in ESP_AVRC_RN_APP_SETTING_CHANGE */
#define ESP_AVRC_CHARSET_MAX_NUM        16                              /*!< max number of character sets in InformDisplayableCharacterSet */
#define ESP_AVRC_MD_ATTR_MAX_NUM        8                               /*!< max number of media attributes in GetElementAttributes */
#define ESP_AVRC_CHARSET_UTF8           0x006A                          /*!< character set ID of UTF-8, as assigned by IANA */
#define ESP_AVRC_APP_SETTING_TEXT_MAX_LEN  31                          /*!< max valid text bytes in a Controller application setting text response */
#define ESP_AVRC_APP_SETTING_TEXT_BUF_SIZE (ESP_AVRC_APP_SETTING_TEXT_MAX_LEN + 1) /*!< buffer size including the terminating null */

/// AVRC feature bit mask
typedef enum {
    ESP_AVRC_FEAT_RCTG = 0x0001,                 /*!< remote control target */
    ESP_AVRC_FEAT_RCCT = 0x0002,                 /*!< remote control controller */
    ESP_AVRC_FEAT_VENDOR = 0x0008,               /*!< remote control vendor dependent commands */
    ESP_AVRC_FEAT_BROWSE = 0x0010,               /*!< use browsing channel */
    ESP_AVRC_FEAT_META_DATA = 0x0040,            /*!< remote control metadata transfer command/response */
    ESP_AVRC_FEAT_ADV_CTRL = 0x0200,             /*!< remote control advanced control command/response */
} esp_avrc_features_t;

/// AVRC supported features flag retrieved in SDP record
typedef enum {
    /* CT and TG common features flag */
    ESP_AVRC_FEAT_FLAG_CAT1 = 0x0001,                             /*!< category 1 */
    ESP_AVRC_FEAT_FLAG_CAT2 = 0x0002,                             /*!< category 2 */
    ESP_AVRC_FEAT_FLAG_CAT3 = 0x0004,                             /*!< category 3 */
    ESP_AVRC_FEAT_FLAG_CAT4 = 0x0008,                             /*!< category 4 */
    ESP_AVRC_FEAT_FLAG_BROWSING = 0x0040,                         /*!< browsing */
    /* CT only features flag */
    ESP_AVRC_FEAT_FLAG_COVER_ART_GET_IMAGE_PROP = 0x0080,         /*!< CT support Cover Art GetImageProperties */
    ESP_AVRC_FEAT_FLAG_COVER_ART_GET_IMAGE = 0x0100,              /*!< CT support Cover Art GetImage */
    ESP_AVRC_FEAT_FLAG_COVER_ART_GET_LINKED_THUMBNAIL = 0x0200,   /*!< CT support Cover Art GetLinkedThumbnail */
    /* TG only features flag */
    ESP_AVRC_FEAT_FLAG_TG_APP_SETTINGS = 0x0010,                     /*!< TG support Player Application Settings */
    ESP_AVRC_FEAT_FLAG_TG_COVER_ART = 0x0100,                     /*!< TG support Cover Art */
} esp_avrc_feature_flag_t;

/// AVRC passthrough command code
typedef enum {
    ESP_AVRC_PT_CMD_SELECT         =   0x00,    /*!< select */
    ESP_AVRC_PT_CMD_UP             =   0x01,    /*!< up */
    ESP_AVRC_PT_CMD_DOWN           =   0x02,    /*!< down */
    ESP_AVRC_PT_CMD_LEFT           =   0x03,    /*!< left */
    ESP_AVRC_PT_CMD_RIGHT          =   0x04,    /*!< right */
    ESP_AVRC_PT_CMD_RIGHT_UP       =   0x05,    /*!< right-up */
    ESP_AVRC_PT_CMD_RIGHT_DOWN     =   0x06,    /*!< right-down */
    ESP_AVRC_PT_CMD_LEFT_UP        =   0x07,    /*!< left-up */
    ESP_AVRC_PT_CMD_LEFT_DOWN      =   0x08,    /*!< left-down */
    ESP_AVRC_PT_CMD_ROOT_MENU      =   0x09,    /*!< root menu */
    ESP_AVRC_PT_CMD_SETUP_MENU     =   0x0A,    /*!< setup menu */
    ESP_AVRC_PT_CMD_CONT_MENU      =   0x0B,    /*!< contents menu */
    ESP_AVRC_PT_CMD_FAV_MENU       =   0x0C,    /*!< favorite menu */
    ESP_AVRC_PT_CMD_EXIT           =   0x0D,    /*!< exit */
    ESP_AVRC_PT_CMD_0              =   0x20,    /*!< 0 */
    ESP_AVRC_PT_CMD_1              =   0x21,    /*!< 1 */
    ESP_AVRC_PT_CMD_2              =   0x22,    /*!< 2 */
    ESP_AVRC_PT_CMD_3              =   0x23,    /*!< 3 */
    ESP_AVRC_PT_CMD_4              =   0x24,    /*!< 4 */
    ESP_AVRC_PT_CMD_5              =   0x25,    /*!< 5 */
    ESP_AVRC_PT_CMD_6              =   0x26,    /*!< 6 */
    ESP_AVRC_PT_CMD_7              =   0x27,    /*!< 7 */
    ESP_AVRC_PT_CMD_8              =   0x28,    /*!< 8 */
    ESP_AVRC_PT_CMD_9              =   0x29,    /*!< 9 */
    ESP_AVRC_PT_CMD_DOT            =   0x2A,    /*!< dot */
    ESP_AVRC_PT_CMD_ENTER          =   0x2B,    /*!< enter */
    ESP_AVRC_PT_CMD_CLEAR          =   0x2C,    /*!< clear */
    ESP_AVRC_PT_CMD_CHAN_UP        =   0x30,    /*!< channel up */
    ESP_AVRC_PT_CMD_CHAN_DOWN      =   0x31,    /*!< channel down */
    ESP_AVRC_PT_CMD_PREV_CHAN      =   0x32,    /*!< previous channel */
    ESP_AVRC_PT_CMD_SOUND_SEL      =   0x33,    /*!< sound select */
    ESP_AVRC_PT_CMD_INPUT_SEL      =   0x34,    /*!< input select */
    ESP_AVRC_PT_CMD_DISP_INFO      =   0x35,    /*!< display information */
    ESP_AVRC_PT_CMD_HELP           =   0x36,    /*!< help */
    ESP_AVRC_PT_CMD_PAGE_UP        =   0x37,    /*!< page up */
    ESP_AVRC_PT_CMD_PAGE_DOWN      =   0x38,    /*!< page down */
    ESP_AVRC_PT_CMD_POWER          =   0x40,    /*!< power */
    ESP_AVRC_PT_CMD_VOL_UP         =   0x41,    /*!< volume up */
    ESP_AVRC_PT_CMD_VOL_DOWN       =   0x42,    /*!< volume down */
    ESP_AVRC_PT_CMD_MUTE           =   0x43,    /*!< mute */
    ESP_AVRC_PT_CMD_PLAY           =   0x44,    /*!< play */
    ESP_AVRC_PT_CMD_STOP           =   0x45,    /*!< stop */
    ESP_AVRC_PT_CMD_PAUSE          =   0x46,    /*!< pause */
    ESP_AVRC_PT_CMD_RECORD         =   0x47,    /*!< record */
    ESP_AVRC_PT_CMD_REWIND         =   0x48,    /*!< rewind */
    ESP_AVRC_PT_CMD_FAST_FORWARD   =   0x49,    /*!< fast forward */
    ESP_AVRC_PT_CMD_EJECT          =   0x4A,    /*!< eject */
    ESP_AVRC_PT_CMD_FORWARD        =   0x4B,    /*!< forward */
    ESP_AVRC_PT_CMD_BACKWARD       =   0x4C,    /*!< backward */
    ESP_AVRC_PT_CMD_ANGLE          =   0x50,    /*!< angle */
    ESP_AVRC_PT_CMD_SUBPICT        =   0x51,    /*!< subpicture */
    ESP_AVRC_PT_CMD_F1             =   0x71,    /*!< F1 */
    ESP_AVRC_PT_CMD_F2             =   0x72,    /*!< F2 */
    ESP_AVRC_PT_CMD_F3             =   0x73,    /*!< F3 */
    ESP_AVRC_PT_CMD_F4             =   0x74,    /*!< F4 */
    ESP_AVRC_PT_CMD_F5             =   0x75,    /*!< F5 */
    ESP_AVRC_PT_CMD_VENDOR         =   0x7E,    /*!< vendor unique */
} esp_avrc_pt_cmd_t;

/// AVRC passthrough command filter
typedef enum {
    ESP_AVRC_PSTH_FILTER_ALLOWED_CMD = 0,       /*!< all of the PASSTHROUGH commands that can possibly be used, immutable */
    ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD = 1,     /*!< PASSTHROUGH commands selectively supported according to the current configuration */
    ESP_AVRC_PSTH_FILTER_SUPPORT_MAX,           /*!< Maximum value for PASSTHROUGH command filter */
} esp_avrc_psth_filter_t;

/// AVRC passthrough command bit mask
typedef struct {
    uint16_t bits[8];                           /*!< bit mask representation of PASSTHROUGH commands */
} esp_avrc_psth_bit_mask_t;

/// AVRC operation code bit mask
typedef enum {
    ESP_AVRC_BIT_MASK_OP_TEST = 0,      /*!< operation code to test a specific bit */
    ESP_AVRC_BIT_MASK_OP_SET = 1,       /*!< operation code to set a specific bit  */
    ESP_AVRC_BIT_MASK_OP_CLEAR = 2,     /*!< operation code to clear a specific bit */
} esp_avrc_bit_mask_op_t;

/// AVRC passthrough command state
typedef enum {
    ESP_AVRC_PT_CMD_STATE_PRESSED = 0,           /*!< key pressed */
    ESP_AVRC_PT_CMD_STATE_RELEASED = 1           /*!< key released */
} esp_avrc_pt_cmd_state_t;

/// AVRC Controller callback events
typedef enum {
    ESP_AVRC_CT_CONNECTION_STATE_EVT = 0,        /*!< connection state changed event */
    ESP_AVRC_CT_PASSTHROUGH_RSP_EVT = 1,         /*!< passthrough response event */
    ESP_AVRC_CT_METADATA_RSP_EVT = 2,            /*!< metadata response event */
    ESP_AVRC_CT_PLAY_STATUS_RSP_EVT = 3,         /*!< play status response event */
    ESP_AVRC_CT_CHANGE_NOTIFY_EVT = 4,           /*!< notification event */
    ESP_AVRC_CT_REMOTE_FEATURES_EVT = 5,         /*!< feature of remote device indication event */
    ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT = 6, /*!< supported notification events capability of peer device */
    ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT = 7, /*!< set absolute volume response event */
    ESP_AVRC_CT_COVER_ART_STATE_EVT = 8,         /*!< cover art client connection state changed event */
    ESP_AVRC_CT_COVER_ART_DATA_EVT = 9,          /*!< cover art client data event */
    ESP_AVRC_CT_PROF_STATE_EVT = 10,             /*!< Indicate AVRCP controller init or deinit complete */
    ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT = 11,      /*!< ListPlayerApplicationSettingAttributes response */
    ESP_AVRC_CT_LIST_APP_VALUES_RSP_EVT = 12,    /*!< ListPlayerApplicationSettingValues response */
    ESP_AVRC_CT_GET_CUR_APP_VALUE_RSP_EVT = 13,  /*!< GetCurrentPlayerApplicationSettingValue response */
    ESP_AVRC_CT_GET_APP_ATTR_TEXT_RSP_EVT = 14,  /*!< GetPlayerApplicationSettingAttributeText response, one entry per callback */
    ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT = 15, /*!< GetPlayerApplicationSettingValueText response, one entry per callback */
    ESP_AVRC_CT_INFORM_CHARSET_RSP_EVT = 16,     /*!< InformDisplayableCharacterSet response */
    ESP_AVRC_CT_SET_PLAYER_APP_VALUE_RSP_EVT = 17, /*!< SetPlayerApplicationSettingValue response */
} esp_avrc_ct_cb_event_t;

/// AVRC Target callback events
typedef enum {
    ESP_AVRC_TG_CONNECTION_STATE_EVT = 0,          /*!< connection state changed event */
    ESP_AVRC_TG_REMOTE_FEATURES_EVT = 1,           /*!< feature of remote device indication event */
    ESP_AVRC_TG_PASSTHROUGH_CMD_EVT = 2,           /*!< passthrough command event */
    ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT = 3,   /*!< set absolute volume command from remote device */
    ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT = 4,     /*!< register notification event */
    ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT = 5,      /*!< set application attribute value, attribute refer to esp_avrc_ps_attr_ids_t */
    ESP_AVRC_TG_PROF_STATE_EVT = 6,                /*!< Indicate AVRCP target init or deinit complete */
    ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT = 7,      /*!< ListPlayerApplicationSettingAttributes command, reply with esp_avrc_tg_send_list_app_attr_rsp() */
    ESP_AVRC_TG_LIST_PLAYER_APP_VALUES_EVT = 8,    /*!< ListPlayerApplicationSettingValues command, reply with esp_avrc_tg_send_list_app_values_rsp() */
    ESP_AVRC_TG_GET_CUR_PLAYER_APP_VALUE_EVT = 9,  /*!< GetCurrentPlayerApplicationSettingValue command, reply with esp_avrc_tg_send_cur_app_value_rsp() */
    ESP_AVRC_TG_GET_PLAYER_APP_ATTR_TEXT_EVT = 10, /*!< GetPlayerApplicationSettingAttributeText command, reply with esp_avrc_tg_send_app_attr_text_rsp() */
    ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT = 11,/*!< GetPlayerApplicationSettingValueText command, reply with esp_avrc_tg_send_app_value_text_rsp() */
    ESP_AVRC_TG_INFORM_DISPLAY_CHARSET_EVT = 12,   /*!< InformDisplayableCharacterSet command, accepted by the stack, no reply needed */
    ESP_AVRC_TG_GET_PLAY_STATUS_EVT = 13,          /*!< GetPlayStatus command, reply with esp_avrc_tg_send_play_status_rsp() */
    ESP_AVRC_TG_GET_ELEM_ATTR_EVT = 14,            /*!< GetElementAttributes command, reply with esp_avrc_tg_send_elem_attr_rsp() */
    ESP_AVRC_TG_SEND_META_RSP_EVT = 15,            /*!< result of answering a metadata query, or 800 ms timeout reject */
} esp_avrc_tg_cb_event_t;

/// AVRC metadata attribute mask
typedef enum {
    ESP_AVRC_MD_ATTR_TITLE = 0x1,                 /*!< title of the playing track */
    ESP_AVRC_MD_ATTR_ARTIST = 0x2,                /*!< track artist */
    ESP_AVRC_MD_ATTR_ALBUM = 0x4,                 /*!< album name */
    ESP_AVRC_MD_ATTR_TRACK_NUM = 0x8,             /*!< track position on the album */
    ESP_AVRC_MD_ATTR_NUM_TRACKS = 0x10,           /*!< number of tracks on the album */
    ESP_AVRC_MD_ATTR_GENRE = 0x20,                /*!< track genre */
    ESP_AVRC_MD_ATTR_PLAYING_TIME = 0x40,         /*!< total album playing time in milliseconds */
    ESP_AVRC_MD_ATTR_COVER_ART = 0x80             /*!< cover art image handle */
} esp_avrc_md_attr_mask_t;

/// AVRC event notification ids
typedef enum {
    ESP_AVRC_RN_PLAY_STATUS_CHANGE = 0x01,        /*!< track status change, eg. from playing to paused */
    ESP_AVRC_RN_TRACK_CHANGE = 0x02,              /*!< new track is loaded */
    ESP_AVRC_RN_TRACK_REACHED_END = 0x03,         /*!< current track reached end */
    ESP_AVRC_RN_TRACK_REACHED_START = 0x04,       /*!< current track reached start position */
    ESP_AVRC_RN_PLAY_POS_CHANGED = 0x05,          /*!< track playing position changed */
    ESP_AVRC_RN_BATTERY_STATUS_CHANGE = 0x06,     /*!< battery status changed */
    ESP_AVRC_RN_SYSTEM_STATUS_CHANGE = 0x07,      /*!< system status changed */
    ESP_AVRC_RN_APP_SETTING_CHANGE = 0x08,        /*!< application settings changed */
    ESP_AVRC_RN_NOW_PLAYING_CHANGE = 0x09,        /*!< now playing content changed */
    ESP_AVRC_RN_AVAILABLE_PLAYERS_CHANGE = 0x0a,  /*!< available players changed */
    ESP_AVRC_RN_ADDRESSED_PLAYER_CHANGE = 0x0b,   /*!< the addressed player changed */
    ESP_AVRC_RN_UIDS_CHANGE = 0x0c,               /*!< UIDs changed */
    ESP_AVRC_RN_VOLUME_CHANGE = 0x0d,             /*!< volume changed locally on TG */
    ESP_AVRC_RN_MAX_EVT                           /*!< maximum value for notification event */
} esp_avrc_rn_event_ids_t;

/// AVRC target notification event notification capability
typedef enum {
    ESP_AVRC_RN_CAP_ALLOWED_EVT = 0,              /*!< all of the notification events that can possibly be supported, immutable */
    ESP_AVRC_RN_CAP_SUPPORTED_EVT = 1,            /*!< notification events selectively supported according to the current configuration */
    ESP_AVRC_RN_CAP_MAX,                          /*!< maximum value for the notification event capability */
} esp_avrc_rn_evt_cap_t;

/// AVRC target notification event capability bit mask
typedef struct {
    uint16_t bits;                                /*!< bit mask representation of PASSTHROUGH commands */
} esp_avrc_rn_evt_cap_mask_t;

/// AVRC notification response type
typedef enum {
    ESP_AVRC_RN_RSP_INTERIM = 13,     /*!< initial response to RegisterNotification, should be sent T_mtp(1000ms) from receiving the command */
    ESP_AVRC_RN_RSP_CHANGED = 15,     /*!< final response to RegisterNotification command */
} esp_avrc_rn_rsp_t;

/// AVRC player setting ids
typedef enum {
    ESP_AVRC_PS_EQUALIZER = 0x01,                 /*!< equalizer, on or off */
    ESP_AVRC_PS_REPEAT_MODE = 0x02,               /*!< repeat mode */
    ESP_AVRC_PS_SHUFFLE_MODE = 0x03,              /*!< shuffle mode */
    ESP_AVRC_PS_SCAN_MODE = 0x04,                 /*!< scan mode on or off */
    ESP_AVRC_PS_MAX_ATTR                          /*!< Maximum value for player setting attribute ids*/
} esp_avrc_ps_attr_ids_t;

/// AVRC equalizer modes
typedef enum {
    ESP_AVRC_PS_EQUALIZER_OFF = 0x1,              /*!< equalizer OFF */
    ESP_AVRC_PS_EQUALIZER_ON = 0x2                /*!< equalizer ON */
} esp_avrc_ps_eq_value_ids_t;

/// AVRC repeat modes
typedef enum {
    ESP_AVRC_PS_REPEAT_OFF = 0x1,                 /*!< repeat mode off */
    ESP_AVRC_PS_REPEAT_SINGLE = 0x2,              /*!< single track repeat */
    ESP_AVRC_PS_REPEAT_GROUP = 0x3                /*!< group repeat */
} esp_avrc_ps_rpt_value_ids_t;


/// AVRC shuffle modes
typedef enum {
    ESP_AVRC_PS_SHUFFLE_OFF = 0x1,                /*!< shuffle off */
    ESP_AVRC_PS_SHUFFLE_ALL = 0x2,                /*!< shuffle all tracks */
    ESP_AVRC_PS_SHUFFLE_GROUP = 0x3               /*!< group shuffle */
} esp_avrc_ps_shf_value_ids_t;

/// AVRC scan modes
typedef enum {
    ESP_AVRC_PS_SCAN_OFF = 0x1,                   /*!< scan off */
    ESP_AVRC_PS_SCAN_ALL = 0x2,                   /*!< all tracks scan */
    ESP_AVRC_PS_SCAN_GROUP = 0x3                  /*!< group scan */
} esp_avrc_ps_scn_value_ids_t;

/// AVCTP response codes
typedef enum {
    ESP_AVRC_RSP_NOT_IMPL   = 8,                  /*!< not implemented */
    ESP_AVRC_RSP_ACCEPT     = 9,                  /*!< accept */
    ESP_AVRC_RSP_REJECT     = 10,                 /*!< reject */
    ESP_AVRC_RSP_IN_TRANS   = 11,                 /*!< in transition */
    ESP_AVRC_RSP_IMPL_STBL  = 12,                 /*!< implemented/stable */
    ESP_AVRC_RSP_CHANGED    = 13,                 /*!< changed */
    ESP_AVRC_RSP_INTERIM    = 15,                 /*!< interim */
} esp_avrc_rsp_t;

/// AVRCP battery status
typedef enum {
    ESP_AVRC_BATT_NORMAL       = 0,               /*!< normal state */
    ESP_AVRC_BATT_WARNING      = 1,               /*!< unable to operate soon */
    ESP_AVRC_BATT_CRITICAL     = 2,               /*!< cannot operate any more */
    ESP_AVRC_BATT_EXTERNAL     = 3,               /*!< plugged to external power supply */
    ESP_AVRC_BATT_FULL_CHARGE  = 4,               /*!< when completely charged from external power supply */
} esp_avrc_batt_stat_t;

/// AVRCP current status of playback
typedef enum {
    ESP_AVRC_PLAYBACK_STOPPED = 0,                /*!< stopped */
    ESP_AVRC_PLAYBACK_PLAYING = 1,                /*!< playing */
    ESP_AVRC_PLAYBACK_PAUSED = 2,                 /*!< paused */
    ESP_AVRC_PLAYBACK_FWD_SEEK = 3,               /*!< forward seek */
    ESP_AVRC_PLAYBACK_REV_SEEK = 4,               /*!< reverse seek */
    ESP_AVRC_PLAYBACK_ERROR = 0xFF,               /*!< error */
} esp_avrc_playback_stat_t;

/// AVRCP system status
typedef enum {
    ESP_AVRC_SYS_POWER_ON      = 0,               /*!< power on */
    ESP_AVRC_SYS_POWER_OFF     = 1,               /*!< power off */
    ESP_AVRC_SYS_UNPLUGGED     = 2,               /*!< unplugged */
} esp_avrc_sys_stat_t;

/// AVRC Cover Art connection error code
typedef enum {
    ESP_AVRC_COVER_ART_DISCONNECTED,              /*!< Cover Art connection disconnected or connection failed */
    ESP_AVRC_COVER_ART_CONNECTED,                 /*!< Cover Art connection established */
} esp_avrc_cover_art_conn_state_t;

/// AVRCP set app value parameters
typedef struct {
    uint8_t   attr_id;                       /*!< player application attribute id */
    uint8_t   attr_val;                      /*!< player application attribute value */
} esp_avrc_set_app_value_param_t;

/// AVRCP notification parameters
typedef union
{
    uint8_t volume;                          /*!< response data for ESP_AVRC_RN_VOLUME_CHANGE, ranges 0..127 */
    esp_avrc_playback_stat_t playback;       /*!< response data for ESP_AVRC_RN_PLAY_STATUS_CHANGE */
    uint8_t elm_id[8];                       /*!< response data for ESP_AVRC_RN_TRACK_CHANGE, identifier of the current track in transmission byte order.
                                                  Without browsing support, use all 0x00 when a track is selected and all 0xFF when no track is selected */
    uint32_t play_pos;                       /*!< response data for ESP_AVRC_RN_PLAY_POS_CHANGED, in millisecond */
    esp_avrc_batt_stat_t batt;               /*!< response data for ESP_AVRC_RN_BATTERY_STATUS_CHANGE */
    esp_avrc_sys_stat_t sys_status;          /*!< response data for ESP_AVRC_RN_SYSTEM_STATUS_CHANGE */
    struct {
        uint8_t num_attr;                                          /*!< number of valid entries in attrs, at most ESP_AVRC_RN_APP_SETTING_MAX */
        esp_avrc_set_app_value_param_t attrs[ESP_AVRC_RN_APP_SETTING_MAX]; /*!< changed attributes and their current values */
    } app_setting;                           /*!< response data for ESP_AVRC_RN_APP_SETTING_CHANGE */
} esp_avrc_rn_param_t;

/// AVRCP metadata command reject reason, used in esp_avrc_tg_send_meta_reject()
typedef enum {
    ESP_AVRC_META_STS_BAD_CMD      = 0x00,   /*!< invalid command */
    ESP_AVRC_META_STS_BAD_PARAM    = 0x01,   /*!< invalid parameter, e.g. unknown attribute ID */
    ESP_AVRC_META_STS_NOT_FOUND    = 0x02,   /*!< parameter ID is understood, but content is wrong or not available */
    ESP_AVRC_META_STS_INTERNAL_ERR = 0x03,   /*!< internal error */
} esp_avrc_meta_status_t;

/// AVRCP target metadata response result, reported in ESP_AVRC_TG_SEND_META_RSP_EVT
typedef enum {
    ESP_AVRC_TG_RSP_ACCEPTED = 0,            /*!< response (or reject) from application was sent to the controller */
    ESP_AVRC_TG_RSP_REJECTED_TIMEOUT,        /*!< unanswered within 800 ms; stack sent INTERNAL_ERR reject */
    ESP_AVRC_TG_RSP_STALE,                   /*!< response dropped: trans_id already timed out, answered, or disconnected */
    ESP_AVRC_TG_RSP_INVALID,                 /*!< response dropped: API does not match the pending command, or TG not initialized */
    ESP_AVRC_TG_RSP_INTERNAL_ERR,            /*!< failed to allocate or build the response packet */
} esp_avrc_tg_rsp_stat_t;

/// AVRCP player application setting attribute or value text, used in GetPlayerApplicationSetting{Attribute,Value}Text response
typedef struct {
    uint8_t id;                              /*!< attribute ID (esp_avrc_ps_attr_ids_t) or value ID, depending on the response */
    uint16_t charset;                        /*!< character set of the text, e.g. ESP_AVRC_CHARSET_UTF8 */
    uint8_t len;                             /*!< length of the text in bytes, not including any terminating null */
    const uint8_t *p_text;                   /*!< text, can be freed once the API returns */
} esp_avrc_app_setting_text_t;

/// AVRCP player application setting attribute or value text in a Controller response
typedef struct {
    uint8_t id;                              /*!< attribute ID or value ID, depending on the response */
    uint16_t charset;                        /*!< character set of the text, e.g. ESP_AVRC_CHARSET_UTF8 */
    uint8_t text_len;                        /*!< number of valid bytes in text, not including the terminating null */
    bool truncated;                          /*!< true when the response text was truncated */
    uint8_t text[ESP_AVRC_APP_SETTING_TEXT_BUF_SIZE]; /*!< text, NUL-terminated and limited to ESP_AVRC_APP_SETTING_TEXT_MAX_LEN bytes */
} esp_avrc_app_setting_text_rsp_t;

/// AVRCP media element attribute, used in GetElementAttributes response
typedef struct {
    uint32_t attr_id;                        /*!< media attribute ID, 1 to 8. The ID of attribute ESP_AVRC_MD_ATTR_XXX
                                                  equals its bit position in esp_avrc_md_attr_mask_t plus one, e.g. 1 for title */
    uint16_t charset;                        /*!< character set of the value, e.g. ESP_AVRC_CHARSET_UTF8 */
    uint16_t len;                            /*!< length of the value in bytes, not including any terminating null */
    const uint8_t *p_value;                  /*!< value, can be freed once the API returns */
} esp_avrc_tg_elem_attr_t;

/**
 * @brief AVRCP profile status parameters
 */
typedef struct {
    bool avrc_ct_inited;                   /*!< AVRCP CT initialization */
    bool avrc_tg_inited;                   /*!< AVRCP TG initialization */
    uint8_t ct_cover_art_conn_num;         /*!< Number of cover art client connections */
} esp_avrc_profile_status_t;

/**
 * @brief Bluetooth AVRCP Initiation states
 */
typedef enum {
    ESP_AVRC_INIT_SUCCESS = 0,                /*!< Indicate init successful */
    ESP_AVRC_INIT_ALREADY,                    /*!< Indicate init repeated */
    ESP_AVRC_INIT_FAIL,                       /*!< Indicate init fail */
    ESP_AVRC_DEINIT_SUCCESS,                  /*!< Indicate deinit successful */
    ESP_AVRC_DEINIT_ALREADY,                  /*!< Indicate deinit repeated */
    ESP_AVRC_DEINIT_FAIL,                     /*!< Indicate deinit fail */
} esp_avrc_init_state_t;

/**
 * @brief AVRCP target initialization configuration
 */
typedef struct {
    bool app_settings;                        /*!< Advertise Player Application Settings in SDP and forward player application setting commands to the application */
} esp_avrc_tg_cfg_t;

/**
 * @brief Default AVRCP target initialization configuration
 */
#define ESP_AVRC_TG_CFG_DEFAULT() { \
    .app_settings = false,          \
}

/// AVRC controller callback parameters
typedef union {
    /**
     * @brief ESP_AVRC_CT_CONNECTION_STATE_EVT
     */
    struct avrc_ct_conn_stat_param {
        bool connected;                          /*!< whether AVRC connection is set up */
        esp_bd_addr_t remote_bda;                /*!< remote bluetooth device address */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } conn_stat;                                 /*!< AVRC connection status */

    /**
     * @brief ESP_AVRC_CT_PASSTHROUGH_RSP_EVT
     */
    struct avrc_ct_psth_rsp_param {
        uint8_t tl;                              /*!< transaction label, 0 to 15. 14 and 15 may appear for stack-initiated Play/Pause */
        uint8_t key_code;                        /*!< passthrough command code */
        uint8_t key_state;                       /*!< 0 for PRESSED, 1 for RELEASED */
        esp_avrc_rsp_t rsp_code;                 /*!< response code */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } psth_rsp;                                  /*!< passthrough command response */

    /**
     * @brief ESP_AVRC_CT_METADATA_RSP_EVT
     */
    struct avrc_ct_meta_rsp_param {
        uint8_t attr_id;                         /*!< id of metadata attribute */
        uint8_t *attr_text;                      /*!< attribute itself */
        int attr_length;                         /*!< attribute character length */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } meta_rsp;                                  /*!< metadata attributes response */

    /**
     * @brief ESP_AVRC_CT_PLAY_STATUS_RSP_EVT
     */
    struct avrc_ct_get_play_status_rsp_param {
        uint32_t song_length;                    /*!< total length of the playing song in milliseconds */
        uint32_t song_position;                  /*!< current position of the playing song in milliseconds elapsed */
        esp_avrc_playback_stat_t play_status;    /*!< current status of playing */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } play_status_rsp;                           /*!< get play status command response */

    /**
     * @brief ESP_AVRC_CT_CHANGE_NOTIFY_EVT
     */
    struct avrc_ct_change_notify_param {
        uint8_t event_id;                        /*!< id of AVRC event notification */
        esp_avrc_rn_param_t event_parameter;     /*!< event notification parameter */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } change_ntf;                                /*!< notifications */

    /**
     * @brief ESP_AVRC_CT_REMOTE_FEATURES_EVT
     */
    struct avrc_ct_rmt_feats_param {
        uint32_t feat_mask;                      /*!< AVRC feature mask of remote device */
        uint16_t tg_feat_flag;                   /*!< feature flag of remote device as TG */
        esp_bd_addr_t remote_bda;                /*!< remote bluetooth device address */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } rmt_feats;                                 /*!< AVRC features discovered from remote SDP server */

    /**
     * @brief ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT
     */
    struct avrc_ct_get_rn_caps_rsp_param {
        uint8_t cap_count;                       /*!< number of items provided in event or company_id according to cap_id used */
        esp_avrc_rn_evt_cap_mask_t evt_set;      /*!< supported event_ids represented in bit-mask */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } get_rn_caps_rsp;                           /*!< get supported event capabilities response from AVRCP target */

    /**
     * @brief ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT
     */
    struct avrc_ct_set_volume_rsp_param {
        uint8_t volume;                          /*!< the volume which has actually been set, range is 0 to 0x7f, means 0% to 100% */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } set_volume_rsp;                            /*!< set absolute volume response event */

    /**
     * @brief ESP_AVRC_CT_COVER_ART_STATE_EVT
     */
    struct avrc_ct_cover_art_state_param {
        esp_avrc_cover_art_conn_state_t state;   /*!< indicate the Cover Art connection status */
        esp_bt_status_t reason;                  /*!< the disconnect reason of Cover Art connection */
        esp_bd_addr_t remote_bda;                /*!< remote bluetooth device address */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } cover_art_state;                           /*!< AVRC Cover Art connection state change event */

    /**
     * @brief ESP_AVRC_CT_COVER_ART_DATA_EVT
     */
    struct avrc_ct_cover_art_data_param {
        esp_bt_status_t status;                 /*!< indicate whether the get operation is success, p_data is valid only when status is ESP_BT_STATUS_SUCCESS */
        bool final;                             /*!< indicate whether this data event is the final one, true if we have received the entire object */
        uint16_t data_len;                      /*!< the data length of this data event, in bytes */
        uint8_t *p_data;                        /*!< pointer to data, should copy to other buff before event callback return */
        esp_bd_addr_t remote_bda;               /*!< remote bluetooth device address */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } cover_art_data;                           /*!< AVRC Cover Art data event */

    /**
     * @brief ESP_AVRC_CT_PROF_STATE_EVT
     */
    struct avrc_ct_init_stat_param {
        esp_avrc_init_state_t state;            /*!< avrc ct initialization param */
    } avrc_ct_init_stat;                        /*!< status to indicate avrcp ct init or deinit */

    /**
     * @brief ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT and ESP_AVRC_CT_LIST_APP_VALUES_RSP_EVT
     */
    struct avrc_ct_ps_id_list_rsp_param {
        uint8_t tl;                              /*!< transaction label of the request, 0 to 15 */
        uint8_t status;                          /*!< 0 if the target accepted the command. A non-zero value below 0xFF is the
                                                      AVRCP error status byte from the target's REJECT response. Values in
                                                      esp_avrc_meta_status_t apply, except ESP_AVRC_META_STS_BAD_CMD; the target
                                                      may also return a later non-zero General Reject status.
                                                      ESP_AVRC_CT_RSP_STATUS_UNAVAILABLE means the status was missing or was
                                                      ESP_AVRC_META_STS_BAD_CMD (0x00). No event is reported if the target
                                                      does not respond */
        uint8_t num;                             /*!< number of valid entries in ids */
        uint8_t ids[ESP_AVRC_PS_MAX_NUM];        /*!< attribute ids or value ids */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } list_app_attr_rsp;                         /*!< list player application attributes; list_app_values_rsp uses the same layout */

    struct avrc_ct_ps_id_list_rsp_param list_app_values_rsp; /*!< list player application values */

    /**
     * @brief ESP_AVRC_CT_GET_CUR_APP_VALUE_RSP_EVT
     */
    struct avrc_ct_cur_app_value_rsp_param {
        uint8_t tl;                              /*!< transaction label of the request, 0 to 15 */
        uint8_t status;                          /*!< 0 if the target accepted the command. A non-zero value below 0xFF is the
                                                      AVRCP error status byte from the target's REJECT response. Values in
                                                      esp_avrc_meta_status_t apply, except ESP_AVRC_META_STS_BAD_CMD; the target
                                                      may also return a later non-zero General Reject status.
                                                      ESP_AVRC_CT_RSP_STATUS_UNAVAILABLE means the status was missing or was
                                                      ESP_AVRC_META_STS_BAD_CMD (0x00). No event is reported if the target
                                                      does not respond */
        uint8_t num;                             /*!< number of valid entries in vals */
        esp_avrc_set_app_value_param_t vals[ESP_AVRC_PS_MAX_NUM]; /*!< current attribute values */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } cur_app_value_rsp;                         /*!< get current player application setting value response */

    /**
     * @brief ESP_AVRC_CT_GET_APP_ATTR_TEXT_RSP_EVT and ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT
     */
    struct avrc_ct_app_text_rsp_param {
        uint8_t tl;                              /*!< transaction label of the request, 0 to 15 */
        uint8_t status;                          /*!< 0 if the target accepted the command. A non-zero value below 0xFF is the
                                                      AVRCP error status byte from the target's REJECT response. Values in
                                                      esp_avrc_meta_status_t apply, except ESP_AVRC_META_STS_BAD_CMD; the target
                                                      may also return a later non-zero General Reject status.
                                                      ESP_AVRC_CT_RSP_STATUS_UNAVAILABLE means the status was missing or was
                                                      ESP_AVRC_META_STS_BAD_CMD (0x00). No event is reported if the target
                                                      does not respond */
        uint8_t num;                             /*!< number of valid entries in texts */
        esp_avrc_app_setting_text_rsp_t *texts;  /*!< attribute or value texts, valid until this callback returns; NULL when num is 0 */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } app_attr_text_rsp;                         /*!< get player application attribute text response */

    struct avrc_ct_app_text_rsp_param app_value_text_rsp; /*!< get player application value text response */

    /**
     * @brief ESP_AVRC_CT_INFORM_CHARSET_RSP_EVT and ESP_AVRC_CT_SET_PLAYER_APP_VALUE_RSP_EVT
     */
    struct avrc_ct_ps_cmd_rsp_param {
        uint8_t tl;                              /*!< transaction label of the request, 0 to 15 */
        uint8_t status;                          /*!< 0 if the target accepted the command. A non-zero value below 0xFF is the
                                                      AVRCP error status byte from the target's REJECT response. Values in
                                                      esp_avrc_meta_status_t apply, except ESP_AVRC_META_STS_BAD_CMD; the target
                                                      may also return a later non-zero General Reject status.
                                                      ESP_AVRC_CT_RSP_STATUS_UNAVAILABLE means the status was missing or was
                                                      ESP_AVRC_META_STS_BAD_CMD (0x00). No event is reported if the target
                                                      does not respond */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } ps_cmd_rsp;                                /*!< inform charset or set player application value response */

} esp_avrc_ct_cb_param_t;

/// AVRC target callback parameters
typedef union {
    /**
     * @brief ESP_AVRC_TG_CONNECTION_STATE_EVT
     */
    struct avrc_tg_conn_stat_param {
        bool connected;                          /*!< whether AVRC connection is set up */
        esp_bd_addr_t remote_bda;                /*!< remote bluetooth device address */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } conn_stat;                                 /*!< AVRC connection status */

    /**
     * @brief ESP_AVRC_TG_REMOTE_FEATURES_EVT
     */
    struct avrc_tg_rmt_feats_param {
        uint32_t feat_mask;                      /*!< AVRC feature mask of remote device */
        uint16_t ct_feat_flag;                   /*!< feature flag of remote device as CT */
        esp_bd_addr_t remote_bda;                /*!< remote bluetooth device address */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } rmt_feats;                                 /*!< AVRC features discovered through SDP */

    /**
     * @brief ESP_AVRC_TG_PASSTHROUGH_CMD_EVT
     */
    struct avrc_tg_psth_cmd_param {
        uint8_t key_code;                        /*!< passthrough command code */
        uint8_t key_state;                       /*!< 0 for PRESSED, 1 for RELEASED */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } psth_cmd;                                  /*!< passthrough command */

    /**
     * @brief ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT
     */
    struct avrc_tg_set_abs_vol_param {
        uint8_t volume;                          /*!< volume ranges from 0 to 127 */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } set_abs_vol;                               /*!< set absolute volume command targeted on audio sink */

    /**
     * @brief ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT
     */
    struct avrc_tg_reg_ntf_param {
        uint8_t event_id;                        /*!< event id of AVRC RegisterNotification */
        uint32_t event_parameter;                /*!< event notification parameter */
        esp_avrc_conn_hdl_t conn_hdl;             /*!< AVRCP connection handle of this peer */
    } reg_ntf;                                   /*!< register notification */

    /**
     * @brief ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT
     */
    struct avrc_tg_set_app_value_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        uint8_t num_val;                         /*!< attribute num */
        esp_avrc_set_app_value_param_t *p_vals;  /*!< point to the id and value of player application attribute */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } set_app_value;                             /*!< set player application value */

    /**
     * @brief ESP_AVRC_TG_PROF_STATE_EVT
     */
    struct avrc_tg_init_stat_param {
        esp_avrc_init_state_t state;            /*!< avrc tg initialization param */
    } avrc_tg_init_stat;                        /*!< status to indicate avrcp tg init or deinit */

    /**
     * @brief ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT
     */
    struct avrc_tg_list_app_attr_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } list_app_attr;                             /*!< list player application setting attributes */

    /**
     * @brief ESP_AVRC_TG_LIST_PLAYER_APP_VALUES_EVT
     */
    struct avrc_tg_list_app_values_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        uint8_t attr_id;                         /*!< player application setting attribute, refer to esp_avrc_ps_attr_ids_t */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } list_app_values;                           /*!< list values of a player application setting attribute */

    /**
     * @brief ESP_AVRC_TG_GET_CUR_PLAYER_APP_VALUE_EVT
     */
    struct avrc_tg_get_cur_app_value_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        uint8_t num_attr;                        /*!< number of attributes requested */
        uint8_t attr_ids[ESP_AVRC_PS_MAX_NUM];   /*!< requested attributes, refer to esp_avrc_ps_attr_ids_t */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } get_cur_app_value;                         /*!< get current player application setting values */

    /**
     * @brief ESP_AVRC_TG_GET_PLAYER_APP_ATTR_TEXT_EVT
     */
    struct avrc_tg_get_app_attr_text_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        uint8_t num_attr;                        /*!< number of attributes requested */
        uint8_t attr_ids[ESP_AVRC_PS_MAX_NUM];   /*!< requested attributes, refer to esp_avrc_ps_attr_ids_t */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } get_app_attr_text;                         /*!< get displayable text of player application setting attributes */

    /**
     * @brief ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT
     */
    struct avrc_tg_get_app_value_text_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        uint8_t attr_id;                         /*!< attribute the values belong to, refer to esp_avrc_ps_attr_ids_t */
        uint8_t num_val;                         /*!< number of values requested */
        uint8_t val_ids[ESP_AVRC_PS_MAX_NUM];    /*!< requested values */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } get_app_value_text;                        /*!< get displayable text of player application setting values */

    /**
     * @brief ESP_AVRC_TG_INFORM_DISPLAY_CHARSET_EVT
     */
    struct avrc_tg_inform_charset_param {
        uint8_t num_charset;                     /*!< number of character sets the controller can display */
        uint16_t charsets[ESP_AVRC_CHARSET_MAX_NUM]; /*!< IANA character set IDs, e.g. ESP_AVRC_CHARSET_UTF8 */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } inform_charset;                            /*!< displayable character sets of the controller */

    /**
     * @brief ESP_AVRC_TG_GET_PLAY_STATUS_EVT
     */
    struct avrc_tg_get_play_status_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } get_play_status;                           /*!< get play status */

    /**
     * @brief ESP_AVRC_TG_GET_ELEM_ATTR_EVT
     */
    struct avrc_tg_get_elem_attr_param {
        uint16_t trans_id;                       /*!< transaction ID (low 4 bits are the AVCTP transaction label), pass it back in the response */
        uint8_t num_attr;                        /*!< number of attributes requested, 0 means all attributes are requested */
        uint32_t attr_ids[ESP_AVRC_MD_ATTR_MAX_NUM]; /*!< requested media attribute IDs, see esp_avrc_tg_elem_attr_t::attr_id */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } get_elem_attr;                             /*!< get attributes of the currently playing element */

    /**
     * @brief ESP_AVRC_TG_SEND_META_RSP_EVT
     */
    struct avrc_tg_send_meta_rsp_param {
        esp_avrc_tg_rsp_stat_t status;           /*!< whether the response was sent, timed out, or dropped */
        esp_avrc_tg_cb_event_t cmd_evt;          /*!< command event being answered (ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT or ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT to ESP_AVRC_TG_GET_ELEM_ATTR_EVT), 0 if unknown */
        uint16_t trans_id;                       /*!< transaction ID reported in the command event */
        esp_avrc_conn_hdl_t conn_hdl;            /*!< AVRCP connection handle of this peer */
    } meta_rsp_stat;                             /*!< result of answering or timing out on a metadata command */

} esp_avrc_tg_cb_param_t;

/**
 * @brief           AVRCP controller callback function type
 *
 * @param           event : Event type
 *
 * @param           param : Pointer to callback parameter union
 */
typedef void (* esp_avrc_ct_cb_t)(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param);

/**
 * @brief           AVRCP target callback function type
 *
 * @param           event : Event type
 *
 * @param           param : Pointer to callback parameter union
 */
typedef void (* esp_avrc_tg_cb_t)(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param);


/**
 * @brief           Register application callbacks to AVRCP module. This function should be
 *                  called after esp_bluedroid_enable() completes successfully.
 *
 * @param[in]       callback: AVRCP controller callback function
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_avrc_ct_register_callback(esp_avrc_ct_cb_t callback);

/**
 *
 * @brief           Initialize the bluetooth AVRCP controller module, This function should be called
 *                  after esp_bluedroid_enable() completes successfully. Note: AVRC cannot work independently,
 *                  AVRC should be used along with A2DP and AVRC should be initialized before A2DP.
 *                  `ESP_AVRC_CT_PROF_STATE_EVT` with `ESP_AVRC_INIT_SUCCESS` will be reported to the APP layer.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_avrc_ct_init(void);

/**
 *
 * @brief           De-initialize AVRCP controller module. This function should be called after
 *                  `esp_bluedroid_enable()` completes successfully. Note: AVRC cannot work independently,
 *                  AVRC should be used along with A2DP and AVRC should be deinitialized before A2DP.
 *                  `ESP_AVRC_CT_PROF_STATE_EVT` with `ESP_AVRC_DEINIT_SUCCESS` will be reported to the APP layer.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 */
esp_err_t esp_avrc_ct_deinit(void);

/**
 *
 * @brief           Send player application settings command to AVRCP target. This function should be called
 *                  after ESP_AVRC_CT_CONNECTION_STATE_EVT is received and AVRCP connection is established.
 *
 * @param[in]       tl : transaction label, 0 to ESP_AVRC_TRANS_LABEL_MAX (15). Consecutive commands should use different values.
 *
 * @param[in]       attr_id : player application setting attribute IDs from one of esp_avrc_ps_attr_ids_t
 *
 * @param[in]       value_id : attribute value defined for the specific player application setting attribute
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_avrc_ct_send_set_player_value_cmd_by_handle() instead.
 */
esp_err_t esp_avrc_ct_send_set_player_value_cmd(uint8_t tl, uint8_t attr_id, uint8_t value_id)
__attribute__((deprecated("Please use esp_avrc_ct_send_set_player_value_cmd_by_handle() instead")));

/**
 * @brief           Send player application settings command to the AVRCP target identified by
 *                  connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX (13); 14 and 15 are reserved for the stack
 * @param[in]       attr_id, value_id : see esp_avrc_ct_send_set_player_value_cmd()
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the command
 *                  is dropped. No event is reported.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: @p conn_hdl is ESP_A2D_INVALID_CONN_HDL, or @p tl or @p attr_id is invalid
 *                  - ESP_FAIL: others
 */
esp_err_t esp_avrc_ct_send_set_player_value_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl,
                                                          uint8_t attr_id, uint8_t value_id);

/**
 * @brief           Send GetCapabilities PDU to AVRCP target to retrieve remote device's supported
 *                  notification event_ids. This function should be called after
 *                  ESP_AVRC_CT_CONNECTION_STATE_EVT is received and AVRCP connection is established.
 *
 * @param[in]       tl : transaction label, 0 to ESP_AVRC_TRANS_LABEL_MAX (15). Consecutive commands should use different values.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle() instead.
 */
esp_err_t esp_avrc_ct_send_get_rn_capabilities_cmd(uint8_t tl)
__attribute__((deprecated("Please use esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle() instead")));

/**
 * @brief           Send GetCapabilities to the AVRCP target identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX (13); 14 and 15 are reserved for the stack
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the command
 *                  is dropped. No event is reported.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: @p conn_hdl is ESP_A2D_INVALID_CONN_HDL, or @p tl is invalid
 *                  - ESP_FAIL: others
 */
esp_err_t esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl);

/**
 * @brief           Send register notification command to AVRCP target. This function should be called after
 *                  ESP_AVRC_CT_CONNECTION_STATE_EVT is received and AVRCP connection is established.
 *
 * @param[in]       tl : transaction label, 0 to ESP_AVRC_TRANS_LABEL_MAX (15). Consecutive commands should use different values.
 *
 * @param[in]       event_id : id of events, e.g. ESP_AVRC_RN_PLAY_STATUS_CHANGE, ESP_AVRC_RN_TRACK_CHANGE, etc.
 *
 * @param[in]       event_parameter : playback interval for ESP_AVRC_RN_PLAY_POS_CHANGED;
 *                                    For other events , value of this parameter is ignored.
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_NOT_SUPPORTED: if the event_id is not supported in current implementation
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_avrc_ct_send_register_notification_cmd_by_handle() instead.
 */
esp_err_t esp_avrc_ct_send_register_notification_cmd(uint8_t tl, uint8_t event_id, uint32_t event_parameter)
__attribute__((deprecated("Please use esp_avrc_ct_send_register_notification_cmd_by_handle() instead")));

/**
 * @brief           Register notification on the AVRCP target identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX (13); 14 and 15 are reserved for the stack
 * @param[in]       event_id, event_parameter : see esp_avrc_ct_send_register_notification_cmd()
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the command
 *                  is dropped. No event is reported.
 */
esp_err_t esp_avrc_ct_send_register_notification_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl,
                                                               uint8_t event_id, uint32_t event_parameter);

/**
 * @brief           Send set absolute volume command to AVRCP target. This function should be called after
 *                  ESP_AVRC_CT_CONNECTION_STATE_EVT is received and AVRCP connection is established.
 *
 * @param[in]       tl : transaction label, 0 to ESP_AVRC_TRANS_LABEL_MAX (15). Consecutive commands should use different values.
 *
 * @param[in]       volume : volume, 0 to 0x7f, means 0% to 100%
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_NOT_SUPPORTED: if the event_id is not supported in current implementation
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_avrc_ct_send_set_absolute_volume_cmd_by_handle() instead.
 */
esp_err_t esp_avrc_ct_send_set_absolute_volume_cmd(uint8_t tl, uint8_t volume)
__attribute__((deprecated("Please use esp_avrc_ct_send_set_absolute_volume_cmd_by_handle() instead")));

/**
 * @brief           Set absolute volume on the AVRCP target identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX (13); 14 and 15 are reserved for the stack
 * @param[in]       volume : see esp_avrc_ct_send_set_absolute_volume_cmd()
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the command
 *                  is dropped. No event is reported.
 */
esp_err_t esp_avrc_ct_send_set_absolute_volume_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t volume);

/**
 * @brief           Send metadata command to AVRCP target. This function should be called after
 *                  ESP_AVRC_CT_CONNECTION_STATE_EVT is received and AVRCP connection is established.
 *
 * @param[in]       tl : transaction label, 0 to ESP_AVRC_TRANS_LABEL_MAX (15). Consecutive commands should use different values.
 *
 * @param[in]       attr_mask : mask of attributes, e.g. ESP_AVRC_MD_ATTR_ID_TITLE | ESP_AVRC_MD_ATTR_ID_ARTIST.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_avrc_ct_send_metadata_cmd_by_handle() instead.
 */
esp_err_t esp_avrc_ct_send_metadata_cmd(uint8_t tl, uint8_t attr_mask)
__attribute__((deprecated("Please use esp_avrc_ct_send_metadata_cmd_by_handle() instead")));

/**
 * @brief           Send a metadata command to the AVRCP target identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX (13); 14 and 15 are reserved for the stack
 * @param[in]       attr_mask : see esp_avrc_ct_send_metadata_cmd()
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the command
 *                  is dropped. No event is reported.
 */
esp_err_t esp_avrc_ct_send_metadata_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t attr_mask);

/**
 * @brief           Send passthrough command to AVRCP target. This function should be called after
 *                  ESP_AVRC_CT_CONNECTION_STATE_EVT is received and AVRCP connection is established.
 *
 * @param[in]       tl : transaction label, 0 to ESP_AVRC_TRANS_LABEL_MAX (15). Consecutive commands should use different values.
 *
 * @param[in]       key_code : passthrough command code, e.g. ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_STOP, etc.
 *
 * @param[in]       key_state : passthrough command key state, ESP_AVRC_PT_CMD_STATE_PRESSED or
 *                  ESP_AVRC_PT_CMD_STATE_RELEASED
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_avrc_ct_send_passthrough_cmd_by_handle() instead.
 */
esp_err_t esp_avrc_ct_send_passthrough_cmd(uint8_t tl, uint8_t key_code, uint8_t key_state)
__attribute__((deprecated("Please use esp_avrc_ct_send_passthrough_cmd_by_handle() instead")));

/**
 * @brief           Send a passthrough command to the AVRCP target identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX (13); 14 and 15 are reserved for the stack
 * @param[in]       key_code, key_state : see esp_avrc_ct_send_passthrough_cmd()
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the command
 *                  is dropped. No event is reported.
 */
esp_err_t esp_avrc_ct_send_passthrough_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t key_code,
                                                     uint8_t key_state);

/**
 * @brief           Send get play status command to AVRCP target. This function should be called after
 *                  ESP_AVRC_CT_CONNECTION_STATE_EVT is received and AVRCP connection is established.
 *
 * @param[in]       tl : transaction label, 0 to ESP_AVRC_TRANS_LABEL_MAX (15). Consecutive commands should use different values.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_avrc_ct_send_get_play_status_cmd_by_handle() instead.
 */
esp_err_t esp_avrc_ct_send_get_play_status_cmd(uint8_t tl)
__attribute__((deprecated("Please use esp_avrc_ct_send_get_play_status_cmd_by_handle() instead")));

/**
 * @brief           Get play status from the AVRCP target identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX (13); 14 and 15 are reserved for the stack
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the command
 *                  is dropped. No event is reported.
 */
esp_err_t esp_avrc_ct_send_get_play_status_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl);

/**
 * @brief           Ask the target for its player application attribute ids.
 *                  The result comes back as ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT.
 *
 * @param[in]       conn_hdl : AVRCP connection handle
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX
 */
esp_err_t esp_avrc_ct_send_list_player_app_attr_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl);

/**
 * @brief           Ask the target for the values of one player application attribute.
 *                  The result comes back as ESP_AVRC_CT_LIST_APP_VALUES_RSP_EVT.
 *
 * @param[in]       conn_hdl : AVRCP connection handle
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX
 * @param[in]       attr_id : attribute id, refer to esp_avrc_ps_attr_ids_t
 */
esp_err_t esp_avrc_ct_send_list_player_app_values_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl, uint8_t attr_id);

/**
 * @brief           Ask the target for the current value of the given attributes.
 *                  The result comes back as ESP_AVRC_CT_GET_CUR_APP_VALUE_RSP_EVT.
 *
 * @param[in]       conn_hdl : AVRCP connection handle
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX
 * @param[in]       num_attr : number of attributes, 1 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       attr_ids : attribute ids
 */
esp_err_t esp_avrc_ct_send_get_cur_player_app_value_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl,
                                                                  uint8_t num_attr, const uint8_t *attr_ids);

/**
 * @brief           Ask the target for the display text of the given attributes.
 *                  Each text comes back as ESP_AVRC_CT_GET_APP_ATTR_TEXT_RSP_EVT.
 *
 * @param[in]       conn_hdl : AVRCP connection handle
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX
 * @param[in]       num_attr : number of attributes, 1 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       attr_ids : attribute ids
 */
esp_err_t esp_avrc_ct_send_get_player_app_attr_text_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl,
                                                                  uint8_t num_attr, const uint8_t *attr_ids);

/**
 * @brief           Ask the target for the display text of the given values.
 *                  Each text comes back as ESP_AVRC_CT_GET_APP_VALUE_TEXT_RSP_EVT.
 *
 * @param[in]       conn_hdl : AVRCP connection handle
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX
 * @param[in]       attr_id : attribute these values belong to
 * @param[in]       num_val : number of values, 1 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       val_ids : value ids
 */
esp_err_t esp_avrc_ct_send_get_player_app_value_text_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl,
                                                                   uint8_t attr_id, uint8_t num_val,
                                                                   const uint8_t *val_ids);

/**
 * @brief           Tell the target which character sets this controller can display.
 *                  The accept or reject comes back as ESP_AVRC_CT_INFORM_CHARSET_RSP_EVT.
 *
 * @param[in]       conn_hdl : AVRCP connection handle
 * @param[in]       tl : transaction label, 0 to ESP_USER_AVRC_TRANS_LABEL_MAX
 * @param[in]       num_charset : number of character sets, 1 to ESP_AVRC_CHARSET_MAX_NUM
 * @param[in]       charsets : IANA character set ids, e.g. ESP_AVRC_CHARSET_UTF8
 */
esp_err_t esp_avrc_ct_send_inform_display_charset_cmd_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t tl,
                                                                uint8_t num_charset, const uint16_t *charsets);

/**
 * @brief           Register application callbacks to AVRCP target module. This function should be
 *                  called after esp_bluedroid_enable() completes successfully.
 *
 * @param[in]       callback: AVRCP target callback function
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_avrc_tg_register_callback(esp_avrc_tg_cb_t callback);

/**
 *
 * @brief           Initialize the bluetooth AVRCP target module with default configuration
 *                  (ESP_AVRC_TG_CFG_DEFAULT()). This function should be called
 *                  after esp_bluedroid_enable() completes successfully. Note: AVRC cannot work independently,
 *                  AVRC should be used along with A2DP and AVRC should be initialized before A2DP.
 *                  ESP_AVRC_TG_PROF_STATE_EVT with ESP_AVRC_INIT_SUCCESS will reported to the APP layer.
 *
 * @deprecated      Please use esp_avrc_tg_init_with_cfg() instead.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_avrc_tg_init(void)
__attribute__((deprecated("Please use esp_avrc_tg_init_with_cfg() instead")));

/**
 *
 * @brief           Initialize the bluetooth AVRCP target module with configuration.
 *                  This function should be called after esp_bluedroid_enable() completes successfully
 *                  and before initializing A2DP.
 *                  ESP_AVRC_TG_PROF_STATE_EVT with ESP_AVRC_INIT_SUCCESS will be reported to the APP layer.
 *
 * @param[in]       cfg: initialization configuration. Start from ESP_AVRC_TG_CFG_DEFAULT() and set
 *                       app_settings when the application supports Player Application Settings.
 *
 * @return
 *                  - ESP_OK: if the initialization request is sent successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: if cfg is NULL
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_avrc_tg_init_with_cfg(const esp_avrc_tg_cfg_t *cfg);

/**
 *
 * @brief           De-initialize AVRCP target module. This function should be called after
 *                  after esp_bluedroid_enable() completes successfully. Note: AVRC cannot work independently,
 *                  AVRC should be used along with A2DP and AVRC should be deinitialized before A2DP.
 *                  ESP_AVRC_TG_PROF_STATE_EVT with ESP_AVRC_DEINIT_SUCCESS will reported to the APP layer.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 */
esp_err_t esp_avrc_tg_deinit(void);

/**
 *
 * @brief           Get the current filter of remote passthrough commands on AVRC target. Filter is given by
 *                  filter type and bit mask for the passthrough commands. This function should be called
 *                  after esp_avrc_tg_init_with_cfg().
 *                  For filter type ESP_AVRC_PSTH_FILTER_ALLOWED_CMD, the retrieved command set is constant and
 *                  it covers all of the passthrough commands that can possibly be supported.
 *                  For filter type ESP_AVRC_PSTH_FILTER_SUPPORT_COMMANDS, the retrieved command set covers the
 *                  passthrough commands selected to be supported according to current configuration. The
 *                  configuration can be changed using esp_avrc_tg_set_psth_cmd_filter().
 *
 * @param[in]       filter : The type of filter to retrieve.
 * @param[out]      cmd_set : A pointer to a bit mask that will be populated with the passthrough commands according to the filter type.
 *                            Each bit in the mask corresponds to a specific passthrough command. This parameter should not be NULL.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC TG is not initialized
 *                  - ESP_ERR_INVALID_ARG: if filter type is invalid or cmd_set is NULL
 *                  - ESP_FAIL: otherwise
 */
esp_err_t esp_avrc_tg_get_psth_cmd_filter(esp_avrc_psth_filter_t filter, esp_avrc_psth_bit_mask_t *cmd_set);

/**
 *
 * @brief           Set the filter of remote passthrough commands on AVRC target. Filter is given by
 *                  filter type and bit mask for the passthrough commands. This function should be called
 *                  after esp_avrc_tg_init_with_cfg().
 *
 *                  If filter type is ESP_AVRC_PSTH_FILTER_SUPPORT_CMD, the passthrough commands which
 *                  are set "1" as given in cmd_set will generate ESP_AVRC_CT_PASSTHROUGH_RSP_EVT callback
 *                  event and are auto-accepted in the protocol stack, other commands are replied with response
 *                  type "NOT IMPLEMENTED" (8). The set of supported commands should be a subset of allowed
 *                  command set. The allowed command set can be retrieved using esp_avrc_tg_get_psth_cmd_filter()
 *                  with filter type "ESP_AVRC_PSTH_FILTER_ALLOWED_CMD".
 *
 *                  Filter type "ESP_AVRC_PSTH_FILTER_ALLOWED_CMD" does not apply to this function.
 *
 * @param[in]       filter : The type of filter to set.
 * @param[in]       cmd_set : A pointer to the bit mask of passthrough commands to support.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled
 *                  - ESP_ERR_INVALID_ARG: if filter type is invalid or cmd_set is NULL
 *                  - ESP_ERR_NOT_SUPPORTED:: if filter type is ESP_AVRC_PSTH_FILTER_ALLOWED_CMD, or cmd_set
 *                    includes commands that are not allowed
 *
 */
esp_err_t esp_avrc_tg_set_psth_cmd_filter(esp_avrc_psth_filter_t filter, const esp_avrc_psth_bit_mask_t *cmd_set);

/**
 * @brief           Operate on the type esp_avrc_psth_bit_mask_t with regard to a specific PASSTHROUGH command.
 *
 * @param[in]       op: operation requested on the bit mask field
 *
 * @param[in]       psth: pointer to passthrough command bit mask structure
 *
 * @param[in]       cmd: passthrough command code
 *
 * @return          For operation ESP_AVRC_BIT_MASK_OP_SET or ESP_AVRC_BIT_MASK_OP_CLEAR, return
 *                  true for a successful operation, otherwise return false.
 *                  For operation ESP_AVRC_BIT_MASK_OP_TEST, return true if the corresponding bit
 *                  is set, otherwise false.
 *
 */
bool esp_avrc_psth_bit_mask_operation(esp_avrc_bit_mask_op_t op, esp_avrc_psth_bit_mask_t *psth, esp_avrc_pt_cmd_t cmd);

/**
 *
 * @brief           Get the requested event notification capabilities on local AVRC target. The capability is returned
 *                  in a bit mask representation in evt_set. This function should be called after esp_avrc_tg_init_with_cfg().
 *
 *                  For capability type "ESP_AVRC_RN_CAP_ALLOWED_EVT, the retrieved event set is constant and
 *                  it covers all of the notification events that can possibly be supported with current
 *                  implementation.
 *
 *                  For capability type ESP_AVRC_RN_CAP_SUPPORTED_EVT, the event set covers the notification
 *                  events selected to be supported under current configuration, The configuration can be
 *                  changed using esp_avrc_tg_set_rn_evt_cap().
 *
 * @param[in]       cap : The type of capability to retrieve
 * @param[out]      evt_set : A pointer to a bit mask that will store the event notification capabilities.
 *                            Each bit in the mask corresponds to a specific event. This parameter should not be NULL.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC TG is not initialized
 *                  - ESP_ERR_INVALID_ARG: if cap is invalid or evt_set is NULL
 *                  - ESP_FAIL: otherwise
 */
esp_err_t esp_avrc_tg_get_rn_evt_cap(esp_avrc_rn_evt_cap_t cap, esp_avrc_rn_evt_cap_mask_t *evt_set);

/**
 *
 * @brief           Set the event notification capabilities on local AVRCP target. The capability is given in a
 *                  bit mask representation in evt_set and must be a subset of allowed event IDs with current
 *                  implementation. This function should be called after esp_avrc_tg_init_with_cfg().
 *
 * @param[in]       evt_set : A pointer to a bit mask representing the event notification capabilities to be set.
 *                            Each bit in the mask corresponds to a specific event. This parameter cannot be NULL.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled
 *                  - ESP_ERR_INVALID_ARG: if evt_set is NULL
 *
 */
esp_err_t esp_avrc_tg_set_rn_evt_cap(const esp_avrc_rn_evt_cap_mask_t *evt_set);

/**
 * @brief           Operate on the type esp_avrc_rn_evt_cap_mask_t with regard to a specific event.
 *
 * @param[in]       op: operation requested on the bit mask field
 *
 * @param[in]       events: pointer to event notification capability bit mask structure
 *
 * @param[in]       event_id: notification event code
 *
 * @return          For operation ESP_AVRC_BIT_MASK_OP_SET or ESP_AVRC_BIT_MASK_OP_CLEAR, return
 *                  true for a successful operation, otherwise return false.
 *
 *                  For operation ESP_AVRC_BIT_MASK_OP_TEST, return true if the corresponding bit
 *                  is set, otherwise false.
 *
 */
bool esp_avrc_rn_evt_bit_mask_operation(esp_avrc_bit_mask_op_t op, esp_avrc_rn_evt_cap_mask_t *events,
                                        esp_avrc_rn_event_ids_t event_id);

/**
 *
 * @brief           Send RegisterNotification Response to remote AVRCP controller. Local event notification
 *                  capability can be set using esp_avrc_tg_set_rn_evt_cap(), in a bit mask representation
 *                  in evt_set. This function should be called after esp_avrc_tg_init_with_cfg().
 *
 *                  Send ESP_AVRC_RN_RSP_INTERIM with the current value within 1000 ms after
 *                  ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT, then ESP_AVRC_RN_RSP_CHANGED when the value changes.
 *                  A CHANGED response ends the registration, the controller has to register again to get
 *                  further notifications. For ESP_AVRC_RN_PLAY_POS_CHANGED, the event_parameter of
 *                  ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT is the requested playback interval in seconds,
 *                  the application is responsible for timing the CHANGED response.
 *
 * @param[in]       event_id: notification event ID that remote AVRCP CT registers
 *
 * @param[in]       rsp: notification response code
 *
 * @param[in]       param: parameters included in the specific notification
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC TG is not initialized
 *                  - ESP_ERR_INVALID_ARG: if evt_set is NULL
 *
 *
 * @deprecated      Please use esp_avrc_tg_send_rn_rsp_by_handle() instead.
 */
esp_err_t esp_avrc_tg_send_rn_rsp(esp_avrc_rn_event_ids_t event_id, esp_avrc_rn_rsp_t rsp,
                                  esp_avrc_rn_param_t *param)
__attribute__((deprecated("Please use esp_avrc_tg_send_rn_rsp_by_handle() instead")));

/**
 * @brief           Send a RegisterNotification response to the controller identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_TG_CONNECTION_STATE_EVT
 * @param[in]       event_id, rsp, param : see esp_avrc_tg_send_rn_rsp()
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK and the response
 *                  is dropped. No event is reported.
 */
esp_err_t esp_avrc_tg_send_rn_rsp_by_handle(esp_avrc_conn_hdl_t conn_hdl, esp_avrc_rn_event_ids_t event_id,
                                            esp_avrc_rn_rsp_t rsp, esp_avrc_rn_param_t *param);

/**
 * @brief           Reply to ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT with the player application setting
 *                  attributes supported by the local player.
 *
 *                  Player Application Settings events (ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT and
 *                  ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT to ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT)
 *                  are delivered when app_settings is set in esp_avrc_tg_init_with_cfg().
 *                  ESP_AVRC_TG_INFORM_DISPLAY_CHARSET_EVT is always accepted by the stack and needs no reply.
 *                  Each event that needs a reply must be answered once, either with the matching
 *                  response API or with esp_avrc_tg_send_meta_reject(), within 1000 ms. The response can be sent from
 *                  inside the event callback. ESP_AVRC_TG_SEND_META_RSP_EVT reports whether the response was sent
 *                  (ESP_AVRC_TG_RSP_ACCEPTED) or dropped. If a command is still unanswered after about 800 ms, the stack
 *                  rejects it with an internal error, reports ESP_AVRC_TG_SEND_META_RSP_EVT with
 *                  ESP_AVRC_TG_RSP_REJECTED_TIMEOUT, and drops any later reply for that trans_id.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       num_attr : number of attributes, 0 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       attr_ids : attributes, refer to esp_avrc_ps_attr_ids_t, can be NULL if num_attr is 0
 *
 * @return
 *                  - ESP_OK: response queued to the Bluetooth stack; check ESP_AVRC_TG_SEND_META_RSP_EVT for result
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled
 *                  - ESP_ERR_INVALID_ARG: if parameters are invalid
 *                  - ESP_FAIL: others
 */
esp_err_t esp_avrc_tg_send_list_app_attr_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t num_attr,
                                             const uint8_t *attr_ids);

/**
 * @brief           Reply to ESP_AVRC_TG_LIST_PLAYER_APP_VALUES_EVT with the values supported for the attribute.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       num_val : number of values, 1 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       val_ids : values, e.g. esp_avrc_ps_rpt_value_ids_t for ESP_AVRC_PS_REPEAT_MODE
 *
 * @return          see esp_avrc_tg_send_list_app_attr_rsp()
 */
esp_err_t esp_avrc_tg_send_list_app_values_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t num_val,
                                               const uint8_t *val_ids);

/**
 * @brief           Reply to ESP_AVRC_TG_GET_CUR_PLAYER_APP_VALUE_EVT with the current values of the attributes.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       num_val : number of attribute and value pairs, 1 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       vals : attribute and value pairs
 *
 * @return          see esp_avrc_tg_send_list_app_attr_rsp()
 */
esp_err_t esp_avrc_tg_send_cur_app_value_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t num_val,
                                             const esp_avrc_set_app_value_param_t *vals);

/**
 * @brief           Accept ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT after validating and applying the requested
 *                  player application setting values. Use esp_avrc_tg_send_meta_reject() with
 *                  ESP_AVRC_META_STS_BAD_PARAM to reject unsupported attributes or values.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 *
 * @return          see esp_avrc_tg_send_list_app_attr_rsp()
 */
esp_err_t esp_avrc_tg_send_set_app_value_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id);

/**
 * @brief           Reply to ESP_AVRC_TG_GET_PLAYER_APP_ATTR_TEXT_EVT with the displayable text of the attributes.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       num_attr : number of entries, 1 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       texts : entries, esp_avrc_app_setting_text_t::id is the attribute ID. The texts are copied
 *                  before the function returns
 *
 * @return          ESP_ERR_INVALID_ARG if the complete response cannot fit in the internal AVRCP response buffer;
 *                  otherwise see esp_avrc_tg_send_list_app_attr_rsp()
 *
 */
esp_err_t esp_avrc_tg_send_app_attr_text_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t num_attr,
                                             const esp_avrc_app_setting_text_t *texts);

/**
 * @brief           Reply to ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT with the displayable text of the values.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       num_val : number of entries, 1 to ESP_AVRC_PS_MAX_NUM
 * @param[in]       texts : entries, esp_avrc_app_setting_text_t::id is the value ID. The texts are copied
 *                  before the function returns
 *
 * @return          ESP_ERR_INVALID_ARG if the complete response cannot fit in the internal AVRCP response buffer;
 *                  otherwise see esp_avrc_tg_send_list_app_attr_rsp()
 */
esp_err_t esp_avrc_tg_send_app_value_text_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t num_val,
                                              const esp_avrc_app_setting_text_t *texts);

/**
 * @brief           Reply to ESP_AVRC_TG_GET_PLAY_STATUS_EVT.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       song_len : total length of the current track in milliseconds, 0xFFFFFFFF if not supported
 * @param[in]       song_pos : elapsed position of the current track in milliseconds, 0xFFFFFFFF if not supported
 * @param[in]       status : current playback status
 *
 * @return          see esp_avrc_tg_send_list_app_attr_rsp()
 */
esp_err_t esp_avrc_tg_send_play_status_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint32_t song_len,
                                           uint32_t song_pos, esp_avrc_playback_stat_t status);

/**
 * @brief           Reply to ESP_AVRC_TG_GET_ELEM_ATTR_EVT with attributes of the currently playing track.
 *                  Responses longer than one AVRCP packet are fragmented by the stack.
 *
 * @note            This version does not provide a Cover Art server, attribute ID 8 (cover art image handle)
 *                  should not be included.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       num_attr : number of attributes, 0 to ESP_AVRC_MD_ATTR_MAX_NUM
 * @param[in]       attrs : attributes, can be NULL if num_attr is 0. The values are copied before the
 *                  function returns
 *
 * @return          ESP_ERR_INVALID_ARG if the complete response cannot fit in the internal AVRCP response buffer;
 *                  otherwise see esp_avrc_tg_send_list_app_attr_rsp()
 */
esp_err_t esp_avrc_tg_send_elem_attr_rsp(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, uint8_t num_attr,
                                         const esp_avrc_tg_elem_attr_t *attrs);

/**
 * @brief           Reject a metadata command reported by one of the events listed in
 *                  esp_avrc_tg_send_list_app_attr_rsp(), e.g. because the requested attribute or value is not supported.
 *
 * @param[in]       conn_hdl : AVRCP connection handle reported in the event
 * @param[in]       trans_id : transaction ID reported in the event
 * @param[in]       status : reject reason
 *
 * @return          see esp_avrc_tg_send_list_app_attr_rsp()
 */
esp_err_t esp_avrc_tg_send_meta_reject(esp_avrc_conn_hdl_t conn_hdl, uint16_t trans_id, esp_avrc_meta_status_t status);

/**
 *
 * @brief           Start the process to establish OBEX connection used in Cover Art Client. Once the operation done,
 *                  ESP_AVRC_CT_COVER_ART_STATE_EVT will come, operation result can be found in event param. This API
 *                  can be used only when AVRC Cover Art feature is enabled.
 *
 * @param[in]       mtu: MTU used in lower level connection, should not smaller than ESP_AVRC_CA_MTU_MIN or larger than
 *                  ESP_AVRC_CA_MTU_MAX, if value is not valid, will be reset to ESP_AVRC_CA_MTU_MAX. This can limit
 *                  the max data length in cover_art_data event.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *
 * @deprecated      Please use esp_avrc_ct_cover_art_connect_by_handle() instead.
 */
esp_err_t esp_avrc_ct_cover_art_connect(uint16_t mtu)
__attribute__((deprecated("Please use esp_avrc_ct_cover_art_connect_by_handle() instead")));

/**
 * @brief           Establish the Cover Art OBEX connection to the AVRCP target identified by
 *                  connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       mtu : see esp_avrc_ct_cover_art_connect()
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *                  - ESP_ERR_INVALID_ARG: invalid connection handle
 */
esp_err_t esp_avrc_ct_cover_art_connect_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint16_t mtu);

/**
 *
 * @brief           Start the process to release the OBEX connection used in Cover Art Client.Once the operation done,
 *                  ESP_AVRC_CT_COVER_ART_STATE_EVT will come, operation result can be found in event param. This API
 *                  can be used only when AVRC Cover Art feature is enabled.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *
 * @deprecated      Please use esp_avrc_ct_cover_art_disconnect_by_handle() instead.
 */
esp_err_t esp_avrc_ct_cover_art_disconnect(void)
__attribute__((deprecated("Please use esp_avrc_ct_cover_art_disconnect_by_handle() instead")));

/**
 * @brief           Release the Cover Art OBEX connection to the AVRCP target identified by
 *                  connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *                  - ESP_ERR_INVALID_ARG: invalid connection handle
 */
esp_err_t esp_avrc_ct_cover_art_disconnect_by_handle(esp_avrc_conn_hdl_t conn_hdl);

/**
 *
 * @brief           Start the process to get image properties from Cover Art server. This API can be used only when AVRC
 *                  Cover Art feature is enabled.
 *
 * @param[in]       image_handle: pointer to image handle with a length of ESP_AVRC_CA_IMAGE_HANDLE_LEN bytes, can be freed
 *                  after this function return
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *
 * @deprecated      Please use esp_avrc_ct_cover_art_get_image_properties_by_handle() instead.
 */
esp_err_t esp_avrc_ct_cover_art_get_image_properties(uint8_t *image_handle)
__attribute__((deprecated("Please use esp_avrc_ct_cover_art_get_image_properties_by_handle() instead")));

/**
 * @brief           Get image properties from the Cover Art server of the AVRCP target identified by
 *                  connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       image_handle : see esp_avrc_ct_cover_art_get_image_properties()
 *
 * @note            Only one GET operation can be outstanding on a Cover Art BIP session.
 *                  A GET requested while another GET is in progress is ignored and does not
 *                  generate an ESP_AVRC_CT_COVER_ART_DATA_EVT for the ignored request.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *                  - ESP_ERR_INVALID_ARG: invalid connection handle or image handle
 */
esp_err_t esp_avrc_ct_cover_art_get_image_properties_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t *image_handle);

/**
 *
 * @brief           Start the process to get image from Cover Art server. This API can be used only when AVRC Cover Art
 *                  feature is enabled.
 *
 * @param[in]       image_handle: pointer to image handle with a length of ESP_AVRC_CA_IMAGE_HANDLE_LEN bytes, can be freed
 *                  after this function return
 *
 * @param[in]       image_descriptor: pointer to image descriptor, will be cache internally by bluetooth stack, can be freed
 *                  once this api return
 *
 * @param[in]       image_descriptor_len: the length of image descriptor
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *
 * @deprecated      Please use esp_avrc_ct_cover_art_get_image_by_handle() instead.
 */
esp_err_t esp_avrc_ct_cover_art_get_image(uint8_t *image_handle, uint8_t *image_descriptor, uint16_t image_descriptor_len)
__attribute__((deprecated("Please use esp_avrc_ct_cover_art_get_image_by_handle() instead")));

/**
 * @brief           Get image from the Cover Art server of the AVRCP target identified by connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       image_handle, image_descriptor, image_descriptor_len : see esp_avrc_ct_cover_art_get_image()
 *
 * @note            Only one GET operation can be outstanding on a Cover Art BIP session.
 *                  A GET requested while another GET is in progress is ignored and does not
 *                  generate an ESP_AVRC_CT_COVER_ART_DATA_EVT for the ignored request.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *                  - ESP_ERR_INVALID_ARG: invalid connection handle, image handle or image descriptor
 */
esp_err_t esp_avrc_ct_cover_art_get_image_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t *image_handle,
                                                    uint8_t *image_descriptor, uint16_t image_descriptor_len);

/**
 *
 * @brief           Start the process to get linked thumbnail from Cover Art server. This API can be used only when AVRC
 *                  Cover Art feature is enabled.
 *
 * @param[in]       image_handle: pointer to image handle with a length of ESP_AVRC_CA_IMAGE_HANDLE_LEN bytes, can be freed
 *                  after this function return
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *
 * @deprecated      Please use esp_avrc_ct_cover_art_get_linked_thumbnail_by_handle() instead.
 */
esp_err_t esp_avrc_ct_cover_art_get_linked_thumbnail(uint8_t *image_handle)
__attribute__((deprecated("Please use esp_avrc_ct_cover_art_get_linked_thumbnail_by_handle() instead")));

/**
 * @brief           Get linked thumbnail from the Cover Art server of the AVRCP target identified by
 *                  connection handle.
 *
 * @param[in]       conn_hdl : AVRCP connection handle, reported in ESP_AVRC_CT_CONNECTION_STATE_EVT
 * @param[in]       image_handle : see esp_avrc_ct_cover_art_get_linked_thumbnail()
 *
 * @note            Only one GET operation can be outstanding on a Cover Art BIP session.
 *                  A GET requested while another GET is in progress is ignored and does not
 *                  generate an ESP_AVRC_CT_COVER_ART_DATA_EVT for the ignored request.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not enabled or AVRC CT is not initialized
 *                  - ESP_ERR_NOT_SUPPORTED: if peer device does not support Cover Art function
 *                  - ESP_ERR_INVALID_ARG: invalid connection handle or image handle
 */
esp_err_t esp_avrc_ct_cover_art_get_linked_thumbnail_by_handle(esp_avrc_conn_hdl_t conn_hdl, uint8_t *image_handle);

/**
 * @brief       This function is used to get the status of AVRCP
 *
 * @param[out]  profile_status - AVRCP status
 *
 * @return
 *              - ESP_OK: success
 *              - other: failed
 */
esp_err_t esp_avrc_get_profile_status(esp_avrc_profile_status_t *profile_status);

#ifdef __cplusplus
}
#endif

#endif /* __ESP_AVRC_API_H__ */
