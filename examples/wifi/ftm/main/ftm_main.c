/* Wi-Fi FTM Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include <stdio.h>
#include "nvs_flash.h"
#include "cmd_system.h"
#include "argtable3/argtable3.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_wifi.h"
#include "esp_console.h"
#include "esp_mac.h"
#include "esp_attr.h"

typedef struct {
    struct arg_str *ssid;
    struct arg_str *password;
    struct arg_lit *disconnect;
    struct arg_end *end;
} wifi_sta_args_t;

typedef struct {
    struct arg_str *ssid;
    struct arg_str *password;
    struct arg_int *channel;
    struct arg_int *bandwidth;
    struct arg_end *end;
} wifi_ap_args_t;

typedef struct {
    struct arg_str *ssid;
    struct arg_end *end;
} wifi_scan_arg_t;

typedef struct {
    /* FTM Initiator */
    struct arg_lit *initiator;
    struct arg_int *frm_count;
    struct arg_int *burst_period;
    struct arg_str *ssid;
    struct arg_lit *vendor_ie;       /* Initiator: collect Vendor Specific IEs for esp_wifi_ftm_get_vendor_data() */
#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
    struct arg_lit *ptp;             /* Initiator: request a PTP compatible burst */
    struct arg_int *log_sync_intvl; /* Initiator: PTP sync interval (log2 seconds) */
#endif
    /* FTM Responder */
    struct arg_lit *responder;
    struct arg_lit *enable;
    struct arg_lit *disable;
    struct arg_int *offset;
    struct arg_int *vie_len;        /* Responder: fixed Vendor IE length to register */
    struct arg_lit *initial_only;   /* Responder: attach IE only to the first FTM Response frame */
    struct arg_lit *unregister_vie; /* Responder: unregister the Vendor IE callback */
    struct arg_end *end;
} wifi_ftm_args_t;

static wifi_sta_args_t sta_args;
static wifi_ap_args_t ap_args;
static wifi_scan_arg_t scan_args;
static wifi_ftm_args_t ftm_args;

wifi_config_t g_ap_config = {
    .ap.max_connection = 4,
    .ap.authmode = WIFI_AUTH_WPA2_PSK,
    .ap.ftm_responder = true
};

#define ETH_ALEN 6
#define MAX_CONNECT_RETRY_ATTEMPTS  5
#define DEFAULT_WAIT_TIME_MS        (10 * 1000)
#define MAX_FTM_BURSTS          8
#define DEFAULT_AP_CHANNEL      1
#define DEFAULT_AP_BANDWIDTH    20

static bool s_reconnect = true;
static int s_retry_num = 0;
static const char *TAG_STA = "ftm_station";
static const char *TAG_AP = "ftm_ap";

static EventGroupHandle_t s_wifi_event_group;
static const int CONNECTED_BIT = BIT0;

static EventGroupHandle_t s_ftm_event_group;
static const int FTM_REPORT_BIT = BIT0;
static const int FTM_FAILURE_BIT = BIT1;
static uint8_t s_ftm_report_num_entries;
static uint8_t s_ftm_vendor_num_entries;
static uint32_t s_rtt_est;
static uint32_t s_dist_est;
static bool s_ftm_asap;
static uint8_t s_ftm_burst_exponent, s_ftm_ftms_per_burst;
static uint8_t s_ftm_min_delta_ftm;
static uint32_t s_ftm_phy_ftm_comp;
static uint32_t s_ftm_burst_duration_usec;
static bool s_ap_started;

/* Vendor Specific IE test fixture.
 * Layout written by the responder callback (and parsed by the initiator):
 *   [0]      Element ID  (0xDD, WIFI_VENDOR_IE_ELEMENT_ID)
 *   [1]      Length      (forced by the driver to ie_len - 2)
 *   [2..4]   OUI         (0xAA 0xBB 0xCC)
 *   [5..24]  counting pattern 1, 2, 3, ... 20
 *   [25..]   zero padding up to the registered IE length
 */
#define FTM_VENDOR_OUI_LEN          3
#define FTM_VENDOR_IE_COUNT_LEN     20  /* 1..20 counting bytes after the OUI */
#define FTM_VENDOR_IE_DEFAULT_LEN   80  /* default registered IE length for testing */
#define FTM_VENDOR_OUI_0            0xAA
#define FTM_VENDOR_OUI_1            0xBB
#define FTM_VENDOR_OUI_2            0xCC

static bool s_vendor_ie_registered = false;
static bool s_report_vendor_ie = false;   /* initiator: whether vendor IE capture was requested */

const int g_report_lvl =
#ifdef CONFIG_ESP_FTM_REPORT_SHOW_DIAG
    BIT0 |
#endif
#ifdef CONFIG_ESP_FTM_REPORT_SHOW_RTT
    BIT1 |
#endif
#ifdef CONFIG_ESP_FTM_REPORT_SHOW_T1T2T3T4
    BIT2 |
#endif
#ifdef CONFIG_ESP_FTM_REPORT_SHOW_RSSI
    BIT3 |
#endif
#ifdef CONFIG_ESP_FTM_REPORT_SHOW_VENDOR_IE
    BIT4 |
#endif
0;

uint16_t g_scan_ap_num;
wifi_ap_record_t *g_ap_list_buffer;

/* FTM Responder Vendor Specific IE fill callback.
 * Composes a Vendor Specific element for every FTM Action frame the responder
 * sends, filling the body with a simple 1..20 counting pattern followed by zero
 * padding. Invoked from the lmac TX path (not the Wi-Fi task) for measurement
 * frames: must be IRAM/DRAM resident and must not block or allocate.
 */
