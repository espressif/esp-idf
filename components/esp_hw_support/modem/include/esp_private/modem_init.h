/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Early modem domain bring-up, for the bootloader.
 *
 * Runs before `pmu_init`, so it also establishes the ACTIVE ICG configuration
 * that the bootloader's first `regi2c` transfer depends on. Call it before any
 * modem register or regi2c access.
 *
 * A CPU- or CORE-level reset leaves the modem domain alive, and the bootloader
 * cannot rely on a modem-domain state inherited from the previous boot.
 */
void esp_modem_domain_init_early(void);

/**
 * @brief Late modem domain bring-up, for the application.
 *
 * Call before `esp_rtc_init()` / `pmu_init()`.
 *
 * - Where needed: pulse a software modem-domain reset after CPU-/CORE-level
 *   reset (e.g. older non-OTA'd bootloader). Skip that pulse on SYS-level
 *   reset (hardware already cleared the domain); still run ungate/XTAL when
 *   required.
 * - Do not repeat ICG preinit: `pmu_init()` sets the ACTIVE code, and assigning
 *   an ACTIVE-only map here would shrink it until `modem_clock_module_enable()`
 *   ORs in the full config.
 */
void esp_modem_domain_init_late(void);

#ifdef __cplusplus
}
#endif
