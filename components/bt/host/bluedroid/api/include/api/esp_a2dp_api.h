/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef __ESP_A2DP_API_H__
#define __ESP_A2DP_API_H__

#include "esp_err.h"
#include "esp_bt_defs.h"
#include "esp_a2dp_legacy_api.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum number of Stream Endpoint that supported
 */
#ifdef CONFIG_BT_A2DP_SEP_NUM_MAX
#define ESP_A2D_MAX_SEPS        CONFIG_BT_A2DP_SEP_NUM_MAX
#else
#define ESP_A2D_MAX_SEPS        1
#endif

typedef uint16_t esp_a2d_conn_hdl_t;            /*!< Connection handle, associate with specific device that connected */

#define ESP_A2D_INVALID_CONN_HDL    (0)         /*!< Invalid A2DP connection handle */

/* Media codec types supported by A2DP. */
#define ESP_A2D_MCT_SBC         (0)             /*!< SBC */
#define ESP_A2D_MCT_M12         (0x01)          /*!< MPEG-1, 2 Audio */
#define ESP_A2D_MCT_M24         (0x02)          /*!< MPEG-2, 4 AAC */
#define ESP_A2D_MCT_ATRAC       (0x04)          /*!< ATRAC family */
#define ESP_A2D_MCT_NON_A2DP    (0xff)          /*!< NON-A2DP */
typedef uint8_t esp_a2d_mct_t;                  /*!< Media codec type of A2DP */

/* Protocol service capabilities. This value is a mask. */
#define ESP_A2D_PSC_DELAY_RPT          (1<<0)  /*!< Delay Report */
typedef uint16_t esp_a2d_psc_t;                /*!< Protocol service capabilities type */

/* A2DP SBC sampling frequency bit mask in CIE */
#define ESP_A2D_SBC_CIE_SF_16K                  (0x8)       /*!< SBC sampling frequency 16kHz  */
#define ESP_A2D_SBC_CIE_SF_32K                  (0x4)       /*!< SBC sampling frequency 32kHz */
#define ESP_A2D_SBC_CIE_SF_44K                  (0x2)       /*!< SBC sampling frequency 44.1kHz  */
#define ESP_A2D_SBC_CIE_SF_48K                  (0x1)       /*!< SBC sampling frequency 48kHz */

/* A2DP SBC channel mode bit mask in CIE */
#define ESP_A2D_SBC_CIE_CH_MODE_MONO            (0x8)       /*!< SBC channel mode Mono */
#define ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL    (0x4)       /*!< SBC channel mode Dual Channel */
#define ESP_A2D_SBC_CIE_CH_MODE_STEREO          (0x2)       /*!< SBC channel mode Stereo */
#define ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO    (0x1)       /*!< SBC channel mode Joint Stereo */

/* A2DP SBC block length bit mask in CIE */
#define ESP_A2D_SBC_CIE_BLOCK_LEN_4             (0x8)       /*!< SBC block length 4 */
#define ESP_A2D_SBC_CIE_BLOCK_LEN_8             (0x4)       /*!< SBC block length 8 */
#define ESP_A2D_SBC_CIE_BLOCK_LEN_12            (0x2)       /*!< SBC block length 12 */
#define ESP_A2D_SBC_CIE_BLOCK_LEN_16            (0x1)       /*!< SBC block length 16 */

/* A2DP SBC number of subbands bit mask in CIE */
#define ESP_A2D_SBC_CIE_NUM_SUBBANDS_4          (0x2)       /*!< SBC number of subbands 4 */
#define ESP_A2D_SBC_CIE_NUM_SUBBANDS_8          (0x1)       /*!< SBC number of subbands 8 */

/* A2DP SBC allocation method bit mask in CIE */
#define ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR          (0x2)       /*!< SBC allocation method SNR */
/*!< @deprecated Renamed to ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR */
#define ESP_A2D_SBC_CIE_ALLOC_MTHD_SRN          _Pragma("GCC warning \"'ESP_A2D_SBC_CIE_ALLOC_MTHD_SRN' macro is deprecated, use 'ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR'\"") ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR
#define ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS     (0x1)       /*!< SBC allocation method Loudness */

/* A2DP M24 (MPEG-2, 4 AAC) DRC bit mask in CIE */
#define ESP_A2D_M24_CIE_DRC_SUPPORT             (0x1)       /*!< M24 MPEG-D DRC supported */
#define ESP_A2D_M24_CIE_DRC_NS                  (0x0)       /*!< M24 MPEG-D DRC not supported */

/* A2DP M24 object type bit mask in CIE */
#define ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC       (0x40)      /*!< M24 MPEG-2 AAC LC */
#define ESP_A2D_M24_CIE_OBJ_TYPE_4_AAC_LC       (0x20)      /*!< M24 MPEG-4 AAC LC */
#define ESP_A2D_M24_CIE_OBJ_TYPE_4_AAC_LTP      (0x10)      /*!< M24 MPEG-4 AAC LTP */
#define ESP_A2D_M24_CIE_OBJ_TYPE_4_AAC_SCALABLE (0x08)      /*!< M24 MPEG-4 AAC Scalable */
#define ESP_A2D_M24_CIE_OBJ_TYPE_4_HE_AAC       (0x04)      /*!< M24 MPEG-4 HE-AAC */
#define ESP_A2D_M24_CIE_OBJ_TYPE_4_HE_AAC_V2    (0x02)      /*!< M24 MPEG-4 HE-AAC v2 */
#define ESP_A2D_M24_CIE_OBJ_TYPE_4_AAC_ELD_V2   (0x01)      /*!< M24 MPEG-4 AAC-ELD v2 */

/* A2DP M24 sampling frequency part 1 bit mask in CIE */
#define ESP_A2D_M24_CIE_SF1_8K                  (0x80)      /*!< M24 sampling frequency 8 kHz */
#define ESP_A2D_M24_CIE_SF1_11K                 (0x40)      /*!< M24 sampling frequency 11.025 kHz */
#define ESP_A2D_M24_CIE_SF1_12K                 (0x20)      /*!< M24 sampling frequency 12 kHz */
#define ESP_A2D_M24_CIE_SF1_16K                 (0x10)      /*!< M24 sampling frequency 16 kHz */
#define ESP_A2D_M24_CIE_SF1_22K                 (0x08)      /*!< M24 sampling frequency 22.05 kHz */
#define ESP_A2D_M24_CIE_SF1_24K                 (0x04)      /*!< M24 sampling frequency 24 kHz */
#define ESP_A2D_M24_CIE_SF1_32K                 (0x02)      /*!< M24 sampling frequency 32 kHz */
#define ESP_A2D_M24_CIE_SF1_44K                 (0x01)      /*!< M24 sampling frequency 44.1 kHz */

