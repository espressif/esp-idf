/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <zephyr/autoconf.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>

#include <../host/conn_internal.h>

#include "bta/bta_api.h"
#include "bta/bta_gatt_api.h"
#include "bta/bta_gatt_common.h"
#include "bta_gattc_int.h"
#include "btc_gatt_util.h"
#include "btm_int.h"
#include "osi/allocator.h"
#include "stack/btm_api.h"
#include "stack/btm_ble_api.h"
#include "stack/gatt_api.h"

#include "common/host.h"
#include "common/addr.h"
#include "common/app/gap.h"
#include "common/app/gatt.h"

LOG_MODULE_REGISTER(ISO_BGAT, CONFIG_BT_ISO_LOG_LEVEL);

/* Use UUID with a fixed pattern 0x98 for ISO & LE Audio GATT Server.
 * 0x96/0x97 are reserved by BLE Mesh; pick a distinct byte for any new
 * module that follows this pattern. */
#define GATTS_APP_UUID_BYTE     0x98

static BT_ISO_EXT_RAM_BSS_ATTR tBT_UUID gatts_app_uuid;
static BT_ISO_EXT_RAM_BSS_ATTR tBTA_GATTS_IF gatts_if;

/* Use UUID with a fixed pattern 0x99 for ISO & LE Audio GATT Client */
#define GATTC_APP_UUID_BYTE     0x99

static BT_ISO_EXT_RAM_BSS_ATTR tBT_UUID gattc_app_uuid;
static BT_ISO_EXT_RAM_BSS_ATTR tBTA_GATTC_IF gattc_if;

/* Lightweight GATT stack app for BTU encryption-complete notifications only
 * (p_enc_cmpl_cb); separate UUID from GATTS/GATTC so deregistration is clean. */
#define GATT_ENC_APP_UUID_BYTE  0x9a

static BT_ISO_EXT_RAM_BSS_ATTR tBT_UUID enc_app_uuid;
static BT_ISO_EXT_RAM_BSS_ATTR tGATT_IF enc_gatt_if;

static BT_ISO_EXT_RAM_BSS_ATTR struct gatts_svc_cb *gatts_svc_cb;

static BT_ISO_EXT_RAM_BSS_ATTR struct gatt_conn gatt_conns[CONFIG_BT_MAX_CONN];

/* ACL events the GATT handlers produced during one dispatch, handled once
 * bt_le_bluedroid_gatt_handle_event() drops host_lock: at most a stale slot's
 * disconnect and the new link's connect. Only on the ISO task. */
static struct bt_le_gap_app_param acl_events[2];
static size_t acl_event_count;

/* Sems block bt_le_bluedroid_gatt_init() until the BTA app registrations
 * report back. gatts_sem is also reused by the audio adapter — only one
 * gatts_svc_cb is registered at a time, so sequential reuse is safe. */
static BT_ISO_CTRL_BSS_ATTR struct k_sem gatts_sem;
static BT_ISO_CTRL_BSS_ATTR struct k_sem gattc_sem;

/* Set by deinit before deleting the sems so a late BTA_*_REG_EVT skips the
 * give on a deleted handle. Same accepted residual race as hci.c's
 * direct_hci_shutting_down; the init-timeout window is near-unreachable. */
static BT_ISO_EXT_RAM_BSS_ATTR volatile bool gatt_shutting_down;

enum {
    GATTC_OP_READ,
    GATTC_OP_WRITE,
};

/* One in-flight GATTC op expecting a completion (read or write request).
 * WRITE_NO_RSP enters BTA's command queue without a node here; completions are
 * matched by op type and handle. */
struct gattc_list_node {
    sys_snode_t node;
    uint8_t type;
    union {
        struct {
            struct bt_gatt_read_params *params;
            struct bt_gatt_read_params params_copy;
        } read;
        struct bt_gatt_write_params *write_params;
    };
};

static struct gattc_list_node *gattc_list_node_alloc(uint8_t type, void *params)
{
    struct gattc_list_node *op;

    op = bt_le_ext_calloc(1, sizeof(*op));
    if (op == NULL) {
        return NULL;
    }

    op->type = type;

    if (type == GATTC_OP_READ) {
        op->read.params_copy = *(struct bt_gatt_read_params *)params;
        op->read.params = params;
    } else if (type == GATTC_OP_WRITE) {
        op->write_params = params;
    }

    return op;
}

static void gattc_list_drain(struct gatt_conn *gatt_conn)
{
    struct gattc_list_node *op;
    sys_snode_t *snode;

    while ((snode = sys_slist_get(&gatt_conn->gattc_list)) != NULL) {
        op = CONTAINER_OF(snode, struct gattc_list_node, node);

        LOG_DBG("[B]GattcOpDrain[%u]", op->type);
        /* lib clears its own state via disconn cb; don't invoke params->func
         * here (BTA also doesn't deliver cmpl_evt for queued ops on close). */
        free(op);
    }
}

/* One pending indication. Deep-copies params + data because the caller may
 * reuse the params slot or pass a stack-backed data buffer while we are
 * queued behind another in-flight indication. Mirrors NimBLE NRP. */
struct gatts_list_node {
    sys_snode_t node;
    struct bt_gatt_indicate_params params_copy;
    uint16_t value_handle;   /* resolved value handle for BTA dispatch */
    uint8_t *data_copy;      /* NULL if params->len == 0 */
};

/* Resolve attr (possibly by uuid lookup), validate INDICATE property for
 * CHRC declarations, and emit the value handle to dispatch on. */
static int gatts_indicate_resolve(const struct bt_gatt_attr *attr_in,
                                  const struct bt_uuid *uuid,
                                  const struct bt_gatt_attr **resolved_attr,
                                  uint16_t *value_handle)
{
    struct bt_gatt_chrc *chrc;
    struct notify_data data;
    uint16_t handle;

    memset(&data, 0, sizeof(data));
    data.attr = attr_in;
    data.handle = bt_gatt_attr_get_handle(data.attr);

    if (uuid) {
        if (bt_gatts_find_attr_by_uuid(&data, uuid) == false) {
            return -ENOENT;
        }
    } else if (data.handle == 0) {
        return -ENOENT;
    }

    handle = data.handle;

    if (bt_uuid_cmp(data.attr->uuid, BT_UUID_GATT_CHRC) == 0) {
        BT_LE_ASSERT(data.attr->user_data);
        chrc = data.attr->user_data;

        if ((chrc->properties & BT_GATT_CHRC_INDICATE) == 0) {
            return -EINVAL;
        }

        handle = bt_gatt_attr_value_handle(data.attr);
    }

    *resolved_attr = data.attr;
    *value_handle = handle;

    return 0;
}

static struct gatts_list_node *gatts_list_node_alloc(struct bt_gatt_indicate_params *ip,
                                                     const struct bt_gatt_attr *attr,
                                                     uint16_t value_handle)
{
    struct gatts_list_node *n;

    n = bt_le_ext_calloc(1, sizeof(*n));
    if (n == NULL) {
        return NULL;
    }

    n->params_copy = *ip;
    n->params_copy.attr = attr;        /* freeze the resolved attr in the copy */
    n->value_handle = value_handle;
    n->data_copy = NULL;

    if (ip->len > 0) {
        BT_LE_ASSERT(ip->data);

        n->data_copy = bt_le_ext_malloc(ip->len);
        if (n->data_copy == NULL) {
            free(n);
            return NULL;
        }

        memcpy(n->data_copy, ip->data, ip->len);
    }
    /* lib sees the copy in func cb, so point copy's data at our backing buf */
    n->params_copy.data = n->data_copy;

    return n;
}

static void gatts_list_node_free(struct gatts_list_node *n)
{
    if (n == NULL) {
        return;
    }

    free(n->data_copy);
    free(n);
}

/* Marker for one in-flight notify. BTA fires CONF_EVT for notify too — we
 * push one of these per send and pop in handle_gatts_notify_tx_event to keep
 * the indication queue (gatts_list) unmolested. */
struct gatts_notify_node {
    sys_snode_t node;
    uint16_t value_handle;
};

static void gatts_notify_list_drain(struct gatt_conn *gatt_conn)
{
    struct gatts_notify_node *n;
    sys_snode_t *snode;

    while ((snode = sys_slist_get(&gatt_conn->gatts_notify_list)) != NULL) {
        n = CONTAINER_OF(snode, struct gatts_notify_node, node);
        free(n);
    }
}

/* Remove the first notify marker whose value_handle matches. Used by
 * handle_gatts_notify_tx_event so an indication CONF cannot be mistaken for
 * a notify CONF when a notify marker is already queued (BTU/ISO race). */
static struct gatts_notify_node *
gatts_notify_take_by_handle(struct gatt_conn *gatt_conn, uint16_t handle)
{
    struct gatts_notify_node *notify;
    struct gatts_notify_node *tmp;
    sys_snode_t *prev = NULL;

    SYS_SLIST_FOR_EACH_CONTAINER_SAFE(&gatt_conn->gatts_notify_list, notify, tmp, node) {
        if (notify->value_handle == handle) {
            sys_slist_remove(&gatt_conn->gatts_notify_list, prev, &notify->node);
            return notify;
        }
        prev = &notify->node;
    }

    return NULL;
}

/* Rewrite a slot's conn_id to the GATTS/GATTC gatt_if (low byte); the BTA index
 * (high byte) is shared on one ACL. Lets a dual-role link op on the right conn_id. */
static inline uint16_t to_gatts_conn_id(uint16_t conn_id)
{
    return BTC_GATT_CREATE_CONN_ID(gatts_if, BTC_GATT_GET_CONN_ID(conn_id));
}

static inline uint16_t to_gattc_conn_id(uint16_t conn_id)
{
    return BTC_GATT_CREATE_CONN_ID(gattc_if, BTC_GATT_GET_CONN_ID(conn_id));
}

static void gatts_indicate_dispatch(struct bt_conn *conn,
                                    uint16_t conn_id,
                                    struct gatts_list_node *n)
{
    LOG_DBG("[B]GattsIndDispatch[%u][%u]", conn->handle, n->value_handle);

    BTA_GATTS_HandleValueIndication(to_gatts_conn_id(conn_id), n->value_handle,
                                    n->params_copy.len, n->data_copy, true);
}

/* Silent drain — used by reset_gatt_conn as a safety net. The disconnect
 * handler is expected to have already fired func for each pending node
 * (mirrors NimBLE stack's ble_gatts_indicate_fail_notconn on disconn). */
static void gatts_list_drain(struct gatt_conn *gatt_conn)
{
    struct gatts_list_node *n;
    sys_snode_t *snode;

    while ((snode = sys_slist_get(&gatt_conn->gatts_list)) != NULL) {
        n = CONTAINER_OF(snode, struct gatts_list_node, node);

        LOG_DBG("[B]GattsIndDrain[%u]", n->value_handle);
        gatts_list_node_free(n);
    }
}

uint8_t bt_le_bluedroid_gattc_get_if(void)
{
    /* BTA assigns a positive client_if on successful registration; 0 means
     * the engine hasn't completed BTA_GATTC_AppRegister yet. Returning
     * 0xFF (ESP_GATT_IF_NONE) signals the caller to bail rather than feed
     * a junk handle into esp_ble_gattc_aux_open() / etc. */
    if (gattc_if == 0) {
        LOG_WRN("[B]GetGattcIfBeforeInit");
        return 0xFF; /* ESP_GATT_IF_NONE */
    }

    return gattc_if;
}

uint8_t bt_le_bluedroid_gatts_get_if(void)
{
    /* Callers pass this straight to BTA without checking, so the value matters
     * less than the log: a silent 0 surfaces only as an unexplained sem timeout. */
    if (gatts_if == 0) {
        LOG_WRN("[B]GetGattsIfBeforeInit");
        return 0xFF; /* ESP_GATT_IF_NONE */
    }

    return gatts_if;
}

void bt_le_bluedroid_gatts_sem_reset(void)
{
    /* Must run BEFORE the BTA op that triggers the producer. Drains any
     * stale give from a prior timed-out op and clears .result so the
     * next take reads exactly what this op's producer writes. */
    k_sem_reset(&gatts_sem);
}

int bt_le_bluedroid_gatts_sem_take(void)
{
    int rc;

    rc = k_sem_take(&gatts_sem, K_SEM_SHORT);
    if (rc) {
        return rc;
    }

    return gatts_sem.result;
}

void bt_le_bluedroid_gatts_sem_give(int result)
{
    gatts_sem.result = result;
    k_sem_give(&gatts_sem);
}

struct gatt_conn *bt_le_bluedroid_find_gatt_conn_with_addr(uint8_t addr_type,
                                                           const uint8_t addr[6],
                                                           bool ignore_type)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        if (gatt_conns[i].used &&
                (ignore_type || gatt_conns[i].peer.type == addr_type) &&
                memcmp(gatt_conns[i].peer.val, addr, BT_ADDR_SIZE) == 0) {
            return &gatt_conns[i];
        }
    }

    return NULL;
}

struct gatt_conn *bt_le_bluedroid_find_gatt_conn_with_handle(uint16_t conn_handle)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        if (gatt_conns[i].used &&
                gatt_conns[i].conn_handle == conn_handle) {
            return &gatt_conns[i];
        }
    }

    return NULL;
}

struct gatt_conn *bt_le_bluedroid_find_free_gatt_conn(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        if (gatt_conns[i].used == 0) {
            memset(&gatt_conns[i], 0, sizeof(gatt_conns[i]));
            return &gatt_conns[i];
        }
    }

    return NULL;
}

/* Exact slot lookup by BTA conn_id (full gatt_if + connection index). */
static struct gatt_conn *find_gatt_conn_with_conn_id(uint16_t conn_id)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        if (gatt_conns[i].used && gatt_conns[i].conn_id == conn_id) {
            return &gatt_conns[i];
        }
    }

    return NULL;
}

/* Slot lookup for a BTA request/completion: exact conn_id, else fall back to the
 * connection index (high byte) so a dual-role link resolves either gatt_if. */
static struct gatt_conn *find_gatt_conn_by_conn_id_or_index(uint16_t conn_id)
{
    struct gatt_conn *gatt_conn = find_gatt_conn_with_conn_id(conn_id);

    if (gatt_conn == NULL) {
        for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
            if (gatt_conns[i].used &&
                    BTC_GATT_GET_CONN_ID(gatt_conns[i].conn_id) == BTC_GATT_GET_CONN_ID(conn_id)) {
                gatt_conn = &gatt_conns[i];
                break;
            }
        }
    }

    return gatt_conn;
}

/* Map an ACL conn_handle to the BTA conn_id for BTA_GATT[CS]_* calls. Returns
 * false if the link is already torn down (slot gone) — caller skips the BTA op. */
static bool gatt_conn_id_lookup(uint16_t conn_handle, uint16_t *conn_id)
{
    struct gatt_conn *gatt_conn;

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn_handle);
    if (gatt_conn == NULL) {
        return false;
    }

    *conn_id = gatt_conn->conn_id;
    return true;
}

static void reset_gatt_conn(struct gatt_conn *gatt_conn)
{
    gattc_list_drain(gatt_conn);
    gatts_list_drain(gatt_conn);
    gatts_notify_list_drain(gatt_conn);
    free(gatt_conn->prep_buf);   /* free(NULL) is safe when no long write was in flight */
    memset(gatt_conn, 0, sizeof(*gatt_conn));
    gatt_conn->conn_handle = UINT16_MAX;
}

/* Bluedroid surfaces a 16-bit disconnect reason mixing 8-bit HCI codes with
 * host-side extensions (gatt_api.h: GATT_CONN_CANCEL/_NONE). Downstream cb
 * mirrors Zephyr's uint8_t signature — map the extensions to the closest HCI
 * Vol 1 Part F equivalent rather than letting them silently truncate to 0x00
 * (which would look like a graceful disconnect). */
static uint8_t bta_disconn_reason_to_hci(uint16_t reason)
{
    if (reason <= 0xFF) {
        return (uint8_t)reason;
    }

    switch (reason) {
    case 0x0100:                  /* GATT_CONN_CANCEL — local-initiated cancel.
                                   * Macro aliases L2CAP_CONN_CANCEL whose def
                                   * lives in l2cdefs.h (not transitively
                                   * included), so use the numeric literal. */
        return HCI_ERR_CONN_CAUSE_LOCAL_HOST;   /* 0x16 */
    case BTA_GATT_CONN_NONE:      /* 0x0101 — no link to cancel */
        return HCI_ERR_NO_CONNECTION;           /* 0x02 */
    default:
        LOG_WRN("[B]UnknownDisconnReason[0x%04x]", reason);
        return HCI_ERR_UNSPECIFIED;             /* 0x1F */
    }
}

static void gattc_connect_event_handler(tBTA_GATTC_CONNECT *connect)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_CONNECT_EVENT;

    qev->gattc_connect.conn_handle = connect->conn_handle;
    qev->gattc_connect.conn_id = connect->conn_id;
    qev->gattc_connect.role = connect->link_role;
    qev->gattc_connect.peer.type = connect->ble_addr_type;
    memcpy(qev->gattc_connect.peer.val, connect->remote_bda, BT_ADDR_SIZE);

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcConnPostFail[%d]", err);
        free(qev);
    }
}

static void gattc_disconnect_event_handler(tBTA_GATTC_DISCONNECT *disconnect)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_DISCONNECT_EVENT;

    qev->gattc_disconnect.conn_id = disconnect->conn_id;
    qev->gattc_disconnect.reason = bta_disconn_reason_to_hci(disconnect->reason);

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcDiscPostFail[%d]", err);
        free(qev);
    }
}

static void gattc_open_event_handler(tBTA_GATTC_OPEN *open)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_OPEN_EVENT;

    qev->gattc_open.status = open->status;
    qev->gattc_open.conn_id = open->conn_id;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcOpenPostFail[%d]", err);
        free(qev);
    }
}

static void gattc_mtu_event_handler(tBTA_GATTC_CFG_MTU *cfg_mtu)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_MTU_EVENT;

    qev->gattc_mtu.status = cfg_mtu->status;
    qev->gattc_mtu.conn_id = cfg_mtu->conn_id;
    qev->gattc_mtu.mtu = cfg_mtu->mtu;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcMtuPostFail[%d]", err);
        free(qev);
    }
}

static void gattc_disc_cmpl_event_handler(tBTA_GATTC_DIS_CMPL *disc_cmpl)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_DISC_CMPL_EVENT;

    qev->gattc_disc_cmpl.status = disc_cmpl->status;
    qev->gattc_disc_cmpl.conn_id = disc_cmpl->conn_id;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcDiscCmplPostFail[%d]", err);
        free(qev);
    }
}

