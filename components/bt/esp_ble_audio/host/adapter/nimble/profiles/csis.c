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

#include <zephyr/bluetooth/audio/csip.h>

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

LOG_MODULE_REGISTER(LEA_CSIS, CONFIG_BT_ISO_LOG_LEVEL);

#define CSIS_SVC_COUNT      CONFIG_BT_CSIP_SET_MEMBER_MAX_INSTANCE_COUNT

#define CSIS_CHR_COUNT      (5 + 1)

#if CONFIG_BT_CSIP_SET_MEMBER_SIRK_NOTIFIABLE
#define CSIS_CHR_FLAGS_SIRK \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC)
#else /* CONFIG_BT_CSIP_SET_MEMBER_SIRK_NOTIFIABLE */
#define CSIS_CHR_FLAGS_SIRK \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)
#endif /* CONFIG_BT_CSIP_SET_MEMBER_SIRK_NOTIFIABLE */

#if CONFIG_BT_CSIP_SET_MEMBER_SIZE_NOTIFIABLE
#define CSIS_CHR_FLAGS_SET_SIZE \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC)
#else /* CONFIG_BT_CSIP_SET_MEMBER_SIZE_NOTIFIABLE */
#define CSIS_CHR_FLAGS_SET_SIZE \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)
#endif /* CONFIG_BT_CSIP_SET_MEMBER_SIZE_NOTIFIABLE */

#define CSIS_CHR_FLAGS_SET_LOCK \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC | \
     BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_WRITE_ENC)

#define CSIS_CHR_FLAGS_RANK \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)

#if CONFIG_BT_CSIP_SET_MEMBER_SET_NAME_NOTIFIABLE
#define CSIS_CHR_FLAGS_SET_NAME \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC)
#else /* CONFIG_BT_CSIP_SET_MEMBER_SET_NAME_NOTIFIABLE */
#define CSIS_CHR_FLAGS_SET_NAME \
    (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)
#endif /* CONFIG_BT_CSIP_SET_MEMBER_SET_NAME_NOTIFIABLE */

static const ble_uuid16_t csis_uuid_svc = BLE_UUID16_INIT(BT_UUID_CSIS_VAL);
static const ble_uuid16_t csis_uuid_sirk = BLE_UUID16_INIT(BT_UUID_CSIS_SIRK_VAL);
static const ble_uuid16_t csis_uuid_set_size = BLE_UUID16_INIT(BT_UUID_CSIS_SET_SIZE_VAL);
static const ble_uuid16_t csis_uuid_set_lock = BLE_UUID16_INIT(BT_UUID_CSIS_SET_LOCK_VAL);
static const ble_uuid16_t csis_uuid_rank = BLE_UUID16_INIT(BT_UUID_CSIS_RANK_VAL);
static const ble_uuid16_t csis_uuid_set_name = BLE_UUID16_INIT(BT_UUID_CSIS_SET_NAME_VAL);

static BT_AUDIO_EXT_RAM_BSS_ATTR struct csis_inst {
    struct bt_gatt_service *svc_p;
    uint16_t sirk_handle;
    uint16_t set_size_handle;
    uint16_t set_lock_handle;
    uint16_t rank_handle;
    uint16_t set_name_handle;
} csis_insts[CSIS_SVC_COUNT];

static BT_AUDIO_EXT_RAM_BSS_ATTR uint8_t csis_svc_count;

static BT_AUDIO_EXT_RAM_BSS_ATTR uint8_t csis_reg_count;
static BT_AUDIO_EXT_RAM_BSS_ATTR bool csis_registered;

bool bt_le_nimble_csis_is_registered(void)
{
    return csis_registered;
}

/* Extra one for terminating the CSIS service array */
static BT_AUDIO_EXT_RAM_BSS_ATTR struct ble_gatt_svc_def gatt_svc_csis[CSIS_SVC_COUNT + 1];

struct ble_gatt_svc_def *cas_get_included_csis(void *csis_svc_p)
{
    size_t i;

    LOG_DBG("[N]CasGetIncCsis[%u]", csis_svc_count);

    for (i = 0; i < csis_svc_count; i++) {
        if (csis_insts[i].svc_p == csis_svc_p) {
            break;
        }
    }

    if (i == csis_svc_count) {
        return NULL;
    }

    return &gatt_svc_csis[i];
}

static int csis_svc_check(void)
{
    const struct bt_uuid_16 *uuid;
    bool chr_found;

    /* This function is used to make sure the characteristics within
     * the service exist in the service defined by Zephyr.
     */

    LOG_DBG("[N]CsisSvcCheck[%u]", csis_svc_count);

    for (size_t i = 0; i < csis_svc_count; i++) {
        struct ble_gatt_svc_def *csis = &gatt_svc_csis[i];
        struct bt_gatt_service *svc = csis_insts[i].svc_p;

        BT_LE_ASSERT(svc);

        for (const struct ble_gatt_chr_def *chr = csis->characteristics;
                chr && chr->uuid; chr++) {
            const ble_uuid16_t *check = (const ble_uuid16_t *)chr->uuid;

            chr_found = false;

            for (size_t j = 0; j < svc->attr_count; j++) {
                uuid = (const struct bt_uuid_16 *)(svc->attrs + j)->uuid;

                if (uuid && uuid->uuid.type == BT_LE_NIMBLE_GATT_UUID_TO_Z(check->u.type) &&
                        uuid->val == check->value) {
                    chr_found = true;
                    break;
                }
            }

            if (chr_found == false) {
                LOG_ERR("[N]CsisChrNotFound[%u][%04x]", i, check->value);
                return -1;
            }
        }
    }

    return 0;
}

