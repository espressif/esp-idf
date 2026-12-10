
/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "esp_err.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "esp_bt.h"

#include "btdm_osal.h"
#include "btdm_cpu_offloaded.h"
/* From Modem and Phy */
#include "esp_phy_init.h"
#include "esp_private/esp_modem_clock.h"
#include "esp_private/esp_clk_tree_common.h"

#ifdef CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif

#include "esp_private/sleep_modem.h"
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
#include "esp_private/pm_impl.h"
#include "esp_private/sleep_retention.h"
#endif
#include "soc/rtc.h"

#if CONFIG_IDF_TARGET_ESP32S31
// TODO: remove this include after use of HP_SYS_CLKRST_MODEM_CONF_REG is removed
#include "soc/hp_sys_clkrst_reg.h"
#endif

#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
#include "esp_etm.h"
#include "soc/soc_etm_source.h"
#include "esp_private/etm_interface.h"
#include "esp_private/esp_pau.h"
#include "esp_private/phy.h"
#endif // BT_CTRL_SLEEP_ETM_TRIGGERED_RF
/*
 ***************************************************************************************************
 * Local Defined Macros
 ***************************************************************************************************
 */
#define BTDM_LOG_TAG "BTDM_SLEEP"

#define BTDM_RTC_DELAY_US_LIGHT_SLEEP (1500)
#define BTDM_RTC_DELAY_US_MODEM_SLEEP (400)

#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
static esp_etm_event_handle_t s_btdm_lp_etm_event = NULL;
static esp_etm_task_handle_t s_btdm_lp_etm_task = NULL;
static esp_etm_channel_handle_t s_btdm_lp_etm_channel = NULL;
static uint8_t s_btdm_lp_phy_clk_en = false;
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF


typedef union {
    struct {
        uint32_t rsv:31;
        uint32_t bt_wakeup:1;
    };
    uint32_t val;
} btdm_lp_wakeup_params_t;

/*
 ***************************************************************************************************
 * External Functions
 ***************************************************************************************************
 */
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
#if UC_BT_CTRL_SLEEP_ENABLE
static bool btdm_lp_check_wakeup_by_bt(void);
#endif // UC_BT_CTRL_SLEEP_ENABLE
extern bool r_btdm_sleep_should_skip_light_sleep_check(void);
extern const sleep_retention_entries_config_t *r_btdm_mac_retention_link_get(uint8_t *size);
extern void r_btdm_sleep_wake_up_overhead_set(uint32_t overhead);
#if UC_BT_CTRL_BR_EDR_IS_ENABLE
extern esp_err_t sleep_modem_bredr_mac_retention_create(void);
#endif // UC_BT_CTRL_BR_EDR_IS_ENABLE
#if UC_BT_CTRL_BLE_IS_ENABLE
extern esp_err_t sleep_modem_ble_mac_retention_create(void);
#endif // UC_BT_CTRL_BLE_IS_ENABLEs
#endif /* CONFIG_FREERTOS_USE_TICKLESS_IDLE */
extern int r_btdm_hal_rtc_freq_set(uint64_t rtc_freq);
extern void r_btdm_sleep_set_sleep_cb(void *s_cb, void *w_cb, void *s_arg, void *w_arg,
                                      uint32_t us_to_enabled);

/*
 ***************************************************************************************************
 * Local Variables
 ***************************************************************************************************
 */
static bool s_bt_active = false;
static DRAM_ATTR modem_clock_lpclk_src_t s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_INVALID;

#ifdef CONFIG_PM_ENABLE
static DRAM_ATTR esp_pm_lock_handle_t s_pm_lock = NULL;
#endif // CONFIG_PM_ENABLE
static uint32_t s_bt_xtal_lpclk_freq = 100000;
static uint32_t s_bt_lpclk_freq = 0;
static uint8_t s_btdm_lp_modem_clk_en = 0;
static uint8_t s_btdm_lp_modem_apb_clk_en = 0;
#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
static void btdm_lp_soc_etm_set_enable(bool enable);
static bool s_btdm_lp_cpu_offloaded_rf_triggered = false;
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
/*
 ***************************************************************************************************
 * Static Function Definitions
 ***************************************************************************************************
 */
