/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "esp_netif.h"
#include "esp_openthread_types.h"
#include "openthread/dataset.h"
#include "openthread/error.h"
#include "openthread/instance.h"
#include "lwip/ip_addr.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief   Initializes the full OpenThread stack.
 *
 * @note The OpenThread instance will also be initialized in this function.
 *
 * @param[in]  init_config      The initialization configuration.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_NO_MEM if allocation has failed
 *      - ESP_ERR_INVALID_ARG if radio or host connection mode not supported
 *      - ESP_ERR_INVALID_STATE if already initialized
 *
 */
esp_err_t esp_openthread_init(const esp_openthread_platform_config_t *init_config);

/**
 * @brief   Starts the Thread protocol operation and attaches to a Thread network.
 *
 * When @p datasetTlvs is not NULL, that dataset is set as the active dataset.
 * When @p datasetTlvs is NULL, a dataset stored in settings is not restored. The active
 * dataset follows the "Auto-start dataset configuration" menuconfig choice and replaces
 * the saved Active Dataset: individual fields (network name, channel, PAN ID, and keys),
 * one hexadecimal TLV string, or a newly generated random dataset (FTD only).
 * In random mode each NULL call creates a new dataset. To keep that network across reboot,
 * read it with @c otDatasetGetActiveTlvs() and pass it here.
 *
 * @param[in]  datasetTlvs    The operational dataset (TLV encoded), or NULL to use the
 *                            configured dataset mode above.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_FAIL on other failures
 *
 */
esp_err_t esp_openthread_auto_start(otOperationalDatasetTlvs *datasetTlvs);

/**
 * @brief   Launches the OpenThread main loop.
 *
 * @note This function will not return unless error happens when running the OpenThread stack.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_NO_MEM if allocation has failed
 *      - ESP_FAIL on other failures
 *
 */
esp_err_t esp_openthread_launch_mainloop(void);

/**
 * @brief This function performs OpenThread stack and platform driver deinitialization.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_STATE if not initialized
 *
 */
esp_err_t esp_openthread_deinit(void);

/**
 * @brief This function acquires the underlying OpenThread instance.
 *
 * @note This function can be called on other tasks without lock.
 *
 * @return The OpenThread instance pointer
 *
 */
otInstance *esp_openthread_get_instance(void);

/**
 * @brief Signals the OpenThread main loop to exit.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_FAIL on failures
 *
 */
esp_err_t esp_openthread_mainloop_exit(void);

/**
 * @brief   Starts the full OpenThread stack and create a handle task.
 *
 * @note The OpenThread instance will also be initialized in this function.
 *
 * @param[in]  config      The OpenThread platform configuration.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_STATE if already initialized
 *
 */
esp_err_t esp_openthread_start(const esp_openthread_config_t *config);

/**
 * @brief This function performs OpenThread stack and platform driver deinitialization and delete the handle task.
 *
 * @note Thread must already be inactive (`otThreadSetEnabled(false)` and
 *       `otIp6SetEnabled(false)`). If border routing was initialized, call
 *       `esp_openthread_border_router_deinit()` first.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_STATE if Thread is already active
 *
 */
esp_err_t esp_openthread_stop(void);

#if CONFIG_OPENTHREAD_RADIO_TREL
/**
 * @brief Set the infrastructure netif used by TREL.
 *
 * @note This function must be called before utilizing TREL functions.
 *       Border routers will use backbone netif as TREL netif by default and do not need to call this function explicitly.
 *
 * @param[in]   netif   ESP network interface used by TREL.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_ARG if @ref netif is NULL or OpenThread netif.
 */
esp_err_t esp_openthread_set_trel_netif(esp_netif_t *netif);
#endif

#ifdef __cplusplus
} // end of extern "C"
#endif
