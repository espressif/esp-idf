/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include "sdkconfig.h"
#include "esp_macros.h"
#include "esp_system.h"
#include "esp_private/system_internal.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "riscv/rv_utils.h"
#include "esp_rom_serial_output.h"
#include "soc/gpio_reg.h"
#include "soc/soc_caps.h"
#include "esp_cpu.h"
#include "soc/rtc.h"
#include "esp_private/rtc_clk.h"
#include "soc/rtc_periph.h"
#include "soc/uart_reg.h"
#if SOC_WDT_SUPPORTED || SOC_RTC_WDT_SUPPORTED
#include "hal/wdt_hal.h"
#endif
#include "esp_private/cache_err_int.h"
#include "soc/cache_reg.h"
#include "hal/uart_ll.h"
#include "hal/sec_ll.h"
#include "hal/gdma_ll.h"
#include "hal/axi_dma_ll.h"
#include "hal/dma2d_ll.h"
#include "hal/modem_syscon_ll.h"
#include "hal/modem_lpcon_ll.h"
#include "hal/modem_clock_ll.h"
#include "hal/riscv_trace_hal.h"
#include "esp_memory_utils.h"

extern int _bss_end;

#include "esp32s31/rom/cache.h"
#include "esp32s31/rom/ets_sys.h"
#include "esp32s31/rom/rtc.h"
#include "soc/hp_sys_clkrst_reg.h"
#include "soc/lp_clkrst_reg.h"
#include "soc/hp_system_reg.h"
#include "soc/cnnt_sys_struct.h"
#include "hal/sdmmc_hal.h"
#include "hal/sdmmc_ll.h"

FORCE_INLINE_ATTR void reset_uart_tx_fifos(void)
{
    // Flush any data left in UART FIFOs
    for (int i = 0; i < SOC_UART_HP_NUM; ++i) {
        if (uart_ll_is_enabled(i)) {
            esp_rom_output_tx_wait_idle(i);
        }
    }
}

FORCE_INLINE_ATTR void reset_modem(void)
{
    _modem_clock_ll_ungate();
    modem_syscon_ll_reset_all(&MODEM_SYSCON);
    modem_lpcon_ll_reset_all(&MODEM_LPCON);
    modem_clock_ll_reset();
}

FORCE_INLINE_ATTR void abort_sdmmc_dma(void)
{
    if ((REG_READ(HP_SYS_CLKRST_SDIO_HOST_CTRL0_REG) & HP_SYS_CLKRST_REG_SDMMC_SYS_CLK_EN) != 0) {
        sdmmc_hal_context_t hal = {
            .dev = SDMMC_LL_GET_HW(0),
        };
        (void)sdmmc_hal_abort_dma(&hal);
    }
}

FORCE_INLINE_ATTR void reset_peripherals(void)
{
    // Stop the USB OTG 2.0 core: its dedicated DWC DMA can also move PSRAM data. Its AHB/APB
    // reset enable defaults to 1 and is cleared at init, so assert it and keep it asserted.
    CNNT_SYS_REG.sys_usb_otg20_ctrl.sys_usb_otg20_ahb_rst_en = 1;
    CNNT_SYS_REG.sys_usb_otg20_ctrl.sys_usb_otg20_apb_rst_en = 1;

    // Stop the SDMMC and EMAC: each has a dedicated DMA that can move PSRAM data.
    CNNT_SYS_REG.sys_hp_sdmmc_ctrl.sys_sdmmc_rst_en = 1;
    CNNT_SYS_REG.sys_hp_sdmmc_ctrl.sys_sdmmc_rst_en = 0;
    CNNT_SYS_REG.sys_hp_emac_ctrl.sys_emac_rst_en = 1;
    CNNT_SYS_REG.sys_hp_emac_ctrl.sys_emac_rst_en = 0;
}