/* A peer DB already cached at open (e.g. loaded from NVS with
 * CONFIG_BT_GATTC_CACHE_NVS_FLASH) is not discovered again, so BTA never
 * sends DIS_SRVC_CMPL; report the completion the app waits for here. */
static void gattc_open_cached_disc_cmpl(tBTA_GATTC_OPEN *open)
{
    tBTA_GATTC_DIS_CMPL disc_cmpl = {
        .conn_id = open->conn_id,
        .status = BTA_GATT_OK,
    };
    tBTA_GATTC_CLCB *p_clcb;

    if (open->status != BTA_GATT_OK) {
        return;
    }

    p_clcb = bta_gattc_find_clcb_by_conn_id(open->conn_id);
    if (p_clcb == NULL || p_clcb->p_srcb == NULL ||
            p_clcb->p_srcb->state != BTA_GATTC_SERV_IDLE ||
            p_clcb->p_srcb->p_srvc_cache == NULL) {
        return;
    }

    LOG_INF("[B]GattcDbCached[0x%04x]", open->conn_id);

    gattc_disc_cmpl_event_handler(&disc_cmpl);
}

static void gattc_read_chrc_event_handler(tBTA_GATTC_READ *read)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_READ_CHRC_EVENT;

    qev->gattc_read_chrc.status = read->status;
    qev->gattc_read_chrc.conn_id = read->conn_id;
    qev->gattc_read_chrc.attr_handle = read->handle;

    if (read->p_value &&
            read->p_value->len &&
            read->p_value->p_value) {
        qev->gattc_read_chrc.len = read->p_value->len;

        qev->gattc_read_chrc.value = bt_le_ext_calloc(1, read->p_value->len);
        BT_LE_ASSERT(qev->gattc_read_chrc.value);

        memcpy(qev->gattc_read_chrc.value, read->p_value->p_value, read->p_value->len);
    }

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcReadChrcPostFail[%d]", err);
        bt_le_gatt_event_free(qev);
    }
}

static void gattc_write_chrc_event_handler(tBTA_GATTC_WRITE *write)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_WRITE_CHRC_EVENT;

    qev->gattc_write_chrc.status = write->status;
    qev->gattc_write_chrc.conn_id = write->conn_id;
    qev->gattc_write_chrc.attr_handle = write->handle;
    qev->gattc_write_chrc.offset = write->offset;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcWriteChrcPostFail[%d]", err);
        free(qev);
    }
}

static void gatts_notify_tx_event_handler(tBTA_GATTS_REQ *req)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_NOTIFY_TX_EVENT;

    /* BTA fires CONF_EVT for both indication acks and immediate notify
     * completions; tBTA_GATTS_REQ carries no flag to tell them apart. The
     * bluedroid handler matches by attr_handle against gatts_list head /
     * gatts_notify_list markers (see gatts_notify_take_by_handle), so
     * is_notify here is left unused on this path. */
    qev->gatts_notify_tx.is_notify = false;
    qev->gatts_notify_tx.conn_id = req->conn_id;
    qev->gatts_notify_tx.attr_handle = req->handle;
    qev->gatts_notify_tx.status = req->status;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattsNotifyTxPostFail[%d]", err);
        free(qev);
    }
}

static void gattc_notify_rx_event_handler(tBTA_GATTC_NOTIFY *notify)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_NOTIFY_RX_EVENT;

    qev->gattc_notify_rx.is_notify = notify->is_notify;
    qev->gattc_notify_rx.conn_id = notify->conn_id;
    qev->gattc_notify_rx.attr_handle = notify->handle;

    if (notify->len) {
        qev->gattc_notify_rx.len = notify->len;

        qev->gattc_notify_rx.value = bt_le_ext_calloc(1, notify->len);
        BT_LE_ASSERT(qev->gattc_notify_rx.value);

        memcpy(qev->gattc_notify_rx.value, notify->value, notify->len);
    }

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcNotifyRxPostFail[%d]", err);
        if (qev->gattc_notify_rx.value) {
            free(qev->gattc_notify_rx.value);
        }
        free(qev);
    }
}

static void gatts_connect_event_handler(tBTA_GATTS_CONN *connect)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_CONNECT_EVENT;

    qev->gatts_connect.conn_handle = connect->conn_handle;
    qev->gatts_connect.conn_id = connect->conn_id;
    qev->gatts_connect.role = connect->link_role;
    qev->gatts_connect.peer.type = connect->ble_addr_type;
    memcpy(qev->gatts_connect.peer.val, connect->remote_bda, BT_ADDR_SIZE);

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattsConnPostFail[%d]", err);
        free(qev);
    }
}

static void gatts_disconnect_event_handler(tBTA_GATTS_CONN *disconnect)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_DISCONNECT_EVENT;

    qev->gatts_disconnect.conn_id = disconnect->conn_id;
    qev->gatts_disconnect.reason = bta_disconn_reason_to_hci(disconnect->reason);

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattsDiscPostFail[%d]", err);
        free(qev);
    }
}

static void gatts_mtu_event_handler(tBTA_GATTS_REQ *req)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    /* req->p_data is non-NULL here: BTA always passes a stack object. */
    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_MTU_EVENT;

    qev->gatts_mtu.conn_id = req->conn_id;
    qev->gatts_mtu.mtu = req->p_data->mtu;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattsMtuPostFail[%d]", err);
        free(qev);
    }
}

/* Snapshot current LE link security on BTU for the common GATT read-security
 * gate (closes the BTU-write vs BTC-AUTH_CMPL race without mutating the ACL
 * slot's encrypt/sec_level, which must stay untouched for pairing_complete).
 *
 * Uses BTM_SEC_FLAG_AUTHENTICATED (current-link MITM bit, matching BTM's own
 * check in btm_ble.c:1698-1703) rather than persistent BTM_SEC_FLAG_LKEY_AUTHED
 * (used by Bluedroid's GATT server). Trade-offs accepted:
 *   - First MITM pairing in passkey-display role stays at L2 until AUTH_CMPL
 *     (BTM_BlePasskeyReply is not called); all lib characteristics are L2.
 *   - Re-pairing failure that keeps the link up (SMP_CONN_TOUT only) retains
 *     AUTHENTICATED until disconnect, matching BTM's own judgment.
 * L4 (LE SC) is derived from the device record's auth_mode and 16-byte key
 * size once SMP has recorded them on BTU:
 *   - Bonded re-encryption already has auth_mode restored from storage and
 *     enc_key_size populated on encryption, so L4 is reported immediately.
 *   - First SC pairing writes auth_mode in smp_proc_pairing_cmpl() after
 *     encryption completes, so it stays at L3 until AUTH_CMPL (same as before).
 *   - Re-pairing downgrading SC to legacy MITM could briefly observe the stale
 *     SC auth_mode between encryption and pairing completion (mitigated when
 *     BT_BLE_SMP_HARDENED_REPAIRING is enabled (default)). */
static uint8_t bluedroid_btm_sec_level(const uint8_t *bda)
{
    uint8_t sec_flags = 0;

    if (!BTM_GetSecurityFlagsByTransport((uint8_t *)bda, &sec_flags, BT_TRANSPORT_LE)) {
        return BT_SECURITY_L1;
    }

    if (!(sec_flags & BTM_SEC_FLAG_ENCRYPTED)) {
        return BT_SECURITY_L1;
    }

    if (sec_flags & BTM_SEC_FLAG_AUTHENTICATED) {
#if (SMP_INCLUDED == TRUE)
        tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev((uint8_t *)bda);

        if (p_dev_rec != NULL &&
                (p_dev_rec->ble.auth_mode & BTM_LE_AUTH_REQ_SC_ONLY) &&
                p_dev_rec->enc_key_size >= 16) {
            return BT_SECURITY_L4;
        }
#endif
        return BT_SECURITY_L3;
    }

    return BT_SECURITY_L2;
}

static void gatts_read_req_handler(tBTA_GATTS_REQ *req)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_READ_EVENT;

    qev->gatts_read.conn_id = req->conn_id;
    qev->gatts_read.trans_id = req->trans_id;
    memcpy(qev->gatts_read.peer, req->remote_bda, BT_ADDR_SIZE);
    qev->gatts_read.attr_handle = req->p_data->read_req.handle;
    qev->gatts_read.offset = req->p_data->read_req.offset;
    qev->gatts_read.is_long = req->p_data->read_req.is_long;
    qev->gatts_read.need_rsp = req->p_data->read_req.need_rsp;
    qev->gatts_read.sec_level = bluedroid_btm_sec_level(req->remote_bda);

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattsReadPostFail[%d]", err);
        if (req->p_data->read_req.need_rsp) {
            GATTS_SendRsp(req->conn_id, req->trans_id, GATT_ERR_UNLIKELY, NULL);
        }
        free(qev);
    }
}

static void gatts_write_req_handler(tBTA_GATTS_REQ *req)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    /* req->p_data is non-NULL here: BTA always passes a stack object. */
    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_WRITE_EVENT;

    qev->gatts_write.conn_id = req->conn_id;
    qev->gatts_write.trans_id = req->trans_id;
    memcpy(qev->gatts_write.peer, req->remote_bda, BT_ADDR_SIZE);
    qev->gatts_write.attr_handle = req->p_data->write_req.handle;
    qev->gatts_write.offset = req->p_data->write_req.offset;
    qev->gatts_write.is_prep = req->p_data->write_req.is_prep;
    qev->gatts_write.need_rsp = req->p_data->write_req.need_rsp;
    qev->gatts_write.sec_level = bluedroid_btm_sec_level(req->remote_bda);

    if (req->p_data->write_req.len) {
        qev->gatts_write.len = req->p_data->write_req.len;

        qev->gatts_write.value = bt_le_ext_calloc(1, req->p_data->write_req.len);
        BT_LE_ASSERT(qev->gatts_write.value);

        memcpy(qev->gatts_write.value, req->p_data->write_req.value, req->p_data->write_req.len);
    }

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattsWritePostFail[%d]", err);
        if (req->p_data->write_req.need_rsp) {
            GATTS_SendRsp(req->conn_id, req->trans_id, GATT_ERR_UNLIKELY, NULL);
        }
        bt_le_gatt_event_free(qev);
    }
}

static void gatts_exec_write_req_handler(tBTA_GATTS_REQ *req)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_EXEC_WRITE_EVENT;
    qev->gatts_exec_write.conn_id = req->conn_id;
    qev->gatts_exec_write.trans_id = req->trans_id;
    qev->gatts_exec_write.exec = req->p_data &&
                                 req->p_data->exec_write == GATT_PREP_WRITE_EXEC;
    qev->gatts_exec_write.sec_level = bluedroid_btm_sec_level(req->remote_bda);

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattsExecPostFail[%d]", err);
        GATTS_SendRsp(req->conn_id, req->trans_id, GATT_ERR_UNLIKELY, NULL);
        free(qev);
    }
}

/* Absorb GATT server request fan-out (e.g. MTU exchange in gatt_sr.c:1357)
 * so gatt_sr_send_req_callback() does not log warnings for the enc listener. */
static void gatt_enc_req_noop_cb(UINT16 conn_id, UINT32 trans_id,
                                 tGATTS_REQ_TYPE type, tGATTS_DATA *p_data)
{
    ARG_UNUSED(conn_id);
    ARG_UNUSED(trans_id);
    ARG_UNUSED(type);
    ARG_UNUSED(p_data);
}

/* Runs on BTU via btm_ble_link_encrypted() -> gatt_notify_enc_cmpl() for every
 * LE link encryption change (including failures, where bluedroid_btm_sec_level
 * returns L1 and we skip posting). Enqueues ahead of BTC's AUTH_CMPL to narrow
 * the read-security gate window when the peer sends no GATT request after
 * encryption (e.g. local VCS Volume State notifications). */
static void gatt_enc_cmpl_cb(tGATT_IF gatt_if, BD_ADDR bd_addr)
{
    struct bt_le_gatt_event_param *qev;
    uint8_t sec_level;
    int err;

    ARG_UNUSED(gatt_if);

    if (gatt_shutting_down) {
        return;
    }

    sec_level = bluedroid_btm_sec_level(bd_addr);
    if (sec_level <= BT_SECURITY_L1) {
        return;
    }

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTS_ENC_CMPL_EVENT;
    memcpy(qev->gatts_enc_cmpl.peer, bd_addr, BT_ADDR_SIZE);
    qev->gatts_enc_cmpl.sec_level = sec_level;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattEncCmplPostFail[%d]", err);
        free(qev);
    }
}

static const tGATT_CBACK gatt_enc_cback = {
    .p_req_cb = gatt_enc_req_noop_cb,
    .p_enc_cmpl_cb = gatt_enc_cmpl_cb,
};

