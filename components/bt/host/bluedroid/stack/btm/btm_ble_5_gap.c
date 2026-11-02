/*
 * SPDX-FileCopyrightText: 2015-2021 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "btm_int.h"
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE && BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
#include "btm_ble_pseudo.h"
#endif
#include "stack/hcimsgs.h"
#include "stack/hcidefs.h"
#include "osi/allocator.h"
#include "device/controller.h"
#include <string.h>
#include "l2c_int.h"

/* HCI command buffer OOM (HCI_ERR_MEMORY_FULL from HCIC_BLE_CMD_CREATED_U8) is an
 * unrecoverable host condition; != HCI_SUCCESS checks below are not required to
 * special-case memory exhaustion — see btm_ble_int.h memory policy. */

#if (BLE_50_FEATURE_SUPPORT == TRUE)
#define SET_BIT(t, n)  (t |= 1UL << (n))
tBTM_BLE_EXTENDED_CB extend_adv_cb;

tBTM_BLE_5_HCI_CBACK ble_5_hci_cb;

#if (BLE_FEAT_LL_EXT_FEAT == TRUE)
static UINT8 btm_ble_local_supp_le_features[BLE_LL_EXT_FEAT_DATA_LEN];
static UINT8 btm_ble_remote_supp_le_features[BLE_LL_EXT_FEAT_DATA_LEN];
#endif // #if (BLE_FEAT_LL_EXT_FEAT == TRUE)

#if (BLE_FEAT_SHORTER_CONN_INTERVALS == TRUE)
static tBTM_BLE_MIN_CONN_INTERVAL_GROUP btm_ble_min_conn_interval_groups[BTM_BLE_MAX_CONN_INTERVAL_GROUPS];
#endif // #if (BLE_FEAT_SHORTER_CONN_INTERVALS == TRUE)

#define INVALID_VALUE_8BIT    0XFF
#define INVALID_VALUE_16BIT   0XFFFF
#define INVALID_VALUE_32BIT   0XFFFFFFFF

extern BOOLEAN BTM_GetLocalResolvablePrivateAddr(BD_ADDR bda);
extern void BTM_UpdateAddrInfor(uint8_t addr_type, BD_ADDR bda);
extern void BTM_BleSetStaticAddr(BD_ADDR rand_addr);
#if (BLE_SCAN_OWN_ADDR_SEPARATE == TRUE)
extern uint32_t BTM_BleUpdateOwnTypeForScan(uint8_t *own_bda_type);
#else
extern uint32_t BTM_BleUpdateOwnType(uint8_t *own_bda_type);
#endif
#if (BLE_50_EXTEND_ADV_EN == TRUE)
static tBTM_STATUS btm_ble_ext_adv_params_validate(tBTM_BLE_GAP_EXT_ADV_PARAMS *params);
static tBTM_STATUS btm_ble_ext_adv_set_data_validate(UINT8 instance, UINT16 len, UINT8 *data,
                                                       BOOLEAN is_scan_rsp, BOOLEAN is_periodic);

typedef struct {
    uint16_t ter_con_handle;
    bool invalid;
    bool enabled;
    UINT8 instance;
    int duration;
    int max_events;
} tBTM_EXT_ADV_RECORD;

tBTM_EXT_ADV_RECORD adv_record[MAX_BLE_ADV_INSTANCE] = {0};
#endif // #if (BLE_50_EXTEND_ADV_EN == TRUE)

#if (BLE_50_EXTEND_SYNC_EN == TRUE)
#if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
/* Create sync retry control block */
typedef struct {
    bool in_use;                                /* Whether sync creation is in progress */
    uint8_t retry_count;                        /* Current retry count */
    tBTM_BLE_Periodic_Sync_Params params;       /* Saved sync parameters for retry */
} tBTM_BLE_SYNC_RETRY_CB;

static tBTM_BLE_SYNC_RETRY_CB sync_retry_cb = {0};

static bool btm_ble_sync_retry_params_match(const tBTM_BLE_PERIOD_ADV_SYNC_ESTAB *estab)
{
    /* A failed LE Periodic Advertising Sync Established event does not have
     * valid SID or address fields (Core Vol 4 Part E 4.5.1). Only one
     * create-sync command is pending, so host state is enough. */
    return (estab != NULL && sync_retry_cb.in_use);
}
#endif // #if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
#endif // #if (BLE_50_EXTEND_SYNC_EN == TRUE)

extern void btm_ble_inter_set(bool extble_inter);

void btm_ble_extendadvcb_init(void)
{
    memset(&extend_adv_cb, 0, sizeof(tBTM_BLE_EXTENDED_CB));
    /* Do not clear ble_5_hci_cb here: BTM_BleGapRegisterCallback() is called
     * from btc_init() before btu_init_core()/btm_init(). Clearing it would
     * drop the already-registered BTC/ISO/Mesh GAP callback. BSS starts as
     * NULL; btm_ble_extendadvcb_deinit() clears it on stack teardown. */
#if (BLE_50_EXTEND_SYNC_EN == TRUE) && (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    memset(&sync_retry_cb, 0, sizeof(sync_retry_cb));
#endif
}

void btm_ble_extendadvcb_deinit(void)
{
    ble_5_hci_cb = NULL;
#if (BLE_50_EXTEND_SYNC_EN == TRUE) && (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    sync_retry_cb.in_use = false;
    sync_retry_cb.retry_count = 0;
    memset(&sync_retry_cb.params, 0, sizeof(sync_retry_cb.params));
#endif
}
#if (BLE_50_EXTEND_ADV_EN == TRUE)
void btm_ble_advrecod_init(void)
{
    for (uint8_t i = 0; i < MAX_BLE_ADV_INSTANCE; i++) {
        adv_record[i].ter_con_handle = INVALID_VALUE_16BIT;
        adv_record[i].invalid = false;
        adv_record[i].enabled = false;
        adv_record[i].instance = INVALID_VALUE_8BIT;
        adv_record[i].duration = INVALID_VALUE_32BIT;
        adv_record[i].max_events = INVALID_VALUE_32BIT;
    }
}
#endif // #if (BLE_50_EXTEND_ADV_EN == TRUE)

void BTM_BleGapRegisterCallback(tBTM_BLE_5_HCI_CBACK cb)
{
    if (cb) {
        ble_5_hci_cb = cb;
    } else {
        BTM_TRACE_ERROR("register fail, cb is NULL");
    }
}

static BOOLEAN btm_ble_5_gap_is_cmd_complete_evt(tBTM_BLE_5_GAP_EVENT event)
{
    switch (event) {
#if (BLE_50_EXTEND_SCAN_EN == TRUE)
    case BTM_BLE_5_GAP_EXT_ADV_REPORT_EVT:
    case BTM_BLE_5_GAP_SCAN_TIMEOUT_EVT:
#endif
#if (BLE_50_EXTEND_ADV_EN == TRUE)
    case BTM_BLE_5_GAP_SCAN_REQ_RECEIVED_EVT:
    case BTM_BLE_5_GAP_ADV_TERMINATED_EVT:
#endif
    case BTM_BLE_5_GAP_CHANNEL_SELETE_ALGORITHM_EVT:
#if (BLE_50_EXTEND_SYNC_EN == TRUE)
    case BTM_BLE_5_GAP_PERIODIC_ADV_REPORT_EVT:
    case BTM_BLE_5_GAP_PERIODIC_ADV_SYNC_LOST_EVT:
    case BTM_BLE_5_GAP_PERIODIC_ADV_SYNC_ESTAB_EVT:
#endif
#if (BLE_FEAT_PERIODIC_ADV_SYNC_TRANSFER == TRUE)
    case BTM_BLE_GAP_PERIODIC_ADV_SYNC_TRANS_RECV_EVT:
#endif
#if (BLE_FEAT_POWER_CONTROL_EN == TRUE)
    case BTM_BLE_GAP_PATH_LOSS_THRESHOLD_EVT:
    case BTM_BLE_GAP_TRANMIT_POWER_REPORTING_EVT:
#endif
#if (BLE_FEAT_CONN_SUBRATING == TRUE)
    case BTM_BLE_GAP_SUBRATE_CHANGE_EVT:
#endif
#if (BT_BLE_FEAT_PAWR_EN == TRUE)
    case BTM_BLE_GAP_PERIODIC_ADV_SUBEVT_DATA_REQUEST_EVT:
    case BTM_BLE_GAP_PERIODIC_ADV_RESPONSE_REPORT_EVT:
#endif
#if (BT_BLE_FEAT_CHANNEL_SOUNDING == TRUE)
    case BTM_BLE_GAP_CS_SUBEVENT_RESULT_EVT:
    case BTM_BLE_GAP_CS_SUBEVENT_RESULT_CONTINUE_EVT:
#endif
#if (BLE_FEAT_ADV_MONITOR == TRUE)
    case BTM_BLE_5_GAP_MONITOR_ADV_REPORT_EVT:
#endif
#if (BLE_FEAT_SHORTER_CONN_INTERVALS == TRUE)
    case BTM_BLE_5_GAP_CONN_RATE_CHANGE_EVT:
#endif
#if (BLE_FEAT_LE_UTP == TRUE)
    case BTM_BLE_5_GAP_UTP_RECEIVE_EVT:
#endif
        return FALSE;
    default:
        return TRUE;
    }
}

void BTM_ExtBleCallbackTrigger(tBTM_BLE_5_GAP_EVENT event, tBTM_BLE_5_GAP_CB_PARAMS *params)
{
    if (params && btm_ble_5_gap_is_cmd_complete_evt(event) && params->status == BTM_SUCCESS) {
        btm_ble_inter_set(true);
    }
    if (ble_5_hci_cb) {
        ble_5_hci_cb(event, params);
    } else {
        BTM_TRACE_ERROR("ble_5_hci_cb is NULL");
    }
}

/* BLE 5.0 GAP APIs below are only invoked from BTA (bta_dm_act.c), which passes
 * BD_ADDR and payload buffers as embedded struct members or stack locals — never
 * NULL. Pointer NULL checks are done in BTC/BTA where needed; BTM only validates
 * semantic preconditions that affect host state (e.g. p_lcb exists, adv instance
 * configured). HCI parameter range/format checks (addr_type, sid, scan_duplicate,
 * phy_mask, interval, etc.) are left to the controller — invalid values are
 * rejected via Command Status/Complete and do not corrupt host state. */

tBTM_STATUS BTM_BleReadPhy(BD_ADDR bd_addr, UINT8 *tx_phy, UINT8 *rx_phy)
{
    tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(bd_addr, BT_TRANSPORT_LE);
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!p_lcb) {
        cb_params.read_phy.status = BTM_ILLEGAL_VALUE;
        memcpy(cb_params.read_phy.addr, bd_addr, BD_ADDR_LEN);

        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_PHY_COMPLETE_EVT, &cb_params);
        BTM_TRACE_ERROR("%s, invalid parameters", __func__);
        return BTM_ILLEGAL_VALUE;
    }

    btsnd_hcic_ble_read_phy(p_lcb->handle);

    return BTM_SUCCESS;
}

tBTM_STATUS BTM_BleSetPreferDefaultPhy(UINT8 tx_phy_mask, UINT8 rx_phy_mask)
{
    UINT8 all_phys = 0;
    if (tx_phy_mask == 0) {
        all_phys |= BTM_BLE_GAP_PHY_NO_TX_PREF_MASK;
    }
    if (rx_phy_mask == 0) {
        all_phys |= BTM_BLE_GAP_PHY_NO_RX_PREF_MASK;
    }
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_prefered_default_phy(all_phys, tx_phy_mask, rx_phy_mask)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s, fail to send the hci command, the error code = 0x%x",
                        __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.set_perf_def_phy.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_PREFERED_DEFAULT_PHY_COMPLETE_EVT, &cb_params);

    return status;

}

tBTM_STATUS BTM_BleSetPreferPhy(BD_ADDR bd_addr, UINT8 all_phys, UINT8 tx_phy_mask,
                                           UINT8 rx_phy_mask, UINT16 phy_options)
{
    tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(bd_addr, BT_TRANSPORT_LE);
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!p_lcb) {
        cb_params.status = BTM_ILLEGAL_VALUE;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_PREFERED_PHY_COMPLETE_EVT, &cb_params);
        BTM_TRACE_ERROR("%s, invalid parameters", __func__);
        return BTM_ILLEGAL_VALUE;
    }



    if (!btsnd_hcic_ble_set_phy(p_lcb->handle, all_phys, tx_phy_mask, rx_phy_mask, phy_options)) {
        cb_params.status = BTM_ILLEGAL_VALUE;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_PREFERED_PHY_COMPLETE_EVT, &cb_params);
        return BTM_ILLEGAL_VALUE;
    }


    return BTM_SUCCESS;
}

