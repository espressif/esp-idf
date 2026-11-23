/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"

#if CONFIG_ETH_MACSEC_MKA_ENABLE

#include "utils/includes.h"
#include "utils/common.h"
#include "utils/wpa_debug.h"
#include "l2_packet/l2_packet.h"
#include "esp_eth_security.h"
#include "esp_private/esp_eth_security_internal.h"

/* Resolve the security session associated with this KaY/L2 instance. */
extern esp_eth_security_ctx_t *esp_mka_get_security_ctx_from_ctx(void *mka_ctx);

struct l2_packet_data {
    void (*rx_callback)(void *ctx, const u8 *src_addr,
                        const u8 *buf, size_t len);
    void *rx_callback_ctx;
    u8 own_addr[ETH_ALEN];
    void *esp_mka_ctx;
};

struct l2_packet_data * l2_packet_init(
    const char *ifname, const u8 *own_addr, unsigned short protocol,
    void (*rx_callback)(void *ctx, const u8 *src_addr,
                        const u8 *buf, size_t len),
    void *rx_callback_ctx, int l2_hdr)
{
    struct l2_packet_data *l2;

    l2 = os_zalloc(sizeof(*l2));
    if (l2 == NULL) {
        return NULL;
    }

    l2->rx_callback = rx_callback;
    l2->rx_callback_ctx = rx_callback_ctx;

    if (own_addr) {
        os_memcpy(l2->own_addr, own_addr, ETH_ALEN);
    }

    wpa_printf(MSG_DEBUG, "L2: Initialized for MKA (ifname=%s, protocol=0x%04x)",
               ifname ? ifname : "null", protocol);

    return l2;
}

void l2_packet_set_esp_mka_ctx(struct l2_packet_data *l2, void *mka_ctx)
{
    if (l2) {
        l2->esp_mka_ctx = mka_ctx;
    }
}

void l2_packet_deinit(struct l2_packet_data *l2)
{
    if (l2 == NULL) {
        return;
    }
    os_free(l2);
    wpa_printf(MSG_DEBUG, "L2: Deinitialized");
}

int l2_packet_send(struct l2_packet_data *l2,
                   const u8 *dst_addr, u16 proto,
                   const u8 *buf, size_t len)
{
    if (l2 == NULL || buf == NULL || len == 0) {
        return -1;
    }

    esp_eth_security_ctx_t *security_ctx = esp_mka_get_security_ctx_from_ctx(l2->esp_mka_ctx);
    if (security_ctx == NULL) {
        wpa_printf(MSG_ERROR, "L2: No Ethernet security session for TX");
        return -1;
    }

    /*
     * The MKA code (ieee802_1x_kay_encode_mkpdu) includes the full Ethernet
     * header in the buffer, so we transmit directly without modification.
     */
    wpa_printf(MSG_MSGDUMP, "L2: TX len=%zu to " MACSTR, len, MAC2STR(buf));

    if (esp_eth_security_send_eapol(security_ctx, (void *)buf, len) != ESP_OK) {
        wpa_printf(MSG_ERROR, "L2: Failed to transmit EAPOL through security sublayer");
        return -1;
    }

    return 0;
}

int l2_packet_get_own_addr(struct l2_packet_data *l2, u8 *addr)
{
    if (l2 == NULL || addr == NULL) {
        return -1;
    }

    os_memcpy(addr, l2->own_addr, ETH_ALEN);
    return 0;
}

void l2_packet_notify_rx(struct l2_packet_data *l2, const u8 *src_addr,
                         const u8 *buf, size_t len)
{
    if (l2 == NULL || buf == NULL || len == 0) {
        return;
    }

    if (l2->rx_callback) {
        wpa_printf(MSG_MSGDUMP, "L2: RX len=%zu from " MACSTR, len, MAC2STR(src_addr));
        l2->rx_callback(l2->rx_callback_ctx, src_addr, buf, len);
    }
}

#endif /* CONFIG_ETH_MACSEC_MKA_ENABLE */
