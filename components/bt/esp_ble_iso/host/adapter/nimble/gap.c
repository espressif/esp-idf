/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>

#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/buf.h>
#include <zephyr/bluetooth/hci.h>

#include <../host/hci_core.h>
#include <../host/iso_internal.h>

#include "../src/ble_hs_priv.h"
#include "host/ble_gap.h"
#include "host/ble_store.h"
#include "services/gap/ble_svc_gap.h"

#include "common/host.h"
#include "common/app/gap.h"

#include "nimble/hs_error.h"

LOG_MODULE_REGISTER(ISO_NGAP, CONFIG_BT_ISO_LOG_LEVEL);

/* ACL connect/disconnect events posted to the iso task and not handled yet. While
 * non-zero the common ACL table may be stale, e.g. a reused handle still maps to
 * the previous link. Atomic: updated on the NimBLE host task and the iso task. */
static BT_ISO_CTRL_BSS_ATTR uint32_t acl_evt_queued_cnt;

bool bt_le_nimble_gap_acl_evt_pending(void)
{
    return __atomic_load_n(&acl_evt_queued_cnt, __ATOMIC_RELAXED) != 0U;
}

void bt_le_nimble_gap_acl_evt_handled(void)
{
    __atomic_sub_fetch(&acl_evt_queued_cnt, 1U, __ATOMIC_RELAXED);
}

/* Map a NimBLE connection's security state to Zephyr bt_security_t.
 *
 * To reach L3/L4 the app must configure NimBLE for authenticated pairing:
 *   ble_hs_cfg.sm_mitm   = 1;
 *   ble_hs_cfg.sm_io_cap = <non-NO_IO cap matching the peer>;
 *                          (e.g. DISP_ONLY + KEYBOARD_ONLY -> Passkey Entry,
 *                                DISP_YES_NO on both sides -> Numeric Compare)
 * L4 additionally requires ble_hs_cfg.sm_sc = 1 (LE Secure Connections).
 *
 * Check sec_state.sc first (covers unbonded LE SC links); for bonded links
 * where sec_state.sc is not set (e.g. re-encryption from store), fall back
 * to the persisted sc bit in the peer/our LTK store record.
 */
static uint8_t nimble_desc_to_sec_level(const struct ble_gap_conn_desc *desc)
{
    const struct ble_gap_sec_state *sec_state = &desc->sec_state;
    struct ble_store_value_sec value = {0};
    struct ble_store_key_sec key = {0};
    bool sc;
    int rc;

    /* L1: !encrypted */
    if (!sec_state->encrypted) {
        return BT_SECURITY_L1;
    }

    /* L2: encrypted, unauthenticated (Just Works) */
    if (!sec_state->authenticated) {
        return BT_SECURITY_L2;
    }

    /* L3: encrypted, authenticated, key_size < 16 */
    if (sec_state->key_size < 16) {
        return BT_SECURITY_L3;
    }

    sc = sec_state->sc;
    if (!sc && sec_state->bonded) {
        key.peer_addr = desc->peer_id_addr;
        rc = (desc->role == BLE_GAP_ROLE_MASTER)
             ? ble_store_read_peer_sec(&key, &value)
             : ble_store_read_our_sec(&key, &value);
        if (rc != 0) {
            rc = (desc->role == BLE_GAP_ROLE_MASTER)
                 ? ble_store_read_our_sec(&key, &value)
                 : ble_store_read_peer_sec(&key, &value);
        }
        sc = (rc == 0 && value.sc);
    }

    if (!sc) {
        /* Cannot confirm SC -> conservatively L3 */
        return BT_SECURITY_L3;
    }

    /* L4: encrypted, authenticated, 128-bit key, LE Secure Connections */
    return BT_SECURITY_L4;
}