#if (BLE_50_EXTEND_ADV_EN == TRUE)
tBTM_STATUS BTM_BleSetExtendedAdvRandaddr(UINT8 instance, BD_ADDR rand_addr)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    /* rand_addr: BTA ble_set_ext_adv_rand_addr.rand_addr (embedded), never NULL */
    if (instance >= MAX_BLE_ADV_INSTANCE) {
        status = BTM_ILLEGAL_VALUE;
        goto end;
    }

    /*
        A static address is a 48-bit randomly generated address and shall meet the following requirements:
        • The two most significant bits of the address shall be equal to 1
        • All bits of the random part of the address shall not be equal to 1
        • All bits of the random part of the address shall not be equal to 0
    */
    BD_ADDR invalid_rand_addr_a, invalid_rand_addr_b;
    memset(invalid_rand_addr_a, 0xff, sizeof(BD_ADDR));
    memset(invalid_rand_addr_b, 0x00, sizeof(BD_ADDR));
    if((rand_addr[0] & BT_STATIC_RAND_ADDR_MASK) == BT_STATIC_RAND_ADDR_MASK) {
        invalid_rand_addr_b[0] = invalid_rand_addr_b[0] | BT_STATIC_RAND_ADDR_MASK;
        if (memcmp(invalid_rand_addr_a, rand_addr, BD_ADDR_LEN) == 0
        || memcmp(invalid_rand_addr_b, rand_addr, BD_ADDR_LEN) == 0) {
            status = BTM_ILLEGAL_VALUE;
            goto end;
        }
    } else if ((rand_addr[0] | BT_NON_RPA_MASK) == BT_NON_RPA_MASK) {
        invalid_rand_addr_a[0] = invalid_rand_addr_a[0] & BT_NON_RPA_MASK;
        if (memcmp(invalid_rand_addr_a, rand_addr, BD_ADDR_LEN) == 0
        || memcmp(invalid_rand_addr_b, rand_addr, BD_ADDR_LEN) == 0) {
            status = BTM_ILLEGAL_VALUE;
            goto end;
        }
    } else {
        BTM_TRACE_ERROR("%s invalid random address", __func__);
        status = BTM_ILLEGAL_VALUE;
        goto end;
    }

    // set random address
    if((err = btsnd_hcic_ble_set_extend_rand_address(instance, rand_addr)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s, fail to send the hci command, the error code = 0x%x",
                        __func__, err);
        status = BTM_HCI_ERROR | err;
    } else {
        memcpy(extend_adv_cb.inst[instance].rand_addr, rand_addr, BD_ADDR_LEN);
        extend_adv_cb.inst[instance].rand_addr_set = TRUE;
        /* esp_ble_gap_get_local_used_addr() reads only the global addr_mgnt_cb,
         * so a connectable set has to publish its address there even though
         * per-set state is what multi-ADV relies on. This does not bring back
         * the multi-ADV pairing failure: btm_ble_adjust_conn_addr_for_ext_adv()
         * and smp_build_id_addr_cmd() consult extend_adv_cb.inst[] first, so
         * the global slot no longer feeds SMP c1/f5/f6.
         * Only Own_Address_Type 0x01 / 0x03 put this address on air, and only
         * a static random address can live in static_rand_addr; skip NRPA so
         * private_addr/own_addr_type cannot diverge from exist_addr_bit. */
        if (extend_adv_cb.inst[instance].configured && extend_adv_cb.inst[instance].connectable &&
                (extend_adv_cb.inst[instance].own_addr_type == BLE_ADDR_RANDOM ||
                 extend_adv_cb.inst[instance].own_addr_type == BLE_ADDR_RANDOM_ID) &&
                BTM_BLE_IS_STATIC_RAND_BDA(rand_addr)) {
            BTM_BleSetStaticAddr(rand_addr);
            BTM_UpdateAddrInfor(BLE_ADDR_RANDOM, rand_addr);
        }
    }

end:
    cb_params.set_ext_rand_addr.status = status;
    cb_params.set_ext_rand_addr.instance = instance;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_EXT_ADV_SET_RAND_ADDR_COMPLETE_EVT, &cb_params);

    return status;

}
tBTM_STATUS BTM_BleSetExtendedAdvParams(UINT8 instance, tBTM_BLE_GAP_EXT_ADV_PARAMS *params)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    tBLE_ADDR_TYPE identity_addr_type;
#if (CONTROLLER_RPA_LIST_ENABLE == FALSE)
    BD_ADDR rand_addr;
#endif

    if (instance >= MAX_BLE_ADV_INSTANCE) {
        status = BTM_ILLEGAL_VALUE;
         BTM_TRACE_ERROR("%s invalid instance %d", __func__, instance);
        goto end;
    }

    if ((status = btm_ble_ext_adv_params_validate(params)) != BTM_SUCCESS) {
        BTM_TRACE_ERROR("%s, invalid extend adv params.", __func__);
        goto end;
    }

    /* Capture identity type before host-RPA rewrite of params->own_addr_type. */
    identity_addr_type = params->own_addr_type;

#if (CONTROLLER_RPA_LIST_ENABLE == FALSE)
    BOOLEAN set_rpa_rand_addr = FALSE;
    // if own_addr_type == BLE_ADDR_PUBLIC_ID or BLE_ADDR_RANDOM_ID,
    if((params->own_addr_type == BLE_ADDR_PUBLIC_ID || params->own_addr_type == BLE_ADDR_RANDOM_ID) && BTM_GetLocalResolvablePrivateAddr(rand_addr)) {
        params->own_addr_type = BLE_ADDR_RANDOM;
        set_rpa_rand_addr = TRUE;
    } else if(params->own_addr_type == BLE_ADDR_PUBLIC_ID){
        params->own_addr_type = BLE_ADDR_PUBLIC;
    } else if (params->own_addr_type == BLE_ADDR_RANDOM_ID) {
        params->own_addr_type = BLE_ADDR_RANDOM;
    }
#else
    /* Controller owns the RPA list, so the host knows the type but not the
     * on-air address. Kept for esp_ble_gap_get_local_used_addr(), which has no
     * other source; the address itself still comes from the global slot set by
     * esp_ble_gap_set_rand_addr(). */
    btm_cb.ble_ctr_cb.addr_mgnt_cb.own_addr_type = params->own_addr_type;
#endif /* (CONTROLLER_RPA_LIST_ENABLE == FALSE) */
#if (BT_BLE_FEAT_ADV_CODING_SELECTION == TRUE)
    if ((err = btsnd_hcic_ble_set_ext_adv_params_v2(instance, params->type, params->interval_min, params->interval_max,
                                      params->channel_map, params->own_addr_type, params->peer_addr_type,
                                      params->peer_addr, params->filter_policy, params->tx_power,
                                      params->primary_phy, params->max_skip,
                                      params->secondary_phy, params->sid, params->scan_req_notif,
                                      params->primary_adv_phy_options, params->secondary_adv_phy_options)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE EA SetParams: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
        goto end;
    }
#else
    if ((err = btsnd_hcic_ble_set_ext_adv_params(instance, params->type, params->interval_min, params->interval_max,
                                      params->channel_map, params->own_addr_type, params->peer_addr_type,
                                      params->peer_addr, params->filter_policy, params->tx_power,
                                      params->primary_phy, params->max_skip,
                                      params->secondary_phy, params->sid, params->scan_req_notif)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE EA SetParams: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
        goto end;
    }
#endif // (BT_BLE_FEAT_ADV_CODING_SELECTION == TRUE)

    if (params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_CONNECTABLE) {
        extend_adv_cb.inst[instance].connectable = true;
    } else {
        extend_adv_cb.inst[instance].connectable = false;
    }

    if (params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_SCANNABLE) {
        extend_adv_cb.inst[instance].scannable = true;
    } else {
        extend_adv_cb.inst[instance].scannable = false;
    }

    if (params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_LEGACY) {
        extend_adv_cb.inst[instance].legacy_pdu = true;
    } else {
        extend_adv_cb.inst[instance].legacy_pdu = false;
    }

    if (params->type & (BTM_BLE_GAP_SET_EXT_ADV_PROP_DIRECTED |
                        BTM_BLE_GAP_SET_EXT_ADV_PROP_HD_DIRECTED)) {
        extend_adv_cb.inst[instance].directed = true;
    } else {
        extend_adv_cb.inst[instance].directed = false;
    }

    extend_adv_cb.inst[instance].configured = true;
    /* Record the post-fallback on-air address type for per-set conn_addr fixup. */
    extend_adv_cb.inst[instance].own_addr_type = params->own_addr_type;
    extend_adv_cb.inst[instance].id_addr_type = identity_addr_type;

#if (CONTROLLER_RPA_LIST_ENABLE == FALSE)
    if (set_rpa_rand_addr) {
        if((err = btsnd_hcic_ble_set_extend_rand_address(instance, rand_addr)) != HCI_SUCCESS) {
            BTM_TRACE_ERROR("LE EA SetParams: set rand addr cmd err=0x%x", err);
            status = BTM_HCI_ERROR | err;
            goto end;
        }
        memcpy(extend_adv_cb.inst[instance].rand_addr, rand_addr, BD_ADDR_LEN);
        extend_adv_cb.inst[instance].rand_addr_set = TRUE;
        /* Host-generated RPA is the on-air address for this set; publish it so
         * esp_ble_gap_get_local_used_addr() does not report the stale identity.
         * Not fed to SMP: smp_build_id_addr_cmd() rejects a non-static-random
         * per-set address and falls back to static_rand_addr. */
        BTM_UpdateAddrInfor(BLE_ADDR_RANDOM, rand_addr);
    }
#endif /* (CONTROLLER_RPA_LIST_ENABLE == FALSE) */

end:
    cb_params.set_params.status = status;
    cb_params.set_params.instance = instance;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_EXT_ADV_SET_PARAMS_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BleConfigExtendedAdvDataRaw(BOOLEAN is_scan_rsp, UINT8 instance, UINT16 len, UINT8 *data)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    UINT16 rem_len = len;
    UINT8 operation = 0;
    UINT16 data_offset = 0;


    if ((status = btm_ble_ext_adv_set_data_validate(instance, len, data, is_scan_rsp, FALSE)) != BTM_SUCCESS) {
        BTM_TRACE_ERROR("%s, invalid extend adv data.", __func__);
        goto end;
    }

    do {
        UINT8 send_data_len = (rem_len > BTM_BLE_EXT_ADV_DATA_LEN_MAX) ? BTM_BLE_EXT_ADV_DATA_LEN_MAX : rem_len;
        if (len <= BTM_BLE_EXT_ADV_DATA_LEN_MAX) {
            operation = BTM_BLE_ADV_DATA_OP_COMPLETE;
        } else {
            if (rem_len == len) {
                operation = BTM_BLE_ADV_DATA_OP_FIRST_FRAG;
            } else if (rem_len <= BTM_BLE_EXT_ADV_DATA_LEN_MAX) {
                operation = BTM_BLE_ADV_DATA_OP_LAST_FRAG;
            } else {
                operation = BTM_BLE_ADV_DATA_OP_INTERMEDIATE_FRAG;
            }
        }
        if (!is_scan_rsp) {
            if ((err = btsnd_hcic_ble_set_ext_adv_data(instance, operation, 0, send_data_len, (data == NULL) ? NULL : &data[data_offset])) != HCI_SUCCESS) {
                BTM_TRACE_ERROR("LE EA SetAdvData: cmd err=0x%x", err);
                status = BTM_HCI_ERROR | err;
                break;
            }
        } else {
            if ((err = btsnd_hcic_ble_set_ext_adv_scan_rsp_data(instance, operation, 0, send_data_len, (data == NULL) ? NULL : &data[data_offset])) != HCI_SUCCESS) {
                BTM_TRACE_ERROR("LE EA SetScanRspData: cmd err=0x%x", err);
                status = BTM_HCI_ERROR | err;
                break;
            }
        }

        rem_len -= send_data_len;
        data_offset += send_data_len;
    } while (rem_len);

end:
    if (is_scan_rsp) {
        cb_params.scan_rsp_data_set.status = status;
        cb_params.scan_rsp_data_set.instance = instance;
    } else {
        cb_params.adv_data_set.status = status;
        cb_params.adv_data_set.instance = instance;
    }

    BTM_ExtBleCallbackTrigger(is_scan_rsp ? BTM_BLE_5_GAP_EXT_SCAN_RSP_DATA_SET_COMPLETE_EVT : BTM_BLE_5_GAP_EXT_ADV_DATA_SET_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BleStartExtAdv(BOOLEAN enable, UINT8 num, tBTM_BLE_EXT_ADV *ext_adv)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    UINT8 *instance = NULL;
    UINT16 *duration = NULL;
    UINT8 *max_events = NULL;

    // when enable = true, ext_adv = NULL or num = 0, goto end
    if (num > MAX_BLE_ADV_INSTANCE || (num > 0 && !ext_adv) || (enable && num == 0)) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid parameters", __func__);
        goto end;
    }

    if (num != 0 && ext_adv != NULL) {
        for (int i = 0; i < num; i++) {
            if (ext_adv[i].instance >= MAX_BLE_ADV_INSTANCE) {
                status = BTM_ILLEGAL_VALUE;
                BTM_TRACE_ERROR("%s instance ID %d out of range", __func__, ext_adv[i].instance);
                goto end;
            }
        }

        instance = osi_malloc(num);
        duration = osi_malloc(num*sizeof(UINT16));
        max_events = osi_malloc(num*sizeof(UINT8));

        if (!instance || !duration || !max_events) {
            status = BTM_NO_RESOURCES;
            BTM_TRACE_ERROR("%s invalid parameters", __func__);
            goto end;
        }

        for (int i = 0; i < num; i++) {
            instance[i] = ext_adv[i].instance;
            duration[i] = ext_adv[i].duration;
            max_events[i] = ext_adv[i].max_events;
        }

        if ((err = btsnd_hcic_ble_ext_adv_enable(enable, num, instance,
                                      duration, max_events)) != HCI_SUCCESS) {
            BTM_TRACE_ERROR("LE EA En=%d: cmd err=0x%x", enable, err);
            status = BTM_HCI_ERROR | err;
        }
    } else {
        // enable = false, num == 0 or ext_adv = NULL

        if ((err = btsnd_hcic_ble_ext_adv_enable(enable, num, NULL, NULL, NULL)) != HCI_SUCCESS) {
            BTM_TRACE_ERROR("LE EA En=%d: cmd err=0x%x", enable, err);
            status = BTM_HCI_ERROR | err;
        }
        goto end;
    }



end:
    if (instance) {
        osi_free(instance);
    }
    if (duration) {
        osi_free(duration);
    }
    if (max_events) {
        osi_free(max_events);
    }

    if (!enable && status == BTM_SUCCESS) {
        // disable all ext adv
        if(num == 0) {

            for (uint8_t i = 0; i < MAX_BLE_ADV_INSTANCE; i++)
            {
                adv_record[i].ter_con_handle = INVALID_VALUE_16BIT;
                adv_record[i].invalid = false;
                adv_record[i].enabled = false;
                adv_record[i].instance = INVALID_VALUE_8BIT;
                adv_record[i].duration = INVALID_VALUE_32BIT;
                adv_record[i].max_events = INVALID_VALUE_32BIT;
            }
        } else {
            for (uint8_t i = 0; i < num; i++)
            {
                uint8_t index = ext_adv[i].instance;
                if (index >= MAX_BLE_ADV_INSTANCE) {
                    continue;
                }
                adv_record[index].ter_con_handle = INVALID_VALUE_16BIT;
                adv_record[index].invalid = false;
                adv_record[index].enabled = false;
                adv_record[index].instance = INVALID_VALUE_8BIT;
                adv_record[index].duration = INVALID_VALUE_32BIT;
                adv_record[index].max_events = INVALID_VALUE_32BIT;
            }
        }
    }
    // start extend adv success, save the adv information
    if(enable && status == BTM_SUCCESS) {
        for (uint8_t i = 0; i < num; i++)
        {
            uint8_t index = ext_adv[i].instance;
            if (index >= MAX_BLE_ADV_INSTANCE) {
                continue;
            }
            adv_record[index].ter_con_handle = INVALID_VALUE_16BIT;
            adv_record[index].invalid = true;
            adv_record[index].enabled = true;
            adv_record[index].instance = ext_adv[i].instance;
            adv_record[index].duration = ext_adv[i].duration;
            adv_record[index].max_events = ext_adv[i].max_events;
        }
    }

    cb_params.adv_start.status = status;
    num = (num > MAX_BLE_ADV_INSTANCE) ? MAX_BLE_ADV_INSTANCE : num;
    cb_params.adv_start.instance_num = num;
    if (ext_adv) {
        for (uint8_t i = 0; i < num; i++) {
            cb_params.adv_start.instance[i] = ext_adv[i].instance;
        }
    }

    BTM_ExtBleCallbackTrigger(enable ? BTM_BLE_5_GAP_EXT_ADV_START_COMPLETE_EVT : BTM_BLE_5_GAP_EXT_ADV_STOP_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BleStartExtAdvRestart(uint16_t con_handle)
{
   tBTM_BLE_EXT_ADV ext_adv;
   uint8_t index = INVALID_VALUE_8BIT;
   for (uint8_t i = 0; i < MAX_BLE_ADV_INSTANCE; i++)
   {
       if(adv_record[i].ter_con_handle == con_handle) {
           index = i;
           break;
       }
    }

    if((index >= MAX_BLE_ADV_INSTANCE) || (!adv_record[index].invalid)) {
        BTM_TRACE_WARNING("%s failed to find extend adv, adv_handle %u con_handle %u", __func__, index, con_handle);
        return BTM_WRONG_MODE;
    }

    /* By design the extended advertising is restarted after every failed
     * connection establishment with no upper bound, so no max-retry check
     * is performed here. */
    BTM_TRACE_DEBUG("remote device did not receive aux connect response, retatrt the extend adv to reconnect, adv handle %d con_handle %d\n", index, con_handle);
    ext_adv.instance = adv_record[index].instance;
    ext_adv.duration = adv_record[index].duration;
    ext_adv.max_events = adv_record[index].max_events;
    return BTM_BleStartExtAdv(true, 1, &ext_adv);
}

/*******************************************************************************
**
** Function         BTM_BleGetExtAdvInstByConHandle
**
** Description      Map an LE connection handle to the ext-adv instance
**                  whose adv-set-terminated event reported it.
**
** Returns          instance index on success, 0xFF if no match.
**
*******************************************************************************/
UINT8 BTM_BleGetExtAdvInstByConHandle(UINT16 con_handle)
{
    if (con_handle == INVALID_VALUE_16BIT) {
        return 0xFF;
    }
    for (UINT8 i = 0; i < MAX_BLE_ADV_INSTANCE; i++) {
        /* configured + connectable guard prevents an all-zero slot from
         * spuriously matching a real conn_handle == 0. */
        if (adv_record[i].ter_con_handle == con_handle &&
            extend_adv_cb.inst[i].configured &&
            extend_adv_cb.inst[i].connectable) {
            return i;
        }
    }
    return 0xFF;
}

/*******************************************************************************
**
** Function         btm_ble_clear_ext_adv_ter_con_handle
**
** Description      Clear stale ter_con_handle entries when an ACL link goes
**                  down so a reused connection handle cannot map to the
**                  wrong ext-adv instance.
**
** Returns          void
**
*******************************************************************************/
void btm_ble_clear_ext_adv_ter_con_handle(UINT16 con_handle)
{
    con_handle = HCID_GET_HANDLE(con_handle);
    for (UINT8 i = 0; i < MAX_BLE_ADV_INSTANCE; i++) {
        if (adv_record[i].ter_con_handle == con_handle) {
            adv_record[i].ter_con_handle = INVALID_VALUE_16BIT;
        }
    }
}

tBTM_STATUS BTM_BleExtAdvSetRemove(UINT8 instance)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (instance >= MAX_BLE_ADV_INSTANCE) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid instance %d", __func__, instance);
        goto end;
    }

    if ((err = btsnd_hcic_ble_remove_adv_set(instance)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE EAS Rm: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    } else {
        extend_adv_cb.inst[instance].configured = false;
        extend_adv_cb.inst[instance].legacy_pdu = false;
        extend_adv_cb.inst[instance].directed = false;
        extend_adv_cb.inst[instance].scannable = false;
        extend_adv_cb.inst[instance].connectable = false;
        extend_adv_cb.inst[instance].own_addr_type = BLE_ADDR_PUBLIC;
        extend_adv_cb.inst[instance].id_addr_type = BLE_ADDR_PUBLIC;
        extend_adv_cb.inst[instance].rand_addr_set = FALSE;
        memset(extend_adv_cb.inst[instance].rand_addr, 0, BD_ADDR_LEN);
        /* Fully reset the per-set record, consistent with BTM_BleExtAdvSetClear(). */
        adv_record[instance].ter_con_handle = INVALID_VALUE_16BIT;
        adv_record[instance].invalid = false;
        adv_record[instance].enabled = false;
        adv_record[instance].instance = INVALID_VALUE_8BIT;
        adv_record[instance].duration = INVALID_VALUE_32BIT;
        adv_record[instance].max_events = INVALID_VALUE_32BIT;
    }

end:

    cb_params.adv_start.status = status;
    cb_params.adv_start.instance_num = 1;
    cb_params.adv_start.instance[0] = instance;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_EXT_ADV_SET_REMOVE_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BleExtAdvSetClear(void)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_clear_adv_set()) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE EAS Clr: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    } else {
        for (uint8_t i = 0; i < MAX_BLE_ADV_INSTANCE; i++) {
            extend_adv_cb.inst[i].configured = false;
            extend_adv_cb.inst[i].legacy_pdu = false;
            extend_adv_cb.inst[i].directed = false;
            extend_adv_cb.inst[i].scannable = false;
            extend_adv_cb.inst[i].connectable = false;
            extend_adv_cb.inst[i].own_addr_type = BLE_ADDR_PUBLIC;
            extend_adv_cb.inst[i].id_addr_type = BLE_ADDR_PUBLIC;
            extend_adv_cb.inst[i].rand_addr_set = FALSE;
            memset(extend_adv_cb.inst[i].rand_addr, 0, BD_ADDR_LEN);
            /* Fully reset the per-set record, consistent with
             * btm_ble_advrecod_init() and the disable-all path. Resetting only
             * ter_con_handle would leave 'enabled' (and the rest) stale, making
             * btm_ble_ext_adv_active_count() report sets that the controller
             * has already removed. */
            adv_record[i].ter_con_handle = INVALID_VALUE_16BIT;
            adv_record[i].invalid = false;
            adv_record[i].enabled = false;
            adv_record[i].instance = INVALID_VALUE_8BIT;
            adv_record[i].duration = INVALID_VALUE_32BIT;
            adv_record[i].max_events = INVALID_VALUE_32BIT;
        }
    }

    cb_params.adv_start.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_EXT_ADV_SET_CLEAR_COMPLETE_EVT, &cb_params);

    return status;
}
#endif // #if (BLE_50_EXTEND_ADV_EN == TRUE)

