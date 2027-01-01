/*
 * SPDX-FileCopyrightText: 2017-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdbool.h>

#include "ble_hidd.h"
#include "esp_private/esp_hidd_private.h"
#include "esp_log.h"
#include "freertos/semphr.h"

#include <assert.h>
#include <string.h>
#include <errno.h>
#include "nimble/nimble_opt.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_hs_adv.h"
#include "host/ble_hs_hci.h"
#include "host/ble_att.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "services/bas/ble_svc_bas.h"
#include "services/hid/ble_svc_hid.h"
#include "services/dis/ble_svc_dis.h"
#include "services/sps/ble_svc_sps.h"

#if CONFIG_BT_NIMBLE_HID_SERVICE

static const char *TAG = "NIMBLE_HIDD";
#define BLE_SVC_BAS_UUID16                    0x180F

typedef struct esp_ble_hidd_dev_s esp_ble_hidd_dev_t;
// there can be only one BLE HID device
static esp_ble_hidd_dev_t *s_dev = NULL;
/* Created on first init and never deleted: a NimBLE host task callback may be
 * blocked on it while deinit runs, so deleting it would leave that task waiting
 * on a freed mutex. */
static SemaphoreHandle_t s_hidd_mutex = NULL;
static bool s_gap_listener_registered = false;
/* DIS points at strings in s_dev; its context exists while this is set */
static bool s_dis_set = false;
static void (*s_prev_reset_cb)(int reason) = NULL;
static void (*s_prev_sync_cb)(void) = NULL;
static struct ble_gap_event_listener nimble_gap_event_listener;
static void nimble_host_synced(void);
void nimble_host_reset(int reason);
static void nimble_report_write_cb(uint16_t attr_handle, uint8_t report_type, uint8_t report_id,
                                   const uint8_t *data, uint16_t len);
static void nimble_char_write_cb(uint16_t attr_handle, uint16_t char_uuid16, uint8_t value);

static inline void lock_hidd(void)
{
    if (s_hidd_mutex) {
        xSemaphoreTake(s_hidd_mutex, portMAX_DELAY);
    }
}

static inline void unlock_hidd(void)
{
    if (s_hidd_mutex) {
        xSemaphoreGive(s_hidd_mutex);
    }
}

/* Number of callbacks posting to the HID event loop; protected by s_hidd_mutex.
 * Deinit waits for it to reach zero before deleting the event loop. */
static int s_posts_in_flight = 0;

/* Called with s_hidd_mutex held; returns with it released. The event is posted
 * without the mutex, so a full event queue cannot block other users of it, such
 * as an event handler calling esp_hidd_dev_battery_set(). */
static void post_event_and_unlock(esp_event_loop_handle_t loop, esp_hidd_event_t id,
                                  const void *data, size_t size)
{
    s_posts_in_flight++;
    unlock_hidd();
    esp_event_post_to(loop, ESP_HIDD_EVENTS, id, (void *)data, size, portMAX_DELAY);
    lock_hidd();
    s_posts_in_flight--;
    unlock_hidd();
}
/** service index is used to identify the hid service instance
    of the registered characteristic.
    Assuming the first instance of the hid service is registered first.
    Increment service index as the hid services get registered */
static int service_index = -1;

typedef hidd_report_item_t hidd_le_report_item_t;

typedef struct {
    esp_hid_raw_report_map_t    reports_map;
    uint8_t                     reports_len;
    hidd_le_report_item_t      *reports;
    uint16_t                    hid_svc;
    uint16_t                    hid_control_handle;
    uint16_t                    hid_protocol_handle;
} hidd_dev_map_t;

struct esp_ble_hidd_dev_s {
    esp_hidd_dev_t             *dev;
    esp_event_loop_handle_t     event_loop_handle;
    esp_hid_device_config_t     config;
    uint16_t                    appearance;

    bool                        connected;
    uint16_t                    conn_id;
    uint16_t                    sub_conn_id; // connection the reports' CCCD state belongs to

    uint8_t                     control;    // 0x00 suspend, 0x01 suspend off
    uint8_t                     protocol;   // 0x00 boot, 0x01 report

    uint16_t                    bat_svc_handle;
    uint16_t                    info_svc_handle;
    struct ble_gatt_svc         hid_incl_svc;

    uint16_t                    bat_level_handle;
    uint8_t                     pnp[7]; /* something related to device info service */
    hidd_dev_map_t             *devices;
    uint8_t                     devices_len;
};

// HID Information characteristic value
static const uint8_t hidInfo[4] = {
    0x11, 0x01,     // bcdHID (USB HID version)
    0x00,           // bCountryCode
    ESP_HID_FLAGS_REMOTE_WAKE | ESP_HID_FLAGS_NORMALLY_CONNECTABLE   // Flags
};

static int create_hid_db(int device_index)
{
    int rc = 0;
    struct ble_svc_hid_params hparams = {0};
    int report_mode_rpts = 0;

    /* fill hid info */
    memcpy(&hparams.hid_info, hidInfo, sizeof hparams.hid_info);

    if (s_dev->devices[device_index].reports_map.len > REPORT_MAP_SIZE) {
        ESP_LOGE(TAG, "Report map too large (%d > %d); aborting", s_dev->devices[device_index].reports_map.len, REPORT_MAP_SIZE);
        return ESP_FAIL;
    }
    memcpy(&hparams.report_map, (uint8_t *)s_dev->devices[device_index].reports_map.data, s_dev->devices[device_index].reports_map.len);
    hparams.report_map_len = s_dev->devices[device_index].reports_map.len;
    hparams.external_rpt_ref = BLE_SVC_BAS_UUID16;

    /* fill protocol mode */
    hparams.proto_mode_present = 1;
    hparams.proto_mode = s_dev->protocol;

    for (uint8_t i = 0; i < s_dev->devices[device_index].reports_len; i++) {
        hidd_le_report_item_t *report = &s_dev->devices[device_index].reports[i];
        if (report->protocol_mode == ESP_HID_PROTOCOL_MODE_REPORT) {
            if (report_mode_rpts >= MAX_REPORTS) {
                ESP_LOGE(TAG, "Too many report-mode reports (%d >= MAX_REPORTS); truncating", report_mode_rpts);
                break;
            }
            /* only consider report mode reports, all boot mode reports will be registered by default */
            if (report->report_type == ESP_HID_REPORT_TYPE_INPUT) {
                /* Input Report */
                hparams.rpts[report_mode_rpts].type = ESP_HID_REPORT_TYPE_INPUT;
            } else if (report->report_type == ESP_HID_REPORT_TYPE_OUTPUT) {
                /* Output Report */
                hparams.rpts[report_mode_rpts].type = ESP_HID_REPORT_TYPE_OUTPUT;
            } else {
                /* Feature Report */
                hparams.rpts[report_mode_rpts].type = ESP_HID_REPORT_TYPE_FEATURE;
            }
            hparams.rpts[report_mode_rpts].id = report->report_id;
            report_mode_rpts++;
        } else {
            if (report->report_type == ESP_HID_REPORT_TYPE_INPUT) {
                /* Boot mode reports */
                if (report->usage == ESP_HID_USAGE_KEYBOARD) { //Boot Keyboard Input
                    hparams.kbd_inp_present = 1;
                } else { //Boot Mouse Input
                    hparams.mouse_inp_present = 1;
                }
            } else { //Boot Keyboard Output
                hparams.kbd_out_present = 1;
            }
        }
    }
    hparams.rpts_len = report_mode_rpts;
    /* Add service */
    rc = ble_svc_hid_add(hparams);
    if (rc != 0) {
        return rc;
    }
    return rc;
}

