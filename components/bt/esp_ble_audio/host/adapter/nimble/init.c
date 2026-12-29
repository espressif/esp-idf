/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "sdkconfig.h"

#include <zephyr/sys/util.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/audio/vcp.h>

#include "host/ble_gatt.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "../../../nimble/host/src/ble_hs_priv.h"

#include "nimble/init.h"
#include "common/init.h"
#include "common/host.h"
#include "common/audio_attr.h"

#include "../../../lib/include/lib_exports.h"

LOG_MODULE_REGISTER(LEA_NINIT, CONFIG_BT_ISO_LOG_LEVEL);

#if CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT
#define ASCS_ASE_SNK_CCCD_COUNT                 CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT
#else /* CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT */
#define ASCS_ASE_SNK_CCCD_COUNT                 0
#endif /* CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT */

#if CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT
#define ASCS_ASE_SRC_CCCD_COUNT                 CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT
#else /* CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT */
#define ASCS_ASE_SRC_CCCD_COUNT                 0
#endif /* CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT */

#if CONFIG_BT_PAC_SNK_NOTIFIABLE
#define PAC_SNK_CCCD_COUNT                      1
#else /* CONFIG_BT_PAC_SNK_NOTIFIABLE */
#define PAC_SNK_CCCD_COUNT                      0
#endif /* CONFIG_BT_PAC_SNK_NOTIFIABLE */

#if CONFIG_BT_PAC_SNK_LOC_NOTIFIABLE
#define PAC_SNK_LOC_CCCD_COUNT                  1
#else /* CONFIG_BT_PAC_SNK_LOC_NOTIFIABLE */
#define PAC_SNK_LOC_CCCD_COUNT                  0
#endif /* CONFIG_BT_PAC_SNK_LOC_NOTIFIABLE */

#if CONFIG_BT_PAC_SRC_NOTIFIABLE
#define PAC_SRC_CCCD_COUNT                      1
#else /* CONFIG_BT_PAC_SRC_NOTIFIABLE */
#define PAC_SRC_CCCD_COUNT                      0
#endif /* CONFIG_BT_PAC_SRC_NOTIFIABLE */

#if CONFIG_BT_PAC_SRC_LOC_NOTIFIABLE
#define PAC_SRC_LOC_CCCD_COUNT                  1
#else /* CONFIG_BT_PAC_SRC_LOC_NOTIFIABLE */
#define PAC_SRC_LOC_CCCD_COUNT                  0
#endif /* CONFIG_BT_PAC_SRC_LOC_NOTIFIABLE */

#if CONFIG_BT_PACS_SUPPORTED_CONTEXT_NOTIFIABLE
#define PACS_SUPPORTED_CONTEXT_CCCD_COUNT       1
#else /* CONFIG_BT_PACS_SUPPORTED_CONTEXT_NOTIFIABLE */
#define PACS_SUPPORTED_CONTEXT_CCCD_COUNT       0
#endif /* CONFIG_BT_PACS_SUPPORTED_CONTEXT_NOTIFIABLE */

#if CONFIG_BT_BAP_SCAN_DELEGATOR_RECV_STATE_COUNT
#define SCAN_DELEGATOR_RECV_STATE_CCCD_COUNT    CONFIG_BT_BAP_SCAN_DELEGATOR_RECV_STATE_COUNT
#else /* CONFIG_BT_BAP_SCAN_DELEGATOR_RECV_STATE_COUNT */
#define SCAN_DELEGATOR_RECV_STATE_CCCD_COUNT    0
#endif /* CONFIG_BT_BAP_SCAN_DELEGATOR_RECV_STATE_COUNT */

#if CONFIG_BT_CSIP_SET_MEMBER
#define CSIS_PER_INST_CCCD_COUNT    (IS_ENABLED(CONFIG_BT_CSIP_SET_MEMBER_SIRK_NOTIFIABLE) + \
                                     IS_ENABLED(CONFIG_BT_CSIP_SET_MEMBER_SIZE_NOTIFIABLE) + \
                                     IS_ENABLED(CONFIG_BT_CSIP_SET_MEMBER_LOCK_SUPPORT) + \
                                     IS_ENABLED(CONFIG_BT_CSIP_SET_MEMBER_SET_NAME_NOTIFIABLE))