#if (BLE_50_PERIODIC_ADV_EN == TRUE)
tBTM_STATUS BTM_BlePeriodicAdvSetParams(UINT8 instance, tBTM_BLE_Periodic_Adv_Params *params)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (instance >= MAX_BLE_ADV_INSTANCE) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid instance %d", __func__, instance);
        goto end;
    }

    if (!extend_adv_cb.inst[instance].configured ||
        extend_adv_cb.inst[instance].scannable ||
        extend_adv_cb.inst[instance].connectable ||
        extend_adv_cb.inst[instance].legacy_pdu) {
        BTM_TRACE_ERROR("%s, instance = %d, Before set the periodic adv parameters, please configure the the \
                extend adv to nonscannable and nonconnectable first, and it shouldn't include the legacy bit.", __func__, instance);
        status = BTM_ILLEGAL_VALUE;
        goto end;
    }

#if (BT_BLE_FEAT_PAWR_EN == TRUE)
    if ((err = btsnd_hcic_ble_set_periodic_adv_params_v2(instance, params->interval_min, params->interval_max,
                                                params->properties, params->num_subevents, params->subevent_interval,
                                                params->rsp_slot_delay, params->rsp_slot_spacing, params->num_rsp_slots)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA SetParams_V2: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }
#else
    if ((err = btsnd_hcic_ble_set_periodic_adv_params(instance, params->interval_min,
                                               params->interval_max, params->properties)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA SetParams: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }
#endif // (BT_BLE_FEAT_PAWR_EN == TRUE)

end:

    cb_params.per_adv_set_params.status = status;
    cb_params.per_adv_set_params.instance = instance;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_SET_PARAMS_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BlePeriodicAdvCfgDataRaw(UINT8 instance, UINT16 len, UINT8 *data,BOOLEAN only_update_did)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    uint16_t rem_len = len;
    UINT8 operation = 0;
    UINT16 data_offset = 0;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    if (only_update_did)
    {
        len = 0;
        data = NULL;
        rem_len = 0;
        operation = BTM_BLE_ADV_DATA_OP_UNCHANGED_DATA;
    }

    if ((status = btm_ble_ext_adv_set_data_validate(instance, len, data, FALSE, TRUE)) != BTM_SUCCESS) {
       BTM_TRACE_ERROR("%s, invalid extend adv data.", __func__);
       goto end;
    }

    do {
        UINT8 send_data_len = (rem_len > BTM_BLE_PERIODIC_ADV_DATA_LEN_MAX) ? BTM_BLE_PERIODIC_ADV_DATA_LEN_MAX : rem_len;

        if (len <= BTM_BLE_PERIODIC_ADV_DATA_LEN_MAX) {
            if (!only_update_did) {
                operation = BTM_BLE_ADV_DATA_OP_COMPLETE;
            }
        } else {
            if (rem_len == len) {
                operation = BTM_BLE_ADV_DATA_OP_FIRST_FRAG;
            } else if (rem_len <= BTM_BLE_PERIODIC_ADV_DATA_LEN_MAX) {
                operation = BTM_BLE_ADV_DATA_OP_LAST_FRAG;
            } else {
	        operation = BTM_BLE_ADV_DATA_OP_INTERMEDIATE_FRAG;
	    }
        }

        if ((err = btsnd_hcic_ble_set_periodic_adv_data(instance, operation, send_data_len, (data == NULL)? NULL : &data[data_offset])) != HCI_SUCCESS) {
            BTM_TRACE_ERROR("LE PA SetData: cmd err=0x%x", err);
            status = BTM_HCI_ERROR | err;
            break;
        }

        rem_len -= send_data_len;
        data_offset += send_data_len;
    } while(rem_len);

end:
    cb_params.per_adv_data_set.status = status;
    cb_params.per_adv_data_set.instance = instance;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_DATA_SET_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BlePeriodicAdvEnable(UINT8 instance, UINT8 enable)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (instance >= MAX_BLE_ADV_INSTANCE) {
        BTM_TRACE_ERROR("%s, invalid instance %d", __func__, instance);
        status = BTM_ILLEGAL_VALUE;
        goto end;
    }

    if ((err = btsnd_hcic_ble_periodic_adv_enable(enable, instance)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA En=%d: cmd err=0x%x", enable, err);
        status = BTM_HCI_ERROR | err;
    }

end:
    if (enable) {
        cb_params.per_adv_start.status = status;
        cb_params.per_adv_start.instance = instance;
    } else {
        cb_params.per_adv_stop.status = status;
        cb_params.per_adv_stop.instance = instance;
    }

    BTM_ExtBleCallbackTrigger(enable ? BTM_BLE_5_GAP_PERIODIC_ADV_START_COMPLETE_EVT : BTM_BLE_5_GAP_PERIODIC_ADV_STOP_COMPLETE_EVT, &cb_params);

    return status;

}
#endif // #if (BLE_50_PERIODIC_ADV_EN == TRUE)

#if (BLE_50_EXTEND_SYNC_EN == TRUE)
tBTM_STATUS BTM_BlePeriodicAdvCreateSync(tBTM_BLE_Periodic_Sync_Params *params)
{
    //tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s, the parameter is NULL.", __func__);
        goto end;
    }

    if ((params->sync_timeout < 0x0a || params->sync_timeout > 0x4000)
        || (params->filter_policy > 0x01)
#if (BLE_FEAT_CREATE_SYNC_ENH == TRUE)
        || (params->reports_disabled > 0x01)
        || (params->filter_duplicates > 0x01)
#endif // (BLE_FEAT_CREATE_SYNC_ENH == TRUE)
        /*If the Periodic Advertiser List is not used,
        the Advertising_SID, Advertiser Address_Type, and Advertiser Address
        parameters specify the periodic advertising device to listen to; otherwise they
        shall be ignored.*/
        || (params->filter_policy == 0 && params->addr_type > 0x01)
        || (params->filter_policy == 0 && params->sid > 0xf)
        || (params->skip > 0x01F3)) {
            status = BTM_ILLEGAL_VALUE;
            BTM_TRACE_ERROR("%s, The sync parameters is invalid.", __func__);
            goto end;
    }
#if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    if (sync_retry_cb.in_use) {
        status = BTM_BUSY;
        BTM_TRACE_ERROR("periodic sync creation in progress");
        goto end;
    }
#endif // #if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    uint8_t option = 0x00;
    if (params->filter_policy) {
        SET_BIT(option, 0);
    }

#if (BLE_FEAT_CREATE_SYNC_ENH == TRUE)
    if (params->reports_disabled) {
        SET_BIT(option, 1);
    }
    if (params->filter_duplicates) {
        SET_BIT(option, 2);
    }
#endif // (BLE_FEAT_CREATE_SYNC_ENH == TRUE)
#if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    /* Save parameters for potential retry */
    memcpy(&sync_retry_cb.params, params, sizeof(tBTM_BLE_Periodic_Sync_Params));
    sync_retry_cb.retry_count = 0;
    sync_retry_cb.in_use = true;
#endif // #if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    if (!btsnd_hcic_ble_periodic_adv_create_sync(option, params->sid, params->addr_type,
                                            params->addr,  params->skip, params->sync_timeout, params->sync_cte_type)) {
        BTM_TRACE_ERROR("LE PA CreateSync cmd failed");
        status = BTM_ILLEGAL_VALUE;
#if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
        sync_retry_cb.in_use = false;
#endif // #if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    }

end:
    if(status != BTM_SUCCESS) {
        cb_params.status = status;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_CREATE_SYNC_COMPLETE_EVT, &cb_params);
    }

    return status;
}
#endif // #if (BLE_50_EXTEND_SYNC_EN == TRUE)