#if !CONFIG_IDF_ENV_FPGA
static uint32_t btdm_lp_get_int_rc_freq(void)
{
    uint32_t rtc_freq = 0;

    if (rtc_clk_slow_src_get() != SOC_RTC_SLOW_CLK_SRC_DEFAULT) {
        esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_RC_SLOW, ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT, &rtc_freq);
        if (!rtc_freq) {
            esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_RC_SLOW, ESP_CLK_TREE_SRC_FREQ_PRECISION_APPROX, &rtc_freq);
            ESP_LOGW(BTDM_LOG_TAG, "Failed to get exact RC_SLOW frequency, using approximate frequency\n");
        }
#if CONFIG_IDF_TARGET_ESP32H4
        /* BT LP clock is RC_SLOW divided by 4. */
        rtc_freq >>= 2;
#endif
        rtc_freq /= 5;
    } else {
        rtc_freq = esp_clk_tree_lp_slow_get_freq_hz(ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED) / 5;
    }
    return rtc_freq;
}

static void
btdm_lp_rtc_slow_clk_select(uint8_t slow_clk_src)
{

    /* Select slow clock source for BT momdule */
    switch (slow_clk_src) {
        case MODEM_CLOCK_LPCLK_SRC_MAIN_XTAL:
            ESP_LOGI(BTDM_LOG_TAG, "Using main XTAL as clock source");
            modem_clock_select_lp_clock_source(
                PERIPH_BT_MODULE, slow_clk_src,
                (CONFIG_XTAL_FREQ * 1000000 / s_bt_xtal_lpclk_freq - 1));
            break;
        case MODEM_CLOCK_LPCLK_SRC_RC_SLOW:
#if UC_BT_CTRL_SLEEP_ENABLE
            ESP_LOGW(BTDM_LOG_TAG, "Using 136 kHz RC as clock source, use with caution as it may "
                                   "not maintain ACL or Sync process due to low clock accuracy!");
#else
            ESP_LOGI(BTDM_LOG_TAG, "Using 136 kHz RC as clock source");
#endif // UC_BT_CTRL_SLEEP_ENABLE
            modem_clock_select_lp_clock_source(PERIPH_BT_MODULE, slow_clk_src, (5 - 1));
            break;
        case MODEM_CLOCK_LPCLK_SRC_XTAL32K:
            ESP_LOGI(BTDM_LOG_TAG, "Using external 32.768 kHz XTAL as clock source");
            modem_clock_select_lp_clock_source(PERIPH_BT_MODULE, slow_clk_src, (1 - 1));
            break;
        case MODEM_CLOCK_LPCLK_SRC_RC32K:
#if UC_BT_CTRL_SLEEP_ENABLE
            ESP_LOGI(BTDM_LOG_TAG, "Using 32 kHz RC as clock source, can only run legacy ADV or "
                                   "SCAN due to low clock accuracy!");
#else
            ESP_LOGI(BTDM_LOG_TAG, "Using 32 kHz RC as clock source");
#endif // UC_BT_CTRL_SLEEP_ENABLE
            modem_clock_select_lp_clock_source(PERIPH_BT_MODULE, slow_clk_src, (1 - 1));
            break;
        case MODEM_CLOCK_LPCLK_SRC_EXT32K:
#if UC_BT_CTRL_SLEEP_ENABLE
            ESP_LOGI(BTDM_LOG_TAG, "Using 32 kHz oscillator as clock source, can only run legacy "
                                   "ADV or SCAN due to low clock accuracy!");
#else
            ESP_LOGI(BTDM_LOG_TAG, "Using 32 kHz oscillator as clock source");
#endif // UC_BT_CTRL_SLEEP_ENABLE
            modem_clock_select_lp_clock_source(PERIPH_BT_MODULE, slow_clk_src, (1 - 1));
            break;
        default:
            ESP_LOGE(BTDM_LOG_TAG, "Unsupported clock source");
            assert(0);
            break;
    }
}
#endif /* !CONFIG_IDF_ENV_FPGA */