#define CSIP_SET_MEMBER_CCCD_COUNT  (CSIS_PER_INST_CCCD_COUNT * \
                                     CONFIG_BT_CSIP_SET_MEMBER_MAX_INSTANCE_COUNT)
#else /* CONFIG_BT_CSIP_SET_MEMBER */
#define CSIP_SET_MEMBER_CCCD_COUNT  0
#endif /* CONFIG_BT_CSIP_SET_MEMBER */

#if CONFIG_BT_VCP_VOL_REND_VOL_FLAGS_NOTIFIABLE
#define VCP_VOL_REND_VOL_FLAGS_CCCD_COUNT       1
#else /* CONFIG_BT_VCP_VOL_REND_VOL_FLAGS_NOTIFIABLE */
#define VCP_VOL_REND_VOL_FLAGS_CCCD_COUNT       0
#endif /* CONFIG_BT_VCP_VOL_REND_VOL_FLAGS_NOTIFIABLE */

#if CONFIG_BT_VOCS_MAX_INSTANCE_COUNT
#define VOCS_CCCD_COUNT                         (CONFIG_BT_VOCS_MAX_INSTANCE_COUNT * 3)
#else /* CONFIG_BT_VOCS_MAX_INSTANCE_COUNT */
#define VOCS_CCCD_COUNT                         0
#endif /* CONFIG_BT_VOCS_MAX_INSTANCE_COUNT */

#if CONFIG_BT_AICS_MAX_INSTANCE_COUNT
#define AICS_CCCD_COUNT                         (CONFIG_BT_AICS_MAX_INSTANCE_COUNT * 3)
#else /* CONFIG_BT_AICS_MAX_INSTANCE_COUNT */
#define AICS_CCCD_COUNT                         0
#endif /* CONFIG_BT_AICS_MAX_INSTANCE_COUNT */

#if CONFIG_BT_VCP_VOL_REND && defined(CONFIG_BT_VCP_VOL_REND_AICS_INSTANCE_COUNT)
#define VCS_AICS_CNT                            CONFIG_BT_VCP_VOL_REND_AICS_INSTANCE_COUNT
#else /* CONFIG_BT_VCP_VOL_REND && CONFIG_BT_VCP_VOL_REND_AICS_INSTANCE_COUNT */
#define VCS_AICS_CNT                            0
#endif /* CONFIG_BT_VCP_VOL_REND && CONFIG_BT_VCP_VOL_REND_AICS_INSTANCE_COUNT */

#if CONFIG_BT_MICP_MIC_DEV && defined(CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT)
#define MICS_AICS_CNT                           CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT
#else /* CONFIG_BT_MICP_MIC_DEV && CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT */
#define MICS_AICS_CNT                           0
#endif /* CONFIG_BT_MICP_MIC_DEV && CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT */

#if defined(CONFIG_BT_AICS_MAX_INSTANCE_COUNT)
_Static_assert(VCS_AICS_CNT + MICS_AICS_CNT <= CONFIG_BT_AICS_MAX_INSTANCE_COUNT,
               "VCP + MICP AICS instances exceed BT_AICS_MAX_INSTANCE_COUNT");
#elif (VCS_AICS_CNT + MICS_AICS_CNT) > 0
_Static_assert(0, "VCP + MICP AICS instances require BT_AICS_MAX_INSTANCE_COUNT");
#endif

#if CONFIG_BT_HAS_FEATURES_NOTIFIABLE
#define HAS_FEATURES_CCCD_COUNT                 1
#else /* CONFIG_BT_HAS_FEATURES_NOTIFIABLE */
#define HAS_FEATURES_CCCD_COUNT                 0
#endif /* CONFIG_BT_HAS_FEATURES_NOTIFIABLE */

/* The Control Point is indicatable, so it has a CCCD whenever it exists */
#if CONFIG_BT_HAS_PRESET_SUPPORT
#define HAS_PRESET_CONTROL_POINT_CCCD_COUNT     1
#else /* CONFIG_BT_HAS_PRESET_SUPPORT */
#define HAS_PRESET_CONTROL_POINT_CCCD_COUNT     0
#endif /* CONFIG_BT_HAS_PRESET_SUPPORT */

