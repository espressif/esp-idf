/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include "esp_openthread.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_openthread_border_router.h"
#include "esp_openthread_common_macro.h"
#include "esp_openthread_cli.h"
#include "esp_openthread_dns64.h"
#include "esp_openthread_instance.h"
#include "esp_openthread_lock.h"
#include "esp_openthread_netif_glue.h"
#include "esp_openthread_platform.h"
#include "esp_openthread_sleep.h"
#include "esp_openthread_state.h"
#include "esp_openthread_debug.h"
#include "esp_openthread_task_queue.h"
#include "esp_openthread_types.h"
#include "freertos/FreeRTOS.h"
#include "lwip/dns.h"
#include "openthread/instance.h"
#include "openthread/logging.h"
#include "openthread/netdata.h"
#include "openthread/thread.h"

#if CONFIG_OPENTHREAD_FTD
#include "openthread/dataset_ftd.h"
#endif

static bool s_ot_mainloop_running = false;
static SemaphoreHandle_t s_ot_syn_semaphore = NULL;
static TaskHandle_t s_ot_task_handle = NULL;

#if CONFIG_OPENTHREAD_AUTO_START_DATASET_FIELDS || CONFIG_OPENTHREAD_AUTO_START_DATASET_TLVS
static int hex_digit_to_int(char hex)
{
    if ('A' <= hex && hex <= 'F') {
        return 10 + hex - 'A';
    }
    if ('a' <= hex && hex <= 'f') {
        return 10 + hex - 'a';
    }
    if ('0' <= hex && hex <= '9') {
        return hex - '0';
    }
    return -1;
}

static size_t hex_string_to_binary(const char *hex_string, uint8_t *buf, size_t buf_size)
{
    int num_char = strlen(hex_string);

    if (num_char != buf_size * 2) {
        return 0;
    }
    for (size_t i = 0; i < num_char; i += 2) {
        int digit0 = hex_digit_to_int(hex_string[i]);
        int digit1 = hex_digit_to_int(hex_string[i + 1]);

        if (digit0 < 0 || digit1 < 0) {
            return 0;
        }
        buf[i / 2] = (digit0 << 4) + digit1;
    }

    return buf_size;
}
#endif

#if CONFIG_OPENTHREAD_AUTO_START_DATASET_TLVS
static esp_err_t dataset_tlvs_from_hex(const char *hex_string, otOperationalDatasetTlvs *dataset_tlvs)
{
    size_t num_char = strlen(hex_string);
    size_t tlv_length = num_char / 2;

    if (num_char == 0 || (num_char % 2) != 0 || tlv_length > OT_OPERATIONAL_DATASET_MAX_LENGTH ||
        hex_string_to_binary(hex_string, dataset_tlvs->mTlvs, tlv_length) != tlv_length) {
        return ESP_FAIL;
    }

    dataset_tlvs->mLength = (uint8_t)tlv_length;
    return ESP_OK;
}
#endif

esp_err_t esp_openthread_init(const esp_openthread_platform_config_t *config)
{
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE && CONFIG_OPENTHREAD_RADIO_NATIVE
    ESP_RETURN_ON_ERROR(esp_openthread_sleep_init(), OT_PLAT_LOG_TAG,
                        "Failed to initialize OpenThread PM lock");
#endif /* CONFIG_FREERTOS_USE_TICKLESS_IDLE && CONFIG_OPENTHREAD_RADIO_NATIVE */
    esp_err_t ret = ESP_OK;
    bool instances_initialized = false;
    ESP_GOTO_ON_ERROR(esp_openthread_platform_init(config), deinit_sleep, OT_PLAT_LOG_TAG,
                      "Failed to initialize OpenThread platform driver");
    esp_openthread_lock_acquire(portMAX_DELAY);
    instances_initialized = esp_openthread_instances_init();
    ESP_GOTO_ON_FALSE(instances_initialized, ESP_FAIL, exit, OT_PLAT_LOG_TAG,
                      "Failed to initialize OpenThread instance");
#if CONFIG_OPENTHREAD_DNS64_CLIENT
    ESP_GOTO_ON_ERROR(esp_openthread_dns64_client_init(), exit, OT_PLAT_LOG_TAG,
                      "Failed to initialize OpenThread DNS64 client");
#endif
#if !CONFIG_OPENTHREAD_RADIO
    ESP_GOTO_ON_ERROR(esp_openthread_state_event_init(esp_openthread_get_instance()), exit, OT_PLAT_LOG_TAG,
                      "Failed to initialize OpenThread state event");
#endif
exit:
    if (ret != ESP_OK && instances_initialized) {
        esp_openthread_instances_deinit(esp_openthread_get_instance());
    }
    esp_openthread_lock_release();
    if (ret == ESP_OK) {
        return ESP_OK;
    }
    esp_openthread_platform_deinit();
deinit_sleep:
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE && CONFIG_OPENTHREAD_RADIO_NATIVE
    esp_openthread_sleep_deinit();
#endif
    return ret;
}

