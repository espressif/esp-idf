/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <stdio.h>
#include <string.h>
#include "unity.h"
#include "unity_fixture.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_event.h"
#include "esp_netif_net_stack.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "esp_wifi_netif.h"
#include "sdkconfig.h"
#include "test_utils.h"
#include "memory_checks.h"
#include "lwip/netif.h"
#include "lwip/ip.h"
#include "lwip/esp_pbuf_ref.h"
#include "esp_netif_test.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sntp/sntp_get_set_time.h"

TEST_GROUP(esp_netif);

TEST_SETUP(esp_netif)
{
    test_utils_record_free_mem();
    TEST_ESP_OK(test_utils_set_leak_level(0, ESP_LEAK_TYPE_CRITICAL, ESP_COMP_LEAK_GENERAL));
}

TEST_TEAR_DOWN(esp_netif)
{
    test_utils_finish_and_evaluate_leaks(test_utils_get_leak_level(ESP_LEAK_TYPE_WARNING, ESP_COMP_LEAK_ALL),
                                         test_utils_get_leak_level(ESP_LEAK_TYPE_CRITICAL, ESP_COMP_LEAK_ALL));
}

TEST(esp_netif, init_and_destroy)
{
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_WIFI_STA();
    esp_netif_t *esp_netif = esp_netif_new(NULL);

    TEST_ASSERT_EQUAL(NULL, esp_netif);
    esp_netif = esp_netif_new(&cfg);
    TEST_ASSERT_NOT_EQUAL(NULL, esp_netif);

    esp_netif_destroy(esp_netif);
}

TEST(esp_netif, init_and_destroy_sntp)
{
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("127.0.0.1");
    config.start = false;
    TEST_ESP_OK(esp_netif_sntp_init(&config));
    // Cannot initialize multiple times
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_sntp_init(&config));
    // Try again to see that the state didn't change
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_sntp_init(&config));
    esp_netif_sntp_deinit();

    // Can initialize again once it's destroyed
    TEST_ESP_OK(esp_netif_sntp_init(&config));

    // Test the reachability API
    size_t reachability = 0;
    // Invalid state is expected since SNTP service didn't start
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_netif_sntp_reachability(0, &reachability));
    esp_netif_sntp_deinit();
}

static SemaphoreHandle_t s_sntp_evt_sem;
static void sntp_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
    if (s_sntp_evt_sem) {
        xSemaphoreGive(s_sntp_evt_sem);
    }
}

TEST(esp_netif, sntp_posts_time_sync_event)
{
    test_case_uses_tcpip();
    TEST_ESP_OK(esp_event_loop_create_default());

    // Register handler for NETIF_SNTP_EVENT
    s_sntp_evt_sem = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sntp_evt_sem);
    TEST_ESP_OK(esp_event_handler_register(NETIF_SNTP_EVENT, NETIF_SNTP_TIME_SYNC, &sntp_event_handler, NULL));

    // Initialize esp-netif SNTP (no auto-start needed for this test)
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("127.0.0.1");
    config.start = false;
    TEST_ESP_OK(esp_netif_sntp_init(&config));

    // Trigger the SNTP time sync callback path artificially
    sntp_set_system_time(1, 0);

    // Wait for event to be posted
    TEST_ASSERT_EQUAL(pdTRUE, xQueueSemaphoreTake(s_sntp_evt_sem, pdMS_TO_TICKS(1000)));

    // Cleanup
    esp_netif_sntp_deinit();
    TEST_ESP_OK(esp_event_handler_unregister(NETIF_SNTP_EVENT, NETIF_SNTP_TIME_SYNC, &sntp_event_handler));
    vSemaphoreDelete(s_sntp_evt_sem);
    s_sntp_evt_sem = NULL;
    TEST_ESP_OK(esp_event_loop_delete_default());
}

TEST(esp_netif, convert_ip_addresses)
{
    const char *ipv4_src[] = {"127.168.1.1", "255.255.255.0", "305.500.721.801", "127.168.1..", "abc.def.***.ddd"};
    esp_ip4_addr_t ipv4;
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_str_to_ip4(ipv4_src[0], &ipv4));
    TEST_ASSERT_EQUAL(ipv4.addr, ESP_IP4TOADDR(127, 168, 1, 1));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_str_to_ip4(ipv4_src[1], &ipv4));
    TEST_ASSERT_EQUAL(ipv4.addr, ESP_IP4TOADDR(255, 255, 255, 0));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_str_to_ip4(ipv4_src[2], &ipv4));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_str_to_ip4(ipv4_src[3], &ipv4));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_str_to_ip4(ipv4_src[4], &ipv4));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_netif_str_to_ip4(NULL, &ipv4));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_netif_str_to_ip4(ipv4_src[0], NULL));

    const char *ipv6_src[] = {"127:168:6:8:188:65:1:0", "255:255:255:0:0:0:65:56", "305:500:721:888:777:458:555:666", "EFGH.127:168::55"};
    esp_ip6_addr_t ipv6;
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_str_to_ip6(ipv6_src[0], &ipv6));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_str_to_ip6(ipv6_src[1], &ipv6));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_str_to_ip6(ipv6_src[2], &ipv6));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_str_to_ip6(ipv6_src[3], &ipv6));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_netif_str_to_ip6(NULL, &ipv6));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_netif_str_to_ip6(ipv6_src[0], NULL));
}

