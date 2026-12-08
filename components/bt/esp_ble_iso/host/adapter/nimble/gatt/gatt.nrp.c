/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <zephyr/autoconf.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/common/bt_str.h>

#include <../host/conn_internal.h>

#include "host/ble_hs.h"
#include "host/ble_att.h"
#include "host/ble_gatt.h"
#include "host/ble_hs_mbuf.h"

#include "common/host.h"

#include "nimble/hs_error.h"

LOG_MODULE_REGISTER(ISO_NGRP, CONFIG_BT_ISO_LOG_LEVEL);

struct gatt_nrp_node {
    uint8_t type;

    union {
        struct {
            struct bt_gatt_read_params *params;
            /* read_by_uuid is multi-event (one per matching attr + EDONE);
             * cb may return BT_GATT_ITER_STOP early, after which we must
             * not invoke it again for trailing events on this procedure. */
            bool iter_stopped;
        } read_by_uuid;

        struct {
            struct bt_gatt_read_params *params;
            /* Same multi-event story as read_by_uuid; per-fragment events
             * may precede EDONE and the cb may STOP early. */
            bool iter_stopped;
        } read_long;

        struct {
            struct bt_gatt_read_params params_copy;
            struct bt_gatt_read_params *params;
        } read_single;

        struct {
            struct bt_gatt_write_params *params;
            /* Heap copy of params->data captured at insert time. Callers may pass
             * a pointer to a stack-allocated buffer (e.g. NET_BUF_SIMPLE_DEFINE
             * inside a helper that returns immediately after bt_gatt_write); when
             * the request gets queued behind another in-flight GATT op, the
             * caller's buffer is gone by the time we re-dispatch. Hold our own
             * copy and dispatch from it. NULL when length == 0. */
            uint8_t *data_copy;
        } write_req;

        struct {
            struct bt_gatt_subscribe_params *params;
        } subscribe;

        struct {
            /* Deep-copied at insert: callers may reuse the params slot or
             * pass stack-backed data while we are queued/in-flight. */
            struct bt_gatt_indicate_params *params;
            struct bt_gatt_indicate_params params_copy;
            uint8_t *data_copy;
            /* Resolved characteristic value handle passed to
             * ble_gatts_indicate_custom() and echoed in NOTIFY_TX. */
            uint16_t val_handle;
        } indicate;
    };

    sys_snode_t node;
};

static BT_ISO_EXT_RAM_BSS_ATTR struct gatt_nrp {
    uint16_t conn_handle;
    bool link_lost;

    sys_slist_t list;   /* List of GATT need response pdu (e.g., read req, write req, indication, etc.) */
} gatt_nrp[CONFIG_BT_MAX_CONN];

/* All NRP read callbacks run serialized on the NimBLE host task under
 * host_mutex. NimBLE rejects L2CAP SDU > ATT MTU (max BLE_ATT_MTU_MAX),
 * so a single read response value is at most BLE_ATT_MTU_MAX - 1 bytes. */
static BT_ISO_EXT_RAM_BSS_ATTR uint8_t nrp_read_flat_buf[BLE_ATT_MTU_MAX];

/* Tracks an active ble_gatts_indicate_custom() call on the current task so
 * its synchronous failure NOTIFY_TX is dropped at the post boundary rather
 * than misattributed to another queued indication. */
static struct {
    TaskHandle_t task;
    uint16_t conn_handle;
    uint16_t attr_handle;
} nrp_ind_sync_ctx;

static struct gatt_nrp *gatt_nrp_find(uint16_t conn_handle);

static const void *gattc_nrp_mbuf_flatten(const struct os_mbuf *om, uint16_t *out_len)
{
    uint16_t total = OS_MBUF_PKTLEN(om);

    if (om->om_len == total) {
        *out_len = total;
        return om->om_data;
    }

    if (total > sizeof(nrp_read_flat_buf)) {
        LOG_WRN("[N]GattcNrpRdTrunc[%u][%u]", total, (unsigned)sizeof(nrp_read_flat_buf));
        total = sizeof(nrp_read_flat_buf);
    }

    os_mbuf_copydata(om, 0, total, nrp_read_flat_buf);
    *out_len = total;

    return nrp_read_flat_buf;
}

bool bt_le_nimble_gatts_nrp_indicate_skip(uint16_t conn_handle,
                                          uint16_t attr_handle,
                                          int status)
{
    if (status == 0) {
        return false;
    }

    return __atomic_load_n(&nrp_ind_sync_ctx.task, __ATOMIC_ACQUIRE) ==
           xTaskGetCurrentTaskHandle() &&
           nrp_ind_sync_ctx.conn_handle == conn_handle &&
           nrp_ind_sync_ctx.attr_handle == attr_handle;
}

static struct gatt_nrp_node *gatt_nrp_head_peek(uint16_t conn_handle,
                                                struct gatt_nrp **out_nrp)
{
    struct gatt_nrp *nrp;
    sys_snode_t *node;

    nrp = gatt_nrp_find(conn_handle);
    if (out_nrp != NULL) {
        *out_nrp = nrp;
    }

    if (nrp == NULL) {
        return NULL;
    }

    node = sys_slist_peek_head(&nrp->list);
    if (node == NULL) {
        return NULL;
    }

    return CONTAINER_OF(node, struct gatt_nrp_node, node);
}