static int ble_hid_create_info_db(void)
{
    int rc;

    rc = 0;
    ble_svc_dis_init();
    s_dis_set = true;
    uint8_t pnp_val[7] = {
        0x02, //0x1=BT, 0x2=USB
        s_dev->config.vendor_id & 0xFF, (s_dev->config.vendor_id >> 8) & 0xFF, //VID
                     s_dev->config.product_id & 0xFF, (s_dev->config.product_id >> 8) & 0xFF, //PID
                     s_dev->config.version & 0xFF, (s_dev->config.version >> 8) & 0xFF  //VERSION
    };
    memcpy(s_dev->pnp, pnp_val, 7);
    ble_svc_dis_pnp_id_set((char *)s_dev->pnp);
    if (s_dev->config.manufacturer_name && s_dev->config.manufacturer_name[0]) {
        rc = ble_svc_dis_manufacturer_name_set(s_dev->config.manufacturer_name);
    }
    if (s_dev->config.serial_number && s_dev->config.serial_number[0]) {
        rc = ble_svc_dis_serial_number_set(s_dev->config.serial_number);
    }
    return rc;
}

static int nimble_hid_start_gatts(void)
{
    int rc = ESP_OK;

    /* Clear HID service state left from an earlier NimBLE host instance; the
     * GATT table has not been started yet, so nothing references it. */
    ble_svc_hid_reset();

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_sps_init(0, 0); // initialize with 0
    ble_svc_bas_init();
    ble_hid_create_info_db();

    for (uint8_t d = 0; d < s_dev->devices_len; d++) {
        rc = create_hid_db(d);
        if (rc != 0) {
            return rc;
        }
    }
    /* init the hid svc */
    ble_svc_hid_init();

    return rc;
}

/* Stop DIS from pointing at strings that are about to be freed. Only while
 * s_dis_set: ble_svc_dis_deinit() frees the context that the getters read. */
static void nimble_hid_release_dis(esp_ble_hidd_dev_t *dev)
{
    if (!s_dis_set || dev == NULL) {
        return;
    }
    s_dis_set = false;
    if (ble_svc_dis_pnp_id() == (const char *)dev->pnp) {
        ble_svc_dis_pnp_id_set(NULL);
    }
    if (dev->config.manufacturer_name != NULL &&
            ble_svc_dis_manufacturer_name() == dev->config.manufacturer_name) {
        ble_svc_dis_manufacturer_name_set(NULL);
    }
    if (dev->config.serial_number != NULL &&
            ble_svc_dis_serial_number() == dev->config.serial_number) {
        ble_svc_dis_serial_number_set(NULL);
    }
}

static int nimble_hid_stop_gatts(esp_ble_hidd_dev_t *dev)
{
    int rc = ESP_OK;

    if (s_gap_listener_registered) {
        ble_gap_event_listener_unregister(&nimble_gap_event_listener);
        s_gap_listener_registered = false;
    }

    if (dev && dev->connected) {
        ble_gap_terminate(dev->conn_id, BLE_ERR_REM_USER_CONN_TERM);
    }

    if (ble_hs_is_enabled()) {
        /* The NimBLE host is running: its GATT table is shared with the rest of
         * the application and static services cannot be removed at run time.
         * Keep the services registered. nimble_port_deinit() frees the GATT
         * table and the BAS state; the next esp_hidd_dev_init() frees or reuses
         * the HID, DIS and SPS data. */
#if !MYNEWT_VAL(BLE_STATIC_TO_DYNAMIC) || MYNEWT_VAL(BLE_SVC_BAS_EST_SERVICE_DATE_ENABLE)
        /* With static BAS data this only clears its registration flags, and
         * reads keep working. With a dynamic context that holds the Estimated
         * Service Date timer, the timer must be released while the NimBLE port
         * is still up, so BAS is deinitialized now and its reads fail. */
        ble_svc_bas_deinit();
#endif
        return rc;
    }

    /* The host is already stopped: release the GATT database and services */
    ble_gatts_stop();

    ble_svc_hid_deinit();
    ble_svc_hid_reset();
    nimble_hid_release_dis(dev);
    ble_svc_dis_deinit();
    ble_svc_bas_deinit();
    ble_svc_sps_deinit();
    ble_svc_gatt_deinit();
    ble_svc_gap_deinit();

    return rc;
}

