/*
 * SPDX-FileCopyrightText: 2015-2016 Intel Corporation
 * SPDX-FileCopyrightText: 2023 Nordic Semiconductor ASA
 * SPDX-FileContributor: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/autoconf.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/common/bt_str.h>

#include <../host/conn_internal.h>
#include <../host/hci_core.h>

#include "common/host.h"

LOG_MODULE_REGISTER(ISO_GATT, CONFIG_BT_ISO_LOG_LEVEL);

static BT_ISO_EXT_RAM_BSS_ATTR sys_slist_t gatt_db;

static BT_ISO_EXT_RAM_BSS_ATTR struct gattc_sub subscriptions[CONFIG_BT_MAX_CONN];

/* Each CCC descriptor's cfg is a heap pool (depth BT_GATT_CCC_MAX = bonded peers +
 * active conn), allocated here at registration; freed in gatts_free_svc_ccc_cfg. */
_LIB_ONLY
static int gatts_alloc_svc_ccc_cfg(struct bt_gatt_service *svc)
{
    for (size_t i = 0; i < svc->attr_count; i++) {
        const struct bt_gatt_attr *attr = &svc->attrs[i];
        struct bt_gatt_ccc_managed_user_data *ccc;

        if (attr->uuid->type != BT_UUID_TYPE_16 ||
                BT_UUID_16(attr->uuid)->val != BT_UUID_GATT_CCC_VAL) {
            continue;
        }

        ccc = attr->user_data;
        ccc->cfg = bt_le_ext_calloc(BT_GATT_CCC_MAX, sizeof(struct bt_gatt_ccc_cfg));
        if (ccc->cfg == NULL) {
            return -ENOMEM;
        }
        ccc->cfg_count = BT_GATT_CCC_MAX;
    }

    return 0;
}

static void gatts_free_svc_ccc_cfg(struct bt_gatt_service *svc)
{
    if (svc == NULL || svc->attrs == NULL) {
        return;
    }

    for (size_t i = 0; i < svc->attr_count; i++) {
        const struct bt_gatt_attr *attr = &svc->attrs[i];
        struct bt_gatt_ccc_managed_user_data *ccc;

        if (attr->uuid == NULL || attr->user_data == NULL ||
                attr->uuid->type != BT_UUID_TYPE_16 ||
                BT_UUID_16(attr->uuid)->val != BT_UUID_GATT_CCC_VAL) {
            continue;
        }

        ccc = attr->user_data;
        if (ccc->cfg != NULL) {
            free(ccc->cfg);
            ccc->cfg = NULL;
        }
        ccc->cfg_count = 0;
        ccc->value = 0;     /* else a re-registered svc keeps the old subscription
                               state and suppresses the next cfg_changed. */
    }
}

_LIB_IDF
int bt_gatt_service_register(struct bt_gatt_service *svc)
{
    const struct bt_uuid_16 *uuid;

    LOG_DBG("GattServiceReg");

    if (svc == NULL) {
        LOG_ERR("GattSvcNull");
        return -EINVAL;
    }

    uuid = svc->attrs[0].user_data;
    BT_LE_ASSERT(uuid);

    LOG_DBG("GattSvc[%04x]", uuid->val);

    if (sys_slist_find(&gatt_db, &svc->node, NULL)) {
        LOG_WRN("GattSvcExist");
        return -EALREADY;
    }

    sys_slist_append(&gatt_db, &svc->node);

    if (gatts_alloc_svc_ccc_cfg(svc) != 0) {
        LOG_ERR("GattSvcCccAllocFail");
        gatts_free_svc_ccc_cfg(svc);
        (void)sys_slist_find_and_remove(&gatt_db, &svc->node);
        return -ENOMEM;
    }

    return 0;
}

_LIB_IDF
int bt_gatt_service_unregister(struct bt_gatt_service *svc)
{
    LOG_DBG("GattServiceUnreg");

    if (svc == NULL) {
        LOG_ERR("GattSvcNull");
        return -EINVAL;
    }

    if (!sys_slist_find_and_remove(&gatt_db, &svc->node)) {
        LOG_ERR("GattSvcNotFound");
        return -ENOENT;
    }

    gatts_free_svc_ccc_cfg(svc);

    return 0;
}

_LIB_ONLY
uint16_t bt_gatt_get_mtu(struct bt_conn *conn)
{
    uint16_t mtu;

    BT_LE_ASSERT(conn);

#if CONFIG_BT_BLUEDROID_ENABLED
    mtu = bt_le_bluedroid_gatt_get_mtu(conn);
#else
    mtu = bt_le_nimble_gatt_get_mtu(conn);
#endif

    LOG_DBG("GattGetMtu[%u]", mtu);

    return mtu;
}

_LIB_ONLY
size_t bt_eatt_count(struct bt_conn *conn)
{
    return 0;
}

_IDF_ONLY
struct bt_gatt_attr *bt_gatts_find_attr_by_handle(uint16_t handle)
{
    struct bt_gatt_service *svc = NULL;
    struct bt_gatt_attr *attr = NULL;

    LOG_DBG("GattsFindAttrByHdl[%u]", handle);

    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        for (size_t i = 0; i < svc->attr_count; i++) {
            if (svc->attrs[i].handle == handle) {
                attr = &svc->attrs[i];
                break;
            }
        }
        if (attr != NULL) {
            break;
        }
    }

    return attr;
}

_IDF_ONLY
uint16_t bt_gatt_attr_get_handle(const struct bt_gatt_attr *attr)
{
    uint16_t handle = 0;

    if (attr && attr->handle) {
        handle = attr->handle;
    }

    LOG_DBG("GattAttrGetHdl[%u]", handle);

    return handle;
}

_LIB_IDF
uint16_t bt_gatt_attr_value_handle(const struct bt_gatt_attr *attr)
{
    uint16_t handle = 0;

    /* Note:
     * This function is used to get the handle of the
     * characteristic value descriptor.
     * Currently this function is only used by TMAP.
     */

    if (attr) {
        LOG_DBG("GattAttrValHdlUuid[%s]", attr->uuid ? bt_uuid_str(attr->uuid) : "Null");

        if (attr->uuid == NULL) {
            handle = (attr->handle + 1);
        } else {
            if (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CHRC) == 0) {
                struct bt_gatt_chrc *chrc = attr->user_data;

                BT_LE_ASSERT(chrc);
                handle = chrc->value_handle;

                if (handle == 0) {
                    /* Fall back to Zephyr value handle policy */
                    handle = bt_gatt_attr_get_handle(attr) + 1;
                    LOG_INF("GattAttrValHdlNew[%u]", handle);
                }
            }
        }
    }

    LOG_DBG("GattAttrValHdl[%u]", handle);

    return handle;
}

static uint8_t find_next(const struct bt_gatt_attr *attr,
                         uint16_t handle, void *user_data)
{
    struct bt_gatt_attr **next = user_data;

    LOG_DBG("FindNext");

    *next = (struct bt_gatt_attr *)attr;

    return BT_GATT_ITER_STOP;
}

_IDF_ONLY
struct bt_gatt_attr *bt_gatt_attr_next(const struct bt_gatt_attr *attr)
{
    struct bt_gatt_attr *next = NULL;
    uint16_t handle;

    LOG_DBG("GattAttrNext");

    BT_LE_ASSERT(attr);

    handle = bt_gatt_attr_get_handle(attr);
    if (handle == 0U || handle == UINT16_MAX) {
        return NULL;
    }

    bt_gatt_foreach_attr(handle + 1, handle + 1, find_next, &next);

    return next;
}

static uint8_t gatt_foreach_iter(const struct bt_gatt_attr *attr,
                                 uint16_t handle,
                                 uint16_t start_handle,
                                 uint16_t end_handle,
                                 const struct bt_uuid *uuid,
                                 const void *attr_data,
                                 uint16_t *num_matches,
                                 bt_gatt_attr_func_t func,
                                 void *user_data)
{
    uint8_t result;

    /* LOG_DBG("GattForeachIter[%u][%u][%u]", handle, start_handle, end_handle); */

    /* Continue if over the requested range (stop is not suitable for our Hosts) */
    if (handle > end_handle) {
        return BT_GATT_ITER_CONTINUE;
    }

    /* Check if attribute handle is within range */
    if (handle < start_handle) {
        return BT_GATT_ITER_CONTINUE;
    }

    /* Match attribute UUID if set */
    if (uuid && bt_uuid_cmp(uuid, attr->uuid)) {
        /* LOG_DBG("MismatchUuid[%s][%s]", bt_uuid_str(uuid), bt_uuid_str(attr->uuid)); */
        return BT_GATT_ITER_CONTINUE;
    }

    /* Match attribute user_data if set */
    if (attr_data && attr_data != attr->user_data) {
        LOG_DBG("GattForeachIterSkipData");
        return BT_GATT_ITER_CONTINUE;
    }

    *num_matches -= 1;

    result = func(attr, handle, user_data);

    if (*num_matches == 0) {
        LOG_DBG("GattForeachIterNumMatchesZero");
        return BT_GATT_ITER_STOP;
    }

    LOG_DBG("GattForeachIter%s", result == BT_GATT_ITER_CONTINUE ? "Cont" : "Stop");
    return result;
}

