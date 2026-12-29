/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef HOST_NIMBLE_PROFILE_CSIS_H_
#define HOST_NIMBLE_PROFILE_CSIS_H_

#include <stdint.h>
#include <stdbool.h>

#include <zephyr/bluetooth/audio/audio.h>
#include <zephyr/bluetooth/audio/csip.h>

#ifdef __cplusplus
extern "C" {
#endif

int bt_le_nimble_csis_attr_handle_set(void);

void bt_le_nimble_csis_state_reset(void);

bool bt_le_nimble_csis_is_registered(void);

int bt_le_nimble_csis_init(void *csis_svc, uint8_t count);

int bt_le_nimble_csis_deinit(void *csis_svc);

#ifdef __cplusplus
}
#endif

#endif /* HOST_NIMBLE_PROFILE_CSIS_H_ */