static int gattc_nrp_read_by_uuid_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          struct ble_gatt_attr *attr,
                                          void *arg)
{
    struct bt_gatt_read_params *read_params;
    struct gatt_nrp_node *nrp_node;
    struct gatt_nrp *nrp;
    struct bt_conn *conn;
    bool iter_stopped;
    int rc = 0;

    read_params = arg;
    BT_LE_ASSERT(read_params);
    BT_LE_ASSERT(read_params->func);
    BT_LE_ASSERT(read_params->handle_count == 0);
    BT_LE_ASSERT(read_params->by_uuid.uuid);
    BT_LE_ASSERT(read_params->by_uuid.uuid->type == BT_UUID_TYPE_16);

    LOG_DBG("[N]GattcNrpRdByUuidCb[%u][%04x][%s]",
            conn_handle, error->status, bt_uuid_str(read_params->by_uuid.uuid));

    bt_le_host_lock();

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[N]GattcNrpRdByUuidNotConn[%u][%u]", conn_handle, BT_CONN_STATE_GET(conn));
        rc = -ENOTCONN;
        goto end;
    }

    /* Peek (don't pop) the in-flight head; READ_BY_UUID delivers per-attr
     * events followed by EDONE, so the head must survive across events.
     * It is removed only on terminal status (EDONE / error) below. */
    nrp_node = gatt_nrp_head_peek(conn->handle, &nrp);
    if (nrp_node == NULL) {
        LOG_WRN("[N]GattcNrpRdByUuidNoHead[%u]", conn_handle);
        goto end;
    }

    if (nrp_node->type != GATTC_NRP_READ_BY_UUID ||
            nrp_node->read_by_uuid.params != read_params) {
        LOG_WRN("[N]GattcNrpRdByUuidMismatch[%u][%u]", conn_handle, nrp_node->type);
        goto end;
    }

    iter_stopped = nrp_node->read_by_uuid.iter_stopped;

    switch (error->status) {
    case 0: {
        uint16_t data_len;
        const void *data;

        BT_LE_ASSERT(attr);
        BT_LE_ASSERT(attr->om);

        data = gattc_nrp_mbuf_flatten(attr->om, &data_len);

        LOG_DBG("[N]GattcNrpHdl[%u][%u][%u]Len[%u]",
                attr->handle, read_params->by_uuid.start_handle,
                read_params->by_uuid.end_handle, data_len);

        if (read_params->by_uuid.start_handle == BT_ATT_FIRST_ATTRIBUTE_HANDLE) {
            read_params->by_uuid.start_handle = attr->handle;
        }

        if (!iter_stopped) {
            if (read_params->func(conn, 0, read_params, data, data_len) == BT_GATT_ITER_STOP) {
                nrp_node->read_by_uuid.iter_stopped = true;
            }
        }
        break;
    }

    case BLE_HS_EDONE:
        /* Remove and dispatch next before invoking func so a re-entrant
         * request cannot see the completed head or jump ahead of queued ops. */
        bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_BY_UUID, read_params, 0);
        if (!iter_stopped) {
            read_params->func(conn, 0, read_params, NULL, 0);
        }
        break;

    default:
        LOG_WRN("[N]GattcNrpStatus[%04x]", error->status);

        if (error->status == BLE_HS_ENOTCONN) {
            /* Link is down: report in-flight head first (FIFO, matching Zephyr
             * att_reset) before draining queued ops; link_lost rejects inserts. */
            nrp->link_lost = true;

            if (!iter_stopped) {
                read_params->func(conn, BT_ATT_ERR_UNLIKELY, read_params, NULL, 0);
            }
            bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_BY_UUID, read_params, 0);
        } else {
            /* Link is up: remove and dispatch next before func (re-entrancy). */
            bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_BY_UUID, read_params, 0);
            if (!iter_stopped) {
                read_params->func(conn, nimble_att_err(error->status), read_params, NULL, 0);
            }
        }

        rc = error->status;
        break;
    }

end:
    bt_le_host_unlock();

    return rc;
}

static int gattc_nrp_read_long_cb_safe(uint16_t conn_handle,
                                       const struct ble_gatt_error *error,
                                       struct ble_gatt_attr *attr,
                                       void *arg)
{
    struct bt_gatt_read_params *read_params;
    struct gatt_nrp_node *nrp_node;
    struct gatt_nrp *nrp;
    struct bt_conn *conn;
    bool iter_stopped;
    int rc = 0;

    read_params = arg;
    BT_LE_ASSERT(read_params);
    BT_LE_ASSERT(read_params->func);
    BT_LE_ASSERT(read_params->handle_count == 1);
    BT_LE_ASSERT(read_params->single.offset != 0);

    LOG_DBG("[N]GattcNrpRdLongCb[%u][%04x]", conn_handle, error->status);

    bt_le_host_lock();

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[N]GattcNrpRdLongNotConn[%u][%u]", conn_handle, BT_CONN_STATE_GET(conn));
        rc = -ENOTCONN;
        goto end;
    }

    /* Peek (don't pop) — per-fragment events may precede EDONE; head is
     * removed only on terminal status below. */
    nrp_node = gatt_nrp_head_peek(conn->handle, &nrp);
    if (nrp_node == NULL) {
        LOG_WRN("[N]GattcNrpRdLongNoHead[%u]", conn_handle);
        goto end;
    }

    if (nrp_node->type != GATTC_NRP_READ_LONG ||
            nrp_node->read_long.params != read_params) {
        LOG_WRN("[N]GattcNrpRdLongMismatch[%u][%u]", conn_handle, nrp_node->type);
        goto end;
    }

    iter_stopped = nrp_node->read_long.iter_stopped;

    switch (error->status) {
    case 0: {
        const void *data;
        uint16_t data_len;

        BT_LE_ASSERT(attr);
        BT_LE_ASSERT(attr->om);

        data = gattc_nrp_mbuf_flatten(attr->om, &data_len);

        LOG_DBG("[N]GattcNrpHdl[%u][%u]Offset[%u]Len[%u]",
                attr->handle, read_params->single.handle, attr->offset, data_len);

        if (!iter_stopped) {
            if (read_params->func(conn, 0, read_params, data, data_len) == BT_GATT_ITER_STOP) {
                nrp_node->read_long.iter_stopped = true;
            }
        }
        break;
    }

    case BLE_HS_EDONE:
        /* Remove and dispatch next before invoking func (re-entrancy). */
        bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_LONG, read_params, 0);
        if (!iter_stopped) {
            read_params->func(conn, 0, read_params, NULL, 0);
        }
        break;

    default:
        LOG_WRN("[N]GattcNrpStatus[%04x]", error->status);

        if (error->status == BLE_HS_ENOTCONN) {
            /* Link is down: report in-flight head first (FIFO, matching Zephyr
             * att_reset) before draining queued ops; link_lost rejects inserts. */
            nrp->link_lost = true;

            if (!iter_stopped) {
                read_params->func(conn, BT_ATT_ERR_UNLIKELY, read_params, NULL, 0);
            }
            bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_LONG, read_params, 0);
        } else {
            /* Link is up: remove and dispatch next before func (re-entrancy). */
            bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_LONG, read_params, 0);
            if (!iter_stopped) {
                read_params->func(conn, nimble_att_err(error->status), read_params, NULL, 0);
            }
        }

        rc = error->status;
        break;
    }

