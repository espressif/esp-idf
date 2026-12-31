/*
 * SPDX-FileCopyrightText: 2016-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <sys/lock.h>
#include <sys/param.h>
#include <assert.h>

#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_pm.h"
#include "esp_log.h"
#include "esp_cpu.h"
#include "esp_clk_tree.h"
#include "soc/soc_caps.h"

#include "esp_private/esp_sleep_internal.h"
#include "esp_private/crosscore_int.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/startup_internal.h"

#include "soc/rtc.h"
#include "hal/uart_ll.h"
#include "hal/uart_types.h"


#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/portmacro.h"
#if CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
#include "xtensa_timer.h"
#include "xtensa/core-macros.h"
#endif

#include "esp_private/pm_impl.h"
#include "esp_private/pm_trace.h"
#include "esp_private/esp_timer_private.h"
#include "esp_timer.h"
#include "esp_private/esp_clk.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_private/sleep_cpu.h"
#include "esp_private/sleep_gpio.h"
#include "esp_private/sleep_modem.h"
#include "esp_private/esp_clk_utils.h"
#include "esp_sleep.h"
#include "esp_memory_utils.h"
#include "esp_rom_sys.h"

#if CONFIG_PM_TICKLESS_IDLE_WAITI
#include "hal/rtc_timer_hal.h"
#include "hal/systimer_ll.h"
#include "esp_private/systimer.h"
#include "esp_private/freertos_idf_additions_priv.h"
#include "esp_intr_alloc.h"
#if CONFIG_ESP_TASK_WDT_EN
#include "esp_private/esp_task_wdt.h"
#endif
#if CONFIG_ESP_INT_WDT
#include "esp_private/esp_int_wdt.h"
#endif
#if SOC_LP_PERIPH_SHARE_INTERRUPT
#include "esp_private/rtc_ctrl.h"
#endif

#if SOC_LP_PERIPH_SHARE_INTERRUPT
#define TICKLESS_WAITI_LP_TIMER_INTR_SOURCE   ETS_LP_TIMER_INTR_SOURCE
#else
#if CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
#define TICKLESS_WAITI_LP_TIMER_INTR_SOURCE   ETS_LP_TIMER_REG_0_INTR_SOURCE
#else
#define TICKLESS_WAITI_LP_TIMER_INTR_SOURCE   ETS_LP_RTC_TIMER_INTR_SOURCE
/* LP_RTC_TIMER is shared by the LP timer alarm and brownout detector (see power_supply_periph.c). */
#define TICKLESS_WAITI_LP_TIMER_INTR_STATUS   ((uint32_t)&LP_TIMER.int_st)
#define TICKLESS_WAITI_LP_TIMER_INTR_MASK     BIT(31) /* LP_TIMER_SOC_WAKEUP_INT_ST */
#endif
#endif /* !SOC_LP_PERIPH_SHARE_INTERRUPT */
#endif /* CONFIG_PM_TICKLESS_IDLE_WAITI */

#define MHZ (1000000)

#ifdef CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
/* CCOMPARE update timeout, in CPU cycles. Any value above ~600 cycles will work
 * for the purpose of detecting a deadlock.
 */
#define CCOMPARE_UPDATE_TIMEOUT 1000000

/* The number of CPU cycles required from obtaining the base ccount to configuring
   the calculated ccompare value. (In order to avoid ccompare being updated to a value
   smaller than the current ccount, this update should be discarded if the next tick
   is too close to this moment, and this value is used to calculate the threshold for
   determining whether or not a skip is required.)
 */
#define CCOMPARE_PREPARE_CYCLES_IN_FREQ_UPDATE  60
#endif // CONFIG_FREERTOS_SYSTICK_USES_CCOUNT

/* When tickless idle is used, wake this number of microseconds earlier than
 * the next tick.
 */
#define TICKLESS_IDLE_EARLY_WAKEUP_US 100

#if CONFIG_IDF_TARGET_ESP32
/* Minimal divider at which REF_CLK_FREQ can be obtained */
#define REF_CLK_DIV_MIN 10
#elif CONFIG_IDF_TARGET_ESP32S2
/* Minimal divider at which REF_CLK_FREQ can be obtained */
#define REF_CLK_DIV_MIN 2
#endif

#ifdef CONFIG_PM_PROFILING
#define WITH_PROFILING
#endif

static portMUX_TYPE s_switch_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_cpu_freq_switch_lock[CONFIG_FREERTOS_NUMBER_OF_CORES] = {
    [0 ... (CONFIG_FREERTOS_NUMBER_OF_CORES - 1)] = portMUX_INITIALIZER_UNLOCKED
};
/* The following state variables are protected using s_switch_lock: */
/* Current sleep mode; When switching, contains old mode until switch is complete */
static pm_mode_t s_mode = PM_MODE_CPU_MAX;
/* True when switch is in progress */
static volatile bool s_is_switching;
/* Number of times each mode was locked */
static size_t s_mode_lock_counts[PM_MODE_COUNT];
/* Bit mask of locked modes. BIT(i) is set iff s_mode_lock_counts[i] > 0. */
static uint32_t s_mode_mask;

#if CONFIG_FREERTOS_USE_TICKLESS_IDLE

#define PERIPH_SKIP_LIGHT_SLEEP_NO 3

/* Indicates if light sleep should be skipped by peripherals. */
static skip_light_sleep_cb_t s_periph_skip_light_sleep_cb[PERIPH_SKIP_LIGHT_SLEEP_NO];

/* Indicates if light sleep entry was skipped in vApplicationSleep for given CPU.
 * This in turn gets used in IDLE hook to decide if `waiti` needs
 * to be invoked or not.
 */
static bool s_skipped_light_sleep[CONFIG_FREERTOS_NUMBER_OF_CORES];

#if CONFIG_FREERTOS_NUMBER_OF_CORES == 2
/* When light sleep is finished on one CPU, it is possible that the other CPU
 * will enter light sleep again very soon, before interrupts on the first CPU
 * get a chance to run. To avoid such situation, set a flag for the other CPU to
 * skip light sleep attempt.
 */
static bool s_skip_light_sleep[CONFIG_FREERTOS_NUMBER_OF_CORES];
#endif // CONFIG_FREERTOS_NUMBER_OF_CORES == 2

static _lock_t s_skip_light_sleep_lock;
#endif // CONFIG_FREERTOS_USE_TICKLESS_IDLE

/* A flag indicating that Idle hook has run on a given CPU;
 * Next interrupt on the same CPU will take s_rtos_lock_handle.
 */
static bool s_core_idle[CONFIG_FREERTOS_NUMBER_OF_CORES];

/* When no RTOS tasks are active, these locks are released to allow going into
 * a lower power mode. Used by ISR hook and idle hook.
 */
static esp_pm_lock_handle_t s_rtos_lock_handle[CONFIG_FREERTOS_NUMBER_OF_CORES];

/* Lookup table of CPU frequency configs to be used in each mode.
 * Initialized by esp_pm_impl_init and modified by esp_pm_configure.
 */
static rtc_cpu_freq_config_t s_cpu_freq_by_mode[PM_MODE_COUNT];

#if CONFIG_PM_WORKAROUND_FREQ_LIMIT_ENABLED
/* Forced CPU_MAX frequency configuration.
 * s_cpu_max_freq_forced indicates whether CPU_MAX frequency is forced.
 * s_cpu_max_freq_force_config stores the forced frequency configuration.
 * Protected by s_switch_lock, same as s_cpu_freq_by_mode.
 */
static bool s_cpu_max_freq_forced = false;
static rtc_cpu_freq_config_t s_cpu_max_freq_force_config;
#endif

/* Whether automatic light sleep is enabled */
static bool s_light_sleep_en = false;

/* When configuration is changed, current frequency may not match the
 * newly configured frequency for the current mode. This is an indicator
 * to the mode switch code to get the actual current frequency instead of
 * relying on the current mode.
 */
static bool s_config_changed = false;

#ifdef WITH_PROFILING
/* Time, in microseconds, spent so far in each mode */
static pm_time_t s_time_in_mode[PM_MODE_COUNT];
/* Timestamp, in microseconds, when the mode switch last happened */
static pm_time_t s_last_mode_change_time;
/* User-readable mode names, used by esp_pm_impl_dump_stats */
static const char* s_mode_names[] = {
        "SLEEP",
        "APB_MIN",
        "APB_MAX",
        "CPU_MAX"
};
static uint32_t s_light_sleep_counts, s_light_sleep_reject_counts;
#endif // WITH_PROFILING

#ifdef CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
/* Indicates to the ISR hook that CCOMPARE needs to be updated on the given CPU.
 * Used in conjunction with cross-core interrupt to update CCOMPARE on the other CPU.
 */