static void foreach_attr_type_dyndb(uint16_t start_handle,
                                    uint16_t end_handle,
                                    const struct bt_uuid *uuid,
                                    const void *attr_data,
                                    uint16_t num_matches,
                                    bt_gatt_attr_func_t func,
                                    void *user_data)
{
    struct bt_gatt_service *svc;

    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        /* gatt_db is stored in registration order (not sorted by handle), so
         * upstream Zephyr's next->attrs[0].handle <= start_handle skip is not
         * safe here and is intentionally omitted. */

        for (size_t i = 0; i < svc->attr_count; i++) {
            struct bt_gatt_attr *attr = &svc->attrs[i];

            BT_LE_ASSERT(attr->uuid);

            if (gatt_foreach_iter(attr, attr->handle,
                                  start_handle,
                                  end_handle,
                                  uuid, attr_data,
                                  &num_matches,
                                  func, user_data) == BT_GATT_ITER_STOP) {
                return;
            }
        }
    }
}

_LIB_IDF
void bt_gatt_foreach_attr_type(uint16_t start_handle,
                               uint16_t end_handle,
                               const struct bt_uuid *uuid,
                               const void *attr_data,
                               uint16_t num_matches,
                               bt_gatt_attr_func_t func,
                               void *user_data)
{
    LOG_DBG("GattForeachAttrType[%u][%u][%u]", start_handle, end_handle, num_matches);

    if (num_matches == 0) {
        num_matches = UINT16_MAX;
    }

    /* Iterate over dynamic db */
    foreach_attr_type_dyndb(start_handle, end_handle, uuid, attr_data,
                            num_matches, func, user_data);
}

static uint8_t match_uuid(const struct bt_gatt_attr *attr, uint16_t handle, void *user_data)
{
    struct notify_data *data = user_data;

    LOG_DBG("MatchUuid[%u]", handle);

    data->attr = attr;
    data->handle = handle;

    return BT_GATT_ITER_STOP;
}

_IDF_ONLY
bool bt_gatts_find_attr_by_uuid(struct notify_data *found, const struct bt_uuid *uuid)
{
    LOG_DBG("GattsFindAttrByUuid[%u][%s]", found->handle, bt_uuid_str(uuid));

    found->attr = NULL;

    bt_gatt_foreach_attr_type(found->handle, 0xffff, uuid, NULL, 1, match_uuid, found);

    if (found->attr) {
        LOG_DBG("GattsFindAttrByUuidFound");
    } else {
        LOG_WRN("GattsFindAttrByUuidNotFound");
    }

    return (found->attr ? true : false);
}

static struct bt_gatt_attr *gatt_find_in_owning_svc(const struct bt_gatt_attr *attr,
                                                    uint16_t attr_count,
                                                    const struct bt_uuid *uuid)
{
    struct bt_gatt_service *svc;

    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        if (svc->attrs == NULL) {
            continue;
        }

        for (size_t idx = 0; idx < svc->attr_count; idx++) {
            if (&svc->attrs[idx] != attr) {
                continue;
            }

            size_t limit = (attr_count > 0U)
                           ? MIN(svc->attr_count, idx + (size_t)attr_count)
                           : svc->attr_count;

            for (size_t i = idx; i < limit; i++) {
                if (svc->attrs[i].uuid != NULL &&
                        bt_uuid_cmp(svc->attrs[i].uuid, uuid) == 0) {
                    return &svc->attrs[i];
                }
            }

            return NULL;
        }
    }

    return NULL;
}

_LIB_IDF
struct bt_gatt_attr *bt_gatt_find_by_uuid(const struct bt_gatt_attr *attr,
                                          uint16_t attr_count,
                                          const struct bt_uuid *uuid)
{
    struct bt_gatt_attr *found = NULL;
    uint16_t start_handle;
    uint16_t end_handle;

    if (uuid == NULL) {
        return NULL;
    }

    /* Search the owning registered service only when bounded by attr_count,
     * or before NimBLE assigns handles (attr->handle == 0). */
    if (attr != NULL && (attr_count > 0U || attr->handle == 0U)) {
        return gatt_find_in_owning_svc(attr, attr_count, uuid);
    }

    start_handle = attr ? attr->handle : 0x0001U;
    end_handle = 0xffffU;

    LOG_DBG("GattFindByUuid[%u][%u]", start_handle, end_handle);

    bt_gatt_foreach_attr_type(start_handle, end_handle, uuid,
                              NULL, 1, find_next, &found);

    return found;
}

_LIB_IDF
ssize_t bt_gatt_attr_read(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                          void *buf, uint16_t buf_len, uint16_t offset,
                          const void *value, uint16_t value_len)
{
    BT_LE_ASSERT(buf);

    LOG_DBG("GattAttrRd[%u][%u][%u]", buf_len, offset, value_len);

    if (offset > value_len) {
        LOG_ERR("GattAttrRdTooLargeOffset[%u][%u]", offset, value_len);
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }

#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gatts_attr_read(conn, attr, buf, buf_len,
                                           offset, value, value_len);
#else
    return bt_le_nimble_gatts_attr_read(conn, attr, buf, buf_len,
                                        offset, value, value_len);
#endif
}

/* Adapter security hook for the read-security gate when the ACL slot has not
 * reached the required level yet (closes the encryption vs queued
 * security-change race without mutating conn->encrypt/sec_level, which would
 * suppress pairing_complete).
 *
 * Asymmetric by host:
 *   - Bluedroid reads the monotone BTU BTM snapshot cached on gatt_conn
 *     (BTM_GetSecurityFlagsByTransport is BTU-thread-only).
 *   - NimBLE queries ble_gap_conn_find() live (lock order: host_lock ->
 *     ble_hs_lock; NimBLE callbacks never hold ble_hs_lock). */
static bt_security_t gatts_conn_live_sec_level(const struct bt_conn *conn)
{
#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gatt_get_sec_level(conn);
#else
    return bt_le_nimble_gap_get_sec_level(conn->handle);
#endif
}

/* Whether conn meets the security that perm asks for. Masked by the caller to its read
 * or write bits, as Zephyr's bt_gatt_check_perm(). LE Secure Connections is not tracked
 * per link here, so LESC takes L4, the only level that implies it. */
static bool gatts_sec_is_sufficient(const struct bt_conn *conn, uint16_t perm)
{
    bt_security_t sec = BT_SECURITY_L1;

    if (perm & (BT_GATT_PERM_READ_LESC | BT_GATT_PERM_WRITE_LESC)) {
        sec = BT_SECURITY_L4;
    } else if (perm & (BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN)) {
        sec = BT_SECURITY_L3;
    } else if (perm & (BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT)) {
        sec = BT_SECURITY_L2;
    }

    /* Fast path: check ACL slot first so normal encrypted links avoid taking
     * NimBLE's ble_hs_lock or reading the bond store on every notification. */
    if (sec == BT_SECURITY_L1 || (conn->encrypt && conn->sec_level >= sec)) {
        return true;
    }

    return gatts_conn_live_sec_level(conn) >= sec;
}

/* Neither stack checks this before sending; Zephyr's gatt_notify()/gatt_indicate() do.
 * A value that needs security to be read is not sent over a link that could not read it,
 * whatever BT_LE_GATT_NOTIFY_IGNORE_CCC says. */
static bool gatts_value_is_readable(const struct bt_conn *conn,
                                    const struct bt_gatt_attr *attr)
{
    /* Unresolved: the adapter rejects it. */
    if (attr == NULL || attr->uuid == NULL) {
        return true;
    }

    /* A characteristic declaration stands for its value. */
    if (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CHRC) == 0) {
        attr = bt_gatt_attr_next(attr);
        if (attr == NULL) {
            return true;
        }
    }

    return gatts_sec_is_sufficient(conn, attr->perm & (BT_GATT_PERM_READ_ENCRYPT |
                                                       BT_GATT_PERM_READ_AUTHEN |
                                                       BT_GATT_PERM_READ_LESC));
}

