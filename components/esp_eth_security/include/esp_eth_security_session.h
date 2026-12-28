/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_eth_driver.h"
#include "esp_eth_macsec.h"
#include "esp_eth_security.h"
#include "esp_eth_sublayer.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE

/**
 * @brief Opaque Ethernet security session
 *
 * @note This API is experimental and may change in future ESP-IDF releases.
 * Enable CONFIG_IDF_EXPERIMENTAL_FEATURES to use it.
 *
 * One session owns all 802.1X/MKA/MACsec control state for one physical
 * Ethernet interface. Session operations are internally serialized. Except for
 * the immutable ID accessor, APIs run in task context and may block.
 * The default event loop must exist before
 * esp_eth_security_session_new() and remain alive until session deletion.
 *
 * The terminal esp_eth_security_session_del() call must not race any other
 * session API because successful deletion invalidates the handle itself.
 *
 * The application owns the Ethernet driver, sublayer and esp-netifs. The
 * session uses the driver for interface identity, properties and link events.
 * All frames, including EAPOL, go through the sublayer so its hooks cover
 * both L2 TAP and every child netif. Direct driver TX bypasses those hooks.
 *
 * Serialize construction and teardown with Ethernet start/stop and other
 * sublayer management operations. Initialize the interface in this order.
 * 1. Install the Ethernet driver and create the session for that driver.
 * 2. Call esp_eth_security_session_configure_sublayer() on the application's
 *    sublayer configuration, then esp_eth_sublayer_new().
 * 3. Add VLAN children and attach esp-netifs.
 * 4. Call esp_eth_start(). Wait for ESP_ETH_SECURITY_EVENT_READY or check
 *    status.ready before using the controlled port.
 *
 * To tear down, quiesce the session, stop Ethernet and observe physical STOP,
 * drain IO, destroy esp-netifs, delete the sublayer, then delete the session.
 * The session must outlive the sublayer that uses its hooks.
 */
typedef struct esp_eth_security_session_s esp_eth_security_session_t;

/**
 * @brief How a session secures the link
 */
typedef enum {
    ESP_ETH_SECURITY_MODE_EAP_ONLY = 0, /*!< 802.1X authentication, no encryption */
    ESP_ETH_SECURITY_MODE_MKA_PSK = 1,  /*!< MACsec keyed by a pre-shared CAK/CKN */
    ESP_ETH_SECURITY_MODE_EAP_MKA = 2,  /*!< 802.1X authentication, then MACsec keyed by the EAP MSK */
} esp_eth_security_mode_t;

/**
 * @brief MACsec frame protection
 */
typedef enum {
    ESP_ETH_SECURITY_MACSEC_INTEGRITY = 0, /*!< Authenticate frames only */
    ESP_ETH_SECURITY_MACSEC_ENCRYPT = 1,   /*!< Authenticate and encrypt frames */
} esp_eth_security_macsec_protection_t;

/**
 * @brief EAP-TTLS inner (phase 2) method
 */
typedef enum {
    ESP_ETH_SECURITY_TTLS_MSCHAPV2 = 0, /*!< MSCHAPv2 */
    ESP_ETH_SECURITY_TTLS_MSCHAP = 1,   /*!< MSCHAP */
    ESP_ETH_SECURITY_TTLS_PAP = 2,      /*!< PAP */
    ESP_ETH_SECURITY_TTLS_CHAP = 3,     /*!< CHAP */
} esp_eth_security_ttls_phase2_t;

/**
 * @brief EAP methods, combined into a mask in esp_eth_security_eap_credentials_t
 */
typedef enum {
    ESP_ETH_SECURITY_EAP_METHOD_TLS  = 1U << 0, /*!< EAP-TLS */
    ESP_ETH_SECURITY_EAP_METHOD_PEAP = 1U << 1, /*!< PEAP */
    ESP_ETH_SECURITY_EAP_METHOD_TTLS = 1U << 2, /*!< EAP-TTLS */
    ESP_ETH_SECURITY_EAP_METHOD_ALL  = ESP_ETH_SECURITY_EAP_METHOD_TLS |
                                       ESP_ETH_SECURITY_EAP_METHOD_PEAP |
                                       ESP_ETH_SECURITY_EAP_METHOD_TTLS, /*!< All of the above */
} esp_eth_security_eap_method_t;

