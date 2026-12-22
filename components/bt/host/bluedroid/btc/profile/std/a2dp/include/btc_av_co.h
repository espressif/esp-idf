/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef __BTC_AV_CO_H__
#define __BTC_AV_CO_H__

#include "btc_a2dp.h"
#include "bta/bta_av_co.h"

#if (BTA_AV_INCLUDED == TRUE)
/*******************************************************************************
**  Constants & Macros
********************************************************************************/

enum {
    BTC_SV_AV_AA_SBC_INDEX = 0,
    BTC_SV_AV_AA_SBC_SINK_INDEX,
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    BTC_SV_AV_AA_M24_INDEX,
    BTC_SV_AV_AA_M24_SINK_INDEX,
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    /* peer vendor SEPs with the codec of a local SEP */
    BTC_SV_AV_AA_VENDOR_INDEX,
    BTC_SV_AV_AA_VENDOR_LAST_INDEX = BTC_SV_AV_AA_VENDOR_INDEX + BTA_AV_MAX_SEPS - 1,
#endif
    BTC_SV_AV_AA_SEP_INDEX  /* Last index */
};

/* peer source SEPs: vendor codecs are source only, so a peer source never needs their slots */
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
#define BTC_SV_AV_AA_SRC_SEP_NUM    BTC_SV_AV_AA_VENDOR_INDEX
#else
#define BTC_SV_AV_AA_SRC_SEP_NUM    BTC_SV_AV_AA_SEP_INDEX
#endif

/*****************************************************************************
**  Local data
*****************************************************************************/
typedef struct {
    UINT8 sep_info_idx;                 /* local SEP index (in BTA tables) */
    UINT8 seid;                         /* peer SEP index (in peer tables) */
    UINT8 codec_type;                   /* peer SEP codec type */
    UINT8 codec_caps[AVDT_CODEC_SIZE];  /* peer SEP codec capabilities */
    UINT8 num_protect;                  /* peer SEP number of CP elements */
    UINT8 protect_info[BTA_AV_CP_INFO_LEN];  /* peer SEP content protection info */
} tBTA_AV_CO_SINK;

typedef struct {
    BD_ADDR         addr;               /* address of audio/video peer */
    tBTA_AV_CO_SINK snks[BTC_SV_AV_AA_SEP_INDEX]; /* array of supported sinks */
    tBTA_AV_CO_SINK srcs[BTC_SV_AV_AA_SRC_SEP_NUM]; /* array of supported srcs */
    UINT8           num_snks;           /* total number of sinks at peer */
    UINT8           num_srcs;           /* total number of srcs at peer */
    UINT8           num_seps;           /* total number of seids at peer */
    UINT8           num_rx_snks;        /* number of received sinks */
    UINT8           num_rx_srcs;        /* number of received srcs */
    UINT8           num_sup_snks;       /* number of supported sinks in the snks array */
    UINT8           num_sup_srcs;       /* number of supported srcs in the srcs array */
    tBTA_AV_CO_SINK *p_snk;             /* currently selected sink */
    tBTA_AV_CO_SINK *p_src;             /* currently selected src */
    UINT8           codec_cfg[AVDT_CODEC_SIZE]; /* current codec configuration */
    tBTC_AV_CODEC_INFO cur_codec_cfg;   /* codec the stream to this peer was configured with. Kept per
                                         * peer because several sinks can be connected at once and each
                                         * one negotiates its own configuration */
    BOOLEAN         cp_active;          /* current CP configuration */
    BOOLEAN         acp;                /* acceptor */
    BOOLEAN         recfg_needed;       /* reconfiguration is needed */
    BOOLEAN         opened;             /* opened */
    UINT16          mtu;                /* maximum transmit unit size */
    UINT16          uuid_to_connect;    /* uuid of peer device */
    BOOLEAN         got_disc_res;       /* got the results of initiating discovery */
    BOOLEAN         pref_mcc_reconfig_initiated;    /* TRUE if last bta_av_co_audio_set_pref_mcc() initiated reconfig for this peer */
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    UINT8           setconfig_seid;     /* peer SEP of a vendor config the peer set */
#endif
} tBTA_AV_CO_PEER;

