/******************************************************************************
 *
 *  Copyright (C) 2004-2012 Broadcom Corporation
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

/******************************************************************************
 *
 *  This is the advanced audio/video call-out function implementation for
 *  BTC.
 *
 ******************************************************************************/
#include "esp_attr.h"
#include "string.h"
#include "common/bt_target.h"
#include "stack/a2d_api.h"
#include "stack/a2d_sbc.h"
#include "stack/a2d_m24.h"
#include "bta/bta_sys.h"
#include "bta/bta_av_api.h"
#include "bta/bta_av_co.h"
#include "bta/bta_av_ci.h"
#include "bta/bta_av_sbc.h"
#include "bta/bta_av_m24.h"
#include "btc_a2dp.h"
#include "btc_a2dp_source.h"
#include "btc_av_co.h"
#include "btc/btc_util.h"
#include "osi/allocator.h"
#include "osi/mutex.h"
#if (BTC_AV_SRC_INCLUDED == TRUE)
#include "esp_a2dp_api.h"
#include "btc_av.h"
#endif

#if BTC_AV_INCLUDED

/*****************************************************************************
 **  Constants
 *****************************************************************************/

#define FUNC_TRACE()     APPL_TRACE_DEBUG("%s", __FUNCTION__);

/* Macro to retrieve the number of elements in a statically allocated array */
#define BTA_AV_CO_NUM_ELEMENTS(__a) (sizeof(__a)/sizeof((__a)[0]))

/* MIN and MAX macros */
#define BTA_AV_CO_MIN(X,Y) ((X) < (Y) ? (X) : (Y))
#define BTA_AV_CO_MAX(X,Y) ((X) > (Y) ? (X) : (Y))

/* Macro to convert audio handle to index and vice versa */
#define BTA_AV_CO_AUDIO_HNDL_TO_INDX(hndl) (((hndl) & (~BTA_AV_CHNL_MSK)) - 1)
#define BTA_AV_CO_AUDIO_INDX_TO_HNDL(indx) (((indx) + 1) | BTA_AV_CHNL_AUDIO)


/* Offsets to access codec information in SBC codec */
#define BTA_AV_CO_SBC_FREQ_CHAN_OFF    3
#define BTA_AV_CO_SBC_BLOCK_BAND_OFF   4
#define BTA_AV_CO_SBC_MIN_BITPOOL_OFF  5
#define BTA_AV_CO_SBC_MAX_BITPOOL_OFF  6

#define BTA_AV_CO_SBC_MAX_BITPOOL  53

/* SCMS-T protect info */
const UINT8 bta_av_co_cp_scmst[BTA_AV_CP_INFO_LEN] =  { 2, 2, 0 };

/* SBC SRC codec capabilities */
const tA2D_SBC_CIE bta_av_co_sbc_caps = {
    (A2D_SBC_IE_SAMP_FREQ_44), /* samp_freq */
    (A2D_SBC_IE_CH_MD_MONO | A2D_SBC_IE_CH_MD_STEREO | A2D_SBC_IE_CH_MD_JOINT | A2D_SBC_IE_CH_MD_DUAL), /* ch_mode */
    (A2D_SBC_IE_BLOCKS_16 | A2D_SBC_IE_BLOCKS_12 | A2D_SBC_IE_BLOCKS_8 | A2D_SBC_IE_BLOCKS_4), /* block_len */
    (A2D_SBC_IE_SUBBAND_4 | A2D_SBC_IE_SUBBAND_8), /* num_subbands */
    (A2D_SBC_IE_ALLOC_MD_L | A2D_SBC_IE_ALLOC_MD_S), /* alloc_mthd */
    BTA_AV_CO_SBC_MAX_BITPOOL, /* max_bitpool */
    A2D_SBC_IE_MIN_BITPOOL /* min_bitpool */
};

/* SBC SINK codec capabilities */
const tA2D_SBC_CIE bta_av_co_sbc_sink_caps = {
    (A2D_SBC_IE_SAMP_FREQ_48 | A2D_SBC_IE_SAMP_FREQ_44), /* samp_freq */
    (A2D_SBC_IE_CH_MD_MONO | A2D_SBC_IE_CH_MD_STEREO | A2D_SBC_IE_CH_MD_JOINT | A2D_SBC_IE_CH_MD_DUAL), /* ch_mode */
    (A2D_SBC_IE_BLOCKS_16 | A2D_SBC_IE_BLOCKS_12 | A2D_SBC_IE_BLOCKS_8 | A2D_SBC_IE_BLOCKS_4), /* block_len */
    (A2D_SBC_IE_SUBBAND_4 | A2D_SBC_IE_SUBBAND_8), /* num_subbands */
    (A2D_SBC_IE_ALLOC_MD_L | A2D_SBC_IE_ALLOC_MD_S), /* alloc_mthd */
    A2D_SBC_IE_MAX_BITPOOL, /* max_bitpool */
    A2D_SBC_IE_MIN_BITPOOL /* min_bitpool */
};

#if !defined(BTC_AV_SBC_DEFAULT_SAMP_FREQ)
#define BTC_AV_SBC_DEFAULT_SAMP_FREQ A2D_SBC_IE_SAMP_FREQ_44
#endif

/* Default SBC codec configuration */
const tA2D_SBC_CIE btc_av_sbc_default_config = {
    BTC_AV_SBC_DEFAULT_SAMP_FREQ,   /* samp_freq */
    A2D_SBC_IE_CH_MD_JOINT,         /* ch_mode */
    A2D_SBC_IE_BLOCKS_16,           /* block_len */
    A2D_SBC_IE_SUBBAND_8,           /* num_subbands */
    A2D_SBC_IE_ALLOC_MD_L,          /* alloc_mthd */
    BTA_AV_CO_SBC_MAX_BITPOOL,      /* max_bitpool */
    A2D_SBC_IE_MIN_BITPOOL          /* min_bitpool */
};

/* Offsets to access codec information in AAC codec */
#define BTA_AV_CO_M24_OBJ_DRC_OFF       3
#define BTA_AV_CO_M24_SAMP_FREQ1_OFF    4
#define BTA_AV_CO_M24_FREQ2_CHAN_OFF    5

#define BTA_AV_CO_M24_VBR_BR1_OFF       6
#define BTA_AV_CO_M24_BR2_OFF           7
#define BTA_AV_CO_M24_BR3_OFF           8

#define BTA_AV_CO_M24_INFO_LEN          9

/* default bit rate: 256000 */
#define BTA_AV_CO_M24_DEFAULT_BR1   0x03
#define BTA_AV_CO_M24_DEFAULT_BR2   0xe8
#define BTA_AV_CO_M24_DEFAULT_BR3   0x00

/* Default MPEG-2,4 AAC codec configuration */
const tA2D_M24_CIE btc_av_m24_default_config = {
    A2D_M24_IE_DRC_NS,
    A2D_M24_IE_OBJ_TYPE_2_AAC_LC,
    A2D_M24_IE_SAMP_FREQ1_44,
    A2D_M24_IE_CH_2,
    A2D_M24_IE_SAMP_FREQ2_NS,
    BTA_AV_CO_M24_DEFAULT_BR1,
    A2D_M24_IE_VBR_SUPPORT,
    BTA_AV_CO_M24_DEFAULT_BR2,
    BTA_AV_CO_M24_DEFAULT_BR3,
};

/* Control block instance */
#if AVRC_DYNAMIC_MEMORY == FALSE
tBTA_AV_CO_CB bta_av_co_cb;
#else
tBTA_AV_CO_CB *bta_av_co_cb_ptr;
#endif

static BOOLEAN bta_av_co_audio_codec_build_config(const UINT8 *p_codec_caps, UINT8 *p_codec_cfg);
static void bta_av_co_audio_peer_reset_config(tBTA_AV_CO_PEER *p_peer);
static BOOLEAN bta_av_co_cp_is_scmst(const UINT8 *p_protectinfo);
static BOOLEAN bta_av_co_audio_sink_has_scmst(const tBTA_AV_CO_SINK *p_sink);
static BOOLEAN bta_av_co_audio_peer_supports_codec(tBTA_AV_CO_PEER *p_peer, UINT8 *p_snk_index);
static UINT8 bta_av_co_audio_media_supports_config(UINT8 codec_type, const UINT8 *p_codec_cfg);
static UINT8 bta_av_co_audio_sink_supports_config(UINT8 codec_type, const UINT8 *p_codec_cfg);
static BOOLEAN bta_av_co_audio_peer_src_supports_codec(tBTA_AV_CO_PEER *p_peer, UINT8 *p_src_index);
static BOOLEAN bta_av_co_audio_src_supports_pref_cfg(void);
static BOOLEAN bta_av_co_any_other_peer_configured(const tBTA_AV_CO_PEER *p_except);
#if (BTC_AV_EXT_CODEC == TRUE)
static void bta_av_co_audio_select_seid_if_unshared(UINT8 index);
#endif


/*******************************************************************************
 **
 ** Function         bta_av_co_cp_is_active
 **
 ** Description      Get the current configuration of content protection
 **
 ** Returns          TRUE if the current streaming has CP, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_cp_is_active(void)
{
    FUNC_TRACE();
    return bta_av_co_cb.cp.active;
}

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
UINT8 bta_av_co_cp_get_flag(void)
{
    FUNC_TRACE();
    return bta_av_co_cb.cp.flag;
}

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
BOOLEAN bta_av_co_cp_set_flag(UINT8 cp_flag)
{
    FUNC_TRACE();

#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
#else
    if (cp_flag != BTA_AV_CP_SCMS_COPY_FREE) {
        return FALSE;
    }
#endif
    bta_av_co_cb.cp.flag = cp_flag;
    return TRUE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_get_peer
 **
 ** Description      find the peer entry for a given handle
 **
 ** Returns          the control block
 **
 *******************************************************************************/
static tBTA_AV_CO_PEER *bta_av_co_get_peer(tBTA_AV_HNDL hndl)
{
    UINT8 index;
    FUNC_TRACE();

    index = BTA_AV_CO_AUDIO_HNDL_TO_INDX(hndl);

    /* Sanity check */
    if (index >= BTA_AV_CO_NUM_ELEMENTS(bta_av_co_cb.peers)) {
        APPL_TRACE_ERROR("bta_av_co_get_peer peer index out of bounds:%d", index);
        return NULL;
    }

    return &bta_av_co_cb.peers[index];
}

/*******************************************************************************
 **
 ** Function         bta_av_co_any_other_peer_configured
 **
 ** Description      TRUE when another sink already has a negotiated codec.
 **                  Used so a second phone's SetConfig cannot rewrite the
 **                  shared codec_cfg / cur_seid that the first stream still
 **                  needs for parse and fallback.
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_any_other_peer_configured(const tBTA_AV_CO_PEER *p_except)
{
    int i;

    for (i = 0; i < BTA_AV_CO_NUM_ELEMENTS(bta_av_co_cb.peers); i++) {
        if (&bta_av_co_cb.peers[i] == p_except) {
            continue;
        }
        if (bta_av_co_cb.peers[i].cur_codec_cfg.id != BTC_AV_CODEC_NONE) {
            return TRUE;
        }
    }
    return FALSE;
}

#if (BTC_AV_EXT_CODEC == TRUE)
static void bta_av_co_audio_select_seid_if_unshared(UINT8 index)
{
    if (!bta_av_co_any_other_peer_configured(NULL)) {
        bta_av_co_cb.cur_seid = index;
        bta_av_co_audio_codec_reset();
    }
}
#endif

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
/* A peer vendor SEP is kept only if a local SEP has its codec, so that SEPs of other vendor codecs
 * don't fill the table before the one we need is queried. */
static BOOLEAN bta_av_co_vendor_codec_registered(const UINT8 *p_codec_info)
{
    for (UINT8 index = 0; index < BTA_AV_MAX_SEPS; index++) {
        if (bta_av_co_cb.codec_caps[index].id == BTC_AV_CODEC_NON_A2DP &&
            btc_av_vendor_same_codec(bta_av_co_cb.codec_caps[index].info, p_codec_info)) {
            return TRUE;
        }
    }
    return FALSE;
}
#endif

#if (BTC_AV_SRC_INCLUDED == TRUE)
static void bta_av_co_fill_sep_mcc_from_sup_snk(const tBTA_AV_CO_SINK *p_snk, esp_a2d_sep_mcc_t *p_out)
{
    p_out->seid = p_snk->seid;
    memset(&p_out->mcc, 0, sizeof(p_out->mcc));

    switch (p_snk->codec_type) {
    case BTA_AV_CODEC_SBC:
        p_out->mcc.type = ESP_A2D_MCT_SBC;
        memcpy(&p_out->mcc.cie, (const UINT8 *)p_snk->codec_caps + A2D_SBC_CIE_OFF,
               A2D_SBC_CIE_LEN);
        break;
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    case BTA_AV_CODEC_M24:
        p_out->mcc.type = ESP_A2D_MCT_M24;
        memcpy(&p_out->mcc.cie, (const UINT8 *)p_snk->codec_caps + A2D_M24_CIE_OFF,
               A2D_M24_CIE_LEN);
        break;
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    case BTA_AV_CODEC_NON_A2DP:
        btc_av_vendor_info_to_mcc(p_snk->codec_caps, &p_out->mcc);
        break;
#endif
    default:
        p_out->mcc.type = ESP_A2D_MCT_NON_A2DP;
        break;
    }
}

