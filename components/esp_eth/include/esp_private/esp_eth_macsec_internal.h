/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

/** @file Internal MACsec/SecY API. Not part of the public ESP-IDF API. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_MACSEC_ENABLE

/**
 * @brief MACsec cipher suite
 */
typedef enum {
    ESP_ETH_MACSEC_CIPHER_GCM_AES_128,  /*!< GCM-AES-128 (default) */
    ESP_ETH_MACSEC_CIPHER_GCM_AES_256,  /*!< GCM-AES-256 */
} esp_eth_macsec_cipher_t;

/**
 * @brief MACsec configuration
 */
typedef struct {
    esp_eth_macsec_cipher_t cipher;    /*!< Cipher suite */
    bool replay_protect;                /*!< Enable replay protection */
    uint32_t replay_window;             /*!< Replay window size; N > 0 admits unseen PNs up to N - 1 behind high-water */
    bool always_include_sci;            /*!< Include the 8-byte SCI in every transmitted SecTAG */
} esp_eth_macsec_config_t;

#ifdef CONFIG_ETH_MACSEC_REPLAY_PROTECT
    #define ESP_ETH_MACSEC_DEFAULT_REPLAY_PROTECT   true
#else
    #define ESP_ETH_MACSEC_DEFAULT_REPLAY_PROTECT   false
#endif

#ifdef CONFIG_ETH_MACSEC_REPLAY_WINDOW
    #define ESP_ETH_MACSEC_DEFAULT_REPLAY_WINDOW    CONFIG_ETH_MACSEC_REPLAY_WINDOW
#else
    #define ESP_ETH_MACSEC_DEFAULT_REPLAY_WINDOW    0
#endif

/**
 * @brief Default MACsec configuration
 */
#define ESP_ETH_MACSEC_DEFAULT_CONFIG() { \
    .cipher = ESP_ETH_MACSEC_CIPHER_GCM_AES_128, \
    .replay_protect = ESP_ETH_MACSEC_DEFAULT_REPLAY_PROTECT, \
    .replay_window = ESP_ETH_MACSEC_DEFAULT_REPLAY_WINDOW, \
    .always_include_sci = true, \
}

/**
 * @brief MACsec context (opaque)
 */
typedef struct esp_eth_macsec_ctx esp_eth_macsec_ctx_t;

/**
 * @brief Private runtime statistics for the standalone software SecY
 *
 * This type intentionally remains private until esp_eth exposes a stable
 * public MACsec control/data-plane API.
 */
typedef struct {
    uint64_t tx_protected;
    uint64_t tx_bytes;
    uint64_t rx_validated;
    uint64_t rx_bytes;
    uint64_t rx_integrity_fail;
    uint64_t rx_replay_fail;
} esp_eth_macsec_stats_t;

/** Overhead added by MACsec encryption: SecTAG (max 16) + ICV (16) */
#define ESP_ETH_MACSEC_OVERHEAD     32

/** @brief SCI (Secure Channel Identifier) length in bytes */
#define ESP_ETH_MACSEC_SCI_LEN      8

/** @brief MACsec EtherType (0x88E5) */
#define ESP_ETH_P_MACSEC            (0x88E5)

/**
 * @brief Confidentiality offset values per IEEE 802.1AE
 *
 * Specifies how many bytes of user data after the SecTAG are
 * NOT encrypted but ARE integrity-protected (included in AAD).
 */
typedef enum {
    ESP_ETH_MACSEC_CONF_OFFSET_0  = 0,   /*!< Full encryption (default) */
    ESP_ETH_MACSEC_CONF_OFFSET_30 = 30,  /*!< First 30 bytes cleartext */
    ESP_ETH_MACSEC_CONF_OFFSET_50 = 50,  /*!< First 50 bytes cleartext */
    ESP_ETH_MACSEC_CONF_OFFSET_NONE = 0xFF,  /*!< Integrity Only (no encryption, all data cleartext) */
} esp_eth_macsec_conf_offset_t;