TEST(esp_netif, get_from_if_key)
{
    get_from_if_key();
}

// This is a private esp-netif API, but include here to test it
bool esp_netif_is_netif_listed(esp_netif_t *esp_netif);

TEST(esp_netif, create_delete_multiple_netifs)
{
    create_delete_multiple_netifs();
}

static bool desc_matches_with(esp_netif_t *netif, void *ctx)
{
    return strcmp(ctx, esp_netif_get_desc(netif)) == 0;
}

/*
 * This test validates esp_netif_find_if() API by searching in the list of netifs
 * by their description using the predicate function desc_matches_with() above.
 * These netifs have the same key and description, so we can use esp_netif_get_handle_from_ifkey()
 * to validate the test.
 */
TEST(esp_netif, find_netifs)
{
    // Create some interfaces
    const char* if_keys[] = { "if1", "if2", "if3", "if4", "if5"};
    const int nr_of_netifs = sizeof(if_keys)/sizeof(char*);
    esp_netif_t *netifs[nr_of_netifs];

    for (int i=0; i<nr_of_netifs; ++i) {
        // Create all interfaces, the same string is used as a key and as description
        esp_netif_inherent_config_t base_netif_config = { .if_key = if_keys[i], .if_desc = if_keys[i] };
        esp_netif_config_t cfg = { .base = &base_netif_config, .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA };
        netifs[i] = esp_netif_new(&cfg);
        TEST_ASSERT_NOT_NULL(netifs[i]);
    }

    // not found
    esp_netif_t *found_netif = esp_netif_find_if(desc_matches_with, "not_present");
    TEST_ASSERT_EQUAL(found_netif, NULL);

    // should find the same netif, as returned from esp_netif_get_handle_from_ifkey(), as the key is the same as description
    for (int i=0; i<nr_of_netifs; ++i) {
        found_netif = esp_netif_find_if(desc_matches_with, (void*)if_keys[i]);
        TEST_ASSERT_EQUAL(found_netif, esp_netif_get_handle_from_ifkey(if_keys[i]));
    }

    // destroy one by one and check it's cannot be find per its description
    for (int i=0; i<nr_of_netifs; ++i) {
        esp_netif_destroy(netifs[i]);
        found_netif = esp_netif_find_if(desc_matches_with, (void*)if_keys[i]);
        TEST_ASSERT_EQUAL(found_netif, NULL);
    }
}

static esp_err_t dummy_transmit(void* hd, void *buf, size_t length)
{
    return ESP_OK;
}

static SemaphoreHandle_t s_netif_up_sem;
static SemaphoreHandle_t s_netif_down_sem;
static volatile int s_netif_up_count;
static volatile int s_netif_down_count;

static void netif_status_evt_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == IP_EVENT_NETIF_UP) {
        s_netif_up_count++;
        if (s_netif_up_sem) {
            xSemaphoreGive(s_netif_up_sem);
        }
    } else if (id == IP_EVENT_NETIF_DOWN) {
        s_netif_down_count++;
        if (s_netif_down_sem) {
            xSemaphoreGive(s_netif_down_sem);
        }
    }
}