void btm_set_phy_callback(UINT8 status)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    cb_params.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_PREFERED_PHY_COMPLETE_EVT, &cb_params);

}

#if (BLE_50_EXTEND_SYNC_EN == TRUE)
void btm_create_sync_callback(UINT8 status)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

#if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    if (status != HCI_SUCCESS) {
        if (sync_retry_cb.retry_count > 0) {
            /* Retry HCI was rejected: app already got CREATE_SYNC_COMPLETE
             * success and is waiting for SYNC_ESTAB. Controller will not send it. */
            cb_params.sync_estab.status = HCI_ERR_CONN_FAILED_ESTABLISHMENT;
            cb_params.sync_estab.sid = sync_retry_cb.params.sid;
            cb_params.sync_estab.adv_addr_type = sync_retry_cb.params.addr_type;
            memcpy(cb_params.sync_estab.adv_addr, sync_retry_cb.params.addr, BD_ADDR_LEN);
            sync_retry_cb.in_use = false;
            sync_retry_cb.retry_count = 0;
            BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_SYNC_ESTAB_EVT, &cb_params);
            return;
        }
        sync_retry_cb.in_use = false;
        sync_retry_cb.retry_count = 0;
    } else if (sync_retry_cb.retry_count > 0) {
        /* Internal 0x3E retry: wait for establish event, not CREATE_SYNC_COMPLETE */
        return;
    }
#endif // #if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)

    cb_params.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_CREATE_SYNC_COMPLETE_EVT, &cb_params);
}
#endif // #if (BLE_50_EXTEND_SYNC_EN == TRUE)

void btm_read_phy_callback(uint8_t hci_status, uint16_t conn_handle, uint8_t tx_phy, uint8_t rx_phy)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tL2C_LCB *p_lcb = l2cu_find_lcb_by_handle(conn_handle);
    if(hci_status != HCI_SUCCESS) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s error status %d", __func__, hci_status);
    } else if (p_lcb == NULL) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("no LCB handle %d", conn_handle);
    }
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    if(p_lcb) {
       memcpy(cb_params.read_phy.addr, p_lcb->remote_bd_addr, BD_ADDR_LEN);
    }
    cb_params.read_phy.status = status;
    cb_params.read_phy.tx_phy = tx_phy;
    cb_params.read_phy.rx_phy = rx_phy;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_PHY_COMPLETE_EVT, &cb_params);
}

#if (BLE_50_EXTEND_SYNC_EN == TRUE)
tBTM_STATUS BTM_BlePeriodicAdvSyncCancel(void)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

#if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    /* Clear retry state when sync is cancelled */
    sync_retry_cb.in_use = false;
    sync_retry_cb.retry_count = 0;
#endif // #if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    if ((err = btsnd_hcic_ble_periodic_adv_create_sync_cancel()) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA SyncCancel, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_SYNC_CANCEL_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BlePeriodicAdvSyncTerm(UINT16 sync_handle)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (( err = btsnd_hcic_ble_periodic_adv_term_sync(sync_handle)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA SyncTerm: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    cb_params.per_adv_sync_term.sync_handle = sync_handle;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_SYNC_TERMINATE_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BlePeriodicAdvAddDevToList(tBLE_ADDR_TYPE addr_type, BD_ADDR addr, UINT16 sid)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (addr_type > BLE_ADDR_TYPE_MAX) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid addr_type %d", __func__, addr_type);
        goto end;
    }

    if ((err = btsnd_hcic_ble_add_dev_to_periodic_adv_list(addr_type, addr, sid)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA AddDevToList: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

end:
    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_ADD_DEV_COMPLETE_EVT, &cb_params);

    return status;
}

tBTM_STATUS BTM_BlePeriodicAdvRemoveDevFromList(tBLE_ADDR_TYPE addr_type, BD_ADDR addr, UINT16 sid)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (addr_type > BLE_ADDR_TYPE_MAX) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid addr_type %d", __func__, addr_type);
        goto end;
    }

    if ((err = btsnd_hcic_ble_rm_dev_from_periodic_adv_list(addr_type, addr, sid)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA RmDevFromList: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

end:

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_REMOVE_DEV_COMPLETE_EVT, &cb_params);
    return status;
}

tBTM_STATUS BTM_BlePeriodicAdvClearDev(void)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_clear_periodic_adv_list()) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE PA ClrDev: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_CLEAR_DEV_COMPLETE_EVT, &cb_params);

    return status;
}
#endif // #if (BLE_50_EXTEND_SYNC_EN == TRUE)

#if (BLE_50_EXTEND_SCAN_EN == TRUE)
tBTM_STATUS BTM_BleSetExtendedScanParams(tBTM_BLE_EXT_SCAN_PARAMS *params)
{
    UINT8 phy_mask = 0;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_EXT_SCAN_PARAMS hci_params[2];
    int phy_count = 0;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid parameters", __func__);
        goto end;
    }

    if (params->own_addr_type > BLE_ADDR_TYPE_MAX) {
        status = BTM_ILLEGAL_VALUE;
        goto end;
    }

    /* scan_duplicate/cfg_mask/phy: validated by controller on HCI LE Set Extended Scan Parameters */

    if (params->cfg_mask & BTM_BLE_GAP_EXT_SCAN_UNCODE_MASK) {
        phy_mask |= 0x01;
        memcpy(&hci_params[phy_count], &params->uncoded_cfg, sizeof(tHCI_EXT_SCAN_PARAMS));
        phy_count++;
    }

    if (params->cfg_mask & BTM_BLE_GAP_EXT_SCAN_CODE_MASK) {
        phy_mask |= 0x04;
        memcpy(&hci_params[phy_count], &params->coded_cfg, sizeof(tHCI_EXT_SCAN_PARAMS));
        phy_count++;
    }

#if (BLE_SCAN_OWN_ADDR_SEPARATE == TRUE)
    if (BTM_BleUpdateOwnTypeForScan(&params->own_addr_type) != 0 ) {
#else
    if (BTM_BleUpdateOwnType(&params->own_addr_type) != 0 ) {
#endif
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("LE UpdateOwnType err");
        goto end;
    }

    if ((err = btsnd_hcic_ble_set_ext_scan_params(params->own_addr_type, params->filter_policy, phy_mask, phy_count,
                                      hci_params)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE ES SetParams: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    } else {
        extend_adv_cb.scan_duplicate = params->scan_duplicate;
    }

end:

    cb_params.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_EXT_SCAN_PARAMS_COMPLETE_EVT, &cb_params);

    return cb_params.status;
}

tBTM_STATUS BTM_BleExtendedScan(BOOLEAN enable, UINT16 duration, UINT16 period)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    tBTM_STATUS status = BTM_SUCCESS;

    if (extend_adv_cb.scan_duplicate > 0x03) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid scan_duplicate %d", __func__, extend_adv_cb.scan_duplicate);
        goto end;
    }

    if ((err = btsnd_hcic_ble_ext_scan_enable(enable, extend_adv_cb.scan_duplicate, duration, period)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE ES En=%d: cmd err=0x%x", enable, err);
        status = BTM_HCI_ERROR | err;
    } else {
        if (enable) {
            btm_cb.ble_ctr_cb.inq_var.state |= BTM_BLE_SCANNING;
        } else {
            btm_cb.ble_ctr_cb.inq_var.state &= ~BTM_BLE_SCANNING;
        }
    }

end:

    cb_params.status = status;

    BTM_ExtBleCallbackTrigger(enable ? BTM_BLE_5_GAP_EXT_SCAN_START_COMPLETE_EVT : BTM_BLE_5_GAP_EXT_SCAN_STOP_COMPLETE_EVT, &cb_params);

    return status;
}
#endif // #if (BLE_50_EXTEND_SCAN_EN == TRUE)

void BTM_BleSetPreferExtenedConnParams (BD_ADDR bd_addr, tBTM_EXT_CONN_PARAMS *params)
{
    tBTM_SEC_DEV_REC  *p_dev_rec = btm_find_or_alloc_dev (bd_addr);
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (p_dev_rec) {
        if (params) {
            memcpy(&p_dev_rec->ext_conn_params, params, sizeof(tBTM_EXT_CONN_PARAMS));
        } else {
            BTM_TRACE_ERROR("Invalid Extended connection parameters");
            status = BTM_ILLEGAL_VALUE;
        }
    } else {
        BTM_TRACE_ERROR("Unknown Device, setting rejected");
        status = BTM_UNKNOWN_ADDR;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PREFER_EXT_CONN_PARAMS_SET_COMPLETE_EVT, &cb_params);
}

void btm_ble_extended_init(void)
{

}

void btm_ble_extended_cleanup(void)
{

}

#if (BLE_50_EXTEND_ADV_EN == TRUE)
static tBTM_STATUS btm_ble_ext_adv_params_validate(tBTM_BLE_GAP_EXT_ADV_PARAMS *params)
{
    if (!params) {
        return BTM_ILLEGAL_VALUE;
    }

    if (params->own_addr_type > BLE_ADDR_TYPE_MAX) {
	BTM_TRACE_ERROR("%s, invalid own address type, line %d, addr type %d", __func__, __LINE__, params->own_addr_type);
        return BTM_ILLEGAL_VALUE;
    }

    /* interval/primary_phy range: validated by controller on HCI LE Set Extended Advertising Parameters */

    if (params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_LEGACY) {
        if (params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_INCLUDE_TX_PWR) {
	    BTM_TRACE_ERROR("%s, The Legacy adv can't include tx power bit, line %d", __func__, __LINE__);
            return BTM_ILLEGAL_VALUE;
        }
    }

    if (!(params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_LEGACY)) {
        /* Not allowed for extended advertising PDUs */
        if ((params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_CONNECTABLE) &&
            (params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_SCANNABLE)) {
            BTM_TRACE_ERROR("%s, For the Extend adv, the properties can't be connectable and scannable at the same time, line %d", __func__, __LINE__);
            return BTM_ILLEGAL_VALUE;
        }

        /* HD directed advertising allowed only for legacy PDUs */
        if (params->type & BTM_BLE_GAP_SET_EXT_ADV_PROP_HD_DIRECTED) {
            BTM_TRACE_ERROR("%s, HD directed advertising allowed only for legacy PDUs. line %d", __func__, __LINE__);
            return BTM_ILLEGAL_VALUE;
        }

    }

    return BTM_SUCCESS;
}

static tBTM_STATUS btm_ble_ext_adv_set_data_validate(UINT8 instance, UINT16 len, UINT8 *data,
                                                     BOOLEAN is_scan_rsp, BOOLEAN is_periodic)
{
    if (data == NULL && len > 0) {
        BTM_TRACE_ERROR("%s, the extend adv data is NULL. line %d", __func__, __LINE__);
        return BTM_ILLEGAL_VALUE;
    }

    if (instance >= MAX_BLE_ADV_INSTANCE) {
        BTM_TRACE_ERROR("%s, adv instance is %d, Exceeded the maximum. line %d", __func__, instance, __LINE__);
        return BTM_ILLEGAL_VALUE;
    }

    if (!extend_adv_cb.inst[instance].configured) {
        BTM_TRACE_ERROR("%s, The extend adv hasn't configured, please use the set_ext_adv_params API to set the ext adv parameters first. line %d", __func__, __LINE__);
        return BTM_ILLEGAL_VALUE;
    }

    if (!is_periodic && !is_scan_rsp && extend_adv_cb.inst[instance].scannable &&
            !extend_adv_cb.inst[instance].legacy_pdu && len > 0) {
        BTM_TRACE_ERROR("scannable ext adv: no primary PDU data");
        return BTM_ILLEGAL_VALUE;
    }

    /* Not allowed with the direted advertising for legacy */
    if (extend_adv_cb.inst[instance].legacy_pdu && extend_adv_cb.inst[instance].directed) {
        BTM_TRACE_ERROR("legacy directed adv not allowed line %d", __LINE__);
        return BTM_ILLEGAL_VALUE;
    }

    /* Always allowed with legacy PDU but limited to legacy length */
    if (extend_adv_cb.inst[instance].legacy_pdu) {
        if (len > 31) {
            BTM_TRACE_ERROR("%s, for the legacy adv, the adv data length can't exceed 31. line %d", __func__, __LINE__);
            return BTM_ILLEGAL_VALUE;
        }
    } else {
        if (len > controller_get_interface()->ble_get_ext_adv_data_max_len()) {
            BTM_TRACE_ERROR("%s, The adv data len(%d) is longer then the controller adv max len(%d)",
                __func__, len, controller_get_interface()->ble_get_ext_adv_data_max_len());
            return BTM_ILLEGAL_VALUE;
        }
    }

    return BTM_SUCCESS;
}
#endif // #if (BLE_50_EXTEND_ADV_EN == TRUE)