#define ESP_ETH_SECURITY_MKA_MAX_KEY_LEN 32 /*!< Maximum CAK and CKN length in bytes */

/**
 * @brief MKA pre-shared CAK/CKN
 */
typedef struct {
    uint8_t cak[ESP_ETH_SECURITY_MKA_MAX_KEY_LEN]; /*!< Connectivity association key */
    size_t cak_len; /*!< CAK length: 16 or 32 bytes */
    uint8_t ckn[ESP_ETH_SECURITY_MKA_MAX_KEY_LEN]; /*!< Connectivity association key name */
    size_t ckn_len; /*!< CKN length: 1..32 bytes */
} esp_eth_security_mka_psk_t;

/**
 * @brief EAP credentials and server-authentication policy
 *
 * All pointed-to data is copied by esp_eth_security_session_new(). After that
 * function returns ESP_OK, the caller may release or reuse the source buffers.
 * Length -1 means a NUL-terminated string/PEM value; otherwise the explicit
 * byte length is used. Explicitly sized certificate, key, @c server_domain and
 * @c private_key_password values must not contain NUL bytes.
 */
typedef struct {
    const uint8_t *identity;       /*!< Outer EAP identity */
    int identity_len;              /*!< Length of identity, or -1 */
    const uint8_t *username;       /*!< Inner username for PEAP/TTLS */
    int username_len;              /*!< Length of username, or -1 */
    const uint8_t *password;       /*!< Inner password for PEAP/TTLS */
    int password_len;              /*!< Length of password, or -1 */
    const uint8_t *ca_cert;        /*!< CA certificate (PEM) that signed the server certificate; mandatory for EAP modes */
    int ca_cert_len;               /*!< Length of ca_cert without a terminating NUL, or -1 */
    const char *server_domain;     /*!< Exact expected server FQDN; mandatory for EAP modes */
    int server_domain_len;         /*!< Length of server_domain, or -1 */
    uint32_t allowed_methods;      /*!< ESP_ETH_SECURITY_EAP_METHOD_* mask; 0 = all usable methods. TLS needs a client cert/key pair; PEAP/TTLS need identity/username plus password. */
    const uint8_t *client_cert;    /*!< Client certificate (PEM); set together with private_key */
    int client_cert_len;           /*!< Length of client_cert without a terminating NUL, or -1 */
    const uint8_t *private_key;    /*!< Client private key (PEM) */
    int private_key_len;           /*!< Length of private_key without a terminating NUL, or -1 */
    const uint8_t *private_key_password; /*!< Password of an encrypted private key, or NULL */
    int private_key_password_len;  /*!< Length of private_key_password, or -1 */
    esp_eth_security_ttls_phase2_t ttls_phase2; /*!< Inner method for EAP-TTLS */
} esp_eth_security_eap_credentials_t;

/**
 * @brief Ethernet security session configuration
 *
 * Initialize this structure with ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT()
 * before overriding fields. The session copies all configuration and credential
 * data needed after esp_eth_security_session_new() returns.
 */
typedef struct {
    esp_eth_handle_t eth_handle; /*!< Physical Ethernet driver to secure */
    esp_eth_security_mode_t mode; /*!< How to secure the link */
    esp_eth_security_macsec_protection_t macsec_protection; /*!< MACsec protection for the MKA modes */

    bool eap_auto_start;         /*!< Start EAP on link up; otherwise call esp_eth_security_session_auth_start() */
    uint32_t auth_timeout_ms;    /*!< Per-attempt timeout; 0 uses 30000 ms */
    uint32_t max_retries;        /*!< Retry attempts after the initial attempt; 0 disables retries */
    uint32_t reauth_period_sec;  /*!< Periodic reauthentication; 0 disables it */
    esp_eth_security_eap_credentials_t eap; /*!< Credentials for the EAP modes */

    esp_eth_security_mka_psk_t mka_psk; /*!< Required only for ESP_ETH_SECURITY_MODE_MKA_PSK */
    bool replay_protect;            /*!< Drop replayed MACsec frames */
    uint32_t replay_window;         /*!< Authenticated out-of-order PN window: 0..63 */
    uint8_t actor_priority;          /*!< MKA actor priority; lower value has higher priority */
} esp_eth_security_session_config_t;