void bt_le_nimble_gap_post_event(void *param)
{
    struct bt_le_gap_app_param *qev = NULL;
    struct ble_gap_conn_desc desc = {0};
    struct ble_gap_event *ev = NULL;
    enum iso_queue_item_type q_type;
    bool acl_evt;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    memset(&desc, 0, sizeof(desc));
    ev = param;

    if (ev->type != BLE_GAP_EVENT_EXT_DISC &&
            ev->type != BLE_GAP_EVENT_PERIODIC_REPORT) {
        LOG_DBG("[N]PostGapEvt[%u]", ev->type);
    }

    /* TODO:
     * - Limit the adv report posted to ISO task;
     * - Limit the extended adv report posted to ISO task;
     * - Limit the periodic adv report posted to ISO task;
     *    - E.g. If the adv report contains any information interested by LE Audio.
     */

    switch (ev->type) {
#if MYNEWT_VAL(BLE_EXT_ADV)
    case BLE_GAP_EVENT_EXT_DISC:
        qev->type = BT_LE_GAP_APP_PARAM_EXT_SCAN_RECV;

        qev->ext_scan_recv.event_type = (ev->ext_disc.data_status << 5) | ev->ext_disc.props;
        qev->ext_scan_recv.addr.type = ev->ext_disc.addr.type;
        memcpy(qev->ext_scan_recv.addr.val, ev->ext_disc.addr.val, BT_ADDR_SIZE);
        qev->ext_scan_recv.rssi = ev->ext_disc.rssi;
        qev->ext_scan_recv.tx_power = ev->ext_disc.tx_power;
        qev->ext_scan_recv.sid = ev->ext_disc.sid;
        qev->ext_scan_recv.pri_phy = ev->ext_disc.prim_phy;
        qev->ext_scan_recv.sec_phy = ev->ext_disc.sec_phy;
        qev->ext_scan_recv.per_adv_itvl = ev->ext_disc.periodic_adv_itvl;
        qev->ext_scan_recv.data_len = ev->ext_disc.length_data;

        if (qev->ext_scan_recv.data_len) {
            qev->ext_scan_recv.data = bt_le_ext_calloc(1, qev->ext_scan_recv.data_len);
            BT_LE_ASSERT(qev->ext_scan_recv.data);

            memcpy(qev->ext_scan_recv.data, ev->ext_disc.data, qev->ext_scan_recv.data_len);
        }
        break;
#endif /* MYNEWT_VAL(BLE_EXT_ADV) */

#if MYNEWT_VAL(BLE_PERIODIC_ADV)
    case BLE_GAP_EVENT_PERIODIC_SYNC:
        qev->type = BT_LE_GAP_APP_PARAM_PA_SYNC;

        qev->pa_sync.status = ev->periodic_sync.status;
        qev->pa_sync.sync_handle = ev->periodic_sync.sync_handle;
        qev->pa_sync.addr.type = ev->periodic_sync.adv_addr.type;
        memcpy(qev->pa_sync.addr.val, ev->periodic_sync.adv_addr.val, BT_ADDR_SIZE);
        qev->pa_sync.sid = ev->periodic_sync.sid;
        qev->pa_sync.adv_phy = ev->periodic_sync.adv_phy;
        qev->pa_sync.per_adv_itvl = ev->periodic_sync.per_adv_ival;
        qev->pa_sync.adv_ca = ev->periodic_sync.adv_clk_accuracy;
        break;

#if MYNEWT_VAL(BLE_PERIODIC_ADV_SYNC_TRANSFER)
    case BLE_GAP_EVENT_PERIODIC_TRANSFER:
    case BLE_GAP_EVENT_PERIODIC_TRANSFER_V2:
        /* Both events share the same periodic_transfer union field; V2 only
         * adds PAwR-specific tail fields that this handler does not consume.
         */
        qev->type = BT_LE_GAP_APP_PARAM_PA_SYNC_PAST;

        qev->pa_sync_past.status = ev->periodic_transfer.status;
        qev->pa_sync_past.sync_handle = ev->periodic_transfer.sync_handle;
        qev->pa_sync_past.addr.type = ev->periodic_transfer.adv_addr.type;
        memcpy(qev->pa_sync_past.addr.val, ev->periodic_transfer.adv_addr.val, BT_ADDR_SIZE);
        qev->pa_sync_past.sid = ev->periodic_transfer.sid;
        qev->pa_sync_past.adv_phy = ev->periodic_transfer.adv_phy;
        qev->pa_sync_past.per_adv_itvl = ev->periodic_transfer.per_adv_itvl;
        qev->pa_sync_past.adv_ca = ev->periodic_transfer.adv_clk_accuracy;
        qev->pa_sync_past.conn_handle = ev->periodic_transfer.conn_handle;
        break;
#endif /* MYNEWT_VAL(BLE_PERIODIC_ADV_SYNC_TRANSFER) */

    case BLE_GAP_EVENT_PERIODIC_SYNC_LOST:
        qev->type = BT_LE_GAP_APP_PARAM_PA_SYNC_LOST;

        qev->pa_sync_lost.sync_handle = ev->periodic_sync_lost.sync_handle;
        qev->pa_sync_lost.reason = ev->periodic_sync_lost.reason;
        break;

    case BLE_GAP_EVENT_PERIODIC_REPORT:
        qev->type = BT_LE_GAP_APP_PARAM_PA_SYNC_RECV;

        qev->pa_sync_recv.sync_handle = ev->periodic_report.sync_handle;
        qev->pa_sync_recv.tx_power = ev->periodic_report.tx_power;
        qev->pa_sync_recv.rssi = ev->periodic_report.rssi;
        qev->pa_sync_recv.data_status = ev->periodic_report.data_status;
        qev->pa_sync_recv.data_len = ev->periodic_report.data_length;

        if (qev->pa_sync_recv.data_len) {
            qev->pa_sync_recv.data = bt_le_ext_calloc(1, qev->pa_sync_recv.data_len);
            BT_LE_ASSERT(qev->pa_sync_recv.data);

            memcpy(qev->pa_sync_recv.data, ev->periodic_report.data, qev->pa_sync_recv.data_len);
        }
        break;
#endif /* MYNEWT_VAL(BLE_PERIODIC_ADV) */

    case BLE_GAP_EVENT_CONNECT:
        qev->type = BT_LE_GAP_APP_PARAM_ACL_CONNECT;

        qev->acl_connect.status = ev->connect.status;
        if (qev->acl_connect.status == 0) {
            err = ble_gap_conn_find(ev->connect.conn_handle, &desc);
            BT_LE_ASSERT(err == 0);

            qev->acl_connect.conn_handle = desc.conn_handle;
            qev->acl_connect.role = desc.role;
            qev->acl_connect.dst.type = desc.peer_id_addr.type;
            memcpy(qev->acl_connect.dst.val, desc.peer_id_addr.val, BT_ADDR_SIZE);
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        qev->type = BT_LE_GAP_APP_PARAM_ACL_DISCONNECT;

        qev->acl_disconnect.conn_handle = ev->disconnect.conn.conn_handle;
        qev->acl_disconnect.reason = ev->disconnect.reason;
        break;

    case BLE_GAP_EVENT_ENC_CHANGE:
        qev->type = BT_LE_GAP_APP_PARAM_SECURITY_CHANGE;

        qev->security_change.status = ev->enc_change.status;
        if (qev->security_change.status == 0) {
            err = ble_gap_conn_find(ev->enc_change.conn_handle, &desc);
            BT_LE_ASSERT(err == 0);

            qev->security_change.conn_handle = ev->enc_change.conn_handle;
            qev->security_change.role = desc.role;
            qev->security_change.sec_level = nimble_desc_to_sec_level(&desc);
            qev->security_change.bonded = desc.sec_state.bonded;
            qev->security_change.dst.type = desc.peer_id_addr.type;
            memcpy(qev->security_change.dst.val, desc.peer_id_addr.val, BT_ADDR_SIZE);

            /* Capture the bonded LTK for the lib's CSIS SIRK encryption. Only
             * read when encrypted and bonded (unbonded links must not pick up
             * stale bond records), preferring the role-appropriate direction
             * (peer_sec for central, our_sec for peripheral). */
            if (desc.sec_state.encrypted && desc.sec_state.bonded) {
                struct ble_store_value_sec sec = {0};
                struct ble_store_key_sec skey = {0};
                bool ltk_found;

                skey.peer_addr = desc.peer_id_addr;
                if (desc.role == BLE_GAP_ROLE_MASTER) {
                    ltk_found = (ble_store_read_peer_sec(&skey, &sec) == 0 && sec.ltk_present) ||
                                (ble_store_read_our_sec(&skey, &sec) == 0 && sec.ltk_present);
                } else {
                    ltk_found = (ble_store_read_our_sec(&skey, &sec) == 0 && sec.ltk_present) ||
                                (ble_store_read_peer_sec(&skey, &sec) == 0 && sec.ltk_present);
                }

                if (ltk_found) {
                    memcpy(qev->security_change.ltk, sec.ltk, sizeof(qev->security_change.ltk));
                    qev->security_change.ltk_present = 1;
                    LOG_INF("[N]LtkFromStore[%u]", ev->enc_change.conn_handle);
                } else {
                    /* Encrypted and bonded but no stored LTK; CSIS SIRK
                     * encryption will have no key. */
                    LOG_WRN("[N]NoLtkForEnc[%u]", ev->enc_change.conn_handle);
                }
            }
        }
        break;

    default:
        LOG_WRN("[N]GapPostEvtUnexp[%u]", ev->type);
        free(qev);
        return;
    }

    /* High-volume reports go to the droppable floodable queue (named 1:1 after
     * the HCI report event); connection / PA-sync lifecycle events stay
     * reliable on the normal queue. Keep this mapping in sync with
     * bluedroid/gap.c. */
    switch (qev->type) {
    case BT_LE_GAP_APP_PARAM_EXT_SCAN_RECV:
        q_type = ISO_QUEUE_ITEM_TYPE_EXT_ADV_REPORT;
        break;
    case BT_LE_GAP_APP_PARAM_PA_SYNC_RECV:
        q_type = ISO_QUEUE_ITEM_TYPE_PER_ADV_REPORT;
        break;
    default:
        q_type = ISO_QUEUE_ITEM_TYPE_GAP_EVENT;
        break;
    }

    acl_evt = (qev->type == BT_LE_GAP_APP_PARAM_ACL_CONNECT ||
               qev->type == BT_LE_GAP_APP_PARAM_ACL_DISCONNECT);

    /* Count, post and uncount inside one gate entry: deinit waits for it and init
     * resets the count with the gate closed, so no count straddles a deinit/init.
     * Count before posting: the iso task may handle it before the post returns. */
    if (acl_evt) {
        if (!bt_le_iso_task_enter()) {
            ISO_POST_FAIL_LOG(-ESHUTDOWN, "[N]GapPostEvtFail[%d][%u]", -ESHUTDOWN, qev->type);
            goto free;
        }

#if MYNEWT_VAL(BLE_GATTC)
        /* Second-chance sweep for any GATT proc submitted in the window between
         * ble_gap_conn_broken()'s first ble_gattc_connection_broken() and
         * ble_hs_atomic_conn_delete(). Run inside the task gate and before
         * posting ACL_DISCONNECT so client callbacks still see bt_conn
         * CONNECTED and nrp_clear has not freed read_single.params_copy yet.
         * Guarded by host task + deleted conn so a reused handle on a new link
         * is never touched. Fails all remaining procs on this handle (including
         * app-initiated ones, which would otherwise dangle until the 30s ATT
         * timeout). Note: an indication slipped into this window loses its
         * NOTIFY_TX because the conn is already gone in NimBLE; nrp_clear
         * releases its node silently. */
        if (qev->type == BT_LE_GAP_APP_PARAM_ACL_DISCONNECT &&
                ble_hs_is_parent_task() &&
                ble_gap_conn_find(qev->acl_disconnect.conn_handle, &desc) != 0) {
            ble_gattc_connection_broken(qev->acl_disconnect.conn_handle);
        }
#endif /* MYNEWT_VAL(BLE_GATTC) */

        __atomic_add_fetch(&acl_evt_queued_cnt, 1U, __ATOMIC_RELAXED);
    }

    err = bt_le_iso_task_post(q_type, qev, sizeof(*qev));

    if (err && acl_evt) {
        __atomic_sub_fetch(&acl_evt_queued_cnt, 1U, __ATOMIC_RELAXED);
    }

    if (acl_evt) {
        bt_le_iso_task_exit();
    }

    if (err) {
        if (q_type == ISO_QUEUE_ITEM_TYPE_GAP_EVENT) {
            ISO_POST_FAIL_LOG(err, "[N]GapPostEvtFail[%d][%u]", err, qev->type);
        }
        goto free;
    }

    return;

free:
    bt_le_gap_event_free(qev);
}

uint32_t bt_le_nimble_gap_conn_interval_us_get(uint16_t conn_handle)
{
    struct ble_gap_conn_desc desc;
    int rc;

    rc = ble_gap_conn_find(conn_handle, &desc);
    if (rc) {
        LOG_WRN("[N]ConnItvlNoConn[%u][%d]", conn_handle, rc);
        return 0;
    }

    return BT_CONN_INTERVAL_TO_US(desc.conn_itvl);
}

uint8_t bt_le_nimble_gap_get_sec_level(uint16_t conn_handle)
{
    struct ble_gap_conn_desc desc;

    if (ble_gap_conn_find(conn_handle, &desc) != 0) {
        return BT_SECURITY_L1;
    }

    return nimble_desc_to_sec_level(&desc);
}

void bt_le_nimble_gap_init(void)
{
    /* Events dropped by the previous deinit were never handled. */
    __atomic_store_n(&acl_evt_queued_cnt, 0U, __ATOMIC_RELAXED);
}