static int gatts_notify_conn(struct bt_conn *conn, struct bt_gatt_notify_params *params)
{
    int err;

#if CONFIG_BT_BLUEDROID_ENABLED
    err = bt_le_bluedroid_gatts_notify(conn, params);
#else
    err = bt_le_nimble_gatts_notify(conn, params);
#endif

    /* Sync notify: the stack has taken the PDU, so complete it here */
    if (err == 0 && params->func != NULL) {
        params->func(conn, params->user_data);
    }

    return err;
}

/* Neither stack checks the CCC before sending (NimBLE ble_gatts_notify_custom does not
 * either). With BT_LE_GATT_NOTIFY_IGNORE_CCC set to 0 this does what Zephyr's host does:
 * only subscribed clients get the value. Otherwise every connected client does.
 */
static bool gatts_notify_subscribed(struct bt_conn *conn,
                                    const struct bt_gatt_attr *attr)
{
#if BT_LE_GATT_NOTIFY_IGNORE_CCC
    /* The CCC may not survive a restart, see common/gatt.h */
    ARG_UNUSED(conn);
    ARG_UNUSED(attr);

    return true;
#else /* BT_LE_GATT_NOTIFY_IGNORE_CCC */
    /* Let the adapter report an attribute it cannot resolve either */
    if (attr == NULL || attr->uuid == NULL) {
        return true;
    }

    return bt_gatt_is_subscribed(conn, attr, BT_GATT_CCC_NOTIFY);
#endif /* BT_LE_GATT_NOTIFY_IGNORE_CCC */
}

/* Caller must hold bt_le_host_lock(). */
_LIB_ONLY
int bt_gatt_notify_cb(struct bt_conn *conn, struct bt_gatt_notify_params *params)
{
    const struct bt_gatt_attr *attr;
    struct bt_conn *conns;
    uint8_t conns_count;
    int ret;
    int err;

    BT_LE_ASSERT(params);

    LOG_DBG("GattNtfCb[%u]", params->len);

    attr = params->attr;
    if (params->uuid != NULL) {
        attr = bt_gatt_find_by_uuid(params->attr, 0, params->uuid);
    }

    if (conn != NULL) {
        if (conn->state != BT_CONN_CONNECTED) {
            LOG_ERR("GattNtfNotConn[%u][%u]", conn->handle, conn->state);
            return -ENOTCONN;
        }

        if (!gatts_value_is_readable(conn, attr)) {
            LOG_DBG("GattNtfSecLow[%u][%u]", conn->handle, conn->sec_level);
            return -EPERM;
        }

        if (!gatts_notify_subscribed(conn, attr)) {
            LOG_DBG("GattNtfNotSub[%u]", conn->handle);
            return -EINVAL;
        }

        return gatts_notify_conn(conn, params);
    }

    /* Same result as Zephyr: -ENOTCONN when no connected client gets the value */
    ret = -ENOTCONN;

    bt_conn_get_acl_conns(&conns, &conns_count);

    for (size_t i = 0; i < conns_count; i++) {
        if (conns[i].state != BT_CONN_CONNECTED ||
                !gatts_value_is_readable(&conns[i], attr) ||
                !gatts_notify_subscribed(&conns[i], attr)) {
            continue;
        }

        err = gatts_notify_conn(&conns[i], params);
        if (err == -ENOTCONN) {
            /* Link already down at the stack, but its disconnect event is still queued;
             * stopping here would drop the value for the clients after it
             */
            continue;
        }

        ret = err;
        if (err != 0) {
            break;
        }
    }

    return ret;
}

static int gatts_indicate_conn(struct bt_conn *conn, struct bt_gatt_indicate_params *params)
{
#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gatts_indicate(conn, params);
#else
    return bt_le_nimble_gatts_indicate(conn, params);
#endif
}

/* Indications always honor the CCC; BT_LE_GATT_NOTIFY_IGNORE_CCC is for notifications. */
static bool gatts_indicate_subscribed(struct bt_conn *conn,
                                      const struct bt_gatt_attr *attr)
{
    if (attr == NULL || attr->uuid == NULL) {
        return false;
    }

    return bt_gatt_is_subscribed(conn, attr, BT_GATT_CCC_INDICATE);
}

/* Caller must hold bt_le_host_lock(). */
_LIB_IDF
int bt_gatt_indicate(struct bt_conn *conn, struct bt_gatt_indicate_params *params)
{
    const struct bt_gatt_attr *attr;
    struct bt_conn *conns;
    uint8_t conns_count;
    int ret;
    int err;

    BT_LE_ASSERT(params);

    if (!params->data ^ !params->len) {
        LOG_ERR("GattIndInvData[%p][%u]", params->data, params->len);
        return -EINVAL;
    }

    attr = params->attr;

    if (params->uuid != NULL) {
        if (params->uuid->type != BT_UUID_TYPE_16) {
            LOG_ERR("GattIndInvUuidType[%u]", params->uuid->type);
            return -ENOTSUP;
        }

        attr = bt_gatt_find_by_uuid(params->attr, 0, params->uuid);
        if (attr == NULL || attr->uuid == NULL) {
            LOG_ERR("GattIndAttrNotFound");
            return -ENOENT;
        }

        /* As in Zephyr, return the resolved attribute in params->attr. */
        params->attr = attr;
    }

    if (attr == NULL || attr->uuid == NULL) {
        LOG_ERR("GattIndInvAttr");
        return -EINVAL;
    }

    if (attr->uuid->type != BT_UUID_TYPE_16) {
        LOG_ERR("GattIndInvUuidType[%u]", attr->uuid->type);
        return -ENOTSUP;
    }

    LOG_DBG("GattInd[%s]", bt_uuid_str(attr->uuid));

    if (conn != NULL) {
        if (conn->state != BT_CONN_CONNECTED) {
            LOG_ERR("GattIndNotConn[%u][%u]", conn->handle, conn->state);
            return -ENOTCONN;
        }

        if (!gatts_value_is_readable(conn, attr)) {
            LOG_DBG("GattIndSecLow[%u][%u]", conn->handle, conn->sec_level);
            return -EPERM;
        }

        if (!gatts_indicate_subscribed(conn, attr)) {
            LOG_DBG("GattIndNotSub[%u]", conn->handle);
            return -EINVAL;
        }

        return gatts_indicate_conn(conn, params);
    }

    /* Same result as Zephyr: -ENOTCONN when no connected client is subscribed. */
    ret = -ENOTCONN;

    bt_conn_get_acl_conns(&conns, &conns_count);

    for (size_t i = 0; i < conns_count; i++) {
        if (conns[i].state != BT_CONN_CONNECTED ||
                !gatts_value_is_readable(&conns[i], attr) ||
                !gatts_indicate_subscribed(&conns[i], attr)) {
            continue;
        }

        err = gatts_indicate_conn(&conns[i], params);
        if (err == -ENOTCONN) {
            continue;
        }

        ret = err;
        if (err != 0) {
            break;
        }
    }

    return ret;
}

_LIB_IDF
ssize_t bt_gatt_attr_read_service(struct bt_conn *conn,
                                  const struct bt_gatt_attr *attr,
                                  void *buf, uint16_t len,
                                  uint16_t offset)
{
    struct bt_uuid *uuid = attr->user_data;

    BT_LE_ASSERT(uuid);

    LOG_DBG("GattAttrRdSvc[%s]", bt_uuid_str(uuid));

    if (uuid->type == BT_UUID_TYPE_16) {
        uint16_t uuid16 = sys_cpu_to_le16(BT_UUID_16(uuid)->val);

        return bt_gatt_attr_read(conn, attr, buf, len, offset, &uuid16, 2);
    }

    /* BT_UUID_TYPE_32 is not expected for service UUIDs in LE Audio */
    BT_LE_ASSERT(uuid->type == BT_UUID_TYPE_128);

    return bt_gatt_attr_read(conn, attr, buf, len, offset, BT_UUID_128(uuid)->val, 16);
}