FORCE_INLINE_ATTR void reset_bus_dma(void)
{
    // Note: AXI bus doesn't allow an undergoing transaction to be interrupted in the middle
    // If you want to reset a AXI master, you should make sure that the master is in IDLE first
    if (gdma_ll_is_bus_clock_enabled(1)) {
        for (int i = 0; i < GDMA_LL_GET(AXI_PAIRS_PER_GROUP); i++) {
            axi_dma_ll_tx_abort(AXI_DMA_LL_GET_HW(0), i, true);
            axi_dma_ll_rx_abort(AXI_DMA_LL_GET_HW(0), i, true);
            while (!axi_dma_ll_tx_is_reset_avail(AXI_DMA_LL_GET_HW(0), i));
            while (!axi_dma_ll_rx_is_reset_avail(AXI_DMA_LL_GET_HW(0), i));
        }
    }
    if (dma2d_ll_is_bus_clock_enabled(0)) {
        for (int i = 0; i < DMA2D_LL_GET(RX_CHANS_PER_INST); i++) {
            dma2d_ll_rx_abort(DMA2D_LL_GET_HW(0), i, true);
            while (!dma2d_ll_rx_is_reset_avail(DMA2D_LL_GET_HW(0), i));
        }
        for (int i = 0; i < DMA2D_LL_GET(TX_CHANS_PER_INST); i++) {
            dma2d_ll_tx_abort(DMA2D_LL_GET_HW(0), i, true);
            while (!dma2d_ll_tx_is_reset_avail(DMA2D_LL_GET_HW(0), i));
        }
    }

    // DMA needs to be reset to avoid memory corruption after restart. Now only AHB supports this.
    // For other AXI DMAs, we have already stop them above.
    gdma_ll_reset_register(0);
    gdma_ll_reset_register(2);
}

FORCE_INLINE_ATTR void force_ecc_mem(void)
{
    CLEAR_PERI_REG_MASK(HP_SYSTEM_ECC_MEM_LP_CTRL_REG, HP_SYSTEM_ECC_MEM_LP_EN);
    SET_PERI_REG_MASK(HP_SYSTEM_ECC_MEM_LP_CTRL_REG, HP_SYSTEM_ECC_MEM_LP_FORCE_CTRL);
}

// The ROM and the MPI driver both leave the RSA memory powered down after use.
// Restore its power-on state (powered, under hardware low-power control).
FORCE_INLINE_ATTR void force_rsa_mem(void)
{
    CLEAR_PERI_REG_MASK(HP_SYSTEM_RSA_MEM_LP_CTRL_REG,
                        HP_SYSTEM_RSA_MEM_LP_EN | HP_SYSTEM_RSA_MEM_LP_FORCE_CTRL);
}

void esp_system_reset_modules_on_exit(void)
{
    // A software reset leaves the trace encoders running, and they would write into RAM after restart
    riscv_trace_hal_stop_all_encoders();
    reset_uart_tx_fifos();
    reset_modem();
    // Stop the SDMMC DMA before resetting the SDMMC module.
    abort_sdmmc_dma();
    reset_peripherals();
    reset_bus_dma();
    force_ecc_mem();
    force_rsa_mem();
    // Reset crypto clk mux to XTAL (always-on); otherwise if the parent is gated off,
    // next-boot ROM encryption ops can hang.
    sec_ll_crypto_clk_src_sel(SOC_MOD_CLK_XTAL);
    // Safety guard: set back UART0 to XTAL and enable sclk to avoid trigger LP_WDT in the ROM
    uart_ll_set_sclk(&UART0, UART_SCLK_XTAL);
    uart_ll_sclk_enable(&UART0);
}

/* Mask of the mutually-exclusive sync-operation "enable" bits in CACHE_SYNC_CTRL_REG.
 * Each bit is self-clearing: hardware clears it once the operation finishes, so a
 * non-zero value means the shared cache sync engine is still busy. */
#define CACHE_SYNC_BUSY_MASK (CACHE_INVALIDATE_ENA | CACHE_CLEAN_ENA | \
                              CACHE_WRITEBACK_ENA | CACHE_WRITEBACK_INVALIDATE_ENA)

static inline void IRAM_ATTR esp_restart_wait_cache_sync_idle(void)
{
    // The cache sync engine is shared between both cores. If the other core was in the
    // middle of a writeback/invalidate when it was stalled, that operation is still
    // running autonomously in hardware. Writing the sync registers (e.g. CACHE_SYNC_ADDR_REG
    // inside Cache_WriteBack_All()) while the engine is busy triggers a store access fault.
    // Wait for the in-flight operation to finish first. No timeout: the RTC watchdog armed
    // in esp_restart_noos() resets the chip if the engine never goes idle.
    while ((REG_READ(CACHE_SYNC_CTRL_REG) & CACHE_SYNC_BUSY_MASK) != 0) {
    }
}

