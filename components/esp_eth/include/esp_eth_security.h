/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_eth_driver.h"
#include "esp_event.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 802.1X port authorization state
 *
 * Controls whether non-EAPOL traffic is allowed through the Ethernet port.
 * Used by the security layer to gate data-plane traffic.
 */
typedef enum {
    ESP_ETH_PORT_AUTH_DISABLED = 0,       /*!< Security control is inactive */
    ESP_ETH_PORT_AUTH_UNAUTHORIZED = 1,   /*!< Port blocked, only EAPOL frames allowed */
    ESP_ETH_PORT_AUTH_AUTHENTICATING = 2, /*!< Authentication in progress */
    ESP_ETH_PORT_AUTH_AUTHORIZED = 3,     /*!< Controlled-port authorization granted; READY may still be false while required MACsec state converges */
} esp_eth_port_auth_state_t;

#if CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE

/**
 * @brief Ethernet security application event base
 *
 * @note This API is experimental and may change in future ESP-IDF releases.
 * Enable CONFIG_IDF_EXPERIMENTAL_FEATURES to use it.
 *
 * ETH_EVENT is reserved for physical Ethernet lifecycle/link events. Security
 * authentication/readiness notifications are published on this independent
 * event base.
 */
ESP_EVENT_DECLARE_BASE(ETH_SECURITY_EVENT);

/**
 * @brief Ethernet security application events
 *
 * Delivery is retried if the application event queue is temporarily full.
 * Multiple undelivered transitions may coalesce to the newest state snapshot;
 * applications should use the session status APIs when they require the
 * authoritative current state.
 *
 * Event data is copied into the event loop queue. A successfully queued event
 * can therefore be delivered after its originating session has been deleted.
 * Applications that retain or recreate sessions must compare @c session_id and
 * ignore events belonging to an older session lifetime. In particular,
 * @c eth_handle is only an identity snapshot in a stale event; it must not be
 * passed to Ethernet APIs unless the application independently knows that the
 * physical driver is still installed.
 */
typedef enum {
    ESP_ETH_SECURITY_EVENT_AUTH_START = 0,      /*!< EAP authentication/re-authentication started */
    ESP_ETH_SECURITY_EVENT_AUTH_SUCCESS = 1,    /*!< EAP authentication succeeded; data may still be blocked until READY */
    ESP_ETH_SECURITY_EVENT_AUTH_FAILURE = 2,    /*!< EAP authentication failed and authorization is withdrawn */
    ESP_ETH_SECURITY_EVENT_SESSION_FAILURE = 3, /*!< The configured security chain failed outside a terminal EAP authentication result */
    ESP_ETH_SECURITY_EVENT_READY = 4,           /*!< Complete configured security chain is usable; secured netifs may carry data */
    ESP_ETH_SECURITY_EVENT_UNREADY = 5,         /*!< Complete configured security chain is no longer usable; secured data is blocked */
} esp_eth_security_event_t;

/**
 * @brief Payload for ETH_SECURITY_EVENT
 */
typedef struct {
    esp_eth_handle_t eth_handle;                 /*!< Physical interface identity; see stale-event lifetime note above */
    uint64_t session_id;                         /*!< Non-zero identifier for the originating session lifetime */
    esp_eth_port_auth_state_t port_auth_state;   /*!< Current controlled-port state; READY is the network-usability decision */
    bool ready;                                  /*!< Derived network security readiness */
    esp_err_t reason;                            /*!< ESP_OK or reason associated with transition */
} esp_eth_security_event_data_t;

#endif /* CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE */

#ifdef __cplusplus
}
#endif