_LIB_ONLY
ssize_t bt_gatt_attr_read_included(struct bt_conn *conn,
                                   const struct bt_gatt_attr *attr,
                                   void *buf, uint16_t len,
                                   uint16_t offset)
{
    struct bt_gatt_service *svc = NULL;
    struct bt_gatt_attr *incl = NULL;
    struct bt_uuid *uuid = NULL;
    struct gatt_incl pdu = {0};
    uint8_t value_len;
    uint16_t handle;

    incl = attr->user_data;
    BT_LE_ASSERT(incl);
    BT_LE_ASSERT(incl->user_data);

    handle = bt_gatt_attr_get_handle(incl);
    uuid = incl->user_data;

    LOG_DBG("GattAttrRdInc[%u][%u][%u][%s]",
            len, offset, handle, bt_uuid_str(uuid));

    /* first attr points to the start handle */
    pdu.start_handle = sys_cpu_to_le16(handle);
    pdu.end_handle = sys_cpu_to_le16(handle);
    value_len = sizeof(pdu.start_handle) + sizeof(pdu.end_handle);

    /* The Service UUID shall only be present when the UUID is a
     * 16-bit Bluetooth UUID.
     */
    if (uuid->type == BT_UUID_TYPE_16) {
        pdu.uuid16 = sys_cpu_to_le16(BT_UUID_16(uuid)->val);
        value_len += sizeof(pdu.uuid16);
    }

    /* gatt_db is unsorted: take end_handle from the included service itself. */
    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        if (svc->attrs != NULL && svc->attr_count > 0U &&
                (&svc->attrs[0] == incl || (handle != 0U && svc->attrs[0].handle == handle))) {
            pdu.end_handle = sys_cpu_to_le16(svc->attrs[svc->attr_count - 1U].handle);
            break;
        }
    }

    return bt_gatt_attr_read(conn, attr, buf, len, offset, &pdu, value_len);
}

_LIB_IDF
ssize_t bt_gatt_attr_read_chrc(struct bt_conn *conn,
                               const struct bt_gatt_attr *attr,
                               void *buf, uint16_t len,
                               uint16_t offset)
{
    struct bt_gatt_chrc *chrc = attr->user_data;
    struct gatt_chrc pdu;
    uint8_t value_len;

    BT_LE_ASSERT(chrc);
    BT_LE_ASSERT(chrc->uuid);

    pdu.properties = chrc->properties;
    pdu.value_handle = sys_cpu_to_le16(bt_gatt_attr_value_handle(attr));

    LOG_DBG("GattAttrRdChrc[%u][%u][%02x][%u][%s]",
            len, offset, pdu.properties, pdu.value_handle, bt_uuid_str(chrc->uuid));

    value_len = sizeof(pdu.properties) + sizeof(pdu.value_handle);

    if (chrc->uuid->type == BT_UUID_TYPE_16) {
        pdu.uuid16 = sys_cpu_to_le16(BT_UUID_16(chrc->uuid)->val);
        value_len += 2U;
    } else if (chrc->uuid->type == BT_UUID_TYPE_128) {
        memcpy(pdu.uuid, BT_UUID_128(chrc->uuid)->val, 16);
        value_len += 16U;
    } else {
        LOG_ERR("GattAttrRdNotSupUuidType[%u]", chrc->uuid->type);
        return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
    }

    return bt_gatt_attr_read(conn, attr, buf, len, offset, &pdu, value_len);
}

static struct bt_gatt_ccc_cfg *gatts_find_free_ccc_cfg(struct bt_gatt_ccc_managed_user_data *ccc)
{
    for (size_t i = 0; i < ccc->cfg_count; i++) {
        struct bt_gatt_ccc_cfg *cfg = &ccc->cfg[i];

        if (bt_addr_le_eq(&cfg->peer, BT_ADDR_LE_ANY)) {
            LOG_DBG("GattsCccCfgNew[%u]", i);
            return cfg;
        }
    }

    LOG_WRN("GattsCccNoFreeCfg");
    return NULL;
}

static struct bt_gatt_ccc_cfg *gatts_find_ccc_cfg_by_conn(const struct bt_conn *conn,
                                                          struct bt_gatt_ccc_managed_user_data *ccc)
{
    BT_LE_ASSERT(conn);

    for (size_t i = 0; i < ccc->cfg_count; i++) {
        struct bt_gatt_ccc_cfg *cfg = &ccc->cfg[i];

        if (bt_conn_is_peer_addr_le(conn, cfg->id, &cfg->peer)) {
            return cfg;
        }
    }

    return NULL;
}

static struct bt_gatt_ccc_cfg *gatts_find_ccc_cfg_by_addr(const bt_addr_le_t *peer,
                                                          struct bt_gatt_ccc_managed_user_data *ccc)
{
    for (size_t i = 0; i < ccc->cfg_count; i++) {
        struct bt_gatt_ccc_cfg *cfg = &ccc->cfg[i];

        if (bt_addr_le_eq(&cfg->peer, peer)) {
            return cfg;
        }
    }

    return NULL;
}

/* Counted only while the peer is connected over a link meeting this CCC
 * descriptor's own write security (WRITE_ENCRYPT/AUTHEN/LESC), as Zephyr's
 * update_ccc(); a plain READ|WRITE CCC counts on an unencrypted link. See
 * bt_le_acl_conn_security_changed_gatt_listener(). */
static bool gatts_ccc_cfg_is_active(const struct bt_gatt_attr *attr,
                                    const struct bt_gatt_ccc_cfg *cfg)
{
    struct bt_conn *conns;
    uint8_t conns_count;

    if (bt_addr_le_eq(&cfg->peer, BT_ADDR_LE_ANY)) {
        return false;
    }

    bt_conn_get_acl_conns(&conns, &conns_count);

    for (size_t i = 0; i < conns_count; i++) {
        if (conns[i].type == BT_CONN_TYPE_LE &&
                conns[i].state == BT_CONN_CONNECTED &&
                bt_conn_is_peer_addr_le(&conns[i], cfg->id, &cfg->peer)) {
            return gatts_sec_is_sufficient(&conns[i],
                                           attr->perm & (BT_GATT_PERM_WRITE_ENCRYPT |
                                                         BT_GATT_PERM_WRITE_AUTHEN |
                                                         BT_GATT_PERM_WRITE_LESC));
        }
    }

    return false;
}

static void gatts_ccc_changed(const struct bt_gatt_attr *attr,
                              struct bt_gatt_ccc_managed_user_data *ccc)
{
    uint16_t value = 0x0000;

    /* Only aggregate subscriptions of currently connected peers. */
    for (size_t i = 0; i < ccc->cfg_count; i++) {
        if (ccc->cfg[i].value > value &&
                gatts_ccc_cfg_is_active(attr, &ccc->cfg[i])) {
            value = ccc->cfg[i].value;
        }
    }

    /* LOG_DBG("GattsCccChanged[%04x][%04x]", ccc->value, value); */

    if (ccc->value != value) {
        ccc->value = value;
        if (ccc->cfg_changed) {
            ccc->cfg_changed(attr, value);
        }
    }
}

static void gatts_update_ccc_cfg_by_conn(struct bt_conn *conn)
{
    struct bt_gatt_service *svc;

    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        for (size_t i = 0; i < svc->attr_count; i++) {
            const struct bt_gatt_attr *attr = &svc->attrs[i];
            struct bt_gatt_ccc_managed_user_data *ccc;

            if (attr->uuid->type != BT_UUID_TYPE_16 ||
                    BT_UUID_16(attr->uuid)->val != BT_UUID_GATT_CCC_VAL) {
                continue;
            }

            ccc = attr->user_data;
            if (gatts_find_ccc_cfg_by_conn(conn, ccc) != NULL) {
                gatts_ccc_changed(attr, ccc);
            }
        }
    }
}

static void gatts_clear_ccc_cfg(struct bt_gatt_ccc_cfg *cfg)
{
    /* LOG_DBG("GattsClearCccCfg"); */

    bt_addr_le_copy(&cfg->peer, BT_ADDR_LE_ANY);
    cfg->id = 0U;
    cfg->value = 0U;
}

static void gatts_clear_ccc_cfg_by_conn(struct bt_conn *conn)
{
    /* Free this peer's CCC cfg entries. The pool is only BT_GATT_CCC_MAX deep, so a
     * stale entry would starve a later different peer's subscribe (CccNoFreeCfg). */

    struct bt_gatt_service *svc;

    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        for (size_t i = 0; i < svc->attr_count; i++) {
            const struct bt_gatt_attr *attr = &svc->attrs[i];
            struct bt_gatt_ccc_managed_user_data *ccc;
            struct bt_gatt_ccc_cfg *cfg;

            if (attr->uuid->type != BT_UUID_TYPE_16 ||
                    BT_UUID_16(attr->uuid)->val != BT_UUID_GATT_CCC_VAL) {
                continue;
            }

            ccc = attr->user_data;
            cfg = gatts_find_ccc_cfg_by_conn(conn, ccc);
            if (cfg != NULL) {
                gatts_clear_ccc_cfg(cfg);
                gatts_ccc_changed(attr, ccc);
            }
        }
    }
}