esp_err_t esp_openthread_auto_start(otOperationalDatasetTlvs *datasetTlvs)
{
    otInstance *instance = esp_openthread_get_instance();

    if (datasetTlvs) {
        ESP_RETURN_ON_FALSE(otDatasetSetActiveTlvs(instance, datasetTlvs) == OT_ERROR_NONE, ESP_FAIL, OT_PLAT_LOG_TAG,
                            "Failed to set OpenThread active dataset");
    } else {
#if CONFIG_OPENTHREAD_AUTO_START_DATASET_TLVS
        otOperationalDatasetTlvs configured_dataset = {};

        ESP_RETURN_ON_ERROR(dataset_tlvs_from_hex(CONFIG_OPENTHREAD_ACTIVE_DATASET_TLV, &configured_dataset),
                            OT_PLAT_LOG_TAG, "Invalid OpenThread dataset TLV");
        ESP_RETURN_ON_FALSE(otDatasetSetActiveTlvs(instance, &configured_dataset) == OT_ERROR_NONE, ESP_FAIL,
                            OT_PLAT_LOG_TAG, "Failed to set OpenThread active dataset");
#elif CONFIG_OPENTHREAD_AUTO_START_DATASET_FIELDS
        otOperationalDataset dataset = {};
        size_t len = 0;

        // Active timestamp
        dataset.mActiveTimestamp.mSeconds = 1;
        dataset.mActiveTimestamp.mTicks = 0;
        dataset.mActiveTimestamp.mAuthoritative = false;
        dataset.mComponents.mIsActiveTimestampPresent = true;

        // Channel, Pan ID, Network Name
        dataset.mChannel = CONFIG_OPENTHREAD_NETWORK_CHANNEL;
        dataset.mComponents.mIsChannelPresent = true;
        dataset.mPanId = CONFIG_OPENTHREAD_NETWORK_PANID;
        dataset.mComponents.mIsPanIdPresent = true;
        len = strlen(CONFIG_OPENTHREAD_NETWORK_NAME);
        assert(len <= OT_NETWORK_NAME_MAX_SIZE);
        memcpy(dataset.mNetworkName.m8, CONFIG_OPENTHREAD_NETWORK_NAME, len + 1);
        dataset.mComponents.mIsNetworkNamePresent = true;

        // Extended Pan ID
        len = hex_string_to_binary(CONFIG_OPENTHREAD_NETWORK_EXTPANID, dataset.mExtendedPanId.m8,
                                   sizeof(dataset.mExtendedPanId.m8));
        ESP_RETURN_ON_FALSE(len == sizeof(dataset.mExtendedPanId.m8), ESP_FAIL, OT_PLAT_LOG_TAG,
                            "Cannot convert OpenThread extended pan id");
        dataset.mComponents.mIsExtendedPanIdPresent = true;

        // Mesh Local Prefix
        otIp6Prefix prefix;
        memset(&prefix, 0, sizeof(otIp6Prefix));
        if (otIp6PrefixFromString(CONFIG_OPENTHREAD_MESH_LOCAL_PREFIX, &prefix) == OT_ERROR_NONE) {
            memcpy(dataset.mMeshLocalPrefix.m8, prefix.mPrefix.mFields.m8, sizeof(dataset.mMeshLocalPrefix.m8));
            dataset.mComponents.mIsMeshLocalPrefixPresent = true;
        } else {
            ESP_LOGE(OT_PLAT_LOG_TAG, "Failed to parse mesh local prefix: %s", CONFIG_OPENTHREAD_MESH_LOCAL_PREFIX);
        }

        // Network Key
        len = hex_string_to_binary(CONFIG_OPENTHREAD_NETWORK_MASTERKEY, dataset.mNetworkKey.m8,
                                   sizeof(dataset.mNetworkKey.m8));
        ESP_RETURN_ON_FALSE(len == sizeof(dataset.mNetworkKey.m8), ESP_FAIL, OT_PLAT_LOG_TAG,
                            "Cannot convert OpenThread master key");
        dataset.mComponents.mIsNetworkKeyPresent = true;

        // PSKc
        len = hex_string_to_binary(CONFIG_OPENTHREAD_NETWORK_PSKC, dataset.mPskc.m8, sizeof(dataset.mPskc.m8));
        ESP_RETURN_ON_FALSE(len == sizeof(dataset.mPskc.m8), ESP_FAIL, OT_PLAT_LOG_TAG,
                            "Cannot convert OpenThread pre-shared commissioner key");
        dataset.mComponents.mIsPskcPresent = true;

        ESP_RETURN_ON_FALSE(otDatasetSetActive(instance, &dataset) == OT_ERROR_NONE, ESP_FAIL, OT_PLAT_LOG_TAG,
                            "Failed to set OpenThread active dataset");
#elif CONFIG_OPENTHREAD_AUTO_START_DATASET_RANDOM
        otOperationalDataset dataset;
        ESP_RETURN_ON_FALSE(otDatasetCreateNewNetwork(instance, &dataset) == OT_ERROR_NONE, ESP_FAIL, OT_PLAT_LOG_TAG,
                            "Failed to create random OpenThread dataset");
        ESP_RETURN_ON_FALSE(otDatasetSetActive(instance, &dataset) == OT_ERROR_NONE, ESP_FAIL, OT_PLAT_LOG_TAG,
                            "Failed to set OpenThread active dataset");
        ESP_LOGI(OT_PLAT_LOG_TAG, "Created new random Thread dataset");
#else
#error "Invalid OpenThread auto-start dataset mode"
#endif
    }

    ESP_RETURN_ON_FALSE(otIp6SetEnabled(instance, true) == OT_ERROR_NONE, ESP_FAIL, OT_PLAT_LOG_TAG,
                        "Failed to enable OpenThread IPv6 interface");

    ESP_RETURN_ON_FALSE(otThreadSetEnabled(instance, true) == OT_ERROR_NONE, ESP_FAIL, OT_PLAT_LOG_TAG,
                        "Failed to enable OpenThread");

    return ESP_OK;
}

