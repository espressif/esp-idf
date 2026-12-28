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
#include <zephyr/bluetooth/common/bt_str.h>

#include <../host/conn_internal.h>

#include "host/ble_hs.h"
#include "host/ble_att.h"
#include "host/ble_gatt.h"
#include "host/ble_hs_mbuf.h"

#include "common/host.h"

#include "nimble/hs_error.h"

LOG_MODULE_REGISTER(ISO_NGDB, CONFIG_BT_ISO_LOG_LEVEL);

#if MYNEWT_VAL(BLE_INCL_SVC_DISCOVERY) || MYNEWT_VAL(BLE_GATT_CACHING_INCLUDE_SERVICES)
#define NIMBLE_INCL_SVC_HAS_HANDLE  1
#else
#define NIMBLE_INCL_SVC_HAS_HANDLE  0
#endif

/* Per-connection cap on total discovered nodes (services + included services
 * + characteristics) to bound heap usage against malicious/oversized peers. */
#define GATTC_DB_MAX_NODES          512

struct gattc_db_disc_cmpl {
    bool post;
    uint16_t conn_handle;
    uint8_t status;
};

#if NIMBLE_INCL_SVC_HAS_HANDLE
static int gattc_db_find_inc_svcs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          const struct ble_gatt_incl_svc *inc_svc,
                                          void *arg);
#else /* NIMBLE_INCL_SVC_HAS_HANDLE */
static int gattc_db_find_inc_svcs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          const struct ble_gatt_svc *svc,
                                          void *arg);
#endif /* NIMBLE_INCL_SVC_HAS_HANDLE */

static int gattc_db_disc_all_inc_chrs_cb_safe(uint16_t conn_handle,
                                              const struct ble_gatt_error *error,
                                              const struct ble_gatt_chr *chrc,
                                              void *arg);

static int gattc_db_disc_all_chrs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          const struct ble_gatt_chr *chrc,
                                          void *arg);

static int gattc_db_disc_all_inc_dscs_cb_safe(uint16_t conn_handle,
                                              const struct ble_gatt_error *error,
                                              uint16_t chr_val_handle,
                                              const struct ble_gatt_dsc *dsc,
                                              void *arg);

static int gattc_db_disc_all_dscs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          uint16_t chr_val_handle,
                                          const struct ble_gatt_dsc *dsc,
                                          void *arg);

static int gattc_db_enable_notify_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          struct ble_gatt_attr *attr,
                                          void *arg);

struct gattc_db_svc {
    struct ble_gatt_svc svc;    /* Information of this service */

    uint8_t inc_svc_disc : 1;
    uint8_t chrc_disc : 1;
    uint8_t dsc_disc : 1;
    uint8_t cccd_write : 1;

    size_t inc_svc_num;         /* Number of included services */

    sys_slist_t inc_svc_list;   /* List of the included services of this service */
    sys_slist_t chrc_list;      /* List of the characteristics of this service */

    sys_snode_t node;
};

struct gattc_db_inc_svc {
    uint16_t attr_handle;       /* Attribute handle of Include declaration */

    struct ble_gatt_svc svc;    /* Information of this included service */

    uint8_t chrc_disc : 1;
    uint8_t dsc_disc : 1;
    uint8_t is_primary : 1;

    sys_slist_t chrc_list;      /* List of the characteristics of this included service */

    sys_snode_t node;
};

struct gattc_db_chrc {
    struct ble_gatt_chr chrc;   /* Information of this characteristic */

    uint8_t cccd_write : 1;
    uint8_t cccd_tried : 1;

    struct ble_gatt_dsc cccd;   /* For each characteristic, only store the CCCD information */

    sys_snode_t node;
};

struct gattc_db_dsc {
    struct ble_gatt_dsc dsc;    /* Information of this descriptor */

    sys_snode_t node;
};

static BT_ISO_EXT_RAM_BSS_ATTR struct gattc_db {
    uint16_t conn_handle;
    enum {
        DISC_IDLE = 0,
        DISC_IN_PROGRESS,
        DISC_SUCCESS,
        DISC_FAIL,
    } status;
    uint16_t node_cnt;
    sys_slist_t svc_list;       /* List of the GATT server database of the connection */
} gattc_db[CONFIG_BT_MAX_CONN];

static struct gattc_db *gattc_db_add(uint16_t conn_handle)
{
    for (size_t i = 0; i < ARRAY_SIZE(gattc_db); i++) {
        if (gattc_db[i].conn_handle == UINT16_MAX) {
            gattc_db[i].conn_handle = conn_handle;
            gattc_db[i].node_cnt = 0;
            sys_slist_init(&gattc_db[i].svc_list);

            return &gattc_db[i];
        }
    }

    return NULL;
}

static struct gattc_db *gattc_db_find(uint16_t conn_handle)
{
    for (size_t i = 0; i < ARRAY_SIZE(gattc_db); i++) {
        if (gattc_db[i].conn_handle == conn_handle) {
            return &gattc_db[i];
        }
    }

    return NULL;
}

static void gattc_db_chrc_clear(sys_slist_t *chrc_list)
{
    struct gattc_db_chrc *achrc;
    sys_snode_t *node;

    while ((node = sys_slist_get(chrc_list)) != NULL) {
        achrc = SYS_SLIST_CONTAINER(node, achrc, node);
        free(achrc);
    }
}

static void gattc_db_del(struct gattc_db *adb)
{
    struct gattc_db_inc_svc *ainc_svc;
    struct gattc_db_svc *asvc;
    sys_snode_t *node;

    BT_LE_ASSERT(adb);

    while ((node = sys_slist_get(&adb->svc_list)) != NULL) {
        asvc = SYS_SLIST_CONTAINER(node, asvc, node);

        while ((node = sys_slist_get(&asvc->inc_svc_list)) != NULL) {
            ainc_svc = SYS_SLIST_CONTAINER(node, ainc_svc, node);
            gattc_db_chrc_clear(&ainc_svc->chrc_list);
            free(ainc_svc);
        }

        gattc_db_chrc_clear(&asvc->chrc_list);
        free(asvc);
    }

    adb->conn_handle = UINT16_MAX;
    adb->status = DISC_IDLE;
    adb->node_cnt = 0;
    sys_slist_init(&adb->svc_list);
}

static int gattc_db_svc_insert(struct gattc_db *adb, const struct ble_gatt_svc *svc)
{
    struct gattc_db_svc *asvc;

    if (adb->node_cnt >= GATTC_DB_MAX_NODES) {
        LOG_WRN("[N]GattcDbNodeLimit[%u][%u]", adb->conn_handle, adb->node_cnt);
        return -ENOMEM;
    }

    asvc = bt_le_ext_calloc(1, sizeof(*asvc));
    if (asvc == NULL) {
        LOG_WRN("[N]GattcDbSvcAllocFail[%u]", adb->conn_handle);
        return -ENOMEM;
    }

    memcpy(&asvc->svc, svc, sizeof(asvc->svc));
    sys_slist_init(&asvc->inc_svc_list);
    sys_slist_init(&asvc->chrc_list);

    sys_slist_append(&adb->svc_list, &asvc->node);
    adb->node_cnt++;

    LOG_DBG("[N]GattcDbSvcInsert");
    return 0;
}