/**
 * @brief Secure Association (SA) configuration
 *
 * This structure describes one directional SA generation. The install APIs
 * create/stage state only; the SA is unusable until the matching enable API is
 * called. RX and TX state, including PN, is maintained independently per AN.
 */
typedef struct {
    uint8_t sci[ESP_ETH_MACSEC_SCI_LEN];  /*!< Secure Channel Identifier (MAC + Port) */
    const uint8_t *sak;                   /*!< Secure Association Key (16 or 32 bytes) */
    size_t sak_len;                       /*!< SAK length (16 for AES-128, 32 for AES-256) */
    uint8_t an;                           /*!< Association Number (0-3) */
    esp_eth_macsec_conf_offset_t conf_offset; /*!< Confidentiality offset */
    uint32_t initial_pn;                   /*!< Initial TX next-PN or RX lowest-PN; 0 means 1. Reusing SAK+SCI after deletion must not reuse a PN. */
} esp_eth_macsec_sa_t;

/**
 * @brief Initialize MACsec
 *
 * Initializes MACsec with the given configuration and returns a context
 * that must be used in all subsequent API calls.
 *
 * @param[in] config    MACsec configuration
 * @param[out] out_ctx  Returned MACsec context
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: out of memory
 *      - ESP_ERR_NOT_SUPPORTED: selected cipher is unavailable in this build,
 *        or the replay window is larger than 63
 */
esp_err_t esp_eth_macsec_init(const esp_eth_macsec_config_t *config,
                               esp_eth_macsec_ctx_t **out_ctx);

/**
 * @brief Deinitialize MACsec
 *
 * @note The caller MUST serialize terminal deinitialization against every
 * new call using this context (including calls in other tasks). Deinit waits
 * for calls already admitted, but does not make a caller safe if it first
 * enters an API with a context pointer while deinit may free that pointer.
 * Stop new callers and join them before invoking deinit; after deinit begins,
 * no other task may start a call with this handle.
 *
 * @param[in] ctx  MACsec context from init
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid context
 */
esp_err_t esp_eth_macsec_deinit(esp_eth_macsec_ctx_t *ctx);


/**
 * @brief Create/stage an RX Secure Association
 *
 * Configures SCI, SAK, AN, confidentiality offset and initial lowest PN but
 * does not make the SA eligible for receive traffic. Call
 * esp_eth_macsec_enable_rx_sa() explicitly after control plane decides it is usable.
 *
 * @param[in] ctx  MACsec context
 * @param[in] sa   SA configuration (SCI, SAK, AN, conf_offset)
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_INVALID_STATE: MACsec not initialized
 */
esp_err_t esp_eth_macsec_install_rx_sa(esp_eth_macsec_ctx_t *ctx,
                                        const esp_eth_macsec_sa_t *sa);

/**
 * @brief Create/stage a TX Secure Association
 *
 * Configures SCI, SAK, AN, confidentiality offset and initial next PN but does
 * not select the SA for transmit traffic. Call esp_eth_macsec_enable_tx_sa()
 * explicitly after control plane decides it is usable.
 *
 * @param[in] ctx  MACsec context
 * @param[in] sa   SA configuration (SCI, SAK, AN, conf_offset)
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_INVALID_STATE: MACsec not initialized
 */
esp_err_t esp_eth_macsec_install_tx_sa(esp_eth_macsec_ctx_t *ctx,
                                        const esp_eth_macsec_sa_t *sa);

/**
 * @brief Enable a created RX Secure Association
 */
esp_err_t esp_eth_macsec_enable_rx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an);

/**
 * @brief Disable an RX Secure Association without deleting its key/PN state
 */
esp_err_t esp_eth_macsec_disable_rx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an);

/**
 * @brief Enable a created TX Secure Association and select it for new TX
 */
esp_err_t esp_eth_macsec_enable_tx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an);

/**
 * @brief Disable a TX Secure Association without deleting its key/PN state
 *
 * If another enabled TX SA exists, the software backend selects it as the
 * fallback generation.
 */
