/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "soc/soc_caps.h"
#include "esp_attr.h"

#if SOC_AES_SUPPORTED
#include "soc/aes_reg.h"
#endif
#if SOC_HMAC_SUPPORTED
#include "soc/hmac_reg.h"
#endif
#if SOC_DIG_SIGN_SUPPORTED
#include "soc/ds_reg.h"
#endif
#include "soc/efuse_reg.h"
#include "soc/pcr_reg.h"
#if SOC_HUK_SUPPORTED
#include "soc/huk_reg.h"
#endif
#include "soc/lp_analog_peri_reg.h"
#include "soc/lp_wdt_reg.h"
#include "soc/spi_mem_reg.h"
#include "soc/ext_mem_defs.h"
#include "soc/assist_debug_reg.h"
#include "soc/trace_reg.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "unity.h"
#include "esp_tee.h"
#include "esp_private/hw_stack_guard.h"
#include "secure_service_num.h"

#define ALIGN_DOWN_TO_MMU_PAGE_SIZE(addr)  ((addr) & ~((SOC_MMU_PAGE_SIZE) - 1))

extern uint32_t _iram_start;
extern uint32_t _instruction_reserved_start;

/* ---------------------------------------------------- Basic Exceptions for TEE tests ---------------------------------------------------- */

#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
#define TEST_APM_EFUSE_PROT_REG \
    (EFUSE_RD_KEY0_DATA0_REG + (CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID * 0x20))
#else
#define TEST_APM_EFUSE_PROT_REG EFUSE_RD_KEY5_DATA0_REG
#endif