end:
    bt_le_host_unlock();

    return rc;
}

static int gattc_nrp_read_single_cb_safe(uint16_t conn_handle,
                                         const struct ble_gatt_error *error,
                                         struct ble_gatt_attr *attr,
                                         void *arg)
{
    struct bt_gatt_read_params *original;
    struct gatt_nrp_node *nrp_node;
    bt_gatt_read_func_t func;
    struct gatt_nrp *nrp;
    struct bt_conn *conn;
    int rc = 0;

    LOG_DBG("[N]GattcNrpRdSingleCb[%u][%04x]", conn_handle, error->status);

    bt_le_host_lock();

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[N]GattcNrpRdSingleNotConn[%u][%u]", conn_handle, BT_CONN_STATE_GET(conn));
        rc = -ENOTCONN;
        goto end;
    }

    /* Validate under host_mutex before dereferencing arg (which points into
     * nrp_node->read_single.params_copy and may have been freed on disconnect). */
    nrp_node = gatt_nrp_head_peek(conn->handle, &nrp);
    if (nrp_node == NULL) {
        LOG_WRN("[N]GattcNrpRdSingleNoHead[%u]", conn_handle);
        goto end;
    }

    if (nrp_node->type != GATTC_NRP_READ_SINGLE ||
            &nrp_node->read_single.params_copy != arg) {
        LOG_WRN("[N]GattcNrpRdSingleMismatch[%u][%u]", conn_handle, nrp_node->type);
        goto end;
    }

    original = nrp_node->read_single.params;
    func = nrp_node->read_single.params_copy.func;

    BT_LE_ASSERT(func);
    BT_LE_ASSERT(nrp_node->read_single.params_copy.handle_count == 1);
    BT_LE_ASSERT(nrp_node->read_single.params_copy.single.offset == 0);

    if (error->status == BLE_HS_ENOTCONN) {
        /* Link is down: report in-flight head first (FIFO, matching Zephyr
         * att_reset) before draining queued ops; link_lost rejects inserts. */
        LOG_WRN("[N]GattcNrpStatus[%04x]", error->status);
        nrp->link_lost = true;

        func(conn, BT_ATT_ERR_UNLIKELY, original, NULL, 0);

        bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_SINGLE, original, 0);

        rc = error->status;
        goto end;
    }

    /* Link is up: remove and dispatch next before func (re-entrancy); frees
     * nrp_node (and params_copy), while func and original are locals. */
    bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_READ_SINGLE, original, 0);

    switch (error->status) {
    case 0: {
        const void *data;
        uint16_t data_len;

        BT_LE_ASSERT(attr);
        BT_LE_ASSERT(attr->om);

        data = gattc_nrp_mbuf_flatten(attr->om, &data_len);

        LOG_DBG("[N]GattcNrpHdl[%u][%u]Len[%u]",
                attr->handle, original->single.handle, data_len);

        if (func(conn, 0, original, data, data_len) == BT_GATT_ITER_CONTINUE) {
            func(conn, 0, original, NULL, 0);
        }
        break;
    }

    case BLE_HS_EDONE:
        func(conn, 0, original, NULL, 0);
        break;

    default:
        LOG_WRN("[N]GattcNrpStatus[%04x]", error->status);

        func(conn, nimble_att_err(error->status), original, NULL, 0);

        rc = error->status;
        break;
    }

end:
    bt_le_host_unlock();

    return rc;
}

static int gattc_nrp_read(struct bt_conn *conn, struct bt_gatt_read_params *params)
{
    int rc;

    LOG_DBG("[N]GattcNrpRd[%u][%u]", conn->handle, params->handle_count);

    if (params->handle_count == 0) {
        LOG_DBG("[N]GattcNrpByUuid[%u][%u][%s]",
                params->by_uuid.start_handle, params->by_uuid.end_handle,
                bt_uuid_str(params->by_uuid.uuid));

        ble_uuid16_t uuid = {
            .u.type = BLE_UUID_TYPE_16,
            .value = BT_UUID_16(params->by_uuid.uuid)->val,
        };

        rc = ble_gattc_read_by_uuid(conn->handle,
                                    params->by_uuid.start_handle,
                                    params->by_uuid.end_handle,
                                    &uuid.u,
                                    gattc_nrp_read_by_uuid_cb_safe,
                                    params);
        if (rc) {
            LOG_ERR("[N]GattcNrpRdByUuidFail[%d]", rc);
        }
    } else if (params->single.offset) {
        LOG_DBG("[N]GattcNrpLong[%u][%u]", params->single.handle, params->single.offset);

        rc = ble_gattc_read_long(conn->handle,
                                 params->single.handle,
                                 params->single.offset,
                                 gattc_nrp_read_long_cb_safe,
                                 params);
        if (rc) {
            LOG_ERR("[N]GattcNrpRdLongFail[%d]", rc);
        }
    } else {
        LOG_DBG("[N]GattcNrpSingle[%u]", params->single.handle);

        rc = ble_gattc_read(conn->handle,
                            params->single.handle,
                            gattc_nrp_read_single_cb_safe,
                            params);
        if (rc) {
            LOG_ERR("[N]GattcNrpRdFail[%d]", rc);
        }
    }

    return rc;
}

