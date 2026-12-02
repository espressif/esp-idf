/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Espressif custom CSRs, for C and assembly code */

#pragma once

#include "sdkconfig.h"
#include "soc/soc_caps.h"

/* CPU hints */
#define CSR_ESP_MHINT            0x7C5
#if SOC_ASYNCHRONOUS_BUS_ERROR_MODE
/* Makes load and store bus errors synchronous */
#define MHINT_SBE                (1 << 20)
#endif /* SOC_ASYNCHRONOUS_BUS_ERROR_MODE */

/* Extended machine status */
#define CSR_ESP_MXSTATUS         0x7C0

#if SOC_BRANCH_PREDICTOR_SUPPORTED
/* Hardware configuration, for example the branch predictor */
#define CSR_ESP_MHCR             0x7C1
#endif /* SOC_BRANCH_PREDICTOR_SUPPORTED */

/* Bus error exceptions */
#define CSR_ESP_MEXSTATUS        0x7E1
#define CSR_ESP_LDPC0            0xBE0
#define CSR_ESP_LDPC1            0xBE1
#define CSR_ESP_STPC0            0xBF0
#define CSR_ESP_STPC1            0xBF1
#define CSR_ESP_STPC2            0xBF2

/* Current privilege mode */
#if CONFIG_IDF_TARGET_ESP32C6 || CONFIG_IDF_TARGET_ESP32H2 || CONFIG_IDF_TARGET_ESP32H21
#define CSR_ESP_PRV_MODE         0xC10
#else
#define CSR_ESP_PRV_MODE         0x810
#endif

/* Physical memory attributes (PMA) */
#define CSR_ESP_PMACFG0          0xBC0
#define CSR_ESP_PMAADDR0         0xBD0

#if SOC_CPU_HAS_CSR_PC
/* Performance counters */
#define CSR_ESP_PCER_MACHINE     0x7E0
#define CSR_ESP_PCMR_MACHINE     0x7E1
#define CSR_ESP_PCCR_MACHINE     0x7E2
#define CSR_ESP_CPU_TESTBUS_CTRL 0x7E3
#define CSR_ESP_PCER_USER        0x800
#define CSR_ESP_PCMR_USER        0x801
#define CSR_ESP_PCCR_USER        0x802
#endif /* SOC_CPU_HAS_CSR_PC */

#if SOC_DEDICATED_GPIO_SUPPORTED
/* Dedicated GPIO */
#define CSR_ESP_GPIO_OEN_USER    0x803
#define CSR_ESP_GPIO_IN_USER     0x804
#define CSR_ESP_GPIO_OUT_USER    0x805
#endif /* SOC_DEDICATED_GPIO_SUPPORTED */

#if ( SOC_CPU_COPROC_NUM > 0 )
/* Reason for an illegal instruction exception */
#define CSR_ESP_EXT_ILL          0x7F0
#endif /* SOC_CPU_COPROC_NUM > 0 */

#if SOC_CPU_HAS_HWLOOP
/* Bits 1 and 0 hold the state */
#define CSR_ESP_HWLP_STATE       0x7F1
#define HWLP_OFF_STATE           0
#define HWLP_INITIAL_STATE       1
#define HWLP_CLEAN_STATE         2
#define HWLP_DIRTY_STATE         3

#define CSR_ESP_LOOP0_START_ADDR 0x7C6
#define CSR_ESP_LOOP0_END_ADDR   0x7C7
#define CSR_ESP_LOOP0_COUNT      0x7C8
#define CSR_ESP_LOOP1_START_ADDR 0x7C9
#define CSR_ESP_LOOP1_END_ADDR   0x7CA
#define CSR_ESP_LOOP1_COUNT      0x7CB
#endif /* SOC_CPU_HAS_HWLOOP */

#if SOC_CPU_HAS_PIE
/* Bits 1 and 0 hold the state, with the values of HWLP_*_STATE */
#define CSR_ESP_PIE_STATE        0x7F2
#endif /* SOC_CPU_HAS_PIE */

#if SOC_CPU_HAS_DSP
#define CSR_ESP_DSP_XACC_L       0x806
#define CSR_ESP_DSP_XACC_H       0x807
#define CSR_ESP_DSP_SAR          0x809
#define CSR_ESP_DSP_STATUS       0x80A
/* Bits 1 and 0 hold the state, which is 0 for off, 1 for initial, 2 for clean and 3 for dirty */
#define CSR_ESP_DSP_STATE        0x7F3
#define CSR_ESP_DSP_STATE_MASK   0x3
#endif /* SOC_CPU_HAS_DSP */
