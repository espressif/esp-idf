/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "unity.h"
#include "esp_private/sleep_sys_periph.h"
#include "esp_private/sleep_retention.h"
#include "esp_sleep.h"
#include "esp_private/sleep_cpu.h"
#if SOC_PM_MODEM_RETENTION_BY_REGDMA && SOC_PAU_SUPPORTED
#include "esp_private/sleep_modem.h"
#endif

#if SOC_CPU_HAS_PMA && CONFIG_PM_ESP_SLEEP_POWER_DOWN_CPU
#include <stdio.h>
#include "riscv/csr.h"
#include "esp_cpu.h"
#include "esp_ipc.h"
#include "esp_private/esp_sleep_internal.h"
#include "esp_private/esp_pmu.h"
#if CONFIG_IDF_TARGET_ESP32C5
#include "hal/efuse_hal.h"
#include "soc/chip_revision.h"
#endif
#endif

#if CONFIG_SPIRAM && CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP && CONFIG_PM_ESP_SLEEP_POWER_DOWN_CPU
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_private/esp_sleep_internal.h"
#include "esp_private/esp_pmu.h"
#if CONFIG_IDF_TARGET_ESP32C5
#include "hal/efuse_hal.h"
#include "soc/chip_revision.h"
#endif
#endif

ESP_LOG_ATTR_TAG(TAG, "retention");

#if CONFIG_SPIRAM && CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP && CONFIG_PM_ESP_SLEEP_POWER_DOWN_CPU
TEST_CASE("retention: PSRAM writeback stays intact after aborted light sleep", "[retention]")
{
#if CONFIG_IDF_TARGET_ESP32C5
    if (!ESP_CHIP_REV_ABOVE(efuse_hal_chip_revision(), 102)) {
        TEST_IGNORE_MESSAGE("ESP32-C5 below v1.2 cannot power down the TOP domain");
    }
#endif
    const size_t buf_size = 256;
    const size_t word_count = buf_size / sizeof(uint32_t);
    uint32_t *buf = heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT | MALLOC_CAP_CACHE_ALIGNED);
    TEST_ASSERT_NOT_NULL(buf);
    /* Flush allocator metadata while MR4 is still valid so only buf is dirty later. */
    TEST_ESP_OK(esp_cache_msync((void *)((uintptr_t)buf & ~0xfffU), 0x2000, ESP_CACHE_MSYNC_FLAG_DIR_C2M));

    esp_sleep_context_t sleep_ctx = {};
    esp_sleep_set_sleep_context(&sleep_ctx);
    TEST_ESP_OK(sleep_cpu_configure(true));

    /* First light sleep since boot aborts before entering PSRAM halfsleep. */
    TEST_ESP_OK(esp_sleep_enable_timer_wakeup(1));
    esp_err_t err = esp_light_sleep_start();
    TEST_ASSERT_EQUAL(ESP_ERR_SLEEP_TOO_SHORT_SLEEP_DURATION, err);
    TEST_ASSERT_EQUAL(ESP_ERR_SLEEP_TOO_SHORT_SLEEP_DURATION, sleep_ctx.sleep_request_result);
    TEST_ASSERT_EQUAL(BIT(ESP_SLEEP_WAKEUP_UNDEFINED), esp_sleep_get_wakeup_causes());

    /* Dirty PSRAM lines in data cache so sleep entry writes them back to PSRAM. */
    volatile uint32_t *vbuf = (volatile uint32_t *)buf;
    for (size_t i = 0; i < word_count; i++) {
        vbuf[i] = 0xA5A50000U | (uint32_t)i;
    }

    TEST_ESP_OK(esp_sleep_enable_timer_wakeup(50 * 1000));
    err = esp_light_sleep_start();
    esp_sleep_set_sleep_context(NULL);
    TEST_ESP_OK(sleep_cpu_configure(false));

    TEST_ESP_OK(err);
    TEST_ASSERT_EQUAL(ESP_OK, sleep_ctx.sleep_request_result);
    TEST_ASSERT_EQUAL_HEX32(PMU_SLEEP_PD_CPU, sleep_ctx.sleep_flags & PMU_SLEEP_PD_CPU);
    TEST_ASSERT_EQUAL_HEX32(PMU_SLEEP_PD_TOP, sleep_ctx.sleep_flags & PMU_SLEEP_PD_TOP);
    TEST_ASSERT_NOT_EQUAL(0, esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_TIMER));

    /* On chips with a retained L2 cache (e.g. ESP32-P4), sleep entry only flushes L1 to L2;
     * C2M | INVALIDATE flushes any remaining dirty L2 lines to PSRAM (no-op on clean lines
     * already written back during sleep entry) and forces subsequent reads from PSRAM. */
    TEST_ESP_OK(esp_cache_msync(buf, buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE));
    for (size_t i = 0; i < word_count; i++) {
        TEST_ASSERT_EQUAL_HEX32(0xA5A50000U | (uint32_t)i, vbuf[i]);
    }
    heap_caps_free(buf);
}
#endif