static void gatts_app_cb(tBTA_GATTS_EVT event, tBTA_GATTS *p_data)
{
    /* Handle DEREG_EVT before gatt_shutting_down: BTA_GATTS_AppDeregister is
     * async and already cleared gatts_if before this runs on BTU. Deregister
     * the companion encryption-listener app ONLY here (never from a runtime
     * rollback path, because GATT_Deregister() disconnects unheld links). */
    if (event == BTA_GATTS_DEREG_EVT) {
        LOG_DBG("[B]GattsDeregEvt[%u]", p_data->reg_oper.server_if);
        if (enc_gatt_if != 0) {
            GATT_Deregister(enc_gatt_if);
            enc_gatt_if = 0;
        }
        return;
    }

    /* BTA_GATTS_AppDeregister is async, so its events land after deinit returns.
     * Drop on the flag, not gatts_if - a re-register can hand back the same if. */
    if (gatt_shutting_down) {
        LOG_INF("[B]GattsDropEvt[%u]", event);
        return;
    }

    switch (event) {
    case BTA_GATTS_REG_EVT:
        LOG_DBG("[B]GattsRegEvt[%u][%u]",
                p_data->reg_oper.status, p_data->reg_oper.server_if);
        LOG_DBG("[B]GattsRegUuid[%u][%02x][%02x]",
                p_data->reg_oper.uuid.len,
                p_data->reg_oper.uuid.uu.uuid128[0],
                p_data->reg_oper.uuid.uu.uuid128[1]);

        if (p_data->reg_oper.status == BTA_GATT_OK &&
                memcmp(&p_data->reg_oper.uuid, &gatts_app_uuid, sizeof(tBT_UUID)) == 0) {
            gatts_if = p_data->reg_oper.server_if;

            if (enc_gatt_if != 0) {
                /* Previous deinit missed DEREG_EVT; keep existing registration. */
                LOG_WRN("[B]GattEncIfAlreadyReg[%u]", enc_gatt_if);
            } else {
                enc_app_uuid.len = LEN_UUID_128;
                memset(enc_app_uuid.uu.uuid128, GATT_ENC_APP_UUID_BYTE, LEN_UUID_128);
                enc_gatt_if = GATT_Register(&enc_app_uuid, &gatt_enc_cback);
                if (enc_gatt_if == 0) {
                    /* GATT_MAX_APPS (8) full or UUID collision with another
                     * component; degrade gracefully to per-request snapshots. */
                    LOG_WRN("[B]GattEncIfRegFail");
                }
            }
        }

        gatts_sem.result = p_data->reg_oper.status;
        k_sem_give(&gatts_sem);
        break;

    case BTA_GATTS_CONNECT_EVT:
        LOG_INF("[B]GattsConnEvt[%u][0x%04x][0x%03x]",
                p_data->conn.server_if, p_data->conn.conn_id, p_data->conn.conn_handle);
        LOG_DBG("[B]GattsConnBda[%u][%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->conn.ble_addr_type,
                p_data->conn.remote_bda[0], p_data->conn.remote_bda[1],
                p_data->conn.remote_bda[2], p_data->conn.remote_bda[3],
                p_data->conn.remote_bda[4], p_data->conn.remote_bda[5]);
        LOG_DBG("[B]GattsConnParams[%u][%u][%u][%u][%u]",
                p_data->conn.transport, p_data->conn.link_role,
                p_data->conn.conn_params.interval, p_data->conn.conn_params.latency,
                p_data->conn.conn_params.timeout);

        if (p_data->conn.server_if != gatts_if) {
            LOG_ERR("[B]GattsConnUnknownIf[%u][%u]", p_data->conn.server_if, gatts_if);
            break;
        }

        gatts_connect_event_handler(&p_data->conn);
        break;

    case BTA_GATTS_DISCONNECT_EVT:
        LOG_INF("[B]GattsDisconnEvt[%u][0x%04x][%u]",
                p_data->conn.server_if, p_data->conn.conn_id, p_data->conn.reason);
        LOG_DBG("[B]GattsDisconnBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->conn.remote_bda[0], p_data->conn.remote_bda[1],
                p_data->conn.remote_bda[2], p_data->conn.remote_bda[3],
                p_data->conn.remote_bda[4], p_data->conn.remote_bda[5]);

        if (p_data->conn.server_if != gatts_if) {
            LOG_ERR("[B]GattsDisconnUnknownIf[%u][%u]", p_data->conn.server_if, gatts_if);
            break;
        }

        gatts_disconnect_event_handler(&p_data->conn);
        break;

    case BTA_GATTS_OPEN_EVT:
        LOG_INF("[B]GattsOpenEvt[%u][%u]",
                p_data->open.status, p_data->open.server_if);
        break;

    case BTA_GATTS_CANCEL_OPEN_EVT:
        LOG_DBG("[B]GattsCancelOpenEvt[%u][%u]",
                p_data->cancel_open.status, p_data->cancel_open.server_if);
        break;

    case BTA_GATTS_CLOSE_EVT:
        LOG_INF("[B]GattsCloseEvt[%u][0x%04x]",
                p_data->close.status, p_data->close.conn_id);
        break;

    case BTA_GATTS_MTU_EVT:
        LOG_INF("[B]GattsMtuEvt[0x%04x][%u][%u]",
                p_data->req_data.conn_id, p_data->req_data.trans_id,
                p_data->req_data.p_data ? p_data->req_data.p_data->mtu : 0);

        if (BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id) != gatts_if) {
            LOG_ERR("[B]GattsMtuUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id), gatts_if);
            break;
        }

        gatts_mtu_event_handler(&p_data->req_data);
        break;

    case BTA_GATTS_DELELTE_EVT:
        LOG_DBG("[B]GattsDeleteEvt[%u][%u][%u]",
                p_data->srvc_oper.status, p_data->srvc_oper.server_if,
                p_data->srvc_oper.service_id);
        break;

    case BTA_GATTS_START_EVT:
        LOG_DBG("[B]GattsStartEvt[%u][%u][%u]",
                p_data->srvc_oper.status, p_data->srvc_oper.server_if,
                p_data->srvc_oper.service_id);

        if (gatts_svc_cb && gatts_svc_cb->svc_start_cb) {
            gatts_svc_cb->svc_start_cb(p_data->srvc_oper.service_id, p_data->srvc_oper.status);
        }
        break;

    case BTA_GATTS_STOP_EVT:
        LOG_DBG("[B]GattsStopEvt[%u][%u][%u]",
                p_data->srvc_oper.status, p_data->srvc_oper.server_if,
                p_data->srvc_oper.service_id);
        break;

    case BTA_GATTS_CREATE_EVT:
        LOG_DBG("[B]GattsCreateEvt[%u][%u]",
                p_data->create.status, p_data->create.server_if);
        LOG_DBG("[B]GattsCreateSvc[%u][%u][%u]",
                p_data->create.service_id, p_data->create.svc_instance,
                p_data->create.is_primary);
        LOG_DBG("[B]GattsCreateUuid[%u][%02x][%02x]",
                p_data->create.uuid.len,
                p_data->create.uuid.uu.uuid128[0],
                p_data->create.uuid.uu.uuid128[1]);

        if (p_data->create.server_if != gatts_if) {
            LOG_ERR("[B]GattsCreateUnknownIf[%u][%u]", p_data->create.server_if, gatts_if);
            break;
        }

        if (gatts_svc_cb && gatts_svc_cb->svc_create_cb) {
            gatts_svc_cb->svc_create_cb(p_data->create.service_id, p_data->create.svc_instance,
                                        p_data->create.is_primary, p_data->create.status,
                                        &p_data->create.uuid);
        }
        break;

    case BTA_GATTS_ADD_INCL_SRVC_EVT:
        LOG_DBG("[B]GattsAddInclSvcEvt[%u][%u][%u][%u]",
                p_data->add_result.status, p_data->add_result.server_if,
                p_data->add_result.attr_id, p_data->add_result.service_id);

        if (p_data->add_result.server_if != gatts_if) {
            LOG_ERR("[B]GattsAddInclSvcUnknownIf[%u][%u]", p_data->add_result.server_if, gatts_if);
            break;
        }

        if (gatts_svc_cb && gatts_svc_cb->inc_svc_add_cb) {
            gatts_svc_cb->inc_svc_add_cb(p_data->add_result.service_id, p_data->add_result.attr_id,
                                         p_data->add_result.status);
        }
        break;

    case BTA_GATTS_ADD_CHAR_EVT:
        LOG_DBG("[B]GattsAddCharEvt[%u][%u][%u][%u]",
                p_data->add_result.status, p_data->add_result.server_if,
                p_data->add_result.attr_id, p_data->add_result.service_id);
        LOG_DBG("[B]GattsAddCharUuid[%u][0x%04x]",
                p_data->add_result.char_uuid.len, p_data->add_result.char_uuid.uu.uuid16);

        if (p_data->add_result.server_if != gatts_if) {
            LOG_ERR("[B]GattsAddCharUnknownIf[%u][%u]", p_data->add_result.server_if, gatts_if);
            break;
        }

        if (gatts_svc_cb && gatts_svc_cb->chrc_add_cb) {
            gatts_svc_cb->chrc_add_cb(p_data->add_result.service_id, p_data->add_result.attr_id,
                                      p_data->add_result.status, &p_data->add_result.char_uuid);
        }
        break;

    case BTA_GATTS_ADD_CHAR_DESCR_EVT:
        LOG_DBG("[B]GattsAddDescrEvt[%u][%u][%u][%u]",
                p_data->add_result.status, p_data->add_result.server_if,
                p_data->add_result.attr_id, p_data->add_result.service_id);
        LOG_DBG("[B]GattsAddDescrUuid[%u][0x%04x]",
                p_data->add_result.char_uuid.len, p_data->add_result.char_uuid.uu.uuid16);

        if (p_data->add_result.server_if != gatts_if) {
            LOG_ERR("[B]GattsAddDescrUnknownIf[%u][%u]", p_data->add_result.server_if, gatts_if);
            break;
        }

        if (gatts_svc_cb && gatts_svc_cb->chrc_add_cb) {
            gatts_svc_cb->chrc_add_cb(p_data->add_result.service_id, p_data->add_result.attr_id,
                                      p_data->add_result.status, &p_data->add_result.char_uuid);
        }
        break;

    case BTA_GATTS_READ_EVT:
        LOG_DBG("[B]GattsReadEvt[0x%04x][%u]",
                p_data->req_data.conn_id, p_data->req_data.trans_id);
        LOG_DBG("[B]GattsReadBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->req_data.remote_bda[0], p_data->req_data.remote_bda[1],
                p_data->req_data.remote_bda[2], p_data->req_data.remote_bda[3],
                p_data->req_data.remote_bda[4], p_data->req_data.remote_bda[5]);

        /* req_data.p_data is non-NULL here: BTA always passes a stack object. */
        LOG_DBG("[B]GattsReadReq[%u][%u][%u][%u]",
                p_data->req_data.p_data->read_req.handle,
                p_data->req_data.p_data->read_req.offset,
                p_data->req_data.p_data->read_req.is_long,
                p_data->req_data.p_data->read_req.need_rsp);

        if (BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id) != gatts_if) {
            LOG_ERR("[B]GattsReadUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id), gatts_if);
            break;
        }

        gatts_read_req_handler(&p_data->req_data);
        break;

    case BTA_GATTS_WRITE_EVT:
        LOG_DBG("[B]GattsWriteEvt[0x%04x][%u]",
                p_data->req_data.conn_id, p_data->req_data.trans_id);
        LOG_DBG("[B]GattsWriteBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->req_data.remote_bda[0], p_data->req_data.remote_bda[1],
                p_data->req_data.remote_bda[2], p_data->req_data.remote_bda[3],
                p_data->req_data.remote_bda[4], p_data->req_data.remote_bda[5]);
        if (p_data->req_data.p_data) {
            LOG_DBG("[B]GattsWriteReq[%u][%u][%u][%u]",
                    p_data->req_data.p_data->write_req.handle,
                    p_data->req_data.p_data->write_req.offset,
                    p_data->req_data.p_data->write_req.is_prep,
                    p_data->req_data.p_data->write_req.need_rsp);
        }

        if (BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id) != gatts_if) {
            LOG_ERR("[B]GattsWriteUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id), gatts_if);
            break;
        }

        gatts_write_req_handler(&p_data->req_data);
        break;

    case BTA_GATTS_EXEC_WRITE_EVT:
        LOG_DBG("[B]GattsExecWriteEvt[0x%04x][%u]",
                p_data->req_data.conn_id, p_data->req_data.trans_id);
        LOG_DBG("[B]GattsExecWriteBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->req_data.remote_bda[0], p_data->req_data.remote_bda[1],
                p_data->req_data.remote_bda[2], p_data->req_data.remote_bda[3],
                p_data->req_data.remote_bda[4], p_data->req_data.remote_bda[5]);
        if (p_data->req_data.p_data) {
            LOG_DBG("[B]GattsExecFlag[%u]", p_data->req_data.p_data->exec_write);
        }

        if (BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id) != gatts_if) {
            LOG_ERR("[B]GattsExecUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->req_data.conn_id), gatts_if);
            break;
        }

        gatts_exec_write_req_handler(&p_data->req_data);
        break;

    case BTA_GATTS_CONF_EVT:
        LOG_DBG("[B]GattsConfEvt[0x%04x][%u][%u][%u]",
                p_data->req_data.conn_id, p_data->req_data.status,
                p_data->req_data.handle, p_data->req_data.data_len);

        gatts_notify_tx_event_handler(&p_data->req_data);
        break;

    case BTA_GATTS_SET_ATTR_VAL_EVT:
        LOG_DBG("[B]GattsSetAttrValEvt[%u][%u][%u][%u]",
                p_data->attr_val.status, p_data->attr_val.server_if,
                p_data->attr_val.service_id, p_data->attr_val.attr_id);
        break;

    case BTA_GATTS_CONGEST_EVT:
        LOG_DBG("[B]GattsCongestEvt[0x%04x][%u]",
                p_data->congest.conn_id, p_data->congest.congested);
        break;

    case BTA_GATTS_SEND_SERVICE_CHANGE_EVT:
        LOG_DBG("[B]GattsSvcChgEvt[%u][%u]",
                p_data->service_change.status, p_data->service_change.server_if);
        break;

    default:
        break;
    }
}

