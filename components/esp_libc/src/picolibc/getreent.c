/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include "esp_cpu.h"
#include "esp_macros.h"

void *__getreent(void)
{
    /*
     * The linker script provides the basic _reent fields
     * used to access errno and stdin/stdout/stderr.
     *
     * Note: if code accesses other fields in struct _reent
     * that are not intended to be "public," data corruption may occur.
     */
    uintptr_t threadptr = (uintptr_t)esp_cpu_get_threadptr();
#if __XTENSA__
    // On Xtensa, TLS data starts the aligned TCB size (8) above THREADPTR, see uxInitialiseStackTLS()
    extern char _tls_section_alignment;
    threadptr += ESP_ALIGN_UP(8, (uintptr_t)&_tls_section_alignment);
#endif
    return (void *)threadptr;
}