static void gatts_clear_ccc_cfg_by_addr(const bt_addr_le_t *peer)
{
    /* Address-keyed twin of gatts_clear_ccc_cfg_by_conn: bond-delete carries only
     * the identity address, with no bt_conn to key on. */

    struct bt_gatt_service *svc;

    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        for (size_t i = 0; i < svc->attr_count; i++) {
            const struct bt_gatt_attr *attr = &svc->attrs[i];
            struct bt_gatt_ccc_managed_user_data *ccc;
            struct bt_gatt_ccc_cfg *cfg;

            if (attr->uuid->type != BT_UUID_TYPE_16 ||
                    BT_UUID_16(attr->uuid)->val != BT_UUID_GATT_CCC_VAL) {
                continue;
            }

            ccc = attr->user_data;
            cfg = gatts_find_ccc_cfg_by_addr(peer, ccc);
            if (cfg != NULL) {
                gatts_clear_ccc_cfg(cfg);
                gatts_ccc_changed(attr, ccc);
            }
        }
    }
}

_LIB_IDF
ssize_t bt_gatt_attr_read_ccc(struct bt_conn *conn,
                              const struct bt_gatt_attr *attr,
                              void *buf, uint16_t len,
                              uint16_t offset)
{
    struct bt_gatt_ccc_managed_user_data *ccc;
    const struct bt_gatt_ccc_cfg *cfg;
    uint16_t value;

    BT_LE_ASSERT(attr);

    ccc = attr->user_data;
    BT_LE_ASSERT(ccc);

    LOG_DBG("GattAttrRdCcc[%u][%u]", len, offset);

    cfg = gatts_find_ccc_cfg_by_conn(conn, ccc);
    if (cfg) {
        value = sys_cpu_to_le16(cfg->value);
    } else {
        /* Default to disable if there is no cfg for the peer */
        value = 0x0000;
    }

    return bt_gatt_attr_read(conn, attr, buf, len, offset, &value, sizeof(value));
}

_LIB_IDF
ssize_t bt_gatt_attr_write_ccc(struct bt_conn *conn,
                               const struct bt_gatt_attr *attr,
                               const void *buf, uint16_t len,
                               uint16_t offset, uint8_t flags)
{
    struct bt_gatt_ccc_managed_user_data *ccc;
    struct bt_gatt_ccc_cfg *cfg;
    bool value_changed;
    bool new_entry;
    uint16_t value;

    BT_LE_ASSERT(attr);

    ccc = attr->user_data;
    BT_LE_ASSERT(ccc);

    LOG_DBG("GattAttrWrCcc[%u][%u][%02x]", len, offset, flags);

    if (offset) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }

    if (len == 0 || len > sizeof(uint16_t)) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
    }

    if (len < sizeof(uint16_t)) {
        value = *(uint8_t *)buf;
    } else {
        value = sys_get_le16(buf);
    }

    new_entry = false;

    cfg = gatts_find_ccc_cfg_by_conn(conn, ccc);
    if (cfg == NULL) {
        /* If there's no existing entry, but the new value is zero,
         * we don't need to do anything, since a disabled CCC is
         * behaviorally the same as no written CCC.
         */
        if (value == 0) {
            LOG_INF("GattAttrWrCccValZero");
            return len;
        }

        cfg = gatts_find_free_ccc_cfg(ccc);
        if (cfg == NULL) {
            return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
        }

        bt_addr_le_copy(&cfg->peer, &conn->le.dst);
        cfg->id = conn->id;

        new_entry = true;
    }

    /* Confirm write if cfg is managed by application */
    if (ccc->cfg_write) {
        ssize_t write = ccc->cfg_write(conn, attr, value);

        LOG_INF("GattAttrWrCccCfgWr[%d]", write);

        if (write < 0) {
            if (new_entry) {
                gatts_clear_ccc_cfg(cfg);
            }
            return write;
        }

        /* Accept size=1 for backwards compatibility */
        if (write != sizeof(value) && write != 1) {
            if (new_entry) {
                gatts_clear_ccc_cfg(cfg);
            }
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
    }

    LOG_DBG("GattAttrWrCccCfg[%u][%04x][%04x]", attr->handle, cfg->value, value);

    value_changed = (cfg->value != value);
    cfg->value = value;

    /* Update cfg if don't match */
    if (cfg->value != ccc->value) {
        gatts_ccc_changed(attr, ccc);
    }

    if (value_changed) {
        /* TBD: ccc store? */
    }

    /* Disabled CCC is the same as no configured CCC, so clear the entry */
    if (value == 0) {
        gatts_clear_ccc_cfg(cfg);
    }

    return len;
}

_LIB_IDF
bool bt_gatt_is_subscribed(struct bt_conn *conn,
                           const struct bt_gatt_attr *attr,
                           uint16_t ccc_type)
{
    const struct bt_gatt_ccc_managed_user_data *ccc;

    BT_LE_ASSERT(conn);
    BT_LE_ASSERT(attr && attr->uuid);

    LOG_DBG("GattIsSub[%04x][%s]", ccc_type, bt_uuid_str(attr->uuid));

    if (conn->state != BT_CONN_CONNECTED) {
        /* Query — disconnected conn is "not subscribed", not an error. */
        LOG_INF("GattIsSubNotConn[%u][%u]", conn->handle, conn->state);
        return false;
    }

    /* Check if attribute is a characteristic declaration */
    if (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CHRC) == 0) {
        uint8_t properties;
        ssize_t len;

        if (attr->read == NULL) {
            LOG_WRN("GattIsSubAttrRdCbNull");
            return false;
        }

        /* The characteristic properties is the first byte of the attribute value */
        len = attr->read(NULL, attr, &properties, 1, 0);
        if (len < 0) {
            LOG_ERR("GattIsSubRdAttrFail[%zd]", len);
            return false;
        }

        if (len != 1) {
            LOG_ERR("GattIsSubInvRdLen[%zd]", len);
            return false;
        }

        if (!(properties & (BT_GATT_CHRC_NOTIFY | BT_GATT_CHRC_INDICATE))) {
            /* Characteristic doesn't support subscription */
            LOG_WRN("GattIsSubNotSupp[%02x]", properties);
            return false;
        }

        attr = bt_gatt_attr_next(attr);
        if (attr == NULL || attr->uuid == NULL) {
            return false;
        }

        LOG_DBG("GattIsSubAttr[%s][%d]", bt_uuid_str(attr->uuid), __LINE__);
    }

    /* Check if attribute is a characteristic value */
    if (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CCC)) {
        attr = bt_gatt_attr_next(attr);
        if (attr == NULL) {
            return false;
        }

        BT_LE_ASSERT(attr->uuid);
        LOG_DBG("GattIsSubAttr[%s][%d]", bt_uuid_str(attr->uuid), __LINE__);
    }

    /* Find the CCC Descriptor */
    while (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CCC) &&
            /* Also stop if we leave the current characteristic definition */
            bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CHRC) &&
            bt_uuid_cmp(attr->uuid, BT_UUID_GATT_PRIMARY) &&
            bt_uuid_cmp(attr->uuid, BT_UUID_GATT_SECONDARY)) {
        attr = bt_gatt_attr_next(attr);
        if (attr == NULL) {
            return false;
        }
    }

    BT_LE_ASSERT(attr->uuid);

    LOG_DBG("GattIsSubAttr[%s][%d]", bt_uuid_str(attr->uuid), __LINE__);

    if (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CCC)) {
        return false;
    }

    ccc = attr->user_data;
    BT_LE_ASSERT(ccc);

    /* Check if the connection is subscribed */
    for (size_t i = 0; i < ccc->cfg_count; i++) {
        const struct bt_gatt_ccc_cfg *cfg = &ccc->cfg[i];

        LOG_DBG("GattIsSubCccCfg[%u][%04x]", i, ccc->cfg[i].value);

        if (bt_conn_is_peer_addr_le(conn, cfg->id, &cfg->peer) &&
                (ccc_type & ccc->cfg[i].value)) {
            return true;
        }
    }

    return false;
}