esp_err_t esp_eth_macsec_disable_tx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an);

/**
 * @brief Per-SA packet number access used by SecY/control plane control
 *
 * Production setters are monotonic and reject a decrease.
 */
esp_err_t esp_eth_macsec_get_tx_sa_next_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t *pn);
esp_err_t esp_eth_macsec_set_tx_sa_next_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t pn);
esp_err_t esp_eth_macsec_get_rx_sa_lowest_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t *pn);
esp_err_t esp_eth_macsec_set_rx_sa_lowest_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t pn);

/**
 * @brief Delete a disabled RX Secure Association
 *
 * Deletion is explicit control-plane retirement. It never occurs as a side
 * effect of receiving traffic on another AN. An enabled SA must be disabled
 * before deletion; key destruction waits for in-flight datapath references.
 *
 * @param[in] ctx  MACsec context
 * @param[in] an   Association Number (0-3) to delete
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NOT_FOUND: SA is not installed
 *      - ESP_ERR_INVALID_STATE: SA is enabled, deleting, or context is shutting down
 */
esp_err_t esp_eth_macsec_delete_rx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an);

/**
 * @brief Delete a disabled TX Secure Association
 *
 * Deletion is explicit control-plane retirement. It never occurs as a side
 * effect of traffic observation. An enabled SA must be disabled before
 * deletion; key destruction waits for in-flight datapath references.
 *
 * @param[in] ctx  MACsec context
 * @param[in] an   Association Number (0-3) to delete
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NOT_FOUND: SA is not installed
 *      - ESP_ERR_INVALID_STATE: SA is enabled, deleting, or context is shutting down
 */
esp_err_t esp_eth_macsec_delete_tx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an);

/**
 * @brief Configure receive replay protection
 *
 * @param[in] ctx MACsec context
 * @param[in] enable Enable anti-replay checks
 * @param[in] window Replay-window size in PN positions (0..63); N > 0 admits
 *                   unseen authenticated PNs at most N - 1 positions behind
 *                   the current high-water mark
 * @return ESP_OK on success, ESP_ERR_NOT_SUPPORTED if the window is unsupported
 */
esp_err_t esp_eth_macsec_set_replay_protect(esp_eth_macsec_ctx_t *ctx,
                                             bool enable, uint32_t window);

/**
 * @brief Encrypt Ethernet frame in-place (TX path, in-place)
 *
 * The frame buffer must have ESP_ETH_MACSEC_OVERHEAD (32) bytes of headroom
 * before the frame data. The protected frame is shifted into that headroom;
 * no extra tailroom is required because the maximum MACsec expansion does
 * not exceed the reserved headroom. On failure, @p out_len is zero and the frame
 * plus reserved headroom contents are unspecified; discard the buffer.
 *
 * @param[in] ctx       MACsec context
 * On success the protected frame begins exactly ESP_ETH_MACSEC_OVERHEAD bytes
 * before @p frame. Use esp_eth_macsec_encrypt_output_frame() to obtain the
 * transmit pointer; @p frame itself still points inside the protected packet.
 *
 * @param[in,out] frame Frame buffer (headroom before, data starts at frame)
 * @param[in] frame_len Original frame length (DA+SA+EtherType+Payload), excluding FCS
 * @param[out] out_len  Encrypted frame length
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_INVALID_STATE: MACsec not initialized or no key set
 *      - ESP_ERR_INVALID_SIZE: frame length expansion would overflow
 *      - ESP_ERR_NO_MEM: temporary crypto buffer allocation failed
 *      - ESP_FAIL: crypto backend failure
 */
esp_err_t esp_eth_macsec_encrypt(esp_eth_macsec_ctx_t *ctx,
                                  uint8_t *frame, size_t frame_len,
                                  size_t *out_len);

/**
 * @brief Return the start of a frame produced by esp_eth_macsec_encrypt()
 */