static int gattc_db_inc_svc_insert(struct gattc_db *adb,
                                   struct gattc_db_svc *asvc,
                                   const struct ble_gatt_svc *inc_svc,
                                   uint16_t attr_handle)
{
    struct gattc_db_inc_svc *ainc_svc;

    if (adb->node_cnt >= GATTC_DB_MAX_NODES) {
        LOG_WRN("[N]GattcDbNodeLimit[%u][%u]", adb->conn_handle, adb->node_cnt);
        return -ENOMEM;
    }

    ainc_svc = bt_le_ext_calloc(1, sizeof(*ainc_svc));
    if (ainc_svc == NULL) {
        LOG_WRN("[N]GattcDbIncSvcAllocFail[%u]", adb->conn_handle);
        return -ENOMEM;
    }

    memcpy(&ainc_svc->svc, inc_svc, sizeof(ainc_svc->svc));
    sys_slist_init(&ainc_svc->chrc_list);

    sys_slist_append(&asvc->inc_svc_list, &ainc_svc->node);
    asvc->inc_svc_num++;
    adb->node_cnt++;

    /* Use the real Include declaration handle when NimBLE exposes it;
     * otherwise estimate sequentially from the parent service start handle. */
    ainc_svc->attr_handle = attr_handle ? attr_handle : (asvc->svc.start_handle + asvc->inc_svc_num);

    LOG_DBG("[N]GattcDbIncSvcInsert[%u][%u][%u]",
            asvc->svc.start_handle, asvc->inc_svc_num, ainc_svc->attr_handle);
    return 0;
}

static int gattc_db_chrc_insert(struct gattc_db *adb,
                                sys_slist_t *chrc_list,
                                const struct ble_gatt_chr *chrc)
{
    struct gattc_db_chrc *achrc;

    if (adb->node_cnt >= GATTC_DB_MAX_NODES) {
        LOG_WRN("[N]GattcDbNodeLimit[%u][%u]", adb->conn_handle, adb->node_cnt);
        return -ENOMEM;
    }

    achrc = bt_le_ext_calloc(1, sizeof(*achrc));
    if (achrc == NULL) {
        LOG_WRN("[N]GattcDbChrcAllocFail[%u]", adb->conn_handle);
        return -ENOMEM;
    }

    memcpy(&achrc->chrc, chrc, sizeof(achrc->chrc));

    sys_slist_append(chrc_list, &achrc->node);
    adb->node_cnt++;

    LOG_DBG("[N]GattcDbChrcInsert");
    return 0;
}

static void gattc_db_dsc_cccd_store(sys_slist_t *chrc_list,
                                    const struct ble_gatt_dsc *dsc)
{
    struct gattc_db_chrc *achrc;
    struct gattc_db_chrc *owner = NULL;

    /* chrc_list is handle-ordered; the CCCD belongs to the last chrc whose
     * value handle is below the descriptor. NimBLE's service-range
     * disc_all_dscs reports one chr_val_handle for all descriptors, so locate
     * the owner by descriptor handle instead. */
    SYS_SLIST_FOR_EACH_CONTAINER(chrc_list, achrc, node) {
        if (achrc->chrc.val_handle < dsc->handle) {
            owner = achrc;
        } else {
            break;
        }
    }

    if (owner == NULL) {
        return;
    }

    if (owner->cccd.handle) {
        LOG_WRN("[N]GattcDbCccAlreadyUpd[%u][%u]", owner->chrc.val_handle, owner->cccd.handle);
        return;
    }

    memcpy(&owner->cccd, dsc, sizeof(owner->cccd));
}

static struct gattc_db_svc *gattc_db_disc_find(struct gattc_db *adb)
{
    struct gattc_db_svc *asvc;

    /* LOG_DBG("[N]GattcDbDiscFind"); */

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        /* LOG_DBG("[N]GattcDbSvc[%u][%u][%u][%u]", */
        /*         asvc->inc_svc_disc, asvc->chrc_disc, */
        /*         asvc->dsc_disc, asvc->cccd_write); */

        if (asvc->inc_svc_disc == 0 ||
                asvc->chrc_disc == 0 ||
                asvc->dsc_disc == 0 ||
                asvc->cccd_write == 0) {
            return asvc;
        }
    }

    return NULL;
}