#if CONFIG_BT_HAS_ACTIVE_PRESET_INDEX
#define HAS_ACTIVE_PRESET_INDEX_CCCD_COUNT      1
#else /* CONFIG_BT_HAS_ACTIVE_PRESET_INDEX */
#define HAS_ACTIVE_PRESET_INDEX_CCCD_COUNT      0
#endif /* CONFIG_BT_HAS_ACTIVE_PRESET_INDEX */

#if CONFIG_BT_OTS
#define OTS_CCCD_COUNT                          (CONFIG_BT_OTS_MAX_INST_CNT * 2)
#else /* CONFIG_BT_OTS */
#define OTS_CCCD_COUNT                          0
#endif /* CONFIG_BT_OTS */

#if CONFIG_BT_TBS
/* GTBS + CONFIG_BT_TBS_BEARER_COUNT discrete bearers (12 CCCDs each). */
#define TBS_CCCD_COUNT                          (12 * (1 + CONFIG_BT_TBS_BEARER_COUNT))
#else /* CONFIG_BT_TBS */
#define TBS_CCCD_COUNT                          0
#endif /* CONFIG_BT_TBS */

#if CONFIG_BT_MCS
/* GMCS + CONFIG_BT_MCS_INSTANCE_COUNT discrete instances: 17 CCCDs with OTS, 11 without. */
#define MCS_CCCD_COUNT                          ((IS_ENABLED(CONFIG_BT_OTS) ? 17 : 11) * \
                                                 (1 + CONFIG_BT_MCS_INSTANCE_COUNT))
#else /* CONFIG_BT_MCS */
#define MCS_CCCD_COUNT                          0
#endif /* CONFIG_BT_MCS */

/* Single-peer lower bound (6 is reserved for other GATT services).
 * Multi-bond deployments should size BT_NIMBLE_MAX_CCCDS accordingly. */
#define TOTAL_CCCDS_COUNT   (6 + \
                             (IS_ENABLED(CONFIG_BT_ASCS) ? (1 + ASCS_ASE_SNK_CCCD_COUNT + \
                                                            ASCS_ASE_SRC_CCCD_COUNT) : 0) + \
                             (IS_ENABLED(CONFIG_BT_PACS) ? (PAC_SNK_CCCD_COUNT + PAC_SNK_LOC_CCCD_COUNT + \
                                                            PAC_SRC_CCCD_COUNT + PAC_SRC_LOC_CCCD_COUNT + \
                                                            1 + PACS_SUPPORTED_CONTEXT_CCCD_COUNT) : 0) + \
                             (IS_ENABLED(CONFIG_BT_BAP_SCAN_DELEGATOR) ? SCAN_DELEGATOR_RECV_STATE_CCCD_COUNT : 0) + \
                             MCS_CCCD_COUNT + \
                             CSIP_SET_MEMBER_CCCD_COUNT + \
                             (IS_ENABLED(CONFIG_BT_VCP_VOL_REND) ? (1 + VCP_VOL_REND_VOL_FLAGS_CCCD_COUNT) : 0) + \
                             (IS_ENABLED(CONFIG_BT_MICP_MIC_DEV) ? 1 : 0) + \
                             VOCS_CCCD_COUNT + \
                             AICS_CCCD_COUNT + \
                             TBS_CCCD_COUNT + \
                             (IS_ENABLED(CONFIG_BT_HAS) ? (HAS_FEATURES_CCCD_COUNT + \
                                                           HAS_PRESET_CONTROL_POINT_CCCD_COUNT + \
                                                           HAS_ACTIVE_PRESET_INDEX_CCCD_COUNT) : 0) + \
                             (IS_ENABLED(CONFIG_BT_OTS) ? OTS_CCCD_COUNT : 0))

_Static_assert(TOTAL_CCCDS_COUNT <= CONFIG_BT_NIMBLE_MAX_CCCDS, "Too small BT_NIMBLE_MAX_CCCDS");

#if CONFIG_BT_TBS && defined(CONFIG_BT_TBS_BEARER_COUNT)
#define TBS_BEARER_CNT                          CONFIG_BT_TBS_BEARER_COUNT
#else
#define TBS_BEARER_CNT                          0
#endif