int bt_le_nimble_csis_attr_handle_set(void)
{
    uint16_t start_handle = 0;

    LOG_DBG("[N]CsisAttrHdlSet[%u]", csis_svc_count);

    for (size_t i = 0; i < csis_svc_count; i++) {
        struct bt_gatt_service *zsvc = csis_insts[i].svc_p;

        BT_LE_ASSERT(zsvc);

        /* Zero means no registration round ever covered this instance, so it is
         * absent from the ATT database and there is no range to anchor. Happens
         * when CSIS is first registered after the boot's ble_gatts_start(). */
        if (csis_insts[i].sirk_handle < 2) {
            LOG_ERR("[N]CsisNoAttrHdl[%u]", i);
            return -1;
        }

        /* SIRK is always the first characteristic, so its value handle anchors the range. */
        start_handle = csis_insts[i].sirk_handle - 2;    /* server attr handle & char def handle */

        LOG_DBG("[N]CsisInst[%u][%u][%u]", i, start_handle, zsvc->attr_count);

        for (size_t j = 0; j < zsvc->attr_count; j++) {
            (zsvc->attrs + j)->handle = start_handle + j;
        }

        /* Cross-check the last characteristic value against the handle NimBLE assigned, to
         * catch divergence between the lib's attribute layout and NimBLE's registration. The
         * last characteristic is no longer necessarily Rank, as optional ones may be absent.
         */
        for (size_t j = zsvc->attr_count; j-- > 0;) {
            const struct bt_uuid_16 *uuid = (const struct bt_uuid_16 *)(zsvc->attrs + j)->uuid;
            uint16_t chr_handle = 0;

            if (!uuid || uuid->uuid.type != BT_UUID_TYPE_16) {
                continue;
            }

            switch (uuid->val) {
            case BT_UUID_CSIS_SIRK_VAL:
                chr_handle = csis_insts[i].sirk_handle;
                break;
            case BT_UUID_CSIS_SET_SIZE_VAL:
                chr_handle = csis_insts[i].set_size_handle;
                break;
            case BT_UUID_CSIS_SET_LOCK_VAL:
                chr_handle = csis_insts[i].set_lock_handle;
                break;
            case BT_UUID_CSIS_RANK_VAL:
                chr_handle = csis_insts[i].rank_handle;
                break;
            case BT_UUID_CSIS_SET_NAME_VAL:
                chr_handle = csis_insts[i].set_name_handle;
                break;
            default:
                continue;
            }

            if ((zsvc->attrs + j)->handle != chr_handle) {
                LOG_ERR("[N]CsisMismatchAttrHdl[%u][%u][%u]",
                        i, (zsvc->attrs + j)->handle, chr_handle);
                return -1;
            }
            break;
        }
    }

    return 0;
}

static inline void csis_chr_init(struct ble_gatt_chr_def *chr,
                                 const ble_uuid16_t *uuid,
                                 uint16_t *val_handle,
                                 ble_gatt_chr_flags flags)
{
    LOG_DBG("[N]CsisChrInit[%04x]", uuid->value);

    chr->uuid = &uuid->u;
    chr->access_cb = bt_le_nimble_gatts_access_cb_safe;
    chr->arg = NULL;
    chr->descriptors = NULL;    /* NULL if no descriptors. Do not include CCCD */
    chr->flags = flags;
    chr->min_key_size = 16;
    chr->val_handle = val_handle;
}

