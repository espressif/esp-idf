/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include "unity.h"
#include "esp_riscv_trace_ocd.h"

/* The first published number, chosen so the run crosses 2^32. */
#define TEST_SEQ_START      (UINT32_MAX - 2)
#define TEST_SWITCH_COUNT   8
#define TEST_BANK_LEN       2044

static uint8_t other_bank(uint8_t bank)
{
    return (bank + 1) % ESP_RISCV_TRACE_OCD_BANK_COUNT;
}

TEST_CASE("RISC-V trace stream sequence order across 2^32", "[riscv_trace]")
{
    TEST_ASSERT_TRUE(esp_riscv_trace_ocd_seq_after(1, 0));
    TEST_ASSERT_TRUE(esp_riscv_trace_ocd_seq_after(0, UINT32_MAX));
    TEST_ASSERT_TRUE(esp_riscv_trace_ocd_seq_after(1, UINT32_MAX - 1));
    TEST_ASSERT_FALSE(esp_riscv_trace_ocd_seq_after(UINT32_MAX, 0));
    TEST_ASSERT_FALSE(esp_riscv_trace_ocd_seq_after(0, 0));
    TEST_ASSERT_FALSE(esp_riscv_trace_ocd_seq_after(UINT32_MAX, UINT32_MAX));
}

TEST_CASE("RISC-V trace stream switch decision across 2^32", "[riscv_trace]")
{
    /* At stream start a never used bank counts as acknowledged. */
    esp_riscv_trace_ocd_core_t ocd = {0};
    TEST_ASSERT_TRUE(esp_riscv_trace_ocd_bank_acked(&ocd, 1));

    /* Every bank before TEST_SEQ_START is published and acknowledged. */
    ocd.active_bank = 0;
    ocd.seq = TEST_SEQ_START - 1;
    ocd.bank_seq[1] = TEST_SEQ_START - 1;
    ocd.bank_seq[0] = TEST_SEQ_START - 2;
    ocd.ack_seq = TEST_SEQ_START - 1;

    bool published_zero = false;
    for (int i = 0; i < TEST_SWITCH_COUNT; i++) {
        uint8_t full = ocd.active_bank;
        uint8_t other = other_bank(full);
        uint32_t seq = TEST_SEQ_START + (uint32_t)i;

        esp_riscv_trace_ocd_publish(&ocd, full, TEST_BANK_LEN);
        TEST_ASSERT_EQUAL_UINT32(seq, ocd.seq);
        TEST_ASSERT_EQUAL_UINT32(seq, ocd.bank_seq[full]);
        TEST_ASSERT_EQUAL_UINT32(TEST_BANK_LEN, ocd.bank_len[full]);
        /* OpenOCD has not read the full bank, also when it was published as 0. */
        TEST_ASSERT_FALSE(esp_riscv_trace_ocd_bank_acked(&ocd, full));
        /* Number 0 is also the bank_seq of a never used bank. Record that the run published it. */
        published_zero |= (ocd.bank_seq[full] == 0);

        /* OpenOCD has not acknowledged the other bank yet, so the switch waits. */
        ocd.ack_seq = seq - 2;
        TEST_ASSERT_FALSE(esp_riscv_trace_ocd_bank_acked(&ocd, other));

        /* OpenOCD acknowledges the other bank, so the switch reuses it. */
        ocd.ack_seq = seq - 1;
        TEST_ASSERT_TRUE(esp_riscv_trace_ocd_bank_acked(&ocd, other));

        /* OpenOCD acknowledges both banks, so the switch reuses the other bank without a wait. */
        ocd.ack_seq = seq;
        TEST_ASSERT_TRUE(esp_riscv_trace_ocd_bank_acked(&ocd, other));

        ocd.ack_seq = seq - 1;
        ocd.active_bank = other;
    }
    TEST_ASSERT_TRUE(published_zero);
}