static void
btdm_lp_timer_clk_init(esp_bt_ctrl_btdm_config_t *cfg)
{
    (void)cfg;
#if CONFIG_IDF_ENV_FPGA
    if (s_bt_lpclk_src == MODEM_CLOCK_LPCLK_SRC_INVALID) {
        /* FPGA uses the 32 kHz RC. The modem LP clock mux is left unchanged. */
        s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_RC32K;
        s_bt_lpclk_freq = 32000;
    }
#else
    if (s_bt_lpclk_src == MODEM_CLOCK_LPCLK_SRC_INVALID) {
#if CONFIG_BT_CTRL_LP_CLK_SRC_MAIN_XTAL
        s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_MAIN_XTAL;
        s_bt_lpclk_freq = s_bt_xtal_lpclk_freq;
#elif UC_BT_CTRL_BR_EDR_IS_ENABLE
        /* sleep_en defaults to the Kconfig value, but the application may clear it before init. */
        if (!cfg->sleep_en) {
            s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_MAIN_XTAL;
            s_bt_lpclk_freq = s_bt_xtal_lpclk_freq;
        }
#endif
    }

    if (s_bt_lpclk_src == MODEM_CLOCK_LPCLK_SRC_INVALID) {
#if CONFIG_RTC_CLK_SRC_INT_RC
        s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_RC_SLOW;
#elif CONFIG_RTC_CLK_SRC_EXT_CRYS
        uint32_t clk_freq = 0;
        if ((rtc_clk_slow_src_get() == SOC_RTC_SLOW_CLK_SRC_XTAL32K) &&
            !esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_XTAL32K, ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT, &clk_freq) &&
            (clk_freq > 32700 && clk_freq < 33800) ) {
            s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_XTAL32K;
            s_bt_lpclk_freq = 32768;
        } else {
            ESP_LOGW(BTDM_LOG_TAG, "32.768kHz XTAL detection error, switch to main XTAL as Bluetooth sleep clock");
            s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_MAIN_XTAL;
            s_bt_lpclk_freq = s_bt_xtal_lpclk_freq;
        }
#elif CONFIG_RTC_CLK_SRC_INT_RC32K
        s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_RC32K;
        s_bt_lpclk_freq = 32000;
#elif CONFIG_RTC_CLK_SRC_EXT_OSC
        s_bt_lpclk_src = MODEM_CLOCK_LPCLK_SRC_EXT32K;
        s_bt_lpclk_freq = 32000;
#else
        ESP_LOGE(BTDM_LOG_TAG, "Unsupported clock source");
        assert(0);
#endif
    }

    if (s_bt_lpclk_src == MODEM_CLOCK_LPCLK_SRC_RC_SLOW) {
        s_bt_lpclk_freq = btdm_lp_get_int_rc_freq();
    }

    btdm_lp_rtc_slow_clk_select(s_bt_lpclk_src);
#endif /* CONFIG_IDF_ENV_FPGA */
}

modem_clock_lpclk_src_t btdm_lp_get_lpclk_src(void)
{
    return s_bt_lpclk_src;
}


void btdm_lp_set_lpclk_src(modem_clock_lpclk_src_t clk_src)
{
    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
        return;
    }

    if (clk_src >= MODEM_CLOCK_LPCLK_SRC_MAX) {
        return;
    }

    s_bt_lpclk_src = clk_src;
}

uint32_t btdm_lp_get_lpclk_freq(void)
{
    return s_bt_xtal_lpclk_freq;
}

void btdm_lp_set_lpclk_freq(uint32_t clk_freq)
{
    uint32_t xtal_freq;

    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
        return;
    }

    if (!clk_freq) {
        return;
    }

    xtal_freq = CONFIG_XTAL_FREQ * 1000000;
    if (xtal_freq % clk_freq) {
        return;
    }

    s_bt_xtal_lpclk_freq = clk_freq;
}

static void
btdm_lp_timer_clk_deinit(void)
{
    /* FPGA init leaves the modem LP clock mux unchanged, so do not deselect it here. */
#if !CONFIG_IDF_ENV_FPGA
    modem_clock_deselect_lp_clock_source(PERIPH_BT_MODULE);
#endif
}