static void csis_svc_init(struct csis_inst *inst,
                          struct ble_gatt_svc_def *svc,
                          const struct bt_gatt_service *zsvc)
{
    size_t chr_cnt = 0U;

    LOG_DBG("[N]CsisSvcInit");

    svc->type = BLE_GATT_SVC_TYPE_PRIMARY;
    svc->uuid = &csis_uuid_svc.u;
    svc->includes = NULL;

    svc->characteristics = bt_le_ext_calloc(CSIS_CHR_COUNT, sizeof(struct ble_gatt_chr_def));
    BT_LE_ASSERT(svc->characteristics);

    /* Build the NimBLE characteristics from the ones actually present in the Zephyr
     * service. Optional characteristics (set size, lock, rank) may be absent depending
     * on the registration parameters, so the layout is data-driven rather than fixed.
     */
    for (size_t i = 0; i < zsvc->attr_count; i++) {
        const struct bt_uuid_16 *uuid = (const struct bt_uuid_16 *)zsvc->attrs[i].uuid;

        if (!uuid || uuid->uuid.type != BT_UUID_TYPE_16) {
            continue;
        }

        switch (uuid->val) {
        case BT_UUID_CSIS_SIRK_VAL:
            csis_chr_init((void *)&svc->characteristics[chr_cnt++], &csis_uuid_sirk,
                          &inst->sirk_handle, CSIS_CHR_FLAGS_SIRK);
            break;
        case BT_UUID_CSIS_SET_SIZE_VAL:
            csis_chr_init((void *)&svc->characteristics[chr_cnt++], &csis_uuid_set_size,
                          &inst->set_size_handle, CSIS_CHR_FLAGS_SET_SIZE);
            break;
        case BT_UUID_CSIS_SET_LOCK_VAL:
            csis_chr_init((void *)&svc->characteristics[chr_cnt++], &csis_uuid_set_lock,
                          &inst->set_lock_handle, CSIS_CHR_FLAGS_SET_LOCK);
            break;
        case BT_UUID_CSIS_RANK_VAL:
            csis_chr_init((void *)&svc->characteristics[chr_cnt++], &csis_uuid_rank,
                          &inst->rank_handle, CSIS_CHR_FLAGS_RANK);
            break;
        case BT_UUID_CSIS_SET_NAME_VAL:
            csis_chr_init((void *)&svc->characteristics[chr_cnt++], &csis_uuid_set_name,
                          &inst->set_name_handle, CSIS_CHR_FLAGS_SET_NAME);
            break;
        default:
            break;
        }
    }

    /* svc->characteristics has CSIS_CHR_COUNT (= 5 + 1) slots: up to 5 real chars plus
     * a trailing zeroed slot that NimBLE requires as the NULL-uuid array terminator.
     * chr_cnt is the real-char count written via [chr_cnt++], so it must stay strictly
     * below CSIS_CHR_COUNT — chr_cnt == CSIS_CHR_COUNT means a write already clobbered
     * the terminator slot. Trips if the switch matches a 6th char: a new CSIS case added
     * without bumping the (5 + 1), or a duplicate UUID in the Zephyr service table.
     */
    BT_LE_ASSERT(chr_cnt < CSIS_CHR_COUNT);
}

void bt_le_nimble_csis_state_reset(void)
{
    csis_svc_count = 0;
}

int bt_le_nimble_csis_init(void *svc, uint8_t count)
{
    bool csis_added = false;
    int rc;

    LOG_DBG("[N]CsisInit[%u]", count);

    if (count == 0) {
        csis_svc_count = 0;

        if (csis_registered) {
            LOG_ERR("[N]CsisCountChanged[%u][0]", csis_reg_count);
            return -1;
        }

        return 0;
    }

    if (count > CSIS_SVC_COUNT) {
        LOG_ERR("[N]InvCsisCount[%u][%u]", count, CSIS_SVC_COUNT);
        return -1;
    }

    /* The attribute table is built by the boot's single ble_gatts_start(), so a
     * different instance count now needs a table this boot cannot produce. Fail
     * here, not later on a handle NimBLE never assigned. */
    if (csis_registered && count != csis_reg_count) {
        LOG_ERR("[N]CsisCountChanged[%u][%u]", csis_reg_count, count);
        return -1;
    }

    csis_svc_count = count;

    /* Refreshed every cycle: the lib frees and reallocates its service objects,
     * while the NimBLE defs below are built once and stay in the database. */
    for (size_t i = 0; i < csis_svc_count; i++) {
        csis_insts[i].svc_p = ((struct bt_gatt_service **)svc)[i];
    }

    if (csis_registered) {
        return 0;
    }

    if (bt_le_nimble_is_gatts_started()) {
        LOG_ERR("[N]CsisInitAfterStart");
        csis_svc_count = 0;
        return -EBUSY;
    }

    for (size_t i = 0; i < csis_svc_count; i++) {
        csis_svc_init(&csis_insts[i], &gatt_svc_csis[i], csis_insts[i].svc_p);
    }

    rc = bt_le_nimble_svc_add(gatt_svc_csis);
    if (rc) {
        LOG_ERR("[N]CsisAddSvcsFail[%d]", rc);
        goto free;
    }
    csis_added = true;

    rc = csis_svc_check();
    if (rc) {
        goto free;
    }

    csis_reg_count = count;
    csis_registered = true;

    return 0;

free:
    /* Once bt_le_nimble_svc_add() succeeds NimBLE keeps the svc_def pointer and
     * offers no per-service unregister, so an added service must be leaked
     * rather than freed into a dangling entry of its global list. */
    if (!csis_added) {
        for (size_t i = 0; i < csis_svc_count; i++) {
            if (gatt_svc_csis[i].characteristics != NULL) {
                free((void *)gatt_svc_csis[i].characteristics);
                gatt_svc_csis[i].characteristics = NULL;
            }
        }
    }
    csis_svc_count = 0;
    return rc;
}

int bt_le_nimble_csis_deinit(void *csis_svc)
{
    ARG_UNUSED(csis_svc);

    LOG_DBG("[N]CsisDeinit");
    return 0;
}
