/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <stdlib.h>

#include <zephyr/autoconf.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/gatt.h>

#include <../host/conn_internal.h>

#include "os/os_mbuf.h"
#include "os/os_mempool.h"
#include "host/ble_att.h"
#include "host/ble_gatt.h"
#include "host/ble_hs_mbuf.h"

#include "nimble/init.h"
#include "nimble/server.h"

#include "common/host.h"
#include "common/audio_attr.h"

#include "../../../lib/include/lib_exports.h"

LOG_MODULE_REGISTER(LEA_ASCS, CONFIG_BT_ISO_LOG_LEVEL);

static const ble_uuid16_t ascs_uuid_ase_cp = BLE_UUID16_INIT(BT_UUID_ASCS_ASE_CP_VAL);
static const ble_uuid16_t ascs_uuid_ase_snk = BLE_UUID16_INIT(BT_UUID_ASCS_ASE_SNK_VAL);
static const ble_uuid16_t ascs_uuid_ase_src = BLE_UUID16_INIT(BT_UUID_ASCS_ASE_SRC_VAL);

static BT_AUDIO_EXT_RAM_BSS_ATTR uint16_t ase_control_point_handle;
static BT_AUDIO_EXT_RAM_BSS_ATTR uint16_t ase_snk_handle[CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT];
static BT_AUDIO_EXT_RAM_BSS_ATTR uint16_t ase_src_handle[CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT];

static struct ble_gatt_svc_def gatt_svc_ascs[] = {
    {
        /* Audio Stream Control Service */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(BT_UUID_ASCS_VAL),
        .includes = NULL,
        .characteristics = NULL,
    },
    {
        0, /* No more services. */
    },
};

static void ascs_svc_add_ase_cp_chr(struct ble_gatt_chr_def *chr)
{
    LOG_DBG("[N]AscsSvcAddAseCpChr");

    chr->uuid = &ascs_uuid_ase_cp.u;
    chr->access_cb = bt_le_nimble_gatts_access_cb_safe;
    chr->arg = NULL;
    chr->descriptors = NULL;    /* NULL if no descriptors. Do not include CCCD */
    chr->flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | \
                 BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;
    chr->min_key_size = 16;
    chr->val_handle = &ase_control_point_handle;
}

#if CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT > 0
static void ascs_svc_add_ase_snk_chr(struct ble_gatt_chr_def *chrs)
{
    for (size_t i = 0 ; i < CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT; i++) {
        struct ble_gatt_chr_def *chr = chrs + i;

        LOG_DBG("[N]AscsSvcAddAseSnkChr[%u]", i);

        chr->uuid = &ascs_uuid_ase_snk.u;
        chr->access_cb = bt_le_nimble_gatts_access_cb_safe;
        chr->arg = UINT_TO_POINTER(i);
        chr->descriptors = NULL;  /* NULL if no descriptors. Do not include CCCD */
        chr->flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;
        chr->min_key_size = 16;
        chr->val_handle = &ase_snk_handle[i];
    }
}
#endif /* CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT > 0 */

#if CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT > 0
static void ascs_svc_add_ase_src_chr(struct ble_gatt_chr_def *chrs)
{
    for (size_t i = 0 ; i < CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT; i++) {
        struct ble_gatt_chr_def *chr = chrs + i;

        LOG_DBG("[N]AscsSvcAddAseSrcChr[%u]", i);

        chr->uuid = &ascs_uuid_ase_src.u;
        chr->access_cb = bt_le_nimble_gatts_access_cb_safe;
        chr->arg = UINT_TO_POINTER(i);
        chr->descriptors = NULL;  /* NULL if no descriptors. Do not include CCCD */
        chr->flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;
        chr->min_key_size = 16;
        chr->val_handle = &ase_src_handle[i];
    }
}
#endif /* CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT > 0 */

static BT_AUDIO_EXT_RAM_BSS_ATTR bool ascs_registered;