TEST(esp_netif, unified_netif_status_event)
{
    test_case_uses_tcpip();
    TEST_ESP_OK(esp_event_loop_create_default());

    s_netif_up_sem = xSemaphoreCreateBinary();
    s_netif_down_sem = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_netif_up_sem);
    TEST_ASSERT_NOT_NULL(s_netif_down_sem);
    s_netif_up_count = 0;
    s_netif_down_count = 0;

    TEST_ESP_OK(esp_event_handler_register(IP_EVENT, IP_EVENT_NETIF_UP, &netif_status_evt_handler, NULL));
    TEST_ESP_OK(esp_event_handler_register(IP_EVENT, IP_EVENT_NETIF_DOWN, &netif_status_evt_handler, NULL));

    // Create a simple netif (no real driver needed)
    esp_netif_driver_ifconfig_t driver_config = { .handle = (void*)1, .transmit = dummy_transmit };
    esp_netif_inherent_config_t base_netif_config = { .if_key = "if_status", .if_desc = "if_status" };
    esp_netif_config_t cfg = { .base = &base_netif_config, .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA, .driver = &driver_config };
    esp_netif_t *netif = esp_netif_new(&cfg);
    TEST_ASSERT_NOT_NULL(netif);

    // Bring interface up (should emit exactly one NETIF_UP)
    esp_netif_action_start(netif, NULL, 0, NULL);
    esp_netif_action_connected(netif, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(pdTRUE, xQueueSemaphoreTake(s_netif_up_sem, pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(50));
    TEST_ASSERT_EQUAL(1, s_netif_up_count);
    TEST_ASSERT_EQUAL(0, s_netif_down_count);

    // Bring interface down (should emit exactly one NETIF_DOWN)
    esp_netif_action_disconnected(netif, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(pdTRUE, xQueueSemaphoreTake(s_netif_down_sem, pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(50));
    TEST_ASSERT_EQUAL(1, s_netif_down_count);
    TEST_ASSERT_EQUAL(1, s_netif_up_count);

    // Bring up again (should increment up count to 2)
    esp_netif_action_connected(netif, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(pdTRUE, xQueueSemaphoreTake(s_netif_up_sem, pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(50));
    TEST_ASSERT_EQUAL(2, s_netif_up_count);
    TEST_ASSERT_EQUAL(1, s_netif_down_count);

    // Cleanup
    TEST_ESP_OK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_NETIF_UP, &netif_status_evt_handler));
    TEST_ESP_OK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_NETIF_DOWN, &netif_status_evt_handler));
    vSemaphoreDelete(s_netif_up_sem);
    vSemaphoreDelete(s_netif_down_sem);
    s_netif_up_sem = s_netif_down_sem = NULL;

    esp_netif_destroy(netif);
    TEST_ESP_OK(esp_event_loop_delete_default());
}

/*
 * A plain lwIP netif (not created by esp-netif) whose netif->state points to the
 * driver's own data. esp-netif's global lwIP ext callback must leave it alone:
 * no crash, no writes into the driver data, no esp-netif events.
 */
#define FOREIGN_STATE_PATTERN 0xA5

static uint8_t s_foreign_state[128];

static err_t foreign_output(struct netif *netif, struct pbuf *p, const ip4_addr_t *ipaddr)
{
    (void)netif; (void)p; (void)ipaddr;
    return ERR_OK;
}

#if LWIP_IPV6
static err_t foreign_output_ip6(struct netif *netif, struct pbuf *p, const ip6_addr_t *ipaddr)
{
    (void)netif; (void)p; (void)ipaddr;
    return ERR_OK;
}
#endif

static err_t foreign_netif_init(struct netif *netif)
{
    netif->name[0] = 'f';
    netif->name[1] = 'x';
    netif->mtu = 1420;
    netif->flags = 0;
    netif->output = foreign_output;
#if LWIP_IPV6
    netif->output_ip6 = foreign_output_ip6;
#endif
    return ERR_OK;
}

static esp_err_t foreign_netif_cycle(void *ctx)
{
    struct netif *nif = ctx;
    ip4_addr_t ip, mask, gw;
    IP4_ADDR(&ip, 10, 99, 0, 2);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    IP4_ADDR(&gw, 10, 99, 0, 1);
    if (netif_add(nif, NULL, NULL, NULL, s_foreign_state, foreign_netif_init, ip_input) == NULL) {
        return ESP_FAIL;
    }
    netif_set_addr(nif, &ip, &mask, &gw);
    netif_set_up(nif);
    netif_set_link_up(nif);
    netif_set_link_down(nif);
    netif_set_down(nif);
    netif_remove(nif);
    return ESP_OK;
}

TEST(esp_netif, foreign_lwip_netif_ignored)
{
    test_case_uses_tcpip();
    TEST_ESP_OK(esp_event_loop_create_default());
    s_netif_up_count = 0;
    s_netif_down_count = 0;
    TEST_ESP_OK(esp_event_handler_register(IP_EVENT, IP_EVENT_NETIF_UP, &netif_status_evt_handler, NULL));
    TEST_ESP_OK(esp_event_handler_register(IP_EVENT, IP_EVENT_NETIF_DOWN, &netif_status_evt_handler, NULL));

    // Creating an esp-netif registers the global lwIP ext callback
    esp_netif_driver_ifconfig_t driver_config = { .handle = (void*)1, .transmit = dummy_transmit };
    esp_netif_inherent_config_t base_netif_config = { .if_key = "if_foreign", .if_desc = "if_foreign" };
    esp_netif_config_t cfg = { .base = &base_netif_config, .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA, .driver = &driver_config };
    esp_netif_t *esp_netif = esp_netif_new(&cfg);
    TEST_ASSERT_NOT_NULL(esp_netif);

    memset(s_foreign_state, FOREIGN_STATE_PATTERN, sizeof(s_foreign_state));
    struct netif foreign = { 0 };
    TEST_ESP_OK(esp_netif_tcpip_exec(foreign_netif_cycle, &foreign));
    vTaskDelay(pdMS_TO_TICKS(50));

    // The driver data behind netif->state must be untouched
    for (size_t i = 0; i < sizeof(s_foreign_state); i++) {
        TEST_ASSERT_EQUAL_HEX8(FOREIGN_STATE_PATTERN, s_foreign_state[i]);
    }
    // ...and no esp-netif status event may be posted for the foreign netif
    TEST_ASSERT_EQUAL(0, s_netif_up_count);
    TEST_ASSERT_EQUAL(0, s_netif_down_count);

    TEST_ESP_OK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_NETIF_UP, &netif_status_evt_handler));
    TEST_ESP_OK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_NETIF_DOWN, &netif_status_evt_handler));
    esp_netif_destroy(esp_netif);
    TEST_ESP_OK(esp_event_loop_delete_default());
}

#ifdef CONFIG_ESP_WIFI_ENABLED
/*
 * This test creates a default WiFi station and checks all possible transitions
 * of the DHCP client used by the station.
 */