void
btdm_lp_sleep_cb(uint32_t enable_tick, void *arg)
{
    if (!s_bt_active) {
        return;
    }
#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
    s_btdm_lp_cpu_offloaded_rf_triggered = false;
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF

    esp_phy_disable(PHY_MODEM_BT);
#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
    pau_regdma_clear_etm_task_triggered(0);
#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    btdm_cpu_offloaded_rf_flag_clear();
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    if (s_btdm_lp_phy_clk_en) {
        modem_clock_module_disable(PERIPH_PHY_MODULE);
        s_btdm_lp_phy_clk_en = 0;
    }
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
#ifdef CONFIG_PM_ENABLE
    esp_pm_lock_release(s_pm_lock);
#endif // CONFIG_PM_ENABLE
    s_bt_active = false;
}

void
btdm_lp_wake_up_cb(void *arg)
{
    btdm_lp_wakeup_params_t *params;

    if (s_bt_active) {
        return;
    }
#ifdef CONFIG_PM_ENABLE
    esp_pm_lock_acquire(s_pm_lock);
#endif // CONFIG_PM_ENABLE
    params = (btdm_lp_wakeup_params_t *)arg;
    if (params) {
        params->bt_wakeup = 0;
    }
    esp_phy_enable(PHY_MODEM_BT);
#if UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE
    if (params) {
        params->bt_wakeup = btdm_lp_check_wakeup_by_bt();
    }
#endif // UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE
    s_bt_active = true;
}

#if UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE
static bool btdm_lp_check_wakeup_by_bt(void)
{
   return (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_BT));
}

static esp_err_t
btdm_lp_modem_retention_create(void)
{
    uint8_t size = 0;
    const sleep_retention_entries_config_t *btdm_mac_modem_config =
        r_btdm_mac_retention_link_get(&size);
    esp_err_t err = sleep_retention_entries_create(btdm_mac_modem_config, size, REGDMA_LINK_PRI_5,
                                                   SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err) {
        ESP_LOGE(BTDM_LOG_TAG, "Modem BTDM MAC retention initialization error: %d", err);
        return err;
    }

#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    err = btdm_cpu_offloaded_mac_retention_create();
    if (err) {
        return err;
    }
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED

#if UC_BT_CTRL_BR_EDR_IS_ENABLE
    // TODO: check the return value. Shouldn't invoke the upper layer function directly.
    err = sleep_modem_bredr_mac_retention_create();
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT bredr modem state init error");
        return err;
    }
#endif // UC_BT_CTRL_BR_EDR_IS_ENABLE

#if UC_BT_CTRL_BLE_IS_ENABLE
    // TODO: check the return value. Shouldn't invoke the upper layer function directly.
    err = sleep_modem_ble_mac_retention_create();
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT ble modem state init error");
        return err;
    }
#endif // UC_BT_CTRL_BLE_IS_ENABLE

#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    err = btdm_cpu_offloaded_power_ctrl_retention_create();
    if (err) {
        return err;
    }
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    return err;
}

static esp_err_t
btdm_lp_modem_state_init(void)
{
    sleep_retention_module_init_param_t init_param = {
        .cbs = {.create = {.handle = (void *)btdm_lp_modem_retention_create, .arg = NULL}},
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
        .depends = RETENTION_MODULE_BITMAP_INIT(CLOCK_MODEM)
    };
#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    init_param.depends.bitmap[SLEEP_RETENTION_MODULE_POWER >> 5] |= BIT(SLEEP_RETENTION_MODULE_POWER % 32);
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED

    esp_err_t err = sleep_retention_module_init(SLEEP_RETENTION_MODULE_BLE_MAC, &init_param);
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT sleep retention init error");
        return err;
    }

    err = sleep_retention_module_allocate(SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT sleep retention allocate error");
        return err;
    }

    err = sleep_retention_module_attach(SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT sleep retention attach error");
    }
    return err;
}

static void
btdm_lp_modem_state_deinit(void)
{
    esp_err_t err = sleep_retention_module_detach(SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT sleep retention detach error");
    }

    err = sleep_retention_module_free(SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT sleep retention free error");
    }

    err = sleep_retention_module_deinit(SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err != ESP_OK) {
        ESP_LOGE(BTDM_LOG_TAG, "BT sleep retention deinit error");
    }
}
#endif // UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE

#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
static esp_err_t btdm_lp_del_etm_event(esp_etm_event_t *event)
{
    free(event);
    return ESP_OK;
}

static esp_err_t btdm_lp_del_etm_task(esp_etm_task_t *task)
{
    free(task);
    return ESP_OK;
}

static int btdm_lp_new_etm_event(void)
{
    s_btdm_lp_etm_event = btdm_osal_malloc(sizeof(esp_etm_event_t), 0);
    if (!s_btdm_lp_etm_event) {
        goto err;
    }

    s_btdm_lp_etm_event->event_id = MODEM_EVT_G0;
    s_btdm_lp_etm_event->del = btdm_lp_del_etm_event;
    s_btdm_lp_etm_event->trig_periph = ETM_TRIG_PERIPH_MODEM;
    return 0;
err:
    if (s_btdm_lp_etm_event) {
        btdm_lp_del_etm_event(s_btdm_lp_etm_event);
    }
    return -1;
}

static int btdm_lp_new_etm_task(void)
{
    s_btdm_lp_etm_task = btdm_osal_malloc(sizeof(esp_etm_task_t), 0);
    if (!s_btdm_lp_etm_task) {
        goto err;
    }

    s_btdm_lp_etm_task->task_id = REGDMA_TASK_START0;
    s_btdm_lp_etm_task->del = btdm_lp_del_etm_task;
    s_btdm_lp_etm_task->trig_periph = ETM_TRIG_PERIPH_MODEM;
    return 0;
err:
    if (s_btdm_lp_etm_task) {
        btdm_lp_del_etm_task(s_btdm_lp_etm_task);
    }
    return -1;
}

static int btdm_lp_soc_etm_configure_init(void)
{
    int rc;
    esp_etm_channel_config_t etm_config = {.flags.allow_pd = 1,};

    if (s_btdm_lp_etm_channel) {
        return 0;
    }
    rc = 0;
    rc = btdm_lp_new_etm_event();
    if(rc != 0) {
        return rc;
    }

    rc = btdm_lp_new_etm_task();
    if(rc != 0) {
        return rc;
    }

    rc = esp_etm_new_channel(&etm_config, &s_btdm_lp_etm_channel);
    if(rc != 0) {
        return rc;
    }

    rc = esp_etm_channel_connect(s_btdm_lp_etm_channel, s_btdm_lp_etm_event, s_btdm_lp_etm_task);
    if(rc != 0) {
        return rc;
    }

    rc = esp_etm_channel_enable(s_btdm_lp_etm_channel);
    pau_regdma_set_etm_modem_link_config();
    return rc;
}

static void btdm_lp_soc_etm_configure_deinit(void)
{
    int rc;

    if (s_btdm_lp_etm_task) {
        rc = esp_etm_del_task(s_btdm_lp_etm_task);
        assert(rc == 0);
        s_btdm_lp_etm_task = NULL;
    }

    if (s_btdm_lp_etm_event) {
        rc = esp_etm_del_event(s_btdm_lp_etm_event);
        assert(rc == 0);
        s_btdm_lp_etm_event = NULL;
    }

    if (!s_btdm_lp_etm_channel) {
        return;
    }

    esp_etm_channel_disable(s_btdm_lp_etm_channel);

    rc = esp_etm_del_channel(s_btdm_lp_etm_channel);
    assert(rc == 0);

    s_btdm_lp_etm_channel = NULL;
}

static void IRAM_ATTR btdm_lp_soc_etm_set_enable(bool enable)
{
    if (!s_btdm_lp_etm_channel) {
        return;
    }

    if (enable) {
        esp_etm_channel_enable(s_btdm_lp_etm_channel);
    } else {
        esp_etm_channel_disable(s_btdm_lp_etm_channel);
    }
}

static bool IRAM_ATTR btdm_lp_etm_phy_retention_task_triggered(bool prepare)
{
    if (prepare && (s_btdm_lp_cpu_offloaded_rf_triggered || phy_get_modem_flag())) {
        return true;
    }

#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    if (btdm_cpu_offloaded_rf_enabled_check()) {
        return true;
    }
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED

    if (pau_regdma_check_etm_task_triggered(0)) {
        return true;
    }

    return false;
}