/* A2DP M24 sampling frequency part 2 bit mask in CIE */
#define ESP_A2D_M24_CIE_SF2_48K                 (0x08)      /*!< M24 sampling frequency 48 kHz */
#define ESP_A2D_M24_CIE_SF2_64K                 (0x04)      /*!< M24 sampling frequency 64 kHz */
#define ESP_A2D_M24_CIE_SF2_88K                 (0x02)      /*!< M24 sampling frequency 88.2 kHz */
#define ESP_A2D_M24_CIE_SF2_96K                 (0x01)      /*!< M24 sampling frequency 96 kHz */

/* A2DP M24 channels bit mask in CIE */
#define ESP_A2D_M24_CIE_CH_1                    (0x08)      /*!< M24 1 channel */
#define ESP_A2D_M24_CIE_CH_2                    (0x04)      /*!< M24 2 channels */
#define ESP_A2D_M24_CIE_CH_6                    (0x02)      /*!< M24 6 channels */
#define ESP_A2D_M24_CIE_CH_8                    (0x01)      /*!< M24 8 channels */

/* A2DP M24 VBR bit mask in CIE */
#define ESP_A2D_M24_CIE_VBR_SUPPORT             (0x1)       /*!< M24 VBR supported */
#define ESP_A2D_M24_CIE_VBR_NS                  (0x0)       /*!< M24 VBR not supported */

/* A2DP M24 bit rate bit mask in CIE */
#define ESP_A2D_M24_CIE_BR1_MSK                 (0x7F)      /*!< M24 bit rate part 1 mask */
#define ESP_A2D_M24_CIE_BR2_MSK                 (0xFF)      /*!< M24 bit rate part 2 mask */
#define ESP_A2D_M24_CIE_BR3_MSK                 (0xFF)      /*!< M24 bit rate part 3 mask */

/**
 * @brief A2DP SBC media codec capabilities information struct
 */
typedef struct {
    uint8_t ch_mode         : 4;        /*!< Channel mode */
    uint8_t samp_freq       : 4;        /*!< Sampling frequency */
    uint8_t alloc_mthd      : 2;        /*!< Allocation method */
    uint8_t num_subbands    : 2;        /*!< Number of subbands */
    uint8_t block_len       : 4;        /*!< Block length */
    uint8_t min_bitpool;                /*!< Minimum bitpool */
    uint8_t max_bitpool;                /*!< Maximum bitpool */
} __attribute__((packed)) esp_a2d_cie_sbc_t;

/**
 * @brief A2DP MPEG-1, 2 media codec capabilities information struct (Not supported yet)
 */
typedef struct {
    uint8_t     ch_mode         : 4;        /*!< Channel mode */
    uint8_t     crc             : 1;        /*!< CRC protection */
    uint8_t     layer           : 3;        /*!< Layers of MPEG-1,2 Audio */
    uint8_t     samp_freq       : 6;        /*!< Sampling frequency */
    uint8_t     mpf             : 1;        /*!< Media payload format */
    uint8_t     rfu             : 1;        /*!< Reserved */
    uint8_t     bri1            : 7;        /*!< Bit rate index part 1 */
    uint8_t     vbr             : 1;        /*!< Support of VBR */
    uint8_t     bri2;                       /*!< Bit rate index part 2 */
} __attribute__((packed)) esp_a2d_cie_m12_t;

/**
 * @brief A2DP MPEG-2, 4 media codec capabilities information struct
 */
typedef struct {
    uint8_t     drc             : 1;        /*!< Support of MPEG-D DRC */
    uint8_t     obj_type        : 7;        /*!< Object type */
    uint8_t     samp_freq1      : 8;        /*!< Sampling frequency part 1 */
    uint8_t     ch              : 4;        /*!< Channels */
    uint8_t     samp_freq2      : 4;        /*!< Sampling frequency part 2 */
    uint8_t     br1             : 7;        /*!< Bit rate part 1 */
    uint8_t     vbr             : 1;        /*!< Support of VBR */
    uint8_t     br2;                        /*!< Bit rate part 2 */
    uint8_t     br3;                        /*!< Bit rate part 3 */
} __attribute__((packed)) esp_a2d_cie_m24_t;

/**
 * @brief A2DP ATRAC media codec capabilities information struct (Not supported yet)
 */
typedef struct {
    uint8_t     rfu1            : 2;        /*!< Reserved */
    uint8_t     ch_mode         : 3;        /*!< Channel mode */
    uint8_t     version         : 3;        /*!< Version */
    uint8_t     bri1            : 3;        /*!< Bit rate index part 1 */
    uint8_t     vbr             : 1;        /*!< Support of VBR */
    uint8_t     samp_freq       : 2;        /*!< Sampling frequency */
    uint8_t     rfu2            : 2;        /*!< Reserved */
    uint8_t     bri2;                       /*!< Bit rate index part 2 */
    uint8_t     bri3;                       /*!< Bit rate index part 3 */
    uint16_t    max_sul;                    /*!< Maximum SUL */
    uint8_t     rfu3;                       /*!< Reserved */
} __attribute__((packed)) esp_a2d_cie_atrac_t;

#ifdef CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED
#define ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX  CONFIG_BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX /*!< max codec-specific value octets of a vendor codec */

/**
 * @brief A2DP vendor-specific (NON-A2DP) media codec information.
 *        Requires CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED. The stack matches vendor_id and
 *        codec_id; esp_a2d_vendor_codec_ops_t interprets the value octets. The IDs are
 *        octets in the order of the codec information element: least significant first.
 */
typedef struct {
    uint8_t     vendor_id[4];               /*!< vendor ID assigned by the Bluetooth SIG, LSB first */
    uint8_t     codec_id[2];                /*!< vendor-defined codec ID, LSB first */
    uint8_t     value_len;                  /*!< number of valid octets in value */
    uint8_t     value[ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX]; /*!< codec-specific value octets */
} __attribute__((packed)) esp_a2d_cie_vendor_t;
#endif

/**
 * @brief A2DP media codec capabilities union
 */
typedef struct {
    esp_a2d_mct_t type;                        /*!< A2DP media codec type */
#define ESP_A2D_CIE_LEN_SBC          (4)       /*!< SBC cie length */
#define ESP_A2D_CIE_LEN_M12          (4)       /*!< MPEG-1,2 cie length */
#define ESP_A2D_CIE_LEN_M24          (6)       /*!< MPEG-2,4 AAC cie length */
#define ESP_A2D_CIE_LEN_ATRAC        (7)       /*!< ATRAC family cie length */
#ifdef CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED
#define ESP_A2D_CIE_LEN_VENDOR(n)    (6 + (n)) /*!< vendor cie length with n value octets */
#endif
    union {
        esp_a2d_cie_sbc_t   sbc_info;          /*!< SBC codec capabilities */
        esp_a2d_cie_m12_t   m12_info;          /*!< MPEG-1,2 audio codec capabilities */
        esp_a2d_cie_m24_t   m24_info;          /*!< MPEG-2, 4 AAC audio codec capabilities */
        esp_a2d_cie_atrac_t atrac_info;        /*!< ATRAC family codec capabilities */
#ifdef CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED
        esp_a2d_cie_vendor_t vendor_info;      /*!< vendor-specific codec capabilities */
#endif
    } cie;                                     /*!< A2DP codec information element */
} __attribute__((packed)) esp_a2d_mcc_t;