static void mainloop_safe_exit(void *ctx)
{
    s_ot_mainloop_running = false;
}

esp_err_t esp_openthread_mainloop_exit(void)
{
    return esp_openthread_task_queue_post(mainloop_safe_exit, NULL, ESP_OPENTHREAD_TASK_QUEUE_TYPE_NORMAL);
}

esp_err_t esp_openthread_launch_mainloop(void)
{
    ESP_LOGI(OT_PLAT_LOG_TAG, "OpenThread enter mainloop");
    esp_openthread_mainloop_context_t mainloop;
    otInstance *instance = esp_openthread_get_instance();
    esp_err_t error = ESP_OK;
    s_ot_mainloop_running = true;

#if CONFIG_OPENTHREAD_TASK_BLOCK_MONITOR
    ESP_ERROR_CHECK(esp_openthread_task_block_monitor_create());
#endif

    while (s_ot_mainloop_running) {
        FD_ZERO(&mainloop.read_fds);
        FD_ZERO(&mainloop.write_fds);
        FD_ZERO(&mainloop.error_fds);

        mainloop.max_fd = -1;
        mainloop.timeout.tv_sec = 10;
        mainloop.timeout.tv_usec = 0;

        esp_openthread_lock_acquire(portMAX_DELAY);
        esp_openthread_platform_update(&mainloop);
        if (esp_openthread_tasklets_are_pending(instance)) {
            mainloop.timeout.tv_sec = 0;
            mainloop.timeout.tv_usec = 0;
        }
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE && CONFIG_OPENTHREAD_RADIO_NATIVE
        esp_openthread_sleep_process();
#endif /* CONFIG_FREERTOS_USE_TICKLESS_IDLE && CONFIG_OPENTHREAD_RADIO_NATIVE */
        esp_openthread_lock_release();

#if CONFIG_OPENTHREAD_TASK_BLOCK_MONITOR
        esp_openthread_task_block_monitor_set(false);
#endif
        int result = select(mainloop.max_fd + 1, &mainloop.read_fds, &mainloop.write_fds, &mainloop.error_fds, &mainloop.timeout);
#if CONFIG_OPENTHREAD_TASK_BLOCK_MONITOR
        esp_openthread_task_block_monitor_set(true);
#endif
        if (result >= 0) {
            esp_openthread_lock_acquire(portMAX_DELAY);
            error = esp_openthread_platform_process(instance, &mainloop);
            esp_openthread_tasklets_process(instance);
            esp_openthread_lock_release();
            if (error != ESP_OK) {
                ESP_LOGE(OT_PLAT_LOG_TAG, "esp_openthread_platform_process failed");
            }
        } else {
            ESP_LOGE(OT_PLAT_LOG_TAG, "OpenThread system polling failed (errno: %d)", errno);
        }
    }
#if CONFIG_OPENTHREAD_TASK_BLOCK_MONITOR
    ESP_ERROR_CHECK(esp_openthread_task_block_monitor_delete());
#endif
    return error;
}

