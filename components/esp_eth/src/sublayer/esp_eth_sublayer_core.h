/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_eth_driver.h"
#include "esp_eth_sublayer.h"
#include "esp_eth_sublayer_vlan.h"
#include "esp_eth_spec.h"

/* Keep the transform budget compatible with IPv6-capable network stacks
 * without depending on a particular ESP-NETIF stack implementation. */
#define ESP_ETH_SUBLAYER_MIN_NETIF_MTU          1280U
#define ESP_ETH_SUBLAYER_MAX_NETIF_MTU_OVERHEAD (ETH_MAX_PAYLOAD_LEN - ESP_ETH_SUBLAYER_MIN_NETIF_MTU)

#if CONFIG_ETH_SUBLAYER_SWITCH_SUPPORT
#include "esp_eth_sublayer_switch.h"
#endif

/**
 * @brief Find a VLAN entry by VID in the sublayer's child list.
 *
 * @param sub The sublayer handle.
 * @param vlan_id The VLAN ID to find.
 * @return The VLAN child if found, NULL otherwise.
 */
esp_eth_sublayer_vlan_t *eth_sublayer_find_vlan_by_vid(esp_eth_sublayer_handle_t sub, uint16_t vlan_id);

/**
 * @brief Insert a VLAN child into the sublayer's child list.
 */
esp_err_t eth_sublayer_insert_vlan(esp_eth_sublayer_handle_t sub, esp_eth_sublayer_vlan_t *vlan);

/**
 * @brief Remove a VLAN child from the sublayer's child list.
 *
 * @param sub The sublayer handle.
 * @param vlan The VLAN child to remove.
 * @return ESP_OK if found and removed, ESP_ERR_NOT_FOUND otherwise.
 */
esp_err_t eth_sublayer_remove_vlan(esp_eth_sublayer_handle_t sub, esp_eth_sublayer_vlan_t *vlan);

/**
 * @brief Get the MAC address from the underlying Ethernet driver.
 *
 * @param sublayer The sublayer handle.
 * @param mac_addr The MAC address to get.
 * @return ESP_OK if the MAC address is got, ESP_ERR_INVALID_ARG if the sublayer is NULL, ESP_ERR_INVALID_ARG if the MAC address is NULL.
 */
 esp_err_t eth_sublayer_get_mac_addr(esp_eth_sublayer_handle_t sublayer, uint8_t *mac_addr);

/**
 * @brief Set the MAC filter through the sublayer.
 *
 * @param sub The sublayer handle.
 * @param eth_mac The MAC address.
 * @param mac_len The length of the MAC address (must be 6).
 * @param add Whether to add or remove the MAC address.
 * @return ESP_OK if the MAC filter is set, ESP_ERR_INVALID_ARG if the sublayer is NULL, ESP_ERR_INVALID_ARG if the MAC address is NULL, ESP_ERR_INVALID_ARG if the MAC address length is not 6, ESP_ERR_INVALID_ARG if the add flag is not true or false.
 */
 esp_err_t eth_sublayer_set_mac_filter(esp_eth_sublayer_handle_t sub, const uint8_t *eth_mac, size_t mac_len, bool add);

/**
 * @brief Get additional transformed-frame overhead reserved from child MTU.
 */
uint16_t eth_sublayer_get_netif_mtu_overhead(esp_eth_sublayer_handle_t sublayer);

/**
 * @brief Hooks and gate events installed on an existing sublayer by its single
 *        hook owner (for example the Ethernet security session).
 */
typedef struct {
    esp_eth_sublayer_event_t connect_confirm_event;  /*!< See esp_eth_sublayer_config_t::connect_confirm_event */
    esp_eth_sublayer_event_t disconnect_trigger_event; /*!< See esp_eth_sublayer_config_t::disconnect_trigger_event */
    esp_eth_sublayer_tx_hook_t tx_hook;              /*!< See esp_eth_sublayer_config_t::tx_hook */
    esp_eth_sublayer_post_tx_hook_t post_tx_hook;    /*!< See esp_eth_sublayer_config_t::post_tx_hook */
    esp_eth_sublayer_rx_hook_t rx_hook;              /*!< See esp_eth_sublayer_config_t::rx_hook */
    void *hook_ctx;                                  /*!< Hook owner identity; required, used again on uninstall */
    uint16_t netif_mtu_overhead;                     /*!< See esp_eth_sublayer_config_t::netif_mtu_overhead */
} eth_sublayer_hooks_t;