/* Derived from Kconfig so large multi-instance configs never silently drop entries. */
#define NIMBLE_MAX_TRACKED_SVCS_CALC ( \
    (IS_ENABLED(CONFIG_BT_PACS) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_ASCS) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_BAP_SCAN_DELEGATOR) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_CAP_ACCEPTOR) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_CSIP_SET_MEMBER) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_TMAP) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_HAS) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_GMAP) ? 1 : 0) + \
    (IS_ENABLED(CONFIG_BT_TBS) ? (1 + TBS_BEARER_CNT) : 0) + \
    (IS_ENABLED(CONFIG_BT_VCP_VOL_REND) ? 3 : 0) + \
    (IS_ENABLED(CONFIG_BT_MICP_MIC_DEV) ? 2 : 0) + \
    (IS_ENABLED(CONFIG_BT_MCS) ? 3 : 0))

#define NIMBLE_MAX_TRACKED_SVCS     ((NIMBLE_MAX_TRACKED_SVCS_CALC) > 0 ? (NIMBLE_MAX_TRACKED_SVCS_CALC) : 1)

_Static_assert(NIMBLE_MAX_TRACKED_SVCS >= 1 && NIMBLE_MAX_TRACKED_SVCS <= UINT16_MAX,
               "Invalid NIMBLE_MAX_TRACKED_SVCS");

struct nimble_tracked_svc {
    const struct ble_gatt_svc_def *defs;
    uint16_t probe_uuid16;
    bool counted;
    bool in_pending_list;
};

/* GATT services tracked for start retry and host-restart recovery */
static BT_AUDIO_EXT_RAM_BSS_ATTR struct nimble_tracked_svc tracked_svcs[NIMBLE_MAX_TRACKED_SVCS];
/* Number of valid entries currently stored in tracked_svcs[] */
static BT_AUDIO_EXT_RAM_BSS_ATTR uint16_t tracked_svc_count;

/* True after NimBLE GAP/GATT base services have been registered */
static BT_AUDIO_EXT_RAM_BSS_ATTR bool nimble_svcs_registered;
/* True after ble_gatts_start() succeeds for the current NimBLE host lifecycle */
static BT_AUDIO_EXT_RAM_BSS_ATTR bool nimble_gatts_started;
/* True if a failed ble_gatts_start() requires re-registering GAP/GATT on retry */
static BT_AUDIO_EXT_RAM_BSS_ATTR bool nimble_gap_gatt_need_reinit;
/* True if ble_gatts_reset() failed during ble_gatts_start() failure handling
 * (e.g. GAP became active) and must be retried once mutable. */
static BT_AUDIO_EXT_RAM_BSS_ATTR bool nimble_gatts_need_reset;

bool bt_le_nimble_is_gatts_started(void)
{
    return nimble_gatts_started;
}

bool bt_le_nimble_svc_add_allowed(uint16_t svc_uuid)
{
    if (!nimble_gatts_started) {
        return true;
    }

    switch (svc_uuid) {
#if CONFIG_BT_HAS
    case BT_UUID_HAS_VAL:
        return bt_le_nimble_has_is_registered();
#endif
#if CONFIG_BT_TMAP
    case BT_UUID_TMAS_VAL:
        return bt_le_nimble_tmas_is_registered();
#endif
#if CONFIG_BT_VCP_VOL_REND
    case BT_UUID_VCS_VAL:
        return bt_le_nimble_vcs_is_registered();
#endif
#if CONFIG_BT_MICP_MIC_DEV
    case BT_UUID_MICS_VAL:
        return bt_le_nimble_mics_is_registered();
#endif
#if CONFIG_BT_MCS
    case BT_UUID_MCS_VAL:
    case BT_UUID_GMCS_VAL:
        return bt_le_nimble_mcs_is_registered();
#endif
#if CONFIG_BT_CSIP_SET_MEMBER
    case BT_UUID_CSIS_VAL:
        return bt_le_nimble_csis_is_registered();
#endif
#if CONFIG_BT_CAP_ACCEPTOR
    case BT_UUID_CAS_VAL:
        return bt_le_nimble_cas_is_registered();
#endif
#if CONFIG_BT_GMAP
    case BT_UUID_GMAS_VAL:
        return bt_le_nimble_gmas_is_registered();
#endif
    default:
        return false;
    }
}