static int gattc_db_disc_start(struct gattc_db *adb, struct gattc_db_svc *asvc)
{
    struct gattc_db_inc_svc *ainc_svc;
    struct gattc_db_chrc *achrc;
    uint16_t value = 0;
    int rc;

    /* LOG_DBG("[N]GattcDbDiscStart[%u]", adb->conn_handle); */

    if (asvc->inc_svc_disc == 0) {
        LOG_DBG("[N]GattcDbIncSvcDisc[%u][%u]", asvc->svc.start_handle, asvc->svc.end_handle);

        rc = ble_gattc_find_inc_svcs(adb->conn_handle,
                                     asvc->svc.start_handle,
                                     asvc->svc.end_handle,
                                     gattc_db_find_inc_svcs_cb_safe,
                                     asvc);
        if (rc) {
            LOG_ERR("[N]GattcDbFindIncSvcsFail[%d]", rc);
            adb->status = DISC_FAIL;
        } else {
            adb->status = DISC_IN_PROGRESS;
        }
        return rc;
    }

    /* Start characteristic discovery, the included service if existed
     * will be discovered firstly.
     */
    SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
        if (ainc_svc->chrc_disc == 0) {
            LOG_DBG("[N]GattcDbIncChrcDisc[%u][%u]", ainc_svc->svc.start_handle, ainc_svc->svc.end_handle);

            rc = ble_gattc_disc_all_chrs(adb->conn_handle,
                                         ainc_svc->svc.start_handle,
                                         ainc_svc->svc.end_handle,
                                         gattc_db_disc_all_inc_chrs_cb_safe,
                                         ainc_svc);
            if (rc) {
                LOG_ERR("[N]GattcDbDiscAllChrsFail[%d]", rc);
                adb->status = DISC_FAIL;
            } else {
                adb->status = DISC_IN_PROGRESS;
            }
            return rc;
        }
    }

    /* Discover the characteristics of this service (all the included services are done) */
    if (asvc->chrc_disc == 0) {
        LOG_DBG("[N]GattcDbChrcDisc[%u][%u]", asvc->svc.start_handle, asvc->svc.end_handle);

        rc = ble_gattc_disc_all_chrs(adb->conn_handle,
                                     asvc->svc.start_handle,
                                     asvc->svc.end_handle,
                                     gattc_db_disc_all_chrs_cb_safe,
                                     asvc);
        if (rc) {
            LOG_ERR("[N]GattcDbDiscAllChrsFail[%d]", rc);
            adb->status = DISC_FAIL;
        } else {
            adb->status = DISC_IN_PROGRESS;
        }
        return rc;
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
        if (ainc_svc->dsc_disc == 0) {
            /* A minimal service with one CCCD-bearing characteristic spans
             * 4 handles (start..start+3):
             * - Service declaration (start)
             * - Characteristic declaration (start+1)
             * - Characteristic value (start+2)
             * - Characteristic CCCD (start+3)
             */
            LOG_DBG("[N]GattcDbIncDscDisc[%u][%u]", ainc_svc->svc.start_handle, ainc_svc->svc.end_handle);

            if (ainc_svc->svc.end_handle >= ainc_svc->svc.start_handle + 3) {
                rc = ble_gattc_disc_all_dscs(adb->conn_handle,
                                             ainc_svc->svc.start_handle,
                                             ainc_svc->svc.end_handle,
                                             gattc_db_disc_all_inc_dscs_cb_safe,
                                             ainc_svc);
                if (rc) {
                    LOG_ERR("[N]GattcDbDiscAllDscsFail[%d]", rc);
                    adb->status = DISC_FAIL;
                } else {
                    adb->status = DISC_IN_PROGRESS;
                }
                return rc;
            }

            ainc_svc->dsc_disc = 1;
        }
    }

    if (asvc->dsc_disc == 0) {
        /* A minimal service with one CCCD-bearing characteristic spans
         * 4 handles (start..start+3):
         * - Service declaration (start)
         * - Characteristic declaration (start+1)
         * - Characteristic value (start+2)
         * - Characteristic CCCD (start+3)
         */
        LOG_DBG("[N]GattcDbDscDisc[%u][%u]", asvc->svc.start_handle, asvc->svc.end_handle);

        if (asvc->svc.end_handle >= asvc->svc.start_handle + 3) {
            rc = ble_gattc_disc_all_dscs(adb->conn_handle,
                                         asvc->svc.start_handle,
                                         asvc->svc.end_handle,
                                         gattc_db_disc_all_dscs_cb_safe,
                                         asvc);
            if (rc) {
                LOG_ERR("[N]GattcDbDiscAllDscsFail[%d]", rc);
                adb->status = DISC_FAIL;
            } else {
                adb->status = DISC_IN_PROGRESS;
            }
            return rc;
        }

        asvc->dsc_disc = 1;
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
        SYS_SLIST_FOR_EACH_CONTAINER(&ainc_svc->chrc_list, achrc, node) {
            LOG_DBG("[N]GattcDbIncCccWr[%u][%u]", achrc->cccd.handle, achrc->cccd_write);

            if (achrc->cccd.handle && achrc->cccd_write == 0 && achrc->cccd_tried == 0) {
                /* Reset value for each characteristic */
                value = 0;

                if (achrc->chrc.properties & BLE_GATT_CHR_PROP_NOTIFY) {
                    value |= BT_GATT_CCC_NOTIFY;
                }
                if (achrc->chrc.properties & BLE_GATT_CHR_PROP_INDICATE) {
                    value |= BT_GATT_CCC_INDICATE;
                }

                rc = ble_gattc_write_flat(adb->conn_handle,
                                          achrc->cccd.handle,
                                          &value, sizeof(value),
                                          gattc_db_enable_notify_cb_safe,
                                          achrc);
                if (rc) {
                    LOG_ERR("[N]GattcDbWrFlatFail[%d]", rc);
                    adb->status = DISC_FAIL;
                } else {
                    adb->status = DISC_IN_PROGRESS;
                }
                return rc;
            }
        }
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&asvc->chrc_list, achrc, node) {
        /* LOG_DBG("[N]GattcDbCccWr[%u][%u]", achrc->cccd.handle, achrc->cccd_write); */

        if (achrc->cccd.handle && achrc->cccd_write == 0 && achrc->cccd_tried == 0) {
            /* Reset value for each characteristic */
            value = 0;

            if (achrc->chrc.properties & BLE_GATT_CHR_PROP_NOTIFY) {
                value |= BT_GATT_CCC_NOTIFY;
            }
            if (achrc->chrc.properties & BLE_GATT_CHR_PROP_INDICATE) {
                value |= BT_GATT_CCC_INDICATE;
            }

            rc = ble_gattc_write_flat(adb->conn_handle,
                                      achrc->cccd.handle,
                                      &value, sizeof(value),
                                      gattc_db_enable_notify_cb_safe,
                                      achrc);
            if (rc) {
                LOG_ERR("[N]GattcDbWrFlatFail[%d]", rc);
                adb->status = DISC_FAIL;
            } else {
                adb->status = DISC_IN_PROGRESS;
            }
            return rc;
        }
    }

    LOG_DBG("[N]GattcDbDiscEnd");

    asvc->cccd_write = 1;
    adb->status = DISC_SUCCESS;

    return 0;
}

static bool gattc_inc_svc_is_primary(struct gattc_db *adb,
                                     struct gattc_db_inc_svc *ainc_svc)
{
    struct gattc_db_svc *asvc;

    LOG_DBG("[N]GattcDbIncSvcIsPrimary");

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        if (ainc_svc->svc.start_handle == asvc->svc.start_handle &&
                ainc_svc->svc.end_handle == asvc->svc.end_handle) {
            if (ble_uuid_cmp(&ainc_svc->svc.uuid.u, &asvc->svc.uuid.u)) {
                LOG_WRN("[N]GattcDbInvSvcMismatch[%u][%u][%u][%u][%04x][%04x]",
                        ainc_svc->svc.start_handle, ainc_svc->svc.end_handle,
                        asvc->svc.start_handle, asvc->svc.end_handle,
                        ainc_svc->svc.uuid.u16.value, asvc->svc.uuid.u16.value);
                return false;
            }

            LOG_DBG("[N]GattcDbIncSvcPrimary[%u][%u][%04x]",
                    ainc_svc->svc.start_handle, ainc_svc->svc.end_handle,
                    ainc_svc->svc.uuid.u16.value);
            return true;
        }
    }

    return false;
}

static void gattc_inc_svc_extra_check(struct gattc_db *adb)
{
    struct gattc_db_inc_svc *ainc_svc;
    struct gattc_db_svc *asvc;

    LOG_DBG("[N]GattcDbIncSvcExtraCheck");

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
            ainc_svc->is_primary = gattc_inc_svc_is_primary(adb, ainc_svc);
        }
    }
}

static void gattc_db_disc(struct gattc_db *adb, uint8_t status,
                          struct gattc_db_disc_cmpl *cmpl)
{
    struct gattc_db_svc *asvc = NULL;
    int rc;

    /* LOG_DBG("[N]GattcDbDisc"); */

    /* Delete the gatt client database and notify the discovery failure
     * to the upper layer (posted by caller after releasing host_mutex).
     */
    if (status == DISC_FAIL) {
        cmpl->conn_handle = adb->conn_handle;
        cmpl->status = 0x01;
        cmpl->post = true;

        gattc_db_del(adb);
        return;
    }