/**
 * @brief Authoritative session status snapshot
 *
 * @c last_reason retains the most recent non-ESP_OK transition reason (for
 * example authentication failure or link/session withdrawal) until the
 * complete configured security chain reaches READY again.
 */
typedef struct {
    uint64_t session_id; /*!< Non-zero identifier for this session lifetime */
    esp_eth_security_mode_t mode; /*!< Configured session mode */
    esp_eth_port_auth_state_t port_auth_state; /*!< Controlled-port state */
    bool link_up;        /*!< Physical link state */
    bool ready;          /*!< The network can be used */
    esp_err_t last_reason; /*!< See above */
} esp_eth_security_session_status_t;

/**
 * @brief Default session configuration
 */
#define ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT() { \
    .eth_handle = NULL, \
    .mode = ESP_ETH_SECURITY_MODE_EAP_ONLY, \
    .macsec_protection = ESP_ETH_SECURITY_MACSEC_ENCRYPT, \
    .eap_auto_start = true, \
    .auth_timeout_ms = 30000, \
    .max_retries = 3, \
    .reauth_period_sec = 0, \
    .eap = { \
        .ttls_phase2 = ESP_ETH_SECURITY_TTLS_MSCHAPV2, \
        .allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_ALL, \
    }, \
    .replay_protect = true, \
    .replay_window = 0, \
    .actor_priority = 255, \
}

/**
 * @brief Create security state for a physical Ethernet interface
 *
 * Create the session before starting Ethernet. The session holds a driver
 * reference until deletion and copies all credential and MKA PSK material.
 * Only one live session may exist per driver.
 *
 * @param[in]  config      Session configuration
 * @param[out] out_session Created session
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for invalid configuration,
 * ESP_ERR_INVALID_STATE for a duplicate session, ESP_ERR_NOT_SUPPORTED for
 * a mode that was not built, or an allocation or backend initialization error.
 */
esp_err_t esp_eth_security_session_new(const esp_eth_security_session_config_t *config,
                                       esp_eth_security_session_t **out_session);

/**
 * @brief Prepare an application-owned configuration for esp_eth_sublayer_new().
 *
 * Set config->eth_handle to the session's driver. This fills the hooks,
 * context and gate events and reserves at least the required MACsec overhead.
 * Other settings are preserved. Pass the result unchanged to the constructor
 * before starting Ethernet. The attach hook resolves the EAPOL IO endpoint.
 * The configuration borrows the session and must not be used after deletion.
 *
 * The session authorizes the whole Ethernet link. Do not add an integrated
 * switch to this sublayer: its ports would share a single authorization.
 *
 * @param[in]     session Security session
 * @param[in,out] config  Sublayer configuration to complete
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for invalid arguments or a
 * different driver, ESP_ERR_INVALID_STATE for conflicting hooks or gate events,
 * an attached session or a session that has begun quiescing.
 */
esp_err_t esp_eth_security_session_configure_sublayer(esp_eth_security_session_t *session,
                                                      esp_eth_sublayer_config_t *config);

/**
 * @brief Start EAP authentication through the owning session
 *
 * This call is synchronous only for accepting/scheduling the attempt; EAP
 * completion is asynchronous. Use ETH_SECURITY_EVENT and get_status() to
 * observe authentication and READY transitions.
 *
 * @param[in] session Security session
 *
 * @return
 *      - ESP_OK: the attempt was scheduled
 *      - ESP_ERR_INVALID_ARG: session is NULL
 *      - ESP_ERR_INVALID_STATE: no EAP client in this session, no sublayer
 *        attached, link down, or the session is quiescing
 *      - ESP_ERR_NOT_SUPPORTED: EAP support was not built
 *      - ESP_FAIL: the attempt could not be scheduled
 */
esp_err_t esp_eth_security_session_auth_start(esp_eth_security_session_t *session);