static volatile bool s_need_update_ccompare[CONFIG_FREERTOS_NUMBER_OF_CORES];

/* Divider and multiplier used to adjust (ccompare - ccount) duration.
 * Only set to non-zero values when switch is in progress.
 */
static uint32_t s_ccount_div;
static uint32_t s_ccount_mul;

static void update_ccompare(void);
#endif // CONFIG_FREERTOS_SYSTICK_USES_CCOUNT

static const char* TAG = "pm";

static void do_switch(pm_mode_t new_mode);
static void leave_idle(void);
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
static inline bool periph_should_skip_light_sleep(void);
#endif
static void on_freq_update(uint32_t old_ticks_per_us, uint32_t ticks_per_us);

pm_mode_t esp_pm_impl_get_mode(esp_pm_lock_type_t type, int arg)
{
    (void) arg;
    if (type == ESP_PM_CPU_FREQ_MAX) {
        return PM_MODE_CPU_MAX;
    } else if (type == ESP_PM_APB_FREQ_MAX) {
        return PM_MODE_APB_MAX;
    } else if (type == ESP_PM_NO_LIGHT_SLEEP) {
        return PM_MODE_APB_MIN;
    } else {
        // unsupported mode
        abort();
    }
}

#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
/**
 * @brief Function entry parameter types for light sleep callback functions (if CONFIG_FREERTOS_USE_TICKLESS_IDLE)
 */
struct _esp_pm_sleep_cb_config_t {
    /**
     * Callback function defined by user.
     */
    esp_pm_light_sleep_cb_t cb;
    /**
     * Input parameters of callback function defined by user.
     */
    void *arg;
    /**
     * Execution priority of callback function defined by user.
     */
    uint32_t prior;
    /**
     * Next callback function defined by user.
     */
    struct _esp_pm_sleep_cb_config_t *next;
};

typedef struct _esp_pm_sleep_cb_config_t esp_pm_sleep_cb_config_t;

static esp_pm_sleep_cb_config_t *s_light_sleep_enter_cb_config;
static esp_pm_sleep_cb_config_t *s_light_sleep_exit_cb_config;
static portMUX_TYPE s_sleep_pm_cb_mutex = portMUX_INITIALIZER_UNLOCKED;

esp_err_t esp_pm_light_sleep_register_cbs(esp_pm_sleep_cbs_register_config_t *cbs_conf)
{
    if (cbs_conf->enter_cb == NULL && cbs_conf->exit_cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_sleep_pm_cb_mutex);
    if (cbs_conf->enter_cb != NULL) {
        esp_pm_sleep_cb_config_t **current_enter_ptr = &(s_light_sleep_enter_cb_config);
        while (*current_enter_ptr != NULL) {
            if (((*current_enter_ptr)->cb) == (cbs_conf->enter_cb)) {
                portEXIT_CRITICAL(&s_sleep_pm_cb_mutex);
                return ESP_FAIL;
            }
            current_enter_ptr = &((*current_enter_ptr)->next);
        }
        esp_pm_sleep_cb_config_t *new_enter_config = (esp_pm_sleep_cb_config_t *)heap_caps_malloc(sizeof(esp_pm_sleep_cb_config_t), MALLOC_CAP_INTERNAL);
        if (new_enter_config == NULL) {
            portEXIT_CRITICAL(&s_sleep_pm_cb_mutex);
            return ESP_ERR_NO_MEM; /* Memory allocation failed */
        }
        new_enter_config->cb = cbs_conf->enter_cb;
        new_enter_config->arg = cbs_conf->enter_cb_user_arg;
        new_enter_config->prior = cbs_conf->enter_cb_prior;
        while (*current_enter_ptr != NULL && (*current_enter_ptr)->prior <= new_enter_config->prior) {
            current_enter_ptr = &((*current_enter_ptr)->next);
        }
        new_enter_config->next = *current_enter_ptr;
        *current_enter_ptr = new_enter_config;
    }

    if (cbs_conf->exit_cb != NULL) {
        esp_pm_sleep_cb_config_t **current_exit_ptr = &(s_light_sleep_exit_cb_config);
        while (*current_exit_ptr != NULL) {
            if (((*current_exit_ptr)->cb) == (cbs_conf->exit_cb)) {
                portEXIT_CRITICAL(&s_sleep_pm_cb_mutex);
                return ESP_FAIL;
            }
            current_exit_ptr = &((*current_exit_ptr)->next);
        }
        esp_pm_sleep_cb_config_t *new_exit_config = (esp_pm_sleep_cb_config_t *)heap_caps_malloc(sizeof(esp_pm_sleep_cb_config_t), MALLOC_CAP_INTERNAL);
        if (new_exit_config == NULL) {
            portEXIT_CRITICAL(&s_sleep_pm_cb_mutex);
            return ESP_ERR_NO_MEM; /* Memory allocation failed */
        }
        new_exit_config->cb = cbs_conf->exit_cb;
        new_exit_config->arg = cbs_conf->exit_cb_user_arg;
        new_exit_config->prior = cbs_conf->exit_cb_prior;
        while (*current_exit_ptr != NULL && (*current_exit_ptr)->prior <= new_exit_config->prior) {
            current_exit_ptr = &((*current_exit_ptr)->next);
        }
        new_exit_config->next = *current_exit_ptr;
        *current_exit_ptr = new_exit_config;
    }
    portEXIT_CRITICAL(&s_sleep_pm_cb_mutex);
    return ESP_OK;
}

esp_err_t esp_pm_light_sleep_unregister_cbs(esp_pm_sleep_cbs_register_config_t *cbs_conf)
{
    if (cbs_conf->enter_cb == NULL && cbs_conf->exit_cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_sleep_pm_cb_mutex);
    if (cbs_conf->enter_cb != NULL) {
        esp_pm_sleep_cb_config_t **current_enter_ptr = &(s_light_sleep_enter_cb_config);
        while (*current_enter_ptr != NULL) {
            if ((*current_enter_ptr)->cb == cbs_conf->enter_cb) {
                esp_pm_sleep_cb_config_t *temp = *current_enter_ptr;
                *current_enter_ptr = (*current_enter_ptr)->next;
                free(temp);
                break;
            }
            current_enter_ptr = &((*current_enter_ptr)->next);
        }
    }

    if (cbs_conf->exit_cb != NULL) {
        esp_pm_sleep_cb_config_t **current_exit_ptr = &(s_light_sleep_exit_cb_config);
        while (*current_exit_ptr != NULL) {
            if ((*current_exit_ptr)->cb == cbs_conf->exit_cb) {
                esp_pm_sleep_cb_config_t *temp = *current_exit_ptr;
                *current_exit_ptr = (*current_exit_ptr)->next;
                free(temp);
                break;
            }
            current_exit_ptr = &((*current_exit_ptr)->next);
        }
    }
    portEXIT_CRITICAL(&s_sleep_pm_cb_mutex);
    return ESP_OK;
}

static void IRAM_ATTR esp_pm_execute_enter_sleep_callbacks(int64_t sleep_time_us)
{
    esp_pm_sleep_cb_config_t *enter_current = s_light_sleep_enter_cb_config;
    while (enter_current != NULL) {
        if (enter_current->cb != NULL) {
            if (ESP_OK != (*enter_current->cb)(sleep_time_us, enter_current->arg)) {
                ESP_EARLY_LOGW(TAG, "esp_pm_execute_enter_sleep_callbacks has an err, enter_current = %p", enter_current);
            }
        }
        enter_current = enter_current->next;
    }
}

static void IRAM_ATTR esp_pm_execute_exit_sleep_callbacks(int64_t sleep_time_us)
{
    esp_pm_sleep_cb_config_t *exit_current = s_light_sleep_exit_cb_config;
    while (exit_current != NULL) {
        if (exit_current->cb != NULL) {
            if (ESP_OK != (*exit_current->cb)(sleep_time_us, exit_current->arg)) {
                ESP_EARLY_LOGW(TAG, "esp_pm_execute_exit_sleep_callbacks has an err, exit_current = %p", exit_current);
            }
        }
        exit_current = exit_current->next;
    }
}
#endif

static esp_err_t esp_pm_sleep_configure(const esp_pm_config_t *config)
{
    esp_err_t err = ESP_OK;

#if CONFIG_PM_ESP_SLEEP_POWER_DOWN_CPU && CONFIG_SOC_LIGHT_SLEEP_SUPPORTED
    err = sleep_cpu_configure(config->light_sleep_enable);
    if (err != ESP_OK) {
        return err;
    }
#endif
#if CONFIG_SOC_LIGHT_SLEEP_SUPPORTED
    err = sleep_modem_configure(config->max_freq_mhz, config->min_freq_mhz, config->light_sleep_enable);
#endif
    return err;
}

