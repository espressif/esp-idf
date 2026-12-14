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

LOG_MODULE_REGISTER(LEA_HAS, CONFIG_BT_ISO_LOG_LEVEL);

static const ble_uuid16_t has_uuid_features = BLE_UUID16_INIT(BT_UUID_HAS_HEARING_AID_FEATURES_VAL);
#if CONFIG_BT_HAS_PRESET_SUPPORT
static const ble_uuid16_t has_uuid_control_point = BLE_UUID16_INIT(BT_UUID_HAS_PRESET_CONTROL_POINT_VAL);
#endif /* CONFIG_BT_HAS_PRESET_SUPPORT */
#if CONFIG_BT_HAS_ACTIVE_PRESET_INDEX
static const ble_uuid16_t has_uuid_preset_index = BLE_UUID16_INIT(BT_UUID_HAS_ACTIVE_PRESET_INDEX_VAL);
#endif /* CONFIG_BT_HAS_ACTIVE_PRESET_INDEX */

static BT_AUDIO_EXT_RAM_BSS_ATTR uint16_t has_features_handle;
#if CONFIG_BT_HAS_PRESET_SUPPORT
static BT_AUDIO_EXT_RAM_BSS_ATTR uint16_t has_control_point_handle;
#endif /* CONFIG_BT_HAS_PRESET_SUPPORT */
#if CONFIG_BT_HAS_ACTIVE_PRESET_INDEX
static BT_AUDIO_EXT_RAM_BSS_ATTR uint16_t has_preset_index_handle;
#endif /* CONFIG_BT_HAS_ACTIVE_PRESET_INDEX */

static struct ble_gatt_svc_def gatt_svc_has[] = {
    {
        /* Hearing Access Service */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(BT_UUID_HAS_VAL),
        .includes = NULL,
        .characteristics = NULL,
    },
    {
        0, /* No more services. */
    },
};

static void has_svc_add_features_chr(struct ble_gatt_chr_def *chr)
{
    chr->uuid = &has_uuid_features.u;
    chr->access_cb = bt_le_nimble_gatts_access_cb_safe;
    chr->arg = NULL;
    chr->descriptors = NULL;    /* NULL if no descriptors. Do not include CCCD */
#if CONFIG_BT_HAS_FEATURES_NOTIFIABLE
    chr->flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;
#else /* CONFIG_BT_HAS_FEATURES_NOTIFIABLE */
    chr->flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC;
#endif /* CONFIG_BT_HAS_FEATURES_NOTIFIABLE */
    chr->min_key_size = 16;
    chr->val_handle = &has_features_handle;

    LOG_DBG("[N]HasSvcAddFeatChr[%04x]", chr->flags);
}

#if CONFIG_BT_HAS_PRESET_SUPPORT
static void has_svc_add_control_point_chr(struct ble_gatt_chr_def *chr)
{
    chr->uuid = &has_uuid_control_point.u;
    chr->access_cb = bt_le_nimble_gatts_access_cb_safe;
    chr->arg = NULL;
    chr->descriptors = NULL;    /* NULL if no descriptors. Do not include CCCD */
#if CONFIG_BT_HAS_PRESET_CONTROL_POINT_NOTIFIABLE
    chr->flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_INDICATE |
                 BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;
#else /* CONFIG_BT_HAS_PRESET_CONTROL_POINT_NOTIFIABLE */
    chr->flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_INDICATE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;
#endif /* CONFIG_BT_HAS_PRESET_CONTROL_POINT_NOTIFIABLE */
    chr->min_key_size = 16;
    chr->val_handle = &has_control_point_handle;

    LOG_DBG("[N]HasSvcAddControlPointChr[%04x]", chr->flags);
}
#endif /* CONFIG_BT_HAS_PRESET_SUPPORT */

#if CONFIG_BT_HAS_ACTIVE_PRESET_INDEX
static void has_svc_add_preset_index_chr(struct ble_gatt_chr_def *chr)
{
    LOG_DBG("[N]HasSvcAddPresetIndexChr");

    chr->uuid = &has_uuid_preset_index.u;
    chr->access_cb = bt_le_nimble_gatts_access_cb_safe;
    chr->arg = NULL;
    chr->descriptors = NULL;    /* NULL if no descriptors. Do not include CCCD */
    chr->flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;
    chr->min_key_size = 16;
    chr->val_handle = &has_preset_index_handle;
}
#endif /* CONFIG_BT_HAS_ACTIVE_PRESET_INDEX */

static BT_AUDIO_EXT_RAM_BSS_ATTR bool has_registered;

bool bt_le_nimble_has_is_registered(void)
{
    return has_registered;
}