int bt_le_nimble_svc_add(const struct ble_gatt_svc_def *defs)
{
    uint16_t probe_uuid16 = 0;
    int rc;

    if (defs == NULL) {
        return -EINVAL;
    }

    if (nimble_gatts_started) {
        LOG_ERR("[N]SvcAddAfterStart");
        return -EBUSY;
    }

    rc = ble_gatts_count_cfg(defs);
    if (rc) {
        return rc;
    }

    rc = ble_gatts_add_svcs(defs);
    if (rc) {
        return rc;
    }

    for (uint16_t i = 0; i < tracked_svc_count; i++) {
        if (tracked_svcs[i].defs == defs) {
            tracked_svcs[i].counted = true;
            tracked_svcs[i].in_pending_list = true;
            return 0;
        }
    }

    if (defs[0].type != 0 && defs[0].uuid != NULL && defs[0].uuid->type == BLE_UUID_TYPE_16) {
        probe_uuid16 = ((const ble_uuid16_t *)defs[0].uuid)->value;
    }

    if (tracked_svc_count < ARRAY_SIZE(tracked_svcs)) {
        tracked_svcs[tracked_svc_count].defs = defs;
        tracked_svcs[tracked_svc_count].probe_uuid16 = probe_uuid16;
        tracked_svcs[tracked_svc_count].counted = true;
        tracked_svcs[tracked_svc_count].in_pending_list = true;
        tracked_svc_count++;
    } else {
        LOG_WRN("[N]TrackedSvcFull");
    }

    return 0;
}

int bt_le_nimble_audio_init(void)
{
    int err = 0;

    err = ble_att_set_preferred_mtu(BLE_AUDIO_ATT_MTU_MIN);
    if (err) {
        LOG_ERR("[N]SetPrefMtuFail[%d]", err);
        return err;
    }

#if CONFIG_BT_CSIP_SET_MEMBER
    bt_le_nimble_csis_state_reset();
#endif /* CONFIG_BT_CSIP_SET_MEMBER */
#if CONFIG_BT_VCP_VOL_REND
    bt_le_nimble_vcs_state_reset();
#endif /* CONFIG_BT_VCP_VOL_REND */
#if CONFIG_BT_MICP_MIC_DEV
    bt_le_nimble_mics_state_reset();
#endif /* CONFIG_BT_MICP_MIC_DEV */
#if CONFIG_BT_MCS
    bt_le_nimble_mcs_state_reset();
#endif /* CONFIG_BT_MCS */

    if (nimble_svcs_registered) {
        return 0;
    }

    ble_svc_gap_init();

    ble_svc_gatt_init();

#if CONFIG_BT_PACS
    err = bt_le_nimble_pacs_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_PACS */

#if (BLE_AUDIO_SVC_DEFERRED_ADD == 0)
#if CONFIG_BT_ASCS
    err = bt_le_nimble_ascs_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_ASCS */

#if CONFIG_BT_BAP_SCAN_DELEGATOR
    err = bt_le_nimble_bass_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_BAP_SCAN_DELEGATOR */

#if CONFIG_BT_TMAP
    err = bt_le_nimble_tmas_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_TMAP */

#if CONFIG_BT_TBS
    err = bt_le_nimble_gtbs_init();
    if (err) {
        return err;
    }

    for (int i = 0; i < CONFIG_BT_TBS_BEARER_COUNT; i++) {
        err = bt_le_nimble_tbs_init((uint8_t)i);
        if (err) {
            return err;
        }
    }
#endif /* CONFIG_BT_TBS */

#if CONFIG_BT_HAS
    err = bt_le_nimble_has_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_HAS */
#endif /* (BLE_AUDIO_SVC_DEFERRED_ADD == 0) */

    nimble_svcs_registered = true;

    return err;
}