/**
 * @brief Get frequency configuration for a given mode, considering forced frequency
 *
 * This function returns a pointer to the frequency configuration for the given mode.
 * For PM_MODE_CPU_MAX, if s_cpu_max_freq_forced is true, it returns
 * a pointer to s_cpu_max_freq_force_config. Otherwise, it returns a pointer to
 * s_cpu_freq_by_mode[mode].
 *
 * @param mode Power mode to get configuration for
 * @note Must be called with s_switch_lock held
 * @note Must be in IRAM when called from ISR context (e.g., do_switch)
 * @return rtc_cpu_freq_config_t* Pointer to frequency configuration for the given mode
 */
static inline IRAM_ATTR rtc_cpu_freq_config_t *get_cpu_freq_config_by_mode(pm_mode_t mode)
{
#if CONFIG_PM_WORKAROUND_FREQ_LIMIT_ENABLED
    if (mode == PM_MODE_CPU_MAX && s_cpu_max_freq_forced) {
        return &s_cpu_max_freq_force_config;
    } else {
        return &s_cpu_freq_by_mode[mode];
    }
#else
    return &s_cpu_freq_by_mode[mode];
#endif
}

esp_err_t esp_pm_configure(const void* vconfig)
{
#ifndef CONFIG_PM_ENABLE
    return ESP_ERR_NOT_SUPPORTED;
#endif

    const esp_pm_config_t* config = (const esp_pm_config_t*) vconfig;

#ifndef CONFIG_FREERTOS_USE_TICKLESS_IDLE
    if (config->light_sleep_enable) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif

    int min_freq_mhz = config->min_freq_mhz;
    int max_freq_mhz = config->max_freq_mhz;

    if (min_freq_mhz > max_freq_mhz) {
        return ESP_ERR_INVALID_ARG;
    }

    rtc_cpu_freq_config_t freq_config;
    if (!rtc_clk_cpu_freq_mhz_to_config(min_freq_mhz, &freq_config)) {
        ESP_LOGW(TAG, "invalid min_freq_mhz value (%d)", min_freq_mhz);
        return ESP_ERR_INVALID_ARG;
    }

#ifdef REF_CLK_DIV_MIN
    int xtal_freq_mhz = esp_clk_xtal_freq() / MHZ;
    if (min_freq_mhz < xtal_freq_mhz && min_freq_mhz * MHZ / REF_CLK_FREQ < REF_CLK_DIV_MIN) {
        ESP_LOGW(TAG, "min_freq_mhz should be >= %d", REF_CLK_FREQ * REF_CLK_DIV_MIN / MHZ);
        return ESP_ERR_INVALID_ARG;
    }
#endif

    if (!rtc_clk_cpu_freq_mhz_to_config(max_freq_mhz, &freq_config)) {
        ESP_LOGW(TAG, "invalid max_freq_mhz value (%d)", max_freq_mhz);
        return ESP_ERR_INVALID_ARG;
    }

#if CONFIG_IDF_TARGET_ESP32
    int apb_max_freq = max_freq_mhz; /* CPU frequency in APB_MAX mode */
    if (max_freq_mhz == 240) {
        /* We can't switch between 240 and 80/160 without disabling PLL,
         * so use 240MHz CPU frequency when 80MHz APB frequency is requested.
         */
        apb_max_freq = 240;
    } else if (max_freq_mhz == 160 || max_freq_mhz == 80) {
        /* Otherwise, can use 80MHz
         * CPU frequency when 80MHz APB frequency is requested.
         */
        apb_max_freq = 80;
    }
#else
    /* Maximum SOC APB clock frequency is 40 MHz, maximum Modem (WiFi,
     * Bluetooth, etc..) APB clock frequency is 80 MHz */
    int apb_clk_freq = esp_clk_apb_freq() / MHZ;
#if (CONFIG_ESP_WIFI_ENABLED || CONFIG_BT_ENABLED || CONFIG_IEEE802154_ENABLED) && SOC_PHY_SUPPORTED && !SOC_MODEM_APB_CLOCK_IS_INDEPENDENT
    apb_clk_freq = MAX(apb_clk_freq, MODEM_REQUIRED_MIN_APB_CLK_FREQ / MHZ);
#endif
    int apb_max_freq = MIN(max_freq_mhz, apb_clk_freq); /* CPU frequency in APB_MAX mode */
#endif

    apb_max_freq = MAX(apb_max_freq, min_freq_mhz);

    ESP_LOGI(TAG, "Frequency switching config: "
                  "CPU_MAX: %d, APB_MAX: %d, APB_MIN: %d, Light sleep: %s",
                  max_freq_mhz,
                  apb_max_freq,
                  min_freq_mhz,
                  config->light_sleep_enable ? "ENABLED" : "DISABLED");

    // CPU & Modem power down initialization, which must be initialized before s_light_sleep_en set true,
    // to avoid entering idle and sleep in this function.
    esp_pm_sleep_configure(config);

    portENTER_CRITICAL(&s_switch_lock);
    bool res __attribute__((unused));
    res = rtc_clk_cpu_freq_mhz_to_config(max_freq_mhz, &s_cpu_freq_by_mode[PM_MODE_CPU_MAX]);
    assert(res);
    res = rtc_clk_cpu_freq_mhz_to_config(apb_max_freq, &s_cpu_freq_by_mode[PM_MODE_APB_MAX]);
    assert(res);
    res = rtc_clk_cpu_freq_mhz_to_config(min_freq_mhz, &s_cpu_freq_by_mode[PM_MODE_APB_MIN]);
    assert(res);
    s_cpu_freq_by_mode[PM_MODE_LIGHT_SLEEP] = s_cpu_freq_by_mode[PM_MODE_APB_MIN];

    if (config->light_sleep_enable) {
        // Enable the wakeup source here because the `esp_sleep_disable_wakeup_source` in the `else`
        // branch must be called if corresponding wakeup source is already enabled.
        esp_sleep_enable_timer_wakeup(0);
        esp_sleep_overhead_out_time_refresh();
    } else if (s_light_sleep_en) {
        // Since auto light-sleep will enable the timer wakeup source, to avoid affecting subsequent possible
        // deepsleep requests, disable the timer wakeup source here.
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    }
    s_light_sleep_en = config->light_sleep_enable;
    s_config_changed = true;
    portEXIT_CRITICAL(&s_switch_lock);

    do_switch(PM_MODE_CPU_MAX);
    return ESP_OK;
}