static int gattc_nrp_write_cb_safe(uint16_t conn_handle,
                                   const struct ble_gatt_error *error,
                                   struct ble_gatt_attr *attr,
                                   void *arg)
{
    struct bt_gatt_write_params *write_params = arg;
    struct gatt_nrp_node *nrp_node;
    struct gatt_nrp *nrp;
    struct bt_conn *conn;
    int rc = 0;

    LOG_DBG("[N]GattcNrpWrCb[%u][%04x]", conn_handle, error->status);

    bt_le_host_lock();

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[N]GattcNrpWrNotConn[%u][%u]", conn_handle, BT_CONN_STATE_GET(conn));
        rc = -ENOTCONN;
        goto end;
    }

    /* Peek and match the in-flight head before removing; ignores late/stale
     * callbacks after disconnect. */
    nrp_node = gatt_nrp_head_peek(conn->handle, &nrp);
    if (nrp_node == NULL) {
        LOG_WRN("[N]GattcNrpWrNoHead[%u]", conn_handle);
        goto end;
    }

    if (nrp_node->type != GATTC_NRP_WRITE_REQ ||
            nrp_node->write_req.params != write_params) {
        LOG_WRN("[N]GattcNrpWrMismatch[%u][%u]", conn_handle, nrp_node->type);
        goto end;
    }

    BT_LE_ASSERT(write_params);
    BT_LE_ASSERT(write_params->func);

    if (error->status == BLE_HS_ENOTCONN) {
        /* Link is down: report in-flight head first (FIFO, matching Zephyr
         * att_reset) before draining queued ops; link_lost rejects inserts. */
        LOG_WRN("[N]GattcNrpStatus[%04x]", error->status);
        nrp->link_lost = true;

        write_params->func(conn, BT_ATT_ERR_UNLIKELY, write_params);

        bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_WRITE_REQ, write_params, 0);

        rc = error->status;
        goto end;
    }

    /* Link is up: remove and dispatch next before write_params->func so a
     * re-entrant request cannot jump ahead of queued ops. */
    bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_WRITE_REQ, write_params, 0);

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(attr);
        LOG_DBG("[N]GattcNrpHdl[%u][%u]", attr->handle, write_params->handle);

        write_params->func(conn, 0, write_params);
        break;

    case BLE_HS_EDONE:
        /* Note: for sending write request, the EDONE status will not be reported. */
        break;

    default:
        LOG_WRN("[N]GattcNrpStatus[%04x]", error->status);

        write_params->func(conn, nimble_att_err(error->status), write_params);

        rc = error->status;
        break;
    }

end:
    bt_le_host_unlock();

    return rc;
}

static int gattc_nrp_write(struct bt_conn *conn, struct bt_gatt_write_params *params,
                           const uint8_t *data, uint16_t length)
{
    int rc;

    LOG_DBG("[N]GattcNrpWr[%u][%u][%u]",
            conn->handle, params->handle, length);

    rc = ble_gattc_write_flat(conn->handle,
                              params->handle,
                              data,
                              length,
                              gattc_nrp_write_cb_safe,
                              params);
    if (rc) {
        LOG_ERR("[N]GattcNrpWrFlatFail[%d]", rc);
    }

    return rc;
}

static int gattc_nrp_subscribe_cb_safe(uint16_t conn_handle,
                                       const struct ble_gatt_error *error,
                                       struct ble_gatt_attr *attr,
                                       void *arg)
{
    struct bt_gatt_subscribe_params *sub_params = arg;
    struct gatt_nrp_node *nrp_node;
    struct gatt_nrp *nrp;
    struct bt_conn *conn;
    int rc = 0;

    LOG_DBG("[N]GattcNrpSubCb[%u][%04x]", conn_handle, error->status);

    bt_le_host_lock();

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[N]GattcNrpSubNotConn[%u][%u]", conn_handle, BT_CONN_STATE_GET(conn));
        rc = -ENOTCONN;
        goto end;
    }

    /* Peek and match the in-flight head before removing; ignores late/stale
     * callbacks after disconnect. */
    nrp_node = gatt_nrp_head_peek(conn->handle, &nrp);
    if (nrp_node == NULL) {
        LOG_WRN("[N]GattcNrpSubNoHead[%u]", conn_handle);
        goto end;
    }

    if (nrp_node->type != GATTC_NRP_SUBSCRIBE ||
            nrp_node->subscribe.params != sub_params) {
        LOG_WRN("[N]GattcNrpSubMismatch[%u][%u]", conn_handle, nrp_node->type);
        goto end;
    }

    BT_LE_ASSERT(sub_params);

    if (error->status == BLE_HS_ENOTCONN) {
        nrp->link_lost = true;
    }

    /* Should be invoked here */
    bt_le_nimble_gatt_nrp_remove(conn, GATTC_NRP_SUBSCRIBE, sub_params, 0);

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(attr);
        LOG_DBG("[N]GattcNrpHdl[%u]", attr->handle);
        /* bt_gatt_subscribe() already invoked sub_params->subscribe(). */
        break;

    case BLE_HS_EDONE:
        break;

    default:
        LOG_WRN("[N]GattcNrpStatus[%04x]", error->status);

        /* The CCC was not turned on, so let the next subscribe write it again */
        if (sub_params->value != 0) {
            bt_le_nimble_gattc_db_ccc_disabled(conn_handle, sub_params->ccc_handle);
        }

        rc = error->status;
        break;
    }

end:
    bt_le_host_unlock();

    return rc;
}

static int gattc_nrp_subscribe(struct bt_conn *conn, struct bt_gatt_subscribe_params *params)
{
    int rc;

    LOG_DBG("[N]GattcNrpSub[%u][%u][%04x]",
            conn->handle, params->ccc_handle, params->value);

    rc = ble_gattc_write_flat(conn->handle,
                              params->ccc_handle,
                              &params->value,
                              sizeof(params->value),
                              gattc_nrp_subscribe_cb_safe,
                              params);
    if (rc && rc != BLE_HS_ENOTCONN) {
        LOG_ERR("[N]GattcNrpSubFail[%d]", rc);
    }

    return rc;
}