static void bta_av_co_report_peer_all_snk_codec_caps(tBTA_AV_HNDL hndl)
{
    tBTA_AV_CO_PEER *p_peer;
    esp_a2d_sep_mcc_t *sep_mc;
    UINT8 i, n;

    p_peer = bta_av_co_get_peer(hndl);

    if (p_peer == NULL || p_peer->num_sup_snks == 0) {
        return;
    }

    n = p_peer->num_sup_snks;

    sep_mc = (esp_a2d_sep_mcc_t *)osi_malloc(n * sizeof(esp_a2d_sep_mcc_t));
    if (sep_mc == NULL) {
        return;
    }

    for (i = 0; i < n; i++) {
        bta_av_co_fill_sep_mcc_from_sup_snk(&p_peer->snks[i], &sep_mc[i]);
    }

    btc_av_report_all_snk_codec_caps(hndl, sep_mc, n);

    osi_free(sep_mc);
}
#endif /* BTC_AV_SRC_INCLUDED */

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_build_sbc_default
 **
 ** Description      Build the mandatory default SBC codec capability for the
 **                  given SEP type (source or sink).
 **
 ** Returns          TRUE if built successfully, FALSE otherwise.
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_build_sbc_default(UINT8 tsep, UINT8 *p_codec_type, UINT8 *p_codec_info)
{
    FUNC_TRACE();

    if (p_codec_type == NULL || p_codec_info == NULL) {
        return FALSE;
    }

    *p_codec_type = BTA_AV_CODEC_SBC;
    if (tsep == AVDT_TSEP_SRC) {
        return (A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, (tA2D_SBC_CIE *)&bta_av_co_sbc_caps,
                               p_codec_info) == A2D_SUCCESS);
    } else if (tsep == AVDT_TSEP_SNK) {
        return (A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, (tA2D_SBC_CIE *)&bta_av_co_sbc_sink_caps,
                               p_codec_info) == A2D_SUCCESS);
    }

    APPL_TRACE_WARNING("bta_av_co_audio_build_sbc_default invalid SEP type %d", tsep);
    return FALSE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_init
 **
 ** Description      This callout function is executed by AV when it is
 **                  started by calling BTA_AvRegister().  This function can be
 **                  used by the phone to initialize audio paths or for other
 **                  initialization purposes.
 **
 **
 ** Returns          Stream codec and content protection capabilities info.
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_init(UINT8 seid, UINT8 *p_codec_type, UINT8 *p_codec_info, UINT8 *p_num_protect,
                             UINT8 *p_protect_info, UINT8 tsep)
{
    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_init: %d", tsep);

    /* By default - no content protection info */
    *p_num_protect = 0;
    *p_protect_info = 0;

    /* Registering another SEP must not wipe a stream that is already
     * negotiated. That used to clear the first phone's codec when the
     * second SEP (or second SCB) was created. */
    if (!bta_av_co_any_other_peer_configured(NULL)) {
        /* reset remote preference through setconfig */
        bta_av_co_cb.codec_cfg_setconfig.id = BTC_AV_CODEC_NONE;
        /* reset local preferred media codec configuration */
        bta_av_co_cb.codec_pref_cfg.id = BTC_AV_CODEC_NONE;
#if (BTC_AV_EXT_CODEC == TRUE)
        bta_av_co_cb.cur_seid = 0;
#endif
        for (int i = 0; i < BTA_AV_CO_NUM_ELEMENTS(bta_av_co_cb.peers); i++) {
            bta_av_co_cb.peers[i].cur_codec_cfg.id = BTC_AV_CODEC_NONE;
        }
    }

    if (tsep == AVDT_TSEP_SRC) {
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
        do {
            UINT8 *p = p_protect_info;

            /* Content protection info - support SCMS-T */
            *p_num_protect = 1;
            *p++ = BTA_AV_CP_LOSC;
            UINT16_TO_STREAM(p, BTA_AV_CP_SCMS_T_ID);
        } while (0);
#endif
#if (BTC_AV_EXT_CODEC == TRUE)
        /* for external codec, we get codec capability from BTA_AV */
        bta_av_co_cb.codec_caps[seid].id = *p_codec_type;
        memcpy(bta_av_co_cb.codec_caps[seid].info, p_codec_info, AVDT_CODEC_SIZE);
        bta_av_co_audio_codec_reset();
#else
        /* Set up for SBC codec  for SRC*/
        *p_codec_type = BTA_AV_CODEC_SBC;
        /* This should not fail because we are using constants for parameters */
        A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, (tA2D_SBC_CIE *) &bta_av_co_sbc_caps, p_codec_info);
#endif
        return TRUE;
    } else if (tsep == AVDT_TSEP_SNK) {
#if (BTC_AV_EXT_CODEC == TRUE)
        /* for external codec, we get codec capability from BTA_AV */
        bta_av_co_cb.codec_caps[seid].id = *p_codec_type;
        memcpy(bta_av_co_cb.codec_caps[seid].info, p_codec_info, AVDT_CODEC_SIZE);
        bta_av_co_audio_codec_reset();
#else
        *p_codec_type = BTA_AV_CODEC_SBC;
        /* This should not fail because we are using constants for parameters */
        A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, (tA2D_SBC_CIE *) &bta_av_co_sbc_sink_caps, p_codec_info);
#endif
        /* Codec is valid */
        return TRUE;
    } else {
        APPL_TRACE_WARNING("invalid SEP type %d", tsep);
        return FALSE;
    }
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_disc_res
 **
 ** Description      This callout function is executed by AV to report the
 **                  number of stream end points (SEP) were found during the
 **                  AVDT stream discovery process.
 **
 **
 ** Returns          void.
 **
 *******************************************************************************/
void bta_av_co_audio_disc_res(tBTA_AV_HNDL hndl, UINT8 num_seps, UINT8 num_snk,
                              UINT8 num_src, BD_ADDR addr, UINT16 uuid_local)
{
    tBTA_AV_CO_PEER *p_peer;

    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_disc_res h:x%x num_seps:%d num_snk:%d num_src:%d",
                     hndl, num_seps, num_snk, num_src);

    /* Find the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_audio_disc_res could not find peer entry");
        return;
    }

    /* Sanity check : this should never happen */
    if (p_peer->opened) {
        APPL_TRACE_ERROR("bta_av_co_audio_disc_res peer already opened");
        return;
    }

    /* Copy the discovery results */
    bdcpy(p_peer->addr, addr);
    p_peer->num_snks = num_snk;
    p_peer->num_srcs = num_src;
    p_peer->num_seps = num_seps;
    p_peer->num_rx_snks = 0;
    p_peer->num_rx_srcs = 0;
    p_peer->num_sup_snks = 0;
    if (uuid_local == UUID_SERVCLASS_AUDIO_SINK) {
        p_peer->uuid_to_connect = UUID_SERVCLASS_AUDIO_SOURCE;
    } else if (uuid_local == UUID_SERVCLASS_AUDIO_SOURCE) {
        p_peer->uuid_to_connect = UUID_SERVCLASS_AUDIO_SINK;
    }
    p_peer->got_disc_res = TRUE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_cfg_res
 **
 ** Description      This callout function is executed by AV to report the
 **                  number of stream end points (SEP) were found during the
 **                  incoming AVDT stream config request process.
 **
 **
 ** Returns          void.
 **
 *******************************************************************************/
void bta_av_co_audio_cfg_res(tBTA_AV_HNDL hndl, UINT8 num_seps, UINT8 num_snk,
                              UINT8 num_src, BD_ADDR addr, UINT16 uuid_local)
{
    tBTA_AV_CO_PEER *p_peer;

    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_cfg_res h:x%x num_seps:%d num_snk:%d num_src:%d",
                     hndl, num_seps, num_snk, num_src);

    /* Find the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_audio_cfg_res could not find peer entry");
        return;
    }

    /* Sanity check : this should never happen */
    if (p_peer->opened) {
        APPL_TRACE_ERROR("bta_av_co_audio_cfg_res peer already opened");
        return;
    }

    /* Copy the discovery results */
    bdcpy(p_peer->addr, addr);
    if (!p_peer->got_disc_res) {
        p_peer->num_snks = num_snk;
        p_peer->num_srcs = num_src;
        p_peer->num_seps = num_seps;
        p_peer->num_rx_snks = 0;
        p_peer->num_rx_srcs = 0;
        p_peer->num_sup_snks = 0;
    }
    if (uuid_local == UUID_SERVCLASS_AUDIO_SINK) {
        p_peer->uuid_to_connect = UUID_SERVCLASS_AUDIO_SOURCE;
    } else if (uuid_local == UUID_SERVCLASS_AUDIO_SOURCE) {
        p_peer->uuid_to_connect = UUID_SERVCLASS_AUDIO_SINK;
    }
}

/*******************************************************************************
 **
 ** Function         bta_av_build_src_cfg
 **
 ** Description      This function will build preferred config from src capabilities
 **
 **
 ** Returns          Pass or Fail for current getconfig.
 **
 *******************************************************************************/
void bta_av_build_src_cfg (UINT8 *p_pref_cfg, UINT8 *p_src_cap)
{
    UINT8           status = 0;
    UINT8           codec_type;

    if (p_src_cap) {
        codec_type = *(p_src_cap + 2);

        switch (codec_type) {
            case A2D_MEDIA_CT_SBC: {
                tA2D_SBC_CIE    src_cap_sbc;
                tA2D_SBC_CIE    pref_cap_sbc;

                memcpy(&pref_cap_sbc, &btc_av_sbc_default_config, sizeof(tA2D_SBC_CIE));

                /* initialize it to default SBC configuration */
                A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, (tA2D_SBC_CIE *) &btc_av_sbc_default_config, p_pref_cfg);
                /* now try to build a preferred one */
                /* parse configuration */
                if ((status = A2D_ParsSbcInfo(&src_cap_sbc, p_src_cap, TRUE)) != 0) {
                    APPL_TRACE_DEBUG(" Can't parse src cap ret = %d", status);
                    return;
                }

                if (!((pref_cap_sbc.samp_freq & src_cap_sbc.samp_freq) & A2D_SBC_IE_SAMP_FREQ_MSK)) {
                    if (src_cap_sbc.samp_freq & A2D_SBC_IE_SAMP_FREQ_48) {
                        pref_cap_sbc.samp_freq = A2D_SBC_IE_SAMP_FREQ_48;
                    } else if (src_cap_sbc.samp_freq & A2D_SBC_IE_SAMP_FREQ_44) {
                        pref_cap_sbc.samp_freq = A2D_SBC_IE_SAMP_FREQ_44;
                    }
                }

                if (!((pref_cap_sbc.ch_mode & src_cap_sbc.ch_mode) & A2D_SBC_IE_CH_MD_MSK)) {
                    if (src_cap_sbc.ch_mode & A2D_SBC_IE_CH_MD_JOINT) {
                        pref_cap_sbc.ch_mode = A2D_SBC_IE_CH_MD_JOINT;
                    } else if (src_cap_sbc.ch_mode & A2D_SBC_IE_CH_MD_STEREO) {
                        pref_cap_sbc.ch_mode = A2D_SBC_IE_CH_MD_STEREO;
                    } else if (src_cap_sbc.ch_mode & A2D_SBC_IE_CH_MD_DUAL) {
                        pref_cap_sbc.ch_mode = A2D_SBC_IE_CH_MD_DUAL;
                    } else if (src_cap_sbc.ch_mode & A2D_SBC_IE_CH_MD_MONO) {
                        pref_cap_sbc.ch_mode = A2D_SBC_IE_CH_MD_MONO;
                    }
                }

                if (!((pref_cap_sbc.block_len & src_cap_sbc.block_len) & A2D_SBC_IE_BLOCKS_MSK)) {
                    if (src_cap_sbc.block_len & A2D_SBC_IE_BLOCKS_16) {
                        pref_cap_sbc.block_len = A2D_SBC_IE_BLOCKS_16;
                    } else if (src_cap_sbc.block_len & A2D_SBC_IE_BLOCKS_12) {
                        pref_cap_sbc.block_len = A2D_SBC_IE_BLOCKS_12;
                    } else if (src_cap_sbc.block_len & A2D_SBC_IE_BLOCKS_8) {
                        pref_cap_sbc.block_len = A2D_SBC_IE_BLOCKS_8;
                    } else if (src_cap_sbc.block_len & A2D_SBC_IE_BLOCKS_4) {
                        pref_cap_sbc.block_len = A2D_SBC_IE_BLOCKS_4;
                    }
                }

                if (!((pref_cap_sbc.num_subbands & src_cap_sbc.num_subbands) & A2D_SBC_IE_SUBBAND_MSK)) {
                    if (src_cap_sbc.num_subbands & A2D_SBC_IE_SUBBAND_8) {
                        pref_cap_sbc.num_subbands = A2D_SBC_IE_SUBBAND_8;
                    } else if (src_cap_sbc.num_subbands & A2D_SBC_IE_SUBBAND_4) {
                        pref_cap_sbc.num_subbands = A2D_SBC_IE_SUBBAND_4;
                    }
                }

                if (!((pref_cap_sbc.alloc_mthd & src_cap_sbc.alloc_mthd) & A2D_SBC_IE_ALLOC_MD_MSK)) {
                    if (src_cap_sbc.alloc_mthd & A2D_SBC_IE_ALLOC_MD_L) {
                        pref_cap_sbc.alloc_mthd = A2D_SBC_IE_ALLOC_MD_L;
                    } else if (src_cap_sbc.alloc_mthd & A2D_SBC_IE_ALLOC_MD_S) {
                        pref_cap_sbc.alloc_mthd = A2D_SBC_IE_ALLOC_MD_S;
                    }
                }

                if (pref_cap_sbc.max_bitpool > src_cap_sbc.max_bitpool) {
                    pref_cap_sbc.max_bitpool = src_cap_sbc.max_bitpool;
                }
                if (pref_cap_sbc.min_bitpool < src_cap_sbc.min_bitpool) {
                    pref_cap_sbc.min_bitpool = src_cap_sbc.min_bitpool;
                }

                if (pref_cap_sbc.min_bitpool > pref_cap_sbc.max_bitpool) {
                    pref_cap_sbc.max_bitpool = src_cap_sbc.max_bitpool;
                    pref_cap_sbc.min_bitpool = src_cap_sbc.min_bitpool;
                }

                A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, (tA2D_SBC_CIE *) &pref_cap_sbc, p_pref_cfg);
                break;
            }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
            case A2D_MEDIA_CT_M24: {
                tA2D_M24_CIE    src_cap_m24;
                tA2D_M24_CIE    pref_cap_m24;

                /* initialize it to default M24 configuration */
                A2D_BldM24Info(AVDT_MEDIA_AUDIO, (tA2D_M24_CIE *) &btc_av_m24_default_config, p_pref_cfg);

                if (A2D_ParsM24Info(&src_cap_m24, p_src_cap, TRUE) != A2D_SUCCESS) {
                    APPL_TRACE_DEBUG(" Can't parse M24 src cap");
                    return;
                }

                memcpy(&pref_cap_m24, &btc_av_m24_default_config, sizeof(tA2D_M24_CIE));

                if (bta_av_m24_pick_pref_from_src_cap(&src_cap_m24, &pref_cap_m24) != A2D_SUCCESS) {
                    APPL_TRACE_DEBUG(" Can't build M24 pref from src cap");
                    return;
                }

                A2D_BldM24Info(AVDT_MEDIA_AUDIO, &pref_cap_m24, p_pref_cfg);
                break;
            }
#endif

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
            case A2D_MEDIA_CT_NON_A2DP:
                /* start from the registered capability; btc_av_vendor_select_cfg() fits it to each peer */
                memset(p_pref_cfg, 0, AVDT_CODEC_SIZE);
                memcpy(p_pref_cfg, p_src_cap, BTA_AV_CO_MIN(p_src_cap[0] + 1, AVDT_CODEC_SIZE));
                break;
#endif
            default:
                APPL_TRACE_ERROR("bta_av_build_src_cfg unsup_codec type: %d", codec_type);
                break;
        }
    }
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_isect_src_caps
 **
 ** Description      Intersect the codec capabilities of the peer source with
 **                  the capabilities of the currently selected local sink SEP.
 **                  The result is a capability byte sequence that both sides
 **                  support, so a configuration built from it never exceeds
 **                  the local sink capabilities.
 **
 ** Returns          TRUE if a non-empty intersection was built, FALSE otherwise.
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_isect_src_caps(UINT8 *p_src_caps, UINT8 *p_isect_caps)
{
    UINT8 *p_snk_caps;
    UINT8 codec_type;
#if (BTC_AV_EXT_CODEC == FALSE)
    UINT8 snk_caps_info[AVDT_CODEC_SIZE];
#endif

    FUNC_TRACE();

    if (p_src_caps == NULL || p_isect_caps == NULL) {
        return FALSE;
    }

#if (BTC_AV_EXT_CODEC == TRUE)
    if (bta_av_co_cb.cur_seid >= BTA_AV_MAX_SEPS) {
        APPL_TRACE_ERROR("isect_src_caps OOB cur_seid: %d", bta_av_co_cb.cur_seid);
        return FALSE;
    }
    p_snk_caps = bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].info;