    while (1) {
        asvc = gattc_db_disc_find(adb);
        if (asvc == NULL) {
            /* All the GATT server database is discovered. Explicitly mark
             * DISC_SUCCESS here too so peers with 0 primary services do not
             * stay stuck in DISC_IDLE / DISC_IN_PROGRESS. */
            adb->status = DISC_SUCCESS;

            /* Check if any included service is a primary service */
            gattc_inc_svc_extra_check(adb);

            cmpl->conn_handle = adb->conn_handle;
            cmpl->status = 0x00;
            cmpl->post = true;
            break;
        }

        rc = gattc_db_disc_start(adb, asvc);
        if (rc) {
            /* If the discovery of this gatt client database fails,
             * we will delete the gatt client database and post the
             * discovery completion event.
             */
            cmpl->conn_handle = adb->conn_handle;
            cmpl->status = 0x01;
            cmpl->post = true;

            gattc_db_del(adb);
            break;
        }

        if (adb->status == DISC_IN_PROGRESS) {
            break;
        }

        /* If the discovery of this gatt client database is completed,
         * we will continue and try to find the next to-be-discovered
         * gatt client database.
         */
    }
}

static int gattc_db_disc_all_svcs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          const struct ble_gatt_svc *svc,
                                          void *arg)
{
    struct gattc_db_disc_cmpl cmpl = {0};
    struct gattc_db *adb;
    int rc = 0;

    /* LOG_DBG("[N]GattcDbDiscAllSvcsCb[%u][%04x]", conn_handle, error->status); */

    bt_le_host_lock();

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDbDiscAllSvcsCbNotFound[%u]", conn_handle);
        rc = -ENODEV;
        goto end;
    }

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(svc);

        LOG_DBG("[N]GattcDbDiscAllSvcs[0x%04x][%u][%u]",
                svc->uuid.u16.value,
                svc->start_handle, svc->end_handle);

        if (gattc_db_svc_insert(adb, svc) != 0) {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
            rc = BLE_HS_ENOMEM;
            goto end;
        }

        break;

    case BLE_HS_EDONE:
        break;

    default:
        LOG_WRN("[N]GattcDbDiscAllSvcsStatus[%04x]", error->status);
        rc = error->status;
        break;
    }

    if (error->status) {
        if (error->status == BLE_HS_EDONE) {
            gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        } else {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
        }
    }

end:
    bt_le_host_unlock();

    if (cmpl.post) {
        bt_le_nimble_gatt_post_disc_cmpl_event(cmpl.conn_handle, cmpl.status);
    }

    return rc;
}

#if NIMBLE_INCL_SVC_HAS_HANDLE
static int gattc_db_find_inc_svcs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          const struct ble_gatt_incl_svc *inc_svc,
                                          void *arg)
#else /* NIMBLE_INCL_SVC_HAS_HANDLE */
static int gattc_db_find_inc_svcs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          const struct ble_gatt_svc *svc,
                                          void *arg)
#endif /* NIMBLE_INCL_SVC_HAS_HANDLE */
{
    struct gattc_db_disc_cmpl cmpl = {0};
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;
    int rc = 0;

    asvc = arg;
    BT_LE_ASSERT(asvc);

    /* LOG_DBG("[N]GattcDbFindIncSvcsCb[%u][%04x]", conn_handle, error->status); */

    bt_le_host_lock();

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDbFindIncSvcsCbNotFound");
        rc = -ENODEV;
        goto end;
    }

    switch (error->status) {
    case 0: {
#if NIMBLE_INCL_SVC_HAS_HANDLE
        struct ble_gatt_svc inc_as_svc = {0};
        const struct ble_gatt_svc *svc_ptr;
        uint16_t attr_handle;

        BT_LE_ASSERT(inc_svc);

        inc_as_svc.start_handle = inc_svc->start_handle;
        inc_as_svc.end_handle = inc_svc->end_handle;
        inc_as_svc.uuid = inc_svc->uuid;
        attr_handle = inc_svc->handle;

        svc_ptr = &inc_as_svc;
#else /* NIMBLE_INCL_SVC_HAS_HANDLE */
        const struct ble_gatt_svc *svc_ptr = svc;
        uint16_t attr_handle = 0;

        BT_LE_ASSERT(svc_ptr);
#endif /* NIMBLE_INCL_SVC_HAS_HANDLE */

        LOG_DBG("[N]GattcDbFindIncSvcs[0x%04x][%u][%u]",
                svc_ptr->uuid.u16.value,
                svc_ptr->start_handle, svc_ptr->end_handle);

        if (gattc_db_inc_svc_insert(adb, asvc, svc_ptr, attr_handle) != 0) {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
            rc = BLE_HS_ENOMEM;
            goto end;
        }

        break;
    }

    case BLE_HS_EDONE:
        break;

    default:
        rc = error->status;
        break;
    }

    if (error->status) {
        if (error->status == BLE_HS_EDONE ||
            error->status == BLE_HS_EINVAL) {
            /* BLE_HS_EINVAL here is benign noise from NimBLE iteration,
             * not a real failure. Root cause:
             *
             * In ble_gattc_find_inc_svcs_rx_complete (ble_gattc.c), the
             * end-of-procedure check is `prev_handle == 0xffff` only. If
             * the last include attribute lands on the parent service's
             * end_handle (e.g. a service with just decl + include), then
             * prev_handle is bumped to end_handle and the resume path
             * calls ble_att_clt_tx_read_type with [end+1, end] -- which
             * fails its `start > end` guard with BLE_HS_EINVAL and prints
             *   E NimBLE: ble_att_clt_tx_read_type rc=3 <end+1> <end>
             *
             * The proper upstream fix would be in ble_gattc.c:
             *
             *   -    if (proc->find_inc_svcs.prev_handle == 0xffff) {
             *   +    if (proc->find_inc_svcs.prev_handle == 0xffff ||
             *   +        proc->find_inc_svcs.prev_handle >=
             *   +            proc->find_inc_svcs.end_handle) {
             *            // Procedure complete.
             *            ble_gattc_find_inc_svcs_cb(proc, BLE_HS_EDONE, 0, NULL);
             *            return BLE_HS_EDONE;
             *        }
             *
             * We keep NimBLE untouched and absorb the EINVAL here.
             *
             * Mark the included service discovery as completed so the
             * state machine moves on instead of stalling.
             */
            asvc->inc_svc_disc = 1;

            gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        } else {
            LOG_WRN("[N]GattcDbFindIncSvcsStatus[%04x]", error->status);
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
        }
    }

end:
    bt_le_host_unlock();

    if (cmpl.post) {
        bt_le_nimble_gatt_post_disc_cmpl_event(cmpl.conn_handle, cmpl.status);
    }

    return rc;
}

static int gattc_db_disc_all_inc_chrs_cb_safe(uint16_t conn_handle,
                                              const struct ble_gatt_error *error,
                                              const struct ble_gatt_chr *chrc,
                                              void *arg)
{
    struct gattc_db_disc_cmpl cmpl = {0};
    struct gattc_db_inc_svc *ainc_svc;
    struct gattc_db *adb;
    int rc = 0;

    ainc_svc = arg;
    BT_LE_ASSERT(ainc_svc);

    /* LOG_DBG("[N]GattcDbDiscAllIncChrsCb[%u][%04x]", conn_handle, error->status); */

    bt_le_host_lock();

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDbDiscAllIncChrsCbNotFound");
        rc = -ENODEV;
        goto end;
    }

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(chrc);

        LOG_DBG("[N]GattcDbDiscAllIncChrs[%u][%u]", chrc->def_handle, chrc->val_handle);

        if (gattc_db_chrc_insert(adb, &ainc_svc->chrc_list, chrc) != 0) {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
            rc = BLE_HS_ENOMEM;
            goto end;
        }

        break;

    case BLE_HS_EDONE:
        break;

    default:
        LOG_WRN("[N]GattcDbDiscAllIncChrsStatus[%04x]", error->status);
        rc = error->status;
        break;
    }

    if (error->status) {
        if (error->status == BLE_HS_EDONE) {
            /* Mark the characteristic discovery as completed */
            ainc_svc->chrc_disc = 1;

            gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        } else {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
        }
    }