int bt_le_nimble_has_attr_handle_set(void)
{
    struct bt_gatt_service *has_svc;
    struct bt_gatt_attr *attr;
    uint16_t start_handle = 0;
    uint16_t end_handle = 0;
    int rc;

    /* App may not register this svc (e.g. CAP Acceptor single mode keeps
     * unused capability built). Skip rather than fail audio_start.
     */
    rc = ble_gatts_find_svc(BLE_UUID16_DECLARE(BT_UUID_HAS_VAL), &start_handle);
    if (rc) {
        LOG_DBG("[N]HasNotInit");
        return 0;
    }

    has_svc = lib_has_svc_get();
    if (!has_svc) {
        LOG_ERR("[N]HasSvcGetFail");
        return -ENODEV;
    }
    BT_LE_ASSERT(has_svc->attr_count > 0);

#if CONFIG_BT_HAS_ACTIVE_PRESET_INDEX
    BT_LE_ASSERT(has_preset_index_handle >= 2);
    end_handle = has_preset_index_handle + 1; /* cccd attr handle */
#elif CONFIG_BT_HAS_PRESET_SUPPORT
    BT_LE_ASSERT(has_control_point_handle >= 2);
    end_handle = has_control_point_handle + 1; /* cccd attr handle */
#elif CONFIG_BT_HAS_FEATURES_NOTIFIABLE
    BT_LE_ASSERT(has_features_handle >= 2);
    end_handle = has_features_handle + 1; /* cccd attr handle */
#else
    BT_LE_ASSERT(has_features_handle >= 2);
    end_handle = has_features_handle;
#endif

    LOG_DBG("[N]HasAttrHdlSet[%u][%u][%u]",
            start_handle, end_handle, has_svc->attr_count);

    for (size_t i = 0; i < has_svc->attr_count; i++) {
        (has_svc->attrs + i)->handle = start_handle + i;
    }

    /* Last attribute in HAS */
    attr = has_svc->attrs + has_svc->attr_count - 1;

    if (attr->handle != end_handle) {
        LOG_ERR("[N]HasMismatchAttrHdl[%u][%u][%u][%u]",
                start_handle, end_handle, attr->handle, has_svc->attr_count);
        return -1;
    }

    return 0;
}

static int has_svc_check(void)
{
    struct bt_gatt_service *has_svc;
    const struct bt_uuid_16 *uuid;
    bool chr_found;

    /* This function is used to make sure the characteristics within
     * the service exist in the service defined by Zephyr.
     */

    has_svc = lib_has_svc_get();
    if (!has_svc) {
        LOG_ERR("[N]HasSvcGetFail");
        return -ENODEV;
    }

    LOG_DBG("[N]HasSvcCheck");

    for (const struct ble_gatt_chr_def *chr = gatt_svc_has[0].characteristics;
            chr && chr->uuid; chr++) {
        const ble_uuid16_t *check = (const ble_uuid16_t *)chr->uuid;

        chr_found = false;

        for (size_t i = 0; i < has_svc->attr_count; i++) {
            uuid = (const struct bt_uuid_16 *)(has_svc->attrs + i)->uuid;

            if (uuid && uuid->uuid.type == BT_LE_NIMBLE_GATT_UUID_TO_Z(check->u.type) &&
                    uuid->val == check->value) {
                chr_found = true;
                break;
            }
        }

        if (chr_found == false) {
            LOG_ERR("[N]HasChrNotFound[%04x]", check->value);
            return -1;
        }
    }

    return 0;
}

int bt_le_nimble_has_init(void)
{
    uint8_t chr_count;
    uint8_t chr_idx = 0;
    int rc;

    if (has_registered) {
        return 0;
    }

    if (bt_le_nimble_is_gatts_started()) {
        LOG_ERR("[N]HasInitAfterStart");
        return -EBUSY;
    }

    /* Features, the optional Preset Control Point and Active Preset Index, and an
     * all-0 entry ending the characteristics; the lib table has the same set. */
    chr_count = 1 + 1;
#if CONFIG_BT_HAS_PRESET_SUPPORT
    chr_count += 1;
#endif /* CONFIG_BT_HAS_PRESET_SUPPORT */
#if CONFIG_BT_HAS_ACTIVE_PRESET_INDEX
    chr_count += 1;
#endif /* CONFIG_BT_HAS_ACTIVE_PRESET_INDEX */

    LOG_DBG("[N]HasInit[%u]", chr_count);

    gatt_svc_has->characteristics = bt_le_ext_calloc(chr_count, sizeof(struct ble_gatt_chr_def));
    BT_LE_ASSERT(gatt_svc_has->characteristics);

    has_svc_add_features_chr((void *)(gatt_svc_has->characteristics + chr_idx++));

#if CONFIG_BT_HAS_PRESET_SUPPORT
    has_svc_add_control_point_chr((void *)(gatt_svc_has->characteristics + chr_idx++));
#endif /* CONFIG_BT_HAS_PRESET_SUPPORT */

#if CONFIG_BT_HAS_ACTIVE_PRESET_INDEX
    has_svc_add_preset_index_chr((void *)(gatt_svc_has->characteristics + chr_idx++));
#endif /* CONFIG_BT_HAS_ACTIVE_PRESET_INDEX */

    rc = bt_le_nimble_svc_add(gatt_svc_has);
    if (rc) {
        LOG_ERR("[N]HasAddSvcsFail[%d]", rc);
        goto free;
    }

    has_registered = true;

    rc = has_svc_check();
    if (rc) {
        goto free;
    }

    return 0;

free:
    /* Once bt_le_nimble_svc_add() succeeds NimBLE keeps the svc_def pointer and
     * offers no per-service unregister, so an added service must be leaked
     * rather than freed into a dangling entry of its global list. */
    if (!has_registered) {
        if (gatt_svc_has->characteristics != NULL) {
            free((void *)gatt_svc_has->characteristics);
            gatt_svc_has->characteristics = NULL;
        }
    }
    return rc;
}