typedef struct {
    BOOLEAN active;
    UINT8 flag;
} tBTA_AV_CO_CP;

typedef struct {
    /* Connected peer information */
    tBTA_AV_CO_PEER peers[BTA_AV_NUM_STRS];
#if (BTC_AV_EXT_CODEC == TRUE)
    UINT8 cur_seid;                         /* current stream endpoint id */
    tBTC_AV_CODEC_INFO codec_caps[BTA_AV_MAX_SEPS];
#endif
    /* Current codec configuration - access to this variable must be protected */
    tBTC_AV_CODEC_INFO codec_cfg;
    tBTC_AV_CODEC_INFO codec_pref_cfg;      /* preferred media codec configuration for source */
    tBTC_AV_CODEC_INFO codec_cfg_setconfig; /* remote peer setconfig preference */

    tBTA_AV_CO_CP cp;
} tBTA_AV_CO_CB;

/* Control block instance */
#if AVRC_DYNAMIC_MEMORY == FALSE
extern tBTA_AV_CO_CB bta_av_co_cb;
#else
extern tBTA_AV_CO_CB *bta_av_co_cb_ptr;
#define bta_av_co_cb (*bta_av_co_cb_ptr)
#endif
/*******************************************************************************
**  Functions
********************************************************************************/

/*******************************************************************************
 **
 ** Function         bta_av_co_cp_is_active
 **
 ** Description      Get the current configuration of content protection
 **
 ** Returns          TRUE if the current streaming has CP, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_cp_is_active(void);

/*******************************************************************************
 **
 ** Function         bta_av_co_cp_get_flag
 **
 ** Description      Get content protection flag
 **                  BTA_AV_CP_SCMS_COPY_NEVER
 **                  BTA_AV_CP_SCMS_COPY_ONCE
 **                  BTA_AV_CP_SCMS_COPY_FREE
 **
 ** Returns          The current flag value
 **
 *******************************************************************************/
UINT8 bta_av_co_cp_get_flag(void);

/*******************************************************************************
 **
 ** Function         bta_av_co_cp_set_flag
 **
 ** Description      Set content protection flag
 **                  BTA_AV_CP_SCMS_COPY_NEVER
 **                  BTA_AV_CP_SCMS_COPY_ONCE
 **                  BTA_AV_CP_SCMS_COPY_FREE
 **
 ** Returns          TRUE if setting the SCMS flag is supported else FALSE
 **
 *******************************************************************************/