TEST(esp_netif, dhcp_client_state_transitions_wifi_sta)
{
    // init default wifi netif
    test_case_uses_tcpip();
    TEST_ESP_OK(nvs_flash_init());
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_WIFI_STA();
    esp_netif_t *sta = esp_netif_new(&cfg);
    TEST_ASSERT_NOT_NULL(sta);
    esp_netif_attach_wifi_station(sta);
    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    TEST_ESP_OK(esp_wifi_init(&wifi_cfg));

    esp_netif_dhcp_status_t state;

    // testing DHCP states per netif state transitions
    esp_netif_action_start(sta, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_get_status(sta, &state));

    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_INIT, state);
    esp_netif_action_connected(sta, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // test manual DHCP state transitions using dhcpc-start/stop API
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_stop(sta));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STOPPED, state);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_start(sta));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STARTED, state);
    TEST_ASSERT_EQUAL(ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED, esp_netif_dhcpc_start(sta));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // stop the netif and test dhcp state update
    esp_netif_action_stop(sta, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcpc_get_status(sta, &state));

    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_INIT, state);

    // destroy default wifi netif
    esp_netif_destroy(sta);
    TEST_ASSERT(esp_wifi_stop() == ESP_OK);
    TEST_ASSERT(esp_wifi_deinit() == ESP_OK);
    nvs_flash_deinit();
}
#endif // CONFIG_ESP_WIFI_ENABLED

#if defined(CONFIG_ESP_WIFI_ENABLED) && defined(CONFIG_ESP_WIFI_SOFTAP_SUPPORT)
/*
 * This test creates a default WiFi AP and checks all possible transitions
 * of the DHCP server used by the soft AP.
 */
TEST(esp_netif, dhcp_server_state_transitions_wifi_ap)
{
    // init default wifi netif
    test_case_uses_tcpip();
    TEST_ESP_OK(nvs_flash_init());
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_WIFI_AP();
    esp_netif_t *ap = esp_netif_new(&cfg);
    TEST_ASSERT_NOT_NULL(ap);
    esp_netif_attach_wifi_station(ap);
    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    TEST_ESP_OK(esp_wifi_init(&wifi_cfg));

    esp_netif_dhcp_status_t state;

    // testing DHCP server states per netif state transitions
    esp_netif_action_start(ap, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // test manual DHCP state transitions using dhcps-start/stop API
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcps_stop(ap));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STOPPED, state);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcps_start(ap));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STARTED, state);
    TEST_ASSERT_EQUAL(ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED, esp_netif_dhcps_start(ap));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // stop the netif and test dhcp state update
    esp_netif_action_stop(ap, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_INIT, state);

    // destroy default wifi netif
    esp_netif_destroy(ap);
    TEST_ASSERT(esp_wifi_stop() == ESP_OK);
    TEST_ASSERT(esp_wifi_deinit() == ESP_OK);
    nvs_flash_deinit();
}

/*
 * This test creates a default mesh interfaces and checks all possible transitions
 * of the DHCP client and server used by these netifs.
 */
