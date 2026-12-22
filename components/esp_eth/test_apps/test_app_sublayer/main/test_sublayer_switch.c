/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "test_sublayer_common.h"
#include "ethernet_init.h"
#include "unity.h"

static struct {
    esp_err_t init_result;
    void *ctx;
    unsigned init_calls;
    unsigned deinit_calls;
} s_tag;

static esp_err_t tag_init(esp_eth_handle_t host, esp_eth_handle_t *ports, uint32_t count, void **ctx)
{
    TEST_ASSERT_NOT_NULL(host);
    TEST_ASSERT_NOT_NULL(ports);
    TEST_ASSERT_GREATER_THAN(0, count);
    s_tag.init_calls++;
    *ctx = s_tag.ctx;
    return s_tag.init_result;
}

static esp_err_t tag_deinit(void *ctx)
{
    TEST_ASSERT_EQUAL_PTR(s_tag.ctx, ctx);
    s_tag.deinit_calls++;
    return ESP_OK;
}

TEST_CASE("sublayer switch init failure and lifecycle", "[sublayer_switch]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_register_ctx(&base);
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);

    esp_eth_sublayer_config_t sub_cfg = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    sub_cfg.eth_handle = base.eth_handles[0];
    TEST_ESP_OK(esp_eth_sublayer_new(&sub_cfg, &base.sub));

    // Reuse the installed driver to exercise all 32 reference-mask bits without
    // requiring a physical switch or 32 independent Ethernet controllers.
    esp_eth_handle_t ports[33];
    for (size_t i = 0; i < 33; i++) {
        ports[i] = base.eth_handles[0];
    }
    esp_eth_sublayer_switch_config_t cfg = {
        .tag_process_init = tag_init,
        .tag_process_deinit = tag_deinit,
        .host_eth_handle = base.eth_handles[0],
        .port_eth_handles = ports,
        .ports_count = 2,
    };
    esp_eth_sublayer_switch_handle_t sw = NULL;
    s_tag.init_result = ESP_OK;
    s_tag.ctx = &s_tag;
    s_tag.init_calls = 0;
    s_tag.deinit_calls = 0;

    // A later NULL port must release earlier references without calling either
    // callback. In particular, deinit must not receive the zeroed context.
    ports[1] = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_eth_sublayer_switch_add(base.sub, &cfg, &sw));
    TEST_ASSERT_NULL(sw);
    TEST_ASSERT_EQUAL(0, s_tag.init_calls);
    TEST_ASSERT_EQUAL(0, s_tag.deinit_calls);
    ports[1] = base.eth_handles[0];

    // Even if a failed init writes a non-NULL context, its cleanup belongs to
    // the callback, and the sublayer must not invoke deinit.
    s_tag.init_result = ESP_FAIL;
    TEST_ASSERT_EQUAL(ESP_FAIL, esp_eth_sublayer_switch_add(base.sub, &cfg, &sw));
    TEST_ASSERT_NULL(sw);
    TEST_ASSERT_EQUAL(1, s_tag.init_calls);
    TEST_ASSERT_EQUAL(0, s_tag.deinit_calls);

    cfg.ports_count = 33;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_eth_sublayer_switch_add(base.sub, &cfg, &sw));
    TEST_ASSERT_EQUAL(1, s_tag.init_calls);

    // Successful initialization may return NULL. It still requires deinit.
    cfg.ports_count = 32;
    s_tag.init_result = ESP_OK;
    s_tag.ctx = NULL;
    TEST_ESP_OK(esp_eth_sublayer_switch_add(base.sub, &cfg, &sw));
    TEST_ASSERT_NOT_NULL(sw);
    TEST_ASSERT_EQUAL(2, s_tag.init_calls);
    esp_eth_sublayer_switch_handle_t duplicate = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_sublayer_switch_add(base.sub, &cfg, &duplicate));
    TEST_ASSERT_NULL(duplicate);
    TEST_ASSERT_EQUAL(2, s_tag.init_calls);
    TEST_ESP_OK(esp_eth_sublayer_switch_del(sw));
    TEST_ASSERT_EQUAL(1, s_tag.deinit_calls);

    // The sublayer is reusable after deletion and owns an attached switch's
    // cleanup when the sublayer itself is deleted.
    s_tag.ctx = &s_tag;
    TEST_ESP_OK(esp_eth_sublayer_switch_add(base.sub, &cfg, &sw));
    TEST_ESP_OK(esp_eth_sublayer_del(base.sub));
    base.sub = NULL;
    TEST_ASSERT_EQUAL(3, s_tag.init_calls);
    TEST_ASSERT_EQUAL(2, s_tag.deinit_calls);

    // Uninstall succeeds only if every switch and sublayer reference was
    // released, including those acquired before either failure above.
    TEST_ESP_OK(ethernet_deinit_all(base.eth_handles));
    base.eth_handles = NULL;
    base.eth_cnt = 0;
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}
