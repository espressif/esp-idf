/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 *
 * Anti-recon output filter: drop TCP RST and ICMP(v6) Destination Unreachable
 * so closed ports look "filtered" to scanners instead of "closed".
 *
 * Do not free the pbuf here — callers of ip*_output_if*() own cleanup.
 */
#include "sdkconfig.h"
#include "esp_log.h"
#include "lwip_hooks.h"

#include "lwip/prot/ip.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/ip6.h"
#include "lwip/prot/tcp.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/icmp6.h"

static const char *TAG = "filtered_host";

#if CONFIG_EXAMPLE_STEALTH_MODE

static bool ip4_is_tcp_rst(const struct pbuf *p)
{
    if (p->len < IP_HLEN) {
        return false;
    }

    const struct ip_hdr *iphdr = (const struct ip_hdr *)p->payload;
    u16_t ip_hlen = (u16_t)(IPH_HL(iphdr) << 2);

    if (IPH_PROTO(iphdr) != IP_PROTO_TCP || p->len < (u16_t)(ip_hlen + TCP_HLEN)) {
        return false;
    }

    const struct tcp_hdr *tcphdr = (const struct tcp_hdr *)((const u8_t *)p->payload + ip_hlen);
    return (TCPH_FLAGS(tcphdr) & TCP_RST) != 0;
}

static bool ip4_is_icmp_unreachable(const struct pbuf *p)
{
    if (p->len < IP_HLEN) {
        return false;
    }

    const struct ip_hdr *iphdr = (const struct ip_hdr *)p->payload;
    u16_t ip_hlen = (u16_t)(IPH_HL(iphdr) << 2);

    if (IPH_PROTO(iphdr) != IP_PROTO_ICMP || p->len < (u16_t)(ip_hlen + sizeof(struct icmp_echo_hdr))) {
        return false;
    }

    /* First byte of ICMP header is type */
    const u8_t type = *((const u8_t *)p->payload + ip_hlen);
    return type == ICMP_DUR;
}

static bool ip6_is_tcp_rst(const struct pbuf *p)
{
    if (p->len < IP6_HLEN + TCP_HLEN) {
        return false;
    }

    const struct ip6_hdr *ip6hdr = (const struct ip6_hdr *)p->payload;
    /* Simple path: stack RSTs use TCP as the immediate next header. */
    if (IP6H_NEXTH(ip6hdr) != IP6_NEXTH_TCP) {
        return false;
    }

    const struct tcp_hdr *tcphdr = (const struct tcp_hdr *)((const u8_t *)p->payload + IP6_HLEN);
    return (TCPH_FLAGS(tcphdr) & TCP_RST) != 0;
}

static bool ip6_is_icmp6_unreachable(const struct pbuf *p)
{
    if (p->len < IP6_HLEN + sizeof(struct icmp6_hdr)) {
        return false;
    }

    const struct ip6_hdr *ip6hdr = (const struct ip6_hdr *)p->payload;
    if (IP6H_NEXTH(ip6hdr) != IP6_NEXTH_ICMP6) {
        return false;
    }

    const struct icmp6_hdr *icmp6hdr = (const struct icmp6_hdr *)((const u8_t *)p->payload + IP6_HLEN);
    /* Only Destination Unreachable — keep NDP / echo / PTB intact. */
    return icmp6hdr->type == ICMP6_TYPE_DUR;
}

#endif /* CONFIG_EXAMPLE_STEALTH_MODE */

#ifdef CONFIG_LWIP_IPV4

err_t example_lwip_hook_ip4_output(struct pbuf *p, const ip4_addr_t *src, const ip4_addr_t *dest,
                                   u8_t ttl, u8_t tos, u8_t proto, struct netif *netif,
                                   void *ip_options, u16_t optlen)
{
    (void)src;
    (void)dest;
    (void)ttl;
    (void)tos;
    (void)proto;
    (void)netif;
    (void)ip_options;
    (void)optlen;

#if CONFIG_EXAMPLE_STEALTH_MODE
    if (ip4_is_tcp_rst(p)) {
        ESP_LOGI(TAG, "drop IPv4 TCP RST");
        return ERR_RTE;
    }
    if (ip4_is_icmp_unreachable(p)) {
        ESP_LOGI(TAG, "drop IPv4 ICMP unreachable");
        return ERR_RTE;
    }
#else
    (void)p;
#endif

    return ERR_OK;
}

#endif /* CONFIG_LWIP_IPV4 */

#ifdef CONFIG_LWIP_IPV6

err_t example_lwip_hook_ip6_output(struct pbuf *p, const ip6_addr_t *src, const ip6_addr_t *dest,
                                   u8_t hl, u8_t tc, u8_t nexth, struct netif *netif)
{
    (void)src;
    (void)dest;
    (void)hl;
    (void)tc;
    (void)nexth;
    (void)netif;

#if CONFIG_EXAMPLE_STEALTH_MODE
    if (ip6_is_tcp_rst(p)) {
        ESP_LOGI(TAG, "drop IPv6 TCP RST");
        return ERR_RTE;
    }
    if (ip6_is_icmp6_unreachable(p)) {
        ESP_LOGI(TAG, "drop IPv6 ICMP unreachable");
        return ERR_RTE;
    }
#else
    (void)p;
#endif

    return ERR_OK;
}

#endif /* CONFIG_LWIP_IPV6 */
