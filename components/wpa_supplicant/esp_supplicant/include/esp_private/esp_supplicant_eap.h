/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef ESP_PRIVATE_ESP_SUPPLICANT_EAP_H
#define ESP_PRIVATE_ESP_SUPPLICANT_EAP_H

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP

/**
 * Acquire the shared EAP peer method registry.
 *
 * The first user registers the compiled peer methods; subsequent Wi-Fi or
 * Ethernet-side users share the same immutable registry.
 */
int esp_supplicant_eap_methods_acquire(void);

/**
 * Release one shared EAP peer method registry reference.
 *
 * The last user unregisters the peer methods. Each client must quiesce its EAP
 * state machine before releasing its reference.
 */
void esp_supplicant_eap_methods_release(void);
#else
/* Wi-Fi is the only user of the registry. */
#define esp_supplicant_eap_methods_acquire() eap_peer_register_methods()
#define esp_supplicant_eap_methods_release() eap_peer_unregister_methods()
#endif

#ifdef __cplusplus
}
#endif

#endif /* ESP_PRIVATE_ESP_SUPPLICANT_EAP_H */
