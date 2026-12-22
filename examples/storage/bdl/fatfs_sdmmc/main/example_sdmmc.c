/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdlib.h>

#include "esp_check.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#endif

#include "example_sdmmc.h"

static const char *TAG = "example_sd";

#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
static sd_pwr_ctrl_handle_t s_pwr_ctrl_handle;

static esp_err_t init_power_control(sdmmc_host_t *host)
{
    sd_pwr_ctrl_ldo_config_t ldo_config = {
        .ldo_chan_id = CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_IO_ID,
    };
    ESP_RETURN_ON_ERROR(sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &s_pwr_ctrl_handle), TAG,
                        "failed to create on-chip LDO power control driver");
    host->pwr_ctrl_handle = s_pwr_ctrl_handle;
    return ESP_OK;
}

static void deinit_power_control(void)
{
    if (s_pwr_ctrl_handle != NULL) {
        (void)sd_pwr_ctrl_del_on_chip_ldo(s_pwr_ctrl_handle);
        s_pwr_ctrl_handle = NULL;
    }
}
#else
static inline esp_err_t init_power_control(sdmmc_host_t *host)
{
    (void)host;
    return ESP_OK;
}

static inline void deinit_power_control(void) {}
#endif // CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO

esp_err_t example_sdmmc_init(sdmmc_card_t **out_card)
{
    esp_err_t ret = ESP_OK;
    sdmmc_card_t *card = NULL;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();

#if CONFIG_EXAMPLE_SDMMC_BUS_WIDTH_1
    slot_config.width = 1;
#else
    slot_config.width = 4;
#endif

#if CONFIG_EXAMPLE_SDMMC_INTERNAL_PULLUP
    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
#endif

#if SOC_SDMMC_USE_GPIO_MATRIX
    slot_config.clk = CONFIG_EXAMPLE_SDMMC_PIN_CLK;
    slot_config.cmd = CONFIG_EXAMPLE_SDMMC_PIN_CMD;
    slot_config.d0 = CONFIG_EXAMPLE_SDMMC_PIN_D0;
#if !CONFIG_EXAMPLE_SDMMC_BUS_WIDTH_1
    slot_config.d1 = CONFIG_EXAMPLE_SDMMC_PIN_D1;
    slot_config.d2 = CONFIG_EXAMPLE_SDMMC_PIN_D2;
    slot_config.d3 = CONFIG_EXAMPLE_SDMMC_PIN_D3;
#endif
#endif

    ESP_LOGI(TAG, "Initializing SD card via SDMMC (slot %d)", host.slot);
    ESP_RETURN_ON_ERROR(init_power_control(&host), TAG, "power control init failed");
    ESP_GOTO_ON_ERROR(sdmmc_host_init(), fail, TAG, "SDMMC host init failed");
    ESP_GOTO_ON_ERROR(sdmmc_host_init_slot(host.slot, &slot_config), fail_host, TAG, "SDMMC slot init failed");

    card = calloc(1, sizeof(sdmmc_card_t));
    ESP_GOTO_ON_FALSE(card != NULL, ESP_ERR_NO_MEM, fail_host, TAG, "no mem for card");
    ESP_GOTO_ON_ERROR(sdmmc_card_init(&host, card), fail_card, TAG, "SD/eMMC card init failed");
    sdmmc_card_print_info(stdout, card);

    *out_card = card;
    return ESP_OK;

fail_card:
    free(card);
fail_host:
    sdmmc_host_deinit();
fail:
    deinit_power_control();
    return ret;
}

void example_sdmmc_deinit(sdmmc_card_t *card)
{
    if (card == NULL) {
        return;
    }
    sdmmc_host_deinit();
    deinit_power_control();
    free(card);
}