/**
 * @brief A2DP SEP media codec capabilities
 */
typedef struct {
    uint8_t       seid;         /*!< stream endpoint id */
    esp_a2d_mcc_t mcc;          /*!< media codec capabilities */
} esp_a2d_sep_mcc_t;

/**
 * @brief Bluetooth A2DP connection states
 */
typedef enum {
    ESP_A2D_CONNECTION_STATE_DISCONNECTED = 0, /*!< connection released  */
    ESP_A2D_CONNECTION_STATE_CONNECTING,       /*!< connecting remote device */
    ESP_A2D_CONNECTION_STATE_CONNECTED,        /*!< connection established */
    ESP_A2D_CONNECTION_STATE_DISCONNECTING     /*!< disconnecting remote device */
} esp_a2d_connection_state_t;

/**
 * @brief Bluetooth A2DP disconnection reason
 */
typedef enum {
    ESP_A2D_DISC_RSN_NORMAL = 0,               /*!< Finished disconnection that is initiated by local or remote device */
    ESP_A2D_DISC_RSN_ABNORMAL                  /*!< Abnormal disconnection caused by signal loss */
} esp_a2d_disc_rsn_t;

/**
 * @brief Bluetooth A2DP datapath states
 */
typedef enum {
    ESP_A2D_AUDIO_STATE_SUSPEND = 0,           /*!< audio stream datapath suspended by remote device */
    ESP_A2D_AUDIO_STATE_STARTED,               /*!< audio stream datapath started */
} esp_a2d_audio_state_t;

/**
 * @brief A2DP media control command acknowledgement code
 */
typedef enum {
    ESP_A2D_MEDIA_CTRL_ACK_SUCCESS = 0,        /*!< media control command is acknowledged with success */
    ESP_A2D_MEDIA_CTRL_ACK_FAILURE,            /*!< media control command is acknowledged with failure */
    ESP_A2D_MEDIA_CTRL_ACK_BUSY,               /*!< media control command is rejected, as previous command is not yet acknowledged */
} esp_a2d_media_ctrl_ack_t;

/**
 * @brief A2DP media control commands
 */
typedef enum {
    ESP_A2D_MEDIA_CTRL_NONE = 0,               /*!< Not for application use, use inside stack only. */
    ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY,          /*!< check whether AVDTP is connected, only used in A2DP source */
    ESP_A2D_MEDIA_CTRL_START,                  /*!< command to set up media transmission channel */
    ESP_A2D_MEDIA_CTRL_SUSPEND,                /*!< command to suspend media transmission  */
} esp_a2d_media_ctrl_t;

/**
 * @brief Bluetooth A2DP Initiation states
 */
typedef enum {
    ESP_A2D_DEINIT_SUCCESS = 0,                /*!< A2DP profile deinit successful event */
    ESP_A2D_INIT_SUCCESS                       /*!< A2DP profile init successful event */
} esp_a2d_init_state_t;

/**
 * @brief Bluetooth A2DP SEP register states
 */
typedef enum {
    ESP_A2D_SEP_REG_SUCCESS = 0,               /*!< A2DP stream endpoint register success */
    ESP_A2D_SEP_REG_FAIL,                      /*!< A2DP stream endpoint register generic fail */
    ESP_A2D_SEP_REG_UNSUPPORTED,               /*!< A2DP stream endpoint register fail, unsupported codec type or param */
    ESP_A2D_SEP_REG_INVALID_STATE,             /*!< A2DP stream endpoint register fail, invalid state */
    ESP_A2D_SEP_REG_SBC_REQUIRED,              /*!< A2DP stream endpoint register fail, at least one SBC SEP must remain */
} esp_a2d_sep_reg_state_t;

/**
 * @brief Bluetooth A2DP set delay report value states
 */
typedef enum {
    ESP_A2D_SET_SUCCESS = 0,                /*!< A2DP profile set delay report value successful */
    ESP_A2D_SET_INVALID_PARAMS              /*!< A2DP profile set delay report value is invalid parameter */
} esp_a2d_set_delay_value_state_t;

/**
 * @brief A2DP profile status parameters
 */
typedef struct {
    bool a2d_snk_inited;                   /*!< A2DP sink initialization */
    bool a2d_src_inited;                   /*!< A2DP source initialization */
    uint8_t conn_num;                      /*!< Number of connections */
} esp_a2d_profile_status_t;

/**
 * @brief A2DP callback events
 */
typedef enum {
    ESP_A2D_CONNECTION_STATE_EVT = 0,          /*!< connection state changed event */
    ESP_A2D_AUDIO_STATE_EVT,                   /*!< audio stream transmission state changed event */
    ESP_A2D_AUDIO_CFG_EVT,                     /*!< audio codec is configured */
    ESP_A2D_MEDIA_CTRL_ACK_EVT,                /*!< acknowledge event in response to media control commands */
    ESP_A2D_PROF_STATE_EVT,                    /*!< indicate a2dp init&deinit complete */
    ESP_A2D_SEP_REG_STATE_EVT,                 /*!< indicate a2dp stream endpoint register status */
    ESP_A2D_SNK_PSC_CFG_EVT,                   /*!< protocol service capabilities configured, only used for A2DP SINK */
    ESP_A2D_SNK_SET_DELAY_VALUE_EVT,           /*!< indicate a2dp sink set delay report value complete, only used for A2DP SINK */
    ESP_A2D_SNK_GET_DELAY_VALUE_EVT,           /*!< indicate a2dp sink get delay report value complete, only used for A2DP SINK */
    ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT,        /*!< report delay value, only used for A2DP SRC */
    ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT,         /*!< report currently selected sink codec capabilities, only used for A2DP SRC */
    ESP_A2D_SRC_SET_PREF_MCC_EVT,              /*!< indicate a2dp source set preferred media codec configuration status, only used for A2DP SRC */
    ESP_A2D_REPORT_SNK_ALL_CODEC_CAPS_EVT,     /*!< report all supported sink codec capabilities, only used for A2DP SRC */
    ESP_A2D_SNK_ACTIVE_DEVICE_EVT,             /*!< rendered device changed while more than one source is connected,
                                                    or the result of get/set active device, only used for A2DP SINK */
    ESP_A2D_AUDIO_STATS_EVT,                   /*!< audio packet counters are ready. Reported only when CONFIG_BT_A2DP_AUDIO_STATS is enabled */
} esp_a2d_cb_event_t;