static void IRAM_ATTR __attribute__((noinline, noreturn)) esp_restart_noos_inner(void)
{
    const uint32_t core_id = esp_cpu_get_core_id();

    // Disable cache
#if CONFIG_SPIRAM
    esp_restart_wait_cache_sync_idle();
    Cache_WriteBack_All(CACHE_MAP_L1_DCACHE);
#endif

    esp_system_reset_modules_on_exit();

    // Set CPU back to XTAL source (and MEM_CLK, APB_CLK back to power-on reset frequencies), same as hard reset, keep CPLL on.
#if !CONFIG_IDF_ENV_FPGA
    rtc_clk_cpu_set_to_default_config();
#endif

#if !CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
    // clear entry point for APP CPU
    ets_set_appcpu_boot_addr(0);
#endif

#if CONFIG_SPIRAM_INSTRUCTIONS_RODATA
    // disable remap if enabled in menuconfig
    REG_CLR_BIT(HP_SYS_HP_PSRAM_FLASH_ADDR_INTERCHANGE_REG, HP_SYS_HP_PSRAM_FLASH_ADDR_INTERCHANGE_DMA | HP_SYS_HP_PSRAM_FLASH_ADDR_INTERCHANGE_CPU);
#endif

    // Reset CPUs
    if (core_id == 0) {
        // Running on PRO CPU: APP CPU is stalled. Can reset both CPUs.
#if !CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
        esp_cpu_reset(1);
#endif
        esp_cpu_reset(0);
    }
#if !CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
    else {
        // Running on APP CPU: need to reset PRO CPU and unstall it,
        // then reset APP CPU
        esp_cpu_reset(0);
        esp_cpu_unstall(0);
        esp_cpu_reset(1);
    }
#endif

    ESP_INFINITE_LOOP();
}

/* "inner" restart function for after RTOS, interrupts & anything else on this
 * core are already stopped. Stalls other core, resets hardware,
 * triggers restart.
*/
void esp_restart_noos(void)
{
    // Disable interrupts
    rv_utils_intr_global_disable();
#if SOC_RTC_WDT_SUPPORTED
    // Enable RTC watchdog for 1 second
    wdt_hal_context_t rtc_wdt_ctx;
    wdt_hal_init(&rtc_wdt_ctx, WDT_RWDT, 0, false);
    // uint32_t stage_timeout_ticks = (uint32_t)(1000ULL * rtc_clk_slow_freq_get_hz() / 1000ULL);
    uint32_t stage_timeout_ticks = (uint32_t)rtc_clk_slow_freq_get_hz();
    wdt_hal_write_protect_disable(&rtc_wdt_ctx);
    wdt_hal_config_stage(&rtc_wdt_ctx, WDT_STAGE0, stage_timeout_ticks, WDT_STAGE_ACTION_RESET_SYSTEM);
    wdt_hal_config_stage(&rtc_wdt_ctx, WDT_STAGE1, stage_timeout_ticks, WDT_STAGE_ACTION_RESET_RTC);
    //Enable flash boot mode so that flash booting after restart is protected by the RTC WDT.
    wdt_hal_set_flashboot_en(&rtc_wdt_ctx, true);
    wdt_hal_write_protect_enable(&rtc_wdt_ctx);
#endif /* SOC_RTC_WDT_SUPPORTED */

#if !CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
    const uint32_t core_id = esp_cpu_get_core_id();
    const uint32_t other_core_id = (core_id == 0) ? 1 : 0;
    // Only stall (do not reset) the other core here. Resetting it mid-operation can leave
    // the shared cache sync engine busy, which then faults our first access to the cache
    // sync registers below. (The reset-before-stall order was carried over from Xtensa,
    // where it guarded against an in-flight s32c1i atomic; that instruction does not exist
    // on RISC-V.) The actual reset of the other core is done in esp_restart_noos_inner().
    esp_cpu_stall(other_core_id);
#endif

#if SOC_WDT_SUPPORTED
    // Disable TG0/TG1 watchdogs
    wdt_hal_context_t wdt0_context = {.inst = WDT_MWDT0, .mwdt_dev = &TIMERG0};
    wdt_hal_write_protect_disable(&wdt0_context);
    wdt_hal_disable(&wdt0_context);
    wdt_hal_write_protect_enable(&wdt0_context);

    wdt_hal_context_t wdt1_context = {.inst = WDT_MWDT1, .mwdt_dev = &TIMERG1};
    wdt_hal_write_protect_disable(&wdt1_context);
    wdt_hal_disable(&wdt1_context);
    wdt_hal_write_protect_enable(&wdt1_context);
#endif /* SOC_WDT_SUPPORTED */

#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (esp_ptr_external_ram(esp_cpu_get_sp())) {
        // If stack is in external RAM (CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM), switch SP to
        // internal RAM before disabling the cache to avoid a "Cache disabled but cached memory
        // region accessed" crash.
        uint32_t new_sp = ESP_ALIGN_DOWN((uint32_t)&_bss_end, 16);
        rv_utils_set_sp((void *)new_sp);
    }
#endif

    esp_restart_noos_inner();
}