esp_err_t esp_pm_get_configuration(void* vconfig)
{
    if (vconfig == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_pm_config_t* config = (esp_pm_config_t*) vconfig;

    portENTER_CRITICAL(&s_switch_lock);
    config->light_sleep_enable = s_light_sleep_en;
    config->max_freq_mhz = s_cpu_freq_by_mode[PM_MODE_CPU_MAX].freq_mhz;
    config->min_freq_mhz = s_cpu_freq_by_mode[PM_MODE_APB_MIN].freq_mhz;
    portEXIT_CRITICAL(&s_switch_lock);

    return ESP_OK;
}

static pm_mode_t IRAM_ATTR get_lowest_allowed_mode(void)
{
    /* TODO: optimize using ffs/clz */
    if (s_mode_mask >= BIT(PM_MODE_CPU_MAX)) {
        return PM_MODE_CPU_MAX;
    } else if (s_mode_mask >= BIT(PM_MODE_APB_MAX)) {
        return PM_MODE_APB_MAX;
    } else if (s_mode_mask >= BIT(PM_MODE_APB_MIN) || !s_light_sleep_en) {
        return PM_MODE_APB_MIN;
    } else {
        return PM_MODE_LIGHT_SLEEP;
    }
}

void IRAM_ATTR esp_pm_impl_switch_mode(pm_mode_t mode,
        pm_mode_switch_t lock_or_unlock, pm_time_t now)
{
    bool need_switch = false;
    uint32_t mode_mask = BIT(mode);
    portENTER_CRITICAL_SAFE(&s_switch_lock);
    uint32_t count;
    if (lock_or_unlock == MODE_LOCK) {
        count = ++s_mode_lock_counts[mode];
    } else {
        count = s_mode_lock_counts[mode]--;
    }
    if (count == 1) {
        if (lock_or_unlock == MODE_LOCK) {
            s_mode_mask |= mode_mask;
        } else {
            s_mode_mask &= ~mode_mask;
        }
        need_switch = true;
    }

    pm_mode_t new_mode = s_mode;
    if (need_switch) {
        new_mode = get_lowest_allowed_mode();
#ifdef WITH_PROFILING
        if (s_last_mode_change_time != 0) {
            pm_time_t diff = now - s_last_mode_change_time;
            s_time_in_mode[s_mode] += diff;
        }
        s_last_mode_change_time = now;
#endif // WITH_PROFILING
    }
    portEXIT_CRITICAL_SAFE(&s_switch_lock);
    if (need_switch) {
        do_switch(new_mode);
    }
}

/**
 * @brief Update clock dividers in esp_timer and FreeRTOS, and adjust CCOMPARE
 * values on both CPUs.
 * @param old_ticks_per_us old CPU frequency
 * @param ticks_per_us new CPU frequency
 */
static void IRAM_ATTR on_freq_update(uint32_t old_ticks_per_us, uint32_t ticks_per_us)
{
#ifdef CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
#ifdef XT_RTOS_TIMER_INT
    /* Calculate new tick divisor */
    _xt_tick_divisor = ticks_per_us * MHZ / XT_TICK_PER_SEC;
#endif

    int core_id = xPortGetCoreID();
    if (s_rtos_lock_handle[core_id] != NULL) {
        ESP_PM_TRACE_ENTER(CCOMPARE_UPDATE, core_id);
        /* ccount_div and ccount_mul are used in esp_pm_impl_update_ccompare
         * to calculate new CCOMPARE value.
         */
        s_ccount_div = old_ticks_per_us;
        s_ccount_mul = ticks_per_us;

        /* Update CCOMPARE value on this CPU */
        update_ccompare();

#if CONFIG_FREERTOS_NUMBER_OF_CORES == 2
        /* Send interrupt to the other CPU to update CCOMPARE value */
        int other_core_id = (core_id == 0) ? 1 : 0;

        s_need_update_ccompare[other_core_id] = true;
        esp_crosscore_int_send_freq_switch(other_core_id);

        int timeout = 0;
        while (s_need_update_ccompare[other_core_id]) {
            if (++timeout == CCOMPARE_UPDATE_TIMEOUT) {
                assert(false && "failed to update CCOMPARE, possible deadlock");
            }
        }
#endif // CONFIG_FREERTOS_NUMBER_OF_CORES == 2

        s_ccount_mul = 0;
        s_ccount_div = 0;
        ESP_PM_TRACE_EXIT(CCOMPARE_UPDATE, core_id);
    }
#endif // CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
}

/**
 * Perform the switch to new power mode.
 * Currently only changes the CPU frequency and adjusts clock dividers.
 * No light sleep yet.
 * @param new_mode mode to switch to
 */
static void IRAM_ATTR do_switch(pm_mode_t new_mode)
{
    const int core_id = xPortGetCoreID();

    do {
        portENTER_CRITICAL_ISR(&s_switch_lock);
        if (!s_is_switching) {
            break;
        }
#ifdef CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
        if (s_need_update_ccompare[core_id]) {
            update_ccompare();
            s_need_update_ccompare[core_id] = false;
        }
#endif
        portEXIT_CRITICAL_ISR(&s_switch_lock);
    } while (true);
    if ((new_mode == s_mode) && !s_config_changed) {
        portEXIT_CRITICAL_ISR(&s_switch_lock);
        return;
    }
    s_is_switching = true;
    bool config_changed = s_config_changed;
    s_config_changed = false;

    rtc_cpu_freq_config_t new_config = *get_cpu_freq_config_by_mode(new_mode);
    rtc_cpu_freq_config_t old_config;

    if (!config_changed) {
        old_config = *get_cpu_freq_config_by_mode(s_mode);
    } else {
        rtc_clk_cpu_freq_get_config(&old_config);
    }

    portENTER_CRITICAL_ISR(&s_cpu_freq_switch_lock[core_id]);
    portEXIT_CRITICAL_ISR(&s_switch_lock);

    if (new_config.freq_mhz != old_config.freq_mhz) {
        uint32_t old_ticks_per_us = old_config.freq_mhz;
        uint32_t new_ticks_per_us = new_config.freq_mhz;

        bool switch_down = new_ticks_per_us < old_ticks_per_us;

        ESP_PM_TRACE_ENTER(FREQ_SWITCH, core_id);
        if (switch_down) {
            on_freq_update(old_ticks_per_us, new_ticks_per_us);
        }
#if !CONFIG_APP_BUILD_TYPE_PURE_RAM_APP
        esp_clk_utils_mspi_speed_mode_sync_before_cpu_freq_switching(new_config.source_freq_mhz, new_config.freq_mhz);
#endif
        extern portMUX_TYPE s_time_update_lock;
        portENTER_CRITICAL_SAFE(&s_time_update_lock);
#if SOC_CLK_ROOT_CLK_SWITCH_PROTECT
        /* On ESP32-C5 ECO1 and later: before switching the main system clock
        * between 240 MHz and 160 MHz, clear BIT(31) of PCR_FPGA_DEBUG_REG.
        * After the switch is completed, set BIT(31) back to 1.
        * This operation fixes WiFi packet TX/RX abnormalities and missed interrupts.
        * See WIFI-7270 for details.*/
        rtc_clk_root_clk_switch_protect(&new_config, &old_config, true);
#endif
        rtc_clk_cpu_freq_set_config_fast(&new_config);
#if SOC_CLK_ROOT_CLK_SWITCH_PROTECT
        rtc_clk_root_clk_switch_protect(&new_config, &old_config, false);
#endif
        portEXIT_CRITICAL_SAFE(&s_time_update_lock);
#if !CONFIG_APP_BUILD_TYPE_PURE_RAM_APP
        esp_clk_utils_mspi_speed_mode_sync_after_cpu_freq_switching(new_config.source_freq_mhz, new_config.freq_mhz);
#endif
        if (!switch_down) {
            on_freq_update(old_ticks_per_us, new_ticks_per_us);
        }
        ESP_PM_TRACE_EXIT(FREQ_SWITCH, core_id);
    }

    portENTER_CRITICAL_ISR(&s_switch_lock);
    portEXIT_CRITICAL_ISR(&s_cpu_freq_switch_lock[core_id]);
    s_mode = new_mode;
    s_is_switching = false;
    portEXIT_CRITICAL_ISR(&s_switch_lock);
}

#ifdef CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
/**
 * @brief Calculate new CCOMPARE value based on s_ccount_{mul,div}
 *
 * Adjusts CCOMPARE value so that the interrupt happens at the same time as it
 * would happen without the frequency change.
 * Assumes that the new_frequency = old_frequency * s_ccount_mul / s_ccount_div.
 */
static __attribute__((optimize("-O2"))) void IRAM_ATTR update_ccompare(void)
{
    uint32_t ccompare_min_cycles_in_future = ((s_ccount_div + s_ccount_mul - 1) / s_ccount_mul) * CCOMPARE_PREPARE_CYCLES_IN_FREQ_UPDATE;
#if CONFIG_PM_UPDATE_CCOMPARE_HLI_WORKAROUND
    /* disable level 4 and below */
    uint32_t irq_status = XTOS_SET_INTLEVEL(XCHAL_DEBUGLEVEL - 2);
#endif
    uint32_t ccount = esp_cpu_get_cycle_count();
    uint32_t ccompare = XTHAL_GET_CCOMPARE(XT_TIMER_INDEX);

    if ((ccompare - ccompare_min_cycles_in_future) - ccount < UINT32_MAX / 2) {
        uint32_t diff = ccompare - ccount;
        uint32_t diff_scaled = (diff * s_ccount_mul + s_ccount_div - 1) / s_ccount_div;
        if (diff_scaled < _xt_tick_divisor) {
            uint32_t new_ccompare = ccount + diff_scaled;
            XTHAL_SET_CCOMPARE(XT_TIMER_INDEX, new_ccompare);
        }
    }
#if CONFIG_PM_UPDATE_CCOMPARE_HLI_WORKAROUND
    XTOS_RESTORE_INTLEVEL(irq_status);
#endif
}
#endif // CONFIG_FREERTOS_SYSTICK_USES_CCOUNT

static void IRAM_ATTR leave_idle(void)
{
    int core_id = xPortGetCoreID();
    if (s_core_idle[core_id]) {
        // TODO: possible optimization: raise frequency here first
        esp_pm_lock_acquire(s_rtos_lock_handle[core_id]);
        s_core_idle[core_id] = false;
    }
}

/* Release this core's RTOS PM lock once it is idle. The caller masks interrupts, so that an
 * interrupt cannot take the lock again through leave_idle() before the caller acts on it. */
FORCE_INLINE_ATTR void enter_idle(void)
{
    int core_id = xPortGetCoreID();
    if (!s_core_idle[core_id]
#ifdef CONFIG_FREERTOS_USE_TICKLESS_IDLE
    && !periph_should_skip_light_sleep()
#endif
    ) {
        esp_pm_lock_release(s_rtos_lock_handle[core_id]);
        s_core_idle[core_id] = true;
    }
}

#if CONFIG_FREERTOS_USE_TICKLESS_IDLE

esp_err_t esp_pm_register_skip_light_sleep_callback(skip_light_sleep_cb_t cb)
{
    _lock_acquire(&s_skip_light_sleep_lock);
    for (int i = 0; i < PERIPH_SKIP_LIGHT_SLEEP_NO; i++) {
        if (s_periph_skip_light_sleep_cb[i] == cb) {
            _lock_release(&s_skip_light_sleep_lock);
            return ESP_OK;
        } else if (s_periph_skip_light_sleep_cb[i] == NULL) {
            s_periph_skip_light_sleep_cb[i] = cb;
            _lock_release(&s_skip_light_sleep_lock);
            return ESP_OK;
        }
    }
    _lock_release(&s_skip_light_sleep_lock);
    return ESP_ERR_NO_MEM;
}

esp_err_t esp_pm_unregister_skip_light_sleep_callback(skip_light_sleep_cb_t cb)
{
    _lock_acquire(&s_skip_light_sleep_lock);
    for (int i = 0; i < PERIPH_SKIP_LIGHT_SLEEP_NO; i++) {
        if (s_periph_skip_light_sleep_cb[i] == cb) {
            s_periph_skip_light_sleep_cb[i] = NULL;
            _lock_release(&s_skip_light_sleep_lock);
            return ESP_OK;
        }
    }
    _lock_release(&s_skip_light_sleep_lock);
    return ESP_ERR_INVALID_STATE;
}

static inline bool IRAM_ATTR periph_should_skip_light_sleep(void)
{
    if (s_light_sleep_en) {
        for (int i = 0; i < PERIPH_SKIP_LIGHT_SLEEP_NO; i++) {
            if (s_periph_skip_light_sleep_cb[i]) {
                if (s_periph_skip_light_sleep_cb[i]() == true) {
                    return true;
                }
            }
        }
    }
    return false;
}

/* Light sleep is blocked by the PM mode, a mode switch, or a peripheral veto. Unlike
 * should_skip_light_sleep(), this neither consumes the other core's one-shot skip request
 * nor updates s_skipped_light_sleep. */
FORCE_INLINE_ATTR bool light_sleep_blocked(void)
{
    return (s_mode != PM_MODE_LIGHT_SLEEP) || s_is_switching || periph_should_skip_light_sleep();
}

static inline bool IRAM_ATTR should_skip_light_sleep(int core_id)
{
#if CONFIG_FREERTOS_NUMBER_OF_CORES == 2
    if (s_skip_light_sleep[core_id]) {
        s_skip_light_sleep[core_id] = false;
        s_skipped_light_sleep[core_id] = true;
        return true;
    }
#endif // CONFIG_FREERTOS_NUMBER_OF_CORES == 2

    s_skipped_light_sleep[core_id] = light_sleep_blocked();
    return s_skipped_light_sleep[core_id];
}

static inline void IRAM_ATTR other_core_should_skip_light_sleep(int core_id)
{
#if CONFIG_FREERTOS_NUMBER_OF_CORES == 2
    s_skip_light_sleep[!core_id] = true;
#endif
}

/* ---------------------------------------- Tickless WAITI Implementation ------------------------------------------
 * Use the LP/RTC timer to bound the maximum idle duration, then enter WAITI with interrupts
 * enabled. The OS tick systimer keeps running during WAITI; the LP timer alarm (or any other
 * interrupt) takes the CPU out of WFI.
 *
 * Multi-core: the LP/RTC timer has a single shared alarm comparator (timer_id=0), programmed
 * with the earliest deadline among the parked cores. The LP timer interrupt is only routed to
 * core 0, so its ISR calls portYIELD_CORE() on the other parked core. Whenever any core leaves
 * WAITI it yields any remaining parked sibling.
 *
 * Two-phase park: portSUPPRESS_TICKS_AND_SLEEP() (vApplicationSleep) runs under xKernelLock with
 * interrupts masked, so WFI cannot be issued there. Phase 1 arms the LP alarm, suppresses the OS
 * tick, and records the wake deadline in s_waiti_plan[]; phase 2 runs in esp_vApplicationIdleHook()
 * on the next idle-loop iteration to enter WFI, disarm, restore the tick, and advance xTickCount
 * via xTaskCatchUpTicks() on core 0. Before entering WFI, phase 2 rechecks light-sleep eligibility
 * under s_switch_lock and drops the plan if light sleep has become available. A one-shot skip forced
 * by the other core does not prepare a plan: that core takes plain WFI and retries on the next tick.
 * esp_pm_impl_waiti() handles plain WFI for shorter idle windows.
 * --------------------------------------------------------------------------------------------------------------- */

#if CONFIG_PM_TICKLESS_IDLE_WAITI
/* Protected by s_switch_lock */
typedef struct {
    bool valid;
    int64_t deadline_us;    // absolute esp_timer time at which to wake.
} tickless_waiti_plan_t;
static tickless_waiti_plan_t s_waiti_plan[CONFIG_FREERTOS_NUMBER_OF_CORES];

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
static volatile uint32_t s_waiti_armed_mask;    // cores that currently hold an armed LP/RTC deadline.
static volatile uint32_t s_waiti_parked_mask;   // cores currently blocked in the WAITI WFI.
static uint64_t s_waiti_target_rtc[CONFIG_FREERTOS_NUMBER_OF_CORES]; // per-core wakeup deadline in RTC slow-clock ticks.
static uint64_t s_waiti_programmed_target;      // deadline currently programmed into the shared comparator.
#endif

static void IRAM_ATTR tickless_waiti_isr(void *arg)
{
    (void)arg;
#if SOC_LP_PERIPH_SHARE_INTERRUPT
    SET_PERI_REG_MASK(RTC_CNTL_INT_CLR_REG, RTC_CNTL_MAIN_TIMER_INT_CLR_M);
#else
    rtc_timer_ll_clear_alarm_intr_status(&LP_TIMER, 0);
#endif
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    /* The shared LP/RTC timer interrupt is only routed to core 0; wake the core1 if parked. */
    int core_id = esp_cpu_get_core_id();
    if (s_waiti_parked_mask & BIT(1 - core_id)) {
        portYIELD_CORE(1 - core_id);
    }
#endif
}

/* Suppress this core's periodic OS-tick interrupt. Only the interrupt is masked; the periodic
 * comparator and the systimer counter keep free-running, so the exact number of ticks elapsed while
 * masked is preserved in the counter. */
FORCE_INLINE_ATTR void tickless_waiti_suppress_sys_tick_intr(int core_id)
{
    systimer_ll_enable_alarm_int(&SYSTIMER, SYSTIMER_ALARM_OS_TICK_CORE0 + core_id, false);
}

FORCE_INLINE_ATTR void tickless_waiti_restore_sys_tick_intr(int core_id)
{
    systimer_ll_enable_alarm_int(&SYSTIMER, SYSTIMER_ALARM_OS_TICK_CORE0 + core_id, true);
}

FORCE_INLINE_ATTR void tickless_waiti_arm_alarm(int core_id, int64_t sleep_time_us)
{
    uint32_t cal_val = esp_clk_slowclk_cal_get();
    uint64_t rtc_ticks = rtc_time_us_to_slowclk((uint64_t)sleep_time_us, cal_val);
    uint64_t now_rtc = rtc_timer_hal_get_cycle_count(0);
    /* rtc_time_us_to_slowclk() truncates; a zero delta makes target == now_rtc and the
     * alarm will never fire. Clamp to one slow-clock tick. */
    uint64_t target = now_rtc + MAX(rtc_ticks, 1);
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    /* The comparator is shared, so program it with the earliest deadline among all armed cores.
     * Only reprogram when this core lowers the deadline or the alarm was idle, to avoid
     * clobbering an earlier deadline that another core still depends on. */
    s_waiti_target_rtc[core_id] = target;
    bool was_empty = (s_waiti_armed_mask == 0);
    s_waiti_armed_mask |= BIT(core_id);
    uint64_t min_target = target;
    if ((s_waiti_armed_mask & BIT(1 - core_id)) && s_waiti_target_rtc[1 - core_id] < target) {
        min_target = s_waiti_target_rtc[1 - core_id];
    }
    if (was_empty || (min_target < s_waiti_programmed_target)) {
        rtc_timer_hal_set_wakeup_time(0, min_target);
        s_waiti_programmed_target = min_target;
    }
#else
    (void)core_id;
    rtc_timer_hal_set_wakeup_time(0, target);
#endif
}

FORCE_INLINE_ATTR void tickless_waiti_disarm_alarm(int core_id)
{
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    s_waiti_armed_mask &= ~BIT(core_id);
    if (s_waiti_armed_mask != 0) {
        /* The leaving core may have owned the programmed min; reprogram to the earliest
         * deadline still armed so the sibling is not woken early or spuriously. */
        uint64_t min_target = s_waiti_target_rtc[1 - core_id];
        if (min_target != s_waiti_programmed_target) {
            rtc_timer_hal_set_wakeup_time(0, min_target);
            s_waiti_programmed_target = min_target;
        }
        return;
    }
#else
    (void)core_id;
#endif

#if SOC_LP_PERIPH_SHARE_INTERRUPT
    CLEAR_PERI_REG_MASK(RTC_CNTL_SLP_TIMER1_REG, RTC_CNTL_MAIN_TIMER_ALARM_EN_M);
    SET_PERI_REG_MASK(RTC_CNTL_INT_CLR_REG, RTC_CNTL_MAIN_TIMER_INT_CLR_M);
#else
    rtc_timer_ll_set_target_enable(&LP_TIMER, 0, false);
    rtc_timer_ll_clear_alarm_intr_status(&LP_TIMER, 0);
#endif
}

static bool tickless_waiti_enter(void)
{
    int core_id = xPortGetCoreID();
    if (!s_skipped_light_sleep[core_id] || !s_waiti_plan[core_id].valid) {
        return false;
    }

    /* An interrupt after esp_pm_impl_idle_hook() takes the RTOS lock again through leave_idle().
     * Drop it here and keep interrupts masked through the recheck, so that such an interrupt does
     * not make the recheck see light sleep as blocked. Interrupts are enabled again before WFI,
     * so one arriving after the recheck can still take the lock before this core parks. */
    portDISABLE_INTERRUPTS();
    enter_idle();

    portENTER_CRITICAL(&s_switch_lock);
    s_waiti_plan[core_id].valid = false;

    /* The plan was prepared in the previous idle-loop pass. PM locks and peripheral
     * state can change before this phase enters WAITI, so recheck under the switch lock.
     *
     * The recheck must not consume a skip request from the other core: one made after the
     * plan stays pending for the next vApplicationSleep(), which takes plain WFI for it.
     * Consuming it here would keep this core in WAITI for the whole plan instead. */
    bool light_sleep_allowed = !light_sleep_blocked();
    int64_t remaining_us = s_waiti_plan[core_id].deadline_us - esp_timer_get_time();
    const int64_t min_idle_us = configEXPECTED_IDLE_TIME_BEFORE_SLEEP * portTICK_PERIOD_MS * 1000LL;
    if (light_sleep_allowed || (remaining_us < min_idle_us)
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
        /* core 0 owns the global tick; it must not suppress it while core 1 is still active. */
        || (core_id == 0 && !(s_waiti_parked_mask & BIT(1)))
#endif
        ) {
        if (light_sleep_allowed) {
            /* Light sleep is available now. Skip the plain WFI in esp_pm_impl_waiti()
             * so this idle pass can continue to vApplicationSleep(). */
            s_skipped_light_sleep[core_id] = false;
        }
        /* Abort without Claim/CatchUp: systimer counter kept running while the alarm int was
         * masked, so the next SysTickIsrHandler will recover missed ticks via its diff path. */
        tickless_waiti_disarm_alarm(core_id);
        tickless_waiti_restore_sys_tick_intr(core_id);
        portEXIT_CRITICAL(&s_switch_lock);
        portENABLE_INTERRUPTS();
        return false;
    }

    bool stop_global_tick = (core_id == 0);
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    s_waiti_parked_mask |= BIT(core_id);
#if CONFIG_ESP_INT_WDT && CONFIG_ESP_INT_WDT_CHECK_CPU1
    if (core_id == 1) {
        /* The interrupt watchdog feed runs from core 0's tick hook and, with CPU1 liveness checking,
         * requires core 1 to keep ticking. Pause that check while core 1 is intentionally idle. */
        esp_int_wdt_pause_cpu1_checking(true);
    }
#endif
#endif
    portEXIT_CRITICAL(&s_switch_lock);
    portENABLE_INTERRUPTS();

    if (stop_global_tick) {
        /* Tick hook no longer runs while the global tick is suppressed, so the watchdogs it feeds
         * would time out. Pause them across the WAITI window. */
#if CONFIG_ESP_TASK_WDT_EN
        esp_task_wdt_stop();
#endif
#if CONFIG_ESP_INT_WDT
        esp_int_wdt_pause();
#endif
    }

    /* Lock-free context with interrupts enabled: the LP/RTC alarm (or any other interrupt) takes
     * the CPU out of WFI, and an ISR may portYIELD_CORE() this core. */
    esp_cpu_wait_for_intr();

    if (stop_global_tick) {
#if CONFIG_ESP_INT_WDT
        esp_int_wdt_resume();
#endif
#if CONFIG_ESP_TASK_WDT_EN
        esp_task_wdt_restart();
#endif
    }

    portENTER_CRITICAL(&s_switch_lock);
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    s_waiti_parked_mask &= ~BIT(core_id);
#if CONFIG_ESP_INT_WDT && CONFIG_ESP_INT_WDT_CHECK_CPU1
    if (core_id == 1) {
        esp_int_wdt_pause_cpu1_checking(false);
    }
#endif
    // We may have been woken by an unrelated interrupt rather than the LP timer; make sure
    // the sibling leaves WAITI and restores the tick.
    if (s_waiti_parked_mask & BIT(1 - core_id)) {
        portYIELD_CORE(1 - core_id);
    }
#endif
    tickless_waiti_disarm_alarm(core_id);
    uint32_t elapsed_ticks = xPortSysTickClaimElapsedTicks(core_id);
    tickless_waiti_restore_sys_tick_intr(core_id);
    portEXIT_CRITICAL(&s_switch_lock);

    if (core_id == 0 && elapsed_ticks > 0) {
        (void) xTaskCatchUpTicks((TickType_t) elapsed_ticks);
    }

    /* Wake path re-acquires the RTOS lock via leave_idle(); drop it again so
     * vApplicationSleep() in this idle iteration can enter light sleep / prepare WAITI. */
    esp_pm_impl_idle_hook();
    return true;
}

bool esp_pm_impl_tickless_waiti(void)
{
    /* Release RTOS PM lock before any WFI so DFS can drop to min_freq. */
    esp_pm_impl_idle_hook();
    return tickless_waiti_enter();
}

static void tickless_waiti_init(void)
{
#if SOC_LP_PERIPH_SHARE_INTERRUPT
    rtc_isr_register(tickless_waiti_isr, NULL, RTC_CNTL_MAIN_TIMER_INT_ENA_M, 0);
    SET_PERI_REG_MASK(RTC_CNTL_INT_ENA_REG, RTC_CNTL_MAIN_TIMER_INT_ENA_M);
#else
#if CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
    ESP_ERROR_CHECK(esp_intr_alloc(TICKLESS_WAITI_LP_TIMER_INTR_SOURCE, ESP_INTR_FLAG_IRAM, tickless_waiti_isr, NULL, NULL));
#else
    ESP_ERROR_CHECK(esp_intr_alloc_intrstatus(TICKLESS_WAITI_LP_TIMER_INTR_SOURCE,
                                              ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_SHARED,
                                              TICKLESS_WAITI_LP_TIMER_INTR_STATUS,
                                              TICKLESS_WAITI_LP_TIMER_INTR_MASK,
                                              tickless_waiti_isr, NULL, NULL));
#endif
    rtc_timer_ll_alarm_intr_enable(&LP_TIMER, 0, true);
#endif
}
#endif /* CONFIG_PM_TICKLESS_IDLE_WAITI */

// Compute how long the CPU may stay idle: the smaller of the FreeRTOS expected idle window
// and the time until the next esp_timer alarm.
FORCE_INLINE_ATTR int64_t pm_get_min_idle_us(TickType_t xExpectedIdleTime)
{
    int64_t now = esp_timer_get_time();
    int64_t next_esp_timer_alarm = esp_timer_get_next_alarm_for_wake_up();
    int64_t time_until_next_alarm = next_esp_timer_alarm - now;
    int64_t wakeup_delay_us = portTICK_PERIOD_MS * 1000LL * xExpectedIdleTime;
    return MIN(wakeup_delay_us, time_until_next_alarm);
}

// Adjust RTOS tick count based on the amount of time spent in sleep.
FORCE_INLINE_ATTR void pm_step_tick(int64_t slept_us, TickType_t xExpectedIdleTime)
{
    uint32_t slept_ticks = slept_us / (portTICK_PERIOD_MS * 1000LL);
    if (slept_ticks) {
#if CONFIG_PM_LIGHTSLEEP_TICK_OVERFLOW_PROTECTION
        /* Limit slept_ticks when oversleep is within tolerance to prevent assertion failure */
        if ((slept_ticks > xExpectedIdleTime) &&
            (slept_ticks <= (xExpectedIdleTime + CONFIG_PM_LIGHTSLEEP_TICK_OVERFLOW_TOLERANCE))) {
            slept_ticks = xExpectedIdleTime;
        }
#endif // CONFIG_PM_LIGHTSLEEP_TICK_OVERFLOW_PROTECTION
        if (slept_ticks > xExpectedIdleTime) {
            ESP_EARLY_LOGE(TAG, "Light sleep overslept: expect %"PRIu32" idle ticks but slept %"PRIu32" ticks.",
                     (uint32_t)xExpectedIdleTime, slept_ticks);
        }
        /* Adjust RTOS tick count based on the amount of time spent in sleep */
        vTaskStepTick(slept_ticks);

#ifdef CONFIG_FREERTOS_SYSTICK_USES_CCOUNT
        /* Trigger tick interrupt, since sleep time was longer
        * than portTICK_PERIOD_MS. Note that setting INTSET does not
        * work for timer interrupt, and changing CCOMPARE would clear
        * the interrupt flag.
        */
        esp_cpu_set_cycle_count(XTHAL_GET_CCOMPARE(XT_TIMER_INDEX) - 16);
        while (!(XTHAL_GET_INTERRUPT() & BIT(XT_TIMER_INTNUM))) {
            ;
        }
#else
        portYIELD_WITHIN_API();
#endif
    }
}

void vApplicationSleep( TickType_t xExpectedIdleTime )
{
    portENTER_CRITICAL(&s_switch_lock);
    int core_id = xPortGetCoreID();
#if CONFIG_PM_TICKLESS_IDLE_WAITI
    bool forced_skip = false;
#if CONFIG_FREERTOS_NUMBER_OF_CORES == 2
    forced_skip = s_skip_light_sleep[core_id];
#endif
#endif
    if (!should_skip_light_sleep(core_id)) {
        /* Calculate how much we can sleep */
        int64_t sleep_time_us = pm_get_min_idle_us(xExpectedIdleTime);
        int64_t slept_us = 0;
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
        uint32_t cycle = esp_cpu_get_cycle_count();
        esp_pm_execute_enter_sleep_callbacks(sleep_time_us);
        sleep_time_us -= (esp_cpu_get_cycle_count() - cycle) / (esp_clk_cpu_freq() / 1000000ULL);
#endif
        if (sleep_time_us >= configEXPECTED_IDLE_TIME_BEFORE_SLEEP * portTICK_PERIOD_MS * 1000LL) {
            esp_sleep_enable_timer_wakeup(sleep_time_us - TICKLESS_IDLE_EARLY_WAKEUP_US);
            /* Enter sleep */
            ESP_PM_TRACE_ENTER(SLEEP, core_id);
            int64_t sleep_start = esp_timer_get_time();
            esp_err_t err = esp_light_sleep_start();
            slept_us = esp_timer_get_time() - sleep_start;
            ESP_PM_TRACE_EXIT(SLEEP, core_id);
            // If the sleep request was rejected, the SYSTIMER_COUNTER_OS_TICK remains accurate.
            // In this case, there is no need to call vTaskStepTick, because the OS tick count will
            // automatically catch up in the next systick interrupt handler.
            if (err == ESP_OK) {
                pm_step_tick(slept_us, xExpectedIdleTime);
            }
            other_core_should_skip_light_sleep(core_id);
#ifdef WITH_PROFILING
            if (err == ESP_OK) {
                s_light_sleep_counts++;
            } else {
                s_light_sleep_reject_counts++;
            }
#endif
        }
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
        esp_pm_execute_exit_sleep_callbacks(slept_us);
#endif
    }
#if CONFIG_PM_TICKLESS_IDLE_WAITI
    else {
        /* Light sleep was skipped. This covers both the case where light sleep is globally
         * disabled (DFS-only configuration, s_light_sleep_en == false) and the case where it is
         * enabled but currently forbidden (a power management lock keeps s_mode away from
         * PM_MODE_LIGHT_SLEEP, a mode switch is in progress, or a peripheral vetoed sleep). In all
         * of these we can still suppress the OS tick and enter WAITI to save power.
         *
         * WFI must run with interrupts enabled, which is not the case here (xKernelLock is held).
         * esp_pm_impl_tickless_waiti() enters WFI on the next idle-loop iteration.
         * On failure to tickless-park, esp_pm_impl_waiti() handles plain WFI. */
        int64_t sleep_time_us = pm_get_min_idle_us(xExpectedIdleTime);

        if ((sleep_time_us >= configEXPECTED_IDLE_TIME_BEFORE_SLEEP * portTICK_PERIOD_MS * 1000LL)
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
            /* core 0 owns the global tick; it must not suppress it while core 1 is still active. */
            && (core_id != 0 || (s_waiti_parked_mask & BIT(1)))
#endif
            /* A skip forced by the other core skips one light-sleep attempt, so that the other
             * core's interrupts can run. Take plain WFI and retry on the next tick rather than
             * parking in WAITI for the whole idle period. */
            && !forced_skip
        ) {
            s_waiti_plan[core_id].deadline_us = esp_timer_get_time() + sleep_time_us;
            s_waiti_plan[core_id].valid = true;
            /* Wake slightly early so that slow-clock inaccuracy biases towards an early
             * (rather than late) wakeup; xTaskCatchUpTicks() on core 0 recover the exact
             * tick count after WFI. */
            tickless_waiti_arm_alarm(core_id, sleep_time_us - TICKLESS_IDLE_EARLY_WAKEUP_US);
            tickless_waiti_suppress_sys_tick_intr(core_id);
        }
    }
#endif /* CONFIG_PM_TICKLESS_IDLE_WAITI */
    portEXIT_CRITICAL(&s_switch_lock);
}
#endif //CONFIG_FREERTOS_USE_TICKLESS_IDLE

#ifdef WITH_PROFILING
void esp_pm_impl_dump_stats(FILE* out)
{
    pm_time_t time_in_mode[PM_MODE_COUNT];
    uint32_t freq_mhz_by_mode[PM_MODE_COUNT];

    portENTER_CRITICAL_ISR(&s_switch_lock);
    memcpy(time_in_mode, s_time_in_mode, sizeof(time_in_mode));
    pm_time_t last_mode_change_time = s_last_mode_change_time;
    pm_mode_t cur_mode = s_mode;
    pm_time_t now = pm_get_time();
    bool light_sleep_en = s_light_sleep_en;
    uint32_t light_sleep_counts = s_light_sleep_counts;
    uint32_t light_sleep_reject_counts = s_light_sleep_reject_counts;
    // Read all frequency configs while holding s_switch_lock
    for (int i = 0; i < PM_MODE_COUNT; ++i) {
        freq_mhz_by_mode[i] = get_cpu_freq_config_by_mode(i)->freq_mhz;
    }
    portEXIT_CRITICAL_ISR(&s_switch_lock);

    time_in_mode[cur_mode] += now - last_mode_change_time;

    fprintf(out, "\nMode stats:\n");
    fprintf(out, "%-8s  %-10s  %-10s  %-10s\n", "Mode", "CPU_freq", "Time(us)", "Time(%)");
    for (int i = 0; i < PM_MODE_COUNT; ++i) {
        if (i == PM_MODE_LIGHT_SLEEP && !light_sleep_en) {
            /* don't display light sleep mode if it's not enabled */
            continue;
        }
        fprintf(out, "%-8s  %-3"PRIu32"M%-7s %-10lld  %-2d%%\n",
                s_mode_names[i],
                freq_mhz_by_mode[i],
                "",                                     //Empty space to align columns
                time_in_mode[i],
                (int) (time_in_mode[i] * 100 / now));
    }
    if (light_sleep_en){
        fprintf(out, "\nSleep stats:\n");
        fprintf(out, "light_sleep_counts:%ld  light_sleep_reject_counts:%ld\n", light_sleep_counts, light_sleep_reject_counts);
    }
}
#endif // WITH_PROFILING

int esp_pm_impl_get_cpu_freq(pm_mode_t mode)
{
    int freq_mhz;
    if (mode >= PM_MODE_LIGHT_SLEEP && mode < PM_MODE_COUNT) {
        portENTER_CRITICAL(&s_switch_lock);
        freq_mhz = get_cpu_freq_config_by_mode(mode)->freq_mhz;
        portEXIT_CRITICAL(&s_switch_lock);
    } else {
        abort();
    }
    return freq_mhz;
}

void esp_pm_impl_init(void)
{
#if defined(CONFIG_ESP_CONSOLE_UART)
    //This clock source should be a source which won't be affected by DFS
    uart_sclk_t clk_source = UART_SCLK_DEFAULT;
#if SOC_UART_SUPPORT_REF_TICK
    clk_source = UART_SCLK_REF_TICK;
#elif SOC_UART_SUPPORT_XTAL_CLK
    clk_source = UART_SCLK_XTAL;
#else
    #error "No UART clock source is aware of DFS"
#endif // SOC_UART_SUPPORT_xxx
    while (!uart_ll_is_tx_idle(UART_LL_GET_HW(CONFIG_ESP_CONSOLE_UART_NUM))) {
        ;
    }

    ESP_ERROR_CHECK(esp_clk_tree_acquire_src((soc_module_clk_t)clk_source, NULL));
    /* When DFS is enabled, override system setting and use REFTICK as UART clock source */
    PERIPH_RCC_ATOMIC() {
        uart_ll_set_sclk(UART_LL_GET_HW(CONFIG_ESP_CONSOLE_UART_NUM), (soc_module_clk_t)clk_source);
    }
    uint32_t sclk_freq;

    // Return value unused if asserts are disabled
    esp_err_t __attribute__((unused)) err = esp_clk_tree_src_get_freq_hz((soc_module_clk_t)clk_source, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &sclk_freq);
    assert(err == ESP_OK);
    PERIPH_RCC_ATOMIC() {
        uart_ll_set_baudrate(UART_LL_GET_HW(CONFIG_ESP_CONSOLE_UART_NUM), CONFIG_ESP_CONSOLE_UART_BAUDRATE, sclk_freq);
    }
#endif // CONFIG_ESP_CONSOLE_UART

#ifdef CONFIG_PM_TRACE
    esp_pm_trace_init();
#endif

    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "rtos0",
            &s_rtos_lock_handle[0]));
    ESP_ERROR_CHECK(esp_pm_lock_acquire(s_rtos_lock_handle[0]));