/**
 * @brief A2DP audio buffer
 */
typedef struct {
    uint16_t    buff_size;                      /*!< audio buff size */
    uint16_t    number_frame;                   /*!< number of encoded frame in this buff */
    uint32_t    timestamp;                      /*!< timestamp of the first frame */
    uint16_t    data_len;                       /*!< audio data len */
    uint8_t    *data;                           /*!< pointer to audio data start */
} esp_a2d_audio_buff_t;                         /*!< struct to store audio data */

#ifdef CONFIG_BT_A2DP_AUDIO_STATS
/**
 * @brief A2DP audio packet counters for one stream.
 *
 * Cleared when the audio state becomes ESP_A2D_AUDIO_STATE_STARTED.
 * esp_a2d_get_audio_stats() does not clear them. The counters are reported
 * in ESP_A2D_AUDIO_STATS_EVT. After streaming stops, they stay readable
 * until the next STARTED. The packet fields are counts. The application
 * times the playback when it needs a duration.
 *
 * handled_pkts counts packets the host stack has handled.
 *
 * Source: packets placed on the TX queue. This includes packets later
 * dropped, packets not yet taken by BTU, and packets discarded by a suspend
 * or stop flush. lost_pkts is included in handled_pkts, so the loss rate is
 * lost_pkts / handled_pkts.
 *
 * Sink: media packets received at BTC. Sequence gaps are only in lost_pkts,
 * so the loss rate is lost_pkts / (handled_pkts + lost_pkts).
 */
typedef struct {
    esp_a2d_conn_hdl_t conn_hdl;  /*!< Connection handle of this stream. */
    uint32_t handled_pkts;        /*!< Packets handled by the host stack (source: queued for TX, sink: received at BTC). See the note above. */
    uint32_t lost_pkts;           /*!< Source: packets dropped from the TX queue. Sink: packets missing from the sequence. */
    uint32_t lost_pkts_burst_max; /*!< Largest number of packets lost in a single event. */
    uint32_t glitch_count;        /*!< Number of glitches. One internal source queue drop or one sink forward sequence gap counts as one. */
} esp_a2d_audio_stats_t;
#endif /* CONFIG_BT_A2DP_AUDIO_STATS */

/**
 * @brief A2DP state callback parameters
 */
typedef union {
    /**
     * @brief  ESP_A2D_CONNECTION_STATE_EVT
     */
    struct a2d_conn_stat_param {
        esp_a2d_connection_state_t state;      /*!< one of values from esp_a2d_connection_state_t */
        esp_bd_addr_t remote_bda;              /*!< remote bluetooth device address */
        esp_a2d_conn_hdl_t conn_hdl;           /*!< connection handle */
        uint16_t audio_mtu;                    /*!< MTU of audio connection */
        esp_a2d_disc_rsn_t disc_rsn;           /*!< reason of disconnection for "DISCONNECTED" */
    } conn_stat;                               /*!< A2DP connection status */

    /**
     * @brief ESP_A2D_AUDIO_STATE_EVT
     */
    struct a2d_audio_stat_param {
        esp_a2d_audio_state_t state;           /*!< one of the values from esp_a2d_audio_state_t */
        esp_bd_addr_t remote_bda;              /*!< remote bluetooth device address*/
        esp_a2d_conn_hdl_t conn_hdl;           /*!< connection handle */
    } audio_stat;                              /*!< audio stream playing state */

    /**
     * @brief ESP_A2D_AUDIO_CFG_EVT
     */
    struct a2d_audio_cfg_param {
        esp_bd_addr_t remote_bda;              /*!< remote bluetooth device address */
        esp_a2d_conn_hdl_t conn_hdl;           /*!< connection handle */
        esp_a2d_mcc_t mcc;                     /*!< A2DP media codec capability information */
    } audio_cfg;                               /*!< media codec configuration information */

    /**
     * @brief ESP_A2D_MEDIA_CTRL_ACK_EVT
     */
    struct media_ctrl_stat_param {
        esp_a2d_media_ctrl_t cmd;              /*!< media control commands to acknowledge */
        esp_a2d_media_ctrl_ack_t status;       /*!< acknowledgement to media control commands */
        esp_a2d_conn_hdl_t conn_hdl;           /*!< connection handle */
    } media_ctrl_stat;                         /*!< status in acknowledgement to media control commands */

    /**
     * @brief ESP_A2D_PROF_STATE_EVT
     */
    struct a2d_prof_stat_param {
        esp_a2d_init_state_t init_state;       /*!< a2dp profile state param */
    } a2d_prof_stat;                           /*!< status to indicate a2d prof init or deinit */

    /**
     * @brief ESP_A2D_SEP_REG_STATE_EVT
     */
    struct a2d_sep_reg_stat_param {
        uint8_t seid;                          /*!< the stream endpoint to register */
        esp_a2d_sep_reg_state_t reg_state;     /*!< stream endpoint register state */
    } a2d_sep_reg_stat;                        /*!< status to indicate a2d sep register success or not */

    /**
     * @brief ESP_A2D_SNK_PSC_CFG_EVT
     */
    struct a2d_psc_cfg_param {
        esp_a2d_psc_t psc_mask;                /*!< protocol service capabilities configured */
    } a2d_psc_cfg_stat;                        /*!< status to indicate protocol service capabilities configured */

    /**
     * @brief ESP_A2D_SNK_SET_DELAY_VALUE_EVT
     */
    struct a2d_set_stat_param {
        esp_a2d_set_delay_value_state_t set_state;       /*!< a2dp profile state param */
        uint16_t delay_value;                            /*!< delay report value */
    } a2d_set_delay_value_stat;                          /*!< A2DP sink set delay report value status */

    /**
     * @brief ESP_A2D_SNK_GET_DELAY_VALUE_EVT
     */
    struct a2d_get_stat_param {
        uint16_t delay_value;                  /*!< delay report value */
    } a2d_get_delay_value_stat;                /*!< A2DP sink get delay report value status */

    /**
     * @brief ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT
     */
    struct a2d_report_delay_stat_param {
        uint16_t delay_value;                  /*!< delay report value */
    } a2d_report_delay_value_stat;             /*!< A2DP source received sink report value status */

    /**
     * @brief ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT
     */
    struct a2d_report_snk_codec_caps_param {
        esp_a2d_conn_hdl_t conn_hdl;           /*!< connection handle */
        esp_a2d_mcc_t mcc;                     /*!< A2DP sink media codec capability information */
    } a2d_report_snk_codec_caps_stat;          /*!< A2DP source received sink codec capabilities */

    /**
     * @brief ESP_A2D_SRC_SET_PREF_MCC_EVT
     */
    struct a2d_set_pref_mcc_param {
        esp_bt_status_t set_status;                /*!< set status.
                                                        @note Possible values: ESP_BT_STATUS_SUCCESS, ESP_BT_STATUS_FAIL,
                                                              ESP_BT_STATUS_NOT_READY, ESP_BT_STATUS_BUSY, ESP_BT_STATUS_UNSUPPORTED. */
        esp_a2d_conn_hdl_t conn_hdl;               /*!< connection handle */
    } a2d_set_pref_mcc_stat;                       /*!< A2DP source set preferred media codec configuration */

    /**
     * @brief ESP_A2D_REPORT_SNK_ALL_CODEC_CAPS_EVT
     */
    struct a2d_report_snk_all_codec_caps_param {
        esp_a2d_conn_hdl_t conn_hdl;            /*!< connection handle */
        esp_a2d_sep_mcc_t *sep_mcc;             /*!< A2DP sink SEP information
                                                     @note The memory will be released after the callback function ends */
        uint8_t sep_num;                        /*!< number of A2DP sink SEP information */
    } a2d_report_snk_all_codec_caps_stat;       /*!< A2DP source received all sink codec capabilities */

    /**
     * @brief ESP_A2D_SNK_ACTIVE_DEVICE_EVT
     *
     * Reported when the rendered device changes and at least two sources are
     * connected, and as the result of esp_a2d_sink_get_active_device() or
     * esp_a2d_sink_set_active_device(). A single connection does not emit this
     * event on stream start or stop. A get that finds no selection reports
     * active = false and status = ESP_BT_STATUS_SUCCESS.
     */
    struct a2d_snk_active_device_param {
        bool active;                            /*!< false when no connected device is selected,
                                                     in which case remote_bda and conn_hdl are meaningless.
                                                     Ignored when status is not ESP_BT_STATUS_SUCCESS */
        esp_bd_addr_t remote_bda;               /*!< selected device when the connection handle is known */
        esp_a2d_conn_hdl_t conn_hdl;            /*!< connection handle of the selected device, or of a failed
                                                     esp_a2d_sink_set_active_device() request */
        esp_bt_status_t status;                 /*!< ESP_BT_STATUS_SUCCESS, or the reason set-active failed.
                                                     A non-success status is only an acknowledgement of
                                                     esp_a2d_sink_set_active_device() and does not change
                                                     the current selection */
    } a2d_snk_active_device;                    /*!< A2DP sink active device information */

#ifdef CONFIG_BT_A2DP_AUDIO_STATS
    /**
     * @brief ESP_A2D_AUDIO_STATS_EVT
     */
    struct a2d_audio_stats_param {
        esp_err_t status;                      /*!< ESP_OK, ESP_ERR_INVALID_ARG when conn_hdl has no counters,
                                                    or ESP_ERR_NOT_SUPPORTED for an external-codec source */
        esp_a2d_audio_stats_t stats;           /*!< packet counters. Valid when status is ESP_OK */
    } audio_stats;                             /*!< A2DP audio packet counters */
#endif

} esp_a2d_cb_param_t;

