/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * INTERNAL, TEST-ONLY MACsec APIs. Not part of the public ESP-IDF ABI.
 * Available only when CONFIG_ETH_MACSEC_TEST_ENABLE is selected by a
 * hardware qualification fixture or test application.
 *
 * esp_eth_macsec_set_tx_pn() deliberately bypasses production monotonic
 * packet-number enforcement. It must never be used by application security
 * policy, and it is exposed only from this private test header.
 */
#pragma once

#include "sdkconfig.h"
#include "esp_private/esp_eth_macsec_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_MACSEC_TEST_ENABLE

/* Force PN for test-only exhaustion/rollover scenarios. Passing NULL selects
 * the initial TX PN used by subsequently installed SAs. */
esp_err_t esp_eth_macsec_set_tx_pn(esp_eth_macsec_ctx_t *ctx, uint32_t tx_pn);

/* Synthetic driver contexts for IEEE 802.1AE vector and rollback tests. */
esp_err_t esp_eth_macsec_test_init(const uint8_t sci[8], const uint8_t *sak,
                                  size_t sak_len, esp_eth_macsec_ctx_t **out_ctx);
void esp_eth_macsec_test_deinit(esp_eth_macsec_ctx_t *ctx);

#endif /* CONFIG_ETH_MACSEC_TEST_ENABLE */

#ifdef __cplusplus
}
#endif