end:
    bt_le_host_unlock();

    if (cmpl.post) {
        bt_le_nimble_gatt_post_disc_cmpl_event(cmpl.conn_handle, cmpl.status);
    }

    return rc;
}

static int gattc_db_disc_all_chrs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          const struct ble_gatt_chr *chrc,
                                          void *arg)
{
    struct gattc_db_disc_cmpl cmpl = {0};
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;
    int rc = 0;

    asvc = arg;
    BT_LE_ASSERT(asvc);

    /* LOG_DBG("[N]GattcDbDiscAllChrsCb[%u][%04x]", conn_handle, error->status); */

    bt_le_host_lock();

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDbDiscAllChrsCbNotFound");
        rc = -ENODEV;
        goto end;
    }

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(chrc);

        LOG_DBG("[N]GattcDbDiscAllChrs[%u][%u]", chrc->def_handle, chrc->val_handle);

        if (gattc_db_chrc_insert(adb, &asvc->chrc_list, chrc) != 0) {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
            rc = BLE_HS_ENOMEM;
            goto end;
        }

        break;

    case BLE_HS_EDONE:
        break;

    default:
        LOG_WRN("[N]GattcDbDiscAllChrsStatus[%04x]", error->status);
        rc = error->status;
        break;
    }

    if (error->status) {
        if (error->status == BLE_HS_EDONE) {
            /* Mark the characteristic discovery as completed */
            asvc->chrc_disc = 1;

            gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        } else {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
        }
    }

end:
    bt_le_host_unlock();

    if (cmpl.post) {
        bt_le_nimble_gatt_post_disc_cmpl_event(cmpl.conn_handle, cmpl.status);
    }

    return rc;
}

static int gattc_db_disc_all_inc_dscs_cb_safe(uint16_t conn_handle,
                                              const struct ble_gatt_error *error,
                                              uint16_t chr_val_handle,
                                              const struct ble_gatt_dsc *dsc,
                                              void *arg)
{
    struct gattc_db_disc_cmpl cmpl = {0};
    struct gattc_db_inc_svc *ainc_svc;
    struct gattc_db *adb;
    int rc = 0;

    ainc_svc = arg;
    BT_LE_ASSERT(ainc_svc);

    LOG_DBG("[N]GattcDbDiscAllIncDscsCb[%u][%04x][%u]",
            conn_handle, error->status, chr_val_handle);

    bt_le_host_lock();

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDbDiscAllIncDscsCbNotFound");
        rc = -ENODEV;
        goto end;
    }

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(dsc);

        if (dsc->uuid.u.type == BLE_UUID_TYPE_16 &&
                dsc->uuid.u16.value == BT_UUID_GATT_CCC_VAL) {
            LOG_DBG("[N]GattcDbDiscAllIncDscs[%u][%u]", chr_val_handle, dsc->handle);

            gattc_db_dsc_cccd_store(&ainc_svc->chrc_list, dsc);
        }
        break;

    case BLE_HS_EDONE:
        break;

    default:
        LOG_WRN("[N]GattcDbDiscAllIncDscsStatus[%04x]", error->status);
        rc = error->status;
        break;
    }

    if (error->status) {
        if (error->status == BLE_HS_EDONE) {
            /* Mark the descriptor discovery as completed */
            ainc_svc->dsc_disc = 1;

            gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        } else {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
        }
    }

end:
    bt_le_host_unlock();

    if (cmpl.post) {
        bt_le_nimble_gatt_post_disc_cmpl_event(cmpl.conn_handle, cmpl.status);
    }

    return rc;
}

static int gattc_db_disc_all_dscs_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          uint16_t chr_val_handle,
                                          const struct ble_gatt_dsc *dsc,
                                          void *arg)
{
    struct gattc_db_disc_cmpl cmpl = {0};
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;
    int rc = 0;

    asvc = arg;
    BT_LE_ASSERT(asvc);

    /* LOG_DBG("[N]GattcDbDiscAllDscsCb[%u][%04x][%u]", */
    /*         conn_handle, error->status, chr_val_handle); */

    bt_le_host_lock();

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDbDiscAllDscsCbNotFound");
        rc = -ENODEV;
        goto end;
    }

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(dsc);

        if (dsc->uuid.u.type == BLE_UUID_TYPE_16 &&
                dsc->uuid.u16.value == BT_UUID_GATT_CCC_VAL) {
            LOG_DBG("[N]GattcDbDiscAllDscs[%u]", dsc->handle);

            gattc_db_dsc_cccd_store(&asvc->chrc_list, dsc);
        }
        break;

    case BLE_HS_EDONE:
        break;

    default:
        LOG_WRN("[N]GattcDbDiscAllDscsStatus[%04x]", error->status);
        rc = error->status;
        break;
    }

    if (error->status) {
        if (error->status == BLE_HS_EDONE) {
            /* Mark the descriptor discovery as completed */
            asvc->dsc_disc = 1;

            gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        } else {
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
        }
    }

end:
    bt_le_host_unlock();

    if (cmpl.post) {
        bt_le_nimble_gatt_post_disc_cmpl_event(cmpl.conn_handle, cmpl.status);
    }

    return rc;
}

static int gattc_db_enable_notify_cb_safe(uint16_t conn_handle,
                                          const struct ble_gatt_error *error,
                                          struct ble_gatt_attr *attr,
                                          void *arg)
{
    struct gattc_db_disc_cmpl cmpl = {0};
    struct gattc_db_chrc *achrc;
    struct gattc_db *adb;
    int rc = 0;

    achrc = arg;
    BT_LE_ASSERT(achrc);

    /* LOG_DBG("[N]GattcDbEnableNtfCb[%u][%04x]", conn_handle, error->status); */

    bt_le_host_lock();

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDbEnableNotifyCbNotFound");
        rc = -ENODEV;
        goto end;
    }

    switch (error->status) {
    case 0:
        BT_LE_ASSERT(attr);
        LOG_DBG("[N]GattcDbEnableNotify[%u]", attr->handle);
        achrc->cccd_write = 1;
        gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        break;

    case BLE_HS_EDONE:
        achrc->cccd_write = 1;
        gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        break;

    default:
        LOG_WRN("[N]GattcDbEnableNotifyStatus[%04x]", error->status);

        if (nimble_is_att_err(error->status)) {
            /* ATT error on one CCCD (e.g. insufficient auth/enc or vendor attr):
             * keep cccd_write=0 so bt_gatt_subscribe() retries later, and set
             * cccd_tried=1 so auto-disc moves on instead of wiping the DB. */
            achrc->cccd_tried = 1;
            gattc_db_disc(adb, DISC_SUCCESS, &cmpl);
        } else {
            /* Terminal link/host failure (ENOTCONN/ETIMEOUT) — bail via DISC_FAIL
             * so the next CCCD write isn't queued behind a broken link. */
            gattc_db_disc(adb, DISC_FAIL, &cmpl);
            rc = error->status;
        }
        break;
    }

