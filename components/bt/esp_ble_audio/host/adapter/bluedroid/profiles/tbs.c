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
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/gatt.h>

#include "bluedroid/server.h"

#include "common/host.h"

#include "../../../lib/include/lib_exports.h"

LOG_MODULE_REGISTER(LEA_TBS, CONFIG_BT_ISO_LOG_LEVEL);

int bt_le_bluedroid_gtbs_init(void)
{
    struct bt_gatt_service *gtbs_svc;

    gtbs_svc = lib_gtbs_svc_get();
    if (!gtbs_svc) {
        LOG_ERR("[B]GtbsSvcGetFail");
        return -ENODEV;
    }

    bt_le_bluedroid_set_svc_in_progress(GTBS_IN_PROGRESS);

    return bt_le_bluedroid_svc_init(gtbs_svc);
}

int bt_le_bluedroid_gtbs_deinit(void)
{
    struct bt_gatt_service *gtbs_svc;

    LOG_DBG("[B]GtbsDeinit");

    gtbs_svc = lib_gtbs_svc_get();
    if (!gtbs_svc) {
        LOG_ERR("[B]GtbsSvcGetFail");
        return -ENODEV;
    }

    return bt_le_bluedroid_svc_deinit(gtbs_svc);
}

int bt_le_bluedroid_gtbs_start(void)
{
    struct bt_gatt_service *gtbs_svc;

    gtbs_svc = lib_gtbs_svc_get();
    if (!gtbs_svc) {
        LOG_ERR("[B]GtbsSvcGetFail");
        return -ENODEV;
    }

    bt_le_bluedroid_set_svc_in_progress(GTBS_IN_PROGRESS);

    return bt_le_bluedroid_svc_start(gtbs_svc);
}

int bt_le_bluedroid_tbs_init(uint8_t bearer_index)
{
#if CONFIG_BT_TBS_BEARER_COUNT > 0
    struct bt_gatt_service *tbs_list;

    if (bearer_index >= CONFIG_BT_TBS_BEARER_COUNT) {
        LOG_ERR("[B]TbsInvBearerIdx[%u]", bearer_index);
        return -EINVAL;
    }

    tbs_list = lib_tbs_server_list_get();
    if (!tbs_list) {
        return 0;
    }

    if (tbs_list[bearer_index].attrs == NULL || tbs_list[bearer_index].attr_count == 0) {
        LOG_ERR("[B]TbsNotReg[%u]", bearer_index);
        return -ENODEV;
    }

    if (tbs_list[bearer_index].attrs[0].handle != 0) {
        return 0;
    }

    bt_le_bluedroid_set_svc_in_progress(TBS_IN_PROGRESS);

    return bt_le_bluedroid_svc_init(&tbs_list[bearer_index]);
#else /* CONFIG_BT_TBS_BEARER_COUNT > 0 */
    ARG_UNUSED(bearer_index);
    return -EINVAL;
#endif /* CONFIG_BT_TBS_BEARER_COUNT > 0 */
}

int bt_le_bluedroid_tbs_deinit(uint8_t bearer_index)
{
#if CONFIG_BT_TBS_BEARER_COUNT > 0
    struct bt_gatt_service *tbs_list;
#endif /* CONFIG_BT_TBS_BEARER_COUNT > 0 */

    LOG_DBG("[B]TbsDeinit[%u]", bearer_index);

#if CONFIG_BT_TBS_BEARER_COUNT > 0
    if (bearer_index < CONFIG_BT_TBS_BEARER_COUNT) {
        tbs_list = lib_tbs_server_list_get();
        if (!tbs_list) {
            return 0;
        }

        return bt_le_bluedroid_svc_deinit(&tbs_list[bearer_index]);
    }
#endif /* CONFIG_BT_TBS_BEARER_COUNT > 0 */

    LOG_ERR("[B]TbsInvBearerIdx[%u]", bearer_index);
    return -EINVAL;
}

int bt_le_bluedroid_tbs_start(void)
{
    struct bt_gatt_service *tbs_list;
    int err;

    /* NULL when BEARER_COUNT==0 (GTBS-only build): nothing discrete to start. */
    tbs_list = lib_tbs_server_list_get();
    if (!tbs_list) {
        return 0;
    }

    bt_le_bluedroid_set_svc_in_progress(TBS_IN_PROGRESS);

    for (int i = 0; i < CONFIG_BT_TBS_BEARER_COUNT; i++) {
        err = bt_le_bluedroid_svc_start(&tbs_list[i]);
        if (err) {
            return err;
        }
    }

    return 0;
}