static IRAM_ATTR int ftm_vendor_ie_cb(const uint8_t peer_mac[6], uint8_t dialog_token,
                                      uint8_t followup_dialog_token, uint64_t t1, uint64_t t4,
                                      uint8_t *ie_buf, uint16_t *ie_len)
{
    uint16_t cap = *ie_len;
    if (cap < WIFI_FTM_VENDOR_IE_MIN_LEN) {
        return 1; /* registered length too small, use the driver's fallback IE */
    }

    /* Counting pattern 1..20 starting right after the OUI (offset 5), then zero padding. */
    uint16_t body = cap - 2 - FTM_VENDOR_OUI_LEN; /* bytes available after Element ID + Length + OUI */
    uint16_t count = body < FTM_VENDOR_IE_COUNT_LEN ? body : FTM_VENDOR_IE_COUNT_LEN;
    for (uint16_t i = 0; i < count; i++) {
        ie_buf[2 + FTM_VENDOR_OUI_LEN + i] = (uint8_t)(i + 1);
    }
    /* Avoid libc memset: may reside in flash and is unsafe on the lmac TX path. */
    for (uint16_t i = 2 + FTM_VENDOR_OUI_LEN + count; i < cap; i++) {
        ie_buf[i] = 0;
    }
    return 0;
}

/* Keep the decision callback bounded: it runs synchronously on the Wi-Fi task. */
static wifi_ftm_resp_status_t ftm_req_cb(const wifi_ftm_peer_request_t *req, uint8_t *comeback_sec)
{
    (void)req;
    (void)comeback_sec;
    return WIFI_FTM_RESP_ACCEPT;
}

static void event_handler(void *arg, esp_event_base_t event_base,
                          int32_t event_id, void *event_data)
{
	if (event_id == WIFI_EVENT_STA_CONNECTED) {
        wifi_event_sta_connected_t *event = (wifi_event_sta_connected_t *)event_data;

        ESP_LOGI(TAG_STA, "Connected to %s (BSSID: "MACSTR", Channel: %d)", event->ssid,
                 MAC2STR(event->bssid), event->channel);

        xEventGroupSetBits(s_wifi_event_group, CONNECTED_BIT);
    } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_reconnect && ++s_retry_num < MAX_CONNECT_RETRY_ATTEMPTS) {
            ESP_LOGI(TAG_STA, "sta disconnect, retry attempt %d...", s_retry_num);
            esp_wifi_connect();
        } else {
            ESP_LOGI(TAG_STA, "sta disconnected");
        }
        xEventGroupClearBits(s_wifi_event_group, CONNECTED_BIT);
    } else if (event_id == WIFI_EVENT_FTM_REPORT) {
        wifi_event_ftm_report_t *event = (wifi_event_ftm_report_t *) event_data;

        s_rtt_est = event->rtt_est;
        s_dist_est = event->dist_est;
        s_ftm_report_num_entries = event->ftm_report_num_entries;
        s_ftm_vendor_num_entries = event->ftm_vendor_num_entries;
        s_ftm_asap = event->asap;
        s_ftm_burst_exponent = event->burst_exponent;
        s_ftm_ftms_per_burst = event->ftms_per_burst;
        s_ftm_min_delta_ftm = event->min_delta_ftm;
        s_ftm_phy_ftm_comp = event->phy_ftm_comp;
        s_ftm_burst_duration_usec = event->burst_duration_usec;
        if (event->status == FTM_STATUS_SUCCESS) {
            xEventGroupSetBits(s_ftm_event_group, FTM_REPORT_BIT);
        } else if (event->status == FTM_STATUS_USER_TERM) {
            /* Do Nothing */
            ESP_LOGI(TAG_STA, "User terminated FTM procedure (Status - %d)", event->status);
        } else {
            ESP_LOGI(TAG_STA, "FTM procedure with Peer("MACSTR") failed! (Status - %d)",
                     MAC2STR(event->peer_mac), event->status);
            xEventGroupSetBits(s_ftm_event_group, FTM_FAILURE_BIT);
        }
    } else if (event_id == WIFI_EVENT_AP_START) {
        s_ap_started = true;
    } else if (event_id == WIFI_EVENT_AP_STOP) {
        s_ap_started = false;
    } else if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *event = (wifi_event_ap_staconnected_t *)event_data;
        wifi_sta_list_t sta_list = { 0 };

        if (esp_wifi_ap_get_sta_list(&sta_list) == ESP_OK) {
            for (int i = 0; i < sta_list.num; i++) {
                if (memcmp(sta_list.sta[i].mac, event->mac, ETH_ALEN) == 0) {
                    ESP_LOGI(TAG_AP, "Station "MACSTR" joined, FTM Initiator support: %s",
                             MAC2STR(event->mac), sta_list.sta[i].ftm_initiator ? "yes" : "no");
                    break;
                }
            }
        }
    }
}

