/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "sdkconfig.h"

/**
 * @file esp_private/esp_eth_security_internal.h
 * @brief Internal security layer API — used by wpa_supplicant and netif glue.
 *
 * NOT part of the public API. Subject to change without notice.
 * Applications should use esp_eth_security_session.h from the
 * esp_eth_security component instead of owning this context directly.
 */

#include "esp_eth_security.h"
#include "esp_eth_driver.h"
#if CONFIG_ETH_MACSEC_ENABLE
#include "esp_eth_macsec.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct esp_eth_security_ctx_s esp_eth_security_ctx_t;

#define ESP_ETH_SECURITY_EAPOL_ETHERTYPE 0x888E

typedef enum {
    ESP_ETH_MACSEC_VALIDATE_STRICT = 0,
    ESP_ETH_MACSEC_VALIDATE_CHECKED,
    ESP_ETH_MACSEC_VALIDATE_DISABLED,
} esp_eth_macsec_validate_t;

/**
 * @brief Low-level security implementation configuration
 *
 * The application-facing source of truth is esp_eth_security_session_config_t.
 * This structure exists only for the session implementation to instantiate the
 * esp_eth-side datapath/gate object.
 */
typedef struct {
    uint64_t session_id;
    bool enable_eap;
    bool enable_mka;
    bool macsec_integrity_only;
    bool eap_auto_start;
} esp_eth_security_config_t;

esp_err_t esp_eth_security_init(esp_eth_handle_t eth_handle,
                                const esp_eth_security_config_t *config,
                                esp_eth_security_ctx_t **out_ctx);
esp_err_t esp_eth_security_deinit(esp_eth_security_ctx_t *ctx);

/**
 * @brief Terminally unregister physical ETH_EVENT handlers and drain callbacks
 *
 * The unified session keeps these handlers alive through esp_eth_stop() so the
 * security core observes the hard STOP boundary. They are quiesced during
 * final security-context destruction after the sublayer has been deleted.
 */
esp_err_t esp_eth_security_quiesce_events(esp_eth_security_ctx_t *ctx);

esp_err_t esp_eth_security_get_status(esp_eth_security_ctx_t *ctx,
                                      esp_eth_port_auth_state_t *port_state,
                                      bool *ready,
                                      bool *link_up,
                                      esp_err_t *last_reason);

esp_err_t esp_eth_security_get_port_auth(esp_eth_security_ctx_t *ctx,
                                         esp_eth_port_auth_state_t *state);

#if CONFIG_ETH_SUBLAYER_SUPPORT
#include "esp_eth_sublayer.h"
esp_err_t esp_eth_security_rx_hook(esp_eth_handle_t eth, uint8_t **buf, uint32_t *len,
                                   esp_eth_sublayer_rx_info_t *info, void *ctx);
esp_err_t esp_eth_security_tx_hook(esp_eth_handle_t eth,
                                   esp_eth_sublayer_tx_bufs_t *tx_bufs, void *ctx);
esp_err_t esp_eth_security_bind_sublayer(esp_eth_security_ctx_t *sec_ctx,
                                         esp_eth_sublayer_config_t *sub_config);

#if CONFIG_ETH_SUBLAYER_IODRIVER_PROVIDER
/**
 * @brief Install the security hooks and gate events on an existing sublayer
 *
 * The sublayer must be bound to this context's Ethernet driver, must not have
 * hooks or gate events of its own, and the driver must be stopped. On success
 * the uncontrolled EAPOL endpoint is resolved through the sublayer as well.
 */
esp_err_t esp_eth_security_install_on_sublayer(esp_eth_security_ctx_t *sec_ctx,
                                               esp_eth_sublayer_handle_t sublayer);

/**
 * @brief Remove what esp_eth_security_install_on_sublayer() installed
 *
 * Call only after Ethernet STOP; until then the installed hooks keep the
 * controlled port closed.
 */
esp_err_t esp_eth_security_uninstall_from_sublayer(esp_eth_security_ctx_t *sec_ctx,
                                                   esp_eth_sublayer_handle_t sublayer);
#endif
#endif

/**
 * @brief Set port authorization state
 *
 * Called by EAP client during authentication to control data-plane gating.
 * Publishes ESP_ETH_SECURITY_EVENT_AUTH_START when transitioning to AUTHENTICATING state.
 *
 * @param[in] ctx   Security context
 * @param[in] state New port authorization state
 *
 * @return
 *      - ESP_OK: state set successfully
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 */
esp_err_t esp_eth_security_set_port_auth(esp_eth_security_ctx_t *ctx,
                                         esp_eth_port_auth_state_t state);

/**
 * @brief Notify EAP authentication completion
 *
 * Called by EAP client after authentication completes.
 * Publishes dedicated security authentication events. If MKA is not enabled,
 * successful EAP authorizes the port and raises the private sublayer readiness gate.
 *
 * @param[in] ctx     Security context
 * @param[in] success true if authentication succeeded
 *
 * @return
 *      - ESP_OK: notification processed
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 */
esp_err_t esp_eth_security_notify_auth_done(esp_eth_security_ctx_t *ctx,
                                            bool success);