#else
    if (A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, (tA2D_SBC_CIE *)&bta_av_co_sbc_sink_caps, snk_caps_info) != A2D_SUCCESS) {
        APPL_TRACE_ERROR("isect_src_caps A2D_BldSbcInfo failed");
        return FALSE;
    }
    p_snk_caps = snk_caps_info;
#endif

    codec_type = p_src_caps[BTA_AV_CODEC_TYPE_IDX];
    if (codec_type != p_snk_caps[BTA_AV_CODEC_TYPE_IDX]) {
        APPL_TRACE_ERROR("isect_src_caps codec mismatch src: %d snk: %d",
                         codec_type, p_snk_caps[BTA_AV_CODEC_TYPE_IDX]);
        return FALSE;
    }

    switch (codec_type) {
    case A2D_MEDIA_CT_SBC: {
        tA2D_SBC_CIE src_cie;
        tA2D_SBC_CIE snk_cie;
        tA2D_SBC_CIE isect_cie;

        if ((A2D_ParsSbcInfo(&src_cie, p_src_caps, TRUE) != A2D_SUCCESS) ||
            (A2D_ParsSbcInfo(&snk_cie, p_snk_caps, TRUE) != A2D_SUCCESS)) {
            APPL_TRACE_ERROR("isect_src_caps A2D_ParsSbcInfo failed");
            return FALSE;
        }

        memset(&isect_cie, 0, sizeof(tA2D_SBC_CIE));
        isect_cie.samp_freq    = src_cie.samp_freq    & snk_cie.samp_freq    & A2D_SBC_IE_SAMP_FREQ_MSK;
        isect_cie.ch_mode      = src_cie.ch_mode      & snk_cie.ch_mode      & A2D_SBC_IE_CH_MD_MSK;
        isect_cie.block_len    = src_cie.block_len    & snk_cie.block_len    & A2D_SBC_IE_BLOCKS_MSK;
        isect_cie.num_subbands = src_cie.num_subbands & snk_cie.num_subbands & A2D_SBC_IE_SUBBAND_MSK;
        isect_cie.alloc_mthd   = src_cie.alloc_mthd   & snk_cie.alloc_mthd   & A2D_SBC_IE_ALLOC_MD_MSK;

        if (!isect_cie.samp_freq || !isect_cie.ch_mode || !isect_cie.block_len ||
            !isect_cie.num_subbands || !isect_cie.alloc_mthd) {
            APPL_TRACE_ERROR("isect_src_caps empty SBC intersection");
            return FALSE;
        }

        /* bitpool: the tightest boundaries accepted by both sides */
        isect_cie.min_bitpool = BTA_AV_CO_MAX(src_cie.min_bitpool, snk_cie.min_bitpool);
        isect_cie.max_bitpool = BTA_AV_CO_MIN(src_cie.max_bitpool, snk_cie.max_bitpool);
        if (isect_cie.min_bitpool > isect_cie.max_bitpool) {
            APPL_TRACE_ERROR("isect_src_caps SBC bitpool mismatch min: %d max: %d",
                             isect_cie.min_bitpool, isect_cie.max_bitpool);
            return FALSE;
        }

        return (A2D_BldSbcInfo(AVDT_MEDIA_AUDIO, &isect_cie, p_isect_caps) == A2D_SUCCESS);
    }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    case A2D_MEDIA_CT_M24: {
        tA2D_M24_CIE src_cie;
        tA2D_M24_CIE snk_cie;
        tA2D_M24_CIE isect_cie;
        UINT32 isect_br;

        if ((A2D_ParsM24Info(&src_cie, p_src_caps, TRUE) != A2D_SUCCESS) ||
            (A2D_ParsM24Info(&snk_cie, p_snk_caps, TRUE) != A2D_SUCCESS)) {
            APPL_TRACE_ERROR("isect_src_caps A2D_ParsM24Info failed");
            return FALSE;
        }

        memset(&isect_cie, 0, sizeof(tA2D_M24_CIE));
        isect_cie.obj_type   = src_cie.obj_type   & snk_cie.obj_type   & A2D_M24_IE_OBJ_TYPE_MSK;
        isect_cie.drc        = src_cie.drc        & snk_cie.drc        & A2D_M24_IE_DRC_MSK;
        isect_cie.samp_freq1 = src_cie.samp_freq1 & snk_cie.samp_freq1 & A2D_M24_IE_SAMP_FREQ1_MSK;
        isect_cie.samp_freq2 = src_cie.samp_freq2 & snk_cie.samp_freq2 & A2D_M24_IE_SAMP_FREQ2_MSK;
        isect_cie.ch         = src_cie.ch         & snk_cie.ch         & A2D_M24_IE_CH_MSK;
        isect_cie.vbr        = src_cie.vbr        & snk_cie.vbr        & A2D_M24_IE_VBR_MSK;

        if (!isect_cie.obj_type || !isect_cie.ch ||
            (!isect_cie.samp_freq1 && !isect_cie.samp_freq2)) {
            APPL_TRACE_ERROR("isect_src_caps empty M24 intersection");
            return FALSE;
        }

        /* bit rate in capabilities is an upper bound, 0 means "not known" */
        isect_br = bta_av_m24_br_min(bta_av_m24_br_info(p_src_caps), bta_av_m24_br_info(p_snk_caps));
        isect_cie.br1 = (UINT8)((isect_br >> 16) & A2D_M24_IE_BR1_MSK);
        isect_cie.br2 = (UINT8)((isect_br >> 8)  & A2D_M24_IE_BR2_MSK);
        isect_cie.br3 = (UINT8)(isect_br         & A2D_M24_IE_BR3_MSK);

        return (A2D_BldM24Info(AVDT_MEDIA_AUDIO, &isect_cie, p_isect_caps) == A2D_SUCCESS);
    }
#endif

    default:
        APPL_TRACE_ERROR("isect_src_caps unsup_codec type: %d", codec_type);
        return FALSE;
    }
}

/*******************************************************************************
 **
 ** Function         bta_av_audio_sink_getconfig
 **
 ** Description      This callout function is executed by AV to retrieve the
 **                  desired codec and content protection configuration for the
 **                  A2DP Sink audio stream in Initiator.
 **
 **
 ** Returns          Pass or Fail for current getconfig.
 **
 *******************************************************************************/
UINT8 bta_av_audio_sink_getconfig(tBTA_AV_HNDL hndl, tBTA_AV_CODEC codec_type,
                                  UINT8 *p_codec_info, UINT8 *p_sep_info_idx, UINT8 seid, UINT8 *p_num_protect,
                                  UINT8 *p_protect_info)
{

    UINT8 result = A2D_FAIL;
    BOOLEAN supported;
    tBTA_AV_CO_PEER *p_peer;
    tBTA_AV_CO_SINK *p_src;
    UINT8 pref_cfg[AVDT_CODEC_SIZE];
    UINT8 isect_caps[AVDT_CODEC_SIZE];
    UINT8 index;

    FUNC_TRACE();

    APPL_TRACE_DEBUG("sink_getconfig handle:0x%x codec_type:%d seid:%d",
                     hndl, codec_type, seid);
    APPL_TRACE_DEBUG("num_protect:0x%02x protect_info:0x%02x%02x%02x",
                     *p_num_protect, p_protect_info[0], p_protect_info[1], p_protect_info[2]);

    /* Retrieve the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("sink_getconfig could not find peer entry");
        return A2D_FAIL;
    }

    APPL_TRACE_DEBUG("sink_getconfig peer(o=%d,n_snks=%d,n_rx_snks=%d,n_sup_snks=%d)",
                     p_peer->opened, p_peer->num_srcs, p_peer->num_rx_srcs, p_peer->num_sup_srcs);

    p_peer->num_rx_srcs++;

    /* Check if this is a supported configuration */
    supported = FALSE;
    switch (codec_type) {
    case BTA_AV_CODEC_SBC:
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    case BTA_AV_CODEC_M24:
#endif
        supported = TRUE;
        break;

    default:
        break;
    }

    if (supported) {
        /* If there is room for a new one */
        if (p_peer->num_sup_srcs < BTA_AV_CO_NUM_ELEMENTS(p_peer->srcs)) {
            p_src = &p_peer->srcs[p_peer->num_sup_srcs++];

            APPL_TRACE_DEBUG("sink_getconfig saved caps[%x:%x:%x:%x:%x:%x:%x:%x]",
                             p_codec_info[1], p_codec_info[2], p_codec_info[3],
                             p_codec_info[4], p_codec_info[5], p_codec_info[6],
                             p_codec_info[7], p_codec_info[8]);

            memcpy(p_src->codec_caps, p_codec_info, AVDT_CODEC_SIZE);
            p_src->codec_type = codec_type;
            p_src->sep_info_idx = *p_sep_info_idx;
            p_src->seid = seid;
            p_src->num_protect = *p_num_protect;
            memcpy(p_src->protect_info, p_protect_info, BTA_AV_CP_INFO_LEN);
        } else {
            APPL_TRACE_ERROR("sink_getconfig no more room for SRC info");
        }
    }

    /* If last SNK get capabilities or all supported codec caps retrieved */
    if ((p_peer->num_rx_srcs == p_peer->num_srcs) ||
            (p_peer->num_sup_srcs == BTA_AV_CO_NUM_ELEMENTS(p_peer->srcs))) {
        APPL_TRACE_DEBUG("sink_getconfig last SRC reached");

        /* Protect access to bta_av_co_cb.codec_cfg */
        osi_mutex_global_lock();

        /* Find a src that matches the codec config */
        if (bta_av_co_audio_peer_src_supports_codec(p_peer, &index)) {
            APPL_TRACE_DEBUG(" Codec Supported ");
            p_src = &p_peer->srcs[index];

            /* Build the codec configuration for this sink */
            if (bta_av_co_audio_isect_src_caps(p_src->codec_caps, isect_caps)) {
                /* Save the new configuration */
                p_peer->p_src = p_src;
                /* get preferred config from the caps supported by both peer src and local sink */
                bta_av_build_src_cfg(pref_cfg, isect_caps);
                memcpy(p_peer->codec_cfg, pref_cfg, AVDT_CODEC_SIZE);
                p_peer->cur_codec_cfg.id = p_src->codec_type;
                memcpy(p_peer->cur_codec_cfg.info, pref_cfg, AVDT_CODEC_SIZE);

                APPL_TRACE_DEBUG("sink_getconfig  p_codec_info[%x:%x:%x:%x:%x:%x:%x:%x]",
                                 p_peer->codec_cfg[1], p_peer->codec_cfg[2], p_peer->codec_cfg[3],
                                 p_peer->codec_cfg[4], p_peer->codec_cfg[5], p_peer->codec_cfg[6],
                                 p_peer->codec_cfg[7], p_peer->codec_cfg[8]);
                /* By default, no content protection */
                *p_num_protect = 0;

#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                p_peer->cp_active = FALSE;
                bta_av_co_cb.cp.active = FALSE;
#endif

                *p_sep_info_idx = p_src->sep_info_idx;
                memcpy(p_codec_info, p_peer->codec_cfg, AVDT_CODEC_SIZE);
                result =  A2D_SUCCESS;
            } else {
                APPL_TRACE_ERROR("sink_getconfig no common caps with peer src");
            }
        }
        /* Protect access to bta_av_co_cb.codec_cfg */
        osi_mutex_global_unlock();
    }
    return result;
}
/*******************************************************************************
 **
 ** Function         bta_av_co_audio_getconfig
 **
 ** Description      This callout function is executed by AV to retrieve the
 **                  desired codec and content protection configuration for the
 **                  audio stream.
 **
 **
 ** Returns          Stream codec and content protection configuration info.
 **
 *******************************************************************************/
UINT8 bta_av_co_audio_getconfig(tBTA_AV_HNDL hndl, tBTA_AV_CODEC codec_type,
                                UINT8 *p_codec_info, UINT8 *p_sep_info_idx, UINT8 seid, UINT8 *p_num_protect,
                                UINT8 *p_protect_info)