/* Identify the reports using the report map */
static int ble_hid_init_config(esp_ble_hidd_dev_t *dev, const esp_hid_device_config_t *config)
{
    memset((uint8_t *)(&dev->config), 0, sizeof(esp_hid_device_config_t));
    dev->config.vendor_id = config->vendor_id;
    dev->config.product_id = config->product_id;
    dev->config.version = config->version;
    if (config->device_name != NULL) {
        dev->config.device_name = strdup(config->device_name);
    }
    if (config->manufacturer_name != NULL) {
        dev->config.manufacturer_name = strdup(config->manufacturer_name);
    }
    if (config->serial_number != NULL) {
        dev->config.serial_number = strdup(config->serial_number);
    }
    dev->appearance = ESP_HID_APPEARANCE_GENERIC;

    if (config->report_maps_len) {
        dev->devices = (hidd_dev_map_t *)malloc(config->report_maps_len * sizeof(hidd_dev_map_t));
        if (dev->devices == NULL) {
            ESP_LOGE(TAG, "devices malloc(%d) failed", config->report_maps_len);
            return ESP_FAIL;
        }
        memset(dev->devices, 0, config->report_maps_len * sizeof(hidd_dev_map_t));
        dev->devices_len = config->report_maps_len;
        for (uint8_t d = 0; d < dev->devices_len; d++) {

            //raw report map
            uint8_t *map = (uint8_t *)malloc(config->report_maps[d].len);
            if (map == NULL) {
                ESP_LOGE(TAG, "report map malloc(%d) failed", config->report_maps[d].len);
                return ESP_FAIL;
            }
            memcpy(map, config->report_maps[d].data, config->report_maps[d].len);

            dev->devices[d].reports_map.data = (const uint8_t *)map;
            dev->devices[d].reports_map.len = config->report_maps[d].len;

            esp_hid_report_map_t *rmap = esp_hid_parse_report_map(config->report_maps[d].data, config->report_maps[d].len);
            if (rmap == NULL) {
                ESP_LOGE(TAG, "hid_parse_report_map[%d](%d) failed", d, config->report_maps[d].len);
                return ESP_FAIL;
            }
            dev->appearance = rmap->appearance;
            dev->devices[d].reports_len = rmap->reports_len;
            dev->devices[d].reports = (hidd_le_report_item_t *)calloc(rmap->reports_len, sizeof(hidd_le_report_item_t));
            if (dev->devices[d].reports == NULL) {
                ESP_LOGE(TAG, "reports calloc(%d) failed", rmap->reports_len * sizeof(hidd_le_report_item_t));
                free(rmap->reports);
                free(rmap);
                return ESP_FAIL;
            }
            for (uint8_t r = 0; r < rmap->reports_len; r++) {
                dev->devices[d].reports[r].map_index = d;
                dev->devices[d].reports[r].report_id = rmap->reports[r].report_id;
                dev->devices[d].reports[r].protocol_mode = rmap->reports[r].protocol_mode;
                dev->devices[d].reports[r].report_type = rmap->reports[r].report_type;
                dev->devices[d].reports[r].usage = rmap->reports[r].usage;
                dev->devices[d].reports[r].value_len = rmap->reports[r].value_len;
            }
            free(rmap->reports);
            free(rmap);
        }
    }
    return ESP_OK;
}

static int ble_hid_free_config(esp_ble_hidd_dev_t *dev)
{
    nimble_hid_release_dis(dev);
    for (uint8_t d = 0; d < dev->devices_len; d++) {
        free((void *)dev->devices[d].reports);
        free((void *)dev->devices[d].reports_map.data);
    }

    free((void *)dev->devices);
    free((void *)dev->config.device_name);
    free((void *)dev->config.manufacturer_name);
    free((void *)dev->config.serial_number);
    if (dev->event_loop_handle != NULL) {
        esp_event_loop_delete(dev->event_loop_handle);
    }
    return ESP_OK;
}

static void nimble_hidd_stop_seen(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    xSemaphoreGive((SemaphoreHandle_t)arg);
}

static int nimble_hidd_dev_deinit(void *devp)
{
    esp_ble_hidd_dev_t *dev = (esp_ble_hidd_dev_t *)devp;
    lock_hidd();
    if (!s_dev) {
        ESP_LOGE(TAG, "HID device profile already uninitialized");
        unlock_hidd();
        return ESP_OK;
    }

    if (s_dev != dev) {
        ESP_LOGE(TAG, "Wrong HID device provided");
        unlock_hidd();
        return ESP_FAIL;
    }
    nimble_hid_stop_gatts(dev);
    s_dev = NULL;
    service_index = -1;

    if (ble_hs_cfg.reset_cb == nimble_host_reset) {
        ble_hs_cfg.reset_cb = s_prev_reset_cb;
    }
    if (ble_hs_cfg.sync_cb == nimble_host_synced) {
        ble_hs_cfg.sync_cb = s_prev_sync_cb;
    }
    ble_hs_cfg.gatts_register_cb = NULL;
    ble_svc_hid_register_report_write_cb(NULL);
    ble_svc_hid_register_char_write_cb(NULL);
    unlock_hidd();

    /* s_dev is NULL now, so no new post can start: wait for the ones in progress
     * before the event loop is deleted. */
    for (int waited = 0; ; waited++) {
        lock_hidd();
        int busy = s_posts_in_flight;
        unlock_hidd();
        if (busy == 0) {
            break;
        }
        if (waited == 100) {
            ESP_LOGW(TAG, "deinit waiting for %d event post(s) to finish", busy);
        }
        vTaskDelay(1);
    }

    /* Wait until STOP_EVENT is handled and the loop task is idle: on dual-core
     * chips, deleting the loop while its task ends a dispatch can crash. This
     * per-ID handler, registered last, runs after the application's handlers. */
    SemaphoreHandle_t stop_done = xSemaphoreCreateBinary();
    if (stop_done != NULL &&
            esp_event_handler_register_with(dev->event_loop_handle, ESP_HIDD_EVENTS,
                                            ESP_HIDD_STOP_EVENT, nimble_hidd_stop_seen,
                                            stop_done) == ESP_OK) {
        if (esp_event_post_to(dev->event_loop_handle, ESP_HIDD_EVENTS, ESP_HIDD_STOP_EVENT,
                              NULL, 0, portMAX_DELAY) == ESP_OK) {
            xSemaphoreTake(stop_done, pdMS_TO_TICKS(1000));
        }
        vTaskDelay(1);
    } else {
        esp_event_post_to(dev->event_loop_handle, ESP_HIDD_EVENTS, ESP_HIDD_STOP_EVENT, NULL, 0, portMAX_DELAY);
    }
    ble_hid_free_config(dev);
    if (stop_done != NULL) {
        vSemaphoreDelete(stop_done);
    }
    free(dev);
    return ESP_OK;
}