/**
 * @brief Set the IEEE 802.1X controlled-port state independently of SecY readiness
 */
esp_err_t esp_eth_security_set_controlled_port(esp_eth_security_ctx_t *ctx, bool enabled);

/**
 * @brief Update the SecY policy axes exposed by KaY/CP
 */
esp_err_t esp_eth_security_set_secy_policy(esp_eth_security_ctx_t *ctx,
                                           bool protect_frames,
                                           esp_eth_macsec_validate_t validate_frames,
                                           bool encrypt);

/**
 * @brief Publish whether the configured SecY has the required enabled SC/SAs
 */
esp_err_t esp_eth_security_set_secy_operational(esp_eth_security_ctx_t *ctx, bool operational);

/**
 * @brief Fail the configured security chain without rewriting EAP result
 *
 * Used when EAP itself succeeded but required MKA/SecY establishment fails.
 */
esp_err_t esp_eth_security_fail_session(esp_eth_security_ctx_t *ctx, esp_err_t reason);

/**
 * @brief Owned EAPOL receive callback
 *
 * On ESP_OK ownership of @p frame transfers to the callback. The callback must
 * eventually release it with esp_eth_security_release_rx_buffer(). On error
 * ownership remains with the security hook and the frame is dropped there.
 */
typedef esp_err_t (*esp_eth_security_eapol_rx_cb_t)(uint8_t *frame, uint32_t len, void *priv);

/**
 * @brief Install or remove the single EAPOL consumer for this security session
 */
esp_err_t esp_eth_security_set_eapol_rx_cb(esp_eth_security_ctx_t *ctx,
                                           esp_eth_security_eapol_rx_cb_t cb,
                                           void *priv);

#if CONFIG_ETH_SUBLAYER_SUPPORT
#include "esp_eth_sublayer.h"

/**
 * @brief Resolve the session's untagged physical endpoint through the sublayer IO provider
 *
 * This deliberately fails when the requested physical endpoint cannot be
 * represented by the provider, including unsupported integrated-switch
 * per-port security configurations.
 */
bool esp_eth_security_sublayer_matches_binding(esp_eth_security_ctx_t *ctx,
                                                esp_eth_sublayer_handle_t sublayer);

esp_err_t esp_eth_security_attach_sublayer(esp_eth_security_ctx_t *ctx,
                                           esp_eth_sublayer_handle_t sublayer);

/**
 * @brief Invalidate the resolved sublayer IO endpoint after control work is quiesced
 */
void esp_eth_security_detach_sublayer(esp_eth_security_ctx_t *ctx);

/**
 * @brief Send an uncontrolled EAPOL frame through the resolved sublayer endpoint
 */
esp_err_t esp_eth_security_send_eapol(esp_eth_security_ctx_t *ctx,
                                      void *frame, size_t len);

/**
 * @brief Release an owned RX allocation through the resolved sublayer provider
 */
void esp_eth_security_release_rx_buffer(esp_eth_security_ctx_t *ctx, void *buffer);
#endif

/**
 * @brief Get MACsec driver context
 *
 * @param[in]  ctx        Security context
 * @param[out] macsec_ctx MACsec driver context
 *
 * @return
 *      - ESP_OK: retrieved successfully
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 */
esp_err_t esp_eth_security_get_macsec_ctx(esp_eth_security_ctx_t *ctx,
                                          void **macsec_ctx);

#if CONFIG_ETH_MACSEC_ENABLE
/**
 * @brief Read MACsec statistics through the currently selected SecY backend
 *
 * The session layer deliberately uses this abstraction instead of depending
 * on the software MACsec context, so a future hardware-offload backend can
 * preserve the public diagnostics API.
 */
esp_err_t esp_eth_security_get_macsec_stats(esp_eth_security_ctx_t *ctx,
                                            esp_eth_macsec_stats_t *stats);
#endif

/**
 * @brief Get the Ethernet driver handle from a security context
 *
 * @param[in] ctx Security context
 *
 * @return Ethernet driver handle, or NULL if ctx is NULL
 */
esp_eth_handle_t esp_eth_security_get_eth_handle(esp_eth_security_ctx_t *ctx);

/**
 * @brief Return whether the physical link is currently up
 *
 * This is the session-owned link observation from ETH_EVENT, not a PHY ioctl
 * snapshot, so EAP start decisions share the same lifecycle view as gating.
 */
bool esp_eth_security_is_link_up(const esp_eth_security_ctx_t *ctx);

/**
 * @brief Return whether a physical STOP event has been observed
 *
 * The lifecycle START/STOP handlers remain registered while control work is
 * quiesced so sublayer destruction can enforce the STOP boundary.
 */
bool esp_eth_security_is_physical_stopped(const esp_eth_security_ctx_t *ctx);

#ifdef __cplusplus
}
#endif