static esp_err_t test_link_create(void *arg)
{
    const sleep_retention_module_t module = (sleep_retention_module_t)(uintptr_t)arg;
    const sleep_retention_entries_config_t conf[] = {
        [0] = { .config = REGDMA_LINK_WAIT_INIT(0xffff, 0, 0, 0, 1, 1), .owner = ENTRY(0) },
    };
    return sleep_retention_entries_create(conf, ARRAY_SIZE(conf), REGDMA_LINK_PRI_UART, module);
}

static esp_err_t test_fail_create(void *arg)
{
    (void)arg;
    return ESP_ERR_NO_MEM;
}

static bool test_module_bit(const sleep_retention_module_bitmap_t *map, sleep_retention_module_t module)
{
    return (map->bitmap[module >> 5] & BIT(module % 32)) != 0;
}

/* An attachable module is allocated and freed while its link stays detached. */
TEST_CASE("retention: free module without attach", "[retention]")
{
    /* UART1 exists on all PAU targets and is unused in this minimal test app */
    const sleep_retention_module_t mod = SLEEP_RETENTION_MODULE_UART1;
    if (sleep_retention_is_module_inited(mod)) {
        TEST_IGNORE_MESSAGE("UART1 retention module is already initialized");
    }

    const sleep_retention_module_bitmap_t created_before = sleep_retention_get_created_modules();
    sleep_retention_module_init_param_t init_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)mod } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    TEST_ESP_OK(sleep_retention_module_init(mod, &init_param));
    TEST_ESP_OK(sleep_retention_module_allocate(mod));

    sleep_retention_module_bitmap_t retained = sleep_retention_get_retained_modules();
    TEST_ASSERT_FALSE(test_module_bit(&retained, mod));

    TEST_ESP_OK(sleep_retention_module_free(mod));
    TEST_ESP_OK(sleep_retention_module_deinit(mod));

    const sleep_retention_module_bitmap_t created_after = sleep_retention_get_created_modules();
    TEST_ASSERT(sleep_retention_module_bitmap_eq(created_before, created_after));
}