{
    UINT8 result = A2D_FAIL;
    BOOLEAN supported;
    tBTA_AV_CO_PEER *p_peer;
    tBTA_AV_CO_SINK *p_sink;
    UINT8 codec_cfg[AVDT_CODEC_SIZE];
    UINT8 index;

    FUNC_TRACE();

    /* Retrieve the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_audio_getconfig could not find peer entry");
        return A2D_FAIL;
    }

    if (p_peer->uuid_to_connect == UUID_SERVCLASS_AUDIO_SOURCE) {
        result = bta_av_audio_sink_getconfig(hndl, codec_type, p_codec_info, p_sep_info_idx,
                                             seid, p_num_protect, p_protect_info);
        return result;
    }
    APPL_TRACE_DEBUG("bta_av_co_audio_getconfig handle:0x%x codec_type:%d seid:%d",
                     hndl, codec_type, seid);
    APPL_TRACE_DEBUG("num_protect:0x%02x protect_info:0x%02x%02x%02x",
                     *p_num_protect, p_protect_info[0], p_protect_info[1], p_protect_info[2]);

    APPL_TRACE_DEBUG("bta_av_co_audio_getconfig peer(o=%d,n_snks=%d,n_rx_snks=%d,n_sup_snks=%d)",
                     p_peer->opened, p_peer->num_snks, p_peer->num_rx_snks, p_peer->num_sup_snks);

    p_peer->num_rx_snks++;

    /* Check if this is a supported configuration */
    supported = FALSE;
    switch (codec_type) {
    case BTA_AV_CODEC_SBC:
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    case BTA_AV_CODEC_M24:
#endif
        supported = TRUE;
        break;
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    case BTA_AV_CODEC_NON_A2DP:
        supported = bta_av_co_vendor_codec_registered(p_codec_info);
        if (!supported && !btc_av_vendor_info_len_ok(p_codec_info)) {
            APPL_TRACE_WARNING("peer vendor codec info ignored: too short, or longer than "
                               "BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX allows");
        }
        break;
#endif

    default:
        break;
    }

    if (supported) {
        /* If there is room for a new one */
        if (p_peer->num_sup_snks < BTA_AV_CO_NUM_ELEMENTS(p_peer->snks)) {
            p_sink = &p_peer->snks[p_peer->num_sup_snks++];

            APPL_TRACE_DEBUG("bta_av_co_audio_getconfig saved caps[%x:%x:%x:%x:%x:%x:%x:%x]",
                             p_codec_info[1], p_codec_info[2], p_codec_info[3],
                             p_codec_info[4], p_codec_info[5], p_codec_info[6],
                             p_codec_info[7], p_codec_info[8]);

            memcpy(p_sink->codec_caps, p_codec_info, AVDT_CODEC_SIZE);
            p_sink->codec_type = codec_type;
            p_sink->sep_info_idx = *p_sep_info_idx;
            p_sink->seid = seid;
            p_sink->num_protect = *p_num_protect;
            memcpy(p_sink->protect_info, p_protect_info, BTA_AV_CP_INFO_LEN);
        } else {
            APPL_TRACE_ERROR("bta_av_co_audio_getconfig no more room for SNK info");
        }
    }

    /* If last SNK get capabilities or all supported codec capa retrieved */
    if ((p_peer->num_rx_snks == p_peer->num_snks) ||
            (p_peer->num_sup_snks == BTA_AV_CO_NUM_ELEMENTS(p_peer->snks))) {
        APPL_TRACE_DEBUG("bta_av_co_audio_getconfig last sink reached");

        /* Protect access to bta_av_co_cb.codec_cfg */
        osi_mutex_global_lock();

        BOOLEAN keep_peer_cfg = FALSE;
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
        /* The vendor config the peer set runs as it is: keep it, and the peer SEP it runs on,
         * rather than the config select_cfg would choose */
        keep_peer_cfg = p_peer->acp && !p_peer->recfg_needed &&
                        (p_peer->cur_codec_cfg.id == BTC_AV_CODEC_NON_A2DP);
        if (keep_peer_cfg) {
            /* num_seps ends the capability search of an acceptor (bta_av_save_caps()) */
            *p_sep_info_idx = p_peer->num_seps;
            p_peer->p_snk = NULL;
            for (index = 0; index < p_peer->num_sup_snks; index++) {
                if (p_peer->snks[index].seid == p_peer->setconfig_seid) {
                    p_peer->p_snk = &p_peer->snks[index];
                    break;
                }
            }
            if (p_peer->p_snk != NULL) {
                memcpy(p_codec_info, p_peer->cur_codec_cfg.info, AVDT_CODEC_SIZE);
                result = A2D_SUCCESS;
            }
        }
#endif

        /* Find a sink that matches the codec config */
        if (!keep_peer_cfg && bta_av_co_audio_peer_supports_codec(p_peer, &index)) {
            /* stop fetching caps once we retrieved a supported codec */
            if (p_peer->acp) {
                *p_sep_info_idx = p_peer->num_seps;
                APPL_TRACE_EVENT("no need to fetch more SEPs");
            }

            p_sink = &p_peer->snks[index];

            /* Build the codec configuration for this sink */
            if (bta_av_co_audio_codec_build_config(p_sink->codec_caps, codec_cfg)) {
                APPL_TRACE_DEBUG("bta_av_co_audio_getconfig reconfig p_codec_info[%x:%x:%x:%x:%x:%x:%x:%x]",
                                 codec_cfg[1], codec_cfg[2], codec_cfg[3],
                                 codec_cfg[4], codec_cfg[5], codec_cfg[6],
                                 codec_cfg[7], codec_cfg[8]);

                /* Save the new configuration */
                p_peer->p_snk = p_sink;
                memcpy(p_peer->codec_cfg, codec_cfg, AVDT_CODEC_SIZE);
                p_peer->cur_codec_cfg.id = p_sink->codec_type;
                memcpy(p_peer->cur_codec_cfg.info, codec_cfg, AVDT_CODEC_SIZE);

                /* By default, no content protection */
                *p_num_protect = 0;

#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                /* Check if this sink supports SCMS */
                if (bta_av_co_audio_sink_has_scmst(p_sink)) {
                    p_peer->cp_active = TRUE;
                    bta_av_co_cb.cp.active = TRUE;
                    *p_num_protect = BTA_AV_CP_INFO_LEN;
                    memcpy(p_protect_info, bta_av_co_cp_scmst, BTA_AV_CP_INFO_LEN);
                } else {
                    p_peer->cp_active = FALSE;
                    bta_av_co_cb.cp.active = FALSE;
                }
#endif

                /* If acceptor -> reconfig otherwise reply for configuration */
                if (p_peer->acp) {
                    if (p_peer->recfg_needed) {
                        APPL_TRACE_DEBUG("bta_av_co_audio_getconfig call BTA_AvReconfig(x%x)", hndl);
                        BTA_AvReconfig(hndl, TRUE, p_sink->sep_info_idx, p_peer->codec_cfg, *p_num_protect, (UINT8 *)bta_av_co_cp_scmst);
                    }
                } else {
                    *p_sep_info_idx = p_sink->sep_info_idx;
                    memcpy(p_codec_info, p_peer->codec_cfg, AVDT_CODEC_SIZE);
                }
                result =  A2D_SUCCESS;
            }
        }
        /* Protect access to bta_av_co_cb.codec_cfg */
        osi_mutex_global_unlock();
#if (BTC_AV_SRC_INCLUDED == TRUE)
        bta_av_co_report_peer_all_snk_codec_caps(hndl);
#endif
    }
    return result;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_setconfig
 **
 ** Description      This callout function is executed by AV to set the codec and
 **                  content protection configuration of the audio stream.
 **
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_setconfig(tBTA_AV_HNDL hndl, tBTA_AV_CODEC codec_type,
                               UINT8 *p_codec_info, UINT8 seid, BD_ADDR addr, UINT8 num_protect, UINT8 *p_protect_info,
                               UINT8 t_local_sep, UINT8 avdt_handle)
{
    tBTA_AV_CO_PEER *p_peer;
    UINT8 status = A2D_SUCCESS;
    UINT8 category = A2D_SUCCESS;
    BOOLEAN recfg_needed = FALSE;
    UINT8 codec_cfg_status = A2D_SUCCESS;
#if (BTC_AV_CODEC_VENDOR_INCLUDED != TRUE)
    UNUSED(seid);
#endif
    UNUSED(addr);

    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_setconfig p_codec_info[%x:%x:%x:%x:%x:%x:%x:%x]",
                     p_codec_info[1], p_codec_info[2], p_codec_info[3],
                     p_codec_info[4], p_codec_info[5], p_codec_info[6],
                     p_codec_info[7], p_codec_info[8]);
    APPL_TRACE_DEBUG("num_protect:0x%02x protect_info:0x%02x%02x%02x",
                     num_protect, p_protect_info[0], p_protect_info[1], p_protect_info[2]);

    /* Retrieve the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_audio_setconfig could not find peer entry");

        /* Call call-in rejecting the configuration */
        bta_av_ci_setconfig(hndl, A2D_BUSY, AVDT_ASC_CODEC, 0, NULL, FALSE, avdt_handle);
        return;
    }
    APPL_TRACE_DEBUG("bta_av_co_audio_setconfig peer(o=%d,n_snks=%d,n_rx_snks=%d,n_sup_snks=%d)",
                     p_peer->opened, p_peer->num_snks, p_peer->num_rx_snks, p_peer->num_sup_snks);

    /* Sanity check: should not be opened at this point */
    if (p_peer->opened) {
        APPL_TRACE_ERROR("bta_av_co_audio_setconfig peer already in use");
        bta_av_ci_setconfig(hndl, A2D_BUSY, AVDT_ASC_CODEC, 0, NULL, FALSE, avdt_handle);
        return;
    }

#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
    if (num_protect != 0) {
        /* If CP is supported */
        if ((num_protect != 1) ||
                (bta_av_co_cp_is_scmst(p_protect_info) == FALSE)) {
            APPL_TRACE_ERROR("bta_av_co_audio_setconfig wrong CP configuration");
            status = A2D_BAD_CP_TYPE;
            category = AVDT_ASC_PROTECT;
        }
    }
#else
    /* Do not support content protection for the time being */
    if (num_protect != 0) {
        APPL_TRACE_ERROR("bta_av_co_audio_setconfig wrong CP configuration");
        status = A2D_BAD_CP_TYPE;
        category = AVDT_ASC_PROTECT;
    }