TEST(esp_netif, dhcp_server_state_transitions_mesh)
{
    esp_netif_t *ap = NULL;
    esp_netif_t *sta = NULL;
    esp_netif_dhcp_status_t state;

    // init two mesh network interfaces
    test_case_uses_tcpip();
    TEST_ESP_OK(nvs_flash_init());
    TEST_ESP_OK(esp_event_loop_create_default());
    TEST_ESP_OK(esp_netif_create_default_wifi_mesh_netifs(&sta, &ap));
    TEST_ASSERT_NOT_NULL(sta);
    TEST_ASSERT_NOT_NULL(ap);
    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    TEST_ESP_OK(esp_wifi_init(&wifi_cfg));

    // test both server and client are *not* STARTED after interfaces created
    TEST_ESP_OK(esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);
    TEST_ESP_OK(esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // test both server and client are still *not* STARTED after start
    esp_netif_action_start(ap, NULL, 0, NULL);
    esp_netif_action_start(sta, NULL, 0, NULL);
    TEST_ESP_OK(esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);
    TEST_ESP_OK(esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // test both server and client are still *not* STARTED even after connect
    esp_netif_action_connected(ap, NULL, 0, NULL);
    esp_netif_action_connected(sta, NULL, 0, NULL);
    TEST_ESP_OK(esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);
    TEST_ESP_OK(esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // test station gets promoted to be a root (so DHCP client started manually) and client is in STATED state
    esp_netif_dhcpc_start(sta);
    esp_netif_action_connected(sta, NULL, 0, NULL);
    TEST_ESP_OK(esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_EQUAL(ESP_NETIF_DHCP_STARTED, state);
    esp_netif_dhcpc_stop(sta);

    // test both server and client are still *not* STARTED even after stop
    esp_netif_action_stop(sta, NULL, 0, NULL);
    esp_netif_action_stop(ap, NULL, 0, NULL);
    TEST_ESP_OK(esp_netif_dhcpc_get_status(sta, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);
    TEST_ESP_OK(esp_netif_dhcps_get_status(ap, &state));
    TEST_ASSERT_NOT_EQUAL(ESP_NETIF_DHCP_STARTED, state);

    // destroy event_loop, netifs, wifi, nvs
    TEST_ESP_OK(esp_event_loop_delete_default());
    esp_netif_destroy(ap);
    esp_netif_destroy(sta);
    TEST_ASSERT(esp_wifi_stop() == ESP_OK);
    TEST_ASSERT(esp_wifi_deinit() == ESP_OK);
    nvs_flash_deinit();
}
#endif // CONFIG_ESP_WIFI_ENABLED && CONFIG_ESP_WIFI_SOFTAP_SUPPORT

#ifdef CONFIG_ESP_WIFI_ENABLED
/*
 * This checks some semi-public API for null dereference
 */
TEST(esp_netif, wifi_netif_api_null_deref)
{
    esp_wifi_destroy_if_driver(NULL);   // returns void: just checking if won't crash
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_wifi_get_if_mac(NULL, NULL));
    TEST_ASSERT_NOT_EQUAL(true, esp_wifi_is_if_ready_when_started(NULL));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_wifi_register_if_rxcb(NULL, NULL, NULL));
}

/*
 * This test validates convenience API esp_netif_create_wifi() which creates WiFi station
 * or API with the specified inherent network config.
 */
TEST(esp_netif, create_custom_wifi_interfaces)
{
    esp_netif_t *ap = NULL;
    esp_netif_t *sta = NULL;
    uint8_t configured_mac[6] = {1, 2, 3, 4, 5, 6};
    uint8_t actual_mac[6] = { 0 };

    // create customized station
    esp_netif_inherent_config_t esp_netif_config = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    esp_netif_config.if_desc = "custom wifi station";
    esp_netif_config.route_prio = 1;
    sta = esp_netif_create_wifi(WIFI_IF_STA, &esp_netif_config);
    TEST_ASSERT_NOT_NULL(sta);
    TEST_ASSERT_EQUAL_STRING("custom wifi station", esp_netif_get_desc(sta));
    TEST_ASSERT_EQUAL(1, esp_netif_get_route_prio(sta));

    // create customized access point
    esp_netif_inherent_config_t esp_netif_config2 = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    esp_netif_config2.if_desc = "custom wifi ap";
    esp_netif_config2.route_prio = 10;
    memcpy(esp_netif_config2.mac, configured_mac, 6);

    ap = esp_netif_create_wifi(WIFI_IF_AP, &esp_netif_config2);
    TEST_ASSERT_NOT_NULL(ap);
    TEST_ASSERT_EQUAL_STRING( "custom wifi ap", esp_netif_get_desc(ap));
    TEST_ASSERT_EQUAL(10, esp_netif_get_route_prio(ap));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_mac(ap, actual_mac));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(configured_mac, actual_mac, 6);

    esp_wifi_destroy_if_driver(esp_netif_get_io_driver(ap));
    esp_wifi_destroy_if_driver(esp_netif_get_io_driver(sta));
    esp_netif_destroy(ap);
    esp_netif_destroy(sta);
}

TEST(esp_netif, create_destroy_default_wifi)
{
    // Helper constants to refer default STA and AP's params
    static const esp_netif_inherent_config_t default_sta_cfg = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    static const esp_netif_inherent_config_t default_ap_cfg = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    TEST_ESP_OK(esp_event_loop_create_default());

    // create default station
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();

    // check it gets created and has default params
    TEST_ASSERT_NOT_NULL(sta);
    TEST_ASSERT_EQUAL_STRING(default_sta_cfg.if_desc, esp_netif_get_desc(sta));
    TEST_ASSERT_EQUAL(default_sta_cfg.route_prio, esp_netif_get_route_prio(sta));

    // create default access point
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();

    // check it gets created and has default params
    TEST_ASSERT_NOT_NULL(ap);
    TEST_ASSERT_EQUAL_STRING(default_ap_cfg.if_desc, esp_netif_get_desc(ap));
    TEST_ASSERT_EQUAL(default_ap_cfg.route_prio, esp_netif_get_route_prio(ap));

    // destroy the station
    esp_netif_destroy_default_wifi(sta);
    // destroy the AP
    esp_netif_destroy_default_wifi(ap);

    // quick check on create-destroy cycle of the default station again
    sta = NULL;
    sta = esp_netif_create_default_wifi_sta();
    TEST_ASSERT_NOT_NULL(sta);
    esp_netif_destroy_default_wifi(sta);
    TEST_ESP_OK(esp_event_loop_delete_default());
}

TEST(esp_netif, get_set_hostname)
{
    const char *hostname;
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_WIFI_STA();

    test_case_uses_tcpip();
    esp_netif_t *esp_netif = esp_netif_new(&cfg);

    // specific hostname not set yet, get_hostname should fail
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_get_hostname(esp_netif, &hostname));

    TEST_ASSERT_NOT_NULL(esp_netif);
    esp_netif_attach_wifi_station(esp_netif);

    esp_netif_action_start(esp_netif, NULL, 0, NULL);

    // specific hostname not set yet, but if started, get_hostname to return default config value
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_hostname(esp_netif, &hostname));
    TEST_ASSERT_EQUAL_STRING(hostname, CONFIG_LWIP_LOCAL_HOSTNAME);

    // specific hostname set and get
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_set_hostname(esp_netif, "new_name"));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_hostname(esp_netif, &hostname));
    TEST_ASSERT_EQUAL_STRING(hostname, "new_name");

    // test that setting the long name is refused and the previously set value retained