static bool nimble_hidd_dev_connected(void *devp)
{
    esp_ble_hidd_dev_t *dev = (esp_ble_hidd_dev_t *)devp;
    return (dev != NULL && s_dev == dev && dev->connected);
}

static int nimble_hidd_dev_battery_set(void *devp, uint8_t level)
{
    int rc;
    esp_ble_hidd_dev_t *dev = (esp_ble_hidd_dev_t *)devp;
    lock_hidd();
    if (!dev || s_dev != dev) {
        unlock_hidd();
        return ESP_FAIL;
    }

    rc = ble_svc_bas_battery_level_set(level);
    if (rc != 0 && dev->connected) {
        ESP_LOGE(TAG, "ble_svc_bas_battery_level_set failed: %d", rc);
        unlock_hidd();
        return ESP_FAIL;
    }
    unlock_hidd();

    return ESP_OK;
}

/* if mode is NULL, find the first matching report */
static hidd_le_report_item_t* find_report(uint8_t id, uint8_t type, uint8_t *mode)
{
    hidd_le_report_item_t *rpt;
    if (!s_dev) {
        return NULL;
    }
    for (uint8_t d = 0; d < s_dev->devices_len; d++) {
        for (uint8_t i = 0; i < s_dev->devices[d].reports_len; i++) {
            rpt = &s_dev->devices[d].reports[i];
            if (rpt->report_id == id && rpt->report_type == type && (!mode || (mode && *mode == rpt->protocol_mode))) {
                return rpt;
            }
        }
    }
    return NULL;
}

static hidd_le_report_item_t* find_report_by_usage_and_type(uint8_t dev_index, uint8_t usage, uint8_t type, uint8_t *mode)
{
    hidd_le_report_item_t *rpt;
    if (!s_dev || dev_index >= s_dev->devices_len) {
        return NULL;
    }
    for (uint8_t i = 0; i < s_dev->devices[dev_index].reports_len; i++) {
        rpt = &s_dev->devices[dev_index].reports[i];
        if (rpt->usage == usage && rpt->report_type == type && (!mode || (mode && *mode == rpt->protocol_mode))) {
            return rpt;
        }
    }
    return NULL;
}

static void nimble_report_write_cb(uint16_t attr_handle, uint8_t report_type, uint8_t report_id,
                                   const uint8_t *data, uint16_t len)
{
    lock_hidd();
    if (s_dev == NULL || s_dev->event_loop_handle == NULL || data == NULL) {
        unlock_hidd();
        return;
    }

    hidd_le_report_item_t *match = NULL;
    uint8_t map_index = 0;
    for (uint8_t d = 0; d < s_dev->devices_len && match == NULL; d++) {
        for (uint8_t r = 0; r < s_dev->devices[d].reports_len; r++) {
            hidd_le_report_item_t *item = &s_dev->devices[d].reports[r];
            if (item->handle == attr_handle) {
                match = item;
                map_index = d;
                break;
            }
        }
    }

    if (match == NULL) {
        unlock_hidd();
        return;
    }

    if (report_type != ESP_HID_REPORT_TYPE_OUTPUT &&
            report_type != ESP_HID_REPORT_TYPE_FEATURE) {
        ESP_LOGD(TAG, "Ignoring host write for unsupported report type=%u, id=%u, handle=%u",
                 report_type, report_id, attr_handle);
        unlock_hidd();
        return;
    }

    size_t event_data_size = sizeof(esp_hidd_event_data_t);
    if (len > 0) {
        event_data_size += len;
    }
    esp_hidd_event_data_t *p_cb_param = (esp_hidd_event_data_t *)calloc(1, event_data_size);
    if (p_cb_param == NULL) {
        ESP_LOGE(TAG, "%s malloc event data failed!", __func__);
        unlock_hidd();
        return;
    }

    if (len > 0) {
        memcpy(((uint8_t *)p_cb_param) + sizeof(esp_hidd_event_data_t), data, len);
    }

    if (report_type == ESP_HID_REPORT_TYPE_OUTPUT) {
        p_cb_param->output.dev = s_dev->dev;
        p_cb_param->output.usage = match->usage;
        p_cb_param->output.report_id = report_id;
        p_cb_param->output.length = len;
        p_cb_param->output.data = (len > 0) ? (uint8_t *)data : NULL; /* fixed by esp_hidd_process_event_data_handler */
        p_cb_param->output.map_index = map_index;
        post_event_and_unlock(s_dev->event_loop_handle, ESP_HIDD_OUTPUT_EVENT,
                              p_cb_param, event_data_size);
    } else {
        p_cb_param->feature.dev = s_dev->dev;
        p_cb_param->feature.usage = match->usage;
        p_cb_param->feature.report_id = report_id;
        p_cb_param->feature.length = len;
        p_cb_param->feature.data = (len > 0) ? (uint8_t *)data : NULL; /* fixed by esp_hidd_process_event_data_handler */
        p_cb_param->feature.map_index = map_index;
        post_event_and_unlock(s_dev->event_loop_handle, ESP_HIDD_FEATURE_EVENT,
                              p_cb_param, event_data_size);
    }
    free(p_cb_param);
}

static void nimble_char_write_cb(uint16_t attr_handle, uint16_t char_uuid16, uint8_t value)
{
    lock_hidd();
    if (s_dev == NULL || s_dev->event_loop_handle == NULL) {
        unlock_hidd();
        return;
    }

    uint8_t map_index = 0;
    bool found = false;

    for (uint8_t d = 0; d < s_dev->devices_len; d++) {
        if (char_uuid16 == BLE_SVC_HID_CHR_UUID16_PROTOCOL_MODE &&
                s_dev->devices[d].hid_protocol_handle == attr_handle) {
            found = true;
            map_index = d;
            break;
        }
        if (char_uuid16 == BLE_SVC_HID_CHR_UUID16_HID_CTRL_PT &&
                s_dev->devices[d].hid_control_handle == attr_handle) {
            found = true;
            map_index = d;
            break;
        }
    }

    if (!found) {
        unlock_hidd();
        return;
    }

    esp_hidd_event_data_t cb_param = {0};
    if (char_uuid16 == BLE_SVC_HID_CHR_UUID16_PROTOCOL_MODE) {
        s_dev->protocol = value;
        cb_param.protocol_mode.dev = s_dev->dev;
        cb_param.protocol_mode.protocol_mode = value;
        cb_param.protocol_mode.map_index = map_index;
        post_event_and_unlock(s_dev->event_loop_handle, ESP_HIDD_PROTOCOL_MODE_EVENT,
                              &cb_param, sizeof(esp_hidd_event_data_t));
    } else {
        s_dev->control = value;
        cb_param.control.dev = s_dev->dev;
        cb_param.control.control = value;
        cb_param.control.map_index = map_index;
        post_event_and_unlock(s_dev->event_loop_handle, ESP_HIDD_CONTROL_EVENT,
                              &cb_param, sizeof(esp_hidd_event_data_t));
    }
}

