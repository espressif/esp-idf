/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdatomic.h>

#include "os.h"
#include "utils/includes.h"
#include "utils/common.h"
#include "eap_peer/eap_methods.h"
#include "esp_private/esp_supplicant_eap.h"

static atomic_flag s_eap_methods_owner_lock = ATOMIC_FLAG_INIT;
static unsigned int s_eap_methods_users;

static void esp_supplicant_eap_methods_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_eap_methods_owner_lock, memory_order_acquire)) {
        os_sleep(0, 1000);
    }
}

static void esp_supplicant_eap_methods_unlock(void)
{
    atomic_flag_clear_explicit(&s_eap_methods_owner_lock, memory_order_release);
}

int esp_supplicant_eap_methods_acquire(void)
{
    int ret = 0;

    esp_supplicant_eap_methods_lock();
    if (s_eap_methods_users == 0) {
        ret = eap_peer_register_methods();
        if (ret != 0) {
            /* First-user registration can fail after adding some methods. */
            eap_peer_unregister_methods();
            esp_supplicant_eap_methods_unlock();
            return ret;
        }
    }

    s_eap_methods_users++;
    esp_supplicant_eap_methods_unlock();
    return 0;
}

void esp_supplicant_eap_methods_release(void)
{
    esp_supplicant_eap_methods_lock();
    if (s_eap_methods_users == 0) {
        esp_supplicant_eap_methods_unlock();
        return;
    }

    s_eap_methods_users--;
    if (s_eap_methods_users == 0) {
        eap_peer_unregister_methods();
    }
    esp_supplicant_eap_methods_unlock();
}