void bt_le_nimble_gatts_nrp_indicate_cb(uint16_t conn_handle,
                                        uint16_t attr_handle,
                                        int status)
{
    struct gatt_nrp_node *nrp_node;
    struct gatt_nrp *nrp;
    struct bt_conn *conn;
    uint8_t err;

    LOG_DBG("[N]GattsNrpIndCb[%u][%u][%d]", conn_handle, attr_handle, status);

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[N]GattsNrpIndNotConn[%u][%u]", conn_handle, BT_CONN_STATE_GET(conn));
        return;
    }

    switch (status) {
    case 0:
        return;

    case BLE_HS_EDONE:
        break;

    default:
        LOG_WRN("[N]GattsNrpIndCbStatus[%d]", status);
        break;
    }

    /* Peek and match type + val_handle so unrelated app service indications
     * or late events are ignored without touching the queue. */
    nrp_node = gatt_nrp_head_peek(conn->handle, &nrp);
    if (nrp_node == NULL) {
        LOG_WRN("[N]GattsNrpIndNoHead[%u][%u]", conn_handle, attr_handle);
        return;
    }

    if (nrp_node->type != GATTS_NRP_INDICATE ||
            nrp_node->indicate.val_handle != attr_handle) {
        LOG_WRN("[N]GattsNrpIndMismatch[%u][%u][%u][%u]",
                conn_handle, nrp_node->type, attr_handle,
                nrp_node->type == GATTS_NRP_INDICATE ? nrp_node->indicate.val_handle : 0);
        return;
    }

    if (status == BLE_HS_ENOTCONN) {
        nrp->link_lost = true;
    }

    /* EDONE = peer confirmed -> success; other non-zero -> ATT code or UNLIKELY. */
    err = (status == BLE_HS_EDONE) ? 0 : nimble_att_err(status);

    bt_le_nimble_gatt_nrp_remove(conn, GATTS_NRP_INDICATE, nrp_node->indicate.params, err);
}

static int gatts_nrp_indicate(struct bt_conn *conn, struct gatt_nrp_node *nrp_node)
{
    struct bt_gatt_indicate_params *params;
    struct notify_data data = {0};
    struct os_mbuf *om = NULL;
    int rc;

    BT_LE_ASSERT(conn && nrp_node);

    params = nrp_node->indicate.params;
    BT_LE_ASSERT(params && params->attr);

    /* 0-length indications are valid (spec); ble_hs_mbuf_from_flat accepts
     * (NULL, 0). But (NULL, len>0) would manifest as a misleading -ENOMEM,
     * so catch the programmer error here as a defense-in-depth guard.
     */
    BT_LE_ASSERT(params->len == 0 || params->data != NULL);

    data.attr = params->attr;
    data.handle = bt_gatt_attr_get_handle(data.attr);

    LOG_DBG("[N]GattsNrpInd[%u][%u]", conn->handle, data.handle);

    /* Lookup UUID if it was given */
    if (params->uuid) {
        if (bt_gatts_find_attr_by_uuid(&data, params->uuid) == false) {
            return -ENOENT;
        }

        params->attr = data.attr;
    } else {
        if (data.handle == 0) {
            LOG_WRN("[N]GattsNrpDataHdlZero");
            return -ENOENT;
        }
    }

    /* Check if attribute is a characteristic then adjust the handle */
    if (bt_uuid_cmp(data.attr->uuid, BT_UUID_GATT_CHRC) == 0) {
        struct bt_gatt_chrc *chrc;

        BT_LE_ASSERT(data.attr->user_data);
        chrc = data.attr->user_data;

        if ((chrc->properties & BT_GATT_CHRC_INDICATE) == 0) {
            LOG_WRN("[N]GattsNrpIndNotSupp[%u][%02x]", data.handle, chrc->properties);
            return -EINVAL;
        }

        data.handle = bt_gatt_attr_value_handle(data.attr);

        LOG_INF("[N]GattsNrpDataHdl[%u][%u]", data.attr->handle, data.handle);
    }

    om = ble_hs_mbuf_from_flat(params->data, params->len);
    if (om == NULL) {
        LOG_ERR("[N]GattsNrpNoMemForInd[%u]", params->len);
        return -ENOMEM;
    }

    nrp_node->indicate.val_handle = data.handle;

    /* Mark current task/handles so synchronous failure NOTIFY_TX emitted
     * inside ble_gatts_indicate_custom() is dropped at the post boundary. */
    nrp_ind_sync_ctx.conn_handle = conn->handle;
    nrp_ind_sync_ctx.attr_handle = data.handle;
    __atomic_store_n(&nrp_ind_sync_ctx.task, xTaskGetCurrentTaskHandle(), __ATOMIC_RELEASE);

    rc = ble_gatts_indicate_custom(conn->handle, data.handle, om);

    __atomic_store_n(&nrp_ind_sync_ctx.task, NULL, __ATOMIC_RELEASE);

    if (rc) {
        LOG_ERR("[N]GattsNrpIndCustomFail[%d]", rc);
    }

    return rc;
}

static struct gatt_nrp *gatt_nrp_add(uint16_t conn_handle)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_nrp); i++) {
        if (gatt_nrp[i].conn_handle == UINT16_MAX) {
            gatt_nrp[i].conn_handle = conn_handle;
            gatt_nrp[i].link_lost = false;
            sys_slist_init(&gatt_nrp[i].list);

            return &gatt_nrp[i];
        }
    }

    LOG_ERR("[N]GattNrpNoFreeGattNrp[%u]", conn_handle);
    return NULL;
}