/**
 * @brief           A2DP profile callback function type
 *
 * @param[in]       event : Event type
 *
 * @param[in]       param : Pointer to callback parameter
 */
typedef void (* esp_a2d_cb_t)(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param);

/**
 * @brief           A2DP sink data callback function
 *
 * @param[in]       conn_hdl: connection handle
 *
 * @param[in]       audio_buf: pointer to the data received from A2DP source device, should be freed by
 *                  calling esp_a2d_audio_buff_free
 */
typedef void (* esp_a2d_sink_audio_data_cb_t)(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_audio_buff_t *audio_buf);

/**
 * @brief           Vendor codec operations for A2DP source stream endpoints of type ESP_A2D_MCT_NON_A2DP
 *                  (CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED). The stack only knows the vendor ID and codec ID of a
 *                  vendor codec, so the application interprets the value octets. Every callback is optional and
 *                  runs in a Bluetooth stack task, which may hold the stack's lock: return quickly, and don't
 *                  call Bluetooth APIs or wait for a lock from it. The stack may call select_cfg and cfg_in_caps
 *                  more than once for the same endpoints, also only to test them: give the same answer each
 *                  time and keep no state.
 *                  Where a callback is NULL, every value octet is a bit mask, as in most SBC-style codec
 *                  information elements: a configuration fits a capability if it has as many value octets and
 *                  sets no bit the capability lacks, and the configuration used is the registered capability
 *                  (which must then be single-valued) or the one set with esp_a2d_source_set_pref_mcc().
 */
typedef struct {
    /**
     * @brief Choose the configuration for a peer sink endpoint with the same vendor ID and codec ID as a local
     *        endpoint.
     *
     * @param[in]     local_caps: capability of the local endpoint (as registered)
     * @param[in]     peer_caps: capability of the peer sink endpoint
     * @param[in,out] cfg: in: the configuration the stack would use (the preferred configuration or local_caps);
     *                out: the configuration to use, single-valued and within both capabilities
     *
     * @return        true to use this peer endpoint with cfg, false if the two don't share a configuration
     */
    bool (*select_cfg)(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *peer_caps, esp_a2d_mcc_t *cfg);

    /**
     * @brief Check a configuration against a local capability: one the peer sets on a local endpoint, or one
     *        passed to esp_a2d_source_set_pref_mcc().
     *
     * @param[in]     local_caps: capability of the local endpoint (as registered)
     * @param[in]     cfg: configuration with the same vendor ID and codec ID
     *
     * @return        true if cfg fits local_caps
     */
    bool (*cfg_in_caps)(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *cfg);

    /**
     * @brief Whether media packets of a configuration go without the RTP media header. When NULL,
     *        or when it returns false, every packet starts with the 12-octet RTP header. While SCMS-T
     *        content protection is active, packets keep the RTP header.
     *
     * @param[in]     cfg: the configuration of the stream
     *
     * @return        true to send the application's payload without an RTP header
     */
    bool (*no_rtp_hdr)(const esp_a2d_mcc_t *cfg);
} esp_a2d_vendor_codec_ops_t;

/**
 * @brief           Allocate an audio buffer to store and send audio data. It can be used by both sink and source.
 *
 * @param[in]       size: buffer size to allocate
 *
 * @return          allocated audio buffer, if Bluedroid is not enabled, no memory, or size is
 *                  zero, will return NULL. With CONFIG_BT_A2DP_USE_EXTERNAL_CODEC, an A2DP source
 *                  also gets NULL while no stream is configured (before ESP_A2D_AUDIO_CFG_EVT).
 *
 */
esp_a2d_audio_buff_t *esp_a2d_audio_buff_alloc(uint16_t size);

