/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 *
 * Included by lwIP via ESP_IDF_LWIP_HOOK_FILENAME.
 */
#pragma once

#include "lwip/err.h"
#include "lwip/ip4.h"
#include "lwip/ip6.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"

#ifdef CONFIG_LWIP_IPV4
err_t example_lwip_hook_ip4_output(struct pbuf *p, const ip4_addr_t *src, const ip4_addr_t *dest,
                                   u8_t ttl, u8_t tos, u8_t proto, struct netif *netif,
                                   void *ip_options, u16_t optlen);
#define LWIP_HOOK_IP4_OUTPUT example_lwip_hook_ip4_output
#endif

#ifdef CONFIG_LWIP_IPV6
err_t example_lwip_hook_ip6_output(struct pbuf *p, const ip6_addr_t *src, const ip6_addr_t *dest,
                                   u8_t hl, u8_t tc, u8_t nexth, struct netif *netif);
#define LWIP_HOOK_IP6_OUTPUT example_lwip_hook_ip6_output
#endif
