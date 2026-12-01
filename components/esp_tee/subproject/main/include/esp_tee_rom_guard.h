/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Snapshot the TEE-safe ROM pointer values. Run during TEE init, before the REE. */
void esp_tee_rom_guard_init(void);

/* Install TEE-safe values / restore the REE values. Called on every REE<->TEE
 * transition (service entry/return and REE interrupt excursions). */
void esp_tee_rom_guard_install(void);
void esp_tee_rom_guard_restore(void);

#ifdef __cplusplus
}
#endif