#define ESP_NETIF_HOSTNAME_MAX_SIZE    32
    char long_name[ESP_NETIF_HOSTNAME_MAX_SIZE + 2] = { 0 };
    memset(long_name, 'A', ESP_NETIF_HOSTNAME_MAX_SIZE+1); // construct the long name
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_set_hostname(esp_netif, long_name));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_hostname(esp_netif, &hostname));
    TEST_ASSERT_EQUAL_STRING(hostname, "new_name");

    esp_netif_destroy(esp_netif);
}
#endif // CONFIG_ESP_WIFI_ENABLED

/*
 * This test validates the route priority of multiple netifs. It checks that the default route (default netif)
 * is set correctly for the netifs according to their `route_prio` value and `link_up` state.
 * - We create 10 netifs with prios: 0, 1, 2, 3, 4, 0, 0, ...., 0 (netifs[nr_of_netifs/2] has max_prio)
 * - We check the default netif is correct after bringing it down/up, overriding it
 * - We destroy the default netif and check again
 * - We set and clear a manual override, then check if we are back to using auto-selection
 * - We modify route_prio without changing the interface state, then explicitly re-evaluate the default netif
 * - We destroy the remaining netifs
 */
TEST(esp_netif, route_priority)
{
    test_case_uses_tcpip();
    // interface key has to be a unique identifier
    const char *if_keys[] = {"if0", "if1", "if2", "if3", "if4", "if5", "if6", "if7", "if8", "if9"};
    const int nr_of_netifs = sizeof(if_keys) / sizeof(char *);
    esp_netif_t *netifs[nr_of_netifs];
    esp_netif_driver_ifconfig_t driver_config = { .handle =  (void*)1, .transmit = dummy_transmit };
    // create 10 netifs with different route prio
    int max_prio_i = nr_of_netifs / 2;  // index of netif with maximum route-prio
    for (int i = 0; i < nr_of_netifs; ++i) {
        esp_netif_inherent_config_t base_netif_config = { .if_key = if_keys[i],
                .route_prio = i > max_prio_i ? 0 : i };
        esp_netif_config_t cfg = {  .base = &base_netif_config,
                .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA,
                .driver = &driver_config };
        netifs[i] = esp_netif_new(&cfg);
        TEST_ASSERT_NOT_NULL(netifs[i]);
        // set the interface up and connected -- to enable the default netif based on route_prio
        esp_netif_action_start(netifs[i], 0, 0, 0);
        esp_netif_action_connected(netifs[i], 0, 0, 0);
    }
    // route_prio increases with index until max_prio_i -> check this is the default netif
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[max_prio_i]), netif_default);
    // now we stop the max_prio netif and check the default is on the previous index (max_prio-1)
    esp_netif_action_stop(netifs[max_prio_i], 0, 0, 0);
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[max_prio_i - 1]), netif_default);

    // now we override the default netif with API (which has route_prio == 0)
    int override_prio_i = nr_of_netifs - 1;  // last netif to be set-default manually
    esp_netif_set_default_netif(netifs[override_prio_i]);
    // check the configured netif is default
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[override_prio_i]), netif_default);
    // try to start/connect the previously stopped netif with max_prio
    esp_netif_action_start(netifs[max_prio_i], 0, 0, 0);
    esp_netif_action_connected(netifs[max_prio_i], 0, 0, 0);
    // and check the configured netif is still the default
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[override_prio_i]), netif_default);
    // we destroy the configured default netif
    esp_netif_destroy(netifs[override_prio_i]);
    // ...and check the max-prio netif is default now
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[max_prio_i]), netif_default);
    // stop the max_prio netif, to see the auto-default still works
    esp_netif_action_stop(netifs[max_prio_i], 0, 0, 0);
    // ...so the current default is on (max_prio-1)
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[max_prio_i - 1]), netif_default);

    // override the default with a low-prio netif, then clear the override
    // and check if the auto-selected default is restored
    int low_prio_i = max_prio_i + 1;  // netif with route_prio == 0 that is still up
    esp_netif_set_default_netif(netifs[low_prio_i]);
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[low_prio_i]), netif_default);
    TEST_ESP_OK(esp_netif_set_default_netif(NULL)); // remove override
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[max_prio_i - 1]), netif_default);

    // change route_prio at runtime: the default netif does not change until we ask for re-evaluation
    esp_netif_set_route_prio(netifs[low_prio_i], max_prio_i + 10);
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[max_prio_i - 1]), netif_default);
    // trigger default netif re-evaluation
    TEST_ESP_OK(esp_netif_set_default_netif(NULL));
    TEST_ASSERT_EQUAL_PTR(esp_netif_get_netif_impl(netifs[low_prio_i]), netif_default);

    // destroy one by one and check it's been removed
    for (int i=0; i < override_prio_i; ++i) {
        esp_netif_destroy(netifs[i]);
        TEST_ASSERT_FALSE(esp_netif_is_netif_listed(netifs[i]));
    }
}

// to probe DNS server info directly in LWIP
const ip_addr_t * dns_getserver(u8_t numdns);