static void ftm_print_report(void)
{
    int i;
    char *log = NULL;
    wifi_ftm_report_entry_t *ftm_report = NULL;
    wifi_ftm_vendor_data_t *vendor_data = NULL;

    if (s_ftm_report_num_entries == 0) {
        /* No FTM report entries, but a dialog_token 0 vendor IE (initial FTM
         * Response, and in a non-ASAP session the first measurement frame) can
         * still exist. Drain it so the driver does not hold the buffer. */
        if (s_report_vendor_ie) {
            esp_wifi_ftm_get_vendor_data(NULL, 0);
        }
        return;
    }

    if (!g_report_lvl) {
        /* No need to print, just free the internal FTM report and vendor data */
        esp_wifi_ftm_get_report(NULL, 0);
        if (s_report_vendor_ie) {
            esp_wifi_ftm_get_vendor_data(NULL, 0);
        }
        goto exit;
    }

    ftm_report = malloc(sizeof(wifi_ftm_report_entry_t) * s_ftm_report_num_entries);
    if (!ftm_report) {
        ESP_LOGE(TAG_STA, "Failed to alloc buffer for FTM report");
        esp_wifi_ftm_get_report(NULL, 0);
        if (s_report_vendor_ie) {
            esp_wifi_ftm_get_vendor_data(NULL, 0);
        }
        goto exit;
    }
    bzero(ftm_report, sizeof(wifi_ftm_report_entry_t) * s_ftm_report_num_entries);
    if (ESP_OK != esp_wifi_ftm_get_report(ftm_report, s_ftm_report_num_entries)) {
        ESP_LOGE(TAG_STA, "Could not get FTM report");
        esp_wifi_ftm_get_report(NULL, 0);
        if (s_report_vendor_ie) {
            esp_wifi_ftm_get_vendor_data(NULL, 0);
        }
        goto exit;
    }

    /* Vendor IE data is collected separately and packed (only entries whose FTM frame
     * actually carried a Vendor Specific IE). Match a nonzero dialog_token to dlog_token;
     * token 0 marks a frame with no measurement and may appear more than once.
     */
    if (s_report_vendor_ie && s_ftm_vendor_num_entries) {
        vendor_data = malloc(sizeof(wifi_ftm_vendor_data_t) * s_ftm_vendor_num_entries);
        if (!vendor_data) {
            ESP_LOGE(TAG_STA, "Failed to alloc buffer for vendor data");
            esp_wifi_ftm_get_vendor_data(NULL, 0);
        } else {
            bzero(vendor_data, sizeof(wifi_ftm_vendor_data_t) * s_ftm_vendor_num_entries);
            if (ESP_OK != esp_wifi_ftm_get_vendor_data(vendor_data, s_ftm_vendor_num_entries)) {
                ESP_LOGE(TAG_STA, "Could not get vendor data");
                esp_wifi_ftm_get_vendor_data(NULL, 0);
                free(vendor_data);
                vendor_data = NULL;
            }
        }
    }

    log = malloc(200);
    if (!log) {
        ESP_LOGE(TAG_STA, "Failed to alloc buffer for FTM report");
        goto exit;
    }

    bzero(log, 200);
    sprintf(log, "%s%s%s%s", g_report_lvl & BIT0 ? " Diag |":"", g_report_lvl & BIT1 ? "   RTT   |":"",
                 g_report_lvl & BIT2 ? "       T1       |       T2       |       T3       |       T4       |":"",
                 g_report_lvl & BIT3 ? "  RSSI  |":"");
    ESP_LOGI(TAG_STA, "FTM Report:");
    ESP_LOGI(TAG_STA, "|%s", log);
    for (i = 0; i < s_ftm_report_num_entries; i++) {
        char *log_ptr = log;

        bzero(log, 200);
        if (g_report_lvl & BIT0) {
            log_ptr += sprintf(log_ptr, "%6d|", ftm_report[i].dlog_token);
        }
        if (g_report_lvl & BIT1) {
            if (ftm_report[i].rtt == UINT32_MAX) {
                log_ptr += sprintf(log_ptr, " INVALID |");
            } else {
                log_ptr += sprintf(log_ptr, "%7" PRIu32 "  |", ftm_report[i].rtt);
            }
        }
        if (g_report_lvl & BIT2) {
            log_ptr += sprintf(log_ptr, "%14llu  |%14llu  |%14llu  |%14llu  |", ftm_report[i].t1,
                                        ftm_report[i].t2, ftm_report[i].t3, ftm_report[i].t4);
        }
        if (g_report_lvl & BIT3) {
            log_ptr += sprintf(log_ptr, "%6d  |", ftm_report[i].rssi);
        }
        ESP_LOGI(TAG_STA, "|%s", log);
    }

    /* Print captured Vendor Specific IEs separately. Entries are packed (only frames that
     * actually carried a Vendor Specific IE). A nonzero dialog_token pairs with the matching
     * dlog_token; token 0 entries describe frames with no measurement.
     */
    if ((g_report_lvl & BIT4) && vendor_data) {
        ESP_LOGI(TAG_STA, "FTM Vendor IE Data: %u entr%s captured (of %u report entries)",
                 s_ftm_vendor_num_entries, s_ftm_vendor_num_entries == 1 ? "y" : "ies",
                 s_ftm_report_num_entries);
        for (i = 0; i < s_ftm_vendor_num_entries; i++) {
            if (vendor_data[i].vendor_ie_len > 0) {
                ESP_LOGI(TAG_STA, "  dialog_token=%u, vendor_ie_len=%u:",
                         vendor_data[i].dialog_token, vendor_data[i].vendor_ie_len);
                ESP_LOG_BUFFER_HEX(TAG_STA, vendor_data[i].vendor_ie, vendor_data[i].vendor_ie_len);
            }
        }
    }

exit:
    if (log) {
        free(log);
    }
    if (ftm_report) {
        free(ftm_report);
    }
    if (vendor_data) {
        free(vendor_data);
    }
    s_ftm_report_num_entries = 0;
    s_ftm_vendor_num_entries = 0;
}

void initialise_wifi(void)
{
    esp_log_level_set("wifi", ESP_LOG_WARN);
    static bool initialized = false;

    if (initialized) {
        return;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    s_wifi_event_group = xEventGroupCreate();
    s_ftm_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK( esp_event_loop_create_default() );
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t instance_any_id;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &event_handler,
                                                        NULL,
                                                        &instance_any_id));

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM) );
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_NULL) );
    ESP_ERROR_CHECK(esp_wifi_start() );
    initialized = true;
}

