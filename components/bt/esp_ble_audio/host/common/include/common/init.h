/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef HOST_COMMON_INIT_H_
#define HOST_COMMON_INIT_H_

#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"

#include "../../../lib/include/lib_exports.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Defer LE Audio service add from host init to the application
 * register call (esp_ble_audio_*_register). Lets the firmware keep
 * unused capabilities built in without exposing their attributes
 * before the app provides backing state.
 */
#define BLE_AUDIO_SVC_DEFERRED_ADD  1

/* Minimum value required by BAP.
 * 64 octets is not enough for running 4 ASEs.
 * Hence use 128 as the default value here.
 */
#define BLE_AUDIO_ATT_MTU_MIN       128

struct bt_csip_set_member_svc_inst;

struct bt_le_audio_start_info {
#if CONFIG_BT_CSIP_SET_MEMBER
    struct {
        struct bt_csip_set_member_svc_inst *svc_inst;
        bool included_by_cas;
    } csis_insts[CONFIG_BT_CSIP_SET_MEMBER_MAX_INSTANCE_COUNT];
#endif /* CONFIG_BT_CSIP_SET_MEMBER */
    uint8_t dummy;  /*!< Dummy field to avoid empty struct */
};

int bt_le_audio_init(void);

void bt_le_audio_deinit(void);

int bt_le_ascs_init(void);

int bt_le_ascs_deinit(void);

int bt_le_pacs_init(void);

int bt_le_pacs_deinit(void);

int bt_le_csis_deinit(const void *svc_inst);

int bt_le_bass_init(void);

int bt_le_bass_deinit(void);

int bt_le_tmas_init(void);

int bt_le_gtbs_init(void);

int bt_le_gtbs_deinit(void);

int bt_le_tbs_init(uint8_t bearer_index);

int bt_le_tbs_deinit(uint8_t bearer_index);

int bt_le_has_init(void);

int bt_le_media_proxy_pl_init(void);

int bt_le_vcp_vol_rend_init(void);

int bt_le_micp_mic_dev_init(void);

int bt_le_audio_start(void *info);

bool bt_le_audio_is_started(void);

bool bt_le_audio_gmas_role_locked(void);

uint32_t bt_le_audio_init_gen_get(void);

bool bt_le_audio_svc_add_allowed(uint16_t svc_uuid);

void bt_le_audio_lib_compressed_out(uint8_t log_level, uint32_t log_index, size_t arg_cnt, ...);

void bt_le_audio_lib_compressed_buf_out(uint8_t log_level, uint32_t log_index, uint8_t buf_idx,
                                        const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HOST_COMMON_INIT_H_ */