/**
 * @brief           Free an audio buffer allocated by esp_a2d_audio_buff_alloc.
 *
 * @param[in]       audio_buf: audio buffer to free
 *
 */
void esp_a2d_audio_buff_free(esp_a2d_audio_buff_t *audio_buf);

/**
 * @brief           Register application callback function to A2DP module. This function should be called
 *                  only after esp_bluedroid_enable() completes successfully, used by both A2DP source
 *                  and sink.
 *
 * @param[in]       callback: A2DP event callback function
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: if callback is a NULL function pointer
 *
 */
esp_err_t esp_a2d_register_callback(esp_a2d_cb_t callback);

/**
 * @brief           Register A2DP sink audio data output function, the output format is undecoded audio data
 *                  frame in esp_a2d_audio_buff_t, user shall call esp_a2d_audio_buff_free to free the buff
 *                  when the data is consumed. It is necessary to set BT_A2DP_USE_EXTERNAL_CODEC to y.
 *
 * @note            Returns ESP_ERR_NOT_SUPPORTED when the internal codec is used, because the stack then
 *                  does not deliver encoded frames.
 *
 * @param[in]       callback: A2DP sink audio data callback function
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_NOT_SUPPORTED: if the external codec is not enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_register_audio_data_callback(esp_a2d_sink_audio_data_cb_t callback);

/**
 *
 * @brief           Initialize the bluetooth A2DP sink module. This function should be called
 *                  after esp_bluedroid_enable() completes successfully, and ESP_A2D_PROF_STATE_EVT
 *                  with ESP_A2D_INIT_SUCCESS will be reported to the APP layer. Note: A2DP can work independently.
 *                  If you want to use AVRC together, you should initiate AVRC first. This
 *                  function should be called after esp_bluedroid_enable() completes successfully.
 *
 * @return
 *                  - ESP_OK: if the initialization request is sent successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_init(void);

/**
 * @brief           Register an A2DP sink Stream Endpoint (SEP) with specific codec capability, shall register
 *                  SEP after a2dp sink initializing and before a2dp connection establishing. Register the same
 *                  SEP index repeatedly will overwrite the old one.
 *                  It is necessary to set BT_A2DP_USE_EXTERNAL_CODEC to y.
 *
 * @note            After A2DP sink init, every SEID is pre-registered with the mandatory default SBC SEP.
 *                  Calling this API overwrites that SEID. A2DP requires at least one SBC SEP; registering a
 *                  non-SBC codec that would overwrite the last SBC SEP fails with ESP_A2D_SEP_REG_SBC_REQUIRED.
 *                  Therefore using AAC (or other non-SBC codecs) requires ESP_A2D_MAX_SEPS >= 2.
 *                  The SEID determines the priority of negotiating the configuration with the peer for initiator.
 *                  The lower the SEID, the higher the priority of the codec capability.
 *
 * @param[in]       seid: local SEP identifier, start from 0, less than ESP_A2D_MAX_SEPS
 *
 * @param[in]       mcc: codec capability, currently supports SBC and AAC
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: invalid parameter
 *                  - ESP_ERR_NOT_SUPPORTED: if the external codec is not enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_register_stream_endpoint(uint8_t seid, const esp_a2d_mcc_t *mcc);

/**
 *
 * @brief           De-initialize for A2DP sink module. This function
 *                  should be called only after esp_bluedroid_enable() completes successfully,
 *                  and ESP_A2D_PROF_STATE_EVT with ESP_A2D_DEINIT_SUCCESS will be reported to the APP layer.
 *
 * @note            If an A2DP connection exists when this function is called, reporting of
 *                  ESP_A2D_CONNECTION_STATE_EVT with ESP_A2D_CONNECTION_STATE_DISCONNECTED is not
 *                  guaranteed. When this function returns ESP_OK, ESP_A2D_PROF_STATE_EVT with
 *                  ESP_A2D_DEINIT_SUCCESS is reported.
 *                  After that deinitialization event is reported, the protocol stack resources are released,
 *                  and the disconnection event will not be reported afterwards.
 *
 * @return
 *                  - ESP_OK: if the deinitialization request is sent successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_deinit(void);

/**
 *
 * @brief           Connect to remote bluetooth A2DP source device. This API must be called after
 *                  esp_a2d_sink_init() and before esp_a2d_sink_deinit().
 *
 * @note            Multiple connect requests can be outstanding simultaneously, up to the maximum
 *                  number of connections supported by the sink (CONFIG_BT_A2DP_SINK_MAX_CONN).
 *                  Submit additional connect requests only when previous requests have completed.
 *
 * @param[in]       remote_bda: remote bluetooth device address
 *
 * @return
 *                  - ESP_OK: connect request is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: if remote_bda is a NULL pointer
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_connect(esp_bd_addr_t remote_bda);

/**
 *
 * @brief           Disconnect from the remote A2DP source device. This API must be called after
 *                  esp_a2d_sink_init() and before esp_a2d_sink_deinit().
 *
 * @param[in]       remote_bda: remote bluetooth device address
 *
 * @return
 *                  - ESP_OK: disconnect request is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: if remote_bda is a NULL pointer
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_a2d_sink_disconnect_by_handle() instead.
 */
esp_err_t esp_a2d_sink_disconnect(esp_bd_addr_t remote_bda)
__attribute__((deprecated("Please use esp_a2d_sink_disconnect_by_handle() instead")));

