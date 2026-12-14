/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef HOST_NIMBLE_PROFILE_TMAS_H_
#define HOST_NIMBLE_PROFILE_TMAS_H_

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

int bt_le_nimble_tmas_attr_handle_set(void);

bool bt_le_nimble_tmas_is_registered(void);

int bt_le_nimble_tmas_init(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_NIMBLE_PROFILE_TMAS_H_ */