static int nimble_gatt_attr_handle_set(void)
{
    int err = 0;

#if CONFIG_BT_ASCS
    err = bt_le_nimble_ascs_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_ASCS */

#if CONFIG_BT_PACS
    err = bt_le_nimble_pacs_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_PACS */

#if CONFIG_BT_BAP_SCAN_DELEGATOR
    err = bt_le_nimble_bass_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_BAP_SCAN_DELEGATOR */

#if CONFIG_BT_CAP_ACCEPTOR
    err = bt_le_nimble_cas_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_CAP_ACCEPTOR */

#if CONFIG_BT_TMAP
    err = bt_le_nimble_tmas_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_TMAP */

#if CONFIG_BT_CSIP_SET_MEMBER
    err = bt_le_nimble_csis_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_CSIP_SET_MEMBER */

#if CONFIG_BT_VCP_VOL_REND
    err = bt_le_nimble_vcs_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_VCP_VOL_REND */

#if CONFIG_BT_MICP_MIC_DEV
    err = bt_le_nimble_mics_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_MICP_MIC_DEV */

#if CONFIG_BT_MCS
    err = bt_le_nimble_gmcs_attr_handle_set();
    if (err) {
        return err;
    }

    err = bt_le_nimble_mcs_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_MCS */

#if CONFIG_BT_TBS
    err = bt_le_nimble_gtbs_attr_handle_set();
    if (err) {
        return err;
    }

    err = bt_le_nimble_tbs_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_TBS */

#if CONFIG_BT_HAS
    err = bt_le_nimble_has_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_HAS */

#if CONFIG_BT_GMAP
    err = bt_le_nimble_gmas_attr_handle_set();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_GMAP */

    return err;
}

#if CONFIG_BT_CSIP_SET_MEMBER
static int nimble_gatt_csis_init(struct bt_le_audio_start_info *info,
                                 struct bt_gatt_service **inc_csis_svc)
{
    struct bt_gatt_service *csis_svc[CONFIG_BT_CSIP_SET_MEMBER_MAX_INSTANCE_COUNT];
    uint8_t count;
    int err;

    *inc_csis_svc = NULL;
    count = 0;

    if (info == NULL) {
        return bt_le_nimble_csis_init(NULL, 0);
    }

    for (size_t i = 0; i < ARRAY_SIZE(info->csis_insts); i++) {
        if (info->csis_insts[i].svc_inst == NULL) {
            continue;
        }

        csis_svc[count] = lib_csip_set_member_svc_get(info->csis_insts[i].svc_inst);
        if (!csis_svc[count]) {
            LOG_ERR("[N]CsisSvcGetFail[%u]", i);
            return -ENODEV;
        }

        if (info->csis_insts[i].included_by_cas) {
            if (*inc_csis_svc == NULL) {
                *inc_csis_svc = csis_svc[count];
            } else {
                /* CAS may include at most one CSIS — caller misconfigured. */
                LOG_ERR("[N]CsisMultiIncByCas");
                return -EINVAL;
            }
        }

        count++;
    }

    err = bt_le_nimble_csis_init(csis_svc, count);
    if (err) {
        return err;
    }

    return 0;
}
#endif /* CONFIG_BT_CSIP_SET_MEMBER */

#if CONFIG_BT_MCS
int bt_le_nimble_media_proxy_pl_init(void)
{
    int err;

    /* Note:
     * Currently the existence of some characteristics within GMCS
     * are determined by the enabling of OTS.
     */
#if CONFIG_BT_OTS
    err = bt_le_nimble_gmcs_init(true);
#else /* CONFIG_BT_OTS */
    err = bt_le_nimble_gmcs_init(false);
#endif /* CONFIG_BT_OTS */
    if (err) {
        return err;
    }

    /* No GMCS rollback on mcs_init failure: it's committed to the NimBLE DB and
       referenced until ble_gatts_start; freeing it here would dangle that entry. */
    return bt_le_nimble_mcs_init();
}
#endif /* CONFIG_BT_MCS */

#if CONFIG_BT_VCP_VOL_REND
int bt_le_nimble_vcp_vol_rend_init(void)
{
    struct bt_vcp_included vcp_included;
    int err;

    memset(&vcp_included, 0, sizeof(vcp_included));

    err = bt_vcp_vol_rend_included_get(&vcp_included);
    if (err) {
        return err;
    }

    err = bt_le_nimble_vcs_init(&vcp_included);
    if (err) {
        return err;
    }

    return 0;
}
#endif /* CONFIG_BT_VCP_VOL_REND */