/**
 *
 * @brief           Disconnect from the remote A2DP source device identified by connection handle.
 *                  This API must be called after esp_a2d_sink_init() and before esp_a2d_sink_deinit().
 *
 * @param[in]       conn_hdl: connection handle, reported in ESP_A2D_CONNECTION_STATE_EVT
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected A2DP peer, this function still returns ESP_OK and the
 *                  request is then ignored. No further event is reported.
 *
 * @return
 *                  - ESP_OK: disconnect request is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: @p conn_hdl is ESP_A2D_INVALID_CONN_HDL
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_disconnect_by_handle(esp_a2d_conn_hdl_t conn_hdl);

/**
 *
 * @brief           Set delay reporting value. The delay value of sink is caused by buffering (including
 *                  protocol stack and application layer), decoding and rendering. The default delay
 *                  value is 120ms, if the set value is less than 120ms, the setting will fail. This API
 *                  must be called after esp_a2d_sink_init() and before esp_a2d_sink_deinit().
 *
 * @param[in]       delay_value: reporting value is in 1/10 millisecond
 *
 * @return
 *                  - ESP_OK: delay value is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_set_delay_value(uint16_t delay_value);

/**
 *
 * @brief           Get delay reporting value. This API must be called after
 *                  esp_a2d_sink_init() and before esp_a2d_sink_deinit().
 *
 * @return
 *                  - ESP_OK: if the request is sent successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_get_delay_value(void);

/**
 *
 * @brief           Get the device selected for rendering. When several source devices
 *                  are connected, only one of them is rendered at a time, media packets of the others
 *                  are discarded. The selected device may still be idle (connected, not streaming)
 *                  after esp_a2d_sink_set_active_device(). The result is reported asynchronously in
 *                  ESP_A2D_SNK_ACTIVE_DEVICE_EVT (param->a2d_snk_active_device). This API must be
 *                  called after esp_a2d_sink_init() and before esp_a2d_sink_deinit().
 *
 * @return
 *                  - ESP_OK: if the request is sent successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_get_active_device(void);

/**
 *
 * @brief           Choose which connected device gets rendered. The device only has to be
 *                  connected; it does not have to be streaming. Any previously rendered stream is
 *                  suspended. If the target is idle, AVRCP Play is sent so it can start.
 *                  ESP_A2D_SNK_ACTIVE_DEVICE_EVT is reported on both success and failure:
 *                  check param->a2d_snk_active_device.status. This API must be called
 *                  after esp_a2d_sink_init() and before esp_a2d_sink_deinit().
 *
 * @param[in]       conn_hdl: connection handle of the device to render, reported in
 *                  ESP_A2D_CONNECTION_STATE_EVT
 *
 * @note            With more than one source connected, this API uses AVRCP Controller
 *                  passthrough commands (Pause on the previously rendered device, Play on an
 *                  idle target) so the phones stop and start their players. Initialize AVRCP
 *                  with esp_avrc_ct_init() before esp_a2d_sink_init(). If AVRCP is not initialized,
 *                  those commands are silently skipped and only a local A2DP Suspend is sent;
 *                  the previously streaming phone may look like it is still playing.
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected peer, this function still returns ESP_OK. Failure is
 *                  reported in ESP_A2D_SNK_ACTIVE_DEVICE_EVT.
 *
 * @note            When a stack Play/Pause pair for the target, or for the device
 *                  that would be suspended, is still outstanding, the event status
 *                  is ESP_BT_STATUS_BUSY and the current selection is unchanged.
 *                  Retry the call after that pair completes, about one second.
 *
 * @return
 *                  - ESP_OK: if the request is sent successfully
 *                  - ESP_ERR_INVALID_ARG: @p conn_hdl is ESP_A2D_INVALID_CONN_HDL
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_sink_set_active_device(esp_a2d_conn_hdl_t conn_hdl);

/**
 *
 * @brief           Media control commands. This API can be used for both A2DP sink and source
 *                  and must be called after esp_a2d_sink_init() or esp_a2d_source_init(), and
 *                  before the corresponding deinit.
 *
 * @param[in]       ctrl: control commands for A2DP data channel
 *
 * @return
 *                  - ESP_OK: control command is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: invalid control command
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_a2d_media_ctrl_by_handle() instead.
 */
esp_err_t esp_a2d_media_ctrl(esp_a2d_media_ctrl_t ctrl)
__attribute__((deprecated("Please use esp_a2d_media_ctrl_by_handle() instead")));

/**
 *
 * @brief           Media control commands for the A2DP connection identified by connection handle.
 *                  This API can be used for both A2DP sink and source and must be called after
 *                  esp_a2d_sink_init() or esp_a2d_source_init(), and before the corresponding deinit.
 *
 * @param[in]       conn_hdl: connection handle, reported in ESP_A2D_CONNECTION_STATE_EVT
 * @param[in]       ctrl: control commands for A2DP data channel
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected A2DP peer, this function still returns ESP_OK. The command
 *                  is then rejected with ESP_A2D_MEDIA_CTRL_ACK_FAILURE.
 *
 * @return
 *                  - ESP_OK: control command is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: @p conn_hdl is ESP_A2D_INVALID_CONN_HDL, or @p ctrl is invalid
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_media_ctrl_by_handle(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_media_ctrl_t ctrl);

/**
 * @brief       This function is used to get the status of A2DP
 *
 * @param[out]  profile_status - A2DP status
 *
 * @return
 *              - ESP_OK: success
 *              - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *              - ESP_ERR_INVALID_ARG: if profile_status is a NULL pointer
 */
esp_err_t esp_a2d_get_profile_status(esp_a2d_profile_status_t *profile_status);


