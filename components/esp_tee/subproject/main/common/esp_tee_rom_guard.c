/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdarg.h>
#include <string.h>

#include "esp_rom_caps.h"

#include "rom/cache.h"
#include "rom/spi_flash.h"
#include "esp_rom_spiflash.h"
#include "rom_patch_tlsf.h"

#include "esp_tee.h"

/* The ROM, shared with the REE, dispatches through function pointers in
 * REE-writable ROM RAM. Point them at TEE copies while the TEE runs. */

static const struct cache_internal_stub_table *s_cache_tbl;     /* ROM default (both worlds use it) */
static spiflash_legacy_funcs_t s_funcs_tee;                     /* TEE copy */
static const spiflash_legacy_funcs_t *s_funcs_rom;              /* ROM default, restored for the REE */
static esp_rom_spiflash_legacy_data_t s_data_tee;               /* TEE copy (trusted layout) */
static esp_rom_spiflash_legacy_data_t *s_data_rom;              /* ROM default, restored for the REE */

/* TEE-local esp_rom_printf, off the shared ROM pointers. */
extern int esp_rom_vprintf(const char *fmt, va_list ap);

int esp_rom_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = esp_rom_vprintf(fmt, ap);
    va_end(ap);
    return ret;
}

void esp_tee_rom_guard_init(void)
{
    s_cache_tbl = rom_cache_internal_table_ptr;
    s_funcs_rom = rom_spiflash_legacy_funcs;
    s_data_rom = rom_spiflash_legacy_data;

    /* Copy the ROM defaults (in REE-writable ROM RAM) into TEE memory. */
    memcpy(&s_funcs_tee, s_funcs_rom, sizeof(s_funcs_tee));
    memcpy(&s_data_tee, s_data_rom, sizeof(s_data_tee));
}

void esp_tee_rom_guard_install(void)
{
    rom_cache_internal_table_ptr = s_cache_tbl;
    rom_spiflash_legacy_funcs = &s_funcs_tee;

    /* Track the REE's flash timing, keep the trusted layout: a bad timing
     * value only garbles a read (DoS), it cannot change the flash address. */
    memcpy(s_data_tee.dummy_len_plus, s_data_rom->dummy_len_plus, sizeof(s_data_tee.dummy_len_plus));
    rom_spiflash_legacy_data = &s_data_tee;

    tlsf_poison_fill_pfunc_set(NULL);
}

void esp_tee_rom_guard_restore(void)
{
    rom_cache_internal_table_ptr = s_cache_tbl;
    rom_spiflash_legacy_funcs = s_funcs_rom;
    rom_spiflash_legacy_data = s_data_rom;

    tlsf_poison_fill_pfunc_set((poison_fill_pfunc_t)esp_tee_app_config.ns_heap_poison_fill);
}