static inline uint8_t *esp_eth_macsec_encrypt_output_frame(uint8_t *frame)
{
    return frame ? frame - ESP_ETH_MACSEC_OVERHEAD : NULL;
}

/**
 * @brief Decrypt MACsec frame in-place (RX path, in-place)
 *
 * Decrypts the frame in-place. The plaintext (DA+SA+EtherType+Payload)
 * overwrites the SecTAG area. Output is shorter than input. On failure,
 * @p out_len is zero and frame contents are unspecified; callers must not
 * consume any plaintext after a failed transform.
 *
 * @param[in] ctx       MACsec context
 * @param[in,out] frame MACsec frame to decrypt
 * @param[in] frame_len MACsec frame length, excluding Ethernet FCS. Driver-
 *                      specific FCS handling must occur before this transform.
 * @param[out] out_len  Decrypted frame length
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments or malformed protected frame
 *      - ESP_ERR_INVALID_STATE: no usable SA, replay rejection, or policy mismatch
 *      - ESP_ERR_INVALID_CRC: authentication/integrity check failed
 *      - ESP_ERR_NO_MEM: temporary crypto buffer allocation failed
 *      - ESP_FAIL: crypto backend failure
 */
esp_err_t esp_eth_macsec_decrypt(esp_eth_macsec_ctx_t *ctx,
                                  uint8_t *frame, size_t frame_len,
                                  size_t *out_len);

/**
 * @brief Encrypt Ethernet frame to separate buffer (TX path)
 *
 * @param[in] ctx       MACsec context
 * @param[in] frame     Original Ethernet frame, excluding FCS
 * @param[in] frame_len Length of original frame
 * @param[out] out_frame Buffer for encrypted frame (must be frame_len + ESP_ETH_MACSEC_OVERHEAD).
 *                       It must not overlap @p frame; use esp_eth_macsec_encrypt()
 *                       for an in-place operation. Contents are unspecified on failure.
 * @param[out] out_len  Length of encrypted frame
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_INVALID_STATE: no enabled TX SA
 *      - ESP_ERR_INVALID_SIZE: frame length expansion would overflow
 *      - ESP_ERR_NO_MEM: temporary crypto buffer allocation failed
 *      - ESP_FAIL: crypto backend failure
 */
esp_err_t esp_eth_macsec_encrypt_copy(esp_eth_macsec_ctx_t *ctx,
                                       const uint8_t *frame, size_t frame_len,
                                       uint8_t *out_frame, size_t *out_len);

/**
 * @brief Decrypt MACsec frame to separate buffer (RX path)
 *
 * @param[in] ctx       MACsec context
 * @param[in] frame     Encrypted MACsec frame
 * @param[in] frame_len Length of encrypted frame
 * @param[out] out_frame Buffer for the decrypted frame, which is at most frame_len - 24
 *                       bytes (the SecTAG and ICV are removed). It must not overlap
 *                       @p frame; use esp_eth_macsec_decrypt() in place.
 *                       Contents are unspecified on any failure and must not be consumed.
 * @param[out] out_len  Length of decrypted frame
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments or malformed protected frame
 *      - ESP_ERR_INVALID_STATE: no usable SA, replay rejection, or policy mismatch
 *      - ESP_ERR_INVALID_CRC: authentication failed
 *      - ESP_ERR_NO_MEM: temporary crypto buffer allocation failed
 *      - ESP_FAIL: crypto backend failure
 */
esp_err_t esp_eth_macsec_decrypt_copy(esp_eth_macsec_ctx_t *ctx,
                                       const uint8_t *frame, size_t frame_len,
                                       uint8_t *out_frame, size_t *out_len);

/**
 * @brief Get MACsec statistics
 *
 * @param[in] ctx MACsec context
 * @param[out] stats Statistics structure to fill
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 */
esp_err_t esp_eth_macsec_get_stats(esp_eth_macsec_ctx_t *ctx,
                                    esp_eth_macsec_stats_t *stats);

#endif /* CONFIG_ETH_MACSEC_ENABLE */


#ifdef __cplusplus
}
#endif
