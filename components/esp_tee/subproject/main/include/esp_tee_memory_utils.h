/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "esp_attr.h"
#include "soc/soc.h"
#include "soc/ext_mem_defs.h"
#include "esp_tee.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ESP_TEE_BUF_OK   0x5A5AA5A5U

#if __has_attribute(noipa)
#define ESP_TEE_NOIPA_ATTR   __attribute__((noipa, unused))
#else
#define ESP_TEE_NOIPA_ATTR   __attribute__((noinline, unused))
#endif

/* TODO: Revisit these bounds for high-performance RISC-V SoCs (e.g. ESP32-P4,
 * ESP32-S31) with different memory maps than current ESP-TEE targets.
 */
/* NOTE: Out-of-line (noipa) so each call, incl. ESP_FAULT_ASSERT re-checks, runs the check */
static ESP_TEE_NOIPA_ATTR uint32_t esp_tee_buf_in_ree_chk(const void *p, size_t len)
{
    uintptr_t start = (uintptr_t)p;

    /* Reject zero-length and overflow */
    if (len == 0 || len > (SIZE_MAX - start)) {
        return 0;
    }

    uintptr_t end = start + len;
    bool in_ree = ((start >= SOC_NS_IDRAM_START && end <= SOC_NS_IDRAM_END) ||
                   (start >= SOC_S_DROM_HIGH && end <= SOC_S_MMU_MMAP_RESV_START_VADDR)
#if SOC_RTC_MEM_SUPPORTED
                   || (start >= SOC_RTC_DATA_LOW && end <= SOC_RTC_DATA_HIGH)
#endif
                  );
    return in_ree ? ESP_TEE_BUF_OK : 0;
}

FORCE_INLINE_ATTR bool esp_tee_buf_in_ree(const void *p, size_t len)
{
    return esp_tee_buf_in_ree_chk(p, len) == ESP_TEE_BUF_OK;
}

FORCE_INLINE_ATTR bool esp_tee_ptr_in_ree(const void *p)
{
    return esp_tee_buf_in_ree(p, 4);
}

/* NOTE: re-points a REE string argument at a TEE-resident copy.
 * Validating the containing struct does not validate pointers stored inside it, so the
 * source is range-checked here. Returns false if it is not REE-resident; callers must
 * reject the request in that case. */
FORCE_INLINE_ATTR bool tee_snapshot_ree_str(const char **name, char *buf, size_t buf_len)
{
    const char *src = *name;
    if (src == NULL || buf_len == 0) {
        return true;
    }

    if (!esp_tee_buf_in_ree(src, buf_len)) {
        return false;
    }

    memcpy(buf, src, buf_len);
    buf[buf_len - 1] = '\0';

    *name = buf;
    return true;
}

#ifdef __cplusplus
}
#endif