void btm_ble_update_phy_evt(tBTM_BLE_UPDATE_PHY *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }
    tL2C_LCB *p_lcb = l2cu_find_lcb_by_handle(params->conn_idx);
    if(!p_lcb)  {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    cb_params.phy_update.status = params->status;
    cb_params.phy_update.tx_phy = params->tx_phy;
    cb_params.phy_update.rx_phy = params->rx_phy;
    memcpy(cb_params.phy_update.addr, p_lcb->remote_bd_addr, BD_ADDR_LEN);

    // If the user has register the callback function, should callback it to the application.

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PHY_UPDATE_COMPLETE_EVT, &cb_params);

    return;
}

#if (BLE_50_EXTEND_SCAN_EN == TRUE)
void btm_ble_scan_timeout_evt(void)
{
    /* Extended scan only tracks BTM_BLE_SCANNING in inq_var.state; do not touch
     * legacy scan_activity / scan_type here. */
    btm_cb.ble_ctr_cb.inq_var.state &= ~BTM_BLE_SCANNING;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SCAN_TIMEOUT_EVT, NULL);
}
#endif // #if (BLE_50_EXTEND_SCAN_EN == TRUE)

#if (BLE_50_EXTEND_ADV_EN == TRUE)
void btm_ble_adv_set_terminated_evt(tBTM_BLE_ADV_TERMINAT *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    if (params->adv_handle >= MAX_BLE_ADV_INSTANCE) {
        BTM_TRACE_ERROR("%s, Invalid adv_handle %d, max is %d.", __func__, params->adv_handle, MAX_BLE_ADV_INSTANCE);
        return;
    }

    // adv terminated due to connection, save the adv handle and connection handle
    if(params->status == 0x00) {
        /* Store the masked handle to match what btm_ble_conn_complete() looks up. */
        adv_record[params->adv_handle].ter_con_handle = HCID_GET_HANDLE(params->conn_handle);
        /* Re-run the per-set conn_addr fixup in case this event arrives
         * after LE (Enhanced) Connection Complete. */
#if (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == TRUE)
        btm_ble_adjust_conn_addr_for_ext_adv(adv_record[params->adv_handle].ter_con_handle);
#endif
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE && BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
        /* The ext-adv instance is now resolvable for this handle. If the link
         * could not be pseudo-keyed at connection complete (instance not yet
         * known), finalize it now so bond / LTK storage is isolated. */
        BLE_PSEUDO_DBG("adv_terminated: adv_handle=%u con_handle=0x%x -> finalize",
                       params->adv_handle, adv_record[params->adv_handle].ter_con_handle);
        btm_ble_pseudo_finalize_local(adv_record[params->adv_handle].ter_con_handle);
#endif
    } else {
        adv_record[params->adv_handle].ter_con_handle = INVALID_VALUE_16BIT;
        adv_record[params->adv_handle].invalid = false;
    }
    adv_record[params->adv_handle].enabled = false;

    memcpy(&cb_params.adv_term, params, sizeof(tBTM_BLE_ADV_TERMINAT));

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_ADV_TERMINATED_EVT, &cb_params);

    return;
}
#endif // #if (BLE_50_EXTEND_ADV_EN == TRUE)

#if (BLE_50_EXTEND_SCAN_EN == TRUE)
void btm_ble_ext_adv_report_evt(tBTM_BLE_EXT_ADV_REPORT *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    memcpy(&cb_params.ext_adv_report, params, sizeof(tBTM_BLE_EXT_ADV_REPORT));

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_EXT_ADV_REPORT_EVT, &cb_params);

    return;

}
#endif // #if (BLE_50_EXTEND_SCAN_EN == TRUE)

#if (BLE_FEAT_ADV_MONITOR == TRUE)
void btm_ble_monitor_adv_report_evt(tBTM_BLE_MONITOR_ADV_REPORT *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }
    memcpy(&cb_params.monitor_adv_report, params, sizeof(tBTM_BLE_MONITOR_ADV_REPORT));
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_MONITOR_ADV_REPORT_EVT, &cb_params);
}

void btm_ble_read_monitor_adv_list_size_complete(UINT8 *p, UINT16 evt_len)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    UINT8 status;

    BTM_BLE_HCI_EVT_CHECK_PTR_STATUS("read_mon_adv_list_size", p, evt_len);

    STREAM_TO_UINT8(status, p);
    evt_len--;
    cb_params.monitor_adv_list_size.status = (status == HCI_SUCCESS) ? BTM_SUCCESS : (BTM_HCI_ERROR | status);
    if (status == HCI_SUCCESS) {
        if (!btm_ble_hci_evt_has_len("read_mon_adv_list_size", evt_len, 1)) {
            cb_params.monitor_adv_list_size.status = BTM_HCI_ERROR | HCI_ERR_UNSPECIFIED;
        } else {
            STREAM_TO_UINT8(cb_params.monitor_adv_list_size.list_size, p);
        }
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_MONITOR_ADV_LIST_SIZE_COMPLETE_EVT, &cb_params);
}

tBTM_STATUS BTM_BleAddMonitorAdvList(UINT8 addr_type, BD_ADDR addr, INT8 rssi_low, INT8 rssi_high, UINT8 timeout)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (addr_type > BLE_ADDR_TYPE_MAX) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid addr_type %d", __func__, addr_type);
        goto end;
    }

    /* rssi_low/rssi_high/timeout: validated by controller on vendor HCI command */

    if ((err = btsnd_hcic_ble_add_monitor_adv_list(addr_type, addr, rssi_low, rssi_high, timeout)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE AddMonitorAdvList: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

end:
    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_ADD_MONITOR_ADV_COMPLETE_EVT, &cb_params);
    return status;
}

tBTM_STATUS BTM_BleRemoveMonitorAdvList(UINT8 addr_type, BD_ADDR addr)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (addr_type > BLE_ADDR_TYPE_MAX) {
        status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s invalid addr_type %d", __func__, addr_type);
        goto end;
    }

    if ((err = btsnd_hcic_ble_rmv_monitor_adv_list(addr_type, addr)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE RmvMonitorAdvList: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

end:
    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_REMOVE_MONITOR_ADV_COMPLETE_EVT, &cb_params);
    return status;
}

tBTM_STATUS BTM_BleClearMonitorAdvList(void)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_clear_monitor_adv_list()) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE ClearMonitorAdvList: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_CLEAR_MONITOR_ADV_COMPLETE_EVT, &cb_params);
    return status;
}

tBTM_STATUS BTM_BleReadMonitorAdvListSize(void)
{
    if (!btsnd_hcic_ble_read_monitor_adv_list_size()) {
        return BTM_NO_RESOURCES;
    }
    return BTM_CMD_STARTED;
}

tBTM_STATUS BTM_BleEnableMonitorAdv(UINT8 enable)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_enable_monitor_adv(enable)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE EnableMonitorAdv: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_ENABLE_MONITOR_ADV_COMPLETE_EVT, &cb_params);
    return status;
}
#endif // #if (BLE_FEAT_ADV_MONITOR == TRUE)

#if (BLE_FEAT_DBAF == TRUE)
tBTM_STATUS BTM_BleSetDecisionData(UINT8 adv_handle, UINT8 decision_type_flags,
                                   UINT8 data_len, const UINT8 *p_data)
{
    tHCI_STATUS err;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_decision_data(adv_handle, decision_type_flags, data_len, p_data)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE SetDecisionData: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_DECISION_DATA_COMPLETE_EVT, &cb_params);
    return status;
}

tBTM_STATUS BTM_BleSetDecisionInstructions(UINT8 num_tests, const UINT8 *test_flags,
                                           const UINT8 *test_fields, const UINT8 *test_params)
{
    tHCI_STATUS err;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_decision_instructions(num_tests, test_flags, test_fields,
                                                        test_params)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE SetDecisionInstructions: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_DECISION_INSTRUCTIONS_COMPLETE_EVT, &cb_params);
    return status;
}
#endif // #if (BLE_FEAT_DBAF == TRUE)

#if (BLE_FEAT_FRAME_SPACE_UPDATE == TRUE)
tBTM_STATUS BTM_BleFrameSpaceUpdate(UINT16 conn_handle, UINT16 frame_space_min,
                                    UINT16 frame_space_max, UINT8 phys, UINT16 spacing_types)
{
    tHCI_STATUS err;

    err = btsnd_hcic_ble_frame_space_update(conn_handle, frame_space_min, frame_space_max,
                                            phys, spacing_types);
    if (err != HCI_SUCCESS) {
        tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
        cb_params.frame_space_update.status = BTM_HCI_ERROR | err;
        cb_params.frame_space_update.conn_handle = conn_handle;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_FRAME_SPACE_UPDATE_COMPLETE_EVT, &cb_params);
        return BTM_NO_RESOURCES;
    }
    return BTM_CMD_STARTED;
}

void btm_frame_space_update_cmd_status(UINT8 status, UINT16 conn_handle)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (status == HCI_SUCCESS) {
        return;
    }

    cb_params.frame_space_update.status = status | BTM_HCI_ERROR;
    cb_params.frame_space_update.conn_handle = conn_handle;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_FRAME_SPACE_UPDATE_COMPLETE_EVT, &cb_params);
}

void btm_ble_frame_space_update_complete_evt(UINT8 *p)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    STREAM_TO_UINT8(cb_params.frame_space_update.status, p);
    STREAM_TO_UINT16(cb_params.frame_space_update.conn_handle, p);
    STREAM_TO_UINT8(cb_params.frame_space_update.initiator, p);
    STREAM_TO_UINT16(cb_params.frame_space_update.frame_space, p);
    STREAM_TO_UINT8(cb_params.frame_space_update.phys, p);
    STREAM_TO_UINT16(cb_params.frame_space_update.spacing_types, p);

    if (cb_params.frame_space_update.status != HCI_SUCCESS) {
        cb_params.frame_space_update.status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_FRAME_SPACE_UPDATE_COMPLETE_EVT, &cb_params);
}
#endif // #if (BLE_FEAT_FRAME_SPACE_UPDATE == TRUE)

#if (BLE_FEAT_LL_EXT_FEAT == TRUE)
tBTM_STATUS BTM_BleReadAllLocalSuppFeatures(void)
{
    if (!btsnd_hcic_ble_read_all_local_supp_features()) {
        tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
        cb_params.read_all_local_supp_feat.status = BTM_HCI_ERROR | HCI_ERR_MEMORY_FULL;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_ALL_LOCAL_SUPP_FEAT_COMPLETE_EVT, &cb_params);
        return BTM_NO_RESOURCES;
    }
    return BTM_CMD_STARTED;
}

void btm_ble_read_all_local_supp_features_complete(UINT8 *p, UINT16 evt_len)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!btm_ble_hci_evt_has_len("read_all_local_feat", evt_len, 1)) {
        cb_params.read_all_local_supp_feat.status = BTM_HCI_ERROR | HCI_ERR_UNSPECIFIED;
    } else {
        STREAM_TO_UINT8(cb_params.read_all_local_supp_feat.status, p);
        evt_len--;

        if (cb_params.read_all_local_supp_feat.status == HCI_SUCCESS) {
            BTM_BLE_HCI_EVT_MARK_BAD_PAYLOAD("read_all_local_feat", evt_len, (1 + BLE_LL_EXT_FEAT_DATA_LEN),
                                              cb_params.read_all_local_supp_feat.status);
            if (cb_params.read_all_local_supp_feat.status == HCI_SUCCESS) {
                STREAM_TO_UINT8(cb_params.read_all_local_supp_feat.max_page, p);
                cb_params.read_all_local_supp_feat.le_features = btm_ble_local_supp_le_features;
                STREAM_TO_ARRAY(btm_ble_local_supp_le_features, p, BLE_LL_EXT_FEAT_DATA_LEN);
            }
        } else {
            cb_params.read_all_local_supp_feat.status |= BTM_HCI_ERROR;
        }
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_ALL_LOCAL_SUPP_FEAT_COMPLETE_EVT, &cb_params);
}

tBTM_STATUS BTM_BleReadAllRemoteFeatures(UINT16 conn_handle, UINT8 page_requested)
{
    tHCI_STATUS err;

    err = btsnd_hcic_ble_read_all_remote_features(conn_handle, page_requested);
    if (err != HCI_SUCCESS) {
        tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
        cb_params.read_all_remote_feat.status = BTM_HCI_ERROR | err;
        cb_params.read_all_remote_feat.conn_handle = conn_handle;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_ALL_REMOTE_FEAT_COMPLETE_EVT, &cb_params);
        return BTM_NO_RESOURCES;
    }
    return BTM_CMD_STARTED;
}

void btm_read_all_remote_feat_cmd_status(UINT8 status)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (status == HCI_SUCCESS) {
        return;
    }

    cb_params.read_all_remote_feat.status = status | BTM_HCI_ERROR;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_ALL_REMOTE_FEAT_COMPLETE_EVT, &cb_params);
}

void btm_ble_read_all_remote_features_complete_evt(UINT8 *p)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    STREAM_TO_UINT8(cb_params.read_all_remote_feat.status, p);
    STREAM_TO_UINT16(cb_params.read_all_remote_feat.conn_handle, p);
    if (cb_params.read_all_remote_feat.status == HCI_SUCCESS) {
        STREAM_TO_UINT8(cb_params.read_all_remote_feat.max_remote_page, p);
        STREAM_TO_UINT8(cb_params.read_all_remote_feat.max_valid_page, p);
        cb_params.read_all_remote_feat.le_features = btm_ble_remote_supp_le_features;
        STREAM_TO_ARRAY(btm_ble_remote_supp_le_features, p, BLE_LL_EXT_FEAT_DATA_LEN);
    } else {
        cb_params.read_all_remote_feat.status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_ALL_REMOTE_FEAT_COMPLETE_EVT, &cb_params);
}
#endif // #if (BLE_FEAT_LL_EXT_FEAT == TRUE)