TEST(esp_netif, set_get_dnsserver)
{
    // create a couple of netifs
    test_case_uses_tcpip();
    const char *if_keys[] = {"if0", "if1", "if2", "if3", "if4", "if5", "if6", "if7", "if8", "if9"};
    const int nr_of_netifs = sizeof(if_keys) / sizeof(char *);
    esp_netif_t *netifs[nr_of_netifs];
    esp_netif_driver_ifconfig_t driver_config = { .handle =  (void*)1, .transmit = dummy_transmit };
    // create 10 netifs with different route prio
    for (int i = 0; i < nr_of_netifs; ++i) {
        esp_netif_inherent_config_t base_netif_config = { .if_key = if_keys[i], .route_prio = i };
        esp_netif_config_t cfg = {  .base = &base_netif_config,
                .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA,
                .driver = &driver_config };
        netifs[i] = esp_netif_new(&cfg);
        TEST_ASSERT_NOT_NULL(netifs[i]);
        // set the interface up and connected -- to enable the default netif based on route_prio
        esp_netif_action_start(netifs[i], 0, 0, 0);
        esp_netif_action_connected(netifs[i], 0, 0, 0);
    }

    esp_netif_dns_info_t dns[2];
    esp_netif_dns_info_t get_dns;
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_str_to_ip4("1.2.3.4", &dns[0].ip.u_addr.ip4));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_str_to_ip4("5.6.7.8", &dns[1].ip.u_addr.ip4));

    // set DNS info to one netif
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_set_dns_info(netifs[3], ESP_NETIF_DNS_MAIN, &dns[0]));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_set_dns_info(netifs[3], ESP_NETIF_DNS_BACKUP, &dns[1]));
#ifndef CONFIG_ESP_NETIF_SET_DNS_PER_DEFAULT_NETIF
    // check that calling setters/getters with 'esp_netif==NULL' is invalid
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_set_dns_info(NULL, ESP_NETIF_DNS_BACKUP, &dns[1]));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_netif_get_dns_info(NULL, ESP_NETIF_DNS_BACKUP, &get_dns));

    // check that the global DNS is configured the same way
    const ip_addr_t *ip = dns_getserver(0);
    TEST_ASSERT_EQUAL(ip->u_addr.ip4.addr, dns[0].ip.u_addr.ip4.addr);
    ip = dns_getserver(1);
    TEST_ASSERT_EQUAL(ip->u_addr.ip4.addr, dns[1].ip.u_addr.ip4.addr);

    // check that we get the same DNS information for all netifs
    for (int i=0; i < nr_of_netifs; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_dns_info(netifs[i], ESP_NETIF_DNS_MAIN, &get_dns));
        TEST_ASSERT_EQUAL(get_dns.ip.u_addr.ip4.addr, dns[0].ip.u_addr.ip4.addr);
        TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_dns_info(netifs[i], ESP_NETIF_DNS_BACKUP, &get_dns));
        TEST_ASSERT_EQUAL(get_dns.ip.u_addr.ip4.addr, dns[1].ip.u_addr.ip4.addr);
    }
#else
    // check that calling setters/getters with 'esp_netif==NULL' is valid, they set/get global DNS servers
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_set_dns_info(NULL, ESP_NETIF_DNS_MAIN, &dns[0]));
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_dns_info(NULL, ESP_NETIF_DNS_BACKUP, &get_dns));
    const ip_addr_t *ip = dns_getserver(0);
    TEST_ASSERT_EQUAL(ip->u_addr.ip4.addr, dns[0].ip.u_addr.ip4.addr);
    ip = dns_getserver(1);
    TEST_ASSERT_EQUAL(ip->u_addr.ip4.addr, get_dns.ip.u_addr.ip4.addr);     // same as what we got at the esp-netif layer
    TEST_ASSERT_NOT_EQUAL(ip->u_addr.ip4.addr, dns[1].ip.u_addr.ip4.addr);  // but different from what we set earlier per netif

    // now we set the netif[3] as default one and check again
    esp_netif_set_default_netif(netifs[3]);
    ip = dns_getserver(1);
    TEST_ASSERT_EQUAL(ip->u_addr.ip4.addr, dns[1].ip.u_addr.ip4.addr);  // now the ESP_NETIF_DNS_BACKUP[3[ should be set globally

    // check that we get a different DNS server with another netif
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_dns_info(netifs[5], ESP_NETIF_DNS_MAIN, &get_dns));
    TEST_ASSERT_NOT_EQUAL(dns[0].ip.u_addr.ip4.addr, get_dns.ip.u_addr.ip4.addr);
#endif

    for (int i=0; i < nr_of_netifs; ++i) {
        esp_netif_destroy(netifs[i]);
        TEST_ASSERT_FALSE(esp_netif_is_netif_listed(netifs[i]));
    }
}