static void gattc_app_cb(tBTA_GATTC_EVT event, tBTA_GATTC *p_data)
{
    /* See gatts_app_cb. */
    if (gatt_shutting_down) {
        LOG_INF("[B]GattcDropEvt[%u]", event);
        return;
    }

    switch (event) {
    case BTA_GATTC_REG_EVT:
        LOG_DBG("[B]GattcRegEvt[%u][%u]",
                p_data->reg_oper.status, p_data->reg_oper.client_if);
        LOG_DBG("[B]GattcRegUuid[%u][%02x][%02x]",
                p_data->reg_oper.app_uuid.len,
                p_data->reg_oper.app_uuid.uu.uuid128[0],
                p_data->reg_oper.app_uuid.uu.uuid128[1]);

        if (p_data->reg_oper.status == BTA_GATT_OK &&
                memcmp(&p_data->reg_oper.app_uuid, &gattc_app_uuid, sizeof(tBT_UUID)) == 0) {
            gattc_if = p_data->reg_oper.client_if;
        }

        gattc_sem.result = p_data->reg_oper.status;
        k_sem_give(&gattc_sem);
        break;

    case BTA_GATTC_DEREG_EVT:
        LOG_DBG("[B]GattcDeregEvt[%u]", p_data->reg_oper.client_if);
        break;

    case BTA_GATTC_CONNECT_EVT:
        LOG_INF("[B]GattcConnEvt[%u][0x%04x][0x%03x]",
                p_data->connect.client_if, p_data->connect.conn_id, p_data->connect.conn_handle);
        LOG_DBG("[B]GattcConnBda[%u][%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->connect.ble_addr_type,
                p_data->connect.remote_bda[0], p_data->connect.remote_bda[1],
                p_data->connect.remote_bda[2], p_data->connect.remote_bda[3],
                p_data->connect.remote_bda[4], p_data->connect.remote_bda[5]);
        LOG_DBG("[B]GattcConnParams[%u][%u][%u][%u]",
                p_data->connect.link_role, p_data->connect.conn_params.interval,
                p_data->connect.conn_params.latency, p_data->connect.conn_params.timeout);

        if (p_data->connect.client_if != gattc_if) {
            LOG_ERR("[B]GattcConnUnknownIf[%u][%u]", p_data->connect.client_if, gattc_if);
            break;
        }

        gattc_connect_event_handler(&p_data->connect);
        break;

    case BTA_GATTC_DISCONNECT_EVT:
        LOG_INF("[B]GattcDisconnEvt[%u][0x%04x][%u]",
                p_data->disconnect.client_if, p_data->disconnect.conn_id, p_data->disconnect.reason);
        LOG_DBG("[B]GattcDisconnBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->disconnect.remote_bda[0], p_data->disconnect.remote_bda[1],
                p_data->disconnect.remote_bda[2], p_data->disconnect.remote_bda[3],
                p_data->disconnect.remote_bda[4], p_data->disconnect.remote_bda[5]);

        if (p_data->disconnect.client_if != gattc_if) {
            LOG_ERR("[B]GattcDisconnUnknownIf[%u][%u]", p_data->disconnect.client_if, gattc_if);
            break;
        }

        gattc_disconnect_event_handler(&p_data->disconnect);
        break;

    case BTA_GATTC_OPEN_EVT:
        LOG_INF("[B]GattcOpenEvt[%u][%u][0x%04x][%u]",
                p_data->open.status, p_data->open.client_if,
                p_data->open.conn_id, p_data->open.mtu);
        LOG_DBG("[B]GattcOpenBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->open.remote_bda[0], p_data->open.remote_bda[1],
                p_data->open.remote_bda[2], p_data->open.remote_bda[3],
                p_data->open.remote_bda[4], p_data->open.remote_bda[5]);

        if (p_data->open.client_if != gattc_if) {
            LOG_ERR("[B]GattcOpenUnknownIf[%u][%u]", p_data->open.client_if, gattc_if);
            break;
        }

        gattc_open_event_handler(&p_data->open);

        gattc_open_cached_disc_cmpl(&p_data->open);
        break;

    case BTA_GATTC_CLOSE_EVT:
        LOG_INF("[B]GattcCloseEvt[%u][%u][0x%04x][%u]",
                p_data->close.status, p_data->close.client_if,
                p_data->close.conn_id, p_data->close.reason);
        LOG_DBG("[B]GattcCloseBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->close.remote_bda[0], p_data->close.remote_bda[1],
                p_data->close.remote_bda[2], p_data->close.remote_bda[3],
                p_data->close.remote_bda[4], p_data->close.remote_bda[5]);

        bta_gattc_clcb_dealloc_by_conn_id(p_data->close.conn_id);
        break;

    case BTA_GATTC_CFG_MTU_EVT:
        LOG_INF("[B]GattcCfgMtuEvt[%u][0x%04x][%u]",
                p_data->cfg_mtu.status, p_data->cfg_mtu.conn_id, p_data->cfg_mtu.mtu);

        if (BTC_GATT_GET_GATT_IF(p_data->cfg_mtu.conn_id) != gattc_if) {
            LOG_ERR("[B]GattcMtuUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->cfg_mtu.conn_id), gattc_if);
            break;
        }

        if (p_data->cfg_mtu.status != BTA_GATT_OK) {
            LOG_WRN("[B]GattcMtuExchFail[%u]", p_data->cfg_mtu.status);
            /* Spec: when MTU exchange fails the link keeps the default
             * MTU. Override here so handle_gattc_mtu_event records 23 in
             * gatt_conn->mtu instead of leaving it at 0, which would
             * make get_mtu() fall back to the local-configured max. */
            p_data->cfg_mtu.mtu = GATT_DEF_BLE_MTU_SIZE;
        }

        gattc_mtu_event_handler(&p_data->cfg_mtu);
        break;

    case BTA_GATTC_DIS_SRVC_CMPL_EVT:
        LOG_INF("[B]GattcDiscSvcCmplEvt[%u][0x%04x]",
                p_data->dis_cmpl.status, p_data->dis_cmpl.conn_id);

        if (BTC_GATT_GET_GATT_IF(p_data->dis_cmpl.conn_id) != gattc_if) {
            LOG_ERR("[B]GattcDiscSvcCmplUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->dis_cmpl.conn_id), gattc_if);
            break;
        }

        gattc_disc_cmpl_event_handler(&p_data->dis_cmpl);
        break;

    case BTA_GATTC_SEARCH_RES_EVT:
        LOG_INF("[B]GattcSearchResEvt[0x%04x]", p_data->srvc_res.conn_id);
        LOG_DBG("[B]GattcSvcResHdls[%u][%u][%u]",
                p_data->srvc_res.start_handle, p_data->srvc_res.end_handle,
                p_data->srvc_res.is_primary);
        LOG_DBG("[B]GattcSvcResUuid[%u][0x%04x][%u]",
                p_data->srvc_res.service_uuid.uuid.len,
                p_data->srvc_res.service_uuid.uuid.uu.uuid16,
                p_data->srvc_res.service_uuid.inst_id);

        if (BTC_GATT_GET_GATT_IF(p_data->srvc_res.conn_id) != gattc_if) {
            LOG_ERR("[B]GattcSearchResUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->srvc_res.conn_id), gattc_if);
            break;
        }
        break;

    case BTA_GATTC_SEARCH_CMPL_EVT:
        LOG_INF("[B]GattcSearchCmplEvt[%u][0x%04x][%s]",
                p_data->search_cmpl.status, p_data->search_cmpl.conn_id,
                (p_data->search_cmpl.searched_service_source ==
                 BTA_GATTC_SERVICE_INFO_FROM_REMOTE_DEVICE) ? "Remote" : "NVS");

        if (BTC_GATT_GET_GATT_IF(p_data->search_cmpl.conn_id) != gattc_if) {
            LOG_ERR("[B]GattcSearchCmplUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->search_cmpl.conn_id), gattc_if);
            break;
        }
        break;

    case BTA_GATTC_READ_CHAR_EVT:
        LOG_INF("[B]GattcReadCharEvt[%u][0x%04x][%u]",
                p_data->read.status, p_data->read.conn_id, p_data->read.handle);

        if (BTC_GATT_GET_GATT_IF(p_data->read.conn_id) != gattc_if) {
            LOG_ERR("[B]GattcReadCharUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->read.conn_id), gattc_if);
            break;
        }

        gattc_read_chrc_event_handler(&p_data->read);
        break;

    case BTA_GATTC_READ_DESCR_EVT:
        LOG_DBG("[B]GattcReadDescrEvt[%u][0x%04x][%u]",
                p_data->read.status, p_data->read.conn_id, p_data->read.handle);
        break;

    case BTA_GATTC_READ_MULTIPLE_EVT:
        LOG_DBG("[B]GattcReadMultiEvt[%u][0x%04x][%u]",
                p_data->read.status, p_data->read.conn_id, p_data->read.handle);
        break;

    case BTA_GATTC_READ_MULTI_VAR_EVT:
        LOG_DBG("[B]GattcReadMultiVarEvt[%u][0x%04x][%u]",
                p_data->read.status, p_data->read.conn_id, p_data->read.handle);
        break;

    case BTA_GATTC_WRITE_CHAR_EVT:
        LOG_INF("[B]GattcWriteCharEvt[%u][0x%04x][%u][%u]",
                p_data->write.status, p_data->write.conn_id,
                p_data->write.handle, p_data->write.offset);

        if (BTC_GATT_GET_GATT_IF(p_data->write.conn_id) != gattc_if) {
            LOG_ERR("[B]GattcWriteCharUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->write.conn_id), gattc_if);
            break;
        }

        gattc_write_chrc_event_handler(&p_data->write);
        break;

    case BTA_GATTC_WRITE_DESCR_EVT:
        LOG_DBG("[B]GattcWriteDescrEvt[%u][0x%04x][%u]",
                p_data->write.status, p_data->write.conn_id, p_data->write.handle);
        break;

    case BTA_GATTC_PREP_WRITE_EVT:
        LOG_DBG("[B]GattcPrepWriteEvt[%u][0x%04x][%u][%u]",
                p_data->write.status, p_data->write.conn_id,
                p_data->write.handle, p_data->write.offset);
        break;

    case BTA_GATTC_EXEC_EVT:
        LOG_DBG("[B]GattcExecEvt[%u][0x%04x]",
                p_data->exec_cmpl.status, p_data->exec_cmpl.conn_id);
        break;

    case BTA_GATTC_NOTIF_EVT:
        LOG_INF("[B]GattcNotifEvt[0x%04x][%u][%u]",
                p_data->notify.conn_id, p_data->notify.handle, p_data->notify.is_notify);
        LOG_DBG("[B]GattcNotifBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->notify.bda[0], p_data->notify.bda[1],
                p_data->notify.bda[2], p_data->notify.bda[3],
                p_data->notify.bda[4], p_data->notify.bda[5]);

        if (BTC_GATT_GET_GATT_IF(p_data->notify.conn_id) != gattc_if) {
            LOG_ERR("[B]GattcNotifUnknownIf[%u][%u]",
                    BTC_GATT_GET_GATT_IF(p_data->notify.conn_id), gattc_if);
            break;
        }

        gattc_notify_rx_event_handler(&p_data->notify);
        break;

    case BTA_GATTC_SRVC_CHG_EVT:
        LOG_INF("[B]GattcSvcChgEvt[0x%04x]", p_data->srvc_chg.conn_id);
        LOG_DBG("[B]GattcSvcChgBda[%02x:%02x:%02x:%02x:%02x:%02x]",
                p_data->srvc_chg.remote_bda[0], p_data->srvc_chg.remote_bda[1],
                p_data->srvc_chg.remote_bda[2], p_data->srvc_chg.remote_bda[3],
                p_data->srvc_chg.remote_bda[4], p_data->srvc_chg.remote_bda[5]);
        break;

    case BTA_GATTC_CONGEST_EVT:
        LOG_DBG("[B]GattcCongestEvt[0x%04x][%u]",
                p_data->congest.conn_id, p_data->congest.congested);
        break;

    case BTA_GATTC_QUEUE_FULL_EVT:
        /* BTA p_cmd_list hit GATTC_COMMAND_QUEUE_SIZE_MAX (30) (read, write,
         * write-without-rsp markers, CCC writes and MTU exchange share it).
         * BTA emits this event without the rejected op's identity and sends no
         * completion for it; gattc_list_match_and_pop() cleans up orphaned
         * nodes ahead of the next matching completion. Flag loudly here. */
        LOG_ERR("[B]GattcQueueFullEvt[%u][0x%04x][%u]",
                p_data->queue_full.status, p_data->queue_full.conn_id,
                p_data->queue_full.is_full);
        break;

    case BTA_GATTC_ASSOC_EVT:
        LOG_DBG("[B]GattcAssocEvt[%u][%u]",
                p_data->set_assoc.status, p_data->set_assoc.client_if);
        break;

    case BTA_GATTC_GET_ADDR_LIST_EVT:
        LOG_DBG("[B]GattcGetAddrListEvt[%u][%u][%u]",
                p_data->get_addr_list.status, p_data->get_addr_list.client_if,
                p_data->get_addr_list.num_addr);
        break;

    default:
        break;
    }
}

/* Bluedroid has no GAP-level ACL event; we synthesize one from BTA's GATTS/
 * GATTC connect/disconnect callbacks. It is handled in place, right after the
 * GATT event that produced it (see acl_events_handle()), not posted to the back
 * of the queue: the ACL table then follows the BTU order of the GATT events, and
 * a security change BTC posts after a link came up finds that link. */
static void acl_event_add(const struct bt_le_gap_app_param *param)
{
    BT_LE_ASSERT(acl_event_count < ARRAY_SIZE(acl_events));
    acl_events[acl_event_count++] = *param;
}

/* Run the ACL events of this dispatch, in order, through the common GAP handlers.
 * Called without host_lock: the handlers take it and call the app outside it. */
static void acl_events_handle(void)
{
    for (size_t i = 0; i < acl_event_count; i++) {
        bt_le_gap_handle_acl_event(&acl_events[i]);
    }

    acl_event_count = 0;
}

static void acl_connect_event_add(struct gatt_conn *gatt_conn)
{
    struct bt_le_gap_app_param param = {
        .type = BT_LE_GAP_APP_PARAM_ACL_CONNECT,
    };

    param.acl_connect.status = gatt_conn->status;

    /* Populate identity unconditionally: connect_event_handler fills these
     * fields before OPEN_EVT arrives, so a failure that got that far still
     * carries valid conn_handle / role / dst to the application. One that
     * did not is reported by acl_connect_fail_event_add() instead. */
    param.acl_connect.conn_handle = gatt_conn->conn_handle;
    param.acl_connect.role = gatt_conn->role;
    param.acl_connect.dst.type = gatt_conn->peer.type;
    memcpy(param.acl_connect.dst.val, gatt_conn->peer.val, BT_ADDR_SIZE);

    acl_event_add(&param);
}

/* A connect that never reached the link layer gets no CONNECT_EVT, so nothing
 * would tell the application its request died. Identity stays zero, matching
 * NimBLE, which fills the descriptor only on status 0. */
static void acl_connect_fail_event_add(uint8_t status)
{
    struct bt_le_gap_app_param param = {
        .type = BT_LE_GAP_APP_PARAM_ACL_CONNECT,
    };

    param.acl_connect.status = status;

    acl_event_add(&param);
}

static void acl_disconnect_event_add(uint16_t conn_handle, uint8_t reason)
{
    struct bt_le_gap_app_param param = {
        .type = BT_LE_GAP_APP_PARAM_ACL_DISCONNECT,
    };

    param.acl_disconnect.conn_handle = conn_handle;
    param.acl_disconnect.reason = reason;

    acl_event_add(&param);
}

/* Fire func(err) for every pending GATTS indication and free the nodes, so lib
 * state machines waiting on a confirm unblock. conn may be NULL (already gone)
 * — func(NULL, ...) still releases the waiter. */
static void gatts_list_fire_and_drain(struct gatt_conn *gatt_conn,
                                      struct bt_conn *conn, uint8_t err)
{
    struct gatts_list_node *n;
    sys_snode_t *snode;

    while ((snode = sys_slist_get(&gatt_conn->gatts_list)) != NULL) {
        n = CONTAINER_OF(snode, struct gatts_list_node, node);
        if (n->params_copy.func) {
            n->params_copy.func(conn, &n->params_copy, err);
        }
        gatts_list_node_free(n);
    }
}

static void handle_gattc_connect_event(struct bt_le_gattc_connect_event *event)
{
    struct gatt_conn *gatt_conn;

    /* GATTS_CONNECT (the SLAVE path) owns peripheral-side gatt_conn; if BTA
     * ever dispatched a SLAVE-role event here we'd double-allocate. */
    if (event->role != BTM_ROLE_MASTER) {
        return;
    }

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_addr(event->peer.type, event->peer.val, false);
    if (gatt_conn) {
        if (gatt_conn->conn_handle == event->conn_handle) {
            LOG_ERR("[B]DevAlreadyExists");
            return;
        }

        /* Same peer, different handle: prior disconnect was missed/delayed.
         * Drop the stale slot so reconnect can proceed. */
        LOG_WRN("[B]StaleGattcConn[%u][%u]", gatt_conn->conn_handle, event->conn_handle);

        acl_disconnect_event_add(gatt_conn->conn_handle, HCI_ERR_UNSPECIFIED);

        /* Stale slot never gets a disconnect event: fire pending indication
         * funcs so lib state machines unblock before the drain in reset. */
        gatts_list_fire_and_drain(gatt_conn, NULL, BT_ATT_ERR_UNLIKELY);

        reset_gatt_conn(gatt_conn);
    }

    /* App initiated via esp_ble_gattc_aux_open(engine_gattc_if, ...). BTA
     * dispatches CONNECT here first, OPEN follows. We allocate the slot now
     * so the OPEN handler finds it and reports ACL_CONNECT. */
    gatt_conn = bt_le_bluedroid_find_free_gatt_conn();
    if (gatt_conn == NULL) {
        LOG_ERR("[B]NoFreeConnInfo");
        return;
    }

    gatt_conn->used = 1;
    gatt_conn->conn_create = 0;
    gatt_conn->status = 0x00;
    gatt_conn->gatt_if = gattc_if;
    gatt_conn->conn_handle = event->conn_handle;
    gatt_conn->conn_id = event->conn_id;
    gatt_conn->role = event->role;
    gatt_conn->peer.type = event->peer.type;
    memcpy(gatt_conn->peer.val, event->peer.val, BT_ADDR_SIZE);
}

static void handle_gattc_disconnect_event(struct bt_le_gattc_disconnect_event *event)
{
    struct gatt_conn *gatt_conn;
    struct bt_conn *conn;

    gatt_conn = find_gatt_conn_with_conn_id(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_DBG("[B]GattcDisconnUnknownDev");
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    if (gatt_conn->role == BTM_ROLE_MASTER) {
        conn = bt_le_acl_conn_find(event->conn_handle);

        /* CENTRAL may also run a GATT server (e.g. CAP Initiator with PACS):
         * fire func(err) for pending indications so lib state machines don't
         * stall. conn may be gone — func(NULL, ...) still unblocks waiters. */
        gatts_list_fire_and_drain(gatt_conn, conn, BT_ATT_ERR_UNLIKELY);

        acl_disconnect_event_add(gatt_conn->conn_handle, event->reason);

        reset_gatt_conn(gatt_conn);
    }
}

static void handle_gattc_open_event(struct bt_le_gattc_open_event *event)
{
    struct gatt_conn *gatt_conn;
    uint16_t conn_id;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        /* A non-zero status here is the application's own connect request failing
         * before any link existed; a success without a slot is a real
         * inconsistency and stays an error. */
        if (event->status) {
            LOG_WRN("[B]GattcOpenFailed[%u][0x%04x]", event->status, event->conn_id);
            acl_connect_fail_event_add(event->status);
        } else {
            LOG_ERR("[B]GattcOpenUnknownDev[0x%04x]", event->conn_id);
        }

        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    gatt_conn->status = event->status;

    if (gatt_conn->role == BTM_ROLE_MASTER) {
        acl_connect_event_add(gatt_conn);

        if (gatt_conn->status) {
            reset_gatt_conn(gatt_conn);
            return;
        }
    } else {
        if (gatt_conn->gattc_open && gatt_conn->status != BTA_GATT_OK) {
            bt_le_gattc_app_open_event(event, gattc_if);
            return;
        }
    }

    /* At this moment, the peer device may has not initiated MTU exchange */
    if (gatt_conn->mtu == 0) {
        conn_id = to_gattc_conn_id(gatt_conn->conn_id);

        BTA_GATTC_ConfigureMTU(conn_id);

        /* Mark MTU exchange in progress. The MTU change event will be
         * posted later when BTA_GATTC_CFG_MTU_EVT arrives (the open event
         * below still goes out unconditionally). */
        gatt_conn->cfg_mtu = 1;
    }

    bt_le_gattc_app_open_event(event, gattc_if);
}

static void handle_gattc_mtu_event(struct bt_le_gattc_mtu_event *event)
{
    struct gatt_conn *gatt_conn;
    uint16_t prev_mtu;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]GattcMtuUnknownConn[0x%04x]", event->conn_id);
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    /* The device may works as GATT client or server or both, which is not
     * related to the Link Layer role, hence we don't check the Link layer
     * role here and only check if the MTU has already been exchanged here.
     */
    prev_mtu = gatt_conn->mtu;

    if (gatt_conn->mtu != 0) {
        LOG_INF("[B]GattcMtuExchanged[%u][%u][%u]",
                gatt_conn->conn_handle, gatt_conn->mtu, event->mtu);

        gatt_conn->mtu = MIN(event->mtu, gatt_conn->mtu);
    } else {
        gatt_conn->mtu = event->mtu;
    }

    if (gatt_conn->cfg_mtu && gatt_conn->mtu_posted == 0) {
        /* Report the clamped value so the app stays consistent with
         * gatt_conn state (mirrors NimBLE's BLE_GAP_EVENT_MTU). */
        bt_le_gatt_app_mtu_change_event(event->conn_handle, gatt_conn->mtu);

        gatt_conn->mtu_posted = 1;
    } else if (gatt_conn->mtu_posted && gatt_conn->mtu < prev_mtu) {
        /* Dual-role: peer/side may clamp after the first post; app must
         * learn the smaller value or it will oversize ATT PDUs. */
        LOG_INF("[B]GattcMtuClamped[%u][%u][%u]",
                event->conn_handle, prev_mtu, gatt_conn->mtu);
        bt_le_gatt_app_mtu_change_event(event->conn_handle, gatt_conn->mtu);
    }
}

static void handle_gattc_disc_cmpl_event(struct bt_le_gattc_disc_cmpl_event *event)
{
    struct gatt_conn *gatt_conn;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]GattcDiscSvcUnknownConn[0x%04x]", event->conn_id);
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    bt_le_gattc_app_disc_cmpl_event(event);
}

/* Map a BTA/Bluedroid GATT status to a standard ATT error. Bluedroid reuses the
 * 0x80-0x92 range for internal failures (e.g. 0x85 on link loss) overlapping ATT
 * app errors, so only codes the profiles receive OTA pass; the rest -> "unlikely". */
static uint8_t bluedroid_gattc_att_err(uint8_t status)
{
    /* Success (0) and ATT spec error codes (0x01-0x1F) match the wire 1:1. */
    if (status <= 0x1F) {
        return status;
    }

    /* ATT application error codes the profiles receive as a client. 0x85+ here is
     * Bluedroid-internal (GATT_ERROR etc.), not an over-the-air error. */
    if (status >= 0x80 && status <= 0x84) {
        return status;
    }

    /* Common Profile and Service error codes (0xFC-0xFF). */
    if (status >= 0xFC) {
        return status;
    }

    return BT_ATT_ERR_UNLIKELY;
}

static bool gattc_list_node_matches(const struct gattc_list_node *cand,
                                    uint8_t want_type,
                                    uint16_t attr_handle,
                                    uint8_t status)
{
    if (want_type == GATTC_OP_READ) {
        if (cand->type != GATTC_OP_READ) {
            return false;
        }

        if (cand->read.params_copy.handle_count == 1) {
            return cand->read.params_copy.single.handle == attr_handle;
        }

        /* Read-by-UUID: on error BTA reports attr_handle == 0
         * (bta_gattc_act.c:1420), which matches the oldest queued by-UUID read;
         * on success require the returned handle to lie in [start, end]. */
        if (status != 0) {
            return attr_handle == 0;
        }

        return attr_handle >= cand->read.params_copy.by_uuid.start_handle &&
               attr_handle <= cand->read.params_copy.by_uuid.end_handle;
    }

    if (cand->type == GATTC_OP_WRITE) {
        return cand->write_params->handle == attr_handle;
    }

    return false;
}

/* Locate the queued GATTC op matching a BTA read or write completion.
 *
 * BTA rejects commands without a completion event on queue-full (30 items,
 * BTA_GATTC_QUEUE_FULL_EVT carries no op identity) or osi_malloc failure,
 * leaving orphaned nodes ahead of later live ops. Only when a matching node
 * exists in the list do we pop and fail older unmatched nodes ahead of it with
 * BT_ATT_ERR_UNLIKELY. If nothing matches, the list is left untouched so a
 * spurious event cannot wipe live ops.
 *
 * Residual: an orphan and a live op of the same kind on the same handle cannot
 * be distinguished without a per-op token carried through BTA; the live
 * completion is delivered to the older (orphaned) caller. An orphaned by-handle
 * read whose handle matches a by-UUID read's returned handle can also claim
 * that result. */
static struct gattc_list_node *gattc_list_match_and_pop(struct bt_conn *conn,
                                                        struct gatt_conn *gatt_conn,
                                                        uint8_t want_type,
                                                        uint16_t attr_handle,
                                                        uint8_t status)
{
    struct gattc_list_node *target = NULL;
    sys_snode_t *scan = sys_slist_peek_head(&gatt_conn->gattc_list);

    while (scan != NULL) {
        struct gattc_list_node *cand =
            CONTAINER_OF(scan, struct gattc_list_node, node);

        if (gattc_list_node_matches(cand, want_type, attr_handle, status)) {
            target = cand;
            break;
        }

        scan = sys_slist_peek_next(scan);
    }

    if (target == NULL) {
        return NULL;
    }

    while (1) {
        sys_snode_t *snode = sys_slist_get(&gatt_conn->gattc_list);
        struct gattc_list_node *op;

        if (snode == NULL) {
            return NULL;
        }

        op = CONTAINER_OF(snode, struct gattc_list_node, node);
        if (op == target) {
            return op;
        }

        LOG_WRN("[B]GattcOpOrphanDrop[%u][%u]", conn->handle, op->type);
        if (op->type == GATTC_OP_READ) {
            struct bt_gatt_read_params *rp = op->read.params;
            bt_gatt_read_func_t rfunc = op->read.params_copy.func;

            free(op);
            if (rfunc != NULL) {
                rfunc(conn, BT_ATT_ERR_UNLIKELY, rp, NULL, 0);
            }
        } else {
            /* GATTC_OP_WRITE */
            struct bt_gatt_write_params *wp = op->write_params;

            free(op);
            if (wp != NULL && wp->func != NULL) {
                wp->func(conn, BT_ATT_ERR_UNLIKELY, wp);
            }
        }
    }
}

static void handle_gattc_read_chrc_event(struct bt_le_gattc_read_chrc_event *event)
{
    struct bt_gatt_read_params read_copy;
    struct bt_gatt_read_params *params;
    struct gatt_conn *gatt_conn;
    struct gattc_list_node *op;
    struct bt_conn *conn;
    const uint8_t *val;
    uint16_t vlen;
    uint8_t ret;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]GattcRdCharUnknownConn[0x%04x]", event->conn_id);
        goto end;
    }

    event->conn_handle = gatt_conn->conn_handle;

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_WRN("[B]GattcRdCharNotConn");
        goto end;
    }

    op = gattc_list_match_and_pop(conn, gatt_conn, GATTC_OP_READ,
                                  event->attr_handle, event->status);
    if (op == NULL) {
        sys_snode_t *head = sys_slist_peek_head(&gatt_conn->gattc_list);

        LOG_WRN("[B]GattcRdCharNoMatch[%u][%u][%02x]",
                event->conn_handle, event->attr_handle, event->status);

        /* A by-UUID read answered with a handle outside its range (the peer
         * breaks ATT Read By Type): BTA has completed the head command, so fail
         * a head by-UUID read instead of leaving its caller waiting.
         * Residual: if an orphan op sits at the head ahead of a by-UUID read,
         * that by-UUID read still waits (accepted conservative behaviour). */
        op = head ? CONTAINER_OF(head, struct gattc_list_node, node) : NULL;
        if (op == NULL || op->type != GATTC_OP_READ ||
                op->read.params_copy.handle_count != 0 || event->status != 0) {
            goto end;
        }

        (void)sys_slist_get(&gatt_conn->gattc_list);
        params = op->read.params;
        read_copy = op->read.params_copy;
        free(op);

        if (read_copy.func) {
            read_copy.func(conn, BT_ATT_ERR_UNLIKELY, params, NULL, 0);
        }
        goto end;
    }

    params = op->read.params;
    read_copy = op->read.params_copy;
    free(op);

    if (read_copy.func == NULL) {
        LOG_ERR("[B]GattcRdCharNoFunc");
        goto end;
    }

    val = READ_VALUE(event);
    vlen = event->len;

    /* By-UUID read: report the matched handle in params->by_uuid.start_handle (like
     * Zephyr); callers (has_client active-index read) use it as the value handle. */
    if (read_copy.handle_count == 0 && event->status == 0) {
        params->by_uuid.start_handle = event->attr_handle;
    }

    ret = read_copy.func(conn, bluedroid_gattc_att_err(event->status), params, val, vlen);

    if (ret == BT_GATT_ITER_CONTINUE && event->status == 0) {
        read_copy.func(conn, 0, params, NULL, 0);
    }

end:
    if (event->value) {
        free(event->value);
    }
}

static void handle_gattc_write_chrc_event(struct bt_le_gattc_write_chrc_event *event)
{
    struct bt_gatt_write_params *params;
    struct gatt_conn *gatt_conn;
    struct gattc_list_node *op;
    struct bt_conn *conn;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]GattcWrCharUnknownConn[0x%04x]", event->conn_id);
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_WRN("[B]GattcWrCharNotConn");
        return;
    }

    op = gattc_list_match_and_pop(conn, gatt_conn, GATTC_OP_WRITE,
                                  event->attr_handle, event->status);
    if (op == NULL) {
        LOG_WRN("[B]GattcWrCharNoMatch[%u][%u][%02x]",
                event->conn_handle, event->attr_handle, event->status);
        return;
    }

    params = op->write_params;
    free(op);

    BT_LE_ASSERT(params && params->func);

    params->func(conn, bluedroid_gattc_att_err(event->status), params);
}