/**
 * @brief Synchronously stop EAP authorization through the owning session
 *
 * On successful return an already-admitted EAP Success cannot reopen the
 * controlled port. In EAP_MKA mode the EAP-derived MKA generation is retired
 * as part of the same stop boundary.
 *
 * @param[in] session Security session
 *
 * @return
 *      - ESP_OK: EAP is stopped and the controlled port is closed
 *      - ESP_ERR_INVALID_ARG: session is NULL
 *      - ESP_ERR_INVALID_STATE: no EAP client in this session, or the session
 *        is quiescing
 *      - ESP_ERR_NOT_SUPPORTED: EAP support was not built
 */
esp_err_t esp_eth_security_session_auth_stop(esp_eth_security_session_t *session);

/**
 * @brief Get one authoritative security status snapshot
 *
 * @param[in]  session Security session
 * @param[out] status Status snapshot
 *
 * @return
 *      - ESP_OK: status was filled in
 *      - ESP_ERR_INVALID_ARG: session or status is NULL
 */
esp_err_t esp_eth_security_session_get_status(const esp_eth_security_session_t *session,
                                              esp_eth_security_session_status_t *status);

/**
 * @brief Quiesce all security control work
 *
 * Call before stopping Ethernet and deleting the sublayer, or to clean up
 * after failed sublayer construction. This terminal transition closes the
 * controlled port and drains EAPOL work. Prefer a normal application task.
 * If the event loop queue is full during a callback, retry from task context.
 *
 * @param[in] session Security session
 *
 * @return
 *      - ESP_OK: the session is quiesced, now or by an earlier call
 *      - ESP_ERR_INVALID_ARG: session is NULL
 *      - Other errors: a teardown step failed. The controlled port stays closed;
 *        call this function again until it returns ESP_OK.
 */
esp_err_t esp_eth_security_session_quiesce(esp_eth_security_session_t *session);

/**
 * @brief Destroy a quiesced session
 *
 * Call after esp_eth_security_session_quiesce() and successful deletion of
 * any attached sublayer. Serialize this call against all other session
 * operations. On ESP_OK the pointer becomes invalid.
 *
 * @param[in] session Security session
 *
 * @return
 *      - ESP_OK: the session is destroyed
 *      - ESP_ERR_INVALID_ARG: session is NULL
 *      - ESP_ERR_INVALID_STATE: not quiesced, sublayer still attached, or
 *        Ethernet was started and has not stopped yet
 *      - Other errors: releasing an event handler or timer failed. The session
 *        is still valid; call this function again.
 */
esp_err_t esp_eth_security_session_del(esp_eth_security_session_t *session);

/**
 * @brief Get the application-owned sublayer attached to this session
 *
 * Use esp_eth_sublayer_get_eth_handle() for the Ethernet driver handle.
 *
 * @param[in] session Security session
 *
 * @return Sublayer handle, or NULL if unattached or the session is NULL.
 */
esp_eth_sublayer_handle_t esp_eth_security_session_get_sublayer(const esp_eth_security_session_t *session);

/**
 * @brief Get the immutable identifier for this session lifetime
 *
 * The identifier is non-zero and is never reused during the current boot. It
 * is copied into ETH_SECURITY_EVENT payloads so queued events from an older
 * session can be rejected after the same Ethernet handle is reused.
 *
 * @param[in] session Security session
 *
 * @return Session identifier, or 0 for a NULL session.
 */
uint64_t esp_eth_security_session_get_id(const esp_eth_security_session_t *session);

#if CONFIG_ETH_MACSEC_ENABLE
/**
 * @brief Read MACsec statistics through the owning session
 *
 * @param[in]  session Security session
 * @param[out] stats Statistics snapshot
 *
 * @return
 *      - ESP_OK: stats was filled in
 *      - ESP_ERR_INVALID_ARG: session or stats is NULL
 *      - ESP_ERR_INVALID_STATE: the session does not use MACsec
 */
esp_err_t esp_eth_security_session_get_macsec_stats(const esp_eth_security_session_t *session,
                                                    esp_eth_macsec_stats_t *stats);
#endif

#endif /* CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE */

#ifdef __cplusplus
}
#endif