bool IRAM_ATTR btdm_lp_check_phy_etm_task_triggered(void)
{
    btdm_lp_soc_etm_set_enable(false);
    return btdm_lp_etm_phy_retention_task_triggered(0);
}

void btdm_lp_disable_etm_phy_retention_task(void)
{
	s_btdm_lp_cpu_offloaded_rf_triggered = true;
    /* Disable the ETM task to prevent the RF enable from being triggered */
    btdm_lp_soc_etm_set_enable(false);
}
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF

/*
 ***************************************************************************************************
 * Public Function Definitions
 ***************************************************************************************************
 */
void
btdm_lp_enable_clock(esp_bt_ctrl_btdm_config_t *cfg)
{
    if (!s_btdm_lp_modem_clk_en) {
        modem_clock_module_enable(PERIPH_BT_MODULE);
        s_btdm_lp_modem_clk_en = 1;
    }
    if (!s_btdm_lp_modem_apb_clk_en) {
        modem_clock_module_enable(PERIPH_BT_APB_MODULE);
        modem_clock_module_mac_reset(PERIPH_BT_MODULE);
        btdm_lp_timer_clk_init(cfg);
        s_btdm_lp_modem_apb_clk_en = 1;
    }
}

void
btdm_lp_disable_clock(void)
{
    if (s_btdm_lp_modem_apb_clk_en) {
        btdm_lp_timer_clk_deinit();
        modem_clock_module_disable(PERIPH_BT_APB_MODULE);
        s_btdm_lp_modem_apb_clk_en = 0;
    }
    if (s_btdm_lp_modem_clk_en) {
        modem_clock_module_disable(PERIPH_BT_MODULE);
        s_btdm_lp_modem_clk_en = 0;
    }
}

int
btdm_lp_init(void)
{
    esp_err_t rc = 0;

#if UC_BT_CTRL_SLEEP_ENABLE
    ESP_LOGI(BTDM_LOG_TAG, "Bluetooth modem sleep is enabled");
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
    r_btdm_sleep_set_sleep_cb(btdm_lp_sleep_cb, btdm_lp_wake_up_cb, 0, 0,
                              BTDM_RTC_DELAY_US_LIGHT_SLEEP);
#else
    r_btdm_sleep_set_sleep_cb(btdm_lp_sleep_cb, btdm_lp_wake_up_cb, 0, 0,
                              BTDM_RTC_DELAY_US_MODEM_SLEEP);
#endif /* FREERTOS_USE_TICKLESS_IDLE */
#endif // UC_BT_CTRL_SLEEP_ENABLE

#ifdef CONFIG_PM_ENABLE
    rc = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "bt", &s_pm_lock);
    if (rc != ESP_OK) {
        return -1;
    }
#if UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE
    /* Create a new regdma link for BLE related register restoration */
    rc = btdm_lp_modem_state_init();
    assert(rc == 0);
    esp_sleep_enable_bt_wakeup();
    ESP_LOGW(BTDM_LOG_TAG, "Enable light sleep, the wake up source is modem lp timer");

    rc = esp_pm_register_inform_out_light_sleep_overhead_callback(r_btdm_sleep_wake_up_overhead_set);
    if (rc != ESP_OK) {
        return -3;
    }
    rc = esp_pm_register_skip_light_sleep_callback(r_btdm_sleep_should_skip_light_sleep_check);
    if (rc != ESP_OK) {
        return -4;
    }
#endif /* UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE */
#endif /* CONFIG_PM_ENABLE */
#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
    rc = btdm_lp_soc_etm_configure_init();
    if (rc != ESP_OK) {
        return -5;
    }
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
    r_btdm_hal_rtc_freq_set(s_bt_lpclk_freq);
#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    /* Set config for BLE CPU-Offloaded mode */
    btdm_cpu_offloaded_config();
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED

    return rc;
}