static void handle_gattc_notify_event(struct bt_le_gattc_notify_rx_event *event)
{
    struct bt_gatt_subscribe_params *params;
    struct bt_gatt_subscribe_params *tmp;
    struct gatt_conn *gatt_conn;
    struct gattc_sub *sub;
    struct bt_conn *conn;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]GattcNotifUnknownConn[0x%04x]", event->conn_id);
        goto end;
    }

    event->conn_handle = gatt_conn->conn_handle;

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_WRN("[B]GattcNotifNotConn");
        goto end;
    }

    sub = bt_gattc_sub_find(conn);
    if (sub == NULL) {
        LOG_WRN("[B]GattcNotifNoSub[%u]", event->conn_handle);
        goto end;
    }

    /* Caller bt_le_bluedroid_gatt_handle_event already holds host_lock
     * across the whole switch — sub->list iteration runs under that.
     * Zephyr bt_gatt_subscribe_params API permits the notify cb to
     * unsubscribe inline, which NULLs the current node's next pointer
     * and breaks the unsafe walker; use _SAFE to pre-cache next. */
    SYS_SLIST_FOR_EACH_CONTAINER_SAFE(&sub->list, params, tmp, node) {
        if (params->ccc_handle != BT_GATT_AUTO_DISCOVER_CCC_HANDLE &&
                params->value_handle == event->attr_handle) {
            if (params->notify) {
                /* Return value intentionally ignored. Zephyr unsubscribes on
                 * BT_GATT_ITER_STOP, but lib clients return STOP on a single
                 * malformed/short notify (e.g. unicast_client_cp_notify);
                 * tearing down a core subscription like the ASCS control point
                 * over one bad PDU would drop every later notification. Tolerate
                 * the bad PDU and keep the subscription. */
                params->notify(conn, params, NOTIFY_VALUE(event), event->len);
            }
        }
    }

end:
    if (event->value) {
        free(event->value);
    }
}

static void handle_gatts_connect_event(struct bt_le_gatts_connect_event *event)
{
    struct gatt_conn *gatt_conn;
    bt_addr_t peer_le;

    /* GATTS_CONNECT is broadcast to every registered GATTS app; central side
     * (MASTER role) also receives it. Central-side gatt_conn creation is
     * owned by handle_gattc_connect_event so we only handle SLAVE here. */
    if (event->role != BTM_ROLE_SLAVE) {
        return;
    }

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_addr(event->peer.type, event->peer.val, false);
    if (gatt_conn) {
        if (gatt_conn->conn_handle == event->conn_handle) {
            LOG_ERR("[B]DevAlreadyExists");
            return;
        }

        /* Same peer, different handle: prior disconnect was missed/delayed.
         * Drop the stale slot so reconnect can proceed. */
        LOG_WRN("[B]StaleGattsConn[%u][%u]", gatt_conn->conn_handle, event->conn_handle);

        acl_disconnect_event_add(gatt_conn->conn_handle, HCI_ERR_UNSPECIFIED);

        /* Stale slot never gets a disconnect event: fire pending indication
         * funcs so lib state machines unblock before the drain in reset. */
        gatts_list_fire_and_drain(gatt_conn, NULL, BT_ATT_ERR_UNLIKELY);

        reset_gatt_conn(gatt_conn);
    }

    gatt_conn = bt_le_bluedroid_find_free_gatt_conn();
    if (gatt_conn == NULL) {
        LOG_ERR("[B]NoFreeConnInfo");
        return;
    }

    gatt_conn->used = 1;
    gatt_conn->conn_create = 0;
    gatt_conn->status = 0x00;
    gatt_conn->gatt_if = gatts_if;
    gatt_conn->conn_handle = event->conn_handle;
    gatt_conn->conn_id = event->conn_id;
    gatt_conn->role = event->role;
    gatt_conn->peer.type = event->peer.type;
    memcpy(gatt_conn->peer.val, event->peer.val, BT_ADDR_SIZE);

    /* RPA peers cannot retain stable bond/CCC matching on reconnect. */
    bt_le_addr_copy(peer_le.val, event->peer.val);

    if (event->peer.type == BT_ADDR_LE_RANDOM && BT_ADDR_IS_RPA(&peer_le)) {
        LOG_WRN("[B]GattsConnRpaDst[%02x:%02x:%02x:%02x:%02x:%02x]",
                event->peer.val[0], event->peer.val[1], event->peer.val[2],
                event->peer.val[3], event->peer.val[4], event->peer.val[5]);
    }

    acl_connect_event_add(gatt_conn);
}

static void handle_gatts_disconnect_event(struct bt_le_gatts_disconnect_event *event)
{
    struct gatt_conn *gatt_conn;
    struct bt_conn *conn;

    gatt_conn = find_gatt_conn_with_conn_id(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_DBG("[B]GattsDisconnUnknownDev");
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    /* Mirror handle_gatts_connect_event: SLAVE-side teardown happens here;
     * MASTER teardown is in handle_gattc_disconnect_event. */
    if (gatt_conn->role != BTM_ROLE_SLAVE) {
        return;
    }

    conn = bt_le_acl_conn_find(event->conn_handle);

    /* conn may be gone — fire func(NULL, err) for pending indications so upper
     * layers don't stall waiting for a CONF_EVT BTA never delivers after the
     * link drops. */
    gatts_list_fire_and_drain(gatt_conn, conn, BT_ATT_ERR_UNLIKELY);

    acl_disconnect_event_add(gatt_conn->conn_handle, event->reason);

    reset_gatt_conn(gatt_conn);
}

static void handle_gatts_mtu_event(struct bt_le_gatts_mtu_event *event)
{
    struct gatt_conn *gatt_conn;
    uint16_t prev_mtu;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]GattsMtuUnknownConn[0x%04x]", event->conn_id);
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    /* The device may works as GATT client or server or both, which is not
     * related to the Link Layer role, hence we don't check the Link layer
     * role here and only check if the MTU has already been exchanged here.
     */
    prev_mtu = gatt_conn->mtu;

    if (gatt_conn->mtu != 0) {
        LOG_INF("[B]GattsMtuExchanged[%u][%u][%u]",
                gatt_conn->conn_handle, gatt_conn->mtu, event->mtu);

        gatt_conn->mtu = MIN(event->mtu, gatt_conn->mtu);
    } else {
        gatt_conn->mtu = event->mtu;
    }

    if (gatt_conn->mtu_posted == 0) {
        /* Report clamped value — see handle_gattc_mtu_event. */
        bt_le_gatt_app_mtu_change_event(event->conn_handle, gatt_conn->mtu);

        gatt_conn->mtu_posted = 1;
    } else if (gatt_conn->mtu < prev_mtu) {
        /* Dual-role clamp after first post — see handle_gattc_mtu_event. */
        LOG_INF("[B]GattsMtuClamped[%u][%u][%u]",
                event->conn_handle, prev_mtu, gatt_conn->mtu);
        bt_le_gatt_app_mtu_change_event(event->conn_handle, gatt_conn->mtu);
    }
}

static void handle_gatts_read_event(struct bt_le_gatts_read_event *event)
{
    struct gatt_conn *gatt_conn;
    struct bt_gatt_attr *attr;
    tBTA_GATT_STATUS status;
    struct bt_conn *conn;
    tBTA_GATTS_RSP *rsp;
    uint16_t conn_id;
    ssize_t ret;

    status = BTA_GATT_OK;
    rsp = NULL;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]GattsRdUnknownConn[0x%04x]", event->conn_id);
        BTA_GATTS_SendRsp(event->conn_id, event->trans_id, GATT_ERR_UNLIKELY, NULL);
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_WRN("[B]GattsRdEvtNotConn");
        BTA_GATTS_SendRsp(event->conn_id, event->trans_id, GATT_ERR_UNLIKELY, NULL);
        return;
    }

    if (event->sec_level > gatt_conn->sec_level) {
        gatt_conn->sec_level = event->sec_level;
    }

    attr = bt_gatts_find_attr_by_handle(event->attr_handle);
    if (attr == NULL) {
        LOG_ERR("[B]GattsRdAttrNotFound[%u]", event->attr_handle);
        status = GATT_INVALID_HANDLE;
        goto end;
    }

    /* The tBTA_GATTS_RSP structure is too large, hence use
     * dynamic memory here to avoid stack overflow.
     */
    rsp = bt_le_ext_calloc(1, sizeof(*(rsp)));
    BT_LE_ASSERT(rsp);

    rsp->attr_value.handle = event->attr_handle;

    if (attr->read) {
        /* Pass the request offset through so GATT Read Blob (long read) works: the read
         * cb returns value[offset..], BTA caps each response at ATT_MTU-1. Needed for
         * values larger than one PDU (e.g. a BASS Broadcast Receive State). */
        ret = attr->read(conn, attr, (void *)rsp, GATT_MAX_ATTR_LEN, event->offset);
        if (ret < 0) {
            LOG_WRN("[B]GattsRdEvtErr[%u][%d]", event->attr_handle, ret);

            status = BT_GATT_ERR(ret);
        }
    } else {
        status = GATT_READ_NOT_PERMIT;
    }

end:
    /* Respond on the conn_id the request arrived on (event->conn_id): for a central-side
     * server the slot's canonical conn_id is the GATTC one, which would be wrong here. */
    conn_id = event->conn_id;

    BTA_GATTS_SendRsp(conn_id, event->trans_id, status, rsp);

    if (rsp) {
        free(rsp);
    }
}

/* Buffer one ATT prepare-write chunk and echo it; the reassembled value is applied on
 * the execute event. Per-connection state (struct gatt_conn) so concurrent long writes
 * don't collide. Used for control-point PDUs > ATT_MTU-3 (e.g. BASS Add Source). */
static void handle_gatts_prepare_write(struct bt_le_gatts_write_event *event)
{
    struct gatt_conn *gatt_conn;
    tBTA_GATT_STATUS status = BTA_GATT_OK;
    uint16_t conn_id;
    tBTA_GATTS_RSP *rsp;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]GattsPrepNoConn[0x%04x]", event->conn_id);
        BTA_GATTS_SendRsp(event->conn_id, event->trans_id, GATT_ERR_UNLIKELY, NULL);
        return;
    }

    if (event->offset == 0) {
        /* A new long write always restarts at offset 0; this also discards any
         * sequence abandoned by a prior disconnect. */
        gatt_conn->prep_active = true;
        gatt_conn->prep_status = 0;
        gatt_conn->prep_attr_handle = event->attr_handle;
        gatt_conn->prep_len = 0;
    } else if (!gatt_conn->prep_active ||
               gatt_conn->prep_attr_handle != event->attr_handle ||
               gatt_conn->prep_len != event->offset) {
        LOG_WRN("[B]GattsPrepBadOft[%u][%u]", event->offset, gatt_conn->prep_len);
        status = GATT_INVALID_OFFSET;
        if (gatt_conn->prep_status == 0) {
            gatt_conn->prep_status = status;
        }
    }

    if (status == BTA_GATT_OK) {
        uint32_t total = (uint32_t)event->offset + event->len;

        if (total > GATTS_PREP_MAX_LEN) {
            LOG_WRN("[B]GattsPrepQFull[%u]", (unsigned)total);
            status = GATT_PREPARE_Q_FULL;
            if (gatt_conn->prep_status == 0) {
                gatt_conn->prep_status = status;
            }
        } else if (total == 0) {
            /* realloc(_,0) frees prep_buf and returns NULL → dangling ptr that
               execute/disconnect would double-free. Release it explicitly. */
            free(gatt_conn->prep_buf);
            gatt_conn->prep_buf = NULL;
            gatt_conn->prep_len = 0;
        } else {
            /* Grow the reassembly buffer to the write size on demand; realloc leaves
             * the old buffer intact on failure. */
            uint8_t *nb = realloc(gatt_conn->prep_buf, total);

            if (nb == NULL) {
                LOG_ERR("[B]GattsPrepNoMem[%u]", (unsigned)total);
                status = GATT_INSUF_RESOURCE;
                if (gatt_conn->prep_status == 0) {
                    gatt_conn->prep_status = status;
                }
            } else {
                gatt_conn->prep_buf = nb;
                if (event->len) {
                    memcpy(gatt_conn->prep_buf + event->offset, event->value, event->len);
                }
                gatt_conn->prep_len = (uint16_t)total;
            }
        }
    }

    conn_id = event->conn_id;

    if (status == BTA_GATT_OK) {
        /* The prepare-write response must echo handle/offset/value. */
        rsp = bt_le_ext_calloc(1, sizeof(*rsp));
        BT_LE_ASSERT(rsp);

        rsp->attr_value.handle = event->attr_handle;
        rsp->attr_value.offset = event->offset;
        rsp->attr_value.len = event->len;
        if (event->len) {
            memcpy(rsp->attr_value.value, event->value, event->len);
        }

        BTA_GATTS_SendRsp(conn_id, event->trans_id, status, rsp);
        free(rsp);
    } else {
        BTA_GATTS_SendRsp(conn_id, event->trans_id, status, NULL);
    }
}

static void handle_gatts_write_event(struct bt_le_gatts_write_event *event)
{
    struct bt_le_gatts_subscribe_event sub_event;
    struct gatt_conn *gatt_conn;
    struct bt_gatt_attr *attr;
    tBTA_GATT_STATUS status;
    struct bt_conn *conn;
    uint16_t conn_id;
    ssize_t ret;

    status = BTA_GATT_OK;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]GattsWrUnknownConn[0x%04x]", event->conn_id);
        if (event->need_rsp) {
            BTA_GATTS_SendRsp(event->conn_id, event->trans_id, GATT_ERR_UNLIKELY, NULL);
        }
        if (event->value) {
            free(event->value);
        }
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_WRN("[B]GattsWrEvtNotConn");
        if (event->need_rsp) {
            BTA_GATTS_SendRsp(event->conn_id, event->trans_id, GATT_ERR_UNLIKELY, NULL);
        }
        if (event->value) {
            free(event->value);
        }
        return;
    }

    if (event->sec_level > gatt_conn->sec_level) {
        gatt_conn->sec_level = event->sec_level;
    }

    /* Long write: queue the chunk and defer the attr->write to the execute event. */
    if (event->is_prep) {
        handle_gatts_prepare_write(event);
        if (event->value) {
            free(event->value);
        }
        return;
    }

    attr = bt_gatts_find_attr_by_handle(event->attr_handle);
    if (attr == NULL) {
        LOG_ERR("[B]GattsWrAttrNotFound[%u]", event->attr_handle);
        status = GATT_INVALID_HANDLE;
        goto end;
    }

    if (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CCC) == 0) {
        if (event->len != 2) {
            LOG_ERR("[B]GattsWrInvPdu[%u]", event->len);
            status = GATT_INVALID_PDU;
            goto end;
        }

        uint16_t value = sys_get_le16(event->value);

        /* The CCC cfg pool is BT_GATT_CCC_MAX deep; a full pool returns
         * nonzero here. Don't ACK OK in that case, else the client believes
         * notify is enabled while the server tracks nothing. */
        if (bt_gatts_sub_changed(conn->handle, event->attr_handle,
                                 value & 0x01, (value >> 1) & 0x01, 0x00) != 0) {
            LOG_ERR("[B]GattsSubChangedFail[%u]", event->attr_handle);
            status = GATT_INSUF_RESOURCE;
            goto end;
        }

        /* Mirror NimBLE adapter's subscribe path so the lib's subscribe cb
         * fires on Bluedroid too. attr_handle follows NimBLE convention
         * (chrc value handle = CCCD handle - 1). Bluedroid stack does not
         * track previous CCCD value, so prev_* are reported as 0.
         */
        sub_event.conn_handle   = conn->handle;
        sub_event.attr_handle   = event->attr_handle - 1;
        sub_event.prev_notify   = 0;
        sub_event.cur_notify    = value & 0x01;
        sub_event.prev_indicate = 0;
        sub_event.cur_indicate  = (value >> 1) & 0x01;
        sub_event.reason        = 0;
        bt_le_gatts_app_subscribe_event(&sub_event);

        goto end;
    }

    if (attr->write) {
        if (event->offset) {
            LOG_WRN("[B]GattsWrEvtNotSupp");

            status = GATT_REQ_NOT_SUPPORTED;
        } else {
            ret = attr->write(conn, attr, event->value, event->len, 0, 0);
            if (ret < 0) {
                LOG_WRN("[B]GattsWrEvtErr[%u][%d]", event->attr_handle, ret);

                status = BT_GATT_ERR(ret);
            }
        }
    } else {
        status = GATT_WRITE_NOT_PERMIT;
    }