#if CONFIG_FREERTOS_NUMBER_OF_CORES == 2
    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "rtos1",
            &s_rtos_lock_handle[1]));
    ESP_ERROR_CHECK(esp_pm_lock_acquire(s_rtos_lock_handle[1]));
#endif // CONFIG_FREERTOS_NUMBER_OF_CORES == 2

    /* Configure all modes to use the default CPU frequency.
     * This will be modified later by a call to esp_pm_configure.
     */
    rtc_cpu_freq_config_t default_config;
    if (!rtc_clk_cpu_freq_mhz_to_config(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, &default_config)) {
        assert(false && "unsupported frequency");
    }
    for (size_t i = 0; i < PM_MODE_COUNT; ++i) {
        s_cpu_freq_by_mode[i] = default_config;
    }

#if CONFIG_PM_TICKLESS_IDLE_WAITI
    tickless_waiti_init();
#endif

#ifdef CONFIG_PM_DFS_INIT_AUTO
    int xtal_freq_mhz = esp_clk_xtal_freq() / MHZ;
    esp_pm_config_t cfg = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = xtal_freq_mhz,
    };

    esp_pm_configure(&cfg);
#endif //CONFIG_PM_DFS_INIT_AUTO
}

#if CONFIG_PM_ENABLE
ESP_SYSTEM_INIT_FN(init_pm, SECONDARY, BIT(0), 201)
{
    esp_pm_impl_init();
    return ESP_OK;
}

