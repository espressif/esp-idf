/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_wifi_types.h"
#include "utils/common.h"
#include <sys/time.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SUPPLICANT_CANDIDATE_LIST_EXPIRY 10

/* Global Roaming Configuration */
#define ROAMING_BACKOFF_TIME CONFIG_ESP_WIFI_ROAMING_BACKOFF_TIME

/* Low RSSI based roaming configuration */
#ifndef CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_ROAMING
#define CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_ROAMING 0
#endif
#define LOW_RSSI_ROAMING_ENABLED CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_ROAMING
#if LOW_RSSI_ROAMING_ENABLED
#define ROAMING_LOW_RSSI_THRESHOLD CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_THRESHOLD
#define RSSI_THRESHOLD_REDUCTION_OFFSET CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_OFFSET
#define LOW_RSSI_ROAM_DIFF CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_ROAM_DIFF
#ifdef CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_THRESHOLD_RESET_SEC
#define LOW_RSSI_THRESHOLD_RESET_SEC CONFIG_ESP_WIFI_ROAMING_LOW_RSSI_THRESHOLD_RESET_SEC
#else
#define LOW_RSSI_THRESHOLD_RESET_SEC 0
#endif
#else /* !LOW_RSSI_ROAMING_ENABLED */
#define LOW_RSSI_THRESHOLD_RESET_SEC 0
#endif /* LOW_RSSI_ROAMING_ENABLED */

/* Periodic Scan based Roaming configuration */
#ifndef CONFIG_ESP_WIFI_ROAMING_PERIODIC_SCAN_MONITOR
#define CONFIG_ESP_WIFI_ROAMING_PERIODIC_SCAN_MONITOR 0
#endif
#define PERIODIC_SCAN_MONITORING CONFIG_ESP_WIFI_ROAMING_PERIODIC_SCAN_MONITOR
#if PERIODIC_SCAN_MONITORING
#define SCAN_MONITOR_INTERVAL CONFIG_ESP_WIFI_ROAMING_SCAN_MONITOR_INTERVAL
#define SCAN_MONITOR_RSSI_THRESHOLD CONFIG_ESP_WIFI_ROAMING_PERIODIC_SCAN_THRESHOLD
#define SCAN_ROAM_RSSI_DIFF CONFIG_ESP_WIFI_ROAMING_SCAN_ROAM_RSSI_DIFF
#endif /* PERIODIC_SCAN_MONITORING */

#ifdef CONFIG_ESP_WIFI_ROAMING_PERIODIC_RSSI_MONITOR
#define CONNECTED_AP_RSSI_LOG_ENABLED CONFIG_ESP_WIFI_ROAMING_PERIODIC_RSSI_MONITOR
#else
#define CONNECTED_AP_RSSI_LOG_ENABLED 0
#endif

/* Scan configuration */
#define SCAN_TIME_MIN_DURATION CONFIG_ESP_WIFI_ROAMING_SCAN_MIN_SCAN_TIME
#define SCAN_TIME_MAX_DURATION CONFIG_ESP_WIFI_ROAMING_SCAN_MAX_SCAN_TIME
#define HOME_CHANNEL_DWELL_TIME CONFIG_ESP_WIFI_ROAMING_HOME_CHANNEL_DWELL_TIME
#define SCAN_PREFERRED_CHAN_LIST CONFIG_ESP_WIFI_ROAMING_SCAN_CHAN_LIST
#define DEFAULT_PREFERRED_SCAN_CHAN_LIST "None"
#define SCAN_RESULTS_USABILITY_WINDOW CONFIG_ESP_WIFI_ROAMING_SCAN_EXPIRY_WINDOW
#ifdef CONFIG_ESP_WIFI_ROAMING_RRM_CHANNEL_CACHE_EXPIRY_WINDOW
#define RRM_CHANNEL_CACHE_USABILITY_WINDOW CONFIG_ESP_WIFI_ROAMING_RRM_CHANNEL_CACHE_EXPIRY_WINDOW
#else
#define RRM_CHANNEL_CACHE_USABILITY_WINDOW 10
#endif
#define MAX_CANDIDATE_COUNT CONFIG_ESP_WIFI_ROAMING_MAX_CANDIDATES

/* Legacy roaming configuration */
#ifdef CONFIG_ESP_WIFI_ROAMING_LEGACY_ROAMING
#define LEGACY_ROAM_ENABLED CONFIG_ESP_WIFI_ROAMING_LEGACY_ROAMING
#else
#define LEGACY_ROAM_ENABLED 0
#endif

#ifdef CONFIG_ESP_WIFI_NETWORK_ASSISTED_ROAMING_RETRY_COUNT
#define BSS_TM_RETRY_COUNT CONFIG_ESP_WIFI_NETWORK_ASSISTED_ROAMING_RETRY_COUNT
#else
#define BSS_TM_RETRY_COUNT 0
#endif

/* Network Assisted Roaming */
#ifdef CONFIG_ESP_WIFI_ROAMING_NETWORK_ASSISTED_ROAM
#define NETWORK_ASSISTED_ROAMING_ENABLED CONFIG_ESP_WIFI_ROAMING_NETWORK_ASSISTED_ROAM
#else
#define NETWORK_ASSISTED_ROAMING_ENABLED 0
#endif