end:
    if (event->need_rsp) {
        conn_id = event->conn_id;

        BTA_GATTS_SendRsp(conn_id, event->trans_id, status, NULL);
    }

    if (event->value) {
        free(event->value);
    }
}

static void handle_gatts_exec_write_event(struct bt_le_gatts_exec_write_event *event)
{
    tBTA_GATT_STATUS status = BTA_GATT_OK;
    struct gatt_conn *gatt_conn;
    struct bt_gatt_attr *attr;
    struct bt_conn *conn;
    uint16_t conn_id;
    ssize_t ret;

    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]GattsExecUnknownConn[0x%04x]", event->conn_id);
        BTA_GATTS_SendRsp(event->conn_id, event->trans_id, GATT_ERR_UNLIKELY, NULL);
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_WRN("[B]GattsExecNotConn");
        BTA_GATTS_SendRsp(event->conn_id, event->trans_id, GATT_ERR_UNLIKELY, NULL);
        return;
    }

    if (event->sec_level > gatt_conn->sec_level) {
        gatt_conn->sec_level = event->sec_level;
    }

    if (!gatt_conn->prep_active) {
        LOG_DBG("[B]GattsExecNoPrep");
    } else {
        if (!event->exec) {
            LOG_DBG("[B]GattsExecCancel");
        } else if (gatt_conn->prep_status != 0) {
            LOG_WRN("[B]GattsExecPrepErr[0x%02x]", gatt_conn->prep_status);
            status = gatt_conn->prep_status;
        } else {
            attr = bt_gatts_find_attr_by_handle(gatt_conn->prep_attr_handle);
            if (attr == NULL) {
                status = GATT_INVALID_HANDLE;
            } else if (attr->write == NULL) {
                status = GATT_WRITE_NOT_PERMIT;
            } else {
                ret = attr->write(conn, attr, gatt_conn->prep_buf, gatt_conn->prep_len, 0, 0);
                if (ret < 0) {
                    LOG_WRN("[B]GattsExecWrErr[%u][%d]", gatt_conn->prep_attr_handle, (int)ret);
                    status = BT_GATT_ERR(ret);
                }
            }
        }

        free(gatt_conn->prep_buf);
        gatt_conn->prep_buf = NULL;
        gatt_conn->prep_active = false;
        gatt_conn->prep_status = 0;
    }

    conn_id = event->conn_id;
    BTA_GATTS_SendRsp(conn_id, event->trans_id, status, NULL);
}

static void handle_gatts_notify_tx_event(struct bt_le_gatts_notify_tx_event *event)
{
    struct gatts_notify_node *notify;
    struct gatts_list_node *node;
    struct gatt_conn *gatt_conn;
    struct bt_conn *conn;
    sys_snode_t *snode;
    bool ind_match;

    /* Find conn once up front. If the acl_conn was already torn down (race
     * with a queued CLOSE_EVT behind this CONF_EVT), leave the head in the
     * list — disconnect drain will fire its func with BT_ATT_ERR_UNLIKELY. */
    gatt_conn = find_gatt_conn_by_conn_id_or_index(event->conn_id);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]NotifyTxUnknownConn[0x%04x]", event->conn_id);
        return;
    }

    event->conn_handle = gatt_conn->conn_handle;

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL) {
        LOG_WRN("[B]NotifyTxNoConn[%u]", event->conn_handle);
        return;
    }

    /* BTA fires CONF_EVT for both notify completions and indication acks,
     * with no type flag. Match by attr_handle — do NOT assume "any notify
     * marker means this CONF is a notify": a notify may be enqueued on the
     * ISO path while an earlier indication's peer ACK is already queued,
     * which would swallow the indication CONF and stall gatts_list. When
     * both heads share the same handle, prefer indication (peer ACK); the
     * notify CONF arrives shortly and claims the leftover marker. */
    snode = sys_slist_peek_head(&gatt_conn->gatts_list);
    ind_match = false;
    node = NULL;

    if (snode != NULL) {
        node = CONTAINER_OF(snode, struct gatts_list_node, node);
        ind_match = (node->value_handle == event->attr_handle);
    }

    if (!ind_match) {
        notify = gatts_notify_take_by_handle(gatt_conn, event->attr_handle);
        if (notify != NULL) {
            free(notify);
            return;
        }

        if (node == NULL) {
            LOG_WRN("[B]NotifyTxNoPending[%u][%u]",
                    event->conn_handle, event->attr_handle);
            return;
        }

        /* Indication head exists but handle disagrees, and no notify marker
         * matched either — list is out of sync. Drop the head with UNLIKELY
         * and fall through to dispatch the next queued indication (if the
         * lower layer is still busy, subsequent entries drain with BUSY
         * rather than stalling permanently). */
        LOG_ERR("[B]NotifyTxHdlMismatch[%u][%u]", event->attr_handle, node->value_handle);
    }

    /* Pop current head (matched ack or out-of-sync mismatch). */
    (void)sys_slist_get(&gatt_conn->gatts_list);

    /* Submit next pending BEFORE firing the completion cb. host_mutex is
     * recursive, so a cb that re-enters bt_gatt_indicate isn't blocked;
     * if dispatch_next ran AFTER the cb, gatts_indicate_enqueue would
     * see an empty list (head just popped) and dispatch the new node
     * inline — then this post-cb dispatch would fire it again, sending
     * the same indication twice on the wire. Doing the peek-and-dispatch
     * first leaves the head in place so re-entrant enqueue sees a
     * non-empty list and skips its inline dispatch. Keep the node in the
     * list — its own CONF_EVT will pop it later. */
    {
        sys_snode_t *next_snode = sys_slist_peek_head(&gatt_conn->gatts_list);
        if (next_snode != NULL) {
            struct gatts_list_node *next_node =
                CONTAINER_OF(next_snode, struct gatts_list_node, node);
            gatts_indicate_dispatch(conn, gatt_conn->conn_id, next_node);
        }
    }

    if (node->params_copy.func) {
        node->params_copy.func(conn, &node->params_copy,
                               ind_match ? event->status : BT_ATT_ERR_UNLIKELY);
    }

    gatts_list_node_free(node);
}

static void handle_gatts_enc_cmpl_event(struct bt_le_gatts_enc_cmpl_event *event)
{
    /* Update only slots whose ACL link is CONNECTED so a stale same-address
     * slot (X-10 / X-12) is not touched; never write conn->encrypt/sec_level
     * so AUTH_CMPL still drives pairing_complete. */
    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        struct gatt_conn *gatt_conn = &gatt_conns[i];
        struct bt_conn *conn;

        if (gatt_conn->conn_handle == UINT16_MAX ||
                memcmp(gatt_conn->peer.val, event->peer, BT_ADDR_SIZE) != 0) {
            continue;
        }

        conn = bt_le_acl_conn_find(gatt_conn->conn_handle);
        if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
            continue;
        }

        if (event->sec_level > gatt_conn->sec_level) {
            gatt_conn->sec_level = event->sec_level;
        }
    }
}

static void handle_gattc_discover_event(struct bt_le_gattc_discover_event *event);

void bt_le_bluedroid_gatt_handle_event(uint8_t *data, size_t data_len)
{
    struct bt_le_gatt_event_param *param;

    param = (struct bt_le_gatt_event_param *)data;

    bt_le_host_lock();

    switch (param->type) {
    case BT_LE_GATTC_CONNECT_EVENT:
        handle_gattc_connect_event(&param->gattc_connect);
        break;

    case BT_LE_GATTC_DISCONNECT_EVENT:
        handle_gattc_disconnect_event(&param->gattc_disconnect);
        break;

    case BT_LE_GATTC_OPEN_EVENT:
        handle_gattc_open_event(&param->gattc_open);
        break;

    case BT_LE_GATTC_MTU_EVENT:
        handle_gattc_mtu_event(&param->gattc_mtu);
        break;

    case BT_LE_GATTC_DISC_CMPL_EVENT:
        handle_gattc_disc_cmpl_event(&param->gattc_disc_cmpl);
        break;

    case BT_LE_GATTC_DISCOVER_EVENT:
        handle_gattc_discover_event(&param->gattc_discover);
        break;

    case BT_LE_GATTC_READ_CHRC_EVENT:
        handle_gattc_read_chrc_event(&param->gattc_read_chrc);
        break;

    case BT_LE_GATTC_WRITE_CHRC_EVENT:
        handle_gattc_write_chrc_event(&param->gattc_write_chrc);
        break;

    case BT_LE_GATTC_NOTIFY_RX_EVENT:
        handle_gattc_notify_event(&param->gattc_notify_rx);
        break;

    case BT_LE_GATTS_CONNECT_EVENT:
        handle_gatts_connect_event(&param->gatts_connect);
        break;

    case BT_LE_GATTS_DISCONNECT_EVENT:
        handle_gatts_disconnect_event(&param->gatts_disconnect);
        break;

    case BT_LE_GATTS_MTU_EVENT:
        handle_gatts_mtu_event(&param->gatts_mtu);
        break;

    case BT_LE_GATTS_READ_EVENT:
        handle_gatts_read_event(&param->gatts_read);
        break;

    case BT_LE_GATTS_WRITE_EVENT:
        handle_gatts_write_event(&param->gatts_write);
        break;

    case BT_LE_GATTS_EXEC_WRITE_EVENT:
        handle_gatts_exec_write_event(&param->gatts_exec_write);
        break;

    case BT_LE_GATTS_NOTIFY_TX_EVENT:
        handle_gatts_notify_tx_event(&param->gatts_notify_tx);
        break;

    case BT_LE_GATTS_ENC_CMPL_EVENT:
        handle_gatts_enc_cmpl_event(&param->gatts_enc_cmpl);
        break;

    default:
        BT_LE_ASSERT(0);
        break;
    }

    bt_le_host_unlock();

    acl_events_handle();

    free(data);
}

void bt_le_bluedroid_gatts_svc_cb_register(struct gatts_svc_cb *cb)
{
    bt_le_host_lock();
    gatts_svc_cb = cb;
    bt_le_host_unlock();
}

void bt_le_bluedroid_gatt_uuid_convert(const struct bt_uuid *uuid_in, void *uuid_out)
{
    BT_LE_ASSERT(uuid_out && uuid_in);

    if (uuid_in->type == BT_UUID_TYPE_16) {
        ((tBT_UUID *)uuid_out)->len = LEN_UUID_16;
        ((tBT_UUID *)uuid_out)->uu.uuid16 = BT_UUID_16(uuid_in)->val;
    } else if (uuid_in->type == BT_UUID_TYPE_32) {
        ((tBT_UUID *)uuid_out)->len = LEN_UUID_32;
        ((tBT_UUID *)uuid_out)->uu.uuid32 = BT_UUID_32(uuid_in)->val;
    } else if (uuid_in->type == BT_UUID_TYPE_128) {
        ((tBT_UUID *)uuid_out)->len = LEN_UUID_128;
        memcpy(((tBT_UUID *)uuid_out)->uu.uuid128, BT_UUID_128(uuid_in)->val, LEN_UUID_128);
    } else {
        BT_LE_ASSERT(0);
    }
}

uint16_t bt_le_bluedroid_gatt_perm_convert(uint16_t perm_in)
{
    tBTA_GATT_PERM perm_out = 0;

    if ((perm_in & BT_GATT_PERM_READ) == BT_GATT_PERM_READ) {
        perm_out |= BTA_GATT_PERM_READ;
    }

    if ((perm_in & BT_GATT_PERM_WRITE) == BT_GATT_PERM_WRITE) {
        perm_out |= BTA_GATT_PERM_WRITE;
    }

    if ((perm_in & BT_GATT_PERM_READ_ENCRYPT) == BT_GATT_PERM_READ_ENCRYPT) {
        perm_out |= BTA_GATT_PERM_READ_ENCRYPTED;
    }

    if ((perm_in & BT_GATT_PERM_WRITE_ENCRYPT) == BT_GATT_PERM_WRITE_ENCRYPT) {
        perm_out |= BTA_GATT_PERM_WRITE_ENCRYPTED;
    }

    if ((perm_in & BT_GATT_PERM_READ_AUTHEN) == BT_GATT_PERM_READ_AUTHEN) {
        perm_out |= BTA_GATT_PERM_READ_ENC_MITM;
    }

    if ((perm_in & BT_GATT_PERM_WRITE_AUTHEN) == BT_GATT_PERM_WRITE_AUTHEN) {
        perm_out |= BTA_GATT_PERM_WRITE_ENC_MITM;
    }

    return perm_out;
}

uint16_t bt_le_bluedroid_gatt_get_mtu(struct bt_conn *conn)
{
    struct gatt_conn *gatt_conn;

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn->handle);
    if (gatt_conn == NULL) {
        return 0;
    }

    /* Before MTU exchange completes, ATT MTU is the spec default (23). */
    return gatt_conn->mtu ? gatt_conn->mtu : GATT_DEF_BLE_MTU_SIZE;
}

uint8_t bt_le_bluedroid_gatt_get_sec_level(const struct bt_conn *conn)
{
    uint8_t sec_level = BT_SECURITY_L1;

    /* A dual-role link has both a GATTC and a GATTS slot for the same ACL
     * handle; per-request snapshots only update the GATTS slot, so scan all
     * slots for this handle rather than stopping at the first match. */
    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        if (gatt_conns[i].used &&
                gatt_conns[i].conn_handle == conn->handle &&
                gatt_conns[i].sec_level > sec_level) {
            sec_level = gatt_conns[i].sec_level;
        }
    }

    return sec_level;
}

ssize_t bt_le_bluedroid_gatts_attr_read(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                        void *buf, uint16_t buf_len, uint16_t offset,
                                        const void *value, uint16_t value_len)
{
    ssize_t len;

    if (value == NULL || value_len == 0) {
        len = 0;
    } else if (offset >= value_len) {
        /* Without this guard `value_len - offset` would underflow uint16 and
         * MIN would feed memcpy an out-of-bounds length.
         */
        LOG_WRN("[B]OffsetTooLarge[%u][%u]", offset, value_len);
        len = 0;
    } else {
        len = MIN(buf_len, value_len - offset);

        LOG_DBG("[B]AttrRd[%u][%u][%u]", attr->handle, offset, len);

        /* Dispatch by caller: a real peer GATT read comes via handle_gatts_read_event
         * with conn != NULL and buf = tBTA_GATTS_RSP*; internal raw-byte reads
         * (bt_gatt_is_subscribed, ccid.c, etc.) come with conn == NULL and buf = a
         * plain byte buffer. Without this branch the raw-byte case would clobber
         * stack memory by writing through rsp->attr_value.value past the caller's
         * 1-byte storage. */
        if (conn != NULL) {
            tBTA_GATTS_RSP *rsp = buf;

            memcpy(rsp->attr_value.value, (uint8_t *)value + offset, len);
            rsp->attr_value.len = len;
        } else {
            memcpy(buf, (uint8_t *)value + offset, len);
        }
    }

    return len;
}

/* Append a notify marker so handle_gatts_notify_tx_event can match CONF_EVT
 * by attr_handle against pending notifications. Returns -ENOTCONN when
 * the gatt_conn is already torn down (caller should skip the BTA send to
 * avoid a "Unknown connection ID" log from BTA), -ENOMEM on alloc fail. */
static int gatts_notify_enqueue(struct bt_conn *conn, uint16_t value_handle)
{
    struct gatts_notify_node *n;
    struct gatt_conn *gatt_conn;

    /* Common during ACL teardown — lib drains its own send queue racing with
     * the disconnect event walking up. Not actionable, keep at DBG. */
    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn->handle);
    if (gatt_conn == NULL) {
        LOG_INF("[B]GattsNotifyAfterDisconn[%u]", conn->handle);
        return -ENOTCONN;
    }

    n = bt_le_ext_calloc(1, sizeof(*n));
    if (n == NULL) {
        LOG_ERR("[B]GattsNotifyNodeAllocFail[%u]", conn->handle);
        return -ENOMEM;
    }

    n->value_handle = value_handle;
    sys_slist_append(&gatt_conn->gatts_notify_list, &n->node);

    return 0;
}

static int gatts_notify(struct bt_conn *conn,
                        const struct bt_gatt_attr **attr,
                        const struct bt_uuid *uuid,
                        const void *value, uint16_t len,
                        bool need_cfm)
{
    struct notify_data data;
    struct bt_conn *conns;
    uint8_t conns_count;
    uint16_t conn_id;

    /* BTA_GATTS_HandleValueIndication is void and silently drops payloads
     * larger than BTA_GATT_MAX_ATTR_LEN. Without this guard, the notify
     * marker / indicate node would be enqueued but no CONF_EVT would ever
     * arrive, permanently stalling the queue. Catch oversize here so the
     * marker is never pushed in that case. (osi_malloc OOM inside BTA is
     * still possible but not catchable from this layer.) */
    if (len > BTA_GATT_MAX_ATTR_LEN) {
        LOG_ERR("[B]GattsValTooBig[%u]", len);
        return -EMSGSIZE;
    }

    memset(&data, 0, sizeof(data));

    data.attr = *attr;
    data.handle = bt_gatt_attr_get_handle(data.attr);

    if (uuid) {
        if (bt_gatts_find_attr_by_uuid(&data, uuid) == false) {
            return -ENOENT;
        }

        *attr = data.attr;
    } else {
        if (data.handle == 0) {
            return -ENOENT;
        }
    }

    if (bt_uuid_cmp(data.attr->uuid, BT_UUID_GATT_CHRC) == 0) {
        struct bt_gatt_chrc *chrc;
        uint16_t required;

        BT_LE_ASSERT(data.attr->user_data);
        chrc = data.attr->user_data;

        required = need_cfm ? BT_GATT_CHRC_INDICATE : BT_GATT_CHRC_NOTIFY;
        if ((chrc->properties & required) == 0) {
            return -EINVAL;
        }

        data.handle = bt_gatt_attr_value_handle(data.attr);
    }

    if (conn) {
        /* For notify, enqueue marker first; any non-zero return means the
         * marker is not on the list (gatt_conn gone or alloc failure) so
         * skip the BTA send too — otherwise BTA's CONF_EVT pop would have
         * no matching marker and corrupt the indication queue head. */
        if (!need_cfm) {
            int rc = gatts_notify_enqueue(conn, data.handle);
            if (rc) {
                return rc;
            }
        }

        if (!gatt_conn_id_lookup(conn->handle, &conn_id)) {
            return -ENOTCONN;
        }

        BTA_GATTS_HandleValueIndication(to_gatts_conn_id(conn_id), data.handle, len,
                                        (uint8_t *)value, need_cfm);
    } else {
        bt_conn_get_acl_conns(&conns, &conns_count);

        for (size_t i = 0; i < conns_count; i++) {
            if (conns[i].state != BT_CONN_CONNECTED) {
                continue;
            }

            if (!need_cfm && gatts_notify_enqueue(&conns[i], data.handle) != 0) {
                continue;
            }

            if (!gatt_conn_id_lookup(conns[i].handle, &conn_id)) {
                continue;
            }

            BTA_GATTS_HandleValueIndication(to_gatts_conn_id(conn_id), data.handle, len,
                                            (uint8_t *)value, need_cfm);
        }
    }

    return 0;
}