static struct gatt_nrp *gatt_nrp_find(uint16_t conn_handle)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_nrp); i++) {
        if (gatt_nrp[i].conn_handle == conn_handle) {
            LOG_DBG("[N]GattNrpFound[%u]", conn_handle);
            return &gatt_nrp[i];
        }
    }

    return NULL;
}

static void gatt_nrp_del(struct gatt_nrp *nrp)
{
    struct gatt_nrp_node *nrp_head;
    sys_snode_t *node;

    BT_LE_ASSERT(nrp);

    while (1) {
        node = sys_slist_get(&nrp->list);
        if (node == NULL) {
            break;
        }

        nrp_head = CONTAINER_OF(node, struct gatt_nrp_node, node);

        LOG_DBG("[N]GattNrpFree[%p]", nrp_head);

        if (nrp_head->type == GATTC_NRP_WRITE_REQ) {
            free(nrp_head->write_req.data_copy);
        } else if (nrp_head->type == GATTS_NRP_INDICATE) {
            free(nrp_head->indicate.data_copy);
        }
        free(nrp_head);
    }

    nrp->conn_handle = UINT16_MAX;
    nrp->link_lost = false;
}

static int gatt_nrp_insert(struct bt_conn *conn, uint8_t type, void *params)
{
    struct gatt_nrp_node *nrp_node;
    struct gatt_nrp *nrp;
    int rc = 0;

    LOG_DBG("[N]GattNrpInsert[%u][%u]", conn->handle, type);

    if (bt_le_host_is_stopping()) {
        LOG_WRN("[N]GattNrpHostStopping[%u][%u]", conn->handle, type);
        return -ESHUTDOWN;
    }

    nrp = gatt_nrp_find(conn->handle);
    if (nrp == NULL) {
        nrp = gatt_nrp_add(conn->handle);
    }

    if (nrp == NULL) {
        return -ENOMEM;
    }

    if (nrp->link_lost) {
        LOG_INF("[N]GattNrpLinkLost[%u][%u]", conn->handle, type);
        return -ENOTCONN;
    }

    nrp_node = bt_le_ext_calloc(1, sizeof(*nrp_node));
    BT_LE_ASSERT(nrp_node);

    nrp_node->type = type;

    switch (type) {
    case GATTC_NRP_READ_BY_UUID:
        nrp_node->read_by_uuid.params = params;
        break;
    case GATTC_NRP_READ_LONG:
        nrp_node->read_long.params = params;
        break;
    case GATTC_NRP_READ_SINGLE:
        nrp_node->read_single.params_copy = *(struct bt_gatt_read_params *)params;
        nrp_node->read_single.params = params;
        break;
    case GATTC_NRP_WRITE_REQ: {
        struct bt_gatt_write_params *wp = params;
        nrp_node->write_req.params = wp;
        nrp_node->write_req.data_copy = NULL;
        if (wp->length > 0) {
            BT_LE_ASSERT(wp->data);
            nrp_node->write_req.data_copy = bt_le_ext_malloc(wp->length);
            if (nrp_node->write_req.data_copy == NULL) {
                LOG_ERR("[N]GattNrpWrDataAllocFail[%u]", wp->length);
                free(nrp_node);
                return -ENOMEM;
            }

            memcpy(nrp_node->write_req.data_copy, wp->data, wp->length);
        }
        break;
    }
    case GATTC_NRP_SUBSCRIBE:
        nrp_node->subscribe.params = params;
        break;
    case GATTS_NRP_INDICATE: {
        struct bt_gatt_indicate_params *ip = params;

        nrp_node->indicate.params_copy = *ip;
        nrp_node->indicate.data_copy = NULL;
        if (ip->len > 0) {
            BT_LE_ASSERT(ip->data);
            nrp_node->indicate.data_copy = bt_le_ext_malloc(ip->len);
            if (nrp_node->indicate.data_copy == NULL) {
                LOG_ERR("[N]GattNrpIndDataAllocFail[%u]", ip->len);
                free(nrp_node);
                return -ENOMEM;
            }

            memcpy(nrp_node->indicate.data_copy, ip->data, ip->len);
        }
        nrp_node->indicate.params_copy.data = nrp_node->indicate.data_copy;
        nrp_node->indicate.params = &nrp_node->indicate.params_copy;
        break;
    }
    default:
        BT_LE_ASSERT(0);
    }

    if (sys_slist_is_empty(&nrp->list)) {
        LOG_DBG("[N]GattNrpListEmpty");

        if (type == GATTC_NRP_READ_BY_UUID ||
                type == GATTC_NRP_READ_LONG) {
            rc = gattc_nrp_read(conn, params);
        } else if (type == GATTC_NRP_READ_SINGLE) {
            rc = gattc_nrp_read(conn, &nrp_node->read_single.params_copy);
        } else if (type == GATTC_NRP_WRITE_REQ) {
            rc = gattc_nrp_write(conn, params,
                                 nrp_node->write_req.data_copy,
                                 ((struct bt_gatt_write_params *)params)->length);
        } else if (type == GATTC_NRP_SUBSCRIBE) {
            rc = gattc_nrp_subscribe(conn, params);
        } else if (type == GATTS_NRP_INDICATE) {
            rc = gatts_nrp_indicate(conn, nrp_node);
        }
    } else {
        LOG_DBG("[N]GattNrpListNotEmpty");
        rc = 0;
    }

    if (rc == 0) {
        LOG_DBG("[N]GattNrpAppend[%p]", nrp_node);
        sys_slist_append(&nrp->list, &nrp_node->node);
    } else {
        if (rc == BLE_HS_ENOTCONN) {
            nrp->link_lost = true;
        } else {
            LOG_ERR("[N]GattNrpInsertFail[%d]", rc);
        }
        if (type == GATTC_NRP_WRITE_REQ) {
            free(nrp_node->write_req.data_copy);
        } else if (type == GATTS_NRP_INDICATE) {
            free(nrp_node->indicate.data_copy);
        }
        free(nrp_node);
    }

    return rc;
}