/* Without CONFIG_PM_ENABLE, the weak defaults in esp_system/freertos_hooks.c
 * are used instead of these idle hooks. */
void esp_pm_impl_idle_hook(void)
{
    int core_id = xPortGetCoreID();
#if CONFIG_FREERTOS_SMP
    uint32_t state = portDISABLE_INTERRUPTS();
#else
    uint32_t state = portSET_INTERRUPT_MASK_FROM_ISR();
#endif
    enter_idle();
#if CONFIG_FREERTOS_SMP
    portRESTORE_INTERRUPTS(state);
#else
    portCLEAR_INTERRUPT_MASK_FROM_ISR(state);
#endif
    ESP_PM_TRACE_ENTER(IDLE, core_id);
}
#endif // CONFIG_PM_ENABLE

void IRAM_ATTR esp_pm_impl_isr_hook(void)
{
    int core_id = xPortGetCoreID();
    ESP_PM_TRACE_ENTER(ISR_HOOK, core_id);
    /* Prevent higher level interrupts (than the one this function was called from)
     * from happening in this section, since they will also call into esp_pm_impl_isr_hook.
     */
#if CONFIG_FREERTOS_SMP
    uint32_t state = portDISABLE_INTERRUPTS();
#else
    uint32_t state = portSET_INTERRUPT_MASK_FROM_ISR();
#endif
#if defined(CONFIG_FREERTOS_SYSTICK_USES_CCOUNT) && (CONFIG_FREERTOS_NUMBER_OF_CORES == 2)
    if (s_need_update_ccompare[core_id]) {
        update_ccompare();
        s_need_update_ccompare[core_id] = false;
    } else {
        leave_idle();
    }
#else
    leave_idle();
#endif // CONFIG_FREERTOS_SYSTICK_USES_CCOUNT && CONFIG_FREERTOS_NUMBER_OF_CORES == 2
#if CONFIG_FREERTOS_SMP
    portRESTORE_INTERRUPTS(state);
#else
    portCLEAR_INTERRUPT_MASK_FROM_ISR(state);
#endif
    ESP_PM_TRACE_EXIT(ISR_HOOK, core_id);
}