int bt_le_bluedroid_gatts_notify(struct bt_conn *conn, struct bt_gatt_notify_params *params)
{
    return gatts_notify(conn, &(params->attr), params->uuid, params->data, params->len, false);
}

/* Enqueue one node onto a conn's gatts_list; dispatch if it became head.
 * BTA spec: per-conn single outstanding indication — queueing here lets the
 * caller pipeline; we serialize dispatch one-at-a-time via CONF_EVT path. */
static int gatts_indicate_enqueue(struct bt_conn *conn,
                                  struct bt_gatt_indicate_params *params,
                                  const struct bt_gatt_attr *attr,
                                  uint16_t value_handle)
{
    struct gatts_list_node *n;
    struct gatt_conn *gatt_conn;
    bool was_empty;

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn->handle);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]GattsIndNoConnInfo[%u]", conn->handle);
        return -ENOTCONN;
    }

    n = gatts_list_node_alloc(params, attr, value_handle);
    if (n == NULL) {
        LOG_ERR("[B]GattsIndNodeAllocFail[%u]", conn->handle);
        return -ENOMEM;
    }

    was_empty = sys_slist_is_empty(&gatt_conn->gatts_list);
    sys_slist_append(&gatt_conn->gatts_list, &n->node);

    if (was_empty) {
        gatts_indicate_dispatch(conn, gatt_conn->conn_id, n);
    }

    return 0;
}

int bt_le_bluedroid_gatts_indicate(struct bt_conn *conn, struct bt_gatt_indicate_params *params)
{
    const struct bt_gatt_attr *attr;
    struct bt_conn *conns;
    uint16_t value_handle;
    uint8_t conns_count;
    int rc;

    /* Same BTA silent-drop hazard as gatts_notify: an oversize payload is
     * dropped with no CONF_EVT, permanently stalling the per-conn queue. */
    if (params->len > BTA_GATT_MAX_ATTR_LEN) {
        LOG_ERR("[B]GattsIndValTooBig[%u]", params->len);
        return -EMSGSIZE;
    }

    rc = gatts_indicate_resolve(params->attr, params->uuid, &attr, &value_handle);
    if (rc) {
        LOG_ERR("[B]GattsIndResolveFail[%d]", rc);
        return rc;
    }

    /* lib reads params->attr after this call (e.g. to obtain the matched
     * attr for uuid lookups). Mirror the legacy gatts_notify behavior. */
    params->attr = attr;

    if (conn) {
        return gatts_indicate_enqueue(conn, params, attr, value_handle);
    }

    /* Broadcast: expand to each CONNECTED ACL conn; deep copy happens per
     * node so each conn's queue owns its own data. Mirrors NimBLE NRP. */
    bt_conn_get_acl_conns(&conns, &conns_count);

    for (size_t i = 0; i < conns_count; i++) {
        if (conns[i].state != BT_CONN_CONNECTED) {
            continue;
        }

        rc = gatts_indicate_enqueue(&conns[i], params, attr, value_handle);
        if (rc) {
            /* Per-conn failure (e.g. -ENOTCONN for a torn-down conn) — skip
             * and keep delivering to remaining conns. Partial-success
             * semantics, same as NimBLE NRP broadcast and the sibling
             * gatts_notify broadcast path above. */
            LOG_ERR("[B]GattsIndEnqueueFail[%u][%d]", conns[i].handle, rc);
            continue;
        }
    }

    return 0;
}

int bt_le_bluedroid_gattc_disc_start(uint16_t conn_handle)
{
    struct gatt_conn *gatt_conn;

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn_handle);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]NoConnInfo[%u]", conn_handle);
        return -ENOTCONN;
    }

    /* Central path: BTA_GATTC already opened + cached the peer DB inside
     * esp_ble_gattc_aux_open. Re-issuing Enh_Open here would either be a
     * no-op or trigger a duplicate open — warn the caller and skip so
     * role-agnostic callers can invoke this unconditionally.
     */
    if (gatt_conn->role == BTM_ROLE_MASTER) {
        LOG_INF("[B]DiscStartCentralSkip[%u]", conn_handle);
        return 0;
    }

    /* Peripheral path: BTA_GATTC has no prior knowledge of the peer (we did
     * not initiate the link). Enh_Open establishes the client view so the
     * stack can auto-discover the remote DB.
     */
    /* Non-PAWR connection: is_pawr_synced=false, adv_handle/subevent=0xff
     * sentinel (matches btc_gattc_open non-PAWR branch). phy_mask=0 means
     * "no PHY preference"; phy_*_conn_params NULL → controller defaults. */
    BTA_GATTC_Enh_Open(gattc_if, gatt_conn->peer.val, gatt_conn->peer.type,
                       true, BTA_GATT_TRANSPORT_LE, false, 0,
                       false, 0xff, 0xff, 0, NULL, NULL, NULL);

    gatt_conn->gattc_open = 1;

    return 0;
}

static int gattc_disc_primary_svc(struct bt_conn *conn, uint16_t conn_id,
                                  struct bt_gatt_discover_params *params)
{
    struct bt_gatt_service_val svc = {0};
    struct bt_uuid_16 svc_uuid = {0};
    struct bt_gatt_attr attr = {0};
    btgatt_db_element_t *db = NULL;
    tBT_UUID uuid = {0};
    uint16_t count = 0;
    uint8_t ret;

    if (params->uuid == NULL) {
        LOG_ERR("[B]DiscAllPrimarySvcsNotSupp");
        return -ENOTSUP;
    }

    bt_le_bluedroid_gatt_uuid_convert(params->uuid, &uuid);

    BTA_GATTC_GetServiceWithUUID(conn_id, &uuid, &db, &count);

    LOG_INF("[B]FoundPrimarySvc[%u][0x%04x][%u][%u]",
            count, uuid.uu.uuid16,
            params->start_handle, params->end_handle);

    if (params->func == NULL) {
        goto end;
    }

    if (db == NULL || count == 0) {
        params->func(conn, NULL, params);
        goto end;
    }

    ret = BT_GATT_ITER_CONTINUE;

    for (size_t i = 0; i < count; i++) {
        LOG_INF("[B]SvcInst[%u][%u][%u][%u][%u][%02x]",
                i, db[i].type, db[i].start_handle, db[i].end_handle,
                db[i].attribute_handle, db[i].properties);

        /* GetServiceWithUUID returns both primary and secondary services with
         * a matching UUID; this is primary-service discovery, so skip
         * secondaries. */
        if (db[i].type != BTGATT_DB_PRIMARY_SERVICE) {
            continue;
        }

        /* BTA's GetServiceWithUUID has no handle-range filter, so honor
         * the caller's [start_handle, end_handle] manually. Sibling
         * gattc_disc_included_svc / gattc_disc_chrc pass the range into
         * BTA so they don't need this. */
        if (db[i].start_handle < params->start_handle ||
                db[i].end_handle > params->end_handle) {
            continue;
        }

        svc_uuid.uuid.type = BT_UUID_TYPE_16;
        svc_uuid.val = BT_UUID_16(params->uuid)->val;

        svc.uuid = &svc_uuid.uuid;
        svc.end_handle = db[i].end_handle;

        attr.user_data = &svc;
        attr.handle = db[i].start_handle;
        attr.uuid = params->uuid;

        ret = params->func(conn, &attr, params);
        if (ret == BT_GATT_ITER_STOP) {
            break;
        }
    }

    if (ret == BT_GATT_ITER_CONTINUE) {
        params->func(conn, NULL, params);
    }

end:
    if (db) {
        osi_free(db);
    }
    return 0;
}

/* BTA expands every DB UUID to 128-bit. Return true and write the 16-bit
 * value only when it matches the Bluetooth Base UUID; otherwise unsupported. */
static bool bluedroid_db_uuid_as_16(const bt_uuid_t *src, uint16_t *out_val)
{
    static const uint8_t base[16] = {
        BT_UUID_128_ENCODE(0x00000000, 0x0000, 0x1000, 0x8000, 0x00805F9B34FB)
    };

    for (int i = 0; i < 16; i++) {
        if (i == 12 || i == 13) {
            continue;
        }
        if (src->uu[i] != base[i]) {
            return false;
        }
    }

    *out_val = sys_get_le16(&src->uu[12]);
    return true;
}

static int gattc_disc_included_svc(struct bt_conn *conn, uint16_t conn_id,
                                   struct bt_gatt_discover_params *params)
{
    struct bt_gatt_include inc_svc = {0};
    struct bt_uuid_16 svc_uuid = {0};
    struct bt_gatt_attr attr = {0};
    btgatt_db_element_t *db = NULL;
    tBT_UUID uuid = {0};
    uint16_t count = 0;
    uint8_t ret;

    if (params->uuid) {
        bt_le_bluedroid_gatt_uuid_convert(params->uuid, &uuid);
    }

    BTA_GATTC_GetIncludeService(conn_id, params->start_handle, params->end_handle,
                                params->uuid ? &uuid : NULL, &db, &count);

    if (params->uuid) {
        LOG_INF("[B]FoundInclSvc[%u][0x%04x][%u][%u]",
                count, uuid.uu.uuid16,
                params->start_handle, params->end_handle);
    } else {
        LOG_INF("[B]FoundInclSvc[%u][All][%u][%u]",
                count, params->start_handle, params->end_handle);
    }

    if (params->func == NULL) {
        goto end;
    }

    if (db == NULL || count == 0) {
        params->func(conn, NULL, params);
        goto end;
    }

    ret = BT_GATT_ITER_CONTINUE;

    for (size_t i = 0; i < count; i++) {
        LOG_INF("[B]InclSvcInst[%u][%u][%u][%u][%u][%02x]",
                i, db[i].type, db[i].start_handle, db[i].end_handle,
                db[i].attribute_handle, db[i].properties);

        /* Only 16-bit Bluetooth Base UUIDs are supported; skip 32/128-bit
         * rather than silently truncating them to a bogus 16-bit value. */
        if (!bluedroid_db_uuid_as_16(&db[i].uuid, &svc_uuid.val)) {
            LOG_WRN("[B]InclSvcNon16BitUuidSkip[%u]", db[i].attribute_handle);
            continue;
        }

        svc_uuid.uuid.type = BT_UUID_TYPE_16;

        inc_svc.uuid = &svc_uuid.uuid;
        inc_svc.start_handle = db[i].start_handle;
        inc_svc.end_handle = db[i].end_handle;

        /* Include declaration's own attribute type. Caller may dereference
         * attr->uuid (Zephyr bt_gatt_attr contract); leaving it NULL would
         * crash discovery callbacks. The included service's own UUID is
         * conveyed via attr.user_data (bt_gatt_include). */
        attr.uuid = BT_UUID_GATT_INCLUDE;
        attr.user_data = &inc_svc;
        /* Real include declaration handle from BTA cache. Callers (e.g.
         * vcp_vol_ctlr / cap_common) use attr->handle + 1 to advance the
         * next disc range; reporting params->start_handle would let BTA
         * re-emit the same include on every continuation pass.
         *
         * NimBLE side still reports params->start_handle (TODO until
         * CONFIG_BT_NIMBLE_INCL_SVC_DISCOVERY is wired). Lib tolerates
         * that via inst_cnt gates, so the dual-host divergence stays
         * functional — Bluedroid is just the more efficient path. */
        attr.handle = db[i].attribute_handle;

        ret = params->func(conn, &attr, params);
        if (ret == BT_GATT_ITER_STOP) {
            break;
        }
    }

    if (ret == BT_GATT_ITER_CONTINUE) {
        params->func(conn, NULL, params);
    }

end:
    if (db) {
        osi_free(db);
    }
    return 0;
}

static int gattc_disc_chrc(struct bt_conn *conn, uint16_t conn_id,
                           struct bt_gatt_discover_params *params)
{
    struct bt_uuid_16 chrc_uuid = {0};
    struct bt_gatt_attr attr = {0};
    struct bt_gatt_chrc chrc = {0};
    btgatt_db_element_t *db = NULL;
    tBT_UUID uuid = {0};
    uint16_t count = 0;
    uint8_t ret;

    /* Note:
     * Increment start_handle with 1 here because, for example, if 2 characteristics
     * are found with characteristic value handle equals to A and B. After handling
     * the characteristic with value handle A, the LE Audio stack may try to find the
     * 2nd characteristic with value handle B with the start_handle set to A.
     * In this case, the characteristic with value handle A will still be found which
     * will cause infinite discovery loop.
     */
    /* The +1 above is intentionally disabled: the LE Audio lib callers already
     * re-invoke discovery with start_handle = attr->handle + 1 (e.g. cap_common.c,
     * mcc.c, vcp_vol_ctlr.c), and BTA's '>= start_handle' filter (bta_gattc_cache.c)
     * skips the previously found characteristic as-is. The nimble adapter uses the
     * same '>=' filter (gatt.db.c::handle_gattc_disc_chrs) and runs without issue.
     * Adding another +1 here would double-skip the attribute adjacent to the value
     * handle (e.g. the next chrc declaration).
     */
    /* params->start_handle += (params->start_handle == BT_ATT_FIRST_ATTRIBUTE_HANDLE ? 0 : 1); */

    if (params->uuid) {
        bt_le_bluedroid_gatt_uuid_convert(params->uuid, &uuid);

        BTA_GATTC_GetCharByUUID(conn_id, params->start_handle, params->end_handle, uuid, &db, &count);
    } else {
        BTA_GATTC_GetAllChar(conn_id, params->start_handle, params->end_handle, &db, &count);
    }

    if (params->uuid) {
        LOG_INF("[B]FoundChrc[%u][0x%04x][%u][%u]",
                count, uuid.uu.uuid16,
                params->start_handle, params->end_handle);
    } else {
        LOG_INF("[B]FoundChrc[%u][All][%u][%u]",
                count, params->start_handle, params->end_handle);
    }

    if (params->func == NULL) {
        goto end;
    }

    if (db == NULL || count == 0) {
        params->func(conn, NULL, params);
        goto end;
    }

    ret = BT_GATT_ITER_CONTINUE;

    for (size_t i = 0; i < count; i++) {
        LOG_INF("[B]ChrcInst[%u][%u][%u][%u][%u][%02x]",
                i, db[i].type, db[i].start_handle, db[i].end_handle,
                db[i].attribute_handle, db[i].properties);

        /* BTA filters by characteristic value handle (attribute_handle), while
         * we report the declaration handle (attribute_handle - 1). Skip entries
         * whose declaration handle falls before start_handle. */
        if (db[i].attribute_handle == 0 ||
                db[i].attribute_handle - 1 < params->start_handle) {
            continue;
        }

        if (!bluedroid_db_uuid_as_16(&db[i].uuid, &chrc_uuid.val)) {
            LOG_WRN("[B]ChrcSkipUuid[%u]", db[i].attribute_handle);
            continue;
        }

        chrc_uuid.uuid.type = BT_UUID_TYPE_16;

        chrc.uuid = &chrc_uuid.uuid;
        chrc.value_handle = db[i].attribute_handle; /* Char val handle */
        chrc.properties = db[i].properties;

        /* Char declaration's own attribute type (Zephyr attr->uuid contract,
         * same as gattc_disc_included_svc); the char's UUID is in chrc.uuid. */
        attr.uuid = BT_UUID_GATT_CHRC;
        attr.user_data = &chrc;
        attr.handle = db[i].attribute_handle - 1;   /* Char def handle */

        ret = params->func(conn, &attr, params);
        if (ret == BT_GATT_ITER_STOP) {
            break;
        }
    }

    if (ret == BT_GATT_ITER_CONTINUE) {
        params->func(conn, NULL, params);
    }

end:
    if (db) {
        osi_free(db);
    }
    return 0;
}

static int gattc_disc_chrc_desc(struct bt_conn *conn, uint16_t conn_id,
                                struct bt_gatt_discover_params *params)
{
    struct bt_gatt_attr attr = {0};
    btgatt_db_element_t *db = NULL;
    uint8_t peer_bda[BT_ADDR_SIZE];
    tBTA_GATT_UNFMT write = {0};
    tBTA_GATT_STATUS status;
    uint16_t chrc_handle;
    tBT_UUID uuid = {0};
    uint16_t count = 0;
    int err = 0;

    BT_LE_ASSERT(params);
    BT_LE_ASSERT(params->uuid);
    BT_LE_ASSERT(params->func);
    BT_LE_ASSERT(params->sub_params);

    /* Only descriptors can be filtered */
    if (bt_uuid_cmp(params->uuid, BT_UUID_GATT_PRIMARY) == 0 ||
            bt_uuid_cmp(params->uuid, BT_UUID_GATT_SECONDARY) == 0 ||
            bt_uuid_cmp(params->uuid, BT_UUID_GATT_INCLUDE) == 0 ||
            bt_uuid_cmp(params->uuid, BT_UUID_GATT_CHRC) == 0) {
        LOG_ERR("[B]InvDescUuidToDisc[%02x]", params->uuid->type);
        return -EINVAL;
    }

    chrc_handle = params->sub_params->value_handle;
    bt_le_bluedroid_gatt_uuid_convert(params->uuid, &uuid);

    BTA_GATTC_GetDescrByCharHandle(conn_id, chrc_handle, uuid, &db, &count);

    LOG_INF("[B]FoundChrcDesc[%u][%u][%u]",
            count, chrc_handle, params->end_handle);

    if (db == NULL || count == 0) {
        params->func(conn, NULL, params);

        err = -ENODEV;
        goto end;
    }

    if (count != 1) {
        LOG_ERR("[B]TooMuchChrcDesc[%u][%u]",
                count, chrc_handle);
        params->func(conn, NULL, params);

        err = -EINVAL;
        goto end;
    }