/**
 * @brief Install hooks and gate events on a sublayer created without them.
 *
 * A sublayer has at most one hook owner: this fails with ESP_ERR_INVALID_STATE
 * if hooks or gate events are already present, whether they came from
 * esp_eth_sublayer_config_t or from an earlier install. Call only while the
 * underlying Ethernet driver is stopped: the RX path reads the hooks without a
 * lock. The sublayer keeps the larger of its current and the requested MTU
 * overhead; it is applied to child netifs on the next Ethernet START and on
 * every IP_EVENT_ETH_GOT_IP.
 */
esp_err_t eth_sublayer_install_hooks(esp_eth_sublayer_handle_t sublayer, const eth_sublayer_hooks_t *hooks);

/**
 * @brief Remove hooks and gate events installed by eth_sublayer_install_hooks().
 *
 * @p hook_ctx must match the installed owner. Call only while the underlying
 * Ethernet driver is stopped. The MTU overhead the sublayer had before the
 * install is restored; child netif MTUs are not raised back.
 */
esp_err_t eth_sublayer_uninstall_hooks(esp_eth_sublayer_handle_t sublayer, void *hook_ctx);

/**
 * @brief Verify the hook/gate identity copied into a concrete sublayer.
 *
 * Used by the Ethernet security owner to prove attach() refers to the exact
 * sublayer created from its bound configuration, not merely another sublayer
 * on the same physical driver.
 */
bool eth_sublayer_binding_matches(esp_eth_sublayer_handle_t sublayer,
                                  esp_eth_sublayer_rx_hook_t rx_hook,
                                  esp_eth_sublayer_tx_hook_t tx_hook,
                                  esp_eth_sublayer_post_tx_hook_t post_tx_hook,
                                  void *hook_ctx,
                                  esp_event_base_t connect_base, int32_t connect_id,
                                  esp_event_base_t disconnect_base, int32_t disconnect_id);

/**
 * @brief Transmit a frame through the sublayer.
 *
 * @param sub The sublayer handle.
 * @param tx_bufs The buffer descriptor set.
 * @param eb The extended buffer (may hold additional metadata like time stamp).
 * @param port The port number.
 * @return ESP_OK if the frame is transmitted, ESP_ERR_INVALID_ARG if the sublayer is NULL, ESP_ERR_INVALID_ARG if the buffer descriptors are NULL, ESP_ERR_INVALID_ARG if the event base is NULL.
 */
esp_err_t eth_sublayer_transmit(esp_eth_sublayer_handle_t sub, esp_eth_sublayer_tx_bufs_t *tx_bufs, void *eb, int32_t port);


/**
 * @brief Free a buffer from the sublayer.
 *
 * @param sub The sublayer handle.
 * @param buffer The buffer to free.
 * @return void
 */
void eth_sublayer_buf_free(esp_eth_sublayer_handle_t sub, void *buffer);

#if CONFIG_ETH_MACSEC_TEST_ENABLE
/**
 * @brief Test-only access to the internal RX entry point.
 */
esp_err_t eth_sublayer_input(esp_eth_handle_t eth_handle, uint8_t *buffer,
                             uint32_t length, void *priv, void *info);
#endif

#if CONFIG_ETH_SUBLAYER_SWITCH_SUPPORT
/**
 * @brief Attach the single integrated switch instance to the sublayer.
 *
 * @param sub The sublayer handle.
 * @param sw The switch instance.
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE if a switch is already attached, ESP_ERR_INVALID_ARG on bad args.
 */
esp_err_t eth_sublayer_set_switch(esp_eth_sublayer_handle_t sub, esp_eth_sublayer_switch_t *sw);

/**
 * @brief Get the single integrated switch instance attached to the sublayer.
 *
 * @param sub The sublayer handle.
 * @return The switch instance if found, NULL otherwise.
 */
esp_eth_sublayer_switch_t *eth_sublayer_get_switch(esp_eth_sublayer_handle_t sub);

/**
 * @brief Detach the integrated switch instance from the sublayer.
 *
 * @param sub The sublayer handle.
 * @param sw The switch instance.
 * @return ESP_OK if detached, ESP_ERR_NOT_FOUND if not attached to this sublayer, ESP_ERR_INVALID_ARG on bad args.
 */
esp_err_t eth_sublayer_remove_switch(esp_eth_sublayer_handle_t sub, esp_eth_sublayer_switch_t *sw);
#endif // CONFIG_ETH_SUBLAYER_SWITCH_SUPPORT