esp_err_t esp_openthread_deinit(void)
{
    esp_openthread_lock_acquire(portMAX_DELAY);
    esp_openthread_instances_deinit(esp_openthread_get_instance());
    esp_openthread_lock_release();
    esp_err_t ret = esp_openthread_platform_deinit();
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE && CONFIG_OPENTHREAD_RADIO_NATIVE
    esp_err_t sleep_ret = esp_openthread_sleep_deinit();
    if (ret == ESP_OK) {
        ret = sleep_ret;
    }
#endif
    return ret;
}

static void ot_task_worker(void *aContext)
{
    const esp_openthread_config_t* config = *(esp_openthread_config_t **)aContext;
    // Initialize the OpenThread stack
    ESP_ERROR_CHECK(esp_openthread_init(&(config->platform_config)));

#if CONFIG_OPENTHREAD_PLATFORM_NETIF
    esp_netif_t *openthread_netif = esp_netif_new(&(config->netif_config));
    assert(openthread_netif != NULL);
    ESP_ERROR_CHECK(esp_netif_attach(openthread_netif, esp_openthread_netif_glue_init(&(config->platform_config))));
#endif

#if CONFIG_OPENTHREAD_LOG_LEVEL_DYNAMIC
    // The OpenThread log level directly matches ESP log level
    (void)otLoggingSetLevel(CONFIG_LOG_DEFAULT_LEVEL);
#endif // CONFIG_OPENTHREAD_LOG_LEVEL_DYNAMIC

#if CONFIG_OPENTHREAD_CLI
    esp_openthread_cli_init();
    esp_openthread_cli_console_command_register();
#endif // CONFIG_OPENTHREAD_CLI

#if CONFIG_OPENTHREAD_RADIO
    esp_openthread_ncp_app_init(esp_openthread_get_instance());
#endif
    xSemaphoreGive(s_ot_syn_semaphore);

    // Run the main loop
    esp_openthread_launch_mainloop();

#if CONFIG_OPENTHREAD_RADIO
    ESP_LOGE(OT_PLAT_LOG_TAG, "RCP deinitialization is not supported for now");
    assert(false);
#endif
#if CONFIG_OPENTHREAD_CLI
    esp_openthread_cli_console_command_unregister();
#endif // CONFIG_OPENTHREAD_CLI

#if CONFIG_OPENTHREAD_PLATFORM_NETIF
    // Clean up
    esp_openthread_netif_glue_deinit();
    esp_netif_destroy(openthread_netif);
#endif

    ESP_ERROR_CHECK(esp_openthread_deinit());

    xSemaphoreGive(s_ot_syn_semaphore);
    vTaskDelay(portMAX_DELAY);
}

esp_err_t esp_openthread_start(const esp_openthread_config_t *config)
{
    assert(config);
    ESP_RETURN_ON_FALSE(s_ot_syn_semaphore == NULL, ESP_ERR_INVALID_STATE, OT_PLAT_LOG_TAG, "OpenThread has been initialized");
    s_ot_syn_semaphore = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_ot_syn_semaphore != NULL, ESP_ERR_INVALID_STATE, OT_PLAT_LOG_TAG, "Failed to create s_ot_syn_semaphore");
    assert(xTaskCreate(ot_task_worker, CONFIG_OPENTHREAD_TASK_NAME, CONFIG_OPENTHREAD_TASK_SIZE, &config, CONFIG_OPENTHREAD_TASK_PRIORITY, &s_ot_task_handle) == pdPASS);
    xSemaphoreTake(s_ot_syn_semaphore, portMAX_DELAY);
    return ESP_OK;
}

esp_err_t esp_openthread_stop(void)
{
    ESP_RETURN_ON_FALSE(s_ot_syn_semaphore != NULL, ESP_ERR_INVALID_STATE, OT_PLAT_LOG_TAG, "OpenThread is not initialized");
#if (CONFIG_OPENTHREAD_FTD || CONFIG_OPENTHREAD_MTD)
    esp_openthread_lock_acquire(portMAX_DELAY);
    otInstance *instance = esp_openthread_get_instance();
    bool is_thread_not_active = (otThreadGetDeviceRole(instance) == OT_DEVICE_ROLE_DISABLED && otIp6IsEnabled(instance) == false);
    esp_openthread_lock_release();
    ESP_RETURN_ON_FALSE(is_thread_not_active, ESP_ERR_INVALID_STATE, OT_PLAT_LOG_TAG, "Thread interface is still active");
#endif
    esp_openthread_mainloop_exit();
    xSemaphoreTake(s_ot_syn_semaphore, portMAX_DELAY);
    vTaskDelete(s_ot_task_handle);
    vSemaphoreDelete(s_ot_syn_semaphore);
    s_ot_task_handle = NULL;
    s_ot_syn_semaphore = NULL;
    return ESP_OK;
}