static int gatts_nrp_indicate_insert(struct bt_conn *conn, struct bt_gatt_indicate_params *params)
{
    struct bt_conn *conns;
    uint8_t conns_count;
    int rc = 0;

    LOG_DBG("[N]GattsNrpIndInsert[%p]", conn);

    if (conn) {
        return gatt_nrp_insert(conn, GATTS_NRP_INDICATE, params);
    }

    bt_conn_get_acl_conns(&conns, &conns_count);

    for (size_t i = 0; i < conns_count; i++) {
        LOG_DBG("[N]GattsNrpConn[%u][%u][%u]", i, conns[i].handle, conns[i].state);

        if (conns[i].state == BT_CONN_CONNECTED) {
            rc = gatt_nrp_insert(&conns[i], GATTS_NRP_INDICATE, params);
            if (rc) {
                return rc;
            }
        }
    }

    return 0;
}

int bt_le_nimble_gatt_nrp_insert(struct bt_conn *conn, uint8_t type, void *params)
{
    int rc;
    if (type == GATTS_NRP_INDICATE) {
        rc = gatts_nrp_indicate_insert(conn, params);
    } else {
        rc = gatt_nrp_insert(conn, type, params);
    }

    return nimble_err_to_errno(rc);
}

/* Complete an unlinked queued NRP node with BT_ATT_ERR_UNLIKELY and release it.
 * Caller must have already removed nrp_head from nrp->list so any re-entrant
 * call from the app callback observes consistent queue state. */
static void gatt_nrp_node_fail_and_free(struct bt_conn *conn,
                                        struct gatt_nrp_node *nrp_head)
{
    switch (nrp_head->type) {
    case GATTC_NRP_READ_BY_UUID:
        BT_LE_ASSERT(nrp_head->read_by_uuid.params->func);
        nrp_head->read_by_uuid.params->func(conn, BT_ATT_ERR_UNLIKELY,
                                            nrp_head->read_by_uuid.params, NULL, 0);
        break;
    case GATTC_NRP_READ_LONG:
        BT_LE_ASSERT(nrp_head->read_long.params->func);
        nrp_head->read_long.params->func(conn, BT_ATT_ERR_UNLIKELY,
                                         nrp_head->read_long.params, NULL, 0);
        break;
    case GATTC_NRP_READ_SINGLE:
        BT_LE_ASSERT(nrp_head->read_single.params_copy.func);
        nrp_head->read_single.params_copy.func(conn, BT_ATT_ERR_UNLIKELY,
                                               nrp_head->read_single.params, NULL, 0);
        break;
    case GATTC_NRP_WRITE_REQ:
        BT_LE_ASSERT(nrp_head->write_req.params->func);
        nrp_head->write_req.params->func(conn, BT_ATT_ERR_UNLIKELY,
                                         nrp_head->write_req.params);
        free(nrp_head->write_req.data_copy);
        break;
    case GATTC_NRP_SUBSCRIBE:
        if (nrp_head->subscribe.params->value != 0) {
            bt_le_nimble_gattc_db_ccc_disabled(conn->handle,
                                               nrp_head->subscribe.params->ccc_handle);
        }
        break;
    case GATTS_NRP_INDICATE:
        BT_LE_ASSERT(nrp_head->indicate.params->func);
        nrp_head->indicate.params->func(conn, nrp_head->indicate.params,
                                        BT_ATT_ERR_UNLIKELY);
        free(nrp_head->indicate.data_copy);
        break;
    default:
        BT_LE_ASSERT(0);
        break;
    }

    LOG_DBG("[N]GattNrpFree[%p]", nrp_head);
    free(nrp_head);
}

