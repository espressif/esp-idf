/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "unity.h"
#include "esp_eth_spec.h"
#include "esp_eth_sublayer.h"
#include "esp_eth_sublayer_core.h"
#include "esp_eth_sublayer_vlan.h"
#include "test_sublayer_common.h"

static esp_netif_t *create_eth_netif_with_mtu(sublayer_test_ctx_t *ctx,
                                               const char *if_key,
                                               const char *if_desc,
                                               uint16_t mtu)
{
    esp_netif_inherent_config_t base_cfg = ESP_NETIF_INHERENT_DEFAULT_ETH();
    base_cfg.if_key = if_key;
    base_cfg.if_desc = if_desc;
    base_cfg.mtu = mtu;
    esp_netif_config_t netif_cfg = {
        .base = &base_cfg,
        .driver = NULL,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
    };
    esp_netif_t *netif = esp_netif_new(&netif_cfg);
    TEST_ASSERT_NOT_NULL(netif);
    TEST_ASSERT_LESS_THAN(SUBLAYER_TEST_MAX_NETIFS, ctx->netif_count);
    ctx->netifs[ctx->netif_count++] = netif;
    return netif;
}

TEST_CASE("sublayer validates and reapplies transformed-frame MTU budget",
          "[sublayer_mtu]")
{
    sublayer_test_ctx_t ctx = {0};
    sublayer_test_create_event_loop(&ctx);
    sublayer_test_init_ethernet(&ctx);
    sublayer_test_register_l2tap(&ctx);
    sublayer_test_register_ctx(&ctx);

    esp_eth_sublayer_config_t cfg = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    cfg.eth_handle = ctx.eth_handles[0];

    /* The largest accepted overhead leaves the stack-neutral 1280-byte floor.
     * One byte more is an impossible configuration and must fail before any
     * child attaches. */
    cfg.netif_mtu_overhead = ESP_ETH_SUBLAYER_MAX_NETIF_MTU_OVERHEAD;
    esp_eth_sublayer_handle_t boundary_sub = NULL;
    TEST_ESP_OK(esp_eth_sublayer_new(&cfg, &boundary_sub));
    TEST_ESP_OK(esp_eth_sublayer_del(boundary_sub));
    boundary_sub = NULL;

    cfg.netif_mtu_overhead = ESP_ETH_SUBLAYER_MAX_NETIF_MTU_OVERHEAD + 1;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, esp_eth_sublayer_new(&cfg, &boundary_sub));
    TEST_ASSERT_NULL(boundary_sub);

    cfg.netif_mtu_overhead = 32;
    TEST_ESP_OK(esp_eth_sublayer_new(&cfg, &ctx.sub));

    esp_eth_sublayer_vlan_handle_t untagged = NULL;
    esp_eth_sublayer_vlan_handle_t tagged = NULL;
    esp_eth_sublayer_vlan_handle_t tagged_default = NULL;
    TEST_ESP_OK(esp_eth_sublayer_vlan_add(ctx.sub, ESP_ETH_SUBLAYER_UNTAGGED_VID, &untagged));
    TEST_ESP_OK(esp_eth_sublayer_vlan_add(ctx.sub, 101, &tagged));
    TEST_ESP_OK(esp_eth_sublayer_vlan_add(ctx.sub, 102, &tagged_default));

    esp_netif_t *plain_netif = sublayer_test_create_eth_netif(&ctx, "ETH_MTU_PLAIN", "eth_mtu_plain");
    esp_netif_t *tagged_netif = create_eth_netif_with_mtu(&ctx, "ETH_MTU_VLAN", "eth_mtu_vlan", 1400);
    esp_netif_t *tagged_default_netif =
        sublayer_test_create_eth_netif(&ctx, "ETH_MTU_VLAN_DEF", "eth_mtu_vlan_default");
    TEST_ESP_OK(esp_netif_attach(plain_netif, untagged));
    TEST_ESP_OK(esp_netif_attach(tagged_netif, tagged));
    TEST_ESP_OK(esp_netif_attach(tagged_default_netif, tagged_default));

    /* Preserve the normal pre-start state; the configured MTU is applied
     * when the network interface starts, not by post-attach. */
    uint16_t mtu = UINT16_MAX;
    TEST_ESP_OK(esp_netif_get_mtu(plain_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(0, mtu);
    TEST_ESP_OK(esp_netif_get_mtu(tagged_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(0, mtu);
    TEST_ESP_OK(esp_netif_get_mtu(tagged_default_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(0, mtu);

    /* START initializes each stack MTU. The transform budget caps the default
     * MTU but must not raise the explicitly configured smaller child MTU. */
    sublayer_test_start_and_wait_connect(&ctx);
    TEST_ESP_OK(esp_netif_get_mtu(plain_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(ETH_MAX_PAYLOAD_LEN - 32, mtu);
    TEST_ESP_OK(esp_netif_get_mtu(tagged_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(1400, mtu);
    TEST_ESP_OK(esp_netif_get_mtu(tagged_default_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(ETH_MAX_PAYLOAD_LEN - 32, mtu);

    /* Reapplying the budget must lower an unsafe MTU but never raise a
     * smaller application-selected value. */
    TEST_ESP_OK(esp_netif_set_mtu(plain_netif, 1300));
    TEST_ESP_OK(eth_vlan_apply_mtu_overhead(untagged, plain_netif));
    TEST_ESP_OK(esp_netif_get_mtu(plain_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(1300, mtu);

    TEST_ESP_OK(esp_netif_set_mtu(plain_netif, ETH_MAX_PAYLOAD_LEN));
    TEST_ESP_OK(eth_vlan_apply_mtu_overhead(untagged, plain_netif));
    TEST_ESP_OK(esp_netif_get_mtu(plain_netif, &mtu));
    TEST_ASSERT_EQUAL_UINT16(ETH_MAX_PAYLOAD_LEN - 32, mtu);

    sublayer_test_teardown(&ctx);
    sublayer_test_unregister_ctx();
}