esp_err_t wifi_add_mode(wifi_mode_t mode)
{
    wifi_mode_t cur_mode, new_mode = mode;

    if (esp_wifi_get_mode(&cur_mode)) {
        ESP_LOGE(TAG_STA, "Failed to get mode!");
        return ESP_FAIL;
    }

    if (mode == WIFI_MODE_STA) {
        if (cur_mode == WIFI_MODE_STA || cur_mode == WIFI_MODE_APSTA) {
            wifi_ap_record_t ap_info;
            esp_err_t ret = esp_wifi_sta_get_ap_info(&ap_info);
            if (ret == ESP_OK) {
                s_reconnect = false;
                xEventGroupClearBits(s_wifi_event_group, CONNECTED_BIT);
                ESP_ERROR_CHECK( esp_wifi_disconnect() );
            }
            return ESP_OK;
        } else if (cur_mode == WIFI_MODE_AP) {
            new_mode = WIFI_MODE_APSTA;
        } else {
            new_mode = WIFI_MODE_STA;
        }
    } else if (mode == WIFI_MODE_AP) {
        if (cur_mode == WIFI_MODE_AP || cur_mode == WIFI_MODE_APSTA) {
            /* Do nothing */
            return ESP_OK;
        } else if (cur_mode == WIFI_MODE_STA) {
            new_mode = WIFI_MODE_APSTA;
        } else {
            new_mode = WIFI_MODE_AP;
        }
    }

    ESP_ERROR_CHECK( esp_wifi_set_mode(new_mode) );
    return ESP_OK;
}

static bool wifi_cmd_sta_join(const char *ssid, const char *pass)
{

    if (ESP_OK != wifi_add_mode(WIFI_MODE_STA)) {
        return false;
    }

    wifi_config_t wifi_config = { 0 };
    strlcpy((char *) wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
    if (pass) {
        strlcpy((char *) wifi_config.sta.password, pass, sizeof(wifi_config.sta.password));
    }
    ESP_ERROR_CHECK( esp_wifi_set_config(WIFI_IF_STA, &wifi_config) );
    ESP_ERROR_CHECK( esp_wifi_connect() );
    s_reconnect = true;
    s_retry_num = 0;

    xEventGroupWaitBits(s_wifi_event_group, CONNECTED_BIT, pdTRUE, pdTRUE, 5000 / portTICK_PERIOD_MS);

    return true;
}

static int wifi_cmd_sta(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **) &sta_args);

    if (nerrors != 0) {
        arg_print_errors(stderr, sta_args.end, argv[0]);
        return 1;
    }
    if (sta_args.disconnect->count) {
        s_reconnect = false;
        wifi_ap_record_t ap_info;
        esp_err_t ret = esp_wifi_sta_get_ap_info(&ap_info);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG_STA, "Sta Already disconnected");
            return 0;
        }
        xEventGroupClearBits(s_wifi_event_group, CONNECTED_BIT);
        esp_wifi_disconnect();
        return 0;
    }

    ESP_LOGI(TAG_STA, "sta connecting to '%s'", sta_args.ssid->sval[0]);
    wifi_cmd_sta_join(sta_args.ssid->sval[0], sta_args.password->sval[0]);
    return 0;
}

static bool wifi_perform_scan(const char *ssid, bool internal)
{
    wifi_scan_config_t scan_config = { 0 };
    scan_config.ssid = (uint8_t *) ssid;
    wifi_mode_t mode;
    uint8_t i;

    ESP_ERROR_CHECK( esp_wifi_get_mode(&mode) );
    if ((mode != WIFI_MODE_STA) && (mode != WIFI_MODE_APSTA)) {
        if (ESP_OK != wifi_add_mode(WIFI_MODE_STA)) {
            return false;
        }
    }
    if (ESP_OK != esp_wifi_scan_start(&scan_config, true)) {
        ESP_LOGI(TAG_STA, "Failed to perform scan");
        return false;
    }

    esp_wifi_scan_get_ap_num(&g_scan_ap_num);
    if (g_scan_ap_num == 0) {
        ESP_LOGI(TAG_STA, "No matching AP found");
        return false;
    }

    if (g_ap_list_buffer) {
        free(g_ap_list_buffer);
    }
    g_ap_list_buffer = malloc(g_scan_ap_num * sizeof(wifi_ap_record_t));
    if (g_ap_list_buffer == NULL) {
        ESP_LOGE(TAG_STA, "Failed to malloc buffer to print scan results");
        esp_wifi_clear_ap_list();
        return false;
    }

    if (esp_wifi_scan_get_ap_records(&g_scan_ap_num, (wifi_ap_record_t *)g_ap_list_buffer) == ESP_OK) {
        if (!internal) {
            for (i = 0; i < g_scan_ap_num; i++) {
                ESP_LOGI(TAG_STA, "[%s][rssi=%d]""%s", g_ap_list_buffer[i].ssid, g_ap_list_buffer[i].rssi,
                         g_ap_list_buffer[i].ftm_responder ? "[FTM Responder]" : "");
            }
        }
    }

    ESP_LOGI(TAG_STA, "sta scan done");

    return true;
}

static int wifi_cmd_scan(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **) &scan_args);

    if (nerrors != 0) {
        arg_print_errors(stderr, scan_args.end, argv[0]);
        return 1;
    }

    ESP_LOGI(TAG_STA, "sta start to scan");
    if ( scan_args.ssid->count == 1 ) {
        wifi_perform_scan(scan_args.ssid->sval[0], false);
    } else {
        wifi_perform_scan(NULL, false);
    }
    return 0;
}