TEST(esp_netif, initial_mtu_config_applied)
{
    // Ensure TCP/IP stack is initialized
    test_case_uses_tcpip();

    // Minimal driver config to satisfy start-time sanity checks
    esp_netif_driver_ifconfig_t driver_config = { .handle = (void*)1, .transmit = dummy_transmit };

    // Case 1: explicit MTU configured
    uint16_t mtu_out = 0;
    esp_netif_inherent_config_t base1 = { .if_key = "mtu_if0" };
    base1.mtu = 1400;
    esp_netif_config_t cfg1 = {
        .base = &base1,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA,
        .driver = &driver_config,
    };
    esp_netif_t *n1 = esp_netif_new(&cfg1);
    TEST_ASSERT_NOT_NULL(n1);
    esp_netif_action_start(n1, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_mtu(n1, &mtu_out));
    TEST_ASSERT_EQUAL_UINT16(1400, mtu_out);
    esp_netif_destroy(n1);

    // Case 2: default MTU (0 means use stack default, e.g., 1500)
    esp_netif_inherent_config_t base2 = { .if_key = "mtu_if1" };
    // base2.mtu intentionally left 0
    esp_netif_config_t cfg2 = {
        .base = &base2,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA,
        .driver = &driver_config,
    };
    esp_netif_t *n2 = esp_netif_new(&cfg2);
    TEST_ASSERT_NOT_NULL(n2);
    esp_netif_action_start(n2, NULL, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_get_mtu(n2, &mtu_out));
    TEST_ASSERT_EQUAL_UINT16(1500, mtu_out);
    struct netif *netif = esp_netif_get_netif_impl(n2);
    TEST_ASSERT_EQUAL_UINT16(1500, netif->mtu);
    esp_netif_destroy(n2);
}

static int s_l2_free_calls;
static void test_l2_free(void *h, void *buffer)
{
    TEST_ASSERT_EQUAL_PTR((void *)0x1234, h);
    TEST_ASSERT_EQUAL_PTR(&s_l2_free_calls, buffer);
    ++s_l2_free_calls;
}

TEST(esp_netif, pbuf_uses_allocated_rx_free_callback)
{
    test_case_uses_tcpip();

    esp_netif_driver_ifconfig_t driver_config = {
        .handle = (void *)0x1234,
        .driver_free_rx_buffer = test_l2_free,
    };
    esp_netif_config_t cfg = {
        .base = ESP_NETIF_BASE_DEFAULT_WIFI_STA,
        .driver = &driver_config,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA,
    };
    esp_netif_t *esp_netif = esp_netif_new(&cfg);
    TEST_ASSERT_NOT_NULL(esp_netif);

    uint8_t payload = 0;
    s_l2_free_calls = 0;
    struct pbuf *pbuf = esp_pbuf_allocate(esp_netif, &payload, sizeof(payload), &s_l2_free_calls);
    TEST_ASSERT_NOT_NULL(pbuf);

    esp_netif_driver_ifconfig_t empty_driver_config = { };
    TEST_ESP_OK(esp_netif_set_driver_config(esp_netif, &empty_driver_config));

    TEST_ASSERT_EQUAL(1, pbuf_free(pbuf));
    TEST_ASSERT_EQUAL(1, s_l2_free_calls);

    esp_netif_destroy(esp_netif);
}

TEST_GROUP_RUNNER(esp_netif)
{
    /**
     * Keep the tests that don't need to start TCP/IP stack first, when the leak checker
     * is more strict with leak level set to 0
     */
    RUN_TEST_CASE(esp_netif, init_and_destroy)
    RUN_TEST_CASE(esp_netif, init_and_destroy_sntp)
    RUN_TEST_CASE(esp_netif, sntp_posts_time_sync_event)
    RUN_TEST_CASE(esp_netif, convert_ip_addresses)
    RUN_TEST_CASE(esp_netif, get_from_if_key)
    RUN_TEST_CASE(esp_netif, create_delete_multiple_netifs)
    RUN_TEST_CASE(esp_netif, find_netifs)
#ifdef CONFIG_ESP_WIFI_ENABLED
    RUN_TEST_CASE(esp_netif, wifi_netif_api_null_deref)
    RUN_TEST_CASE(esp_netif, create_custom_wifi_interfaces)
    RUN_TEST_CASE(esp_netif, create_destroy_default_wifi)
#endif
    /**
     * After follow tests which start lwIP and thus expect some mem-leaks by TCP/IP stack
     */
#ifdef CONFIG_ESP_WIFI_ENABLED
    RUN_TEST_CASE(esp_netif, get_set_hostname)
    RUN_TEST_CASE(esp_netif, dhcp_client_state_transitions_wifi_sta)
#endif
#if defined(CONFIG_ESP_WIFI_ENABLED) && defined(CONFIG_ESP_WIFI_SOFTAP_SUPPORT)
    RUN_TEST_CASE(esp_netif, dhcp_server_state_transitions_wifi_ap)
    RUN_TEST_CASE(esp_netif, dhcp_server_state_transitions_mesh)
#endif
    RUN_TEST_CASE(esp_netif, initial_mtu_config_applied)
    RUN_TEST_CASE(esp_netif, pbuf_uses_allocated_rx_free_callback)
    RUN_TEST_CASE(esp_netif, route_priority)
    RUN_TEST_CASE(esp_netif, set_get_dnsserver)
    RUN_TEST_CASE(esp_netif, unified_netif_status_event)
    RUN_TEST_CASE(esp_netif, foreign_lwip_netif_ignored)
}

void app_main(void)
{
    UNITY_MAIN(esp_netif);
}