#if CONFIG_BT_MICP_MIC_DEV
int bt_le_nimble_micp_mic_dev_init(void)
{
    struct bt_micp_included micp_included;
    int err;

    memset(&micp_included, 0, sizeof(micp_included));

    err = bt_micp_mic_dev_included_get(&micp_included);
    if (err) {
        return err;
    }

    err = bt_le_nimble_mics_init(&micp_included);
    if (err) {
        return err;
    }

    return 0;
}
#endif /* CONFIG_BT_MICP_MIC_DEV */

void bt_le_nimble_audio_deinit(void)
{
    LOG_DBG("[N]AudioDeinit");

    /* Nothing to release: the services added here are boot-scoped and the defs
     * NimBLE holds reference no lib memory, so resources_deinit() is safe. */
}

static bool nimble_host_was_restarted(void)
{
    uint16_t probe_uuid = 0;

    for (uint16_t i = 0; i < tracked_svc_count; i++) {
        if (tracked_svcs[i].probe_uuid16 != 0) {
            probe_uuid = tracked_svcs[i].probe_uuid16;
            break;
        }
    }

    if (probe_uuid == 0) {
        return false;
    }

    return (ble_gatts_find_svc(BLE_UUID16_DECLARE(probe_uuid), NULL) == BLE_HS_ENOENT);
}