#if (BLE_FEAT_SHORTER_CONN_INTERVALS == TRUE)
tBTM_STATUS BTM_BleConnectionRateRequest(UINT16 conn_handle, UINT16 conn_interval_min,
                                         UINT16 conn_interval_max, UINT16 subrate_min,
                                         UINT16 subrate_max, UINT16 max_latency,
                                         UINT16 continuation_number, UINT16 supervision_timeout,
                                         UINT16 min_ce_len, UINT16 max_ce_len)
{
    tHCI_STATUS err;

    err = btsnd_hcic_ble_connection_rate_request(conn_handle, conn_interval_min, conn_interval_max,
                                                 subrate_min, subrate_max, max_latency,
                                                 continuation_number, supervision_timeout,
                                                 min_ce_len, max_ce_len);
    if (err != HCI_SUCCESS) {
        tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
        cb_params.conn_rate_request.status = BTM_HCI_ERROR | err;
        cb_params.conn_rate_request.conn_handle = conn_handle;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_CONNECTION_RATE_REQUEST_COMPLETE_EVT, &cb_params);
        return BTM_NO_RESOURCES;
    }
    return BTM_CMD_STARTED;
}

void btm_conn_rate_req_cmd_status(UINT8 status, UINT16 conn_handle)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (status != HCI_SUCCESS) {
        status = (status | BTM_HCI_ERROR);
    }
    cb_params.conn_rate_request.status = status;
    cb_params.conn_rate_request.conn_handle = conn_handle;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_CONNECTION_RATE_REQUEST_COMPLETE_EVT, &cb_params);
}

void btm_ble_conn_rate_change_evt(tBTM_BLE_CONN_RATE_CHANGE *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        return;
    }

    /* Like btm_ble_subrate_change_evt(), notify the application only.
     * Do not fold interval*subrate into L2CAP current_used_conn_interval:
     * that field is UINT16 in 1.25 ms units and cannot represent SCI
     * effective intervals; apps use ESP_GAP_BLE_CONN_RATE_CHANGE_EVT and
     * ESP_BLE_GAP_CONN_RATE_EFF_INTERVAL_US() instead. */
    cb_params.conn_rate_change = *params;
    if (cb_params.conn_rate_change.status != HCI_SUCCESS) {
        cb_params.conn_rate_change.status |= BTM_HCI_ERROR;
    }
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_CONN_RATE_CHANGE_EVT, &cb_params);
}

void BTM_BleSetDefaultRateParameters(UINT16 conn_interval_min, UINT16 conn_interval_max,
                                     UINT16 subrate_min, UINT16 subrate_max, UINT16 max_latency,
                                     UINT16 continuation_number, UINT16 supervision_timeout,
                                     UINT16 min_ce_len, UINT16 max_ce_len)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_default_rate_parameters(conn_interval_min, conn_interval_max,
                                                          subrate_min, subrate_max, max_latency,
                                                          continuation_number, supervision_timeout,
                                                          min_ce_len, max_ce_len)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err=0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SET_DEFAULT_RATE_PARAMETERS_COMPLETE_EVT, &cb_params);
}

tBTM_STATUS BTM_BleReadMinSuppConnInterval(void)
{
    if (!btsnd_hcic_ble_read_min_supp_conn_interval()) {
        tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
        cb_params.read_min_supp_conn_interval.status = BTM_HCI_ERROR | HCI_ERR_MEMORY_FULL;
        BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_MIN_SUPP_CONN_INTERVAL_COMPLETE_EVT, &cb_params);
        return BTM_NO_RESOURCES;
    }
    return BTM_CMD_STARTED;
}

void btm_ble_read_min_supp_conn_interval_cmd_status(UINT8 status)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (status == HCI_SUCCESS) {
        return;
    }

    cb_params.read_min_supp_conn_interval.status = status | BTM_HCI_ERROR;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_MIN_SUPP_CONN_INTERVAL_COMPLETE_EVT, &cb_params);
}

void btm_ble_read_min_supp_conn_interval_complete(UINT8 *p, UINT16 evt_len)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    UINT8 num_groups;

    BTM_BLE_HCI_EVT_CHECK_PTR_STATUS("read_min_conn_int", p, evt_len);

    STREAM_TO_UINT8(cb_params.read_min_supp_conn_interval.status, p);
    evt_len--;

    if (cb_params.read_min_supp_conn_interval.status == HCI_SUCCESS) {
        if (!btm_ble_hci_evt_has_len("read_min_conn_int", evt_len, 2)) {
            cb_params.read_min_supp_conn_interval.status = BTM_HCI_ERROR | HCI_ERR_UNSPECIFIED;
        } else {
            STREAM_TO_UINT8(cb_params.read_min_supp_conn_interval.min_supported_conn_interval, p);
            STREAM_TO_UINT8(num_groups, p);
            evt_len -= 2;
            if (num_groups > BTM_BLE_MAX_CONN_INTERVAL_GROUPS) {
                BTM_TRACE_WARNING("num_groups %u exceeds max %u", num_groups,
                                  BTM_BLE_MAX_CONN_INTERVAL_GROUPS);
                num_groups = BTM_BLE_MAX_CONN_INTERVAL_GROUPS;
            }
            if (evt_len < (UINT16)(num_groups * 6)) {
                BTM_TRACE_ERROR("read_min_conn_int: truncated groups len %d", evt_len);
                cb_params.read_min_supp_conn_interval.status = BTM_HCI_ERROR | HCI_ERR_UNSPECIFIED;
                num_groups = 0;
            }
            cb_params.read_min_supp_conn_interval.num_groups = num_groups;
            cb_params.read_min_supp_conn_interval.groups = btm_ble_min_conn_interval_groups;
            for (UINT8 i = 0; i < num_groups; i++) {
                STREAM_TO_UINT16(btm_ble_min_conn_interval_groups[i].min_125us, p);
                STREAM_TO_UINT16(btm_ble_min_conn_interval_groups[i].max_125us, p);
                STREAM_TO_UINT16(btm_ble_min_conn_interval_groups[i].stride_125us, p);
            }
        }
    } else {
        cb_params.read_min_supp_conn_interval.status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_READ_MIN_SUPP_CONN_INTERVAL_COMPLETE_EVT, &cb_params);
}
#endif // #if (BLE_FEAT_SHORTER_CONN_INTERVALS == TRUE)

#if (BLE_FEAT_LE_UTP == TRUE)
tBTM_STATUS BTM_BleEnableUtpOtaMode(UINT8 enable)
{
    tHCI_STATUS err;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_enable_utp_ota_mode(enable)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE EnableUtpOtaMode: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_ENABLE_UTP_OTA_MODE_COMPLETE_EVT, &cb_params);
    return status;
}

tBTM_STATUS BTM_BleUtpSend(UINT8 data_len, const UINT8 *p_data)
{
    tHCI_STATUS err;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_utp_send(data_len, p_data)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("LE UtpSend: cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_UTP_SEND_COMPLETE_EVT, &cb_params);
    return status;
}

void btm_ble_utp_receive_evt(UINT8 *p, UINT16 len)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    UINT8 data_len;

    if (!p || len < 1) {
        return;
    }

    STREAM_TO_UINT8(data_len, p);
    if (data_len == 0 || len < (UINT16)(1 + data_len)) {
        return;
    }

    cb_params.utp_receive.len = data_len;
    cb_params.utp_receive.data = p;
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_UTP_RECEIVE_EVT, &cb_params);
}
#endif // #if (BLE_FEAT_LE_UTP == TRUE)

#if (BLE_50_EXTEND_ADV_EN == TRUE)
void btm_ble_scan_req_received_evt(tBTM_BLE_SCAN_REQ_RECEIVED *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    memcpy(&cb_params.scan_req, params, sizeof(tBTM_BLE_SCAN_REQ_RECEIVED));

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_SCAN_REQ_RECEIVED_EVT, &cb_params);

    return;
}
#endif // #if (BLE_50_EXTEND_ADV_EN == TRUE)
void btm_ble_channel_select_algorithm_evt(tBTM_BLE_CHANNEL_SEL_ALG *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    memcpy(&cb_params.channel_sel, params, sizeof(tBTM_BLE_CHANNEL_SEL_ALG));

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_CHANNEL_SELETE_ALGORITHM_EVT, &cb_params);

    return;
}

#if (BLE_50_EXTEND_SYNC_EN == TRUE)
void btm_ble_periodic_adv_report_evt(tBTM_PERIOD_ADV_REPORT *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    memcpy(&cb_params.period_adv_report, params, sizeof(tBTM_PERIOD_ADV_REPORT));

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_REPORT_EVT, &cb_params);

    return;

}

void btm_ble_periodic_adv_sync_lost_evt(tBTM_BLE_PERIOD_ADV_SYNC_LOST *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    memcpy(&cb_params.sync_lost, params, sizeof(tBTM_BLE_PERIOD_ADV_SYNC_LOST));

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_SYNC_LOST_EVT, &cb_params);

    return;

}

void btm_ble_periodic_adv_sync_establish_evt(tBTM_BLE_PERIOD_ADV_SYNC_ESTAB *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

#if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    if (params->status == HCI_ERR_CONN_FAILED_ESTABLISHMENT &&
        sync_retry_cb.in_use &&
        !btm_ble_sync_retry_params_match(params)) {
        sync_retry_cb.in_use = false;
        sync_retry_cb.retry_count = 0;
    } else if (params->status == HCI_ERR_CONN_FAILED_ESTABLISHMENT &&
        btm_ble_sync_retry_params_match(params) &&
        sync_retry_cb.retry_count < BLE_FEAT_CREATE_SYNC_RETRY_MAX) {

        sync_retry_cb.retry_count++;
        BTM_TRACE_WARNING("%s, Create sync failed with 0x3E, retry %d/%d",
                         __func__, sync_retry_cb.retry_count, BLE_FEAT_CREATE_SYNC_RETRY_MAX);

        /* Build option from saved parameters */
        uint8_t option = 0x00;
        if (sync_retry_cb.params.filter_policy) {
            SET_BIT(option, 0);
        }
#if (BLE_FEAT_CREATE_SYNC_ENH == TRUE)
        if (sync_retry_cb.params.reports_disabled) {
            SET_BIT(option, 1);
        }
        if (sync_retry_cb.params.filter_duplicates) {
            SET_BIT(option, 2);
        }
#endif // (BLE_FEAT_CREATE_SYNC_ENH == TRUE)

        /* Retry create sync with saved parameters */
        if (btsnd_hcic_ble_periodic_adv_create_sync(option,
                                                    sync_retry_cb.params.sid,
                                                    sync_retry_cb.params.addr_type,
                                                    sync_retry_cb.params.addr,
                                                    sync_retry_cb.params.skip,
                                                    sync_retry_cb.params.sync_timeout,
                                                    sync_retry_cb.params.sync_cte_type)) {
            /* Retry command sent successfully, wait for next event */
            return;
        }
        /* If retry command failed, fall through to report failure */
        BTM_TRACE_ERROR("%s, Retry create sync command failed", __func__);
    }

    /* Clear retry state */
    sync_retry_cb.in_use = false;
    sync_retry_cb.retry_count = 0;
#endif // #if (BLE_FEAT_CREATE_SYNC_RETRY_MAX > 0)
    memcpy(&cb_params.sync_estab, params, sizeof(tBTM_BLE_PERIOD_ADV_SYNC_ESTAB));

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_5_GAP_PERIODIC_ADV_SYNC_ESTAB_EVT, &cb_params);

    return;

}
#endif // #if (BLE_50_EXTEND_SYNC_EN == TRUE)

#if (BLE_50_EXTEND_ADV_EN == TRUE)
/* Internal helper for btc_get_ble_status (diagnostics only): best-effort count
 * of active extended-adv instances; adv_record is not synchronized with BTU. */
uint8_t btm_ble_ext_adv_active_count(void)
{
    uint8_t count = 0;

    for (uint8_t i = 0; i < MAX_BLE_ADV_INSTANCE; i++) {
        if (adv_record[i].enabled == true) {
            BTM_TRACE_DEBUG("%s EXT ADV active #%d: instance=%d, duration=%d, max_events=%d",
                            __func__,
                            count,
                            adv_record[i].instance,
                            adv_record[i].duration,
                            adv_record[i].max_events);
            count++;
        }
    }

    return count;
}
#endif // #if (BLE_50_EXTEND_ADV_EN == TRUE)

#endif // #if (BLE_50_FEATURE_SUPPORT == TRUE)

#if (BLE_FEAT_PERIODIC_ADV_SYNC_TRANSFER == TRUE)
void btm_ble_periodic_adv_sync_trans_complete(UINT16 op_code, UINT8 hci_status, UINT16 conn_handle)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    UINT8 evt = BTM_BLE_5_GAP_UNKNOWN_EVT;
    tL2C_LCB *p_lcb = l2cu_find_lcb_by_handle(conn_handle);

    switch (op_code) {
    case HCI_BLE_PERIOD_ADV_SYNC_TRANS:
        evt = BTM_BLE_GAP_PERIODIC_ADV_SYNC_TRANS_COMPLETE_EVT;
        break;
    case HCI_BLE_PERIOD_ADV_SET_INFO_TRANS:
        evt = BTM_BLE_GAP_PERIODIC_ADV_SET_INFO_TRANS_COMPLETE_EVT;
        break;
    case HCI_BLE_SET_PAST_PARAMS:
        evt = BTM_BLE_GAP_SET_PAST_PARAMS_COMPLETE_EVT;
        break;
    default:
        return;
    }

    cb_params.per_adv_sync_trans.status = BTM_SUCCESS;
    if(hci_status != HCI_SUCCESS) {
        cb_params.per_adv_sync_trans.status = BTM_ILLEGAL_VALUE;
        BTM_TRACE_ERROR("%s error status %d", __func__, hci_status);
    }

    if(p_lcb) {
       memcpy(cb_params.per_adv_sync_trans.addr, p_lcb->remote_bd_addr, BD_ADDR_LEN);
    }

    BTM_ExtBleCallbackTrigger(evt, &cb_params);
}