/* Failing to allocate a later passive dependency rolls back earlier dependency state. */
TEST_CASE("retention: allocate failure rolls back passive dependencies", "[retention]")
{
    const sleep_retention_module_t m1 = SLEEP_RETENTION_MODULE_UART1;
    const sleep_retention_module_t p1 = SLEEP_RETENTION_MODULE_TG0_TIMER0;
    const sleep_retention_module_t p2 = SLEEP_RETENTION_MODULE_I2C0;
    if (sleep_retention_is_module_inited(m1) || sleep_retention_is_module_inited(p1) ||
            sleep_retention_is_module_inited(p2)) {
        TEST_IGNORE_MESSAGE("Test retention module slot is already initialized");
    }

    const sleep_retention_module_bitmap_t created_before = sleep_retention_get_created_modules();

    sleep_retention_module_init_param_t p1_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)p1 } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_PASSIVE | SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    TEST_ESP_OK(sleep_retention_module_init(p1, &p1_param));

    sleep_retention_module_init_param_t p2_param = {
        .cbs = { .create = { .handle = test_fail_create, .arg = NULL } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_PASSIVE | SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    TEST_ESP_OK(sleep_retention_module_init(p2, &p2_param));

    sleep_retention_module_init_param_t m1_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)m1 } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    RETENTION_MODULE_BITMAP_SET(&m1_param.depends, p1);
    RETENTION_MODULE_BITMAP_SET(&m1_param.depends, p2);
    TEST_ESP_OK(sleep_retention_module_init(m1, &m1_param));

    TEST_ESP_ERR(ESP_ERR_NO_MEM, sleep_retention_module_allocate(m1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_created(m1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_created(p1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_created(p2));

    TEST_ESP_OK(sleep_retention_module_deinit(m1));
    TEST_ESP_OK(sleep_retention_module_deinit(p1));
    TEST_ESP_OK(sleep_retention_module_deinit(p2));

    const sleep_retention_module_bitmap_t created_after = sleep_retention_get_created_modules();
    TEST_ASSERT(sleep_retention_module_bitmap_eq(created_before, created_after));
}

/* Two consumers share a passive chain. The chain stays attached until the last consumer detaches. */
TEST_CASE("retention: shared passive chain follows attach lifetime", "[retention]")
{
    const sleep_retention_module_t m1 = SLEEP_RETENTION_MODULE_UART1;
    const sleep_retention_module_t m2 = SLEEP_RETENTION_MODULE_GPSPI2;
    const sleep_retention_module_t p1 = SLEEP_RETENTION_MODULE_I2C0;
    const sleep_retention_module_t p2 = SLEEP_RETENTION_MODULE_TG0_TIMER0;
    if (sleep_retention_is_module_inited(m1) || sleep_retention_is_module_inited(m2) ||
            sleep_retention_is_module_inited(p1) || sleep_retention_is_module_inited(p2)) {
        TEST_IGNORE_MESSAGE("Test retention module slot is already initialized");
    }

    const sleep_retention_module_bitmap_t created_before = sleep_retention_get_created_modules();

    sleep_retention_module_init_param_t p2_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)p2 } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_PASSIVE | SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    TEST_ESP_OK(sleep_retention_module_init(p2, &p2_param));

    sleep_retention_module_init_param_t p1_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)p1 } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_PASSIVE | SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    RETENTION_MODULE_BITMAP_SET(&p1_param.depends, p2);
    TEST_ESP_OK(sleep_retention_module_init(p1, &p1_param));

    sleep_retention_module_init_param_t m1_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)m1 } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    RETENTION_MODULE_BITMAP_SET(&m1_param.depends, p1);
    TEST_ESP_OK(sleep_retention_module_init(m1, &m1_param));

    sleep_retention_module_init_param_t m2_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)m2 } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    RETENTION_MODULE_BITMAP_SET(&m2_param.depends, p2);
    TEST_ESP_OK(sleep_retention_module_init(m2, &m2_param));

    TEST_ESP_OK(sleep_retention_module_allocate(m1));
    TEST_ESP_OK(sleep_retention_module_attach(m1));
    TEST_ASSERT_TRUE(sleep_retention_is_module_attached(m1));
    TEST_ASSERT_TRUE(sleep_retention_is_module_attached(p1));
    TEST_ASSERT_TRUE(sleep_retention_is_module_attached(p2));

    /* Last detach unlinks the chain. Nodes stay until the last free. */
    TEST_ESP_OK(sleep_retention_module_detach(m1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_attached(m1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_attached(p1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_attached(p2));
    TEST_ASSERT_TRUE(sleep_retention_is_module_created(p1));
    TEST_ASSERT_TRUE(sleep_retention_is_module_created(p2));

    /* While both consumers are attached, detaching m1 unlinks p1 but keeps p2 attached. */
    TEST_ESP_OK(sleep_retention_module_attach(m1));
    TEST_ASSERT_TRUE(sleep_retention_is_module_attached(p1));
    TEST_ASSERT_TRUE(sleep_retention_is_module_attached(p2));

    TEST_ESP_OK(sleep_retention_module_allocate(m2));
    TEST_ESP_OK(sleep_retention_module_attach(m2));
    TEST_ESP_OK(sleep_retention_module_detach(m1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_attached(p1));
    TEST_ASSERT_TRUE(sleep_retention_is_module_attached(p2));

    TEST_ESP_OK(sleep_retention_module_detach(m2));
    TEST_ASSERT_FALSE(sleep_retention_is_module_attached(p2));
    TEST_ESP_OK(sleep_retention_module_free(m2));
    TEST_ASSERT_TRUE(sleep_retention_is_module_created(p2));

    /* Releasing m1 drops the last allocate reference on p1 and then p2. */
    TEST_ESP_OK(sleep_retention_module_free(m1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_created(p1));
    TEST_ASSERT_FALSE(sleep_retention_is_module_created(p2));

    TEST_ESP_OK(sleep_retention_module_deinit(m2));
    TEST_ESP_OK(sleep_retention_module_deinit(m1));
    TEST_ESP_OK(sleep_retention_module_deinit(p1));
    TEST_ESP_OK(sleep_retention_module_deinit(p2));

    const sleep_retention_module_bitmap_t created_after = sleep_retention_get_created_modules();
    TEST_ASSERT(sleep_retention_module_bitmap_eq(created_before, created_after));
}

#if SOC_PM_MODEM_RETENTION_BY_REGDMA && SOC_PAU_SUPPORTED && SOC_BT_SUPPORTED
/* modem_domain_pd_allowed across idle, standard attachable, and keep-domain-while-attached modules. */
TEST_CASE("retention: modem_domain_pd_allowed follows module attachment policy", "[retention]")
{
    const sleep_retention_module_t mod = SLEEP_RETENTION_MODULE_BLE_MAC;
    TEST_ASSERT_FALSE(sleep_retention_is_module_inited(mod));
    TEST_ASSERT_TRUE(modem_domain_pd_allowed());

    sleep_retention_module_init_param_t strict_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)mod } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
    };
    TEST_ESP_OK(sleep_retention_module_init(mod, &strict_param));
    TEST_ASSERT_FALSE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_allocate(mod));
    TEST_ASSERT_FALSE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_attach(mod));
    TEST_ASSERT_TRUE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_detach(mod));
    TEST_ASSERT_FALSE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_free(mod));
    TEST_ESP_OK(sleep_retention_module_deinit(mod));
    TEST_ASSERT_TRUE(modem_domain_pd_allowed());

    sleep_retention_module_init_param_t keep_attached_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)mod } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH | SLEEP_RETENTION_MODULE_ATTR_KEEP_DOMAIN_WHILE_ATTACHED,
    };
    TEST_ESP_OK(sleep_retention_module_init(mod, &keep_attached_param));
    TEST_ASSERT_FALSE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_allocate(mod));
    TEST_ASSERT_TRUE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_attach(mod));
    TEST_ASSERT_TRUE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_detach(mod));
    TEST_ASSERT_TRUE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_free(mod));
    TEST_ASSERT_FALSE(modem_domain_pd_allowed());

    TEST_ESP_OK(sleep_retention_module_deinit(mod));
    TEST_ASSERT_TRUE(modem_domain_pd_allowed());
}
#endif

