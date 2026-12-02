/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
    #include "soc/soc_caps.h"

#if SOC_CPU_HAS_DSP

    #include "riscv/csr.h"

    /**
     * @brief Let's allow a small subset of registers to be used in the macro below
     */
    .set regnum_a0, 10
    .set regnum_a1, 11
    .set regnum_a2, 12
    .set regnum_a3, 13
    .set regnum_a4, 14
    .set regnum_a5, 15
    .set regnum_a6, 16
    .set regnum_a7, 17

    /**
     * @brief The toolchain doesn't support DSP instructions yet, define it as a constant.
     */
    .macro macs32  _rs1, _rs2
        .word ( ( regnum_\_rs1 << 15 ) | ( regnum_\_rs2 << 20) | 0b100<<12 | 0b1011011 )
    .endm

    .global g_dsp_constant

    /**
     * @brief Multiply the given ID by the global constant defined as g_dsp_constant.
     * NOTE: The goal of the function is not to be fast and efficient, on the contrary, it needs to be
     * slow and long so that it will be preempted.
     *
     * Parameters:
     *  a0: 32-bit id
     *
     * Returns:
     *  a0: multiplied value
     */
    .globl dsp_id_mul
dsp_id_mul:
    csrw CSR_ESP_DSP_SAR, zero
    csrw CSR_ESP_DSP_XACC_L, zero
    csrw CSR_ESP_DSP_XACC_H, zero
    li a1, 1
    /* Load the constant in a2 */
    lw a2, (g_dsp_constant)
1:
    // Perform ACC += a0 (=id) * a1 (=1)
    macs32 a1, a0
    addi a2, a2, -1
    bnez a2, 1b
    // Get the lowest bits
    csrr a0, CSR_ESP_DSP_XACC_L
    ret


#if SOC_CPU_HAS_FPU
    /**
     * @brief FPU registers have their own numbering, used by DSP instructions that write FPU registers
     */
    .set fregnum_fa0, 10

    /**
     * @brief DSP load instruction writing an FPU register: rd_f = *rs1; rs1 += rs2
     */
    .macro esp_flw_xp  _rd, _rs1, _rs2
        .word ( 0b0010100<<25 | ( regnum_\_rs2 << 20) | ( regnum_\_rs1 << 15 ) | 0b011<<12 | ( fregnum_\_rd << 7 ) | 0b1111011 )
    .endm

    /**
     * @brief Load a float with `esp.flw.xp`, optionally executing a DSP-only instruction first so that the DSP
     * coprocessor is already enabled (while the FPU is still disabled) when `esp.flw.xp` traps.
     *
     * Parameters:
     *  a0: source address
     *  a1: post-increment, in bytes
     *  a2: output, out[0] = loaded value, out[1] = source address after the post-increment
     *  a3: if not 0, enable the DSP coprocessor before `esp.flw.xp`
     */
    .globl dsp_flw_xp
dsp_flw_xp:
    beqz a3, 1f
    /* DSP-only instruction: traps once and leaves the DSP enabled, the result is unused */
    macs32 a3, a3
1:
    esp_flw_xp fa0, a0, a1
    fsw  fa0, 0(a2)
    sw   a0, 4(a2)
    ret
#endif // SOC_CPU_HAS_FPU


#endif // SOC_CPU_HAS_DSP