void BTM_BlePeriodicAdvRecvEnable(UINT16 sync_handle, UINT8 enable)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_periodic_adv_recv_enable(sync_handle, enable)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err=0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_PERIODIC_ADV_RECV_ENABLE_COMPLETE_EVT, &cb_params);
}

void BTM_BlePeriodicAdvSyncTrans(BD_ADDR bd_addr, UINT16 service_data, UINT16 sync_handle)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(bd_addr, BT_TRANSPORT_LE);
    if (!p_lcb) {
        BTM_TRACE_ERROR("%s, invalid parameters", __func__);
        status = BTM_ILLEGAL_VALUE;
    }

    if (status != BTM_SUCCESS) {
        cb_params.per_adv_sync_trans.status = status;
        memcpy(cb_params.per_adv_sync_trans.addr, bd_addr, sizeof(BD_ADDR));
        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_PERIODIC_ADV_SYNC_TRANS_COMPLETE_EVT, &cb_params);
        return;
    }

    btsnd_hcic_ble_periodic_adv_sync_trans(p_lcb->handle, service_data, sync_handle);
}

void BTM_BlePeriodicAdvSetInfoTrans(BD_ADDR bd_addr, UINT16 service_data, UINT8 adv_handle)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};
    tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(bd_addr, BT_TRANSPORT_LE);

    if (!p_lcb) {
        BTM_TRACE_ERROR("%s, invalid parameters", __func__);
        status = BTM_ILLEGAL_VALUE;
    }

    if (status != BTM_SUCCESS) {
        cb_params.per_adv_sync_trans.status = status;
        memcpy(cb_params.per_adv_sync_trans.addr, bd_addr, sizeof(BD_ADDR));
        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_PERIODIC_ADV_SET_INFO_TRANS_COMPLETE_EVT, &cb_params);
        return;
    }

    btsnd_hcic_ble_periodic_adv_set_info_trans(p_lcb->handle, service_data, adv_handle);
}

void BTM_BleSetPeriodicAdvSyncTransParams(BD_ADDR bd_addr, UINT8 mode, UINT16 skip, UINT16 sync_timeout, UINT8 cte_type)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    // Set default past params
    if (bdaddr_is_empty((bt_bdaddr_t *)bd_addr)) {
        tHCI_STATUS err = HCI_SUCCESS;
        if ((err = btsnd_hcic_ble_set_default_periodic_adv_sync_trans_params(mode, skip, sync_timeout, cte_type)) != HCI_SUCCESS) {
            BTM_TRACE_ERROR("%s cmd err=0x%x", __func__, err);
            status = BTM_HCI_ERROR | err;
        }

        cb_params.set_past_params.status = status;
        memset(cb_params.set_past_params.addr, 0, sizeof(BD_ADDR));
        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_PAST_PARAMS_COMPLETE_EVT, &cb_params);
        return;
    }

    tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(bd_addr, BT_TRANSPORT_LE);
    if (!p_lcb) {
        BTM_TRACE_ERROR("%s, invalid parameters", __func__);
        status = BTM_ILLEGAL_VALUE;
    }

    if (status != BTM_SUCCESS) {
        cb_params.set_past_params.status = status;
        memcpy(cb_params.set_past_params.addr, bd_addr, sizeof(BD_ADDR));
        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_PAST_PARAMS_COMPLETE_EVT, &cb_params);
        return;
    }

    btsnd_hcic_ble_set_periodic_adv_sync_trans_params(p_lcb->handle, mode, skip, sync_timeout, cte_type);
}

void btm_ble_periodic_adv_sync_trans_recv_evt(tBTM_BLE_PERIOD_ADV_SYNC_TRANS_RECV *params)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    memcpy(&cb_params.past_recv, params, sizeof(tBTM_BLE_PERIOD_ADV_SYNC_TRANS_RECV));

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_PERIODIC_ADV_SYNC_TRANS_RECV_EVT, &cb_params);
}
#endif // #if (BLE_FEAT_PERIODIC_ADV_SYNC_TRANSFER == TRUE)

#if (BLE_FEAT_POWER_CONTROL_EN == TRUE)
void BTM_BleEnhReadTransPowerLevel(uint16_t conn_handle, uint8_t phy)
{
    /* Result is reported only via HCI Command Complete (btm_enh_read_trans_pwr_level_cmpl_evt).
     * Do not fire BTM_BLE_GAP_ENH_READ_TRANS_POWER_LEVEL_EVT here on btsnd_hcic return
     * value: send_cmd_sync already waited for that complete event, so an immediate callback
     * would duplicate the one dispatched from btu_hcif_hdl_command_complete. */
    btsnd_hcic_ble_enh_read_trans_power_level(conn_handle, phy);
}

void BTM_BleReadRemoteTransPwrLevel(uint16_t conn_handle, uint8_t phy)
{
    /* Async: result via Transmit Power Reporting event. Return is BOOLEAN,
     * not tHCI_STATUS — do not compare with HCI_SUCCESS. */
    btsnd_hcic_ble_read_remote_trans_power_level(conn_handle, phy);
}

void BTM_BleSetPathLossRptParams(uint16_t conn_handle, uint8_t high_threshold, uint8_t high_hysteresis,
                                        uint8_t low_threshold, uint8_t low_hysteresis, uint16_t min_time_spent)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_path_loss_rpt_params(conn_handle, high_threshold, high_hysteresis, low_threshold, low_hysteresis, min_time_spent)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err=0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.path_loss_rpting_params.status = status;
    cb_params.path_loss_rpting_params.conn_handle = conn_handle;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_PATH_LOSS_REPORTING_PARAMS_EVT, &cb_params);
}

void BTM_BleSetPathLossRptEnable(uint16_t conn_handle, uint8_t enable)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_path_loss_rpt_enable(conn_handle, enable)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err=0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.path_loss_rpting_enable.status = status;
    cb_params.path_loss_rpting_enable.conn_handle = conn_handle;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_PATH_LOSS_REPORTING_ENABLE_EVT, &cb_params);
}

void BTM_BleSetTransPwrRptEnable(uint16_t conn_handle, uint8_t local_enable, uint8_t remote_enable)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_trans_pwr_rpt_enable(conn_handle, local_enable, remote_enable)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err=0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.trans_pwr_rpting_enable.status = status;
    cb_params.trans_pwr_rpting_enable.conn_handle = conn_handle;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_TRANS_POWER_REPORTING_ENABLE_EVT, &cb_params);
}

void btm_enh_read_trans_pwr_level_cmpl_evt(uint8_t *p, UINT16 evt_len)
{
    uint8_t hci_status;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    BTM_BLE_HCI_EVT_CHECK_STATUS("enh_read_tx_pwr_cmpl", evt_len);

    STREAM_TO_UINT8(hci_status, p);
    evt_len--;

    /* Connection_Handle follows Status even when the command fails. */
    if (evt_len >= 2) {
        STREAM_TO_UINT16(cb_params.enh_trans_pwr_level_cmpl.conn_handle, p);
        evt_len -= 2;
    } else if (hci_status == HCI_SUCCESS) {
        BTM_TRACE_ERROR("enh_read_tx_pwr_cmpl: bad len %d", evt_len);
        hci_status = HCI_ERR_UNSPECIFIED;
    }

    if (hci_status == HCI_SUCCESS) {
        if (!btm_ble_hci_evt_has_len("enh_read_tx_pwr_cmpl", evt_len, 3)) {
            hci_status = HCI_ERR_UNSPECIFIED;
        } else {
            STREAM_TO_UINT8(cb_params.enh_trans_pwr_level_cmpl.phy, p);
            STREAM_TO_UINT8(cb_params.enh_trans_pwr_level_cmpl.cur_tx_pwr_level, p);
            STREAM_TO_UINT8(cb_params.enh_trans_pwr_level_cmpl.max_tx_pwr_level, p);
        }
    }

    if(hci_status != HCI_SUCCESS) {
        hci_status = BTM_HCI_ERROR | hci_status;
        BTM_TRACE_ERROR("%s error status %d", __func__, hci_status);
    }
    cb_params.enh_trans_pwr_level_cmpl.status = hci_status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_ENH_READ_TRANS_POWER_LEVEL_EVT, &cb_params);
}

void btm_read_remote_trans_pwr_level_cmpl(UINT8 status)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (status != HCI_SUCCESS) {
        status = (status | BTM_HCI_ERROR);
    }

    cb_params.remote_pwr_level_cmpl.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_READ_REMOTE_TRANS_POWER_LEVEL_EVT, &cb_params);
}

void btm_ble_path_loss_threshold_evt(tBTM_BLE_PATH_LOSS_THRESHOLD_EVT *params)
{
    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_PATH_LOSS_THRESHOLD_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)params);
}

void btm_ble_transmit_power_report_evt(tBTM_BLE_TRANS_POWER_REPORT_EVT *params)
{
    if (!params) {
        BTM_TRACE_ERROR("%s, Invalid params.", __func__);
        return;
    }

    if (params->status != HCI_SUCCESS) {
        params->status = (params->status | BTM_HCI_ERROR);
    }

    // If the user has register the callback function, should callback it to the application.
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_TRANMIT_POWER_REPORTING_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)params);
}

#endif // #if (BLE_FEAT_POWER_CONTROL_EN == TRUE)

#if (BLE_FEAT_CONN_SUBRATING == TRUE)
void BTM_BleSetDefaultSubrate(UINT16 subrate_min, UINT16 subrate_max, UINT16 max_latency, UINT16 continuation_number, UINT16 supervision_timeout)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_default_subrate(subrate_min, subrate_max, max_latency, continuation_number, supervision_timeout)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err=0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_DEFAULT_SUBRATE_EVT, &cb_params);
}

void BTM_BleSubrateRequest(UINT16 conn_handle, UINT16 subrate_min, UINT16 subrate_max, UINT16 max_latency, UINT16 continuation_number, UINT16 supervision_timeout)
{
    /* Async: result via btm_subrate_req_cmd_status. Return is BOOLEAN,
     * not tHCI_STATUS — do not compare with HCI_SUCCESS. */
    btsnd_hcic_ble_subrate_request(conn_handle, subrate_min, subrate_max, max_latency, continuation_number, supervision_timeout);
}

void btm_subrate_req_cmd_status(UINT8 status)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if (status != HCI_SUCCESS) {
        status = (status | BTM_HCI_ERROR);
    }
    cb_params.status = status;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SUBRATE_REQUEST_EVT, &cb_params);
}

void btm_ble_subrate_change_evt(tBTM_BLE_SUBRATE_CHANGE_EVT *params)
{
    if (params->status != HCI_SUCCESS) {
        params->status = (params->status | BTM_HCI_ERROR);
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SUBRATE_CHANGE_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)params);
}
#endif // #if (BLE_FEAT_CONN_SUBRATING == TRUE)

#if (BLE_50_FEATURE_SUPPORT == TRUE)
tBTM_STATUS BTM_BleSetHostFeature(uint16_t bit_num, uint8_t bit_val)
{
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_STATUS status = BTM_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    BTM_TRACE_DEBUG("BTM_BleSetHostFeature bit_num %d bit_value %d\n", bit_num, bit_val);

    if ((err = btsnd_hcic_ble_set_host_feature(bit_num, bit_val)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("set host feature, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_HOST_FEATURE_EVT, &cb_params);

    return status;
}
#endif // #if (BLE_50_FEATURE_SUPPORT == TRUE)

#if (BT_BLE_FEAT_PAWR_EN == TRUE)
void BTM_BleSetPaSubeventData(UINT8 adv_handle, UINT8 num_subevents_with_data, uint8_t *subevent_params)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_periodic_adv_subevt_data(adv_handle, num_subevents_with_data, (ble_subevent_params *)subevent_params)) != HCI_SUCCESS) {
        BTM_TRACE_WARNING("%s cmd err = 0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.pa_subevt_data_evt.status = status;
    cb_params.pa_subevt_data_evt.adv_handle = adv_handle;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_PERIODIC_ADV_SUBEVT_DATA_EVT, &cb_params);
}

void BTM_BleSetPaResponseData(UINT16 sync_handle, UINT16 req_evt, UINT8 req_subevt, UINT8 rsp_subevt, UINT8 rsp_slot, UINT8 rsp_data_len, UINT8 *rsp_data)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_periodic_adv_rsp_data(sync_handle, req_evt, req_subevt, rsp_subevt, rsp_slot, rsp_data_len, rsp_data)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.pa_rsp_data_evt.status = status;
    cb_params.pa_rsp_data_evt.sync_handle = sync_handle;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_PERIODIC_ADV_RESPONSE_DATA_EVT, &cb_params);
}

void BTM_BleSetPaSyncSubevt(UINT16 sync_handle, UINT16 periodic_adv_properties, UINT8 num_subevents_to_sync, UINT8 *subevt)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_set_periodic_sync_subevt(sync_handle, periodic_adv_properties, num_subevents_to_sync, subevt)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.pa_sync_subevt_evt.status = status;
    cb_params.pa_sync_subevt_evt.sync_handle = sync_handle;

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_SET_PERIODIC_SYNC_SUBEVT_EVT, &cb_params);
}

void btm_ble_pa_subevt_data_req_evt(tBTM_BLE_PA_SUBEVT_DATA_REQ_EVT *params)
{
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_PERIODIC_ADV_SUBEVT_DATA_REQUEST_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)params);
}

void btm_ble_pa_rsp_rpt_evt(tBTM_BLE_PA_RSP_REPORT_EVT *params)
{
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_PERIODIC_ADV_RESPONSE_REPORT_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)params);
}

#endif // #if (BT_BLE_FEAT_PAWR_EN == TRUE)

#if (BT_BLE_FEAT_CHANNEL_SOUNDING == TRUE)
void BTM_BleCSReadLocalSuppCaps(void)
{
    btsnd_hcic_ble_cs_read_local_supported_caps();
}