end:
    bt_le_host_unlock();

    if (cmpl.post) {
        bt_le_nimble_gatt_post_disc_cmpl_event(cmpl.conn_handle, cmpl.status);
    }

    return rc;
}

static int handle_gattc_disc_svc_by_uuid(struct bt_conn *conn, ble_uuid16_t *uuid,
                                         struct bt_gatt_discover_params *params)
{
    struct bt_gatt_service_val svc = {0};
    struct bt_uuid_16 svc_uuid = {0};
    struct bt_gatt_attr attr = {0};
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;
    uint8_t ret;

    LOG_DBG("[N]GattcDbHdlDiscSvcByUuid[%u]", conn->handle);

    ret = BT_GATT_ITER_CONTINUE;

    adb = gattc_db_find(conn->handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDiscSvcByUuidNotFound");
        goto end;
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        if (asvc->svc.uuid.u.type != uuid->u.type ||
                asvc->svc.uuid.u16.value != uuid->value) {
            continue;
        }

        svc_uuid.uuid.type = BT_UUID_TYPE_16;
        svc_uuid.val = asvc->svc.uuid.u16.value;

        svc.uuid = &svc_uuid.uuid;
        svc.end_handle = asvc->svc.end_handle;

        attr.user_data = &svc;
        attr.handle = asvc->svc.start_handle;
        attr.uuid = params->uuid;

        ret = params->func(conn, &attr, params);

        /* LOG_DBG("[N]GattcDbSvcIter%s", ret == BT_GATT_ITER_CONTINUE ? "Cont" : "Stop"); */

        if (ret == BT_GATT_ITER_STOP) {
            goto end;
        }
    }

end:
    if (ret == BT_GATT_ITER_CONTINUE) {
        params->func(conn, NULL, params);
    }

    return 0;
}

static int handle_gattc_find_inc_svcs(struct bt_conn *conn,
                                      struct bt_gatt_discover_params *params)
{
    struct bt_gatt_include inc_svc = {0};
    struct gattc_db_inc_svc *ainc_svc;
    struct bt_uuid_16 svc_uuid = {0};
    struct bt_gatt_attr attr = {0};
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;
    uint8_t ret;

    LOG_DBG("[N]GattcDbHdlFindIncSvcs[%u]", conn->handle);

    ret = BT_GATT_ITER_CONTINUE;

    adb = gattc_db_find(conn->handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcFindIncSvcsNotFound");
        goto end;
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
            /* Make sure the attribute handle of Include declaration is within range */
            if (ainc_svc->attr_handle < params->start_handle ||
                    ainc_svc->attr_handle > params->end_handle) {
                continue;
            }

            if (ainc_svc->svc.uuid.u.type != BLE_UUID_TYPE_16) {
                LOG_WRN("[N]GattcDbIncSvcSkipUuid[%u][%u][%u]",
                        conn->handle, ainc_svc->svc.uuid.u.type, ainc_svc->svc.start_handle);
                continue;
            }

            svc_uuid.uuid.type = BT_UUID_TYPE_16;
            svc_uuid.val = ainc_svc->svc.uuid.u16.value;

            inc_svc.uuid = &svc_uuid.uuid;
            inc_svc.start_handle = ainc_svc->svc.start_handle;
            inc_svc.end_handle = ainc_svc->svc.end_handle;

            /* Include declaration's own attribute type — same rationale
             * as the Bluedroid side: caller may dereference attr->uuid. */
            attr.uuid = BT_UUID_GATT_INCLUDE;
            attr.user_data = &inc_svc;
#if NIMBLE_INCL_SVC_HAS_HANDLE
            attr.handle = ainc_svc->attr_handle;
#else /* NIMBLE_INCL_SVC_HAS_HANDLE */
            attr.handle = params->start_handle; /* Include declaration handle */
#endif /* NIMBLE_INCL_SVC_HAS_HANDLE */

            ret = params->func(conn, &attr, params);

            /* LOG_DBG("[N]GattcDbSvcIter%s", ret == BT_GATT_ITER_CONTINUE ? "Cont" : "Stop"); */

            if (ret == BT_GATT_ITER_STOP) {
                goto end;
            }
        }
    }

end:
    if (ret == BT_GATT_ITER_CONTINUE) {
        params->func(conn, NULL, params);
    }

    return 0;
}

static uint8_t gattc_disc_chr_each(struct bt_conn *conn,
                                   struct gattc_db_chrc *achrc,
                                   struct bt_gatt_discover_params *params)
{
    struct bt_uuid_16 chrc_uuid = {0};
    struct bt_gatt_attr attr = {0};
    struct bt_gatt_chrc chrc = {0};

    /* Copy the full UUID based on actual type */
    switch (achrc->chrc.uuid.u.type) {
    case BLE_UUID_TYPE_16:
        chrc_uuid.uuid.type = BT_UUID_TYPE_16;
        chrc_uuid.val = achrc->chrc.uuid.u16.value;
        break;
    default:
        /* Skip unsupported UUID types (e.g. 128-bit custom) instead of aborting
         * the whole discovery; LE Audio only uses 16-bit characteristics. */
        LOG_WRN("[N]GattcDbChrcSkipUuid[%u][%u][%u]",
                conn->handle, achrc->chrc.uuid.u.type, achrc->chrc.val_handle);
        return BT_GATT_ITER_CONTINUE;
    }

    chrc.uuid = &chrc_uuid.uuid;
    chrc.value_handle = achrc->chrc.val_handle;
    chrc.properties = achrc->chrc.properties;

    attr.uuid = BT_UUID_GATT_CHRC;  /* declaration attr UUID */
    attr.user_data = &chrc;
    attr.handle = achrc->chrc.def_handle;

    /* LOG_DBG("[N]GattcDbDiscChrEach[%u][%s][%u][%u][%02x]", */
    /*         conn->handle, bt_uuid_str(chrc.uuid), attr.handle, */
    /*         chrc.value_handle, chrc.properties); */

    return params->func(conn, &attr, params);
}

static int handle_gattc_disc_chrs(struct bt_conn *conn, ble_uuid16_t *uuid,
                                  struct bt_gatt_discover_params *params)
{
    struct gattc_db_inc_svc *ainc_svc;
    struct gattc_db_chrc *achrc;
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;
    uint8_t ret;

    LOG_DBG("[N]GattcDbHdlDiscChrs[%u]", conn->handle);

    ret = BT_GATT_ITER_CONTINUE;