static int gatts_ccc_cfg_update(struct bt_conn *conn,
                                const struct bt_gatt_attr *attr,
                                uint16_t value)
{
    struct bt_gatt_ccc_managed_user_data *ccc;
    struct bt_gatt_ccc_cfg *cfg;
    bool value_changed;

    ccc = attr->user_data;
    BT_LE_ASSERT(ccc);

    /* LOG_DBG("GattsCccCfgUpd[%04x]", value); */

    cfg = gatts_find_ccc_cfg_by_conn(conn, ccc);
    if (cfg == NULL) {
        /* If there's no existing entry, and the new notification value
         * is zero, we don't need to do anything, since a disabled CCC
         * is behaviorally the same as no written CCC.
         */
        if (value == 0) {
            LOG_INF("GattsCccCfgUpdValZero");
            return 0;
        }

        cfg = gatts_find_free_ccc_cfg(ccc);
        if (cfg == NULL) {
            return -ENOMEM;
        }

        bt_addr_le_copy(&cfg->peer, &conn->le.dst);
        cfg->id = conn->id;
    }

    /* LOG_DBG("CccCfg[%u][%04x][%04x]", attr->handle, cfg->value, value); */

    value_changed = (cfg->value != value);
    cfg->value = value;

    if (value_changed) {
        /* TBD: ccc store? */
    }

    if (cfg->value != ccc->value) {
        gatts_ccc_changed(attr, ccc);
    }

    /* Disabled CCC is the same as no configured CCC, so clear the entry */
    if (value == 0) {
        gatts_clear_ccc_cfg(cfg);
    }

    return 0;
}

static struct bt_gatt_attr *gatts_ccc_attr_find(uint16_t ccc_handle)
{
    struct bt_gatt_service *svc = NULL;
    struct bt_gatt_attr *attr = NULL;

    /* LOG_DBG("GattsCccAttrFind[%u]", ccc_handle); */

    SYS_SLIST_FOR_EACH_CONTAINER(&gatt_db, svc, node) {
        for (size_t i = 0; i < svc->attr_count; i++) {
            if (svc->attrs[i].uuid->type == BT_UUID_TYPE_16 &&
                    BT_UUID_16(svc->attrs[i].uuid)->val == BT_UUID_GATT_CCC_VAL &&
                    svc->attrs[i].handle == ccc_handle) {
                attr = &svc->attrs[i];
                /* LOG_DBG("CccAttrFound[%u][%u]", svc->attr_count, i); */
                break;
            }
        }
    }

    return attr;
}

_IDF_ONLY
int bt_gatts_sub_changed(uint16_t conn_handle,
                         uint16_t ccc_handle,
                         uint8_t cur_notify,
                         uint8_t cur_indicate,
                         uint8_t reason)
{
    const struct bt_gatt_attr *attr;
    struct bt_conn *conn;

    /* LOG_DBG("GattsSubChanged[%u][%u][%u][%u][%02x]", */
    /*         conn_handle, ccc_handle, cur_notify, cur_indicate, reason); */

    conn = bt_le_acl_conn_find(conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_ERR("GattsSubChgNotConn[%u][%u]", conn_handle, BT_CONN_STATE_GET(conn));
        return -ENOTCONN;
    }

    attr = gatts_ccc_attr_find(ccc_handle);
    if (attr == NULL) {
        /* May not be characteristic value declaration of LE Audio */
        return 0;
    }

    /* TODO:
     * Check the indication support for some characteristics, e.g.,
     * HAS Hearing Aid Preset Control Point characteristic.
     */
    return gatts_ccc_cfg_update(conn, attr, (cur_indicate << 1) | cur_notify);
}

_IDF_ONLY
int bt_gattc_disc_start(uint16_t conn_handle)
{
    LOG_DBG("GattcDiscStart[%u]", conn_handle);
#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gattc_disc_start(conn_handle);
#else
    return bt_le_nimble_gattc_disc_start(conn_handle);
#endif
}

_LIB_IDF
int bt_gatt_discover(struct bt_conn *conn, struct bt_gatt_discover_params *params)
{
    BT_LE_ASSERT(conn);
    BT_LE_ASSERT(params);
    BT_LE_ASSERT(params->start_handle && params->end_handle);
    BT_LE_ASSERT(params->start_handle <= params->end_handle);

    LOG_DBG("GattDisc[%u][%u]", params->start_handle, params->end_handle);

    if (conn->state != BT_CONN_CONNECTED) {
        LOG_ERR("GattDiscNotConn[%u][%u]", conn->handle, conn->state);
        return -ENOTCONN;
    }

    if (params->uuid && params->uuid->type != BT_UUID_TYPE_16) {
        LOG_ERR("GattDiscInvUuid[%s]", bt_uuid_str(params->uuid));
        return -ENOTSUP;
    }

#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gattc_discover(conn, params);
#else
    return bt_le_nimble_gattc_discover(conn, params);
#endif
}

static struct gattc_sub *gattc_sub_find(struct bt_conn *conn)
{
    /* LOG_DBG("GattcSubFind[%p]", conn); */

    for (size_t i = 0; i < ARRAY_SIZE(subscriptions); i++) {
        struct gattc_sub *sub = &subscriptions[i];

        if (conn == NULL) {
            if (bt_addr_le_eq(&sub->peer, BT_ADDR_LE_ANY)) {
                LOG_DBG("GattcSubFindNew[%u]", i);
                return sub;
            }
        } else if (bt_conn_is_peer_addr_le(conn, sub->id, &sub->peer)) {
            /* LOG_DBG("SubFound[%u]", i); */
            return sub;
        }
    }

    if (conn) {
        /* LOG_DBG("SubNotFound"); */
    } else {
        LOG_WRN("GattcSubFindNoFree");
    }

    return NULL;
}

static struct gattc_sub *gattc_sub_add(struct bt_conn *conn)
{
    struct gattc_sub *sub;

    /* LOG_DBG("GattsSubAdd"); */

    sub = gattc_sub_find(conn);
    if (sub == NULL) {
        sub = gattc_sub_find(NULL);
        if (sub) {
            bt_addr_le_copy(&sub->peer, &conn->le.dst);
            sub->id = conn->id;
            LOG_DBG("GattcSubAddPeer[%s]", bt_addr_le_str(&sub->peer));
        }
    }

    return sub;
}

static void gattc_sub_clear(struct bt_conn *conn)
{
    struct bt_gatt_subscribe_params *tmp = NULL;
    struct gattc_sub *sub = NULL;

    sub = gattc_sub_find(conn);
    if (sub == NULL) {
        return;
    }

    LOG_DBG("GattcSubClear[%s]", bt_addr_le_str(&sub->peer));

    /* Reset each entry's handles and NOTIFY/INDICATE value so any state read
     * from the params struct after disconnect reflects "not subscribed / no
     * valid handles", then drop the nodes from the list. Dropping the nodes
     * is what actually unblocks resubscription: bt_gatt_subscribe() rejects
     * a params pointer that's still linked (tmp == params → -EALREADY), so
     * without the list reset the CCCD write would never be reissued to the
     * peer.
     */
    SYS_SLIST_FOR_EACH_CONTAINER(&sub->list, tmp, node) {
        tmp->value_handle = 0;
        tmp->ccc_handle = 0;
        tmp->end_handle = 0;
        tmp->value = 0;
    }
    sys_slist_init(&sub->list);

    /* Release the pool slot back to free. Without this it stays bound to the disconnected
     * peer's address, so a later connection from a different peer finds no free slot -> -ENOMEM. */
    bt_addr_le_copy(&sub->peer, BT_ADDR_LE_ANY);
}

_IDF_ONLY
struct gattc_sub *bt_gattc_sub_find(struct bt_conn *conn)
{
    return gattc_sub_find(conn);
}

static uint8_t gattc_ccc_discover_cb(struct bt_conn *conn,
                                     const struct bt_gatt_attr *attr,
                                     struct bt_gatt_discover_params *params)
{
    struct bt_gatt_subscribe_params *sub_params = params->sub_params;

    LOG_DBG("GattcCccDiscCb[%u]", params->type);

    if (attr == NULL) {
        memset(params, 0, sizeof(*params));

        /* Notify with NULL data to complete unsubscribe */
        sub_params->notify(conn, sub_params, NULL, 0);

        return BT_GATT_ITER_STOP;
    }