TEST_CASE("Test APM violation: eFuse", "[apm_violation]")
{
    uint32_t val = UINT32_MAX;
    val = REG_READ(TEST_APM_EFUSE_PROT_REG);
    TEST_ASSERT_EQUAL(0, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}

TEST_CASE("Test APM violation: MMU", "[apm_violation]")
{
    uint32_t val = UINT32_MAX;
    REG_WRITE(SPI_MEM_MMU_ITEM_INDEX_REG(0), SOC_MMU_ENTRY_NUM - 2);
    val = REG_READ(SPI_MEM_MMU_ITEM_CONTENT_REG(0));
    TEST_ASSERT_EQUAL(0, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}

#if SOC_AES_SUPPORTED
TEST_CASE("Test APM violation: AES", "[apm_violation]")
{
    uint32_t val = UINT32_MAX;
    val = REG_READ(AES_KEY_2_REG);
    TEST_ASSERT_EQUAL(0, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}
#endif

#if SOC_AES_SUPPORTED
TEST_CASE("Test APM violation: HMAC", "[apm_violation]")
{
    uint32_t val = UINT32_MAX;
    val = REG_READ(HMAC_SET_PARA_KEY_REG);
    TEST_ASSERT_EQUAL(0, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}
#endif

#if SOC_DIG_SIGN_SUPPORTED
TEST_CASE("Test APM violation: DS", "[apm_violation]")
{
    uint32_t val = UINT32_MAX;
    val = REG_READ(DS_Z_MEM);
    TEST_ASSERT_EQUAL(0, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}
#endif

TEST_CASE("Test APM violation: SHA PCR", "[apm_violation]")
{
    uint32_t val = 0;
    REG_WRITE(PCR_SHA_CONF_REG, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}

#if SOC_ECDSA_SUPPORTED
TEST_CASE("Test APM violation: ECDSA PCR", "[apm_violation]")
{
    uint32_t val = 0;
    REG_WRITE(PCR_ECDSA_CONF_REG, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}
#endif

#if SOC_MPI_SUPPORTED
TEST_CASE("Test APM violation: RSA PCR", "[apm_violation]")
{
    uint32_t val = 0;
    REG_WRITE(PCR_RSA_CONF_REG, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}
#endif

TEST_CASE("Test APM violation: ECC PCR", "[apm_violation]")
{
    uint32_t val = 0;
    REG_WRITE(PCR_ECC_CONF_REG, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}

#if SOC_HUK_SUPPORTED
TEST_CASE("Test APM violation: HUK", "[apm_violation]")
{
    uint32_t val = 0;
    REG_WRITE(HUK_CLK_REG, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}
#endif

#if SOC_KEY_MANAGER_SUPPORT_KEY_DEPLOYMENT
TEST_CASE("Test APM violation: KM PCR", "[apm_violation]")
{
    uint32_t val = 0;
    REG_WRITE(PCR_KM_CONF_REG, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}
#endif

TEST_CASE("Test APM violation: TRACE", "[apm_violation]")
{
    uint32_t val = 0;
    REG_WRITE(TRACE_MEM_START_ADDR_REG, val);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}

TEST_CASE("Test APM violation: ASSIST_DEBUG", "[apm_violation]")
{
    REG_WRITE(DR_REG_ASSIST_DEBUG_BASE + 0x10, 0);
    TEST_FAIL_MESSAGE("APM violation should have been generated");
}

// NOTE: For C6/H2, SWDT and BOD are protected using PMP, thus this test
// generates a store access fault instead of APM violation
TEST_CASE("Test APM violation: SWDT/BOD", "[exception]")
{
#if CONFIG_IDF_TARGET_ESP32C6 || CONFIG_IDF_TARGET_ESP32H2
    REG_WRITE(LP_ANALOG_PERI_LP_ANA_FIB_ENABLE_REG, 0);
#else
    REG_WRITE(LP_ANA_FIB_ENABLE_REG, 0);
#endif
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* Illegal memory space: Write */
TEST_CASE("Test TEE-TEE violation: Reserved-W1", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_RESV_REG1_WRITE_VIOLATION);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* Illegal memory space: Execution */
TEST_CASE("Test TEE-TEE violation: Reserved-X1", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_RESV_REG1_EXEC_VIOLATION);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE IRAM: Reserved/Vector-table boundary */
TEST_CASE("Test TEE-TEE violation: IRAM-W1", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_IRAM_REG1_WRITE_VIOLATION);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE IRAM: Vector table region */
TEST_CASE("Test TEE-TEE violation: IRAM-W2", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_IRAM_REG2_WRITE_VIOLATION);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE DRAM: Stack region */
TEST_CASE("Test TEE-TEE violation: DRAM-X1", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_DRAM_REG1_EXEC_VIOLATION);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE DRAM: Heap region */
TEST_CASE("Test TEE-TEE violation: DRAM-X2", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_DRAM_REG2_EXEC_VIOLATION);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* Illegal Instruction */
TEST_CASE("Test TEE-TEE violation: Illegal Instruction", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_ILLEGAL_INSTRUCTION);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE DRAM -REE IRAM Boundary */
TEST_CASE("Test REE-TEE isolation: DRAM-R1", "[exception]")
{
    uint32_t* val = (uint32_t *)(&_iram_start - 0x04);
    TEST_ASSERT_EQUAL(0, *val);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE DRAM -REE IRAM Boundary */
TEST_CASE("Test REE-TEE isolation: DRAM-W1", "[exception]")
{
    *(uint32_t *)(&_iram_start - 0x04) = 0xbadc0de;
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE IRAM region */
TEST_CASE("Test REE-TEE isolation: IRAM-R1", "[exception]")
{
    uint32_t *val = (uint32_t *)(&_iram_start - (CONFIG_SECURE_TEE_IRAM_SIZE + CONFIG_SECURE_TEE_DRAM_SIZE) + 0x04);
    TEST_ASSERT_EQUAL(0, *val);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE IRAM region */
TEST_CASE("Test REE-TEE isolation: IRAM-W1", "[exception]")
{
    *(uint32_t *)(&_iram_start - (CONFIG_SECURE_TEE_IRAM_SIZE + CONFIG_SECURE_TEE_DRAM_SIZE) + 0x04) = 0xbadc0de;
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE IROM region */
TEST_CASE("Test REE-TEE isolation: IROM-R1", "[exception]")
{
    uint32_t *val = (uint32_t *)(SOC_IROM_LOW + 0x04);
    TEST_ASSERT_EQUAL(0, *val);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE IROM region */
TEST_CASE("Test REE-TEE isolation: IROM-W1", "[exception]")
{
    *(uint32_t *)(SOC_IROM_LOW + 0x04) = 0xbadc0de;
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE DROM - REE IROM boundary */
TEST_CASE("Test REE-TEE isolation: DROM-R1", "[exception]")
{
    const uint32_t test_addr = ALIGN_DOWN_TO_MMU_PAGE_SIZE((uint32_t)&_instruction_reserved_start);
    uint32_t *val = (uint32_t *)(test_addr - 0x04);
    TEST_ASSERT_EQUAL(0, *val);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

/* TEE DROM - REE IROM boundary */
TEST_CASE("Test REE-TEE isolation: DROM-W1", "[exception]")
{
    const uint32_t test_addr = ALIGN_DOWN_TO_MMU_PAGE_SIZE((uint32_t)&_instruction_reserved_start);
    *(uint32_t *)(test_addr - 0x04) = 0xbadc0de;
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

TEST_CASE("Test REE-TEE isolation: Corrupted SP", "[exception]")
{
    uintptr_t atk_sp = (uintptr_t)&_iram_start - 0x100;

    /* Disable U-mode interrupts so the tick cannot preempt before the ecall */
    __asm__ volatile("csrci ustatus, 0x1\n\t" : : : "memory");

    /* Stop the REE-owned HW stack guard, as a malicious REE could */
#if CONFIG_ESP_SYSTEM_HW_STACK_GUARD
    esp_hw_stack_guard_monitor_stop();
#endif

    /* Cross into the TEE with the doctored sp; the handler rejects it and panics */
    __asm__ volatile("mv sp, %0\n\t"
                     "ecall\n\t" : : "r"(atk_sp) : "memory");

    TEST_FAIL_MESSAGE("Exception should have been generated");
}

static void do_stack_overflow(int depth, volatile uint8_t *sink)
{
    if (depth == -1) {
        return; // unreachable
    }

    uint8_t buffer[1024];
    buffer[0] = (uint8_t)depth;
    *sink = buffer[0];

    do_stack_overflow(depth + 1, sink);
}

static void __attribute__((noinline)) do_stack_underflow(void *underflow)
{
    __asm__ __volatile__(
        "mv sp, %0\n" :: "r"(underflow)
    );

    /* The blocking delay ensures that the stack protection fault interrupt is
     * captured and handled by the CPU before the current function returns.
     */
    esp_rom_delay_us(10);
}

typedef struct {
    bool underflow;
    StackType_t *underflow_stack;
} StackProtectionTaskArgs;

static void tStackProtection(void *pvParameters)
{
    StackProtectionTaskArgs *tArgs = (StackProtectionTaskArgs *)pvParameters;

    if (!tArgs->underflow) { /* Overflow path */
        volatile uint8_t sink = 0;
        do_stack_overflow(1, &sink);
    } else { /* Underflow path */
        do_stack_underflow((void *)tArgs->underflow_stack);
    }
}

static void do_stack_smash(bool underflow)
{
    static struct {
        StackType_t StackBuffer[2048];
        StackType_t Underflow[1024];
        StackType_t UnderflowEnd[0];
    } tData;

    static StaticTask_t TaskBuffer;
    static StackProtectionTaskArgs taskArgs;
    taskArgs.underflow = underflow;
    taskArgs.underflow_stack = tData.UnderflowEnd;

    TaskHandle_t handle = xTaskCreateStatic(tStackProtection, "tStackProt", sizeof(tData.StackBuffer) / sizeof(StackType_t), &taskArgs, 10, tData.StackBuffer, &TaskBuffer);
    TEST_ASSERT_NULL(handle);
}

TEST_CASE("Test REE stack overflow", "[exception]")
{
    do_stack_smash(false);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

TEST_CASE("Test REE stack underflow", "[exception]")
{
    do_stack_smash(true);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

TEST_CASE("Test TEE stack overflow", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_STACK_OVERFLOW);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}

TEST_CASE("Test TEE stack underflow", "[exception]")
{
    esp_tee_service_call(1, SS_ESP_TEE_TEST_STACK_UNDERFLOW);
    TEST_FAIL_MESSAGE("Exception should have been generated");
}