    LOG_INF("[B]DescInst[%u][%u][%u][%u][%02x]",
            db[0].type, db[0].start_handle, db[0].end_handle,
            db[0].attribute_handle, db[0].properties);

    /* Zephyr bt_gatt_attr contract: attr->uuid must be non-NULL. For
     * filtered descriptor discovery this is the requested descriptor UUID. */
    attr.uuid = params->uuid;
    attr.handle = db[0].attribute_handle;

    bt_le_addr_copy(peer_bda, conn->le.dst.a.val);

    status = BTA_GATTC_RegisterForNotifications(gattc_if, peer_bda, chrc_handle);
    if (status != BTA_GATT_OK) {
        LOG_ERR("[B]EnableNtfFail[%u][%u]", chrc_handle, attr.handle);

        params->func(conn, NULL, params);

        err = -EIO;
        goto end;
    }

    write.len = sizeof(params->sub_params->value);
    write.p_value = (uint8_t *)&params->sub_params->value;

    LOG_INF("[B]EnableCcc[%u][%u]", attr.handle, write.len);

    BTA_GATTC_WriteCharDescr(conn_id, attr.handle, BTA_GATTC_TYPE_WRITE,
                             &write, BTA_GATT_AUTH_REQ_NONE);

    params->func(conn, &attr, params);

end:
    if (db) {
        osi_free(db);
    }
    return err;
}

static int gattc_post_disc_event(const struct bt_conn *conn, struct bt_gatt_discover_params *params,
                                 uint8_t type)
{
    struct bt_le_gatt_event_param *qev;
    int err;

    BT_LE_ASSERT(conn);

    /* Caller must hold bt_le_host_lock(). */
    if (conn->state != BT_CONN_CONNECTED) {
        LOG_WRN("[B]GattcDiscPostNotConn[%u][%u]", conn->handle, conn->state);
        return -ENOTCONN;
    }

    qev = bt_le_ext_calloc(1, sizeof(*qev));
    BT_LE_ASSERT(qev);

    qev->type = BT_LE_GATTC_DISCOVER_EVENT;

    qev->gattc_discover.type = type;
    qev->gattc_discover.conn_gen = conn->gen;
    qev->gattc_discover.conn_handle = conn->handle;
    qev->gattc_discover.uuid = (params->uuid ? BT_UUID_16(params->uuid)->val : 0x0000);
    qev->gattc_discover.conn = conn;
    qev->gattc_discover.params = params;

    err = bt_le_iso_task_post(ISO_QUEUE_ITEM_TYPE_GATT_EVENT, qev, sizeof(*qev));
    if (err) {
        ISO_POST_FAIL_LOG(err, "[B]GattcDiscPostFail[%d][%u]", err, type);
        free(qev);
        return err;
    }

    return 0;
}

/* Caller bt_le_bluedroid_gatt_handle_event already holds host_lock. Like NimBLE's
 * handle_gattc_db_disc_event_safe, a link that went down meanwhile gets no callback;
 * the profiles reset their discovery state on disconnect. */
static void handle_gattc_discover_event(struct bt_le_gattc_discover_event *event)
{
    struct gatt_conn *gatt_conn;
    struct bt_conn *conn;
    uint16_t conn_id;

    LOG_DBG("[B]GattcHdlDiscEvt[%u][%u]", event->conn_handle, event->type);

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[B]GattcDiscNotConn[%u][%u]", event->conn_handle, BT_CONN_STATE_GET(conn));
        return;
    }

    /* Pointer comparison only (never dereference event->conn); cross-slot reuse can share gen. */
    if (conn != event->conn || conn->gen != event->conn_gen) {
        LOG_INF("[B]GattcDiscStale[%u][%u][%u]", event->conn_handle,
                event->conn_gen, conn->gen);
        return;
    }

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(event->conn_handle);
    if (gatt_conn == NULL) {
        LOG_WRN("[B]GattcDiscNoConnInfo[%u]", event->conn_handle);
        return;
    }

    BT_LE_ASSERT(event->params);

    conn_id = to_gattc_conn_id(gatt_conn->conn_id);

    switch (event->type) {
    case GATTC_DISC_TYPE_SVC_BY_UUID:
        (void)gattc_disc_primary_svc(conn, conn_id, event->params);
        break;

    case GATTC_DISC_TYPE_INC_SVCS:
        (void)gattc_disc_included_svc(conn, conn_id, event->params);
        break;

    case GATTC_DISC_TYPE_CHRS_BY_UUID:
    case GATTC_DISC_TYPE_ALL_CHRS:
        (void)gattc_disc_chrc(conn, conn_id, event->params);
        break;

    default:
        BT_LE_ASSERT(0);
        break;
    }
}

int bt_le_bluedroid_gattc_discover(struct bt_conn *conn, struct bt_gatt_discover_params *params)
{
    struct gatt_conn *gatt_conn;

    LOG_DBG("[B]GattcDisc[%u][%u]", conn->handle, params->type);

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn->handle);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]NoConnInfo[%u]", conn->handle);
        return -ENOTCONN;
    }

    /* Reject non-16-bit caller UUIDs up front — sibling disc helpers all
     * read the result UUID via sys_get_le16(db[i].uuid.uu + 12), which only
     * yields a valid value for 16-bit Bluetooth Base UUIDs; 32/128-bit
     * would silently truncate. BTA itself supports all three widths, but
     * the callback contract here is 16-bit only. Matches NimBLE's gate in
     * bt_le_nimble_gattc_discover. */
    if (params->uuid && params->uuid->type != BT_UUID_TYPE_16) {
        LOG_ERR("[B]DiscNon16BitUuid[%u]", params->uuid->type);
        return -ENOTSUP;
    }

    /* The service / include / characteristic lookups read the local GATTC cache.
     * Post them to iso_task so params->func runs after bt_gatt_discover() returns,
     * as on Zephyr and NimBLE; calling back inline nests every follow-up discovery
     * on the caller's stack. */
    switch (params->type) {
    case BT_GATT_DISCOVER_PRIMARY:
        if (params->uuid == NULL) {
            LOG_ERR("[B]DiscAllPrimarySvcsNotSupp");
            return -ENOTSUP;
        }

        return gattc_post_disc_event(conn, params, GATTC_DISC_TYPE_SVC_BY_UUID);

    case BT_GATT_DISCOVER_INCLUDE:
        return gattc_post_disc_event(conn, params, GATTC_DISC_TYPE_INC_SVCS);

    case BT_GATT_DISCOVER_CHARACTERISTIC:
        return gattc_post_disc_event(conn, params,
                                     params->uuid ? GATTC_DISC_TYPE_CHRS_BY_UUID :
                                     GATTC_DISC_TYPE_ALL_CHRS);

    case BT_GATT_DISCOVER_DESCRIPTOR:
        /* Synchronous, as on NimBLE: only bt_gatt_subscribe()'s CCC lookup uses it. */
        return gattc_disc_chrc_desc(conn, to_gattc_conn_id(gatt_conn->conn_id), params);

    default:
        LOG_ERR("[B]DiscTypeNotSupp[%u]", params->type);
        return -ENOTSUP;
    }
}

int bt_le_bluedroid_gattc_read(struct bt_conn *conn, struct bt_gatt_read_params *params)
{
    struct gatt_conn *gatt_conn;
    struct gattc_list_node *op;
    tBT_UUID uuid = {0};
    uint16_t conn_id;

    LOG_DBG("[B]GattcRd[%u]", conn->handle);

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn->handle);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]NoConnInfo[%u]", conn->handle);
        return -ENOTCONN;
    }

    if (params->handle_count > 1U) {
        LOG_ERR("[B]GattcRdMultiNotSup[%u]", params->handle_count);
        return -ENOTSUP;
    }

    /* BTA cannot emit ATT Read Blob: bta_gattc_read hardcodes GATT_READ_BY_HANDLE
     * and tBTA_GATTC_API_READ has no offset. Rejecting beats a Read Request from
     * byte 0, which makes a continuation read stall silently. Do not hoist this
     * into bt_gatt_read() - NimBLE has ble_gattc_read_long.
     * TODO: drop once Bluedroid exposes a read-with-offset API. */
    if (params->handle_count == 1 && params->single.offset != 0) {
        LOG_ERR("[B]GattcRdNoBlob[%u][%u]",
                params->single.handle, params->single.offset);
        return -ENOTSUP;
    }

    /* BTA serializes via p_cmd_list (FIFO); we mirror with gattc_list so the
     * EVT can recover the caller's params. Append before submit so the head
     * is set when BTA delivers the cmpl synchronously on error paths. */
    op = gattc_list_node_alloc(GATTC_OP_READ, params);
    if (op == NULL) {
        LOG_ERR("[B]GattcRdOpAllocFail[%u]", conn->handle);
        return -ENOMEM;
    }

    sys_slist_append(&gatt_conn->gattc_list, &op->node);

    conn_id = to_gattc_conn_id(gatt_conn->conn_id);

    if (op->read.params_copy.handle_count == 0) {
        LOG_INF("[B]RdByTypeReq[0x%04x]",
                BT_UUID_16(op->read.params_copy.by_uuid.uuid)->val);

        bt_le_bluedroid_gatt_uuid_convert(op->read.params_copy.by_uuid.uuid, &uuid);

        BTA_GATTC_Read_by_type(conn_id,
                               op->read.params_copy.by_uuid.start_handle,
                               op->read.params_copy.by_uuid.end_handle, &uuid,
                               BTA_GATT_AUTH_REQ_NONE);
    } else {
        LOG_INF("[B]RdReq[%u][%u]",
                op->read.params_copy.single.handle,
                op->read.params_copy.single.offset);

        BTA_GATTC_ReadCharacteristic(conn_id,
                                     op->read.params_copy.single.handle,
                                     BTA_GATT_AUTH_REQ_NONE);
    }

    return 0;
}

int bt_le_bluedroid_gattc_write(struct bt_conn *conn, struct bt_gatt_write_params *params)
{
    struct gatt_conn *gatt_conn;
    struct gattc_list_node *op;
    uint16_t conn_id;

    LOG_DBG("[B]GattcWr[%u]", conn->handle);

    /* bta_gattc_write memcpy's into a stack tGATT_CL_COMPLETE sized
     * GATT_MAX_ATTR_LEN, with no length check of its own */
    if (params->length > BTA_GATT_MAX_ATTR_LEN) {
        LOG_ERR("[B]GattcWrValTooBig[%u]", params->length);
        return -EMSGSIZE;
    }

    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn->handle);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]NoConnInfo[%u]", conn->handle);
        return -ENOTCONN;
    }

    op = gattc_list_node_alloc(GATTC_OP_WRITE, params);
    if (op == NULL) {
        LOG_ERR("[B]GattcWrOpAllocFail[%u]", conn->handle);
        return -ENOMEM;
    }

    sys_slist_append(&gatt_conn->gattc_list, &op->node);

    conn_id = to_gattc_conn_id(gatt_conn->conn_id);

    BTA_GATTC_WriteCharValue(conn_id, params->handle, BTA_GATTC_TYPE_WRITE,
                             params->length, (void *)params->data,
                             BTA_GATT_AUTH_REQ_NONE);

    return 0;
}

int bt_le_bluedroid_gattc_write_without_rsp(struct bt_conn *conn, uint16_t handle,
                                            const void *data, uint16_t length)
{
    struct gatt_conn *gatt_conn;
    tBTA_GATT_UNFMT write = {0};
    uint16_t conn_id;

    LOG_DBG("[B]GattcWrCmd[%u][%u][%u]", conn->handle, handle, length);

    /* Same BTU stack-overflow hazard as gattc_write */
    if (length > BTA_GATT_MAX_ATTR_LEN) {
        LOG_ERR("[B]GattcWrCmdValTooBig[%u]", length);
        return -EMSGSIZE;
    }

    /* Mirror sibling GATT ops: refuse to forward doomed writes after
     * disconnect cleared the gatt_conn slot (bt_conn->state may briefly
     * still look CONNECTED during the teardown race). */
    gatt_conn = bt_le_bluedroid_find_gatt_conn_with_handle(conn->handle);
    if (gatt_conn == NULL) {
        LOG_ERR("[B]NoConnInfo[%u]", conn->handle);
        return -ENOTCONN;
    }

    conn_id = to_gattc_conn_id(gatt_conn->conn_id);

    write.len = length;
    write.p_value = (uint8_t *)data;

    /* Route WRITE_NO_RSP through BTA_GATTC_WriteCharDescr so its completion
     * arrives as BTA_GATTC_WRITE_DESCR_EVT (ignored) instead of
     * BTA_GATTC_WRITE_CHAR_EVT: both BTA entry points send the identical ATT
     * Write Command and differ only in p_buf->cmpl_evt. This avoids queuing a
     * marker in gattc_list that a silent BTA drop (queue full / OOM) would
     * orphan and later let consume a bt_gatt_write() completion on the same
     * handle.
     *
     * TODO: BTA_GATTC_WriteCharDescr is void and silently drops the cmd on
     * osi_malloc failure. NimBLE returns the host status here, so the API
     * contract documents -ENOMEM as reachable, but this path can never
     * report it. Acceptable today because write_without_rsp is wire-level
     * best-effort anyway; revisit if BTA gains a status-returning variant. */
    BTA_GATTC_WriteCharDescr(conn_id, handle, BTA_GATTC_TYPE_WRITE_NO_RSP,
                             &write, BTA_GATT_AUTH_REQ_NONE);

    return 0;
}

int bt_le_bluedroid_gattc_write_ccc(struct bt_conn *conn, struct bt_gatt_subscribe_params *params)
{
    uint8_t peer_bda[BT_ADDR_SIZE];
    tBTA_GATT_UNFMT write = {0};
    tBTA_GATT_STATUS status;
    uint16_t chrc_handle;
    uint16_t conn_id;

    if (!gatt_conn_id_lookup(conn->handle, &conn_id)) {
        LOG_INF("[B]NoConnInfo[%u]", conn->handle);
        return -ENOTCONN;
    }

    conn_id = to_gattc_conn_id(conn_id);

    chrc_handle = params->value_handle;

    /* Unsubscribe path: caller (bt_gatt_unsubscribe) forces params->value to
     * 0x0000. BTA's notif_reg[] is a purely local routing table — Dereg only
     * clears our callback slot for (bda, handle); a not-found error here
     * (BTA_GATT_ERROR) just means the slot was already gone, e.g.:
     *   - disconnect cleanup wiped notif_reg before the host caught up;
     *   - a previous unsubscribe already ran;
     *   - BTA bookkeeping diverged from ours for any reason.
     * It does NOT mean the CCC write to the peer can be skipped: the peer
     * still needs CCC=0 to stop notifications on the wire, and the upper
     * layer needs success so it removes the node from its subscription
     * list — otherwise the node is stuck forever.
     */
    bt_le_addr_copy(peer_bda, conn->le.dst.a.val);

    status = BTA_GATTC_DeregisterForNotifications(gattc_if, peer_bda, chrc_handle);
    if (status != BTA_GATT_OK) {
        LOG_WRN("[B]DeregNtfFail[%u][%u][%d]", chrc_handle, params->ccc_handle, status);
    }

    write.len = sizeof(params->value);
    write.p_value = (uint8_t *)&params->value;

    BTA_GATTC_WriteCharDescr(conn_id, params->ccc_handle, BTA_GATTC_TYPE_WRITE,
                             &write, BTA_GATT_AUTH_REQ_NONE);

    return 0;
}

int bt_le_bluedroid_gatt_init(void)
{
    gatt_shutting_down = false;
    k_sem_create(&gatts_sem);
    k_sem_create(&gattc_sem);

    /* Threading: gatts_app_cb / gattc_app_cb run in BTU (BTA dispatches
     * inline, no BTC hop). BTU is shared with classic BT, so handlers only
     * marshal the event (calloc + memcpy) and post to the ISO task — heavy
     * work stays off BTU. Classic BT is unaffected: GATT is LE-only, no
     * shared BTA module or BTC path.
     *
     * BTU task (single task) layout:
     *   ├─ HCI event dispatch     classic + LE
     *   ├─ BTM  ble_*, btm_*      LE
     *   ├─ BTM  btm_acl_*, sec    classic + LE
     *   ├─ BTA_AV/AG/SPP…         classic
     *   ├─ BTA_GATTS/GATTC        LE (iso)
     *   ├─ BTA_DM                 classic + LE
     *   └─ btc_transfer_context   classic app cb hops to BTC task here
     */

    /* Runtime init (not static) so the UUID is restored across a deinit/init
     * cycle; static init runs only once at boot. */
    gatts_app_uuid = (tBT_UUID){
        .len = LEN_UUID_128,
        .uu.uuid128 = { [0 ... 15] = GATTS_APP_UUID_BYTE },
    };

    k_sem_reset(&gatts_sem);
    BTA_GATTS_AppRegister(&gatts_app_uuid, gatts_app_cb);

    if (k_sem_take(&gatts_sem, K_SEM_SHORT) || gatts_sem.result) {
        LOG_ERR("[B]GattsRegFail");
        return -1;
    }

    gattc_app_uuid = (tBT_UUID){
        .len = LEN_UUID_128,
        .uu.uuid128 = { [0 ... 15] = GATTC_APP_UUID_BYTE },
    };

    k_sem_reset(&gattc_sem);
    BTA_GATTC_AppRegister(&gattc_app_uuid, gattc_app_cb);

    if (k_sem_take(&gattc_sem, K_SEM_SHORT) || gattc_sem.result) {
        LOG_ERR("[B]GattcRegFail");
        return -1;
    }

    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        reset_gatt_conn(&gatt_conns[i]);
    }

    return 0;
}

void bt_le_bluedroid_gatt_deinit(void)
{
    /* Must precede the deregisters: it is what makes the event callbacks drop
     * everything BTA still delivers for this registration. */
    gatt_shutting_down = true;

    if (gattc_if != 0) {
        BTA_GATTC_AppDeregister(gattc_if);
        gattc_if = 0;
    }

    if (gatts_if != 0) {
        BTA_GATTS_AppDeregister(gatts_if);
        gatts_if = 0;
    }

    /* Free any operation nodes still queued on per-conn lists (gattc_list,
     * gatts_list, gatts_notify_list). Mirrors the reset in init so an
     * init/deinit/re-init cycle doesn't accumulate leaks. */
    for (size_t i = 0; i < ARRAY_SIZE(gatt_conns); i++) {
        reset_gatt_conn(&gatt_conns[i]);
    }

    k_sem_delete(&gattc_sem);
    k_sem_delete(&gatts_sem);
}