static bool wifi_cmd_ap_set(const char* ssid, const char* pass, uint8_t channel, uint8_t bw)
{
    s_reconnect = false;
    strlcpy((char*) g_ap_config.ap.ssid, ssid, MAX_SSID_LEN);
    if (pass) {
        if (strlen(pass) != 0 && strlen(pass) < 8) {
            s_reconnect = true;
            ESP_LOGE(TAG_AP, "password cannot be less than 8 characters long");
            return false;
        }
        strlcpy((char*) g_ap_config.ap.password, pass, MAX_PASSPHRASE_LEN);
    }
#if !CONFIG_SOC_WIFI_SUPPORT_5G
    if (!(channel >=1 && channel <= 14)) {
        ESP_LOGE(TAG_AP, "Channel cannot be %d!", channel);
        return false;
    }
#endif
    if (bw != 20 && bw != 40) {
        ESP_LOGE(TAG_AP, "Cannot set %d MHz bandwidth!", bw);
        return false;
    }

    if (ESP_OK != wifi_add_mode(WIFI_MODE_AP)) {
        return false;
    }
    wifi_bandwidths_t bws = {0};
    wifi_protocols_t proto = {0};
    if (channel <= 14) {
        if (bw == 40) {
            proto.ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N;
            proto.ghz_5g = 0;
            esp_wifi_set_protocols(WIFI_IF_AP, &proto);
            bws.ghz_2g = WIFI_BW40;
            esp_wifi_set_bandwidths(WIFI_IF_AP, &bws);
        } else {
            bws.ghz_2g = WIFI_BW20;
            esp_wifi_set_bandwidths(WIFI_IF_AP, &bws);
        }
    } else {
#if CONFIG_SOC_WIFI_SUPPORT_5G
        if (bw == 40) {
            proto.ghz_2g = 0;
            proto.ghz_5g = WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11A;
            esp_wifi_set_protocols(WIFI_IF_AP, &proto);
            bws.ghz_5g=WIFI_BW40;
            esp_wifi_set_bandwidths(WIFI_IF_AP, &bws);
        } else {
            proto.ghz_2g = 0;
            proto.ghz_5g = WIFI_PROTOCOL_11AC | WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11AX;
            esp_wifi_set_protocols(WIFI_IF_AP, &proto);
            bws.ghz_5g = WIFI_BW20;
            esp_wifi_set_bandwidths(WIFI_IF_AP, &bws);
        }
#endif
    }
    if (strlen(pass) == 0) {
        g_ap_config.ap.authmode = WIFI_AUTH_OPEN;
    }
    g_ap_config.ap.channel = channel;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &g_ap_config));
    ESP_LOGI(TAG_AP, "Starting SoftAP with FTM Responder support, SSID - %s, Password - %s, Primary Channel - %d, Bandwidth - %dMHz",
                        ap_args.ssid->sval[0], ap_args.password->sval[0], channel, bw);

    return true;
}

static int wifi_cmd_ap(int argc, char** argv)
{
    int nerrors = arg_parse(argc, argv, (void**) &ap_args);

    if (nerrors != 0) {
        arg_print_errors(stderr, ap_args.end, argv[0]);
        return 1;
    }

    if (!wifi_cmd_ap_set(ap_args.ssid->sval[0], ap_args.password->sval[0],
                                ap_args.channel->count != 0 ? ap_args.channel->ival[0] : DEFAULT_AP_CHANNEL,
                                ap_args.bandwidth->count != 0 ? ap_args.bandwidth->ival[0] : DEFAULT_AP_BANDWIDTH)) {
        ESP_LOGE(TAG_AP, "Failed to start SoftAP!");
        return 1;
    }

    return 0;
}

static int wifi_cmd_query(int argc, char **argv)
{
    wifi_config_t cfg;
    wifi_mode_t mode;
    wifi_ap_record_t ap_info;

    esp_wifi_get_mode(&mode);
    if (WIFI_MODE_AP == mode) {
        esp_wifi_get_config(WIFI_IF_AP, &cfg);
        ESP_LOGI(TAG_AP, "AP mode, %s %s", cfg.ap.ssid, cfg.ap.password);
    } else if (WIFI_MODE_STA == mode) {
        esp_err_t ret = esp_wifi_sta_get_ap_info(&ap_info);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG_STA, "sta mode, connected %s", ap_info.ssid);
        } else {
            ESP_LOGI(TAG_STA, "sta mode, disconnected");
        }
    } else if (WIFI_MODE_APSTA == mode) {
        ESP_LOGI(TAG_STA, "AP-Sta mode");
        esp_wifi_get_config(WIFI_IF_AP, &cfg);
        ESP_LOGI(TAG_AP, "AP mode, %s %s", cfg.ap.ssid, cfg.ap.password);
        esp_err_t ret = esp_wifi_sta_get_ap_info(&ap_info);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG_STA, "sta mode, connected %s", ap_info.ssid);
        } else {
            ESP_LOGI(TAG_STA, "sta mode, disconnected");
        }

    } else {
        ESP_LOGI(TAG_STA, "NULL mode");
        return 0;
    }

    return 0;
}

wifi_ap_record_t *find_ftm_responder_ap(const char *ssid)
{
    bool retry_scan = false;
    uint8_t i;

    if (!ssid)
        return NULL;

retry:
    if (!g_ap_list_buffer || (g_scan_ap_num == 0)) {
        ESP_LOGI(TAG_STA, "Scanning for %s", ssid);
        if (false == wifi_perform_scan(ssid, true)) {
            return NULL;
        }
    }

    for (i = 0; i < g_scan_ap_num; i++) {
        if (strcmp((const char *)g_ap_list_buffer[i].ssid, ssid) == 0)
            return &g_ap_list_buffer[i];
    }

    if (!retry_scan) {
        retry_scan = true;
        if (g_ap_list_buffer) {
            free(g_ap_list_buffer);
            g_ap_list_buffer = NULL;
        }
        goto retry;
    }

    ESP_LOGI(TAG_STA, "No matching AP found");

    return NULL;
}