int bt_le_nimble_ascs_attr_handle_set(void)
{
    struct bt_gatt_service *ascs_svc;
    struct bt_gatt_attr *attr;
    uint16_t start_handle = 0;
    uint16_t end_handle = 0;
    int rc;

    /* App may not register this svc (e.g. CAP Acceptor single mode keeps
     * unused capability built). Skip rather than fail audio_start.
     */
    rc = ble_gatts_find_svc(BLE_UUID16_DECLARE(BT_UUID_ASCS_VAL), NULL);
    if (rc) {
        LOG_DBG("[N]AscsNotInit");
        return 0;
    }

    ascs_svc = lib_ascs_svc_get();
    if (!ascs_svc) {
        LOG_ERR("[N]AscsSvcGetFail");
        return -ENODEV;
    }

    if (ase_control_point_handle < 2) {
        LOG_ERR("[N]AscsNoAttrHdl");
        return -ENODEV;
    }

    start_handle = ase_control_point_handle - 2;    /* server attr handle & char def handle */
#if CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT > 0
    end_handle = ase_src_handle[CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT - 1] + 1;  /* cccd attr handle */
#elif CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT > 0
    end_handle = ase_snk_handle[CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT - 1] + 1;  /* cccd attr handle */
#else
    end_handle = ase_control_point_handle + 1;  /* cccd attr handle */
#endif

    LOG_DBG("[N]AscsAttrHdlSet[%u][%u][%u]",
            start_handle, end_handle, ascs_svc->attr_count);

    for (size_t i = 0; i < ascs_svc->attr_count; i++) {
        (ascs_svc->attrs + i)->handle = start_handle + i;
    }

    /* Last attribute in ASCS */
    attr = ascs_svc->attrs + ascs_svc->attr_count - 1;

    if (attr->handle != end_handle) {
        LOG_ERR("[N]AscsMismatchAttrHhl[%u][%u][%u][%u]",
                start_handle, end_handle, attr->handle, ascs_svc->attr_count);
        return -1;
    }

    return 0;
}

static int ascs_svc_check(void)
{
    struct bt_gatt_service *ascs_svc;
    const struct bt_uuid_16 *uuid;
    bool chr_found;

    /* This function is used to make sure the characteristics within
     * the service exist in the service defined by Zephyr.
     */

    ascs_svc = lib_ascs_svc_get();
    if (!ascs_svc) {
        LOG_ERR("[N]AscsSvcGetFail");
        return -ENODEV;
    }

    LOG_DBG("[N]AscsSvcCheck");

    for (const struct ble_gatt_chr_def *chr = gatt_svc_ascs[0].characteristics;
            chr && chr->uuid; chr++) {
        const ble_uuid16_t *check = (const ble_uuid16_t *)chr->uuid;

        chr_found = false;

        for (size_t i = 0; i < ascs_svc->attr_count; i++) {
            uuid = (const struct bt_uuid_16 *)(ascs_svc->attrs + i)->uuid;

            if (uuid && uuid->uuid.type == BT_LE_NIMBLE_GATT_UUID_TO_Z(check->u.type) &&
                    uuid->val == check->value) {
                chr_found = true;
                break;
            }
        }

        if (chr_found == false) {
            LOG_ERR("[N]AscsChrNotFound[%04x]", check->value);
            return -1;
        }
    }

    return 0;
}

int bt_le_nimble_ascs_init(void)
{
    uint16_t chr_count;
    int rc;

    if (ascs_registered) {
        return 0;
    }

    if (bt_le_nimble_is_gatts_started()) {
        LOG_ERR("[N]AscsInitAfterStart");
        return -EBUSY;
    }

    /* An additional characteristic consist of all 0s indicating end of characteristics */
    chr_count = 1 + CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT + CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT + 1;

    LOG_DBG("[N]AscsInit[%u]", chr_count);

    gatt_svc_ascs[0].characteristics = bt_le_ext_calloc(chr_count, sizeof(struct ble_gatt_chr_def));
    BT_LE_ASSERT(gatt_svc_ascs[0].characteristics);

    ascs_svc_add_ase_cp_chr((void *)(gatt_svc_ascs[0].characteristics + 0));

#if CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT > 0
    ascs_svc_add_ase_snk_chr((void *)(gatt_svc_ascs[0].characteristics + 1));
#endif /* CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT > 0 */

#if CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT > 0
    ascs_svc_add_ase_src_chr((void *)(gatt_svc_ascs[0].characteristics + 1 + CONFIG_BT_ASCS_MAX_ASE_SNK_COUNT));
#endif /* CONFIG_BT_ASCS_MAX_ASE_SRC_COUNT > 0 */

    rc = bt_le_nimble_svc_add(gatt_svc_ascs);
    if (rc) {
        LOG_ERR("[N]AscsAddSvcsFail[%d]", rc);
        goto free;
    }

    ascs_registered = true;

    rc = ascs_svc_check();
    if (rc) {
        goto free;
    }

    return 0;

free:
    /* Once bt_le_nimble_svc_add() succeeds NimBLE keeps the svc_def pointer and
     * offers no per-service unregister, so an added service must be leaked
     * rather than freed into a dangling entry of its global list. */
    if (!ascs_registered) {
        if (gatt_svc_ascs[0].characteristics != NULL) {
            free((void *)gatt_svc_ascs[0].characteristics);
            gatt_svc_ascs[0].characteristics = NULL;
        }
    }
    return rc;
}

int bt_le_nimble_ascs_deinit(void)
{
    LOG_DBG("[N]AscsDeinit");
    return 0;
}