#if CONFIG_PM_ENABLE
void esp_pm_impl_waiti(void)
{
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
    int core_id = xPortGetCoreID();
    if (s_skipped_light_sleep[core_id]) {
        esp_cpu_wait_for_intr();
        /* Interrupt took the CPU out of waiti and s_rtos_lock_handle[core_id]
         * is now taken. However since we are back to idle task, we can release
         * the lock so that vApplicationSleep can attempt to enter light sleep.
         */
        esp_pm_impl_idle_hook();
    }
    s_skipped_light_sleep[core_id] = true;
#else
    esp_cpu_wait_for_intr();
#endif // CONFIG_FREERTOS_USE_TICKLESS_IDLE
}
#endif // CONFIG_PM_ENABLE

#if CONFIG_PM_WORKAROUND_FREQ_LIMIT_ENABLED && CONFIG_PM_ENABLE
void esp_pm_impl_cpu_max_freq_force_init(uint32_t limit_freq_mhz)
{
    // Pre-calculate frequency config (done outside critical section)
    rtc_cpu_freq_config_t force_config;
    bool res = rtc_clk_cpu_freq_mhz_to_config(limit_freq_mhz, &force_config);
    assert(res && "Failed to convert forced CPU_MAX frequency to config");

    // Store the pre-calculated config in critical section
    portENTER_CRITICAL(&s_switch_lock);
    s_cpu_max_freq_force_config = force_config;
    portEXIT_CRITICAL(&s_switch_lock);
}