/* 802.11k assisted roaming */
#ifdef CONFIG_ESP_WIFI_ROAMING_11K_ASSISTED_ROAM
#define RRM_ASSISTED_ROAMING_ENABLED CONFIG_ESP_WIFI_ROAMING_11K_ASSISTED_ROAM
#else
#define RRM_ASSISTED_ROAMING_ENABLED 0
#endif

#ifdef CONFIG_ESP_WIFI_ROAMING_11K_RETRY_COUNT
#define RRM_ROAM_RETRY_COUNT CONFIG_ESP_WIFI_ROAMING_11K_RETRY_COUNT
#else
#define RRM_ROAM_RETRY_COUNT 0
#endif

#define RRM_NEIGHBOR_REPORT_TIMEOUT_SEC 1

/* Periodic RRM configuration */
#ifdef CONFIG_ESP_WIFI_ROAMING_PERIODIC_RRM_MONITORING
#define PERIODIC_RRM_MONITORING CONFIG_ESP_WIFI_ROAMING_PERIODIC_RRM_MONITORING
#else
#define PERIODIC_RRM_MONITORING 0
#endif
#if PERIODIC_RRM_MONITORING
#define RRM_MONITOR_TIME CONFIG_ESP_WIFI_ROAMING_RRM_MONITOR_TIME
#define RRM_MONITOR_RSSI_THRESHOLD CONFIG_ESP_WIFI_ROAMING_RRM_MONITOR_THRESHOLD
#else
#define RRM_MONITOR_TIME 232
#define RRM_MONITOR_RSSI_THRESHOLD -100
#endif /*PERIODIC_RRM_MONITORING*/

/* Neighbor report list/event support for periodic RRM and/or 11k roam */
#define RRM_NEIGHBOR_LIST_SUPPORT (PERIODIC_RRM_MONITORING || RRM_ASSISTED_ROAMING_ENABLED)

/* Fast connect: remember the AP, connect to it directly, fall back to every channel */
#ifdef CONFIG_ESP_WIFI_ROAMING_FAST_CONNECT
#define FAST_CONNECT_ENABLED CONFIG_ESP_WIFI_ROAMING_FAST_CONNECT
#else
#define FAST_CONNECT_ENABLED 0
#endif

#define MAX_SCAN_CHAN_LIST_COUNT 14

#define MAX_NEIGHBOR_LEN 512

struct scanned_ap_info {
    uint16_t current_count;
    struct timeval time;
    wifi_ap_record_t ap_records[MAX_CANDIDATE_COUNT];
};
struct cand_bss {
    uint8_t channel;
    uint8_t bssid[ETH_ALEN];
};

struct roam_bss_info {
    wifi_ap_record_t ap;
    bool btm_support;
    bool rrm_support;
};

struct roaming_app {
    struct roam_config config;
    bool app_active;
    bool scan_ongoing;
    bool sta_connected;
    bool connect_hint_active;
    bool fast_connect_off_pending; /* fast connect asked off, record not yet forgotten (roaming_app.c, "Tasks") */
    int8_t current_rssi_threshold;
    char *btm_neighbor_list;
    struct timeval last_roam_attempt_time;
    struct timeval last_roam_success_time;
    struct scanned_ap_info scanned_aps;
    struct roam_bss_info current_bss;

#if LOW_RSSI_ROAMING_ENABLED
    int8_t current_low_rssi_threshold;
    bool low_rssi_suppressed;
#endif
#if NETWORK_ASSISTED_ROAMING_ENABLED
    uint8_t btm_attempt;
#endif
#if LEGACY_ROAM_ENABLED
    bool force_roam_ongoing;
#endif
#if PERIODIC_RRM_MONITORING
    bool periodic_rrm_active;
#endif
#if RRM_NEIGHBOR_LIST_SUPPORT
    bool rrm_request_active;
#endif
#if PERIODIC_SCAN_MONITORING
    bool periodic_scan_active;
#endif
#if CONNECTED_AP_RSSI_LOG_ENABLED
    bool periodic_rssi_active;
#endif
#if CONFIG_ESP_WIFI_ROAMING_BSSID_BLACKLIST
    struct blacklist_entry {
        uint8_t bssid[ETH_ALEN];
        bool manual;
#if CONFIG_ESP_WIFI_ROAMING_AUTO_BLACKLISTING
        uint8_t failures;
#endif
        struct timeval timestamp;
    } bssid_blacklist[CONFIG_ESP_WIFI_ROAMING_MAX_CANDIDATES];
    uint8_t bssid_blacklist_count;
#endif
    bool allow_reconnect;
    struct cand_bss *pending_roam_bss;
    wifi_scan_channel_bitmap_t rrm_channel_bitmap;
    bool rrm_channels_valid;
    struct timeval rrm_channels_time;
#if RRM_ASSISTED_ROAMING_ENABLED
    uint8_t rrm_attempt;
    bool rrm_roam_pending;
    bool rrm_scan_active;
    bool rrm_roam_exhausted;
    wifi_scan_channel_bitmap_t saved_scan_channel_bitmap;
    uint8_t saved_scan_channel;
#endif
};

#ifdef __cplusplus
}
#endif