int bt_le_nimble_gatt_nrp_remove(struct bt_conn *conn, uint8_t type, void *params, uint8_t err)
{
    struct gatt_nrp_node *ind_head = NULL;
    struct gatt_nrp_node *nrp_head;
    struct gatt_nrp *nrp;
    sys_snode_t *node;
    bool head_match;
    int rc = 0;

    LOG_DBG("[N]GattNrpRemove[%u][%u]", conn->handle, type);

    /* Peek first so a mismatched caller leaves the real in-flight head intact. */
    nrp_head = gatt_nrp_head_peek(conn->handle, &nrp);
    if (nrp_head == NULL) {
        if (nrp == NULL) {
            LOG_ERR("[N]GattNrpNotFound[%u]", conn->handle);
            return -ENODEV;
        }

        LOG_WRN("[N]GattNrpRemoveEmpty[%u][%u]", conn->handle, type);
        return -ENOENT;
    }

    if (nrp_head->type != type) {
        LOG_WRN("[N]GattNrpRemoveTypeMismatch[%u][%u][%u]",
                conn->handle, nrp_head->type, type);
        return -ENOENT;
    }

    switch (type) {
    case GATTC_NRP_READ_BY_UUID:
        head_match = (nrp_head->read_by_uuid.params == params);
        break;
    case GATTC_NRP_READ_LONG:
        head_match = (nrp_head->read_long.params == params);
        break;
    case GATTC_NRP_READ_SINGLE:
        head_match = (nrp_head->read_single.params == params);
        break;
    case GATTC_NRP_WRITE_REQ:
        head_match = (nrp_head->write_req.params == params);
        break;
    case GATTC_NRP_SUBSCRIBE:
        head_match = (nrp_head->subscribe.params == params);
        break;
    case GATTS_NRP_INDICATE:
        head_match = (nrp_head->indicate.params == params);
        break;
    default:
        BT_LE_ASSERT(0);
        return -EINVAL;
    }

    if (!head_match) {
        LOG_WRN("[N]GattNrpRemoveParamsMismatch[%u][%u]", conn->handle, type);
        return -ENOENT;
    }

    /* Pop the matched head from the queue. */
    (void)sys_slist_get(&nrp->list);

    if (type == GATTS_NRP_INDICATE) {
        BT_LE_ASSERT(nrp_head->indicate.params);
        if (nrp->link_lost) {
            /* Link is down: invoke head callback before draining queued nodes
             * to preserve FIFO order; link_lost rejects any re-entrant insert. */
            nrp_head->indicate.params->func(conn, nrp_head->indicate.params, err);

            free(nrp_head->indicate.data_copy);
            LOG_DBG("[N]GattNrpFree[%p]", nrp_head);
            free(nrp_head);
        } else {
            /* Defer callback until after the next queued op is dispatched so a
             * re-entrant bt_gatt_indicate() cannot jump ahead of queued ops. */
            ind_head = nrp_head;
        }
    } else {
        if (type == GATTC_NRP_WRITE_REQ) {
            free(nrp_head->write_req.data_copy);
            nrp_head->write_req.data_copy = NULL;
        }

        LOG_DBG("[N]GattNrpFree[%p]", nrp_head);
        free(nrp_head);
    }

    while (!sys_slist_is_empty(&nrp->list)) {
        if (nrp->link_lost) {
            /* Link is already broken: do not submit new procs to NimBLE (they
             * would dangle for the 30s ATT timeout). Drain with UNLIKELY. */
            node = sys_slist_get(&nrp->list);
            nrp_head = CONTAINER_OF(node, struct gatt_nrp_node, node);

            gatt_nrp_node_fail_and_free(conn, nrp_head);
            continue;
        }

        /* Peek the next queued node and dispatch it to NimBLE. */
        node = sys_slist_peek_head(&nrp->list);
        nrp_head = CONTAINER_OF(node, struct gatt_nrp_node, node);

        if (nrp_head->type == GATTC_NRP_READ_BY_UUID) {
            rc = gattc_nrp_read(conn, nrp_head->read_by_uuid.params);
            if (rc) {
                LOG_ERR("[N]GattcNrpRdByUuidFail[%d]", rc);
            }
        } else if (nrp_head->type == GATTC_NRP_READ_LONG) {
            rc = gattc_nrp_read(conn, nrp_head->read_long.params);
            if (rc) {
                LOG_ERR("[N]GattcNrpRdLongFail[%d]", rc);
            }
        } else if (nrp_head->type == GATTC_NRP_READ_SINGLE) {
            rc = gattc_nrp_read(conn, &nrp_head->read_single.params_copy);
            if (rc) {
                LOG_ERR("[N]GattcNrpRdSingleFail[%d]", rc);
            }
        } else if (nrp_head->type == GATTC_NRP_WRITE_REQ) {
            rc = gattc_nrp_write(conn, nrp_head->write_req.params,
                                 nrp_head->write_req.data_copy,
                                 nrp_head->write_req.params->length);
            if (rc) {
                LOG_ERR("[N]GattcNrpWrFail[%d]", rc);
            }
        } else if (nrp_head->type == GATTC_NRP_SUBSCRIBE) {
            rc = gattc_nrp_subscribe(conn, nrp_head->subscribe.params);
            if (rc) {
                LOG_ERR("[N]GattcNrpSubFail[%d]", rc);
            }
        } else if (nrp_head->type == GATTS_NRP_INDICATE) {
            rc = gatts_nrp_indicate(conn, nrp_head);
            if (rc) {
                LOG_ERR("[N]GattsNrpIndFail[%d]", rc);
            }
        }

        if (rc == 0) {
            LOG_DBG("[N]GattNrpOnGoing[%p]", nrp_head);
            break;
        }

        if (rc == BLE_HS_ENOTCONN) {
            nrp->link_lost = true;
        }

        /* Unlink before invoking the failure callback so any re-entrant call
         * sees the failed op already removed. If the queue is now empty, break
         * after the callback so a newly-inserted (already-dispatched) op is not
         * dispatched a second time. */
        (void)sys_slist_get(&nrp->list);
        {
            bool more = !sys_slist_is_empty(&nrp->list);

            gatt_nrp_node_fail_and_free(conn, nrp_head);
            if (!more) {
                break;
            }
        }
    }

    if (ind_head != NULL) {
        ind_head->indicate.params->func(conn, ind_head->indicate.params, err);

        free(ind_head->indicate.data_copy);
        LOG_DBG("[N]GattNrpFree[%p]", ind_head);
        free(ind_head);
    }

    return 0;
}

void bt_le_nimble_gatt_nrp_clear(uint16_t conn_handle)
{
    struct gatt_nrp *nrp;

    LOG_DBG("[N]GattNrpClear[%u]", conn_handle);

    nrp = gatt_nrp_find(conn_handle);
    if (nrp == NULL) {
        return;
    }

    gatt_nrp_del(nrp);
}

size_t bt_le_nimble_gatt_nrp_report_busy(void)
{
    size_t busy = 0;

    for (size_t i = 0; i < ARRAY_SIZE(gatt_nrp); i++) {
        if (gatt_nrp[i].conn_handle != UINT16_MAX &&
                !sys_slist_is_empty(&gatt_nrp[i].list)) {
            LOG_ERR("DeinitBusyGattNrp[%u][conn=%u]", i, gatt_nrp[i].conn_handle);
            busy++;
        }
    }

    return busy;
}

/* Runtime init (not static): .bss array (PSRAM-eligible) that a deinit/init
 * cycle must restart all-free (UINT16_MAX, since conn_handle 0 is valid). */
void bt_le_nimble_gatt_nrp_init(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_nrp); i++) {
        gatt_nrp[i].conn_handle = UINT16_MAX;
        gatt_nrp[i].link_lost = false;
        sys_slist_init(&gatt_nrp[i].list);
    }
}

/* Free each slot's queued NRP nodes on deinit (mirrors bt_le_nimble_gattc_db_deinit);
 * gatt_nrp_del is a safe no-op on an already-free slot. */
void bt_le_nimble_gatt_nrp_deinit(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(gatt_nrp); i++) {
        gatt_nrp_del(&gatt_nrp[i]);
    }
}
