/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief MACsec runtime statistics
 *
 * @note This API is experimental and may change in future ESP-IDF releases.
 *
 * The counters are diagnostic snapshots exposed by the Ethernet security
 * session API. Applications do not own or manipulate the underlying SecY.
 */
typedef struct {
    uint64_t tx_protected;  /*!< Frames protected for transmit */
    uint64_t tx_bytes;      /*!< Plaintext bytes protected for transmit */
    uint64_t rx_validated;  /*!< Frames successfully validated on receive */
    uint64_t rx_bytes;      /*!< Plaintext bytes accepted on receive */
    uint64_t rx_integrity_fail;  /*!< Frames rejected by integrity validation */
    uint64_t rx_replay_fail;/*!< Frames rejected by replay protection */
} esp_eth_macsec_stats_t;

#ifdef __cplusplus
}
#endif