    if (params->type == BT_GATT_DISCOVER_DESCRIPTOR) {
        memset(params, 0, sizeof(*params));

        LOG_DBG("GattcCccDiscCbHdl[%u]", attr->handle);

        sub_params->ccc_handle = attr->handle;

        return BT_GATT_ITER_STOP;
    }

    return BT_GATT_ITER_CONTINUE;
}

static int gattc_ccc_discover(struct bt_conn *conn, struct bt_gatt_subscribe_params *params)
{
    static struct bt_uuid_16 ccc_uuid = {
        .uuid.type = BT_UUID_TYPE_16,
        .val = BT_UUID_GATT_CCC_VAL,
    };

    BT_LE_ASSERT(params->disc_params);

    LOG_DBG("GattcCccDisc[%u][%u]", params->value_handle, params->end_handle);

    memset(params->disc_params, 0, sizeof(*params->disc_params));

    params->disc_params->sub_params = params;
    params->disc_params->uuid = &ccc_uuid.uuid;
    params->disc_params->type = BT_GATT_DISCOVER_DESCRIPTOR;
    params->disc_params->start_handle = params->value_handle;
    params->disc_params->end_handle = params->end_handle;
    params->disc_params->func = gattc_ccc_discover_cb;

    return bt_gatt_discover(conn, params->disc_params);
}

static int gattc_write_ccc(struct bt_conn *conn, struct bt_gatt_subscribe_params *params)
{
    LOG_DBG("GattcWrCcc[%u][%04x]", params->ccc_handle, params->value);

#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gattc_write_ccc(conn, params);
#else
    return bt_le_nimble_gattc_write_ccc(conn, params);
#endif
}

_LIB_ONLY
int bt_gatt_subscribe(struct bt_conn *conn, struct bt_gatt_subscribe_params *params)
{
    struct bt_gatt_subscribe_params *tmp;
    bool has_subscription = false;
    struct gattc_sub *sub;

    BT_LE_ASSERT(conn);
    BT_LE_ASSERT(params);
    BT_LE_ASSERT(params->notify);
    BT_LE_ASSERT(params->value);

    LOG_DBG("GattcSub[%u][%u][%u][%04x]",
            params->value_handle, params->ccc_handle, params->end_handle, params->value);

    /* Failures that return before sys_slist_append() reset
     * params->value_handle, mirroring gattc_sub_clear() on
     * disconnect, so callers gating retries on `value_handle == 0`
     * can resubscribe.
     */
    if (conn->state != BT_CONN_CONNECTED) {
        LOG_ERR("GattcSubNotConn[%u][%u]", conn->handle, conn->state);
        params->value_handle = 0; /* unlinked: clear retry guard */
        return -ENOTCONN;
    }

    sub = gattc_sub_add(conn);
    if (sub == NULL) {
        params->value_handle = 0; /* unlinked: clear retry guard */
        return -ENOMEM;
    }

    /* Lookup existing subscriptions */
    SYS_SLIST_FOR_EACH_CONTAINER(&sub->list, tmp, node) {
        /* Fail if entry already exists */
        if (tmp == params) {
            LOG_WRN("GattcSubExist[%u][%u][%04x]",
                    params->value_handle, params->ccc_handle, params->value);
            /* live on sub->list: keep value_handle intact */
            return -EALREADY;
        }

        /* Check if another subscription exists, i.e. multiple
         * subscribe to the same characteristic value handle.
         */
        if (tmp->value_handle == params->value_handle &&
                tmp->value >= params->value) {
            LOG_INF("GattcSubAnotherExist[%04x]", tmp->value);
            has_subscription = true;

            /* The CCC lookup below is skipped: take the handle from the existing
             * subscription. The adapters' notify RX only matches resolved
             * ccc_handles, and unsubscribing the last one writes the CCC there. */
            if (params->ccc_handle == BT_GATT_AUTO_DISCOVER_CCC_HANDLE) {
                params->ccc_handle = tmp->ccc_handle;
            }
        }
    }

    LOG_INF("GattcHasSub[%u][%u][%u]",
            params->value_handle, params->ccc_handle, has_subscription);

    /* Skip write if already subscribed */
    if (has_subscription == false) {
        /* Only auto-discovery of CCC handle is supported by both host adapters. */
        if (params->ccc_handle != BT_GATT_AUTO_DISCOVER_CCC_HANDLE) {
            LOG_ERR("GattcSubCccHdlNotSupp[%u]", params->ccc_handle);
            params->value_handle = 0;
            return -ENOTSUP;
        }

        if (params->end_handle == 0U || params->disc_params == NULL) {
            LOG_ERR("GattcSubInvDiscParam[%u][%p]", params->end_handle, params->disc_params);
            params->value_handle = 0;
            return -EINVAL;
        }

        int err = gattc_ccc_discover(conn, params);
        if (err) {
            LOG_ERR("GattcSubDiscCccFail[%d]", err);
            params->value_handle = 0; /* unlinked: clear retry guard */
            return err;
        }

        /* Adapter may have returned 0 while leaving ccc unresolved
         * (cb got attr==NULL). Do not append a dead subscription. */
        if (params->ccc_handle == BT_GATT_AUTO_DISCOVER_CCC_HANDLE) {
            LOG_ERR("GattcSubCccUnresolved[%u]", params->value_handle);
            params->value_handle = 0;
            return -ENOENT;
        }
    }

    /* Add subscription before write complete as some implementation
     * were reported to send notification before reply to CCC write.
     */
    sys_slist_append(&sub->list, &params->node);

    /* Add this here to complete the discovery procedure directly.
     * For Zephyr, this subscribe callback will be invoked after
     * the response of updating CCCD (Write Request) is received.
     */
    if (params->subscribe) {
        params->subscribe(conn, 0, params);
    }

    return 0;
}

_LIB_ONLY
int bt_gatt_unsubscribe(struct bt_conn *conn, struct bt_gatt_subscribe_params *params)
{
    struct bt_gatt_subscribe_params *tmp;
    bool has_subscription = false;
    struct gattc_sub *sub;
    bool found = false;
    int err = 0;

    BT_LE_ASSERT(conn);
    BT_LE_ASSERT(params);

    LOG_DBG("GattcUnsub[%04x][%u][%u][%u]",
            params->value, params->value_handle, params->ccc_handle, params->end_handle);

    if (conn->state != BT_CONN_CONNECTED) {
        LOG_ERR("GattcUnsubNotConn[%u][%u]", conn->handle, conn->state);
        return -ENOTCONN;
    }

    sub = gattc_sub_find(conn);
    if (sub == NULL) {
        return -EINVAL;
    }

    /* Lookup existing subscriptions */
    SYS_SLIST_FOR_EACH_CONTAINER(&sub->list, tmp, node) {
        if (params == tmp) {
            found = true;
            continue;
        }

        /* Check if there still remains any other subscription.
         * I.e. subscribed with different sub_params but the same
         * characteristic value handle.
         */
        if (tmp->value_handle == params->value_handle) {
            LOG_INF("GattcUnsubAnotherSub");
            has_subscription = true;
        }
    }

    if (!found) {
        /* Note:
         * For unsubscribe, the -EINVAL will not be treated as error.
         */
        /* LOG_DBG("GattcSubNotFound"); */
        return -EINVAL;
    }

    if (has_subscription == false) {
        params->value = 0x0000;

        err = gattc_write_ccc(conn, params);
        if (err) {
            /* -ENOTCONN is expected on the disconnect race: upper layer saw the
             * conn as still connected but the peer was already gone by the time
             * the write was issued. Not a real failure.
             */
            if (err != -ENOTCONN) {
                LOG_ERR("GattcUnsubWrCccFail[%d]", err);
            }
            return err;
        }
    }

    sys_slist_find_and_remove(&sub->list, &params->node);

    if (sys_slist_is_empty(&sub->list)) {
        LOG_DBG("GattcUnsubListEmpty");
        bt_addr_le_copy(&sub->peer, BT_ADDR_LE_ANY);
    }

    LOG_DBG("GattcUnsub[%u][%d]", has_subscription, err);

    /* Notify with NULL data to complete unsubscribe */
    params->notify(conn, params, NULL, 0);

    return 0;
}