static int wifi_cmd_ftm(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **) &ftm_args);
    wifi_ap_record_t *ap_record, ap_info;
    uint32_t wait_time_ms = DEFAULT_WAIT_TIME_MS;
    EventBits_t bits;

    wifi_ftm_initiator_cfg_t ftmi_cfg = {
        .frm_count = 32,
        .burst_period = 2,
        .report_vendor_ie = false,
#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
        .log_sync_intvl = -3,
#endif
    };

    if (nerrors != 0) {
        arg_print_errors(stderr, ftm_args.end, argv[0]);
        return 0;
    }

    if (ftm_args.initiator->count != 0 && ftm_args.responder->count != 0) {
        ESP_LOGE(TAG_STA, "Invalid FTM cmd argument");
        return 0;
    }

    if (ftm_args.responder->count != 0)
        goto ftm_responder;

    esp_err_t ret = esp_wifi_sta_get_ap_info(&ap_info);
    if (ret == ESP_OK && !ftm_args.ssid->count) {
        memcpy(ftmi_cfg.resp_mac, ap_info.bssid, ETH_ALEN);
        ftmi_cfg.channel = ap_info.primary;
        ftmi_cfg.secondary_chan = ap_info.second;
    } else if (ftm_args.ssid->count == 1) {
        ap_record = find_ftm_responder_ap(ftm_args.ssid->sval[0]);
        if (ap_record) {
            memcpy(ftmi_cfg.resp_mac, ap_record->bssid, 6);
            ftmi_cfg.channel = ap_record->primary;
            ftmi_cfg.secondary_chan = ap_record->second;
        } else {
            return 0;
        }
    } else {
        ESP_LOGE(TAG_STA, "Provide SSID of the AP in disconnected state!");
        return 0;
    }

    if (ftm_args.frm_count->count != 0) {
        int count = ftm_args.frm_count->ival[0];
#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
        bool ptp = (ftm_args.ptp->count != 0);
        if (count == 3 && ptp) {
            /* 3 is the PTP/802.1AS value (FTMs per burst = 3); allow only in PTP mode */
        } else if (count != 0 && count != 8 && count != 16 &&
            count != 24 && count != 32 && count != 64) {
            ESP_LOGE(TAG_STA, "Invalid Frame Count! Valid options are 0/8/16/24/32/64"
                     "%s", ptp ? " (or 3 with -P)" : "");
            return 0;
        }
#else
        if (count != 0 && count != 8 && count != 16 &&
            count != 24 && count != 32 && count != 64) {
            ESP_LOGE(TAG_STA, "Invalid Frame Count! Valid options are 0/8/16/24/32/64");
            return 0;
        }
#endif
        ftmi_cfg.frm_count = (uint8_t)count;
    }

    if (ftm_args.burst_period->count != 0) {
        if (ftm_args.burst_period->ival[0] >= 0 &&
                ftm_args.burst_period->ival[0] <= 100) {
            ftmi_cfg.burst_period = ftm_args.burst_period->ival[0];
        } else {
            ESP_LOGE(TAG_STA, "Invalid Burst Period! Valid range is 0-100");
            return 0;
        }
    }

    if (ftm_args.vendor_ie->count != 0) {
        ftmi_cfg.report_vendor_ie = true;
        s_report_vendor_ie = true;
        ESP_LOGI(TAG_STA, "Vendor IE capture enabled for FTM report entries");
    } else {
        s_report_vendor_ie = false;
    }

#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
    ftmi_cfg.ptp_compatible = (ftm_args.ptp->count != 0);

    if (ftm_args.log_sync_intvl->count != 0) {
        int log_sync_intvl = ftm_args.log_sync_intvl->ival[0];
        if (log_sync_intvl < -5 || log_sync_intvl > 24) {
            ESP_LOGE(TAG_STA, "Invalid Log Sync Interval! Valid range is -5..24");
            return 0;
        }
        ftmi_cfg.log_sync_intvl = (int8_t)log_sync_intvl;
    }
#endif

    {
        /* In PTP mode the request is fixed (single ASAP burst of 3 frames), so the generic
         * "Requesting FTM session" line adds no information and is suppressed. */
#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
        if (!ftmi_cfg.ptp_compatible)
#endif
        {
            ESP_LOGI(TAG_STA, "Requesting FTM session with Frm Count - %d, Burst Period - %dmSec (0: No Preference)",
                     ftmi_cfg.frm_count, ftmi_cfg.burst_period*100);
        }
    }

    esp_err_t ftm_ret = esp_wifi_ftm_initiate_session(&ftmi_cfg);
    if (ftm_ret != ESP_OK) {
        ESP_LOGE(TAG_STA, "Failed to start FTM session (0x%x)", ftm_ret);
        return 0;
    }

    if (ftmi_cfg.burst_period) {
        /* Wait at least double the duration of maximum FTM bursts */
        wait_time_ms = (ftmi_cfg.burst_period * 100) * (MAX_FTM_BURSTS * 2);
    }
    bits = xEventGroupWaitBits(s_ftm_event_group, FTM_REPORT_BIT | FTM_FAILURE_BIT,
                                           pdTRUE, pdFALSE, wait_time_ms / portTICK_PERIOD_MS);
    if (bits & FTM_REPORT_BIT) {
        /* Print detailed data from FTM session */
        ftm_print_report();
        ESP_LOGI(TAG_STA, "Burst params: asap=%d, burst_exponent=%u (%u bursts), ftms_per_burst=%u, "
                          "min_delta_ftm=%u (x100us), phy_ftm_comp=%" PRIu32 ", burst_duration=%" PRIu32 " us",
                 s_ftm_asap, s_ftm_burst_exponent, 1U << s_ftm_burst_exponent, s_ftm_ftms_per_burst,
                 s_ftm_min_delta_ftm, s_ftm_phy_ftm_comp, s_ftm_burst_duration_usec);
        ESP_LOGI(TAG_STA, "Estimated RTT - %" PRId32 " nSec, Estimated Distance - %" PRId32 ".%02" PRId32 " meters",
                          s_rtt_est, s_dist_est / 100, s_dist_est % 100);
    } else if (bits & FTM_FAILURE_BIT) {
        /* FTM Failure case: drain any partial report/vendor data before ending the session */
        ESP_LOGE(TAG_STA, "FTM procedure failed!");
        esp_wifi_ftm_get_report(NULL, 0);
        if (s_report_vendor_ie) {
            esp_wifi_ftm_get_vendor_data(NULL, 0);
        }
        esp_wifi_ftm_end_session();
    } else {
        /* Timeout, end session gracefully. Drain first so the driver does not hold
         * the report/vendor buffers across the next session. */
        ESP_LOGE(TAG_STA, "FTM procedure timed out!");
        esp_wifi_ftm_get_report(NULL, 0);
        if (s_report_vendor_ie) {
            esp_wifi_ftm_get_vendor_data(NULL, 0);
        }
        esp_wifi_ftm_end_session();
    }

    return 0;