#if CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP
TEST_CASE("retention: pd_constraint_filter drops detached keep-domain modules", "[retention]")
{
    /* UART1 exists on all PAU targets and is unused in this minimal test app */
    const sleep_retention_module_t mod = SLEEP_RETENTION_MODULE_UART1;
    TEST_ASSERT_FALSE(sleep_retention_is_module_inited(mod));

    sleep_retention_module_init_param_t bad = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)mod } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_KEEP_DOMAIN_WHILE_ATTACHED,
    };
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, sleep_retention_module_init(mod, &bad));

    sleep_retention_module_init_param_t bad_passive = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)mod } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_PASSIVE | SLEEP_RETENTION_MODULE_ATTR_ATTACH |
                     SLEEP_RETENTION_MODULE_ATTR_KEEP_DOMAIN_WHILE_ATTACHED,
    };
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, sleep_retention_module_init(mod, &bad_passive));

    sleep_retention_module_init_param_t init_param = {
        .cbs = { .create = { .handle = test_link_create, .arg = (void *)(uintptr_t)mod } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH | SLEEP_RETENTION_MODULE_ATTR_KEEP_DOMAIN_WHILE_ATTACHED,
    };
    TEST_ESP_OK(sleep_retention_module_init(mod, &init_param));

    /* Inited without allocate must not be dropped by the filter. */
    sleep_retention_module_bitmap_t inited = sleep_retention_get_inited_modules();
    sleep_retention_module_bitmap_t effective = sleep_retention_pd_constraint_filter(inited);
    TEST_ASSERT(test_module_bit(&inited, mod));
    TEST_ASSERT(test_module_bit(&effective, mod));

    TEST_ESP_OK(sleep_retention_module_allocate(mod));
    effective = sleep_retention_pd_constraint_filter(inited);
    TEST_ASSERT_FALSE(test_module_bit(&effective, mod));
    /* Unrelated inited modules must stay; filter only clears this detached module */
    sleep_retention_module_bitmap_t expect = inited;
    expect.bitmap[mod >> 5] &= ~BIT(mod % 32);
    TEST_ASSERT(sleep_retention_module_bitmap_eq(effective, expect));

    TEST_ESP_OK(sleep_retention_module_attach(mod));
    effective = sleep_retention_pd_constraint_filter(sleep_retention_get_inited_modules());
    TEST_ASSERT(test_module_bit(&effective, mod));

    TEST_ESP_OK(sleep_retention_module_detach(mod));
    effective = sleep_retention_pd_constraint_filter(sleep_retention_get_inited_modules());
    TEST_ASSERT_FALSE(test_module_bit(&effective, mod));

    TEST_ESP_OK(sleep_retention_module_free(mod));
    effective = sleep_retention_pd_constraint_filter(sleep_retention_get_inited_modules());
    TEST_ASSERT(test_module_bit(&effective, mod));

    TEST_ESP_OK(sleep_retention_module_deinit(mod));
}