_LIB_IDF
int bt_gatt_read(struct bt_conn *conn, struct bt_gatt_read_params *params)
{
    BT_LE_ASSERT(conn);
    BT_LE_ASSERT(params);

    LOG_DBG("GattRd[%u]", params->handle_count);

    if (conn->state != BT_CONN_CONNECTED) {
        LOG_ERR("GattRdNotConn[%u][%u]", conn->handle, conn->state);
        return -ENOTCONN;
    }

    if (params->handle_count > 1) {
        LOG_ERR("GattRdNotSuppHdl[%u]", params->handle_count);
        return -ENOTSUP;
    }

    if (params->handle_count == 0) {
        BT_LE_ASSERT(params->by_uuid.uuid);

        if (params->by_uuid.uuid->type != BT_UUID_TYPE_16) {
            LOG_ERR("GattRdInvUuid[%s]", bt_uuid_str(params->by_uuid.uuid));
            return -ENOTSUP;
        }
    }

#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gattc_read(conn, params);
#else
    return bt_le_nimble_gattc_read(conn, params);
#endif
}

_LIB_IDF
int bt_gatt_write(struct bt_conn *conn, struct bt_gatt_write_params *params)
{
    BT_LE_ASSERT(conn);
    BT_LE_ASSERT(params);
    BT_LE_ASSERT(params->func);
    BT_LE_ASSERT(params->handle);
    BT_LE_ASSERT(params->length == 0 || params->data != NULL);

    LOG_DBG("GattWr[%u][%u][%u]", params->handle, params->length, params->offset);

    if (conn->state != BT_CONN_CONNECTED) {
        LOG_ERR("GattWrNotConn[%u][%u]", conn->handle, conn->state);
        return -ENOTCONN;
    }

    if (params->offset != 0) {
        LOG_ERR("GattWrPrepNotSupp[%u][%u]", params->handle, params->offset);
        return -ENOTSUP;
    }

#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gattc_write(conn, params);
#else
    return bt_le_nimble_gattc_write(conn, params);
#endif
}

_LIB_ONLY
int bt_gatt_write_without_response_cb(struct bt_conn *conn, uint16_t handle,
                                      const void *data, uint16_t length,
                                      bool sign, bt_gatt_complete_func_t func,
                                      void *user_data)
{
    BT_LE_ASSERT(conn);
    BT_LE_ASSERT(handle);
    BT_LE_ASSERT(length == 0 || data != NULL);

    if (length == 0) {
        data = NULL;
    }

    ARG_UNUSED(user_data);

    LOG_DBG("GattWrCmd[%u][%u][%u]", handle, length, sign);

    if (func != NULL) {
        LOG_ERR("GattWrCmdCbNotSupp");
        return -ENOTSUP;
    }

    if (conn->state != BT_CONN_CONNECTED) {
        LOG_ERR("GattWrCmdNotConn[%u][%u]", conn->handle, conn->state);
        return -ENOTCONN;
    }

    if (sign) {
        LOG_ERR("GattWrCmdNotSupp");
        return -ENOTSUP;
    }

#if CONFIG_BT_BLUEDROID_ENABLED
    return bt_le_bluedroid_gattc_write_without_rsp(conn, handle, data, length);
#else
    return bt_le_nimble_gattc_write_without_rsp(conn, handle, data, length);
#endif
}

_IDF_ONLY
void bt_le_acl_conn_connected_gatt_listener(struct bt_conn *conn)
{
    if (conn == NULL) {
        return;
    }

    LOG_DBG("AclConnConnectedGattListener[%u]", conn->handle);

    /* Bond deletion is not forwarded: drop a cfg left by a deleted bond rather than
     * restore it for an unbonded peer reusing the address. */
    if (!bt_le_bond_exists(conn->id, &conn->le.dst)) {
        gatts_clear_ccc_cfg_by_conn(conn);
        return;
    }

    /* Restore the retained cfg of a bonded peer; counted once the link is secure
     * enough, see gatts_ccc_cfg_is_active(). */
    gatts_update_ccc_cfg_by_conn(conn);
}

_IDF_ONLY
void bt_le_acl_conn_security_changed_gatt_listener(struct bt_conn *conn)
{
    if (conn == NULL) {
        return;
    }

    LOG_DBG("AclConnSecChgGattListener[%u][%u]", conn->handle, conn->sec_level);

    /* A cfg kept back by a link that was not secure enough counts now. */
    gatts_update_ccc_cfg_by_conn(conn);
}

_IDF_ONLY
void bt_le_acl_conn_disconnected_gatt_listener(struct bt_conn *conn)
{
    if (conn == NULL) {
        return;
    }

    LOG_DBG("AclConnDisconnectedGattListener[%u]", conn->handle);

#if CONFIG_BT_NIMBLE_ENABLED
    bt_le_nimble_gatt_nrp_clear(conn->handle);

    /* Drop the cached GATT client database so the next connection runs a
     * fresh discovery. This keeps the client resilient when the peer's
     * bonding is lost (e.g., server reboot without persisted bonds) or its
     * GATT structure changes across reconnects.
     *
     * TODO: preserve the cached DB across reconnects to the same bonded
     * peer, and invalidate it only on a Service Changed indication. That
     * saves the rediscovery round-trip but requires honoring CCCD caching
     * and Service Changed handling end-to-end.
     */
    bt_le_nimble_gattc_db_remove(conn->handle);
#endif /* CONFIG_BT_NIMBLE_ENABLED */

    /* On NimBLE the cached DB was dropped above; on Bluedroid no client-side
     * DB cache cleanup is performed here. Either way the app will rediscover
     * and call bt_gatt_subscribe() again on reconnect with the BAP library's
     * reused `bt_gatt_subscribe_params` pointers. Drop those nodes from the
     * tracking list (and zero their value) so the duplicate check in
     * bt_gatt_subscribe() doesn't short-circuit with -EALREADY, which
     * would otherwise skip the CCCD write and starve notifications.
     */
    gattc_sub_clear(conn);

    /* Bonded peers keep their cfg (ccc->value recomputed without them); free the others. */
    if (!bt_le_bond_exists(conn->id, &conn->le.dst)) {
        gatts_clear_ccc_cfg_by_conn(conn);
    } else {
        gatts_update_ccc_cfg_by_conn(conn);
    }
}

_IDF_ONLY
void bt_le_acl_conn_bond_deleted_gatt_listener(uint8_t id, const bt_addr_le_t *peer)
{
    ARG_UNUSED(id);

    /* Cfg is retained across disconnect only for bonded peers (see disconnect
     * listener), so bond deletion must drop it — else an unbonded reconnect from
     * that address gets notified for a subscription it never made. */

    LOG_DBG("AclConnBondDeletedGattListener");
    gatts_clear_ccc_cfg_by_addr(peer);
}

void bt_le_gatt_handle_event(uint8_t *data, size_t data_len)
{
    BT_LE_ASSERT(data && data_len);

#if CONFIG_BT_BLUEDROID_ENABLED
    bt_le_bluedroid_gatt_handle_event(data, data_len);
#else
    bt_le_nimble_gatt_handle_event(data, data_len);
#endif
}

void bt_le_gatt_event_free(void *data)
{
    struct bt_le_gatt_event_param *qev = data;

    if (qev == NULL) {
        return;
    }

    switch (qev->type) {
    case BT_LE_GATTC_NOTIFY_RX_EVENT:
        if (qev->gattc_notify_rx.value) {
            free(qev->gattc_notify_rx.value);
        }
        break;
    case BT_LE_GATTC_READ_CHRC_EVENT:
        if (qev->gattc_read_chrc.value) {
            free(qev->gattc_read_chrc.value);
        }
        break;
    case BT_LE_GATTS_WRITE_EVENT:
        if (qev->gatts_write.value) {
            free(qev->gatts_write.value);
        }
        break;
    default:
        break;
    }

    free(qev);
}

void bt_le_gatt_init(void)
{
    LOG_DBG("GattInit");

    /* gatt_db is not reset: bt_le_gatt_deinit() empties it and frees each service's
     * CCC pool, and resetting it here would drop and leak a service registered
     * before init. */

    for (size_t i = 0; i < ARRAY_SIZE(subscriptions); i++) {
        /* The lib may have freed the subscribe params already: reset the head only. */
        sys_slist_init(&subscriptions[i].list);
        bt_addr_le_copy(&subscriptions[i].peer, BT_ADDR_LE_ANY);
        subscriptions[i].id = 0U;
    }
}

void bt_le_gatt_deinit(void)
{
    struct bt_gatt_service *svc;
    sys_snode_t *node;

    LOG_DBG("GattDeinit");

    while ((node = sys_slist_get(&gatt_db)) != NULL) {
        svc = CONTAINER_OF(node, struct bt_gatt_service, node);
        gatts_free_svc_ccc_cfg(svc);
    }
}