static int nimble_hidd_dev_input_set(void *devp, size_t index, size_t id, uint8_t *data, size_t length)
{
    hidd_le_report_item_t *p_rpt;
    esp_ble_hidd_dev_t *dev = (esp_ble_hidd_dev_t *)devp;
    int rc;
    struct os_mbuf *om;
    if (!dev || s_dev != dev) {
        return ESP_FAIL;
    }

    if (index >= s_dev->devices_len) {
        ESP_LOGE(TAG, "%s invalid device index %zu (devices_len=%u)", __func__, index, s_dev->devices_len);
        return ESP_FAIL;
    }

    if (!dev->connected) {
        ESP_LOGE(TAG, "%s Device Not Connected", __func__);
        return ESP_FAIL;
    }

    /* check the protocol mode */
    /* as the protocol mode is always present, its safe to read the characteristic */
    rc = ble_att_svr_read_local(s_dev->devices[index].hid_protocol_handle, &om);
    if (rc != 0) {
        ESP_LOGE(TAG, "Unable to fetch protocol_mode\n");
        return ESP_FAIL;
    }
    rc = ble_hs_mbuf_to_flat(om, &dev->protocol, sizeof(dev->protocol), NULL);
    /* free the mbuf */
    os_mbuf_free_chain(om);
    om = NULL;
    if (rc != 0) {
        return ESP_FAIL;
    }

    p_rpt = find_report(id, ESP_HID_REPORT_TYPE_INPUT, &dev->protocol);
    if (p_rpt == NULL) {
        ESP_LOGE(TAG, "%s input report %zu not found in protocol mode %u", __func__, id, dev->protocol);
        return ESP_FAIL;
    }
    /* Core v7.0 Vol 3 Part G 3.3.3.3: notify only after the peer enabled it */
    if (!p_rpt->ccc.notify_enable) {
        ESP_LOGD(TAG, "%s input report %zu: notifications not enabled by peer", __func__, id);
        return ESP_ERR_INVALID_STATE;
    }

    /* A notification carries at most ATT_MTU - 3 bytes of value */
    uint16_t mtu = ble_att_mtu(s_dev->conn_id);
    if (mtu < 3 || length > (size_t)(mtu - 3)) {
        ESP_LOGE(TAG, "%s input report %zu too long: %zu bytes, ATT MTU %u allows %d",
                 __func__, id, length, mtu, mtu < 3 ? 0 : mtu - 3);
        return ESP_ERR_INVALID_SIZE;
    }

    om = ble_hs_mbuf_from_flat((void*)data, length);
    if (om == NULL) {
        ESP_LOGE(TAG, "%s mbuf alloc failed", __func__);
        return ESP_FAIL;
    }

    /* NOTE : om is freed by stack */
    rc = ble_gatts_notify_custom(s_dev->conn_id, p_rpt->handle, om);

    if (rc != 0) {
        ESP_LOGE(TAG, "Write Input Report Failed: %d", rc);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static int nimble_hidd_dev_feature_set(void *devp, size_t index, size_t id, uint8_t *data, size_t length)
{
    /* This function is a no-op for now */
    hidd_le_report_item_t *p_rpt;
    esp_ble_hidd_dev_t *dev = (esp_ble_hidd_dev_t *)devp;
    int rc;
    struct os_mbuf *om;
    if (!dev || s_dev != dev) {
        return ESP_FAIL;
    }

    if (index >= s_dev->devices_len) {
        ESP_LOGE(TAG, "%s invalid device index %zu (devices_len=%u)", __func__, index, s_dev->devices_len);
        return ESP_FAIL;
    }

    if (!dev->connected) {
        ESP_LOGE(TAG, "%s Device Not Connected", __func__);
        return ESP_FAIL;
    }

    /* check the protocol mode */
    /* as the protocol mode is always present, its safe to read the characteristic */
    rc = ble_att_svr_read_local(s_dev->devices[index].hid_protocol_handle, &om);
    if (rc != 0) {
        ESP_LOGE(TAG, "Unable to fetch protocol_mode\n");
        return ESP_FAIL;
    }
    rc = ble_hs_mbuf_to_flat(om, &dev->protocol, sizeof(dev->protocol), NULL);
    /* free the mbuf */
    os_mbuf_free_chain(om);
    om = NULL;
    if (rc != 0) {
        return ESP_FAIL;
    }

    p_rpt = find_report(id, ESP_HID_REPORT_TYPE_FEATURE, &dev->protocol);
    if (p_rpt == NULL) {
        ESP_LOGE(TAG, "%s feature report %zu not found in protocol mode %u", __func__, id, dev->protocol);
        return ESP_FAIL;
    }
    om = ble_hs_mbuf_from_flat((void*)data, length);
    if (om == NULL) {
        ESP_LOGE(TAG, "%s mbuf alloc failed", __func__);
        return ESP_FAIL;
    }
    /* NOTE : om is freed by stack*/
    rc = ble_att_svr_write_local(p_rpt->handle, om);
    if (rc != 0) {
        ESP_LOGE(TAG, "Set Feature Report Failed: %d", rc);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static int nimble_hidd_dev_event_handler_register(void *devp, esp_event_handler_t callback, esp_hidd_event_t event)
{
    esp_ble_hidd_dev_t *dev = (esp_ble_hidd_dev_t *)devp;
    if (!dev || s_dev != dev) {
        return ESP_FAIL;
    }
    return esp_event_handler_register_with(dev->event_loop_handle, ESP_HIDD_EVENTS, event, callback, dev->dev);
}

static int esp_ble_hidd_dev_event_handler_unregister(void *devp, esp_event_handler_t callback, esp_hidd_event_t event)
{
    esp_ble_hidd_dev_t *dev = (esp_ble_hidd_dev_t *)devp;
    if (!dev || s_dev != dev) {
        return ESP_FAIL;
    }
    return esp_event_handler_unregister_with(dev->event_loop_handle, ESP_HIDD_EVENTS, event, callback);
}

static void ble_hidd_dev_free(void)
{
    if (s_dev) {
        ble_hid_free_config(s_dev);
        free(s_dev);
        s_dev = NULL;
    }
}

/* Forget every report's subscription state; called with s_hidd_mutex held */
static void nimble_hid_clear_subscriptions(esp_ble_hidd_dev_t *dev)
{
    for (uint8_t d = 0; d < dev->devices_len; d++) {
        for (uint8_t r = 0; r < dev->devices[d].reports_len; r++) {
            dev->devices[d].reports[r].ccc.value = 0;
        }
    }
}

/* Record the peer's CCCD value for the report whose value handle is attr_handle */
static bool nimble_hid_update_subscription(esp_ble_hidd_dev_t *dev, uint16_t attr_handle,
                                           uint8_t notify, uint8_t indicate)
{
    for (uint8_t d = 0; d < dev->devices_len; d++) {
        for (uint8_t r = 0; r < dev->devices[d].reports_len; r++) {
            hidd_le_report_item_t *rpt = &dev->devices[d].reports[r];
            if (rpt->handle == attr_handle) {
                rpt->ccc.notify_enable = notify;
                rpt->ccc.indicate_enable = indicate;
                return true;
            }
        }
    }
    return false;
}

static bool nimble_hid_has_subscription(const esp_ble_hidd_dev_t *dev)
{
    for (uint8_t d = 0; d < dev->devices_len; d++) {
        for (uint8_t r = 0; r < dev->devices[d].reports_len; r++) {
            if (dev->devices[d].reports[r].ccc.value != 0) {
                return true;
            }
        }
    }
    return false;
}

static int nimble_hid_gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    uint8_t data;
    int rc;
    esp_ble_hidd_dev_t *dev;

    lock_hidd();
    dev = s_dev;
    if (dev == NULL) {
        unlock_hidd();
        return 0;
    }

    /* Known limitation: HOGP spec requires the BLE link to be encrypted before
     * the host may access HID report characteristics. Encryption is not enforced
     * here; it must be enforced either by adding BLE_GATT_CHR_F_READ_ENC /
     * BLE_GATT_CHR_F_WRITE_ENC flags to characteristics in ble_svc_hid.c, or by
     * configuring ble_hs_cfg.sm_* security parameters at the application level. */
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        /* A new connection was established or a connection attempt failed. */
        ESP_LOGD(TAG, "connection %s; status=%d",
                 event->connect.status == 0 ? "established" : "failed",
                 event->connect.status);
        if (event->connect.status != 0) {
            /* A link that subscribed before CONNECT and then failed. Only this
             * failure (BLE_HS_EAGAIN) carries a real connection handle; other
             * failed connects may carry an unused handle of 0. */
            if (event->connect.status == BLE_HS_EAGAIN && !dev->connected &&
                    event->connect.conn_handle == dev->sub_conn_id) {
                nimble_hid_clear_subscriptions(dev);
                dev->sub_conn_id = BLE_HS_CONN_HANDLE_NONE;
            }
            unlock_hidd();
            return 0;
        }
        rc = ble_gap_conn_find(event->connect.conn_handle, &desc);
        assert(rc == 0);

        /* save connection handle */
        dev->connected = true;
        dev->conn_id = event->connect.conn_handle;
        if (dev->sub_conn_id != dev->conn_id) {
            nimble_hid_clear_subscriptions(dev);
            dev->sub_conn_id = dev->conn_id;
        }
        esp_hidd_event_data_t cb_param = {
            .connect.dev = dev->dev,
            .connect.status = event->connect.status
        };

        /* reset the protocol mode value */
        data = ESP_HID_PROTOCOL_MODE_REPORT;
        for (int i = 0; i < dev->devices_len; i++) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(&data, 1);
            if (om == NULL) {
                ESP_LOGD(TAG, "No memory to allocate mbuf");
                break;
            }
            rc = ble_att_svr_write_local(dev->devices[i].hid_protocol_handle, om);
            if (rc != 0) {
                ESP_LOGE(TAG, "Write on Protocol Mode Failed: %d", rc);
            }
        }
        post_event_and_unlock(dev->event_loop_handle, ESP_HIDD_CONNECT_EVENT,
                              &cb_param, sizeof(esp_hidd_event_data_t));
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGD(TAG, "disconnect; reason=%d", event->disconnect.reason);

        if (event->disconnect.conn.conn_handle == dev->sub_conn_id) {
            nimble_hid_clear_subscriptions(dev);
            dev->sub_conn_id = BLE_HS_CONN_HANDLE_NONE;
        }
        if (dev->connected && event->disconnect.conn.conn_handle == dev->conn_id) {
            dev->connected = false;
            esp_hidd_event_data_t cb_param = {0};
            cb_param.disconnect.dev = dev->dev;
            cb_param.disconnect.reason = event->disconnect.reason;
            post_event_and_unlock(dev->event_loop_handle, ESP_HIDD_DISCONNECT_EVENT,
                                  &cb_param, sizeof(esp_hidd_event_data_t));
        } else {
            unlock_hidd();
        }
        return 0;
    case BLE_GAP_EVENT_SUBSCRIBE:
        /* With DEFER_CONN_EVENTS_UNTIL_CONNECT=n a CCCD write can come before
         * CONNECT. While no host is connected, the first link to subscribe owns
         * the state until its link ends (TERM) or it unsubscribes; CONNECT
         * keeps it only for the same link. */
        if (event->subscribe.reason == BLE_GAP_SUBSCRIBE_REASON_TERM) {
            if (event->subscribe.conn_handle == dev->sub_conn_id) {
                nimble_hid_clear_subscriptions(dev);
                dev->sub_conn_id = BLE_HS_CONN_HANDLE_NONE;
            }
        } else if (event->subscribe.conn_handle == dev->sub_conn_id) {
            nimble_hid_update_subscription(dev, event->subscribe.attr_handle,
                                           event->subscribe.cur_notify,
                                           event->subscribe.cur_indicate);
            if (!dev->connected && !nimble_hid_has_subscription(dev)) {
                dev->sub_conn_id = BLE_HS_CONN_HANDLE_NONE;
            }
        } else if (!dev->connected && dev->sub_conn_id == BLE_HS_CONN_HANDLE_NONE &&
                   (event->subscribe.cur_notify || event->subscribe.cur_indicate)) {
            if (nimble_hid_update_subscription(dev, event->subscribe.attr_handle,
                                               event->subscribe.cur_notify,
                                               event->subscribe.cur_indicate)) {
                dev->sub_conn_id = event->subscribe.conn_handle;
            }
        }
        break;
    }
    unlock_hidd();
    return 0;
}

static void nimble_gatt_svr_register_cb(struct ble_gatt_register_ctxt *ctxt, void *arg)
{
    char buf[BLE_UUID_STR_LEN];
    hidd_le_report_item_t *rpt = NULL;
    struct os_mbuf *om;
    uint16_t uuid16;
    uint16_t report_info;
    uint8_t report_type, report_id;
    uint16_t report_handle;
    uint8_t protocol_mode;
    int rc;
    switch (ctxt->op) {
    case BLE_GATT_REGISTER_OP_SVC:
        ESP_LOGD(TAG, "registered service %s with handle=%d",
                 ble_uuid_to_str(ctxt->svc.svc_def->uuid, buf),
                 ctxt->svc.handle);
        uuid16 = ble_uuid_u16(ctxt->svc.svc_def->uuid);
        if (uuid16 == BLE_SVC_HID_UUID16) {
            if (service_index + 1 >= (int)s_dev->devices_len) {
                ESP_LOGE(TAG, "Too many HID services registered (%d >= devices_len %d); ignoring",
                         service_index + 1, s_dev->devices_len);
            } else {
                ++service_index;
                s_dev->devices[service_index].hid_svc = ctxt->svc.handle;
            }
        }

        break;

    case BLE_GATT_REGISTER_OP_CHR:
        ESP_LOGD(TAG, "registering characteristic %s with "
                 "def_handle=%d val_handle=%d\n",
                 ble_uuid_to_str(ctxt->chr.chr_def->uuid, buf),
                 ctxt->chr.def_handle,
                 ctxt->chr.val_handle);

        if (service_index < 0 || (uint8_t)service_index >= s_dev->devices_len) {
            break;
        }
        uuid16 = ble_uuid_u16(ctxt->chr.chr_def->uuid);
        if (uuid16 == BLE_SVC_HID_CHR_UUID16_HID_CTRL_PT) {
            /* assuming this characteristic is from the last registered hid service */
            s_dev->devices[service_index].hid_control_handle = ctxt->chr.val_handle;
        }
        if (uuid16 == BLE_SVC_HID_CHR_UUID16_PROTOCOL_MODE) {
            /* assuming this characteristic is from the last registered hid service */
            s_dev->devices[service_index].hid_protocol_handle = ctxt->chr.val_handle;
        }
        if (uuid16 == BLE_SVC_HID_CHR_UUID16_BOOT_KBD_INP) {
            protocol_mode = ESP_HID_PROTOCOL_MODE_BOOT;
            rpt = find_report_by_usage_and_type(service_index, ESP_HID_USAGE_KEYBOARD, ESP_HID_REPORT_TYPE_INPUT, &protocol_mode);
            if (rpt == NULL) {
                ESP_LOGE(TAG, "Unknown boot kbd input report registration");
                return;
            }
            rpt->handle = ctxt->chr.val_handle;
        }
        if (uuid16 == BLE_SVC_HID_CHR_UUID16_BOOT_KBD_OUT) {
            protocol_mode = ESP_HID_PROTOCOL_MODE_BOOT;
            rpt = find_report_by_usage_and_type(service_index, ESP_HID_USAGE_KEYBOARD, ESP_HID_REPORT_TYPE_OUTPUT, &protocol_mode);
            if (rpt == NULL) {
                ESP_LOGE(TAG, "Unknown boot kbd output report registration");
                return;
            }
            rpt->handle = ctxt->chr.val_handle;
        }
        if (uuid16 == BLE_SVC_HID_CHR_UUID16_BOOT_MOUSE_INP) {
            protocol_mode = ESP_HID_PROTOCOL_MODE_BOOT;
            rpt = find_report_by_usage_and_type(service_index, ESP_HID_USAGE_MOUSE, ESP_HID_REPORT_TYPE_INPUT, &protocol_mode);
            if (rpt == NULL) {
                ESP_LOGE(TAG, "Unknown boot mouse input report registration");
                return;
            }
            rpt->handle = ctxt->chr.val_handle;
        }
        break;

    case BLE_GATT_REGISTER_OP_DSC:
        ESP_LOGD(TAG, "registering descriptor %s with handle=%d",
                 ble_uuid_to_str(ctxt->dsc.dsc_def->uuid, buf),
                 ctxt->dsc.handle);
        uuid16 = ble_uuid_u16(ctxt->dsc.dsc_def->uuid);
        if (uuid16 == BLE_SVC_HID_DSC_UUID16_RPT_REF) {
            rc = ble_att_svr_read_local(ctxt->dsc.handle, &om);
            assert(rc == 0);

            ble_hs_mbuf_to_flat(om, &report_info, sizeof report_info, NULL);
            report_type = (uint8_t)((report_info & 0xFF00) >> 8);
            report_id = report_info & 0x00FF;
            if (ctxt->dsc.dsc_def->arg == NULL) {
                ESP_LOGE(TAG, "Report Reference descriptor has NULL arg; skipping handle assignment");
                os_mbuf_free_chain(om);
                break;
            }
            report_handle = (*(uint16_t*)(ctxt->dsc.dsc_def->arg));
            protocol_mode = ESP_HID_PROTOCOL_MODE_REPORT;
            rpt = find_report(report_id, report_type, &protocol_mode);
            assert(rpt != NULL);
            rpt->handle = report_handle;
            /* free the mbuf */
            os_mbuf_free_chain(om);
            om = NULL;
        }
        break;

    default:
        assert(0);
        break;
    }
}

static void nimble_host_synced(void)
{
    void (*prev_sync_cb)(void);

    lock_hidd();
    prev_sync_cb = s_prev_sync_cb;
    unlock_hidd();
    /* Run the application's callback without the mutex: it may call esp_hidd_* */
    if (prev_sync_cb && prev_sync_cb != nimble_host_synced) {
        prev_sync_cb();
    }

    lock_hidd();
    if (s_dev && s_dev->event_loop_handle != NULL) {
        post_event_and_unlock(s_dev->event_loop_handle, ESP_HIDD_START_EVENT, NULL, 0);
    } else {
        unlock_hidd();
    }
}

void nimble_host_reset(int reason)
{
    if (s_prev_reset_cb && s_prev_reset_cb != nimble_host_reset) {
        s_prev_reset_cb(reason);
    }
    MODLOG_DFLT(ERROR, "Resetting state; reason=%d\n", reason);
}

esp_err_t esp_ble_hidd_dev_init(esp_hidd_dev_t *dev_p, const esp_hid_device_config_t *config, esp_event_handler_t callback)
{
    int rc;

    if (s_dev) {
        ESP_LOGE(TAG, "HID device profile already initialized");
        return ESP_FAIL;
    }

    if (ble_hs_is_enabled()) {
        /* Static GATT services can only be registered before the host starts */
        ESP_LOGE(TAG, "Initialize the HID device before the NimBLE host is started");
        return ESP_ERR_INVALID_STATE;
    }

    s_dev = (esp_ble_hidd_dev_t *)calloc(1, sizeof(esp_ble_hidd_dev_t));
    if (s_dev == NULL) {
        ESP_LOGE(TAG, "HID device could not be allocated");
        return ESP_FAIL;
    }
    if (s_hidd_mutex == NULL) {
        s_hidd_mutex = xSemaphoreCreateMutex();
        if (s_hidd_mutex == NULL) {
            free(s_dev);
            s_dev = NULL;
            ESP_LOGE(TAG, "HID device mutex allocation failed");
            return ESP_ERR_NO_MEM;
        }
    }

    // Reset the hid device target environment
    s_dev->control = ESP_HID_CONTROL_EXIT_SUSPEND;
    s_dev->sub_conn_id = BLE_HS_CONN_HANDLE_NONE;
    s_dev->protocol = ESP_HID_PROTOCOL_MODE_REPORT;
    s_dev->event_loop_handle = NULL;
    s_dev->dev = dev_p;

    esp_event_loop_args_t event_task_args = {
        .queue_size = 5,
        .task_name = "ble_hidd_events",
        .task_priority = uxTaskPriorityGet(NULL),
        .task_stack_size = 4096,
        .task_core_id = tskNO_AFFINITY
    };
    rc = esp_event_loop_create(&event_task_args, &s_dev->event_loop_handle);
    if (rc != ESP_OK) {
        ESP_LOGE(TAG, "HID device event loop could not be created");
        ble_hidd_dev_free();
        return rc;
    }

    rc = ble_hid_init_config(s_dev, config);
    if (rc != ESP_OK) {
        ble_hidd_dev_free();
        return rc;
    }

    dev_p->dev = s_dev;
    dev_p->connected = nimble_hidd_dev_connected;
    dev_p->deinit = nimble_hidd_dev_deinit;
    dev_p->battery_set = nimble_hidd_dev_battery_set;
    dev_p->input_set = nimble_hidd_dev_input_set;
    dev_p->feature_set = nimble_hidd_dev_feature_set;
    dev_p->event_handler_register = nimble_hidd_dev_event_handler_register;
    dev_p->event_handler_unregister = esp_ble_hidd_dev_event_handler_unregister;

    rc = nimble_hidd_dev_event_handler_register(s_dev, esp_hidd_process_event_data_handler, ESP_EVENT_ANY_ID);
    if (rc != ESP_OK) {
        ble_hidd_dev_free();
        return rc;
    }

    if (callback != NULL) {
        rc = nimble_hidd_dev_event_handler_register(s_dev, callback, ESP_EVENT_ANY_ID);
        if (rc != ESP_OK) {
            ble_hidd_dev_free();
            return rc;
        }
    }

    s_prev_reset_cb = ble_hs_cfg.reset_cb;
    s_prev_sync_cb = ble_hs_cfg.sync_cb;
    ble_hs_cfg.reset_cb = nimble_host_reset;
    ble_hs_cfg.sync_cb = nimble_host_synced;
    ble_hs_cfg.gatts_register_cb = nimble_gatt_svr_register_cb;
    ble_svc_hid_register_report_write_cb(nimble_report_write_cb);
    ble_svc_hid_register_char_write_cb(nimble_char_write_cb);
    rc = nimble_hid_start_gatts();
    if (rc != ESP_OK) {
        if (ble_hs_cfg.reset_cb == nimble_host_reset) {
            ble_hs_cfg.reset_cb = s_prev_reset_cb;
        }
        if (ble_hs_cfg.sync_cb == nimble_host_synced) {
            ble_hs_cfg.sync_cb = s_prev_sync_cb;
        }
        ble_hs_cfg.gatts_register_cb = NULL;
        ble_svc_hid_register_report_write_cb(NULL);
        ble_svc_hid_register_char_write_cb(NULL);
        ble_hidd_dev_free();
        return rc;
    }
    ble_gap_event_listener_register(&nimble_gap_event_listener,
                                    nimble_hid_gap_event, NULL);
    s_gap_listener_registered = true;

    return rc;
}
#else /* !CONFIG_BT_NIMBLE_HID_SERVICE */
esp_err_t esp_ble_hidd_dev_init(esp_hidd_dev_t *dev_p, const esp_hid_device_config_t *config, esp_event_handler_t callback)
{
    ESP_LOGE("NIMBLE_HIDD", "BLE HID device needs CONFIG_BT_NIMBLE_HID_SERVICE=y");
    return ESP_ERR_NOT_SUPPORTED;
}
#endif // CONFIG_BT_NIMBLE_HID_SERVICE