int bt_le_nimble_audio_start(void *info)
{
    struct bt_gatt_service *inc_csis_svc = NULL;
    int first_err = 0;
    int err = 0;

    /* Path B: detect NimBLE host restart by probing an audio-owned service
     * (never GAP/GATT which ble_hs_start re-adds). Host stop zeroed ATT DB
     * counts, so re-run gap/gatt init plus count_cfg + add_svcs for all
     * tracked defs. */
    if (nimble_gatts_started && nimble_host_was_restarted()) {
        if (!ble_gatts_mutable()) {
            LOG_ERR("[N]GattsNotMutable");
            return -EBUSY;
        }

        LOG_INF("[N]HostRestartDetected");

        nimble_gatts_started = false;
        nimble_gap_gatt_need_reinit = false;
        nimble_gatts_need_reset = false;

        for (uint16_t i = 0; i < tracked_svc_count; i++) {
            tracked_svcs[i].counted = false;
            tracked_svcs[i].in_pending_list = false;
        }

        ble_svc_gap_init();
        ble_svc_gatt_init();

        for (uint16_t i = 0; i < tracked_svc_count; i++) {
            err = ble_gatts_count_cfg(tracked_svcs[i].defs);
            if (err) {
                LOG_ERR("[N]RestartCountCfgFail[%u][%d]", i, err);
                return err;
            }

            tracked_svcs[i].counted = true;

            err = ble_gatts_add_svcs(tracked_svcs[i].defs);
            if (err) {
                LOG_ERR("[N]RestartAddSvcsFail[%u][%d]", i, err);
                return err;
            }

            tracked_svcs[i].in_pending_list = true;
        }
    }

#if CONFIG_BT_CSIP_SET_MEMBER
    /* Note:
     * Should add CSIS before CAS in case one CSIS instance
     * is included by CAS.
     */
    err = nimble_gatt_csis_init(info, &inc_csis_svc);
    if (err) {
        if (!nimble_gatts_started) {
            return err;
        }

        if (first_err == 0) {
            first_err = err;
        }
    }
#endif /* CONFIG_BT_CSIP_SET_MEMBER */

#if CONFIG_BT_CAP_ACCEPTOR
    err = bt_le_nimble_cas_init(inc_csis_svc);
    if (err) {
        if (!nimble_gatts_started) {
            return err;
        }

        if (first_err == 0) {
            first_err = err;
        }
    }
#else /* CONFIG_BT_CAP_ACCEPTOR */
    ARG_UNUSED(inc_csis_svc);
#endif /* CONFIG_BT_CAP_ACCEPTOR */

#if (BLE_AUDIO_SVC_DEFERRED_ADD == 0)
#if CONFIG_BT_MCS
    err = bt_le_nimble_media_proxy_pl_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_MCS */

#if CONFIG_BT_VCP_VOL_REND
    err = bt_le_nimble_vcp_vol_rend_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_VCP_VOL_REND */

#if CONFIG_BT_MICP_MIC_DEV
    err = bt_le_nimble_micp_mic_dev_init();
    if (err) {
        return err;
    }
#endif /* CONFIG_BT_MICP_MIC_DEV */
#endif /* (BLE_AUDIO_SVC_DEFERRED_ADD == 0) */

#if CONFIG_BT_GMAP
    /* Register GMAS before ble_gatts_start: its role-dependent table is filled
     * only at esp_ble_audio_gmap_register, which runs before this start phase. */
    err = bt_le_nimble_gmas_init();
    if (err) {
        if (!nimble_gatts_started) {
            return err;
        }

        if (first_err == 0) {
            first_err = err;
        }
    }
#endif /* CONFIG_BT_GMAP */

    /* Once per boot (or after host restart): ble_gatts_start() resets the ATT
     * DB and only registers defs added since the last start. */
    if (!nimble_gatts_started) {
        if (!ble_gatts_mutable()) {
            LOG_ERR("[N]GattsNotMutable");
            return -EBUSY;
        }

        /* Path A: prior ble_gatts_start() failure freed the entire pending list
         * (including GAP/GATT). If ble_gatts_reset() could not run at failure
         * time (e.g. GAP became active), retry it here once mutable — note that
         * on this rare fallback path ble_gatts_reset() also resets HID/SPS
         * service state if those services were re-registered before retry. */
        if (nimble_gap_gatt_need_reinit) {
            if (nimble_gatts_need_reset) {
                err = ble_gatts_reset();
                if (err) {
                    LOG_ERR("[N]GattsResetFail[%d]", err);
                    return err;
                }

                nimble_gatts_need_reset = false;
            }

            ble_svc_gap_init();
            ble_svc_gatt_init();
            nimble_gap_gatt_need_reinit = false;
        }

        for (uint16_t i = 0; i < tracked_svc_count; i++) {
            if (tracked_svcs[i].in_pending_list) {
                continue;
            }

            if (!tracked_svcs[i].counted) {
                err = ble_gatts_count_cfg(tracked_svcs[i].defs);
                if (err) {
                    LOG_ERR("[N]RetryCountCfgFail[%u][%d]", i, err);
                    return err;
                }

                tracked_svcs[i].counted = true;
            }

            err = ble_gatts_add_svcs(tracked_svcs[i].defs);
            if (err) {
                LOG_ERR("[N]RetryAddSvcsFail[%u][%d]", i, err);
                return err;
            }

            tracked_svcs[i].in_pending_list = true;
        }

        err = ble_gatts_start();
        if (err) {
            LOG_ERR("[N]GattsStartFail[%d]", err);

            /* Reset stale ATT DB and ble_gatts_num_cfgable_chrs immediately
             * before the application re-registers custom services (HID/SPS
             * state is freed inside ble_gatts_reset()). Must run outside
             * ble_hs_lock() because ble_gatts_reset() acquires it internally. */
            if (ble_gatts_reset() != 0) {
                nimble_gatts_need_reset = true;
            } else {
                nimble_gatts_need_reset = false;
            }

            /* No service is pending any more. Clear the limits here, not on the
             * retry: the application may count its own services before that. */
            ble_hs_lock();
            ble_hs_max_services = 0;
            ble_hs_max_attrs = 0;
            ble_hs_max_client_configs = 0;
            ble_hs_unlock();

            nimble_gap_gatt_need_reinit = true;
            for (uint16_t i = 0; i < tracked_svc_count; i++) {
                tracked_svcs[i].counted = false;
                tracked_svcs[i].in_pending_list = false;
            }
            return err;
        }

        nimble_gatts_started = true;
        nimble_gap_gatt_need_reinit = false;
        nimble_gatts_need_reset = false;
    }

    err = nimble_gatt_attr_handle_set();
    if (err) {
        return err;
    }

    return (first_err != 0) ? first_err : err;
}