BOOLEAN bta_av_co_cp_set_flag(UINT8 cp_flag);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_set_pref_mcc
 **
 ** Description      Set preferred codec configuration for a specific connection
 **                  and initiate reconfiguration if the connection is open.
 **
 **                  Note: This function returns TRUE if the preferred config is
 **                  supported. The actual success
 **                  or failure of reconfiguration will be reported asynchronously
 **                  via BTA_AV_RECONFIG_EVT.
 **
 ** Returns          TRUE if the preferred config is supported, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_set_pref_mcc(tBTA_AV_HNDL hndl, tBTC_AV_CODEC_INFO *pref_mcc);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_clear_pref_mcc
 **
 ** Description      Clear the preferred codec configuration
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_clear_pref_mcc(tBTA_AV_HNDL hndl);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_pref_mcc_reconfig_initiated
 **
 ** Description      Check if a reconfig was actually initiated by the last call
 **                  to bta_av_co_audio_set_pref_mcc(). This is used to determine
 **                  if we need to wait for BTA_AV_RECONFIG_EVT or can notify
 **                  immediately (when config unchanged).
 **
 ** Returns          TRUE if reconfig was initiated, FALSE if config unchanged
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_pref_mcc_reconfig_initiated(tBTA_AV_HNDL hndl);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_pref_mcc_reconfig_clear
 **
 ** Description      Clear the pref_mcc_reconfig_initiated flag for a specific
 **                  connection. This should be called after processing a
 **                  BTA_AV_RECONFIG_EVT for preferred codec config change.
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_pref_mcc_reconfig_clear(tBTA_AV_HNDL hndl);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_codec_reset
 **
 ** Description      Reset the current codec configuration
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_codec_reset(void);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_codec_supported
 **
 ** Description      Check if all opened connections are compatible with a codec
 **                  configuration
 **
 ** Returns          TRUE if all opened devices support this codec, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_codec_supported(tBTC_AV_STATUS *p_status);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_set_codec
 **
 ** Description      Set the current codec configuration from the feeding type.
 **                  This function is starting to modify the configuration, it
 **                  should be protected.
 **
 ** Returns          TRUE if successful, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_set_codec(const tBTC_AV_MEDIA_FEEDINGS *p_feeding, tBTC_AV_STATUS *p_status);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_get_sbc_config
 **
 ** Description      Retrieves the SBC codec configuration.  If the codec in use
 **                  is not SBC, return the default SBC codec configuration.
 **
 ** Returns          TRUE if codec is SBC, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_get_sbc_config(tA2D_SBC_CIE *p_sbc_config, UINT16 *p_minmtu);

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_discard_config
 **
 ** Description      Discard the codec configuration of a connection
 **
 ** Returns          Nothing
 **
 *******************************************************************************/
void bta_av_co_audio_discard_config(tBTA_AV_HNDL hndl);

/*******************************************************************************
 **
 ** Function         bta_av_co_init
 **
 ** Description      Initialization
 **
 ** Returns          Nothing
 **
 *******************************************************************************/
void bta_av_co_init(tBTC_AV_CODEC_INFO *codec_caps);

/*******************************************************************************
 **
 ** Function         bta_av_co_clear_peer
 **
 ** Description      Clear codec-coordination state for one connection
 **
 ** Returns          Nothing
 **
 *******************************************************************************/
void bta_av_co_clear_peer(tBTA_AV_HNDL hndl);

/*******************************************************************************
 **
 ** Function         bta_av_co_peer_cp_supported
 **
 ** Description      Checks if the peer supports CP
 **
 ** Returns          TRUE if the peer supports CP
 **
 *******************************************************************************/
BOOLEAN bta_av_co_peer_cp_supported(tBTA_AV_HNDL hndl);

/*******************************************************************************
 **
 ** Function         bta_av_co_get_remote_bitpool_pref
 **
 ** Description      Check if remote side did a setconfig within the limits
 **                  of our exported bitpool range. If set we will set the
 **                  remote preference.
 **
 ** Returns          TRUE if config set, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_get_remote_bitpool_pref(UINT8 *min, UINT8 *max);

/*******************************************************************************
 **
 ** Function         bta_av_co_get_peer_sink_caps
 **
 ** Description      Get currently selected sink codec capabilities of the peer
 **
 ** Returns          TRUE if sink capabilities are available, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_get_peer_sink_caps(tBTA_AV_HNDL hndl, UINT8 *p_codec_caps, UINT8 *p_codec_type);

/*******************************************************************************
 **
 ** Function         bta_av_co_get_cur_codec_info
 **
 ** Description      Get current codec info
 **
 *******************************************************************************/
void bta_av_co_get_cur_codec_info(tBTC_AV_CODEC_INFO *cur_codec_info);

/*******************************************************************************
 **
 ** Function         bta_av_co_get_codec_info_by_hndl
 **
 ** Description      Get the codec info a single connection was configured with.
 **                  id is set to BTC_AV_CODEC_NONE when this connection has not
 **                  negotiated a codec.
 *******************************************************************************/
void bta_av_co_get_codec_info_by_hndl(tBTA_AV_HNDL hndl, tBTC_AV_CODEC_INFO *cur_codec_info);

#endif  ///BTA_AV_INCLUDED == TRUE

#endif