TEST_CASE("retention: can go to retention", "[retention]")
{
    // Prepare a TOP PD sleep
    TEST_ESP_OK(esp_sleep_enable_timer_wakeup(1 * 1000 * 1000));
    sleep_cpu_configure(true);

    TEST_ASSERT_EQUAL_INT32(true, peripheral_domain_pd_allowed());
    sleep_retention_dump_modules(stdout);
    vTaskDelay(1000/portTICK_PERIOD_MS);

    ESP_LOGI(TAG, "Going to sleep...");
    esp_light_sleep_start();

    ESP_LOGI(TAG, "After wakeup");
    TEST_ASSERT_EQUAL_INT32(true, peripheral_domain_pd_allowed());
    sleep_retention_dump_modules(stdout);

    sleep_cpu_configure(false);
}
#endif

#if SOC_CPU_HAS_PMA && CONFIG_PM_ESP_SLEEP_POWER_DOWN_CPU
#if SOC_CPU_PMP_EXTENDED_REGIONS && !CONFIG_ESP32P4_SELECTS_REV_LESS_V3
#define PMP_ENTRY_NUM   32
#else
#define PMP_ENTRY_NUM   16
#endif
#define PMA_ENTRY_NUM   16

typedef struct {
    uint32_t pmpaddr[PMP_ENTRY_NUM];
    uint32_t pmpcfg[PMP_ENTRY_NUM / 4];
    uint32_t pmaaddr[PMA_ENTRY_NUM];
    uint32_t pmacfg[PMA_ENTRY_NUM];
} pmp_pma_regs_t;