ftm_responder:
    if (ftm_args.offset->count != 0) {
        int16_t offset_cm = ftm_args.offset->ival[0];

        esp_wifi_ftm_resp_set_offset(offset_cm);
    }

    if (ftm_args.unregister_vie->count != 0) {
        if (!s_vendor_ie_registered) {
            ESP_LOGW(TAG_AP, "FTM Responder callbacks not registered, nothing to unregister");
        } else {
            esp_err_t ret = esp_wifi_ftm_register_callbacks(NULL);
            if (ret == ESP_OK) {
                s_vendor_ie_registered = false;
                ESP_LOGI(TAG_AP, "Unregistered FTM Responder callbacks");
            } else {
                ESP_LOGE(TAG_AP, "Failed to unregister FTM Responder callbacks: 0x%x", ret);
            }
        }
        return 0;
    }

    if (ftm_args.vendor_ie->count != 0) {
        int vie_len_int = FTM_VENDOR_IE_DEFAULT_LEN;
        if (ftm_args.vie_len->count != 0) {
            vie_len_int = ftm_args.vie_len->ival[0];
        }
        if (vie_len_int < WIFI_FTM_VENDOR_IE_MIN_LEN ||
            vie_len_int > WIFI_FTM_VENDOR_IE_MAX_LEN) {
            ESP_LOGE(TAG_AP, "Invalid Vendor IE length %d! Valid range %u..%u",
                     vie_len_int, WIFI_FTM_VENDOR_IE_MIN_LEN, WIFI_FTM_VENDOR_IE_MAX_LEN);
            return 0;
        }
        uint16_t ie_len = (uint16_t)vie_len_int;
        if (!s_ap_started) {
            ESP_LOGE(TAG_AP, "Start the SoftAP first with 'ap' command");
            return 0;
        }
        bool initial_only = (ftm_args.initial_only->count != 0);
        wifi_ftm_resp_cb_config_t cfg = {
            .req_cb = ftm_req_cb,
            .vendor_ie_cb = ftm_vendor_ie_cb,
            .vendor_ie_oui = { FTM_VENDOR_OUI_0, FTM_VENDOR_OUI_1, FTM_VENDOR_OUI_2 },
            .vendor_ie_len = ie_len,
            .vendor_ie_initial_frame_only = initial_only,
        };
        esp_err_t ret = esp_wifi_ftm_register_callbacks(&cfg);
        if (ret == ESP_OK) {
            s_vendor_ie_registered = true;
            ESP_LOGI(TAG_AP, "Registered FTM Responder callbacks, ie_len=%u, initial_frame_only=%d",
                     ie_len, initial_only);
        } else {
            ESP_LOGE(TAG_AP, "Failed to register FTM Responder callbacks: 0x%x", ret);
        }
        return 0;
    }

    if (ftm_args.enable->count != 0) {
        if (!s_ap_started) {
            ESP_LOGE(TAG_AP, "Start the SoftAP first with 'ap' command");
            return 0;
        }
        g_ap_config.ap.ftm_responder = true;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &g_ap_config));
        ESP_LOGI(TAG_AP, "Re-starting SoftAP with FTM Responder enabled");

        return 0;
    }

    if (ftm_args.disable->count != 0) {
        if (!s_ap_started) {
            ESP_LOGE(TAG_AP, "Start the SoftAP first with 'ap' command");
            return 0;
        }
        g_ap_config.ap.ftm_responder = false;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &g_ap_config));
        ESP_LOGI(TAG_AP, "Re-starting SoftAP with FTM Responder disabled");
    }

    return 0;
}

