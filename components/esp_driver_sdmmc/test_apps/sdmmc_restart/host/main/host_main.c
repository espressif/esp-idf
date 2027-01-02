/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_rom_uart.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "esp_serial_slave_link/essl_sdio.h"
#include "hal/sdmmc_ll.h"
#if CONFIG_SPIRAM && SOC_SDMMC_PSRAM_DMA_CAPABLE && SOC_AXI_GDMA_SUPPORTED
#include "esp_async_memcpy.h"
#endif

static const char *TAG = "sdmmc_restart";

#define RESTART_XFER_LEN          (30 * 512)
#define RESTART_SLAVE_BUF_SIZE    2048
#define RESTART_CMD53_END         0x1f800u
#define RESTART_PATTERN_BYTE      0x5a
#define RESTART_PHASE_MAGIC       0x52455333u

#define RESTART_CYCLES            10u

enum {
    PHASE_IDLE = 0,
    PHASE_RESTART_TRIGGERED = 1,
    PHASE_POST_REINIT = 2,
    PHASE_POST_TRANSFER = 3,
};

#if CONFIG_IDF_TARGET_ESP32P4
#define RESTART_PIN_CLK           33
#define RESTART_PIN_CMD           4
#define RESTART_PIN_D0            32
#define RESTART_PIN_D1            23
#define RESTART_PIN_D2            53
#define RESTART_PIN_D3            5
#endif

static RTC_NOINIT_ATTR uint32_t s_magic;
static RTC_NOINIT_ATTR uint32_t s_phase;
static RTC_NOINIT_ATTR uint32_t s_cycle;
static RTC_NOINIT_ATTR uint32_t s_saved_bytes;
static RTC_NOINIT_ATTR uint32_t s_saved_fsm;
static RTC_NOINIT_ATTR uint32_t s_saved_fifo;

static sdmmc_card_t s_card;
static essl_handle_t s_handle;
static volatile bool s_go_victim;
static volatile bool s_in_block_read;

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:  return "ESP_RST_POWERON";
    case ESP_RST_EXT:      return "ESP_RST_EXT";
    case ESP_RST_SW:       return "ESP_RST_SW";
    case ESP_RST_PANIC:    return "ESP_RST_PANIC";
    case ESP_RST_INT_WDT:  return "ESP_RST_INT_WDT";
    case ESP_RST_TASK_WDT: return "ESP_RST_TASK_WDT";
    case ESP_RST_WDT:      return "ESP_RST_WDT";
    case ESP_RST_DEEPSLEEP: return "ESP_RST_DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "ESP_RST_BROWNOUT";
    case ESP_RST_SDIO:     return "ESP_RST_SDIO";
    case ESP_RST_USB:      return "ESP_RST_USB";
    case ESP_RST_JTAG:     return "ESP_RST_JTAG";
    default:               return "ESP_RST_OTHER";
    }
}

static void drain_console_rx(void)
{
    uint8_t ch = 0;
    while (esp_rom_output_rx_one_char(&ch) == 0) {
    }
}