void btm_ble_cs_read_local_supp_caps_cmpl_evt(uint8_t *p, UINT16 evt_len)
{
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    BTM_BLE_HCI_EVT_CHECK_STATUS("cs_read_local_caps_cmpl", evt_len);

    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.status, p);
    evt_len--;

    if (cb_params.cs_read_local_supp_caps.status != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, cb_params.cs_read_local_supp_caps.status);
        cb_params.cs_read_local_supp_caps.status |= BTM_HCI_ERROR;
        goto _error;
    }

    if (!btm_ble_hci_evt_has_len("cs_read_local_caps_cmpl", evt_len, 28)) {
        cb_params.cs_read_local_supp_caps.status = BTM_HCI_ERROR | HCI_ERR_UNSPECIFIED;
        goto _error;
    }

    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.num_config_supported, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.max_consecutive_proc_supported, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.num_ant_supported, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.max_ant_paths_supported, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.roles_supported, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.modes_supported, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.rtt_capability, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.rtt_aa_only_n, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.rtt_sounding_n, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.rtt_random_payload_n, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.NADM_sounding_capability, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.NADM_random_capability, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.cs_sync_phys_supported, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.subfeatures_supported, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.T_IP1_times_supported, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.T_IP2_times_supported, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.T_FCS_times_supported, p);
    STREAM_TO_UINT16(cb_params.cs_read_local_supp_caps.T_PM_times_supported, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.T_SW_times_supported, p);
    STREAM_TO_UINT8(cb_params.cs_read_local_supp_caps.TX_SNR_capability, p);

_error:

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_READ_LOCAL_SUPP_CAPS_EVT, &cb_params);
}

void BTM_BleCSReadRemoteSuppCaps(UINT16 conn_handle)
{
    btsnd_hcic_ble_cs_read_remote_supported_capabilities(conn_handle);
}

void btm_ble_cs_read_remote_supp_caps_cmd_status(UINT8 status)
{
    if (status != HCI_SUCCESS) {
        tBTM_BLE_CS_READ_REMOTE_SUPP_CAPS_CMPL_EVT cs_read_remote_supp_caps = {0};
        cs_read_remote_supp_caps.status = (status | BTM_HCI_ERROR);

        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_READ_REMOTE_SUPP_CAPS_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)&cs_read_remote_supp_caps);
    }
}

void BTM_BleGapWriteCachedRemoteSupportedCaps(UINT16 conn_handle, UINT8 num_config_supported, UINT16 max_consecutive_proc_supported,
                                                UINT8 num_ant_supported, UINT8 max_ant_paths_supported, UINT8 roles_supported,
                                                UINT8 modes_supported, UINT8 rtt_capability, UINT8 rtt_aa_only_n,
                                                UINT8 rtt_sounding_n, UINT8 rtt_random_payload_n, UINT16 NADM_sounding_capability,
                                                UINT16 NADM_random_capability, UINT8  cs_sync_phys_supported, UINT16 subfeatures_supported,
                                                UINT16 T_IP1_times_supported, UINT16 T_IP2_times_supported, UINT16 T_FCS_times_supported,
                                                UINT16 T_PM_times_supported, UINT8 T_SW_times_supported, UINT8 TX_SNR_capability)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_cs_write_cached_remote_supported_capabilities(conn_handle, num_config_supported, max_consecutive_proc_supported,
                                                num_ant_supported, max_ant_paths_supported, roles_supported,
                                                modes_supported, rtt_capability, rtt_aa_only_n,
                                                rtt_sounding_n, rtt_random_payload_n, NADM_sounding_capability,
                                                NADM_random_capability, cs_sync_phys_supported, subfeatures_supported,
                                                T_IP1_times_supported, T_IP2_times_supported, T_FCS_times_supported,
                                                T_PM_times_supported, T_SW_times_supported, TX_SNR_capability)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("cs write cached remote support caps, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.cs_write_cached_remote_supp_caps.status = status;
    cb_params.cs_write_cached_remote_supp_caps.conn_handle = conn_handle;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_WRITE_CACHED_REMOTE_SUPP_CAPS_EVT, &cb_params);
}

void BTM_BleGapCsSecurityEnable(UINT16 conn_handle)
{
    btsnd_hcic_ble_cs_security_enable(conn_handle);
}

void btm_ble_cs_security_enable_cmd_status(UINT8 status)
{
    tBTM_BLE_CS_SEC_ENABLE_CMPL_EVT cs_security_enable = {0};
    if (status != HCI_SUCCESS) {
        cs_security_enable.status = (status | BTM_HCI_ERROR);
        cs_security_enable.conn_handle = 0xFFFF; // Invalid handle
        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SECURITY_ENABLE_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)&cs_security_enable);
    }
}

void BTM_BleGapCsSetDefaultSetting(UINT16 conn_handle, UINT8 role_enable, UINT8 cs_sync_ant_selection, INT8 max_tx_power)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_cs_set_default_settings(conn_handle, role_enable, cs_sync_ant_selection, max_tx_power)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("cs set default setting, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.cs_set_default_settings.status = status;
    cb_params.cs_set_default_settings.conn_handle = conn_handle;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SET_DEFAULT_SETTINGS_EVT, &cb_params);
}

void BTM_BleGapCsReadRemoteFaeTable(UINT16 conn_handle)
{
    btsnd_hcic_ble_cs_read_remote_fae_table(conn_handle);
}

void btm_ble_cs_read_remote_fae_table_cmd_status(UINT8 status)
{
    tBTM_BLE_CS_READ_REMOTE_FAE_TAB_CMPL_EVT cs_read_remote_fae_tab = {0};
    if (status != HCI_SUCCESS) {
        cs_read_remote_fae_tab.status = (status | BTM_HCI_ERROR);
        cs_read_remote_fae_tab.conn_handle = 0xFFFF;
        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_READ_REMOTE_FAE_TABLE_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)&cs_read_remote_fae_tab);
    }
}

void BTM_BleGapWriteCachedRemoteFaeTable(UINT16 conn_handle, UINT8 *remote_fae_table)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_cs_write_cached_remote_fae_table(conn_handle, remote_fae_table)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("cs write cached remote fae tab, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.cs_write_cached_remote_fae_tab.status = status;
    cb_params.cs_write_cached_remote_fae_tab.conn_handle = conn_handle;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_WRITE_CACHED_REMOTE_FAE_TAB_EVT, &cb_params);
}

void BTM_BleGapCsCreateConfig(UINT16 conn_handle, UINT8 config_id, UINT8 create_context,
                                UINT8 main_mode_type, UINT8 sub_mode_type, UINT8 min_main_mode_steps,
                                UINT8 max_main_mode_steps, UINT8 main_mode_repetition, UINT8 mode_0_steps,
                                UINT8 role, UINT8 rtt_type, UINT8 cs_sync_phy, UINT8 *channel_map,
                                UINT8 channel_map_repetition, UINT8 channel_selection_type, UINT8 ch3c_shape,
                                UINT8 ch3c_jump,UINT8 reserved)
{
    btsnd_hcic_ble_cs_create_config(conn_handle, config_id, create_context,
                                main_mode_type, sub_mode_type, min_main_mode_steps,
                                max_main_mode_steps, main_mode_repetition, mode_0_steps,
                                role, rtt_type, cs_sync_phy, channel_map,
                                channel_map_repetition, channel_selection_type, ch3c_shape,
                                ch3c_jump, reserved);
}

void BTM_BleGapCsRemoveConfig(UINT16 conn_handle, UINT8 config_id)
{
    /* Async: result via btm_ble_cs_update_config_cmd_status. Return is BOOLEAN,
     * not tHCI_STATUS — do not compare with HCI_SUCCESS. */
    btsnd_hcic_ble_cs_remove_config(conn_handle, config_id);
}

void btm_ble_cs_update_config_cmd_status(UINT8 status, BOOLEAN create)
{
    tBTM_BLE_CS_CONFIG_CMPL_EVT config_cmpl = {0};
    if (status != HCI_SUCCESS) {
        config_cmpl.status = (status | BTM_HCI_ERROR);
        config_cmpl.action = (create? 0x01:0x00);
        BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_CONFIG_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)&config_cmpl);
    }
}

void BTM_BleGapCsSetChannelClass(UINT8 *channel_class)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_cs_set_channel_classification(channel_class)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("cs set channel class, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SET_CHANNEL_CLASS_CMPL_EVT, &cb_params);
}

void BTM_BleGapCsSetProcParams(UINT16 conn_handle, UINT8 config_id, UINT16 max_procedure_len,
                                UINT16 min_procedure_interval, UINT16 max_procedure_interval,
                                UINT16 max_procedure_count, UINT32 min_subevent_len,
                                UINT32 max_subevent_len, UINT8 tone_ant_config_selection,
                                UINT8 phy, UINT8 tx_power_delta, UINT8 preferred_peer_antenna,
                                UINT8 SNR_control_initiator, UINT8 SNR_control_reflector)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_cs_set_procedure_params(conn_handle, config_id, max_procedure_len,
                                min_procedure_interval, max_procedure_interval,
                                max_procedure_count, min_subevent_len,
                                max_subevent_len, tone_ant_config_selection,
                                phy, tx_power_delta, preferred_peer_antenna,
                                SNR_control_initiator, SNR_control_reflector)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("cs set procedure params, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.cs_set_proc_params.status = status;
    cb_params.cs_set_proc_params.conn_handle = conn_handle;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_PROC_PARAMS_CMPL_EVT, &cb_params);
}

void BTM_BleGapCsProcEnable(UINT16 conn_handle, UINT8 config_id, UINT8 enable)
{
    /* Async: result via CS procedure enable complete event. Return is BOOLEAN,
     * not tHCI_STATUS — do not compare with HCI_SUCCESS. */
    btsnd_hcic_ble_cs_procedure_enable(conn_handle, config_id, enable);
}

void btm_ble_cs_read_remote_supp_caps_cmpl_evt(tBTM_BLE_CS_READ_REMOTE_SUPP_CAPS_CMPL_EVT *cs_read_remote_supp_caps)
{
    if (cs_read_remote_supp_caps->status != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, cs_read_remote_supp_caps->status);
        cs_read_remote_supp_caps->status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_READ_REMOTE_SUPP_CAPS_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)cs_read_remote_supp_caps);
}

void btm_ble_cs_read_remote_fae_tab_cmpl_evt(tBTM_BLE_CS_READ_REMOTE_FAE_TAB_CMPL_EVT *cs_read_remote_fae_tab)
{
    if (cs_read_remote_fae_tab->status != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, cs_read_remote_fae_tab->status);
        cs_read_remote_fae_tab->status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_READ_REMOTE_FAE_TABLE_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)cs_read_remote_fae_tab);
}

void btm_ble_cs_securuty_enable_cmpl_evt(tBTM_BLE_CS_SEC_ENABLE_CMPL_EVT *cs_security_enable)
{
    if (cs_security_enable->status != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, cs_security_enable->status);
        cs_security_enable->status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SECURITY_ENABLE_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)cs_security_enable);
}

void btm_ble_cs_config_cmpl_evt(tBTM_BLE_CS_CONFIG_CMPL_EVT *config_cmpl)
{
    if (config_cmpl->status != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, config_cmpl->status);
        config_cmpl->status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_CONFIG_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)config_cmpl);
}

void btm_ble_cs_proc_enable_cmpl_evt(tBTM_BLE_CS_PROC_ENABLE_CMPL_EVT *proc_en)
{
    if (proc_en->status != HCI_SUCCESS) {
        BTM_TRACE_ERROR("%s cmd err = 0x%x", __func__, proc_en->status);
        proc_en->status |= BTM_HCI_ERROR;
    }

    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_PROC_ENABLE_CMPL_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)proc_en);
}

void btm_ble_cs_subevt_result_evt(tBTM_BLE_CS_SUBEVT_RESULT_CMPL_EVT *subevt_result)
{
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SUBEVENT_RESULT_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)subevt_result);
}

void btm_ble_cs_subevt_continue_result_evt(tBTM_BLE_CS_SUBEVT_RESULT_CONTINUE_EVT *subevt_result_continue)
{
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SUBEVENT_RESULT_CONTINUE_EVT, (tBTM_BLE_5_GAP_CB_PARAMS *)subevt_result_continue);
}

#endif // (BT_BLE_FEAT_CHANNEL_SOUNDING == TRUE)

#if (BT_BLE_FEAT_CS_SECURITY_REQUIREMENTS == TRUE)
/* Host does not validate conn_handle range or CS_Security_Requirements reserved bits; Controller checks. */
void BTM_BleGapCsSetSecurityRequirements(UINT16 conn_handle, UINT64 cs_security_requirements)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_cs_set_security_requirements(conn_handle, cs_security_requirements)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("cs set security requirements, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.cs_set_security_requirements.status = status;
    cb_params.cs_set_security_requirements.conn_handle = conn_handle;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SET_SECURITY_REQUIREMENTS_CMPL_EVT, &cb_params);
}

/* Host does not validate CS_Security_Requirements reserved bits; Controller checks. */
void BTM_BleGapCsSetDefaultSecurityRequirements(UINT64 cs_security_requirements)
{
    tBTM_STATUS status = BTM_SUCCESS;
    tHCI_STATUS err = HCI_SUCCESS;
    tBTM_BLE_5_GAP_CB_PARAMS cb_params = {0};

    if ((err = btsnd_hcic_ble_cs_set_default_security_requirements(cs_security_requirements)) != HCI_SUCCESS) {
        BTM_TRACE_ERROR("cs set default security requirements, cmd err=0x%x", err);
        status = BTM_HCI_ERROR | err;
    }

    cb_params.cs_set_default_security_requirements.status = status;
    BTM_ExtBleCallbackTrigger(BTM_BLE_GAP_CS_SET_DEFAULT_SECURITY_REQUIREMENTS_CMPL_EVT, &cb_params);
}

#endif // (BT_BLE_FEAT_CS_SECURITY_REQUIREMENTS == TRUE)