    adb = gattc_db_find(conn->handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDiscChrsNotFound");
        goto end;
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
            /* If the included service is a primary service, which means it still exists
             * in the adb->svc_list, hence no need to find the characteristics here.
             */
            if (ainc_svc->is_primary) {
                continue;
            }

            SYS_SLIST_FOR_EACH_CONTAINER(&ainc_svc->chrc_list, achrc, node) {
                if (uuid && (achrc->chrc.uuid.u.type != uuid->u.type ||
                             achrc->chrc.uuid.u16.value != uuid->value)) {
                    continue;
                }

                /* Check if the characteristic declaration handle is within range */
                if (achrc->chrc.def_handle < params->start_handle ||
                        achrc->chrc.def_handle > params->end_handle) {
                    continue;
                }

                ret = gattc_disc_chr_each(conn, achrc, params);

                /* LOG_DBG("[N]GattcDbIncSvcIter%s", ret == BT_GATT_ITER_CONTINUE ? "Cont" : "Stop"); */

                if (ret == BT_GATT_ITER_STOP) {
                    goto end;
                }
            }
        }

        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->chrc_list, achrc, node) {
            if (uuid && (achrc->chrc.uuid.u.type != uuid->u.type ||
                         achrc->chrc.uuid.u16.value != uuid->value)) {
                continue;
            }

            /* Check if the characteristic declaration handle is within range */
            if (achrc->chrc.def_handle < params->start_handle ||
                    achrc->chrc.def_handle > params->end_handle) {
                continue;
            }

            ret = gattc_disc_chr_each(conn, achrc, params);

            /* LOG_DBG("[N]GattcDbSvcIter%s", ret == BT_GATT_ITER_CONTINUE ? "Cont" : "Stop"); */

            if (ret == BT_GATT_ITER_STOP) {
                goto end;
            }
        }
    }

end:
    if (ret == BT_GATT_ITER_CONTINUE) {
        params->func(conn, NULL, params);
    }

    return 0;
}

void handle_gattc_db_disc_event_safe(struct bt_le_gattc_discover_event *event)
{
    struct bt_conn *conn;
    ble_uuid16_t uuid;

    LOG_DBG("[N]GattcDbHdlDiscEvt[%u][%u]", event->conn_handle, event->type);

    bt_le_host_lock();

    conn = bt_le_acl_conn_find(event->conn_handle);
    if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
        LOG_INF("[N]GattcDbDiscNotConn[%u][%u]", event->conn_handle, BT_CONN_STATE_GET(conn));
        goto end;
    }

    /* Pointer comparison only (never dereference event->conn); cross-slot reuse can share gen. */
    if (conn != event->conn || conn->gen != event->conn_gen) {
        LOG_INF("[N]GattcDbDiscStale[%u][%u][%u]", event->conn_handle,
                event->conn_gen, conn->gen);
        goto end;
    }

    BT_LE_ASSERT(event->params);

    if (event->params->func == NULL) {
        LOG_WRN("[N]GattcDbDiscNoFunc[%u][%u]", event->conn_handle, event->type);
        goto end;
    }

    switch (event->type) {
    case GATTC_DISC_TYPE_SVC_BY_UUID:
        uuid.u.type = BLE_UUID_TYPE_16;
        uuid.value = event->uuid;

        handle_gattc_disc_svc_by_uuid(conn, &uuid, event->params);
        break;

    case GATTC_DISC_TYPE_INC_SVCS:
        handle_gattc_find_inc_svcs(conn, event->params);
        break;

    case GATTC_DISC_TYPE_CHRS_BY_UUID:
        uuid.u.type = BLE_UUID_TYPE_16;
        uuid.value = event->uuid;

        handle_gattc_disc_chrs(conn, &uuid, event->params);
        break;

    case GATTC_DISC_TYPE_ALL_CHRS:
        handle_gattc_disc_chrs(conn, NULL, event->params);
        break;

    default:
        BT_LE_ASSERT(0);
        break;
    }

end:
    bt_le_host_unlock();
}

int bt_le_nimble_gattc_db_disc_svc_by_uuid(struct bt_conn *conn, ble_uuid16_t *uuid,
                                           struct bt_gatt_discover_params *params)
{
    LOG_DBG("[N]GattcDbDiscSvcByUuid[%u]", conn->handle);

    return bt_le_nimble_gatt_post_disc_event(conn, uuid, params, GATTC_DISC_TYPE_SVC_BY_UUID);
}

int bt_le_nimble_gattc_db_find_inc_svcs(struct bt_conn *conn,
                                        struct bt_gatt_discover_params *params)
{
    LOG_DBG("[N]GattcDbFindIncSvcs[%u]", conn->handle);

    return bt_le_nimble_gatt_post_disc_event(conn, NULL, params, GATTC_DISC_TYPE_INC_SVCS);
}

int bt_le_nimble_gattc_db_disc_chrs_by_uuid(struct bt_conn *conn, ble_uuid16_t *uuid,
                                            struct bt_gatt_discover_params *params)
{
    LOG_DBG("[N]GattcDbDiscChrsByUuid[%u]", conn->handle);

    return bt_le_nimble_gatt_post_disc_event(conn, uuid, params, GATTC_DISC_TYPE_CHRS_BY_UUID);
}

int bt_le_nimble_gattc_db_disc_all_chrs(struct bt_conn *conn,
                                        struct bt_gatt_discover_params *params)
{
    LOG_DBG("[N]GattcDbDiscAllChrs[%u]", conn->handle);

    return bt_le_nimble_gatt_post_disc_event(conn, NULL, params, GATTC_DISC_TYPE_ALL_CHRS);
}

static int handle_gattc_disc_all_dscs(struct bt_conn *conn,
                                      struct bt_gatt_discover_params *params)
{
    struct bt_gatt_subscribe_params *sub_params;
    struct gattc_db_inc_svc *ainc_svc;
    struct bt_gatt_attr *found = NULL;
    struct bt_gatt_attr attr = {0};
    struct gattc_db_chrc *achrc;
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;
    int rc = 0;

    /* Note:
     * For MCC, the procedures will be:
     * - Find GMCS;
     * - Find all characteristics of GMCS;
     * - Enable notification of the characteristics;
     * - Find included service (e.g. OTS);
     *
     * In this case, we will post events to the ISO task for finding GMCS
     * and all its characteristics.
     * But for enabling notification, if auto discovery is enabled (which
     * is by default), the only thing needs to be done is updating the
     * ccc_handle of each characteristic. In this case, no event will be
     * posted to the ISO task, instead after finding all characteristics,
     * we will directly do subscribe.
     * And after all the subscription are done, we will post an event for
     * finding the included service.
     */

    sub_params = params->sub_params;
    BT_LE_ASSERT(sub_params);

    LOG_DBG("[N]GattcDbHdlDiscAllDscs[%u][%u]", conn->handle, sub_params->value_handle);

