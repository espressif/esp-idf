/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include "sdkconfig.h"
#include "esp_tls.h"
#include "esp_tls_private.h"
#include "unity.h"

#if CONFIG_LWIP_IPV4 && CONFIG_LWIP_IPV6 && CONFIG_LWIP_NETIF_LOOPBACK

/* The test host resolves to ::1 followed by 127.0.0.1. The listener is bound to 127.0.0.1 only,
 * so a connection to ::1 is refused and esp-tls has to move on to the second address. */
#define FALLBACK_HOST "esp-tls-fallback.test"

int __real_lwip_getaddrinfo(const char *nodename, const char *servname, const struct addrinfo *hints, struct addrinfo **res);

int __wrap_lwip_getaddrinfo(const char *nodename, const char *servname, const struct addrinfo *hints, struct addrinfo **res)
{
    if (nodename == NULL || strcmp(nodename, FALLBACK_HOST) != 0) {
        return __real_lwip_getaddrinfo(nodename, servname, hints, res);
    }
    struct addrinfo addr_hints = { .ai_family = AF_INET6, .ai_socktype = SOCK_STREAM };
    struct addrinfo *v6 = NULL, *v4 = NULL;
    int ret = __real_lwip_getaddrinfo("::1", NULL, &addr_hints, &v6);
    if (ret != 0) {
        return ret;
    }
    addr_hints.ai_family = AF_INET;
    ret = __real_lwip_getaddrinfo("127.0.0.1", NULL, &addr_hints, &v4);
    if (ret != 0) {
        freeaddrinfo(v6);
        return ret;
    }
    v6->ai_next = v4;
    *res = v6;
    return 0;
}

static int start_ipv4_listener(int *port)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    TEST_ASSERT_GREATER_OR_EQUAL(0, fd);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    TEST_ASSERT_EQUAL(0, bind(fd, (struct sockaddr *)&addr, sizeof(addr)));
    TEST_ASSERT_EQUAL(0, listen(fd, 2));
    socklen_t len = sizeof(addr);
    TEST_ASSERT_EQUAL(0, getsockname(fd, (struct sockaddr *)&addr, &len));
    *port = ntohs(addr.sin_port);
    return fd;
}

static void accept_and_close(int listen_fd)
{
    int fd = accept(listen_fd, NULL, NULL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, fd);
    TEST_ASSERT_EQUAL(0, close(fd));
}

static int peer_family(int fd)
{
    struct sockaddr_storage peer;
    socklen_t len = sizeof(peer);
    TEST_ASSERT_EQUAL(0, getpeername(fd, (struct sockaddr *)&peer, &len));
    return peer.ss_family;
}

TEST_CASE("esp-tls blocking connect tries the next resolved address", "[esp-tls]")
{
    int port;
    int listen_fd = start_ipv4_listener(&port);
    esp_tls_t *tls = esp_tls_init();
    TEST_ASSERT_NOT_NULL(tls);
    esp_tls_error_handle_t error_handle = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_tls_get_error_handle(tls, &error_handle));

    esp_tls_cfg_t cfg = { .timeout_ms = 2000 };
    int fd = -1;
    TEST_ASSERT_EQUAL(ESP_OK, esp_tls_plain_tcp_connect(FALLBACK_HOST, strlen(FALLBACK_HOST), port, &cfg, error_handle, &fd));
    TEST_ASSERT_EQUAL(AF_INET, peer_family(fd));
    TEST_ASSERT_EQUAL(0, fcntl(fd, F_GETFL, 0) & O_NONBLOCK);
    accept_and_close(listen_fd);

    TEST_ASSERT_EQUAL(0, close(fd));
    TEST_ASSERT_EQUAL(0, esp_tls_conn_destroy(tls));
    TEST_ASSERT_EQUAL(0, close(listen_fd));
}

#if CONFIG_ESP_TLS_USING_MBEDTLS
extern const char *test_cert_pem;

TEST_CASE("esp-tls async TLS connect tries the next resolved address", "[esp-tls]")
{
    int port;
    int listen_fd = start_ipv4_listener(&port);
    esp_tls_t *tls = esp_tls_init();
    TEST_ASSERT_NOT_NULL(tls);

    esp_tls_cfg_t cfg = {
        .non_block = true,
        .timeout_ms = 100,
        .cacert_buf = (const unsigned char *)test_cert_pem,
        .cacert_bytes = strlen(test_cert_pem) + 1,
    };
    /* The listener does not speak TLS: once the TCP connection is established, the handshake stays
     * in progress, which is all this test needs. */
    int ret = 0;
    for (int i = 0; i < 50 && ret == 0 && tls->conn_state != ESP_TLS_HANDSHAKE; i++) {
        ret = esp_tls_conn_new_async(FALLBACK_HOST, strlen(FALLBACK_HOST), port, &cfg, tls);
    }
    TEST_ASSERT_EQUAL(0, ret);
    TEST_ASSERT_EQUAL(ESP_TLS_HANDSHAKE, tls->conn_state);
    int fd = -1;
    TEST_ASSERT_EQUAL(ESP_OK, esp_tls_get_conn_sockfd(tls, &fd));
    TEST_ASSERT_EQUAL(AF_INET, peer_family(fd));
    accept_and_close(listen_fd);

    TEST_ASSERT_EQUAL(0, esp_tls_conn_destroy(tls));
    TEST_ASSERT_EQUAL(0, close(listen_fd));
}
#endif /* CONFIG_ESP_TLS_USING_MBEDTLS */

TEST_CASE("esp-tls async plain TCP returns once the connection is in progress", "[esp-tls]")
{
    int port;
    int listen_fd = start_ipv4_listener(&port);
    esp_tls_t *tls = esp_tls_init();
    TEST_ASSERT_NOT_NULL(tls);

    esp_tls_cfg_t cfg = { .non_block = true, .is_plain_tcp = true, .timeout_ms = 100 };
    /* As before, the first address is handed over as soon as connect() is in progress */
    TEST_ASSERT_EQUAL(1, esp_tls_conn_new_async(FALLBACK_HOST, strlen(FALLBACK_HOST), port, &cfg, tls));
    int fd = -1;
    TEST_ASSERT_EQUAL(ESP_OK, esp_tls_get_conn_sockfd(tls, &fd));
    TEST_ASSERT_GREATER_OR_EQUAL(0, fd);
    TEST_ASSERT_NOT_EQUAL(0, fcntl(fd, F_GETFL, 0) & O_NONBLOCK);

    TEST_ASSERT_EQUAL(0, esp_tls_conn_destroy(tls));
    TEST_ASSERT_EQUAL(0, close(listen_fd));
}

#endif /* CONFIG_LWIP_IPV4 && CONFIG_LWIP_IPV6 && CONFIG_LWIP_NETIF_LOOPBACK */