#define READ_PMPADDR(i) (r->pmpaddr[i] = RV_READ_CSR(CSR_PMPADDR0 + (i)))
#define READ_PMPCFG(i)  (r->pmpcfg[i] = RV_READ_CSR(CSR_PMPCFG0 + (i)))
#define READ_PMAADDR(i) (r->pmaaddr[i] = RV_READ_CSR(CSR_PMAADDR(i)))
#define READ_PMACFG(i)  (r->pmacfg[i] = RV_READ_CSR(CSR_PMACFG(i)))

static void read_pmp_pma(void *arg)
{
    pmp_pma_regs_t *r = (pmp_pma_regs_t *)arg;
    READ_PMPADDR(0);
    READ_PMPADDR(1);
    READ_PMPADDR(2);
    READ_PMPADDR(3);
    READ_PMPADDR(4);
    READ_PMPADDR(5);
    READ_PMPADDR(6);
    READ_PMPADDR(7);
    READ_PMPADDR(8);
    READ_PMPADDR(9);
    READ_PMPADDR(10);
    READ_PMPADDR(11);
    READ_PMPADDR(12);
    READ_PMPADDR(13);
    READ_PMPADDR(14);
    READ_PMPADDR(15);
    READ_PMPCFG(0);
    READ_PMPCFG(1);
    READ_PMPCFG(2);
    READ_PMPCFG(3);
#if PMP_ENTRY_NUM > 16
    READ_PMPADDR(16);
    READ_PMPADDR(17);
    READ_PMPADDR(18);
    READ_PMPADDR(19);
    READ_PMPADDR(20);
    READ_PMPADDR(21);
    READ_PMPADDR(22);
    READ_PMPADDR(23);
    READ_PMPADDR(24);
    READ_PMPADDR(25);
    READ_PMPADDR(26);
    READ_PMPADDR(27);
    READ_PMPADDR(28);
    READ_PMPADDR(29);
    READ_PMPADDR(30);
    READ_PMPADDR(31);
    READ_PMPCFG(4);
    READ_PMPCFG(5);
    READ_PMPCFG(6);
    READ_PMPCFG(7);
#endif
    READ_PMAADDR(0);
    READ_PMAADDR(1);
    READ_PMAADDR(2);
    READ_PMAADDR(3);
    READ_PMAADDR(4);
    READ_PMAADDR(5);
    READ_PMAADDR(6);
    READ_PMAADDR(7);
    READ_PMAADDR(8);
    READ_PMAADDR(9);
    READ_PMAADDR(10);
    READ_PMAADDR(11);
    READ_PMAADDR(12);
    READ_PMAADDR(13);
    READ_PMAADDR(14);
    READ_PMAADDR(15);
    READ_PMACFG(0);
    READ_PMACFG(1);
    READ_PMACFG(2);
    READ_PMACFG(3);
    READ_PMACFG(4);
    READ_PMACFG(5);
    READ_PMACFG(6);
    READ_PMACFG(7);
    READ_PMACFG(8);
    READ_PMACFG(9);
    READ_PMACFG(10);
    READ_PMACFG(11);
    READ_PMACFG(12);
    READ_PMACFG(13);
    READ_PMACFG(14);
    READ_PMACFG(15);
}

static pmp_pma_regs_t s_boot_regs[portNUM_PROCESSORS];