void IRAM_ATTR esp_pm_impl_cpu_max_freq_force(void)
{
    portENTER_CRITICAL_SAFE(&s_switch_lock);
    // Activate pre-configured forced frequency (no calculation needed at runtime)
    s_cpu_max_freq_forced = true;
    s_config_changed = true;
    portEXIT_CRITICAL_SAFE(&s_switch_lock);
#if CONFIG_SOC_LIGHT_SLEEP_SUPPORTED
    /* Keep the frequency used by the modem-state wake path in sync with the
     * limit that is now in effect. */
    sleep_modem_set_max_freq_mhz(s_cpu_max_freq_force_config.freq_mhz);
#endif
    do_switch(PM_MODE_CPU_MAX);
    const unsigned wait_clock_stable_us = 10;
    esp_rom_delay_us(wait_clock_stable_us);
}

void IRAM_ATTR esp_pm_impl_cpu_max_freq_unforce(void)
{
    portENTER_CRITICAL_SAFE(&s_switch_lock);
    s_cpu_max_freq_forced = false;
    s_config_changed = true;
    portEXIT_CRITICAL_SAFE(&s_switch_lock);
#if CONFIG_SOC_LIGHT_SLEEP_SUPPORTED
    /* The configured PM_MODE_CPU_MAX frequency is allowed again. */
    sleep_modem_set_max_freq_mhz(s_cpu_freq_by_mode[PM_MODE_CPU_MAX].freq_mhz);
#endif
    do_switch(PM_MODE_CPU_MAX);
    const unsigned wait_clock_stable_us = 10;
    esp_rom_delay_us(wait_clock_stable_us);
}

#endif // CONFIG_PM_WORKAROUND_FREQ_LIMIT_ENABLED && CONFIG_PM_ENABLE