void register_wifi(void)
{
    sta_args.ssid = arg_str0(NULL, NULL, "<ssid>", "SSID of AP");
    sta_args.password = arg_str0(NULL, NULL, "<pass>", "password of AP");
    sta_args.disconnect = arg_lit0("d", "disconnect", "Disconnect from the connected AP");
    sta_args.end = arg_end(2);

    const esp_console_cmd_t sta_cmd = {
        .command = "sta",
        .help = "WiFi is station mode, join specified soft-AP",
        .hint = NULL,
        .func = &wifi_cmd_sta,
        .argtable = &sta_args
    };

    ESP_ERROR_CHECK( esp_console_cmd_register(&sta_cmd) );

    ap_args.ssid = arg_str0(NULL, NULL, "<ssid>", "SSID of AP");
    ap_args.password = arg_str0(NULL, NULL, "<pass>", "password of AP");
    ap_args.channel = arg_int0("c", "channel", "<1-11>", "Primary channel of AP");
    ap_args.bandwidth = arg_int0("b", "bandwidth", "<20/40>", "Channel bandwidth");
    ap_args.end = arg_end(2);

    const esp_console_cmd_t ap_cmd = {
        .command = "ap",
        .help = "AP mode, configure ssid and password",
        .hint = NULL,
        .func = &wifi_cmd_ap,
        .argtable = &ap_args
    };

    ESP_ERROR_CHECK( esp_console_cmd_register(&ap_cmd) );

    scan_args.ssid = arg_str0(NULL, NULL, "<ssid>", "SSID of AP want to be scanned");
    scan_args.end = arg_end(1);

    const esp_console_cmd_t scan_cmd = {
        .command = "scan",
        .help = "WiFi is station mode, start scan ap",
        .hint = NULL,
        .func = &wifi_cmd_scan,
        .argtable = &scan_args
    };

    ESP_ERROR_CHECK( esp_console_cmd_register(&scan_cmd) );

    const esp_console_cmd_t query_cmd = {
        .command = "query",
        .help = "query WiFi info",
        .hint = NULL,
        .func = &wifi_cmd_query,
    };
    ESP_ERROR_CHECK( esp_console_cmd_register(&query_cmd) );

    /* FTM Initiator commands */
    ftm_args.initiator = arg_lit0("I", "ftm_initiator", "FTM Initiator mode");
    ftm_args.ssid = arg_str0("s", "ssid", "SSID", "SSID of AP");
    ftm_args.frm_count = arg_int0("c", "frm_count",
#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
            "<0/3/8/16/24/32/64>",
            "FTM frames to be exchanged (0: No preference, 3: only with -P)");
#else
            "<0/8/16/24/32/64>",
            "FTM frames to be exchanged (0: No preference)");
#endif
    ftm_args.burst_period = arg_int0("p", "burst_period", "<0-100 (x 100 mSec)>", "Periodicity of FTM bursts in 100's of milliseconds (0: No preference)");
    ftm_args.vendor_ie = arg_lit0("V", "vendor_ie", "Initiator: collect Vendor Specific IEs for retrieval via esp_wifi_ftm_get_vendor_data()");
#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
    ftm_args.ptp = arg_lit0("P", "ptp", "Initiator: request one PTP compatible ASAP burst of 3 FTM frames");
    ftm_args.log_sync_intvl = arg_int0("l", "log_sync_intvl", "<-5..24>", "PTP sync interval as log2 seconds: -5=16ms, -4=32ms, -3=64ms(default), -2 and above=128ms");
#endif
    /* FTM Responder commands */
    ftm_args.responder = arg_lit0("R", "ftm_responder", "FTM Responder mode");
    ftm_args.enable = arg_lit0("e", "enable", "Restart SoftAP with FTM enabled");
    ftm_args.disable = arg_lit0("d", "disable", "Restart SoftAP with FTM disabled");
    ftm_args.offset = arg_int0("o", "offset", "Offset in cm", "T1 offset in cm for FTM Responder");
    ftm_args.vie_len = arg_int0("L", "vie_len", "<len>", "Responder: fixed Vendor Specific IE length to register (default 80)");
    ftm_args.initial_only = arg_lit0("F", "initial_only", "Responder: attach the IE only to the first FTM Response frame (default: every frame)");
    ftm_args.unregister_vie = arg_lit0("X", "unregister_vie", "Responder: unregister the Vendor Specific IE callback");
    ftm_args.end = arg_end(1);

    const esp_console_cmd_t ftm_cmd = {
        .command = "ftm",
        .help = "FTM command",
        .hint = NULL,
        .func = &wifi_cmd_ftm,
        .argtable = &ftm_args
    };

    ESP_ERROR_CHECK( esp_console_cmd_register(&ftm_cmd) );
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK( ret );

    initialise_wifi();

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();

    repl_config.prompt = "ftm>";

#if defined(CONFIG_ESP_CONSOLE_UART_DEFAULT) || defined(CONFIG_ESP_CONSOLE_UART_CUSTOM)
    esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uart_config, &repl_config, &repl));

#elif defined(CONFIG_ESP_CONSOLE_USB_CDC)
    esp_console_dev_usb_cdc_config_t hw_config = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_cdc(&hw_config, &repl_config, &repl));

#elif defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
    esp_console_dev_usb_serial_jtag_config_t hw_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&hw_config, &repl_config, &repl));
#else
#error Unsupported console type
#endif

    /* Register commands */
    register_system();
    register_wifi();

    printf("\n ===============================================================\n");
    printf(" |                  Steps to test FTM Initiator                 |\n");
    printf(" |                                                              |\n");
    printf(" |  1. Use 'scan' command to scan AP's. In results, check AP's  |\n");
    printf(" |     with tag '[FTM Responder]' for supported AP's            |\n");
    printf(" |  2. Optionally connect to the AP with 'sta <SSID> <password>'|\n");
    printf(" |  3. Initiate FTM with 'ftm -I -s <SSID>'                     |\n");
    printf(" |  4. Add -V to capture Vendor Specific IEs for retrieval        |\n");
#if CONFIG_ESP_WIFI_ENABLE_FTM_PTP_COMPAT_MODE
    printf(" |  5. Add -P to request a PTP compatible burst                  |\n");
    printf(" |  6. Add -l <val> for PTP sync interval (-5..24, default -3)  |\n");
#endif
    printf(" |______________________________________________________________|\n");
    printf(" |                  Steps to test FTM Responder                 |\n");
    printf(" |                                                              |\n");
    printf(" |  1. Start SoftAP with command 'ap <SSID> <password>'         |\n");
    printf(" |  2. Optionally add '-c <ch>' to set channel, '-b 40' for 40M |\n");
    printf(" |  3. Register Vendor IE callback: 'ftm -R -V [-L <len>] [-F]'|\n");
    printf(" |  4. Unregister with 'ftm -R -X'                              |\n");
    printf(" |  5. Use 'help' for detailed information for all parameters   |\n");
    printf(" ================================================================\n\n");

    // start console REPL
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