static void wait_console_char(char expected)
{
    for (;;) {
        uint8_t ch = 0;
        if (esp_rom_output_rx_one_char(&ch) == 0 && ch == (uint8_t)expected) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static uint8_t *alloc_pkt_buf(void)
{
#if CONFIG_SPIRAM && SOC_SDMMC_PSRAM_DMA_CAPABLE
    return heap_caps_aligned_alloc(64, RESTART_XFER_LEN,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
#else
    return heap_caps_aligned_alloc(64, RESTART_XFER_LEN,
                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
#endif
}

static bool verify_pattern(const uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != RESTART_PATTERN_BYTE) {
            return false;
        }
    }
    return true;
}

static void host_deinit(void)
{
    if (s_handle != NULL) {
        essl_sdio_deinit_dev(s_handle);
        s_handle = NULL;
    }
    free(s_card.host.dma_aligned_buffer);
    s_card.host.dma_aligned_buffer = NULL;
    sdmmc_host_deinit();
}

static esp_err_t host_init(void)
{
    memset(&s_card, 0, sizeof(s_card));

    /* 4-bit 40 MHz keeps incoming SDIO data flowing into the DMA FIFO
     * continuously so esp_restart() reliably hits an active DMA transfer. */
    sdmmc_host_t host_config = SDMMC_HOST_DEFAULT();
    host_config.flags = SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF;
    host_config.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
#if CONFIG_IDF_TARGET_ESP32P4
    /* Compensate board/wiring propagation delay at 40 MHz on the P4+C5 runner. */
    host_config.input_delay_phase = SDMMC_DELAY_PHASE_2;
#endif

    esp_err_t err = sdmmc_host_init();
    if (err != ESP_OK) {
        return err;
    }

    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 4;
#if CONFIG_IDF_TARGET_ESP32P4
    slot_config.clk = RESTART_PIN_CLK;
    slot_config.cmd = RESTART_PIN_CMD;
    slot_config.d0 = RESTART_PIN_D0;
    slot_config.d1 = RESTART_PIN_D1;
    slot_config.d2 = RESTART_PIN_D2;
    slot_config.d3 = RESTART_PIN_D3;
#endif
    err = sdmmc_host_init_slot(SDMMC_HOST_SLOT_1, &slot_config);
    if (err != ESP_OK) {
        sdmmc_host_deinit();
        return err;
    }

    for (int retry = 0; retry < 10; retry++) {
        err = sdmmc_card_init(&host_config, &s_card);
        if (err == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, "card init retry %d (0x%x: %s)", retry, err, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    if (err != ESP_OK) {
        host_deinit();
        return err;
    }

    essl_sdio_config_t essl_config = {
        .card = &s_card,
        .recv_buffer_size = RESTART_SLAVE_BUF_SIZE,
    };
    err = essl_sdio_init_dev(&s_handle, &essl_config);
    if (err != ESP_OK) {
        host_deinit();
        return err;
    }
    err = essl_init(s_handle, 3000);
    if (err != ESP_OK) {
        host_deinit();
        return err;
    }
    return ESP_OK;
}

#if CONFIG_SPIRAM && SOC_SDMMC_PSRAM_DMA_CAPABLE && SOC_AXI_GDMA_SUPPORTED
#define PSRAM_STRESS_LEN (256 * 1024)

static async_memcpy_handle_t s_mcp_axi[3];
static uint8_t *s_stress_src;
static uint8_t *s_stress_dst;

static void start_psram_bus_load(void)
{
    if (s_stress_src == NULL) {
        s_stress_src = heap_caps_aligned_alloc(64, PSRAM_STRESS_LEN,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    }
    if (s_stress_dst == NULL) {
        s_stress_dst = heap_caps_aligned_alloc(64, PSRAM_STRESS_LEN,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    }
    if (s_stress_src == NULL || s_stress_dst == NULL) {
        return;
    }
    async_memcpy_config_t cfg = {
        .backlog = 4,
        .dma_burst_size = 64,
    };
    for (int i = 0; i < 3; i++) {
        if (s_mcp_axi[i] == NULL) {
            (void)esp_async_memcpy_install_gdma_axi(&cfg, &s_mcp_axi[i]);
        }
        if (s_mcp_axi[i] != NULL) {
            (void)esp_async_memcpy(s_mcp_axi[i], s_stress_dst, s_stress_src, PSRAM_STRESS_LEN, NULL, NULL);
        }
    }
}
#endif

static void victim_read_task(void *arg)
{
    uint8_t *buf = arg;
    while (!s_go_victim) {
    }
    for (int pass = 0; pass < 2; pass++) {
        s_in_block_read = true;
        (void)sdmmc_io_read_blocks(&s_card, 1, RESTART_CMD53_END - RESTART_XFER_LEN,
                                   buf, RESTART_XFER_LEN);
        s_in_block_read = false;
    }
    vTaskDelete(NULL);
}

static void restart_during_transfer(void)
{
    drain_console_rx();
    printf("HOST_WAIT_SLAVE\n");
    fflush(stdout);
    wait_console_char('G');

    esp_err_t err = host_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "[cycle %" PRIu32 "/%u] Pre-restart SDMMC init failed: 0x%x (%s)",
                 s_cycle + 1u, RESTART_CYCLES, err, esp_err_to_name(err));
        printf("RESTART_SETUP_ERR: init_0x%x\n", err);
        fflush(stdout);
        return;
    }

    uint8_t *buf = alloc_pkt_buf();
    if (buf == NULL) {
        ESP_LOGE(TAG, "[cycle %" PRIu32 "/%u] Pre-restart DMA buffer allocation failed",
                 s_cycle + 1u, RESTART_CYCLES);
        printf("RESTART_SETUP_ERR: alloc\n");
        fflush(stdout);
        return;
    }
    memset(buf, 0, RESTART_XFER_LEN);

    /* Read the first 2 KiB descriptor so the slave stream ISR chains the
     * remaining 27 * 2 KiB buffers into one continuous multi-block transfer. */
    size_t got = 0;
    err = essl_get_packet(s_handle, buf, RESTART_SLAVE_BUF_SIZE, &got, 3000);
    if ((err != ESP_OK && err != ESP_ERR_NOT_FINISHED) ||
            got != RESTART_SLAVE_BUF_SIZE || !verify_pattern(buf, RESTART_SLAVE_BUF_SIZE)) {
        ESP_LOGE(TAG, "[cycle %" PRIu32 "/%u] Pre-restart stream prime failed: err=0x%x (%s), got=%u",
                 s_cycle + 1u, RESTART_CYCLES, err, esp_err_to_name(err), (unsigned)got);
        printf("RESTART_SETUP_ERR: prime_0x%x_got_%u\n", err, (unsigned)got);
        fflush(stdout);
        return;
    }

    /* Wait until the slave stream ring has two full 15 KiB reads queued. */
    uint32_t avail = 0;
    for (int i = 0; i < 50; i++) {
        if (essl_get_rx_data_size(s_handle, &avail, 100) == ESP_OK &&
                avail >= 2 * RESTART_XFER_LEN) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (avail < 2 * RESTART_XFER_LEN) {
        ESP_LOGE(TAG, "[cycle %" PRIu32 "/%u] Pre-restart slave queue too short: avail=%" PRIu32,
                 s_cycle + 1u, RESTART_CYCLES, avail);
        printf("RESTART_SETUP_ERR: avail_%" PRIu32 "\n", avail);
        fflush(stdout);
        return;
    }

    s_go_victim = false;
    s_in_block_read = false;
    const BaseType_t rx_core = (portNUM_PROCESSORS > 1) ? 1 : 0;
    if (xTaskCreatePinnedToCore(victim_read_task, "sd_victim", 4096, buf, 5, NULL, rx_core) != pdPASS) {
        ESP_LOGE(TAG, "[cycle %" PRIu32 "/%u] Pre-restart victim task creation failed",
                 s_cycle + 1u, RESTART_CYCLES);
        printf("RESTART_SETUP_ERR: task\n");
        fflush(stdout);
        return;
    }

    printf("RESTART_ARMED buf=%p %s\n", buf, esp_ptr_external_ram(buf) ? "psram" : "internal");
    fflush(stdout);
    if (CONFIG_ESP_CONSOLE_ROM_SERIAL_PORT_NUM != -1) {
        esp_rom_output_tx_wait_idle(CONFIG_ESP_CONSOLE_ROM_SERIAL_PORT_NUM);
    }

#if CONFIG_SPIRAM && SOC_SDMMC_PSRAM_DMA_CAPABLE && SOC_AXI_GDMA_SUPPORTED
    /* Saturate PSRAM with concurrent GDMA copies so SDMMC IDMAC writes contend
     * on the MSPI AXI bus throughout esp_restart(). */
    start_psram_bus_load();
#endif

    sdmmc_dev_t *hw = SDMMC_LL_GET_HW(0);
    s_go_victim = true;
    bool hit = false;
    uint32_t max_bytes = 0;

    /* Trigger early once at least 512 bytes have been transferred and the transfer
     * still has most of its 15 KiB payload ahead, so IDMAC keeps streaming into
     * RAM throughout the esp_restart() path. */
    const uint32_t min_bytes = 512u + (s_cycle % 4u) * 512u;
    for (int i = 0; i < 100000; i++) {
        uint32_t bytes = sdmmc_ll_get_card_byte_count(hw);
        uint32_t fsm = sdmmc_ll_get_idmac_fsm(hw);
        bool busy = sdmmc_ll_is_data_fsm_busy(hw) || sdmmc_ll_is_card_data_busy(hw);
        if (s_in_block_read && bytes > max_bytes) {
            max_bytes = bytes;
        }
        if (s_in_block_read && bytes >= min_bytes &&
                bytes < (RESTART_XFER_LEN - 4096u) && (fsm != 0 || busy)) {
            s_saved_bytes = bytes;
            s_saved_fsm = fsm;
            s_saved_fifo = sdmmc_ll_get_fifo_count(hw);
            hit = true;
            break;
        }
        esp_rom_delay_us(5);
    }

    if (!hit) {
        ESP_LOGE(TAG, "[cycle %" PRIu32 "/%u] Pre-restart trigger window missed (max_bytes=%" PRIu32 ")",
                 s_cycle + 1u, RESTART_CYCLES, max_bytes);
        printf("RESTART_SETUP_ERR: window_max_bytes_%" PRIu32 "\n", max_bytes);
        fflush(stdout);
        return;
    }

    /* Do not print before esp_restart(): UART TX drain would let the CMD53 finish. */
    s_magic = RESTART_PHASE_MAGIC;
    s_phase = PHASE_RESTART_TRIGGERED;
    esp_restart();
}

static void check_link_after_restart(void)
{
    const uint32_t cur_cycle = s_cycle + 1u;
    drain_console_rx();
    printf("RESTART_SNAP cycle=%" PRIu32 " bytes=%" PRIu32 " fsm=%" PRIu32 " fifo=%" PRIu32 "\n",
           cur_cycle, s_saved_bytes, s_saved_fsm, s_saved_fifo);
    printf("HOST_WAIT_SLAVE_POST\n");
    fflush(stdout);
    wait_console_char('R');

    uint8_t *buf = alloc_pkt_buf();
    if (buf == NULL) {
        s_magic = 0;
        s_phase = PHASE_IDLE;
        ESP_LOGE(TAG, "[cycle %" PRIu32 "/%u] Post-restart DMA buffer allocation failed",
                 cur_cycle, RESTART_CYCLES);
        printf("RESTART_SETUP_ERR: post_alloc\n");
        fflush(stdout);
        return;
    }
    memset(buf, 0, RESTART_XFER_LEN);

    /* Persist phase in RTC NOINIT before touching SDMMC so if the wedged host
     * hangs and triggers a WDT reset, the next boot immediately reports it. */
    s_phase = PHASE_POST_REINIT;
    ESP_LOGI(TAG, "[cycle %" PRIu32 "/%u] Post-restart: re-initializing SDMMC host...",
             cur_cycle, RESTART_CYCLES);
    esp_err_t err = host_init();
    if (err != ESP_OK) {
        s_magic = 0;
        s_phase = PHASE_IDLE;
        ESP_LOGE(TAG, "=== SDMMC POST-RESTART FAILURE (cycle %" PRIu32 "/%u) ===",
                 cur_cycle, RESTART_CYCLES);
        ESP_LOGE(TAG, "Post-restart SDMMC host re-init failed: err=0x%x (%s)",
                 err, esp_err_to_name(err));
        printf("RESTART_RESULT: FAIL_REINIT cycle=%" PRIu32 " err=0x%x(%s)\n",
               cur_cycle, err, esp_err_to_name(err));
        fflush(stdout);
        free(buf);
        return;
    }

    /* Prime the slave stream (first 2 KiB descriptor), then read a full 15 KiB
     * multi-block packet to verify IDMAC multi-descriptor transfers after reset. */
    s_phase = PHASE_POST_TRANSFER;
    ESP_LOGI(TAG, "[cycle %" PRIu32 "/%u] Post-restart: verifying 15 KiB CMD53 transfer...",
             cur_cycle, RESTART_CYCLES);
    const char *xfer_stage = "prime";
    size_t expected_len = RESTART_SLAVE_BUF_SIZE;
    size_t got = 0;
    err = essl_get_packet(s_handle, buf, RESTART_SLAVE_BUF_SIZE, &got, 3000);
    bool pattern_ok = (got == RESTART_SLAVE_BUF_SIZE) && verify_pattern(buf, RESTART_SLAVE_BUF_SIZE);
    if ((err == ESP_OK || err == ESP_ERR_NOT_FINISHED) && pattern_ok) {
        uint32_t avail = 0;
        for (int i = 0; i < 50; i++) {
            if (essl_get_rx_data_size(s_handle, &avail, 100) == ESP_OK &&
                    avail >= RESTART_XFER_LEN) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        xfer_stage = "bulk";
        expected_len = RESTART_XFER_LEN;
        memset(buf, 0, RESTART_XFER_LEN);
        got = 0;
        err = essl_get_packet(s_handle, buf, RESTART_XFER_LEN, &got, 3000);
        pattern_ok = (got == RESTART_XFER_LEN) && verify_pattern(buf, RESTART_XFER_LEN);
    }

    /* Check controller state before deinit gates the SDMMC clock:
     * any transfer error (e.g. ESP_ERR_TIMEOUT 0x107), short read, payload
     * mismatch, unaccepted command (!cmd_taken, start_command stuck at 1),
     * or non-idle IDMAC state (post_fsm != 0, e.g. 2 = DESC_RD) is an error. */
    sdmmc_dev_t *hw = SDMMC_LL_GET_HW(0);
    bool cmd_taken = sdmmc_ll_is_command_taken(hw);
    uint32_t post_fsm = sdmmc_ll_get_idmac_fsm(hw);
    bool ok = (err == ESP_OK || err == ESP_ERR_NOT_FINISHED) &&
              expected_len == RESTART_XFER_LEN &&
              got == RESTART_XFER_LEN && pattern_ok &&
              cmd_taken && post_fsm == 0;
    host_deinit();
    free(buf);

    s_phase = PHASE_IDLE;
    if (ok) {
        s_cycle++;
        ESP_LOGI(TAG, "[cycle %" PRIu32 "/%u] Post-restart 15 KiB CMD53 transfer PASSED (cmd_taken=1, idmac_fsm=0)",
                 s_cycle, RESTART_CYCLES);
        if (s_cycle >= RESTART_CYCLES) {
            s_magic = 0;
            ESP_LOGI(TAG, "=== SDMMC RESTART TEST PASSED: all %u/%u cycles recovered cleanly ===",
                     RESTART_CYCLES, RESTART_CYCLES);
            printf("RESTART_RESULT: PASS cycles=%u\n", RESTART_CYCLES);
            fflush(stdout);
            return;
        }
        printf("RESTART_RESULT: CYCLE_PASS cycle=%" PRIu32 "/%u\n", s_cycle, RESTART_CYCLES);
        fflush(stdout);
        restart_during_transfer();
        return;
    }

    s_magic = 0;
    ESP_LOGE(TAG, "=== SDMMC POST-RESTART FAILURE (cycle %" PRIu32 "/%u) ===",
             cur_cycle, RESTART_CYCLES);
    ESP_LOGE(TAG, "Post-restart CMD53 transfer failed (stage=%s): err=0x%x (%s), got=%u/%u bytes, pattern_ok=%d, cmd_taken=%d, idmac_fsm=%" PRIu32,
             xfer_stage, err, esp_err_to_name(err), (unsigned)got, (unsigned)expected_len,
             pattern_ok ? 1 : 0, cmd_taken ? 1 : 0, post_fsm);
    printf("RESTART_RESULT: FAIL_TRANSFER cycle=%" PRIu32 " stage=%s err=0x%x(%s) got=%u/%u pattern_ok=%d cmd_taken=%d fsm=%" PRIu32 "\n",
           cur_cycle, xfer_stage, err, esp_err_to_name(err),
           (unsigned)got, (unsigned)expected_len, pattern_ok ? 1 : 0, cmd_taken ? 1 : 0, post_fsm);
    fflush(stdout);
}

void app_main(void)
{
    const esp_reset_reason_t reason = esp_reset_reason();
    if (s_magic == RESTART_PHASE_MAGIC) {
        const uint32_t phase = s_phase;
        if (phase == PHASE_RESTART_TRIGGERED && reason == ESP_RST_SW) {
            check_link_after_restart();
            return;
        }
        if ((phase == PHASE_POST_REINIT || phase == PHASE_POST_TRANSFER) &&
                reason != ESP_RST_POWERON && reason != ESP_RST_USB) {
            const uint32_t cur_cycle = s_cycle + 1u;
            const char *stage = (phase == PHASE_POST_REINIT) ? "reinit" : "transfer";
            s_magic = 0;
            s_phase = PHASE_IDLE;
            ESP_LOGE(TAG, "=== SDMMC POST-RESTART FAILURE (cycle %" PRIu32 "/%u) ===",
                     cur_cycle, RESTART_CYCLES);
            ESP_LOGE(TAG, "Host hung and reset during post-restart SDMMC %s (reset_reason=%s(%d)): "
                     "controller wedged after mid-transfer SW restart (bytes=%" PRIu32 " fsm=%" PRIu32 " fifo=%" PRIu32 ")",
                     stage, reset_reason_name(reason), (int)reason,
                     s_saved_bytes, s_saved_fsm, s_saved_fifo);
            printf("RESTART_RESULT: FAIL_HOST_HUNG_RESET cycle=%" PRIu32 " stage=%s reset_reason=%s(%d)\n",
                   cur_cycle, stage, reset_reason_name(reason), (int)reason);
            fflush(stdout);
            return;
        }
        if (phase == PHASE_RESTART_TRIGGERED &&
                reason != ESP_RST_SW && reason != ESP_RST_POWERON && reason != ESP_RST_USB) {
            const uint32_t cur_cycle = s_cycle + 1u;
            s_magic = 0;
            s_phase = PHASE_IDLE;
            ESP_LOGE(TAG, "=== SDMMC RESTART STALL FAILURE (cycle %" PRIu32 "/%u) ===",
                     cur_cycle, RESTART_CYCLES);
            ESP_LOGE(TAG, "esp_restart() did not complete as SW reset (reset_reason=%s(%d))",
                     reset_reason_name(reason), (int)reason);
            printf("RESTART_RESULT: FAIL_RESTART_STALLED cycle=%" PRIu32 " reset_reason=%s(%d)\n",
                   cur_cycle, reset_reason_name(reason), (int)reason);
            fflush(stdout);
            return;
        }
    }

    s_magic = 0;
    s_phase = PHASE_IDLE;
    s_cycle = 0;
    restart_during_transfer();
}