    adb = gattc_db_find(conn->handle);
    if (adb == NULL) {
        LOG_WRN("[N]GattcDiscAllDscsNotFound");
        rc = -ENODEV;
        goto end;
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
            if (sub_params->value_handle < ainc_svc->svc.start_handle ||
                    sub_params->value_handle > ainc_svc->svc.end_handle) {
                continue;
            }

            SYS_SLIST_FOR_EACH_CONTAINER(&ainc_svc->chrc_list, achrc, node) {
                if (achrc->chrc.val_handle == sub_params->value_handle) {
                    if (achrc->cccd.handle) {
                        attr.handle = achrc->cccd.handle;
                        found = &attr;
                    }

                    LOG_DBG("[N]GattcDbIncCccFound[%u]", achrc->cccd.handle);
                    goto end;
                }
            }
        }

        if (sub_params->value_handle < asvc->svc.start_handle ||
                sub_params->value_handle > asvc->svc.end_handle) {
            continue;
        }

        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->chrc_list, achrc, node) {
            if (achrc->chrc.val_handle == sub_params->value_handle) {
                LOG_DBG("[N]GattcDbCccLookup[%u][%u][%u][%u]",
                        asvc->svc.start_handle, asvc->svc.end_handle,
                        achrc->chrc.val_handle, achrc->cccd.handle);

                if (achrc->cccd.handle) {
                    attr.handle = achrc->cccd.handle;
                    found = &attr;
                }

                LOG_DBG("[N]GattcDbCccFound[%u]", achrc->cccd.handle);
                goto end;
            }
        }
    }

end:
    if (found == NULL && rc == 0) {
        /* Char missing, or char found with cccd.handle==0 — not success.
         * Returning 0 here made bt_gatt_subscribe() append a dead node. */
        rc = -ENODEV;
    }

    params->func(conn, found, params);

    /* Discovery writes each CCC once and bt_gatt_subscribe() does not write it, so a
     * CCC that an unsubscribe on this link turned off is written again here
     * (Bluedroid writes the CCC on every subscribe). A write that fails clears
     * cccd_write again (gatt.nrp.c); bt_gatt_subscribe() has already called subscribe(). */
    if (found != NULL && achrc->cccd_write == 0) {
        int err = bt_le_nimble_gattc_write_ccc(conn, sub_params);

        if (err) {
            LOG_WRN("[N]GattcDbCccReEnableFail[%u][%d]", sub_params->ccc_handle, err);
        } else {
            achrc->cccd_write = 1;
        }
    }

    return rc;
}

void bt_le_nimble_gattc_db_ccc_disabled(uint16_t conn_handle, uint16_t ccc_handle)
{
    struct gattc_db_inc_svc *ainc_svc;
    struct gattc_db_chrc *achrc;
    struct gattc_db_svc *asvc;
    struct gattc_db *adb;

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        return;
    }

    SYS_SLIST_FOR_EACH_CONTAINER(&adb->svc_list, asvc, node) {
        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->inc_svc_list, ainc_svc, node) {
            SYS_SLIST_FOR_EACH_CONTAINER(&ainc_svc->chrc_list, achrc, node) {
                if (achrc->cccd.handle == ccc_handle) {
                    achrc->cccd_write = 0;
                    return;
                }
            }
        }

        SYS_SLIST_FOR_EACH_CONTAINER(&asvc->chrc_list, achrc, node) {
            if (achrc->cccd.handle == ccc_handle) {
                achrc->cccd_write = 0;
                return;
            }
        }
    }
}

int bt_le_nimble_gattc_db_disc_all_dscs(struct bt_conn *conn,
                                        struct bt_gatt_discover_params *params)
{
    return handle_gattc_disc_all_dscs(conn, params);
}

int bt_le_nimble_gattc_db_auto_disc(uint16_t conn_handle)
{
    /* The GATTC procedures will be:
     * - Find all the primary services;
     * - Find if any service is included by each primary service;
     * - Find the characteristics of each Primary or Secondary service;
     * - Find the descriptor of each characteristic of each service.
     */
    struct gattc_db *adb;
    int rc = 0;

    LOG_DBG("[N]GattcDbAutoDisc[%u]", conn_handle);

    if (bt_le_host_is_stopping()) {
        LOG_WRN("[N]GattcDbHostStopping[%u]", conn_handle);
        return -ESHUTDOWN;
    }

    adb = gattc_db_find(conn_handle);
    if (adb) {
        /* Idempotent: caller's goal (disc running for this conn) is
         * already true. -EALREADY tells the API layer to map to success.
         */
        LOG_DBG("[N]GattcDbExist");
        return -EALREADY;
    }

    adb = gattc_db_add(conn_handle);
    if (adb == NULL) {
        LOG_ERR("[N]GattcDbFull");
        return -ENOMEM;
    }

    adb->status = DISC_IN_PROGRESS;

    rc = ble_gattc_disc_all_svcs(conn_handle, gattc_db_disc_all_svcs_cb_safe, adb);
    if (rc) {
        LOG_ERR("[N]GattcDbDiscAllSvcsFail[%d]", rc);

        /* Revert the previous addition of the GATT client database */
        gattc_db_del(adb);
    }

    return rc;
}

void bt_le_nimble_gattc_db_remove(uint16_t conn_handle)
{
    /* Note:
     * Even if the connection is disconnected, the GATT client database should
     * not be removed. And after the connection is re-established, no need to
     * re-discover the GATT client database which can save time.
     *
     * TODO:
     * If Service Change Indication is received, the GATT client database should
     * be removed and re-discovered.
     */
    struct gattc_db *adb = NULL;

    LOG_DBG("[N]GattcDbRemove[%u]", conn_handle);

    adb = gattc_db_find(conn_handle);
    if (adb == NULL) {
        /* Legitimate when the conn never ran auto-disc (e.g. pairing failed
         * or the app doesn't use GATT). Idempotent remove, not an error.
         */
        LOG_DBG("[N]GattcDbNotFoundToRemove[%u]", conn_handle);
        return;
    }

    gattc_db_del(adb);
}

size_t bt_le_nimble_gattc_db_report_busy(void)
{
    size_t busy = 0;

    for (size_t i = 0; i < ARRAY_SIZE(gattc_db); i++) {
        if (gattc_db[i].conn_handle != UINT16_MAX &&
                gattc_db[i].status != DISC_SUCCESS) {
            LOG_ERR("DeinitBusyGattcDb[%u][conn=%u][status=%u]",
                    i, gattc_db[i].conn_handle, gattc_db[i].status);
            busy++;
        }
    }

    return busy;
}

/* Runtime init (not static): the array is .bss (PSRAM-eligible), so a
 * deinit/init cycle must restart with every slot free. conn_handle 0 is a
 * valid handle, so the free marker is UINT16_MAX. */
void bt_le_nimble_gattc_db_init(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(gattc_db); i++) {
        gattc_db[i].conn_handle = UINT16_MAX;
        gattc_db[i].status = DISC_IDLE;
        gattc_db[i].node_cnt = 0;
        sys_slist_init(&gattc_db[i].svc_list);
    }
}

/* Free each slot's discovery nodes on deinit so an init/deinit/re-init cycle stays
 * leak-free (mirrors the Bluedroid bt_le_bluedroid_gatt_deinit). gattc_db_del is a
 * safe no-op on an already-free slot. */
void bt_le_nimble_gattc_db_deinit(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(gattc_db); i++) {
        gattc_db_del(&gattc_db[i]);
    }
}