static void read_pmp_pma_all_cores(pmp_pma_regs_t regs[portNUM_PROCESSORS])
{
    int core = esp_cpu_get_core_id();
    read_pmp_pma(&regs[core]);
#if !CONFIG_FREERTOS_UNICORE
    int other_core = !core;
    ESP_ERROR_CHECK(esp_ipc_call_blocking(other_core, read_pmp_pma, &regs[other_core]));
#endif
}

void save_boot_pmp_pma(void)
{
    read_pmp_pma_all_cores(s_boot_regs);
}

static void check_pmp_pma_restored(bool keep_top_on)
{
    pmp_pma_regs_t after[portNUM_PROCESSORS] = {};
    esp_sleep_context_t sleep_ctx = {};

    TEST_ESP_OK(sleep_cpu_configure(true));
    TEST_ASSERT_TRUE(cpu_domain_pd_allowed());
    if (keep_top_on) {
        TEST_ESP_OK(esp_sleep_pd_config(ESP_PD_DOMAIN_TOP, ESP_PD_OPTION_ON));
    }
    TEST_ESP_OK(esp_sleep_enable_timer_wakeup(100 * 1000));

    esp_sleep_set_sleep_context(&sleep_ctx);
    TEST_ESP_OK(esp_light_sleep_start());
    read_pmp_pma_all_cores(after);
    esp_sleep_set_sleep_context(NULL);

    if (keep_top_on) {
        TEST_ESP_OK(esp_sleep_pd_config(ESP_PD_DOMAIN_TOP, ESP_PD_OPTION_AUTO));
    }
    TEST_ESP_OK(sleep_cpu_configure(false));

    TEST_ASSERT_EQUAL(ESP_OK, sleep_ctx.sleep_request_result);
    TEST_ASSERT_EQUAL_HEX32(PMU_SLEEP_PD_CPU, sleep_ctx.sleep_flags & PMU_SLEEP_PD_CPU);
    TEST_ASSERT_EQUAL_HEX32(keep_top_on ? 0 : PMU_SLEEP_PD_TOP, sleep_ctx.sleep_flags & PMU_SLEEP_PD_TOP);

    for (int core = 0; core < portNUM_PROCESSORS; core++) {
        char msg[32];
        snprintf(msg, sizeof(msg), "core %d pmpaddr", core);
        TEST_ASSERT_EQUAL_HEX32_ARRAY_MESSAGE(s_boot_regs[core].pmpaddr, after[core].pmpaddr, PMP_ENTRY_NUM, msg);
        snprintf(msg, sizeof(msg), "core %d pmpcfg", core);
        TEST_ASSERT_EQUAL_HEX32_ARRAY_MESSAGE(s_boot_regs[core].pmpcfg, after[core].pmpcfg, PMP_ENTRY_NUM / 4, msg);
        snprintf(msg, sizeof(msg), "core %d pmaaddr", core);
        TEST_ASSERT_EQUAL_HEX32_ARRAY_MESSAGE(s_boot_regs[core].pmaaddr, after[core].pmaaddr, PMA_ENTRY_NUM, msg);
        snprintf(msg, sizeof(msg), "core %d pmacfg", core);
        TEST_ASSERT_EQUAL_HEX32_ARRAY_MESSAGE(s_boot_regs[core].pmacfg, after[core].pmacfg, PMA_ENTRY_NUM, msg);
    }
}

TEST_CASE("retention: PMP and PMA registers are restored after CPU power-down", "[retention]")
{
    check_pmp_pma_restored(true);
}

#if CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP
TEST_CASE("retention: PMP and PMA registers are restored after TOP power-down", "[retention]")
{
#if CONFIG_IDF_TARGET_ESP32C5
    if (!ESP_CHIP_REV_ABOVE(efuse_hal_chip_revision(), 102)) {
        TEST_IGNORE_MESSAGE("ESP32-C5 below v1.2 cannot power down the TOP domain");
    }
#endif
    check_pmp_pma_restored(false);
}
#endif
#endif