#endif
    if (status == A2D_SUCCESS) {
        /* Protect access to bta_av_co_cb.codec_cfg */
        osi_mutex_global_lock();

        if (AVDT_TSEP_SNK == t_local_sep) {
            codec_cfg_status = bta_av_co_audio_sink_supports_config(codec_type, p_codec_info);
            APPL_TRACE_DEBUG(" Peer is  A2DP SRC ");
        }
        if (AVDT_TSEP_SRC == t_local_sep) {
            codec_cfg_status = bta_av_co_audio_media_supports_config(codec_type, p_codec_info);
            APPL_TRACE_DEBUG(" Peer is A2DP SINK ");
        }
        /* Check if codec configuration is supported */
        if (codec_cfg_status == A2D_SUCCESS) {
            BOOLEAN update_shared = !bta_av_co_any_other_peer_configured(p_peer);

            /* Branch on the incoming codec, not the shared codec_cfg.id.
             * The shared id is the last SEP registered / last SetConfig and
             * would mis-label an AAC peer as SBC (or the reverse) when two
             * phones use different codecs. */
            switch (codec_type) {
            case BTA_AV_CODEC_SBC:
                if ((p_peer->cur_codec_cfg.id != BTC_AV_CODEC_SBC) ||
                        memcmp(p_codec_info, p_peer->cur_codec_cfg.info, 5)) {
                    recfg_needed = TRUE;
                } else if ((num_protect == 1) && (!bta_av_co_cb.cp.active)) {
                    recfg_needed = TRUE;
                }

                /* if remote side requests a restricted notify sinks preferred bitpool range as all other params are
                   already checked for validify */
                APPL_TRACE_EVENT("remote peer setconfig bitpool range [%d:%d]",
                                 p_codec_info[BTA_AV_CO_SBC_MIN_BITPOOL_OFF],
                                 p_codec_info[BTA_AV_CO_SBC_MAX_BITPOOL_OFF] );

                p_peer->cur_codec_cfg.id = BTC_AV_CODEC_SBC;
                memcpy(p_peer->cur_codec_cfg.info, p_codec_info, AVDT_CODEC_SIZE);
                if (update_shared) {
                    bta_av_co_cb.codec_cfg_setconfig.id = BTC_AV_CODEC_SBC;
                    memcpy(bta_av_co_cb.codec_cfg_setconfig.info, p_codec_info, AVDT_CODEC_SIZE);
                    if (AVDT_TSEP_SNK == t_local_sep) {
                        /* If Peer is SRC, and our cfg subset matches with what is requested by peer, then
                                             just accept what peer wants */
                        bta_av_co_cb.codec_cfg.id = BTC_AV_CODEC_SBC;
                        memcpy(bta_av_co_cb.codec_cfg.info, p_codec_info, AVDT_CODEC_SIZE);
                        recfg_needed = FALSE;
                    }
                } else if (AVDT_TSEP_SNK == t_local_sep) {
                    recfg_needed = FALSE;
                    APPL_TRACE_DEBUG("bta_av_co_audio_setconfig keep shared codec, peer codec %d", codec_type);
                }
                break;
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
            case BTA_AV_CODEC_M24:
                if ((p_peer->cur_codec_cfg.id != BTC_AV_CODEC_M24) ||
                        memcmp(p_codec_info, p_peer->cur_codec_cfg.info, 9)) {
                    recfg_needed = TRUE;
                } else if ((num_protect == 1) && (!bta_av_co_cb.cp.active)) {
                    recfg_needed = TRUE;
                }

                p_peer->cur_codec_cfg.id = BTC_AV_CODEC_M24;
                memcpy(p_peer->cur_codec_cfg.info, p_codec_info, AVDT_CODEC_SIZE);
                if (update_shared) {
                    bta_av_co_cb.codec_cfg_setconfig.id = BTC_AV_CODEC_M24;
                    memcpy(bta_av_co_cb.codec_cfg_setconfig.info, p_codec_info, AVDT_CODEC_SIZE);
                    if (AVDT_TSEP_SNK == t_local_sep) {
                        /* If Peer is SRC, and our cfg subset matches with what is requested by peer, then
                                             just accept what peer wants */
                        bta_av_co_cb.codec_cfg.id = BTC_AV_CODEC_M24;
                        memcpy(bta_av_co_cb.codec_cfg.info, p_codec_info, AVDT_CODEC_SIZE);
                        recfg_needed = FALSE;
                    }
                } else if (AVDT_TSEP_SNK == t_local_sep) {
                    recfg_needed = FALSE;
                    APPL_TRACE_DEBUG("bta_av_co_audio_setconfig keep shared codec, peer codec %d", codec_type);
                }
                break;
#endif

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
            case BTA_AV_CODEC_NON_A2DP:
                /* The peer's config fits a local SEP (media_supports_config) and is used as it
                 * is, unless a preferred config that differs is set. */
                if ((bta_av_co_cb.codec_pref_cfg.id == BTC_AV_CODEC_NON_A2DP) &&
                    memcmp(p_codec_info, bta_av_co_cb.codec_pref_cfg.info,
                           BTA_AV_CO_MIN(bta_av_co_cb.codec_pref_cfg.info[0] + 1, AVDT_CODEC_SIZE))) {
                    recfg_needed = TRUE;
                } else if ((num_protect == 1) && (!bta_av_co_cb.cp.active)) {
                    recfg_needed = TRUE;
                }

                /* only the element, zero-padded: it then compares equal to a config built for it */
                p_peer->cur_codec_cfg.id = BTC_AV_CODEC_NON_A2DP;
                memset(p_peer->cur_codec_cfg.info, 0, AVDT_CODEC_SIZE);
                memcpy(p_peer->cur_codec_cfg.info, p_codec_info, BTA_AV_CO_MIN(p_codec_info[0] + 1, AVDT_CODEC_SIZE));
                memcpy(p_peer->codec_cfg, p_peer->cur_codec_cfg.info, AVDT_CODEC_SIZE);
                p_peer->setconfig_seid = seid;
                if (update_shared) {
                    bta_av_co_cb.codec_cfg_setconfig = p_peer->cur_codec_cfg;
                }
                break;
#endif
            default:
                APPL_TRACE_ERROR("bta_av_co_audio_setconfig unsupported cid %d", codec_type);
                recfg_needed = TRUE;
                break;
            }
        } else {
            category = AVDT_ASC_CODEC;
            status = A2D_FAIL;
        }
        /* Protect access to bta_av_co_cb.codec_cfg */
        osi_mutex_global_unlock();
    }

    if (status != A2D_SUCCESS) {
        APPL_TRACE_DEBUG("bta_av_co_audio_setconfig reject s=%d c=%d", codec_cfg_status, category);

        /* Call call-in rejecting the configuration */
        bta_av_ci_setconfig(hndl, codec_cfg_status, category, 0, NULL, FALSE, avdt_handle);
    } else {
        /* Mark that this is an acceptor peer */
        p_peer->acp = TRUE;
        p_peer->recfg_needed = recfg_needed;

        APPL_TRACE_DEBUG("bta_av_co_audio_setconfig accept reconf=%d", recfg_needed);

        /* Call call-in accepting the configuration */
        bta_av_ci_setconfig(hndl, A2D_SUCCESS, A2D_SUCCESS, 0, NULL, recfg_needed, avdt_handle);
    }
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_open
 **
 ** Description      This function is called by AV when the audio stream connection
 **                  is opened.
 **
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_open(tBTA_AV_HNDL hndl, tBTA_AV_CODEC codec_type, UINT8 *p_codec_info,
                          UINT16 mtu)
{
    tBTA_AV_CO_PEER *p_peer;
    UNUSED(p_codec_info);

    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_open mtu:%d codec_type:%d", mtu, codec_type);

    /* Retrieve the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_audio_setconfig could not find peer entry");
    } else {
        p_peer->opened = TRUE;
        p_peer->mtu = mtu;
    }
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_close
 **
 ** Description      This function is called by AV when the audio stream connection
 **                  is closed.
 **
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_close(tBTA_AV_HNDL hndl, tBTA_AV_CODEC codec_type, UINT16 mtu)

{
    UNUSED(codec_type);
    UNUSED(mtu);

    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_close");

    bta_av_co_clear_peer(hndl);
}

/*******************************************************************************
 **
 ** Function         bta_av_co_clear_peer
 **
 ** Description      Clear the codec-coordination state of one connection.
 **
 ** Returns          Nothing
 **
 *******************************************************************************/
void bta_av_co_clear_peer(tBTA_AV_HNDL hndl)
{
    tBTA_AV_CO_PEER *p_peer;

    if (hndl == ESP_A2D_INVALID_CONN_HDL) {
        return;
    }

    osi_mutex_global_lock();

    /* Retrieve the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer) {
        /* Mark the peer closed and clean the peer info */
        memset(p_peer, 0, sizeof(*p_peer));
        p_peer->cur_codec_cfg.id = BTC_AV_CODEC_NONE;
    } else {
        APPL_TRACE_ERROR("bta_av_co_audio_close could not find peer entry");
    }

    if (!bta_av_co_any_other_peer_configured(NULL)) {
        /* reset remote preference through setconfig */
        bta_av_co_cb.codec_cfg_setconfig.id = BTC_AV_CODEC_NONE;
        /* reset local preferred media codec configuration */
        bta_av_co_cb.codec_pref_cfg.id = BTC_AV_CODEC_NONE;
#if (BTC_AV_EXT_CODEC == TRUE)
        bta_av_co_cb.cur_seid = 0;
#endif
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
        bta_av_co_cb.cp.active = FALSE;
#endif
        bta_av_co_audio_codec_reset();
    } else {
        int i;

        /* Keep the shared fallback in sync with the remaining stream */
        for (i = 0; i < BTA_AV_CO_NUM_ELEMENTS(bta_av_co_cb.peers); i++) {
            if (bta_av_co_cb.peers[i].cur_codec_cfg.id != BTC_AV_CODEC_NONE) {
                bta_av_co_cb.codec_cfg = bta_av_co_cb.peers[i].cur_codec_cfg;
                bta_av_co_cb.codec_cfg_setconfig = bta_av_co_cb.peers[i].cur_codec_cfg;
                break;
            }
        }
    }

    osi_mutex_global_unlock();
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_start
 **
 ** Description      This function is called by AV when the audio streaming data
 **                  transfer is started.
 **
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_start(tBTA_AV_HNDL hndl, tBTA_AV_CODEC codec_type,
                           UINT8 *p_codec_info, BOOLEAN *p_no_rtp_hdr)
{
    UNUSED(hndl);
#if (BTC_AV_CODEC_VENDOR_INCLUDED != TRUE)
    UNUSED(codec_type);
    UNUSED(p_codec_info);
    UNUSED(p_no_rtp_hdr);
#endif

    FUNC_TRACE();

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    /* With SCMS-T the RTP header stays, as other stacks do */
    *p_no_rtp_hdr = (codec_type == BTA_AV_CODEC_NON_A2DP) && !bta_av_co_cp_is_active() &&
                    btc_av_vendor_no_rtp_hdr(p_codec_info);
    /* the audio data path reads it from the stream's snapshot */
    btc_av_src_cfg_set_no_rtp_hdr(*p_no_rtp_hdr);
#endif

    APPL_TRACE_DEBUG("bta_av_co_audio_start");

}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_stop
 **
 ** Description      This function is called by AV when the audio streaming data
 **                  transfer is stopped.
 **
 **
 ** Returns          void
 **
 *******************************************************************************/
extern void bta_av_co_audio_stop(tBTA_AV_HNDL hndl, tBTA_AV_CODEC codec_type)
{
    UNUSED(hndl);
    UNUSED(codec_type);

    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_stop");
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_src_data_path
 **
 ** Description      This function is called to manage data transfer from
 **                  the audio codec to AVDTP.
 **
 ** Returns          Pointer to the buffer to send, NULL if no buffer to send
 **
 *******************************************************************************/
void *bta_av_co_audio_src_data_path(tBTA_AV_CODEC codec_type, UINT32 *p_len,
                                    UINT32 *p_timestamp)
{
#if BTC_AV_SRC_INCLUDED
    BT_HDR *p_buf;
    UNUSED(p_len);

    FUNC_TRACE();

    p_buf = btc_a2dp_source_audio_readbuf();
    if (p_buf != NULL) {
        switch (codec_type) {
        case BTA_AV_CODEC_SBC:
            /* In media packet SBC, the following information is available:
             * p_buf->layer_specific : number of SBC frames in the packet
             * p_buf->word[0] : timestamp
             */
            /* Retrieve the timestamp information from the media packet */
            *p_timestamp = *((UINT32 *) (p_buf + 1));

            /* Set up packet header */
            bta_av_sbc_bld_hdr(p_buf, p_buf->layer_specific);
            break;

#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE) || (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
        case BTA_AV_CODEC_M24:
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
        case BTA_AV_CODEC_NON_A2DP:
#endif
            /* the application's payload already carries the codec header */
            *p_timestamp = *((UINT32 *)(p_buf + 1));
            break;
#endif

        default:
            APPL_TRACE_ERROR("bta_av_co_audio_src_data_path Unsupported codec type (%d)", codec_type);
            break;
        }
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
        {
            UINT8 *p;
            if (bta_av_co_cp_is_active() && p_buf->offset > 0) {
                p_buf->len++;
                p_buf->offset--;
                p = (UINT8 *)(p_buf + 1) + p_buf->offset;
                *p = bta_av_co_cp_get_flag();
            }
        }
#endif
    }
    return p_buf;
#else /* BTC_AV_SRC_INCLUDED */
    return NULL;
#endif /* BTC_AV_SRC_INCLUDED */
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_drop
 **
 ** Description      An Audio packet is dropped. .
 **                  It's very likely that the connected headset with this handle
 **                  is moved far away. The implementation may want to reduce
 **                  the encoder bit rate setting to reduce the packet size.
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_drop(tBTA_AV_HNDL hndl)
{
    FUNC_TRACE();

    APPL_TRACE_ERROR("bta_av_co_audio_drop dropped: x%x", hndl);
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_delay
 **
 ** Description      This function is called by AV when the audio stream connection
 **                  needs to send the initial delay report to the connected SRC.
 **
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_delay(tBTA_AV_HNDL hndl, UINT16 delay)
{
    FUNC_TRACE();

    btc_source_report_delay_value(delay);

    APPL_TRACE_DEBUG("bta_av_co_audio_delay handle: x%x, delay:0x%x", hndl, delay);
}



/*******************************************************************************
 **
 ** Function         bta_av_co_audio_codec_build_config
 **
 ** Description      Build the codec configuration
 **
 ** Returns          TRUE if the codec was built successfully, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_codec_build_config(const UINT8 *p_codec_caps, UINT8 *p_codec_cfg)
{
    FUNC_TRACE();

    memset(p_codec_cfg, 0, AVDT_CODEC_SIZE);

    switch (bta_av_co_cb.codec_cfg.id) {
    case BTC_AV_CODEC_SBC:
        /*  only copy the relevant portions for this codec to avoid issues when
            comparing codec configs covering larger codec sets than SBC (7 bytes) */
        memcpy(p_codec_cfg, bta_av_co_cb.codec_cfg.info, BTA_AV_CO_SBC_MAX_BITPOOL_OFF + 1);

        /* Update the bit pool boundaries with the codec capabilities */
        p_codec_cfg[BTA_AV_CO_SBC_MIN_BITPOOL_OFF] = BTA_AV_CO_MAX(p_codec_caps[BTA_AV_CO_SBC_MIN_BITPOOL_OFF], p_codec_cfg[BTA_AV_CO_SBC_MIN_BITPOOL_OFF]);
        p_codec_cfg[BTA_AV_CO_SBC_MAX_BITPOOL_OFF] = BTA_AV_CO_MIN(p_codec_caps[BTA_AV_CO_SBC_MAX_BITPOOL_OFF], p_codec_cfg[BTA_AV_CO_SBC_MAX_BITPOOL_OFF]);

        APPL_TRACE_EVENT("bta_av_co_audio_codec_build_config : bitpool min %d, max %d",
                         p_codec_cfg[BTA_AV_CO_SBC_MIN_BITPOOL_OFF],
                         p_codec_cfg[BTA_AV_CO_SBC_MAX_BITPOOL_OFF]);
        break;
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    case BTC_AV_CODEC_M24: {
        UINT32 cfg_bit_rate;
        UINT32 cap_bit_rate;
        UINT32 nego_bit_rate;

        /* LOSC(1) + media(1) + codec(1) + CIE(6) = 9 octets */
        memcpy(p_codec_cfg, bta_av_co_cb.codec_cfg.info, BTA_AV_CO_M24_INFO_LEN);

        cfg_bit_rate = bta_av_m24_br_info(p_codec_cfg);
        cap_bit_rate = bta_av_m24_br_info(p_codec_caps);
        /* Bit rate 0 means "not known" per A2DP; do not treat it as min=0. */
        nego_bit_rate = bta_av_m24_br_min(cfg_bit_rate, cap_bit_rate);

        bta_av_m24_set_br_info(p_codec_cfg, nego_bit_rate);
        p_codec_cfg[BTA_AV_CO_M24_VBR_BR1_OFF] &= (p_codec_caps[BTA_AV_CO_M24_VBR_BR1_OFF] & A2D_M24_IE_VBR_MSK) | ~A2D_M24_IE_VBR_MSK;

        APPL_TRACE_EVENT("bta_av_co_audio_codec_build_config bit rate: %u(cfg_br: %u/cap_br: %u, nego: %u)",
                         bta_av_m24_br_info(p_codec_cfg), cfg_bit_rate, cap_bit_rate, nego_bit_rate);
        break;
    }
#endif

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    case BTC_AV_CODEC_NON_A2DP:
        /* start from the current config; the application's select_cfg may refine it for these caps */
        memcpy(p_codec_cfg, bta_av_co_cb.codec_cfg.info, AVDT_CODEC_SIZE);
        if (!btc_av_vendor_select_cfg(bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].info, p_codec_caps,
                                      p_codec_cfg)) {
            return FALSE;
        }
        break;
#endif
    default:
        APPL_TRACE_ERROR("bta_av_co_audio_codec_build_config: unsupported codec id %d", bta_av_co_cb.codec_cfg.id);
        return FALSE;
        break;
    }
    return TRUE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_codec_cfg_matches_caps
 **
 ** Description      Check if a codec config matches a codec capabilities
 **
 ** Returns          TRUE if it codec config is supported, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_codec_cfg_matches_caps(UINT8 codec_id, const UINT8 *p_codec_caps, const UINT8 *p_codec_cfg)
{
    FUNC_TRACE();

    switch (codec_id) {
    case BTC_AV_CODEC_SBC:

        APPL_TRACE_EVENT("bta_av_co_audio_codec_cfg_matches_caps : min %d/%d max %d/%d",
                         p_codec_caps[BTA_AV_CO_SBC_MIN_BITPOOL_OFF],
                         p_codec_cfg[BTA_AV_CO_SBC_MIN_BITPOOL_OFF],
                         p_codec_caps[BTA_AV_CO_SBC_MAX_BITPOOL_OFF],
                         p_codec_cfg[BTA_AV_CO_SBC_MAX_BITPOOL_OFF]);

        /* Must match all items exactly except bitpool boundaries which can be adjusted */
        if ((~p_codec_caps[BTA_AV_CO_SBC_FREQ_CHAN_OFF] & p_codec_cfg[BTA_AV_CO_SBC_FREQ_CHAN_OFF]) ||
            (~p_codec_caps[BTA_AV_CO_SBC_BLOCK_BAND_OFF] & p_codec_cfg[BTA_AV_CO_SBC_BLOCK_BAND_OFF])) {
            APPL_TRACE_EVENT("FALSE %x %x %x %x",
                             p_codec_caps[BTA_AV_CO_SBC_FREQ_CHAN_OFF],
                             p_codec_cfg[BTA_AV_CO_SBC_FREQ_CHAN_OFF],
                             p_codec_caps[BTA_AV_CO_SBC_BLOCK_BAND_OFF],
                             p_codec_cfg[BTA_AV_CO_SBC_BLOCK_BAND_OFF]);
            return FALSE;
        }
        break;

#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    case BTC_AV_CODEC_M24: {

        APPL_TRACE_EVENT("bta_av_co_audio_codec_cfg_matches_caps bit rate: cap/cfg %u/%u",
                         bta_av_m24_br_info(p_codec_caps), bta_av_m24_br_info(p_codec_cfg));

        if ((~p_codec_caps[BTA_AV_CO_M24_OBJ_DRC_OFF]    & p_codec_cfg[BTA_AV_CO_M24_OBJ_DRC_OFF])    ||
            (~p_codec_caps[BTA_AV_CO_M24_SAMP_FREQ1_OFF] & p_codec_cfg[BTA_AV_CO_M24_SAMP_FREQ1_OFF]) ||
            (~p_codec_caps[BTA_AV_CO_M24_FREQ2_CHAN_OFF] & p_codec_cfg[BTA_AV_CO_M24_FREQ2_CHAN_OFF])) {
            return FALSE;
        }
        break;
    }
#endif

#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    case BTC_AV_CODEC_NON_A2DP: {
        /* the peer SEP fits if a config for it can be chosen from the current one */
        UINT8 cfg[AVDT_CODEC_SIZE];

        memcpy(cfg, p_codec_cfg, AVDT_CODEC_SIZE);
        if (!btc_av_vendor_select_cfg(bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].info, p_codec_caps, cfg)) {
            return FALSE;
        }
        break;
    }
#endif
    default:
        APPL_TRACE_ERROR("bta_av_co_audio_codec_cfg_matches_caps: unsupported codec id %d", codec_id);
        return FALSE;
        break;
    }
    APPL_TRACE_EVENT("TRUE");

    return TRUE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_codec_match
 **
 ** Description      Check if a codec capabilities supports the codec config
 **
 ** Returns          TRUE if the connection supports this codec, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_codec_match(const UINT8 *p_codec_caps)
{
    FUNC_TRACE();

    return bta_av_co_audio_codec_cfg_matches_caps(bta_av_co_cb.codec_cfg.id, p_codec_caps, bta_av_co_cb.codec_cfg.info);
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_peer_reset_config
 **
 ** Description      Reset the peer codec configuration
 **
 ** Returns          Nothing
 **
 *******************************************************************************/
static void bta_av_co_audio_peer_reset_config(tBTA_AV_CO_PEER *p_peer)
{
    FUNC_TRACE();

    /* Indicate that there is no currently selected sink */
    p_peer->p_snk = NULL;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_cp_is_scmst
 **
 ** Description      Check if a content protection service is SCMS-T
 **
 ** Returns          TRUE if this CP is SCMS-T, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_cp_is_scmst(const UINT8 *p_protectinfo)
{
    UINT16 cp_id;
    FUNC_TRACE();

    if (*p_protectinfo >= BTA_AV_CP_LOSC) {
        p_protectinfo++;
        STREAM_TO_UINT16(cp_id, p_protectinfo);
        if (cp_id == BTA_AV_CP_SCMS_T_ID) {
            APPL_TRACE_DEBUG("bta_av_co_cp_is_scmst: SCMS-T found");
            return TRUE;
        }
    }

    return FALSE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_sink_has_scmst
 **
 ** Description      Check if a sink supports SCMS-T
 **
 ** Returns          TRUE if the sink supports this CP, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_sink_has_scmst(const tBTA_AV_CO_SINK *p_sink)
{
    UINT8 index;
    const UINT8 *p;
    FUNC_TRACE();

    /* Check if sink supports SCMS-T */
    index = p_sink->num_protect;
    p = &p_sink->protect_info[0];

    while (index) {
        if (bta_av_co_cp_is_scmst(p)) {
            return TRUE;
        }
        /* Move to the next SC */
        p += *p + 1;
        /* Decrement the SC counter */
        index--;
    }
    APPL_TRACE_DEBUG("bta_av_co_audio_sink_has_scmst: SCMS-T not found");
    return FALSE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_sink_supports_cp
 **
 ** Description      Check if a sink supports the current content protection
 **
 ** Returns          TRUE if the sink supports this CP, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_sink_supports_cp(const tBTA_AV_CO_SINK *p_sink)
{
    FUNC_TRACE();

    /* Check if content protection is enabled for this stream */
    if (bta_av_co_cp_get_flag() != BTA_AV_CP_SCMS_COPY_FREE) {
        return bta_av_co_audio_sink_has_scmst(p_sink);
    } else {
        APPL_TRACE_DEBUG("bta_av_co_audio_sink_supports_cp: not required");
        return TRUE;
    }
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_peer_supports_codec
 **
 ** Description      Check if a connection supports the codec config
 **
 ** Returns          TRUE if the connection supports this codec, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_peer_supports_codec(tBTA_AV_CO_PEER *p_peer, UINT8 *p_snk_index)
{
    int index;
    FUNC_TRACE();

#if (BTC_AV_EXT_CODEC == TRUE)
    while (bta_av_co_cb.cur_seid < BTA_AV_MAX_SEPS) {
#endif
        for (index = 0; index < p_peer->num_sup_snks; index++) {
            if (p_peer->snks[index].codec_type == bta_av_co_cb.codec_cfg.id) {
                switch (bta_av_co_cb.codec_cfg.id) {
                case BTC_AV_CODEC_SBC:
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
                case BTC_AV_CODEC_M24:
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
                case BTC_AV_CODEC_NON_A2DP:  /* cfg_matches_caps also checks vendor/codec ID */
#endif
                    if (p_snk_index) {
                        *p_snk_index = index;
                    }
                    if (bta_av_co_audio_codec_match(p_peer->snks[index].codec_caps)) {
                        return TRUE;
                    }
                    break;

                default:
                    APPL_TRACE_ERROR("bta_av_co_audio_peer_supports_codec: unsupported codec id %d", bta_av_co_cb.codec_cfg.id);
                    return FALSE;
                    break;
                }
            }
        }
#if (BTC_AV_EXT_CODEC == TRUE)
        if (bta_av_co_cb.cur_seid + 1 >= BTA_AV_MAX_SEPS) {
            bta_av_co_cb.cur_seid = 0;
            bta_av_co_audio_codec_reset();
            return FALSE;
        } else {
            bta_av_co_cb.cur_seid++;
            bta_av_co_audio_codec_reset();
        }
    }
#endif
    return FALSE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_peer_src_supports_codec
 **
 ** Description      Check if a peer acting as src supports codec config
 **
 ** Returns          TRUE if the connection supports this codec, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_peer_src_supports_codec(tBTA_AV_CO_PEER *p_peer, UINT8 *p_src_index)
{
    int index;
    FUNC_TRACE();

#if (BTC_AV_EXT_CODEC == TRUE)
    while (bta_av_co_cb.cur_seid < BTA_AV_MAX_SEPS) {
        bta_av_co_audio_codec_reset();
        for (index = 0; index < p_peer->num_sup_srcs; index++) {
            if (p_peer->srcs[index].codec_type == bta_av_co_cb.codec_cfg.id) {
                switch (bta_av_co_cb.codec_cfg.id) {
                case BTC_AV_CODEC_SBC: {
                    tA2D_SBC_CIE sbc_cap_cie;
                    if (p_src_index) {
                        *p_src_index = index;
                    }
                    if (A2D_ParsSbcInfo(&sbc_cap_cie, bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].info, TRUE) != A2D_SUCCESS) {
                        APPL_TRACE_ERROR("peer_src_supports_codec ParsSbcInfo failed");
                        return FALSE;
                    }
                    if (0 ==  bta_av_sbc_cfg_matches_cap((UINT8 *)p_peer->srcs[index].codec_caps, &sbc_cap_cie)) {
                        return TRUE;
                    }
                    break;
                }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
                case BTC_AV_CODEC_M24: {
                    tA2D_M24_CIE m24_cap_cie;
                    if (p_src_index) {
                        *p_src_index = index;
                    }
                    if (A2D_ParsM24Info(&m24_cap_cie, bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].info, TRUE) != A2D_SUCCESS) {
                        APPL_TRACE_ERROR("peer_src_supports_codec ParsM24Info failed");
                        return FALSE;
                    }

                    if (bta_av_m24_cap_matches_cap(p_peer->srcs[index].codec_caps, bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].info) == A2D_SUCCESS) {
                        return TRUE;
                    }
                    break;
                }
#endif

                default:
                    APPL_TRACE_ERROR("peer_src_supports_codec: unsupported codec id %d",
                                     bta_av_co_cb.codec_cfg.id);
                    return FALSE;
                    break;
                }
            }
        }
        bta_av_co_cb.cur_seid++;
    }
    bta_av_co_cb.cur_seid = 0;
    bta_av_co_audio_codec_reset();
    return FALSE;
#else
    for (index = 0; index < p_peer->num_sup_srcs; index++) {
        if (p_peer->srcs[index].codec_type == bta_av_co_cb.codec_cfg.id) {
            switch (bta_av_co_cb.codec_cfg.id) {
            case BTC_AV_CODEC_SBC:
                if (p_src_index) {
                    *p_src_index = index;
                }
                if (0 ==  bta_av_sbc_cfg_matches_cap((UINT8 *)p_peer->srcs[index].codec_caps,
                                                        (tA2D_SBC_CIE *)&bta_av_co_sbc_sink_caps)) {
                    return TRUE;
                }
                break;

            default:
                APPL_TRACE_ERROR("peer_src_supports_codec: unsupported codec id %d",
                                 bta_av_co_cb.codec_cfg.id);
                return FALSE;
                break;
            }
        }
    }
#endif
    return FALSE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_sink_supports_config
 **
 ** Description      Check if the media source supports a given configuration
 **
 ** Returns          TRUE if the media source supports this config, FALSE otherwise
 **
 *******************************************************************************/
static UINT8 bta_av_co_audio_sink_supports_config(UINT8 codec_type, const UINT8 *p_codec_cfg)
{
    FUNC_TRACE();
    UINT8 status = A2D_BAD_CODEC_TYPE;
#if (BTC_AV_EXT_CODEC == TRUE)
    UINT8 index;
#endif

    switch (codec_type) {
    case BTA_AV_CODEC_SBC:
#if (BTC_AV_EXT_CODEC == TRUE)
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            if (bta_av_co_cb.codec_caps[index].id == BTA_AV_CODEC_SBC) {
                status = bta_av_sbc_cfg_in_external_codec_cap((UINT8 *)p_codec_cfg, (UINT8 *)bta_av_co_cb.codec_caps[index].info);
                if (status == A2D_SUCCESS) {
                    bta_av_co_audio_select_seid_if_unshared(index);
                    return status;
                }
            }
        }
#else
        status = bta_av_sbc_cfg_in_cap((UINT8 *)p_codec_cfg, (tA2D_SBC_CIE *)&bta_av_co_sbc_sink_caps);
#endif
        break;
    case BTA_AV_CODEC_M24:
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            if (bta_av_co_cb.codec_caps[index].id == BTA_AV_CODEC_M24) {
                status = bta_av_m24_cfg_in_external_codec_cap((UINT8 *)p_codec_cfg, (UINT8 *)bta_av_co_cb.codec_caps[index].info);
                if (status == A2D_SUCCESS) {
                    bta_av_co_audio_select_seid_if_unshared(index);
                    return status;
                }
            }
        }
#else
        status = A2D_NS_CODEC_TYPE;
#endif
        break;
    case BTA_AV_CODEC_M12:
    case BTA_AV_CODEC_ATRAC:
        status = A2D_NS_CODEC_TYPE;
        APPL_TRACE_ERROR("bta_av_co_audio_sink_supports_config unsupported codec type %d", codec_type);
        break;
    default:
        APPL_TRACE_ERROR("bta_av_co_audio_sink_supports_config invalid codec type %d", codec_type);
        break;
    }
    return status;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_media_supports_config
 **
 ** Description      Check if the media sink supports a given configuration
 **
 ** Returns          TRUE if the media source supports this config, FALSE otherwise
 **
 *******************************************************************************/
static UINT8 bta_av_co_audio_media_supports_config(UINT8 codec_type, const UINT8 *p_codec_cfg)
{
    FUNC_TRACE();
    UINT8 status = A2D_BAD_CODEC_TYPE;
#if (BTC_AV_EXT_CODEC == TRUE)
    UINT8 index;
#endif

    switch (codec_type) {
    case BTA_AV_CODEC_SBC:
#if (BTC_AV_EXT_CODEC == TRUE)
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            if (bta_av_co_cb.codec_caps[index].id == BTA_AV_CODEC_SBC) {
                status = bta_av_sbc_cfg_in_external_codec_cap((UINT8 *)p_codec_cfg, (UINT8 *)bta_av_co_cb.codec_caps[index].info);
                if (status == A2D_SUCCESS) {
                    bta_av_co_audio_select_seid_if_unshared(index);
                    break;
                }
            }
        }
#else
        status = bta_av_sbc_cfg_in_cap((UINT8 *)p_codec_cfg, (tA2D_SBC_CIE *)&bta_av_co_sbc_caps);
#endif
        break;
    case BTA_AV_CODEC_M24:
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            if (bta_av_co_cb.codec_caps[index].id == BTA_AV_CODEC_M24) {
                status = bta_av_m24_cfg_in_external_codec_cap((UINT8 *)p_codec_cfg, (UINT8 *)bta_av_co_cb.codec_caps[index].info);
                if (status == A2D_SUCCESS) {
                    bta_av_co_audio_select_seid_if_unshared(index);
                    break;
                }
            }
        }
#else
        status = A2D_NS_CODEC_TYPE;
#endif
        break;
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    case BTA_AV_CODEC_NON_A2DP:
        status = A2D_NS_CODEC_TYPE;
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            if (bta_av_co_cb.codec_caps[index].id == BTC_AV_CODEC_NON_A2DP &&
                btc_av_vendor_cfg_in_caps(bta_av_co_cb.codec_caps[index].info, p_codec_cfg)) {
                status = A2D_SUCCESS;
                bta_av_co_audio_select_seid_if_unshared(index);
                break;
            }
        }
        break;
#endif
    case BTA_AV_CODEC_M12:
    case BTA_AV_CODEC_ATRAC:
        status = A2D_NS_CODEC_TYPE;
        APPL_TRACE_ERROR("bta_av_co_audio_media_supports_config unsupported codec type %d", codec_type);
        break;
    default:
        APPL_TRACE_ERROR("bta_av_co_audio_media_supports_config invalid codec type %d", codec_type);
        break;
    }
    return status;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_src_supports_pref_cfg
 **
 ** Description      Check if the media source codec capability supports the preferred configuration
 **
 ** Returns          TRUE if the media source supports preferred config, FALSE otherwise
 **
 *******************************************************************************/
static BOOLEAN bta_av_co_audio_src_supports_pref_cfg(void)
{
#if (BTC_AV_EXT_CODEC == TRUE)
    UINT8 index;
    UINT8 status = A2D_FAIL;
    for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
        if (bta_av_co_cb.codec_pref_cfg.id != bta_av_co_cb.codec_caps[index].id) {
            continue;
        }
        switch (bta_av_co_cb.codec_pref_cfg.id) {
            case BTC_AV_CODEC_SBC:
                status = bta_av_sbc_cfg_in_external_codec_cap((UINT8 *)&bta_av_co_cb.codec_pref_cfg.info,
                                                              (UINT8 *)&bta_av_co_cb.codec_caps[index].info);
                break;
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
            case BTC_AV_CODEC_M24:
                status = bta_av_m24_cfg_in_external_codec_cap((UINT8 *)&bta_av_co_cb.codec_pref_cfg.info,
                                                              (UINT8 *)&bta_av_co_cb.codec_caps[index].info);
                break;
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
            case BTC_AV_CODEC_NON_A2DP:
                status = btc_av_vendor_cfg_in_caps(bta_av_co_cb.codec_caps[index].info,
                                                   bta_av_co_cb.codec_pref_cfg.info) ? A2D_SUCCESS : A2D_FAIL;
                break;
#endif

            default:
                return FALSE;
        }
        if (status == A2D_SUCCESS) {
            bta_av_co_cb.cur_seid = index;
            return TRUE;
        }
    }
    return FALSE;
#else
    return (bta_av_co_cb.codec_pref_cfg.id == BTC_AV_CODEC_SBC &&
            bta_av_sbc_cfg_in_cap((UINT8 *)&bta_av_co_cb.codec_pref_cfg.info,
                                  (tA2D_SBC_CIE *)&bta_av_co_sbc_caps) == A2D_SUCCESS);
#endif
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_codec_supported
 **
 ** Description      Check if all opened connections are compatible with a codec
 **                  configuration and content protection
 **
 ** Returns          TRUE if all opened devices support this codec, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_audio_codec_supported(tBTC_AV_STATUS *p_status)
{
    UINT8 index;
    UINT8 snk_index;
    tBTA_AV_CO_PEER *p_peer;
    tBTA_AV_CO_SINK *p_sink;
    UINT8 codec_cfg[AVDT_CODEC_SIZE];
    UINT8 num_protect = 0;
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
    BOOLEAN cp_active;
#endif

    FUNC_TRACE();

    APPL_TRACE_DEBUG("bta_av_co_audio_codec_supported");

    /* Check AV feeding is supported */
    *p_status = BTC_ERROR_SRV_AV_FEEDING_NOT_SUPPORTED;

    for (index = 0; index < BTA_AV_CO_NUM_ELEMENTS(bta_av_co_cb.peers); index++) {
        p_peer = &bta_av_co_cb.peers[index];
        if (p_peer->opened) {
            if (bta_av_co_audio_peer_supports_codec(p_peer, &snk_index)) {
                p_sink = &p_peer->snks[snk_index];

                /* Check that this sink is compatible with the CP */
                if (!bta_av_co_audio_sink_supports_cp(p_sink)) {
                    APPL_TRACE_DEBUG("bta_av_co_audio_codec_supported sink %d of peer %d doesn't support cp",
                                     snk_index, index);
                    *p_status = BTC_ERROR_SRV_AV_CP_NOT_SUPPORTED;
                    return FALSE;
                }

                /* Build the codec configuration for this sink */
                if (bta_av_co_audio_codec_build_config(p_sink->codec_caps, codec_cfg)) {
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                    /* Check if this sink supports SCMS */
                    cp_active = bta_av_co_audio_sink_has_scmst(p_sink);
#endif
                    /* Check if this is a new configuration (new sink or new config) */
                    if ((p_sink != p_peer->p_snk) ||
                            (memcmp(codec_cfg, p_peer->codec_cfg, AVDT_CODEC_SIZE))
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                            || (p_peer->cp_active != cp_active)
#endif
                       ) {
                        /* Save the new configuration */
                        p_peer->p_snk = p_sink;
                        memcpy(p_peer->codec_cfg, codec_cfg, AVDT_CODEC_SIZE);
                        p_peer->cur_codec_cfg.id = bta_av_co_cb.codec_cfg.id;
                        memcpy(p_peer->cur_codec_cfg.info, codec_cfg, AVDT_CODEC_SIZE);
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                        p_peer->cp_active = cp_active;
                        if (p_peer->cp_active) {
                            bta_av_co_cb.cp.active = TRUE;
                            num_protect = BTA_AV_CP_INFO_LEN;
                        } else {
                            bta_av_co_cb.cp.active = FALSE;
                        }
#endif
                        APPL_TRACE_DEBUG("bta_av_co_audio_codec_supported call BTA_AvReconfig(x%x)", BTA_AV_CO_AUDIO_INDX_TO_HNDL(index));
                        BTA_AvReconfig(BTA_AV_CO_AUDIO_INDX_TO_HNDL(index), TRUE, p_sink->sep_info_idx,
                                       p_peer->codec_cfg, num_protect, (UINT8 *)bta_av_co_cp_scmst);
                    }
                }
            } else {
                APPL_TRACE_DEBUG("bta_av_co_audio_codec_supported index %d doesn't support codec", index);
                return FALSE;
            }
        }
    }

    *p_status = BTC_AV_SUCCESS;
    return TRUE;
}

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
BOOLEAN bta_av_co_audio_set_pref_mcc(tBTA_AV_HNDL hndl, tBTC_AV_CODEC_INFO *pref_mcc)
{
#if (BTC_AV_SRC_INCLUDED == TRUE)
    tBTA_AV_CO_PEER *p_peer;
    tBTA_AV_CO_SINK *p_sink;
    UINT8 codec_cfg[AVDT_CODEC_SIZE];
    UINT8 num_protect = 0;
    UINT8 snk_index;
    BOOLEAN pref_cfg_supported = FALSE;
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
    BOOLEAN cp_active;
#endif

    if (pref_mcc) {
        bta_av_co_cb.codec_pref_cfg.id = pref_mcc->id;
        memcpy(bta_av_co_cb.codec_pref_cfg.info, pref_mcc->info, AVDT_CODEC_SIZE);
        pref_cfg_supported = bta_av_co_audio_src_supports_pref_cfg();

        if (pref_cfg_supported) {
            /* Retrieve the peer info for the specified handle */
            p_peer = bta_av_co_get_peer(hndl);
            if (p_peer == NULL) {
                APPL_TRACE_ERROR("bta_av_co_audio_set_pref_mcc could not find peer entry for handle 0x%x", hndl);
                bta_av_co_cb.codec_pref_cfg.id = BTC_AV_CODEC_NONE;
                memset(bta_av_co_cb.codec_pref_cfg.info, 0, AVDT_CODEC_SIZE);
                return FALSE;
            }

            if (!p_peer->opened) {
                APPL_TRACE_WARNING("bta_av_co_audio_set_pref_mcc connection 0x%x is not opened", hndl);
                bta_av_co_cb.codec_pref_cfg.id = BTC_AV_CODEC_NONE;
                memset(bta_av_co_cb.codec_pref_cfg.info, 0, AVDT_CODEC_SIZE);
                return FALSE;
            }

            /* Update the current codec configuration */
            bta_av_co_audio_codec_reset();

            /* Protect access to bta_av_co_cb.codec_cfg */
            osi_mutex_global_lock();

            /* Try to use the currently selected sink first. */
            if (p_peer->p_snk != NULL &&
                p_peer->p_snk->codec_type == bta_av_co_cb.codec_cfg.id &&
                bta_av_co_audio_codec_match(p_peer->p_snk->codec_caps)) {
                /* Current sink supports the new preferred config, use it */
                p_sink = p_peer->p_snk;
            } else if (bta_av_co_audio_peer_supports_codec(p_peer, &snk_index)) {
                /* Current sink doesn't support, find another one that does */
                p_sink = &p_peer->snks[snk_index];
                /* Check that this sink is compatible with the CP */
                if (!bta_av_co_audio_sink_supports_cp(p_sink)) {
                    APPL_TRACE_DEBUG("bta_av_co_audio_set_pref_mcc connection 0x%x sink %d doesn't support cp", hndl, snk_index);
                    osi_mutex_global_unlock();
                    bta_av_co_audio_clear_pref_mcc(hndl);
                    return FALSE;
                }
            } else {
                /* No sink supports the new preferred config */
                APPL_TRACE_DEBUG("bta_av_co_audio_set_pref_mcc connection 0x%x has no sink supporting preferred config", hndl);
                osi_mutex_global_unlock();
                bta_av_co_audio_clear_pref_mcc(hndl);
                return FALSE;
            }

            /* Build the codec configuration for this sink */
            if (bta_av_co_audio_codec_build_config(p_sink->codec_caps, codec_cfg)) {
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                cp_active = bta_av_co_audio_sink_has_scmst(p_sink);
#endif
                /* Check if configuration actually changed:
                 * 1. Sink changed
                 * 2. Codec configuration changed
                 * 3. CP state changed (if applicable)
                 */
                if (p_sink != p_peer->p_snk || memcmp(codec_cfg, p_peer->codec_cfg, AVDT_CODEC_SIZE)
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                    || (p_peer->cp_active != cp_active)
#endif
                    ) {
                    /* Update peer configuration with the new codec config based on preferred config. */
                    p_peer->p_snk = p_sink;
                    memcpy(p_peer->codec_cfg, codec_cfg, AVDT_CODEC_SIZE);
                    p_peer->cur_codec_cfg.id = bta_av_co_cb.codec_cfg.id;
                    memcpy(p_peer->cur_codec_cfg.info, codec_cfg, AVDT_CODEC_SIZE);
#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
                    p_peer->cp_active = cp_active;
                    bta_av_co_cb.cp.active = cp_active;
                    if (cp_active) {
                        num_protect = BTA_AV_CP_INFO_LEN;
                    }
#endif
                    /* Reconfigure the connection to apply preferred codec configuration.
                     * This is an asynchronous operation. Success/failure will be reported
                     * via BTA_AV_RECONFIG_EVT. */
                    APPL_TRACE_DEBUG("bta_av_co_audio_set_pref_mcc call BTA_AvReconfig(0x%x) to apply preferred config", hndl);
                    p_peer->pref_mcc_reconfig_initiated = TRUE;
                    BTA_AvReconfig(hndl, TRUE, p_sink->sep_info_idx, p_peer->codec_cfg, num_protect, (UINT8 *)bta_av_co_cp_scmst);
                } else {
                    /* Configuration hasn't changed, no need to reconfigure. */
                    APPL_TRACE_DEBUG("bta_av_co_audio_set_pref_mcc no change, hndl:0x%x", hndl);
                    p_peer->pref_mcc_reconfig_initiated = FALSE;
                    osi_mutex_global_unlock();
                    /* Return TRUE to indicate preferred config is set. */
                    return TRUE;
                }
            } else {
                APPL_TRACE_ERROR("bta_av_co_audio_set_pref_mcc build cfg failed, hndl:0x%x", hndl);
                osi_mutex_global_unlock();
                bta_av_co_audio_clear_pref_mcc(hndl);
                return FALSE;
            }

            osi_mutex_global_unlock();
        }

        return pref_cfg_supported;
    } else {
        APPL_TRACE_ERROR("bta_av_co_audio_set_pref_mcc pref_mcc NULL");
        return FALSE;
    }
#else
    UNUSED(hndl);
    UNUSED(pref_mcc);
    return FALSE;
#endif /* BTC_AV_SRC_INCLUDED == TRUE */
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_clear_pref_mcc
 **
 ** Description      Clear the preferred codec configuration
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_clear_pref_mcc(tBTA_AV_HNDL hndl)
{
    UNUSED(hndl);
#if (BTC_AV_SRC_INCLUDED == TRUE)
    bta_av_co_cb.codec_pref_cfg.id = BTC_AV_CODEC_NONE;
    memset(bta_av_co_cb.codec_pref_cfg.info, 0, AVDT_CODEC_SIZE);
    /* reset codec configuration */
    bta_av_co_audio_codec_reset();
#endif
}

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
BOOLEAN bta_av_co_audio_pref_mcc_reconfig_initiated(tBTA_AV_HNDL hndl)
{
#if (BTC_AV_SRC_INCLUDED == TRUE)
    tBTA_AV_CO_PEER *p_peer;

    /* Retrieve the peer info for the specified handle */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL || !p_peer->opened) {
        return FALSE;
    }

    return p_peer->pref_mcc_reconfig_initiated;
#else
    UNUSED(hndl);
    return FALSE;
#endif /* BTC_AV_SRC_INCLUDED == TRUE */
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_pref_mcc_reconfig_clear
 **
 ** Description      Clear the pref_mcc_reconfig_initiated flag. This should be
 **                  called after processing a BTA_AV_RECONFIG_EVT for preferred
 **                  codec config change.
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_pref_mcc_reconfig_clear(tBTA_AV_HNDL hndl)
{
#if (BTC_AV_SRC_INCLUDED == TRUE)
    tBTA_AV_CO_PEER *p_peer;

    /* Retrieve the peer info for the specified handle */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer != NULL) {
        p_peer->pref_mcc_reconfig_initiated = FALSE;
    }
#else
    UNUSED(hndl);
#endif /* BTC_AV_SRC_INCLUDED == TRUE */
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_codec_reset
 **
 ** Description      Reset the current codec configuration
 **
 ** Returns          void
 **
 *******************************************************************************/
void bta_av_co_audio_codec_reset(void)
{
    BOOLEAN pref_cfg_supported;

    osi_mutex_global_lock();
    FUNC_TRACE();

    pref_cfg_supported = FALSE;
#if (BTC_AV_SRC_INCLUDED == TRUE)
    switch (bta_av_co_cb.codec_pref_cfg.id) {
    case BTC_AV_CODEC_NONE: {
        APPL_TRACE_DEBUG("bta_av_co_audio_codec_reset preferred codec configuration is not set");
        break;
    }
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
    case BTC_AV_CODEC_M24:
#endif
#if (BTC_AV_CODEC_VENDOR_INCLUDED == TRUE)
    case BTC_AV_CODEC_NON_A2DP:
#endif
    case BTC_AV_CODEC_SBC: {
        if (bta_av_co_audio_src_supports_pref_cfg()) {
            pref_cfg_supported = TRUE;
        } else {
            APPL_TRACE_ERROR("bta_av_co_audio_codec_reset unsupported pref cfg");
        }
        break;
    }

    default:
        APPL_TRACE_ERROR("bta_av_co_audio_codec_reset bad pref cfg id %d", bta_av_co_cb.codec_pref_cfg.id);
        break;
    }
#endif

    if (pref_cfg_supported) {
        bta_av_co_cb.codec_cfg = bta_av_co_cb.codec_pref_cfg;
    } else {
#if (BTC_AV_EXT_CODEC == TRUE)
        if (bta_av_co_cb.cur_seid >= BTA_AV_MAX_SEPS) {
            APPL_TRACE_WARNING("bta_av_co_audio_codec_reset OOB cur_seid: %d", bta_av_co_cb.cur_seid);
            bta_av_co_cb.cur_seid = 0;
        }
        bta_av_co_cb.codec_cfg.id = bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].id;
        bta_av_build_src_cfg(bta_av_co_cb.codec_cfg.info, bta_av_co_cb.codec_caps[bta_av_co_cb.cur_seid].info);
#else
        /* Reset the current configuration to SBC */
        bta_av_co_cb.codec_cfg.id = BTC_AV_CODEC_SBC;
        if (A2D_BldSbcInfo(A2D_MEDIA_TYPE_AUDIO, (tA2D_SBC_CIE *)&btc_av_sbc_default_config, bta_av_co_cb.codec_cfg.info) != A2D_SUCCESS) {
            APPL_TRACE_ERROR("bta_av_co_audio_codec_reset A2D_BldSbcInfo failed");
        }
#endif
    }

    osi_mutex_global_unlock();
}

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
BOOLEAN bta_av_co_audio_set_codec(const tBTC_AV_MEDIA_FEEDINGS *p_feeding, tBTC_AV_STATUS *p_status)
{
    tA2D_SBC_CIE sbc_config;
    tBTC_AV_CODEC_INFO new_cfg;

    FUNC_TRACE();

    /* Check AV feeding is supported */
    *p_status = BTC_ERROR_SRV_AV_FEEDING_NOT_SUPPORTED;

    APPL_TRACE_DEBUG("bta_av_co_audio_set_codec cid=%d", p_feeding->format);

    /* Supported codecs */
    switch (p_feeding->format) {
    case BTC_AV_CODEC_PCM:
        new_cfg.id = BTC_AV_CODEC_SBC;

        if (bta_av_co_audio_src_supports_pref_cfg()) {
            if (A2D_ParsSbcInfo((tA2D_SBC_CIE *)&sbc_config, bta_av_co_cb.codec_pref_cfg.info, FALSE) != A2D_SUCCESS) {
                APPL_TRACE_ERROR("bta_av_co_audio_set_codec A2D_ParsSbcInfo failed");
                return FALSE;
            }
        } else {
            sbc_config = btc_av_sbc_default_config;
        }

        if ((p_feeding->cfg.pcm.num_channel != 1) &&
                (p_feeding->cfg.pcm.num_channel != 2)) {
            APPL_TRACE_ERROR("bta_av_co_audio_set_codec PCM channel number unsupported");
            return FALSE;
        }
        if ((p_feeding->cfg.pcm.bit_per_sample != 8) &&
                (p_feeding->cfg.pcm.bit_per_sample != 16)) {
            APPL_TRACE_ERROR("bta_av_co_audio_set_codec PCM sample size unsupported");
            return FALSE;
        }
        switch (p_feeding->cfg.pcm.sampling_freq) {
        /* SBC supports 16/32/44.1/48kHz */
        case 16000:
            sbc_config.samp_freq = A2D_SBC_IE_SAMP_FREQ_16;
            break;
        case 32000:
            sbc_config.samp_freq = A2D_SBC_IE_SAMP_FREQ_32;
            break;
        case 8000:
        case 12000:
        case 24000:
        case 48000:
            sbc_config.samp_freq = A2D_SBC_IE_SAMP_FREQ_48;
            break;

        case 11025:
        case 22050:
        case 44100:
            sbc_config.samp_freq = A2D_SBC_IE_SAMP_FREQ_44;
            break;
        default:
            APPL_TRACE_ERROR("bta_av_co_audio_set_codec PCM sampling frequency unsupported");
            return FALSE;
            break;
        }
        /* Build the codec config */
        if (A2D_BldSbcInfo(A2D_MEDIA_TYPE_AUDIO, &sbc_config, new_cfg.info) != A2D_SUCCESS) {
            APPL_TRACE_ERROR("bta_av_co_audio_set_codec A2D_BldSbcInfo failed");
            return FALSE;
        }
        break;


    default:
        APPL_TRACE_ERROR("bta_av_co_audio_set_codec Feeding format unsupported");
        return FALSE;
        break;
    }

    /* The new config was correctly built */
    bta_av_co_cb.codec_cfg = new_cfg;

    /* Check all devices support it */
    *p_status = BTC_AV_SUCCESS;
    return bta_av_co_audio_codec_supported(p_status);
}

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
BOOLEAN bta_av_co_audio_get_sbc_config(tA2D_SBC_CIE *p_sbc_config, UINT16 *p_minmtu)
{
    BOOLEAN result = FALSE;
    UINT8 index, jndex;
    tBTA_AV_CO_PEER *p_peer;
    tBTA_AV_CO_SINK *p_sink;

    APPL_TRACE_EVENT("bta_av_co_cb.codec_cfg.id : codec 0x%x", bta_av_co_cb.codec_cfg.id);

    /* Minimum MTU is by default very large */
    *p_minmtu = 0xFFFF;

    osi_mutex_global_lock();
    if (bta_av_co_cb.codec_cfg.id == BTC_AV_CODEC_SBC) {
        if (A2D_ParsSbcInfo(p_sbc_config, bta_av_co_cb.codec_cfg.info, FALSE) == A2D_SUCCESS) {
            for (index = 0; index < BTA_AV_CO_NUM_ELEMENTS(bta_av_co_cb.peers); index++) {
                p_peer = &bta_av_co_cb.peers[index];
                if (p_peer->opened) {
                    if (p_peer->mtu < *p_minmtu) {
                        *p_minmtu = p_peer->mtu;
                    }
                    for (jndex = 0; jndex < p_peer->num_sup_snks; jndex++) {
                        p_sink = &p_peer->snks[jndex];
                        if (p_sink->codec_type == A2D_MEDIA_CT_SBC) {
                            /* Update the bitpool boundaries of the current config */
                            p_sbc_config->min_bitpool =
                                BTA_AV_CO_MAX(p_sink->codec_caps[BTA_AV_CO_SBC_MIN_BITPOOL_OFF],
                                              p_sbc_config->min_bitpool);
                            p_sbc_config->max_bitpool =
                                BTA_AV_CO_MIN(p_sink->codec_caps[BTA_AV_CO_SBC_MAX_BITPOOL_OFF],
                                              p_sbc_config->max_bitpool);
                            APPL_TRACE_EVENT("bta_av_co_audio_get_sbc_config : sink bitpool min %d, max %d",
                                             p_sbc_config->min_bitpool, p_sbc_config->max_bitpool);
                            break;
                        }
                    }
                }
            }
            result = TRUE;
        }
    }

    if (!result) {
        /* Not SBC, still return the default values */
        *p_sbc_config = btc_av_sbc_default_config;
    }
    osi_mutex_global_unlock();

    return result;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_audio_discard_config
 **
 ** Description      Discard the codec configuration of a connection
 **
 ** Returns          Nothing
 **
 *******************************************************************************/
void bta_av_co_audio_discard_config(tBTA_AV_HNDL hndl)
{
    tBTA_AV_CO_PEER *p_peer;

    FUNC_TRACE();

    /* Find the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_audio_discard_config could not find peer entry");
        return;
    }

    /* Reset the peer codec configuration */
    bta_av_co_audio_peer_reset_config(p_peer);
}

/*******************************************************************************
 **
 ** Function         bta_av_co_init
 **
 ** Description      Initialization
 **
 ** Returns          Nothing
 **
 *******************************************************************************/
void bta_av_co_init(tBTC_AV_CODEC_INFO *codec_caps)
{
    FUNC_TRACE();

    /* Reset the control block */
    memset(&bta_av_co_cb, 0, sizeof(bta_av_co_cb));
    /* memset leaves cur_codec_cfg.id at 0, which is BTC_AV_CODEC_SBC. An
     * unused slot must read as "no codec", or closing the last real peer
     * copies that zeroed slot into the shared configuration. */
    for (int i = 0; i < BTA_AV_CO_NUM_ELEMENTS(bta_av_co_cb.peers); i++) {
        bta_av_co_cb.peers[i].cur_codec_cfg.id = BTC_AV_CODEC_NONE;
    }

    if (codec_caps) {
#if (BTC_AV_EXT_CODEC == TRUE)
        UINT8 index;
        for (index = 0; index < BTA_AV_MAX_SEPS; index++) {
            memcpy(&bta_av_co_cb.codec_caps[index], codec_caps + index, sizeof(tBTC_AV_CODEC_INFO));
        }
        bta_av_co_cb.cur_seid = 0;
#endif
    }
    bta_av_co_cb.codec_pref_cfg.id = BTC_AV_CODEC_NONE;
    bta_av_co_cb.codec_cfg_setconfig.id = BTC_AV_CODEC_NONE;

#if defined(BTA_AV_CO_CP_SCMS_T) && (BTA_AV_CO_CP_SCMS_T == TRUE)
    bta_av_co_cp_set_flag(BTA_AV_CP_SCMS_COPY_NEVER);
#else
    bta_av_co_cp_set_flag(BTA_AV_CP_SCMS_COPY_FREE);
#endif

    /* Reset the current config */
    bta_av_co_audio_codec_reset();
}

/*******************************************************************************
 **
 ** Function         bta_av_co_peer_cp_supported
 **
 ** Description      Checks if the peer supports CP
 **
 ** Returns          TRUE if the peer supports CP
 **
 *******************************************************************************/
BOOLEAN bta_av_co_peer_cp_supported(tBTA_AV_HNDL hndl)
{
    tBTA_AV_CO_PEER *p_peer;
    tBTA_AV_CO_SINK *p_sink;
    UINT8 index;

    FUNC_TRACE();

    /* Find the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_peer_cp_supported could not find peer entry");
        return FALSE;
    }

    for (index = 0; index < p_peer->num_sup_snks; index++) {
        p_sink = &p_peer->snks[index];
        if (p_sink->codec_type == A2D_MEDIA_CT_SBC
#if (BTC_AV_CODEC_AAC_INCLUDED == TRUE)
            || p_sink->codec_type == A2D_MEDIA_CT_M24
#endif
            ) {
            return bta_av_co_audio_sink_has_scmst(p_sink);
        }
    }
    APPL_TRACE_ERROR("bta_av_co_peer_cp_supported did not find SBC/AAC sink");
    return FALSE;
}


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

BOOLEAN bta_av_co_get_remote_bitpool_pref(UINT8 *min, UINT8 *max)
{
    /* check if remote peer did an SBC set config */
    if (bta_av_co_cb.codec_cfg_setconfig.id != BTC_AV_CODEC_SBC) {
        return FALSE;
    }

    *min = bta_av_co_cb.codec_cfg_setconfig.info[BTA_AV_CO_SBC_MIN_BITPOOL_OFF];
    *max = bta_av_co_cb.codec_cfg_setconfig.info[BTA_AV_CO_SBC_MAX_BITPOOL_OFF];

    return TRUE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_get_peer_sink_caps
 **
 ** Description      Get currently selected sink codec capabilities of the peer
 **
 ** Returns          TRUE if sink capabilities are available, FALSE otherwise
 **
 *******************************************************************************/
BOOLEAN bta_av_co_get_peer_sink_caps(tBTA_AV_HNDL hndl, UINT8 *p_codec_caps, UINT8 *p_codec_type)
{
    tBTA_AV_CO_PEER *p_peer;
    tBTA_AV_CO_SINK *p_sink;

    FUNC_TRACE();

    /* Find the peer info */
    p_peer = bta_av_co_get_peer(hndl);
    if (p_peer == NULL) {
        APPL_TRACE_ERROR("bta_av_co_get_peer_sink_caps could not find peer entry");
        return FALSE;
    }

    /* Check if we have a selected sink */
    if (p_peer->p_snk == NULL) {
        APPL_TRACE_ERROR("bta_av_co_get_peer_sink_caps no sink selected");
        return FALSE;
    }

    p_sink = p_peer->p_snk;

    /* Copy the codec capabilities */
    if (p_codec_caps) {
        memcpy(p_codec_caps, p_sink->codec_caps, AVDT_CODEC_SIZE);
    }

    /* Copy the codec type */
    if (p_codec_type) {
        *p_codec_type = p_sink->codec_type;
    }

    return TRUE;
}

/*******************************************************************************
 **
 ** Function         bta_av_co_get_cur_codec_info
 **
 ** Description      Get current codec info
 **
 *******************************************************************************/
void bta_av_co_get_cur_codec_info(tBTC_AV_CODEC_INFO *cur_codec_info)
{
    /* Protect access to bta_av_co_cb.codec_cfg */
    osi_mutex_global_lock();

    cur_codec_info->id = bta_av_co_cb.codec_cfg.id;
    memcpy(cur_codec_info->info, bta_av_co_cb.codec_cfg.info, AVDT_CODEC_SIZE);

    /* Protect access to bta_av_co_cb.codec_cfg */
    osi_mutex_global_unlock();
}

/*******************************************************************************
 **
 ** Function         bta_av_co_get_codec_info_by_hndl
 **
 ** Description      Get the codec info a single connection was configured with.
 **                  Does not fall back to the global configuration. When this
 **                  connection has not negotiated a codec, id is set to
 **                  BTC_AV_CODEC_NONE.
 **
 *******************************************************************************/
void bta_av_co_get_codec_info_by_hndl(tBTA_AV_HNDL hndl, tBTC_AV_CODEC_INFO *cur_codec_info)
{
    tBTA_AV_CO_PEER *p_peer = bta_av_co_get_peer(hndl);

    /* Protect access to the codec configuration */
    osi_mutex_global_lock();

    if (p_peer != NULL && p_peer->cur_codec_cfg.id != BTC_AV_CODEC_NONE) {
        *cur_codec_info = p_peer->cur_codec_cfg;
    } else {
        /* Do not fall back to the shared codec_cfg: another connection's
         * SetConfig may have replaced it (AAC stream parsed as SBC). */
        cur_codec_info->id = BTC_AV_CODEC_NONE;
        memset(cur_codec_info->info, 0, AVDT_CODEC_SIZE);
    }

    /* Protect access to the codec configuration */
    osi_mutex_global_unlock();
}

/* the call out functions for audio stream */
const tBTA_AV_CO_FUNCTS bta_av_a2d_cos = {
    bta_av_co_audio_init,
    bta_av_co_audio_disc_res,
    bta_av_co_audio_cfg_res,
    bta_av_co_audio_getconfig,
    bta_av_co_audio_setconfig,
    bta_av_co_audio_open,
    bta_av_co_audio_close,
    bta_av_co_audio_start,
    bta_av_co_audio_stop,
    bta_av_co_audio_src_data_path,
    bta_av_co_audio_delay
};

#endif /* #if BTC_AV_INCLUDED */