void
btdm_lp_deinit(void)
{
#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
    btdm_lp_soc_etm_configure_deinit();
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
#if UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE
    esp_pm_unregister_skip_light_sleep_callback(r_btdm_sleep_should_skip_light_sleep_check);
    esp_pm_unregister_inform_out_light_sleep_overhead_callback(r_btdm_sleep_wake_up_overhead_set);
    esp_sleep_disable_bt_wakeup();
    btdm_lp_modem_state_deinit();
#endif /* UC_BT_CTRL_SLEEP_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE */
#ifdef CONFIG_PM_ENABLE
    /* lock should be released first */
    if (s_pm_lock) {
        esp_pm_lock_delete(s_pm_lock);
        s_pm_lock = NULL;
    }
#endif // CONFIG_PM_ENABLE
}

void
btdm_lp_reset(bool enable_stage)
{
    // TODO: For enable_stage, need to disable the phy by default.
    if (enable_stage) {
        assert(!s_bt_active);

#if CONFIG_PM_ENABLE
        esp_pm_lock_acquire(s_pm_lock);
#endif // CONFIG_PM_ENABLE
#if SOC_PM_SUPPORT_REGDMA_TRIGGERED_PHY
        esp_phy_modem_init(SLEEP_MODEM_BT);
#endif // SOC_PM_SUPPORT_REGDMA_TRIGGERED_PHY
        esp_phy_enable(PHY_MODEM_BT);
#if CONFIG_IDF_TARGET_ESP32H4
        // TODO: Need to be deleted.
        void phy_set_rfpll_xpd(bool en);
        phy_set_rfpll_xpd(0);
#endif
        esp_btbb_enable();
        s_bt_active = true;
    } else {
        esp_btbb_disable();
        if (s_bt_active) {
#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
            /* Clear before phy_disable releases s_phy_access_lock, so the next modem's
             * esp_phy_enable does not wait on a trigger left by this controller. */
            pau_regdma_clear_etm_task_triggered(0);
#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED
            btdm_cpu_offloaded_rf_flag_clear();
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED
            s_btdm_lp_cpu_offloaded_rf_triggered = false;
#endif // CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
            esp_phy_disable(PHY_MODEM_BT);
#if CONFIG_PM_ENABLE
            esp_pm_lock_release(s_pm_lock);
#endif // CONFIG_PM_ENABLE
            s_bt_active = false;
        }
#if SOC_PM_SUPPORT_REGDMA_TRIGGERED_PHY
        esp_phy_modem_deinit(SLEEP_MODEM_BT);
#endif // SOC_PM_SUPPORT_REGDMA_TRIGGERED_PHY
    }
}

void
btdm_lp_shutdown(void)
{
    modem_clock_module_mac_reset(PERIPH_BT_MODULE);
    if (s_bt_active) {
        // esp_phy_disable(PHY_MODEM_BT);
        s_bt_active = false;
    }
}

/*
 ***************************************************************************************************
 * External Function Definitions for other modules
 ***************************************************************************************************
 */
void IRAM_ATTR
e_btdm_lp_modem_clock_set(bool enable)
{
#if !UC_BT_CTRL_CPU_OFFLOADED_ENABLED
    if (enable) {
        if (!s_btdm_lp_modem_clk_en) {
            modem_clock_module_enable(PERIPH_BT_MODULE);
            s_btdm_lp_modem_clk_en = 1;
        }
    } else {
        if (!s_bt_active && s_btdm_lp_modem_clk_en) {
            modem_clock_module_disable(PERIPH_BT_MODULE);
            s_btdm_lp_modem_clk_en = 0;
        }
    }
#endif // !UC_BT_CTRL_CPU_OFFLOADED_ENABLED
}

void IRAM_ATTR e_btdm_sleep_etm_rf_prepare(void)
{
#if CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
    if (!btdm_lp_etm_phy_retention_task_triggered(1)) {
        pau_regdma_set_etm_modem_link_config();
        btdm_lp_soc_etm_set_enable(true);
        if (!s_btdm_lp_phy_clk_en) {
            /* Set phy clock ref to prevent unwanted phy clock disable during RF enable */
            modem_clock_module_enable(PERIPH_PHY_MODULE);
            s_btdm_lp_phy_clk_en = 1;
        }
    }
#endif //CONFIG_BT_CTRL_SLEEP_ETM_TRIGGERED_RF
}