/**
 *
 * @brief           Initialize the bluetooth A2DP source module. This function should be called
 *                  after esp_bluedroid_enable() completes successfully, and ESP_A2D_PROF_STATE_EVT
 *                  with ESP_A2D_INIT_SUCCESS will be reported to the APP layer. Note: A2DP can work independently.
 *                  If you want to use AVRC together, you should initiate AVRC first.
 *
 * @return
 *                  - ESP_OK: if the initialization request is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_source_init(void);

/**
 *
 * @brief           Set the preferred A2DP source media codec configuration after establishing A2DP connection
 *                  and before starting A2DP stream.
 *
 * @param[in]       conn_hdl : connection handle
 * @param[in]       pref_mcc : preferred media codec configuration
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: invalid parameter
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_source_set_pref_mcc(esp_a2d_conn_hdl_t conn_hdl, const esp_a2d_mcc_t *pref_mcc);

/**
 * @brief           Register an A2DP source Stream Endpoint (SEP) with specific codec capability, shall register
 *                  SEP after a2dp source initializing and before a2dp connection establishing. Register the same
 *                  SEP index repeatedly will overwrite the old one.
 *                  It is necessary to set BT_A2DP_USE_EXTERNAL_CODEC to y.
 *
 * @note            After A2DP source init, every SEID is pre-registered with the mandatory default SBC SEP.
 *                  Calling this API overwrites that SEID. A2DP requires at least one SBC SEP; registering a
 *                  non-SBC codec that would overwrite the last SBC SEP fails with ESP_A2D_SEP_REG_SBC_REQUIRED.
 *                  Therefore using AAC (or other non-SBC codecs) requires ESP_A2D_MAX_SEPS >= 2.
 *                  The SEID determines the priority of negotiating the configuration with the peer for initiator.
 *                  The lower the SEID, the higher the priority of the codec capability.
 *
 * @param[in]       seid: local SEP identifier, start from 0, less than ESP_A2D_MAX_SEPS
 *
 * @param[in]       mcc: codec capability: SBC, AAC (CONFIG_BT_A2DP_CODEC_AAC_ENABLED) or a vendor codec
 *                  (CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED, see esp_a2d_source_register_vendor_codec_ops())
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: invalid parameter
 *                  - ESP_ERR_NOT_SUPPORTED: if the external codec is not enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_source_register_stream_endpoint(uint8_t seid, const esp_a2d_mcc_t *mcc);

/**
 * @brief           Register the operations for vendor codec (ESP_A2D_MCT_NON_A2DP) stream endpoints, after
 *                  esp_a2d_source_init(). They apply to configurations chosen and streams started afterwards.
 *                  The stack keeps the pointer: ops, and any operations they replace, must stay valid until
 *                  ESP_A2D_PROF_STATE_EVT reports ESP_A2D_DEINIT_SUCCESS after esp_a2d_source_deinit(); the
 *                  stack unregisters them then. Requires CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED.
 *
 * @param[in]       ops: vendor codec operations, NULL for the default (every value octet is a bit mask)
 *
 * @return
 *                  - ESP_OK: the request was sent to the Bluetooth stack
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled, or A2DP is being de-initialized
 *                  - ESP_ERR_NOT_SUPPORTED: vendor codecs are not enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_source_register_vendor_codec_ops(const esp_a2d_vendor_codec_ops_t *ops);

/**
 *
 * @brief           De-initialize for A2DP source module. This function
 *                  should be called only after esp_bluedroid_enable() completes successfully,
 *                  and ESP_A2D_PROF_STATE_EVT with ESP_A2D_DEINIT_SUCCESS will be reported to the APP layer.
 *
 * @note            If an A2DP connection exists when this function is called, reporting of
 *                  ESP_A2D_CONNECTION_STATE_EVT with ESP_A2D_CONNECTION_STATE_DISCONNECTED is not
 *                  guaranteed. When this function returns ESP_OK, ESP_A2D_PROF_STATE_EVT with
 *                  ESP_A2D_DEINIT_SUCCESS is reported.
 *                  After that deinitialization event is reported, the protocol stack resources are released,
 *                  and the disconnection event will not be reported afterwards.
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_source_deinit(void);

/**
 * @brief           Send an audio buffer with encoded audio data to sink. The audio data length shall not be bigger than
 *                  audio connection mtu (retrieved from ESP_A2D_CONNECTION_STATE_EVT). if the return value is
 *                  ESP_OK, then the audio buff is consumed, otherwise, audio buff can be reused by user.
 *
 * @note            If use AAC codec, the raw AAC data length shall not be bigger than (mtu - 20).
 *                  20 is the reserved length for encapsulating LATM.
 *
 * @note            With a vendor codec, the payload carries its own codec header and may be up to
 *                  (mtu + 1) octets, or (mtu + 13) when the stream goes without the RTP header
 *                  (esp_a2d_vendor_codec_ops_t::no_rtp_hdr), which applies once ESP_A2D_AUDIO_STATE_EVT
 *                  reports ESP_A2D_AUDIO_STATE_STARTED; 1 less while SCMS-T content protection is active.
 *
 * @param[in]       conn_hdl: connection handle
 *
 * @param[in]       audio_buf: encoded audio data
 *
 * @return
 *                  - ESP_OK: success
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled, or the stream is
 *                    not started (also when it ends while the buffer is being sent)
 *                  - ESP_ERR_INVALID_ARG: invalid parameter
 *                  - ESP_ERR_INVALID_SIZE: data len bigger than mtu
 *                  - ESP_FAIL: buffer queue is full, try again later
 *
 */
esp_err_t esp_a2d_source_audio_data_send(esp_a2d_conn_hdl_t conn_hdl, esp_a2d_audio_buff_t *audio_buf);

/**
 *
 * @brief           Connect to remote A2DP sink device. This API must be called
 *                  after esp_a2d_source_init() and before esp_a2d_source_deinit().
 *
 * @note            Only one connect request can be outstanding at a time, because the source
 *                  supports a single connection. Submit another connect request only when the
 *                  previous request has completed.
 *
 * @param[in]       remote_bda: remote bluetooth device address
 *
 * @return
 *                  - ESP_OK: connect request is sent to lower layer successfully
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: if remote_bda is a NULL pointer
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_source_connect(esp_bd_addr_t remote_bda);

/**
 *
 * @brief           Disconnect from the remote A2DP sink device. This API must be called
 *                  after esp_a2d_source_init() and before esp_a2d_source_deinit().
 *
 * @param[in]       remote_bda: remote bluetooth device address
 * @return
 *                  - ESP_OK: disconnect request is sent to lower layer
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: if remote_bda is a NULL pointer
 *                  - ESP_FAIL: others
 *
 * @deprecated      Please use esp_a2d_source_disconnect_by_handle() instead.
 */
esp_err_t esp_a2d_source_disconnect(esp_bd_addr_t remote_bda)
__attribute__((deprecated("Please use esp_a2d_source_disconnect_by_handle() instead")));

/**
 *
 * @brief           Disconnect from the remote A2DP sink device identified by connection handle.
 *                  This API must be called after esp_a2d_source_init() and before esp_a2d_source_deinit().
 *
 * @param[in]       conn_hdl: connection handle, reported in ESP_A2D_CONNECTION_STATE_EVT
 *
 * @note            If @p conn_hdl is not ESP_A2D_INVALID_CONN_HDL but does not match a
 *                  connected A2DP peer, this function still returns ESP_OK and the
 *                  request is then ignored. No further event is reported.
 *
 * @return
 *                  - ESP_OK: disconnect request is sent to lower layer
 *                  - ESP_ERR_INVALID_STATE: if bluetooth stack is not yet enabled
 *                  - ESP_ERR_INVALID_ARG: @p conn_hdl is ESP_A2D_INVALID_CONN_HDL
 *                  - ESP_FAIL: others
 *
 */
esp_err_t esp_a2d_source_disconnect_by_handle(esp_a2d_conn_hdl_t conn_hdl);

/**
 * @brief           Request A2DP audio packet counters for one source or sink stream.
 *                  This call does not clear the counters. The result is reported in
 *                  ESP_A2D_AUDIO_STATS_EVT from the BTC task.
 *
 * @note            Counting is performed only when CONFIG_BT_A2DP_AUDIO_STATS is enabled.
 *                  An external-codec source is not counted: the callback status is
 *                  ESP_ERR_NOT_SUPPORTED. After streaming stops or the link closes, the
 *                  counters remain available until the next ESP_A2D_AUDIO_STATE_STARTED.
 *
 * @param[in]       conn_hdl: connection handle reported by the A2DP connection or audio-state callback
 *
 * @return
 *                  - ESP_OK: request is sent. The callback carries the counters or an error status
 *                  - ESP_ERR_INVALID_STATE: Bluetooth stack is not enabled
 *                  - ESP_ERR_INVALID_ARG: conn_hdl is 0
 *                  - ESP_ERR_NOT_SUPPORTED: CONFIG_BT_A2DP_AUDIO_STATS is disabled
 *                  - ESP_FAIL: request could not be sent
 */
esp_err_t esp_a2d_get_audio_stats(esp_a2d_conn_hdl_t conn_hdl);

#ifdef __cplusplus
}
#endif


#endif /* __ESP_A2DP_API_H__ */
