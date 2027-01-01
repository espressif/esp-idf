/*
 * SPDX-FileCopyrightText: 2018-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <esp_system.h>
#include <esp_http_server.h>
#include <esp_heap_caps.h>
#include <net/if.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* http_parser.h must precede esp_httpd_priv.h, which embeds a
 * struct http_parser_url by value */
#include <http_parser.h>
#include "../../src/esp_httpd_priv.h"

#include "unity.h"
#include "test_utils.h"
#include "mock_http_server_client.h"

int pre_start_mem, post_stop_mem, post_stop_min_mem;
bool basic_sanity = true;

#define TAG "test_http_server"

esp_err_t null_func(httpd_req_t *req)
{
    return ESP_OK;
}

httpd_uri_t handler_limit_uri (char* path)
{
    httpd_uri_t uri = {
        .uri      = path,
        .method   = HTTP_GET,
        .handler  = null_func,
        .user_ctx = NULL,
    };
    return uri;
};

#ifdef CONFIG_HTTPD_WS_SUPPORT
static httpd_handle_t start_test_ws_server(uint16_t server_port, uint16_t ctrl_port)
{
    httpd_handle_t hd = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = server_port;
    config.ctrl_port = ctrl_port;

    httpd_uri_t ws_uri = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = null_func,
        .user_ctx = NULL,
        .is_websocket = true,
        .handle_ws_control_frames = false,
        .supported_subprotocol = NULL,
    };

    TEST_ASSERT_EQUAL(ESP_OK, httpd_start(&hd, &config));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &ws_uri));
    return hd;
}

static httpd_uri_t handler_limit_ws_uri(char *path, const char *subprotocol)
{
    httpd_uri_t uri = {
        .uri                   = path,
        .method                = HTTP_GET,
        .handler               = null_func,
        .user_ctx              = NULL,
        .is_websocket          = true,
        .supported_subprotocol = subprotocol,
    };
    return uri;
}

static int ws_recv_fail_handler_calls;

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t offset;
} ws_scripted_recv_ctx_t;

typedef struct {
    uint8_t data[32];
    size_t len;
} ws_send_capture_ctx_t;

static ws_scripted_recv_ctx_t ws_scripted_recv_ctx;
static ws_send_capture_ctx_t ws_send_capture_ctx;

static int ws_recv_fail_override(httpd_handle_t hd, int sockfd, char *buf, size_t buf_len, int flags)
{
    (void)hd;
    (void)sockfd;
    (void)buf;
    (void)buf_len;
    (void)flags;
    return HTTPD_SOCK_ERR_FAIL;
}

static int ws_send_fail_override(httpd_handle_t hd, int sockfd, const char *buf, size_t buf_len, int flags)
{
    (void)hd;
    (void)sockfd;
    (void)buf;
    (void)buf_len;
    (void)flags;
    return HTTPD_SOCK_ERR_FAIL;
}

static int ws_scripted_recv_override(httpd_handle_t hd, int sockfd, char *buf, size_t buf_len, int flags)
{
    (void)hd;
    (void)sockfd;
    (void)flags;

    size_t remaining = ws_scripted_recv_ctx.len - ws_scripted_recv_ctx.offset;
    if (remaining == 0) {
        return HTTPD_SOCK_ERR_FAIL;
    }

    size_t to_copy = remaining < buf_len ? remaining : buf_len;
    memcpy(buf, ws_scripted_recv_ctx.data + ws_scripted_recv_ctx.offset, to_copy);
    ws_scripted_recv_ctx.offset += to_copy;
    return (int)to_copy;
}

static int ws_scripted_send_override(httpd_handle_t hd, int sockfd, const char *buf, size_t buf_len, int flags)
{
    (void)hd;
    (void)sockfd;
    (void)flags;

    if (ws_send_capture_ctx.len + buf_len > sizeof(ws_send_capture_ctx.data)) {
        return HTTPD_SOCK_ERR_FAIL;
    }

    memcpy(ws_send_capture_ctx.data + ws_send_capture_ctx.len, buf, buf_len);
    ws_send_capture_ctx.len += buf_len;
    return (int)buf_len;
}

static esp_err_t ws_counting_handler(httpd_req_t *req)
{
    (void)req;
    ws_recv_fail_handler_calls++;
    return ESP_OK;
}
#endif /* CONFIG_HTTPD_WS_SUPPORT */

static inline unsigned num_digits(unsigned x)
{
    unsigned digits = 1;
    while ((x = x/10) != 0) {
        digits++;
    }
    return digits;
}

#define HTTPD_TEST_MAX_URI_HANDLERS 8

void test_handler_limit(httpd_handle_t hd)
{
    int i;
    char x[HTTPD_TEST_MAX_URI_HANDLERS+1][num_digits(HTTPD_TEST_MAX_URI_HANDLERS)+1];
    httpd_uri_t uris[HTTPD_TEST_MAX_URI_HANDLERS+1];

    for (i = 0; i < HTTPD_TEST_MAX_URI_HANDLERS + 1; i++) {
        sprintf(x[i],"%d",i);
        uris[i] = handler_limit_uri(x[i]);
    }

    /* Register multiple instances of the same handler for MAX URI Handlers */
    for (i = 0; i < HTTPD_TEST_MAX_URI_HANDLERS; i++) {
        TEST_ASSERT(httpd_register_uri_handler(hd, &uris[i]) == ESP_OK);
    }

    /* Register the MAX URI + 1 Handlers should fail */
    TEST_ASSERT(httpd_register_uri_handler(hd, &uris[HTTPD_TEST_MAX_URI_HANDLERS]) != ESP_OK);

    /* Unregister the one of the Handler should pass */
    TEST_ASSERT(httpd_unregister_uri_handler(hd, uris[0].uri, uris[0].method) == ESP_OK);

    /* Unregister non added Handler should fail */
    TEST_ASSERT(httpd_unregister_uri_handler(hd, uris[0].uri, uris[0].method) != ESP_OK);

    /* Register the MAX URI Handler should pass */
    TEST_ASSERT(httpd_register_uri_handler(hd, &uris[0]) == ESP_OK);

    /* Reregister same instance of handler should fail */
    TEST_ASSERT(httpd_register_uri_handler(hd, &uris[0]) != ESP_OK);

    /* Register the MAX URI + 1 Handlers should fail */
    TEST_ASSERT(httpd_register_uri_handler(hd, &uris[HTTPD_TEST_MAX_URI_HANDLERS]) != ESP_OK);

    /* Unregister the same handler for MAX URI Handlers */
    for (i = 0; i < HTTPD_TEST_MAX_URI_HANDLERS; i++) {
        TEST_ASSERT(httpd_unregister_uri_handler(hd, uris[i].uri, uris[i].method) == ESP_OK);
    }
    basic_sanity = false;

#ifdef CONFIG_HTTPD_WS_SUPPORT
    /* --- WS subprotocol memory leak check ---
     * Each registration strdup's the supported_subprotocol string.
     * Verify that unregistration frees it (expected leak per handler:
     * strlen(subprotocol) + 1 bytes if the bug is present).
     */
    char ws_paths[HTTPD_TEST_MAX_URI_HANDLERS][8];
    httpd_uri_t ws_uris[HTTPD_TEST_MAX_URI_HANDLERS];
    const char *subprotocol = "chat";

    for (i = 0; i < HTTPD_TEST_MAX_URI_HANDLERS; i++) {
        sprintf(ws_paths[i], "/ws%d", i);
        ws_uris[i] = handler_limit_ws_uri(ws_paths[i], subprotocol);
    }

    size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    for (i = 0; i < HTTPD_TEST_MAX_URI_HANDLERS; i++) {
        TEST_ASSERT(httpd_register_uri_handler(hd, &ws_uris[i]) == ESP_OK);
    }
    for (i = 0; i < HTTPD_TEST_MAX_URI_HANDLERS; i++) {
        TEST_ASSERT(httpd_unregister_uri_handler(hd, ws_uris[i].uri, ws_uris[i].method) == ESP_OK);
    }

    size_t heap_after = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    int leaked = (int)heap_before - (int)heap_after;

    TEST_ASSERT_MESSAGE(leaked <= 0, "Heap leaked after WS handler unregister");
#endif /* CONFIG_HTTPD_WS_SUPPORT */
}

/********************* Test Handler Limit End *******************/

httpd_handle_t test_httpd_start(uint16_t id)
{
    httpd_handle_t hd;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = HTTPD_TEST_MAX_URI_HANDLERS;
    config.server_port += id;
    config.ctrl_port += id;
    TEST_ASSERT(httpd_start(&hd, &config) == ESP_OK);
    return hd;
}

#define SERVER_INSTANCES 2

/* Currently this only tests for the number of tasks.
 * Heap leakage is not tested as LWIP allocates memory
 * which may not be freed immediately causing erroneous
 * evaluation. Another test to implement would be the
 * monitoring of open sockets, but LWIP presently provides
 * no such API for getting the number of open sockets.
 */
TEST_CASE("Leak Test", "[HTTP SERVER]")
{
    httpd_handle_t hd[SERVER_INSTANCES];
    unsigned task_count;
    bool res = true;

    test_case_uses_tcpip();

    task_count = uxTaskGetNumberOfTasks();
    ESP_LOGI(TAG, "Initial task count: %d\n", task_count);

    pre_start_mem = esp_get_free_heap_size();

    for (int i = 0; i < SERVER_INSTANCES; i++) {
        hd[i] = test_httpd_start(i);
        vTaskDelay(10);
        unsigned num_tasks = uxTaskGetNumberOfTasks();
        task_count++;
        if (num_tasks != task_count) {
            ESP_LOGE(TAG, "Incorrect task count (starting): %d expected %d\n",
                   num_tasks, task_count);
            res = false;
        }
    }

    for (int i = 0; i < SERVER_INSTANCES; i++) {
        if (httpd_stop(hd[i]) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to stop httpd task %d\n", i);
            res = false;
        }
        vTaskDelay(10);
        unsigned num_tasks = uxTaskGetNumberOfTasks();
        task_count--;
        if (num_tasks != task_count) {
            ESP_LOGE(TAG, "Incorrect task count (stopping): %d expected %d\n",
                   num_tasks, task_count);
            res = false;
        }
    }
    post_stop_mem = esp_get_free_heap_size();
    TEST_ASSERT(res == true);
}

TEST_CASE("Basic Functionality Tests", "[HTTP SERVER]")
{
    httpd_handle_t hd;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    test_case_uses_tcpip();

    TEST_ASSERT(httpd_start(&hd, &config) == ESP_OK);
    test_handler_limit(hd);
    TEST_ASSERT(httpd_stop(hd) == ESP_OK);
}

TEST_CASE("URI Wildcard Matcher Tests", "[HTTP SERVER]")
{
    struct uritest {
        const char *template;
        const char *uri;
        bool matches;
    };

    struct uritest uris[] = {
        {"/", "/", true},
        {"", "", true},
        {"/", "", false},
        {"/wrong", "/", false},
        {"/", "/wrong", false},
        {"/asdfghjkl/qwertrtyyuiuioo", "/asdfghjkl/qwertrtyyuiuioo", true},
        {"/path", "/path", true},
        {"/path", "/path/", false},
        {"/path/", "/path", false},

        {"?", "", false}, // this is not valid, but should not crash
        {"?", "sfsdf", false},

        {"/path/?", "/pa", false},
        {"/path/?", "/path", true},
        {"/path/?", "/path/", true},
        {"/path/?", "/path/alalal", false},

        {"/path/*", "/path", false},
        {"/path/*", "/", false},
        {"/path/*", "/path/", true},
        {"/path/*", "/path/blabla", true},

        {"*", "", true},
        {"*", "/", true},
        {"*", "/aaa", true},

        {"/path/?*", "/pat", false},
        {"/path/?*", "/pathb", false},
        {"/path/?*", "/pathxx", false},
        {"/path/?*", "/pathblabla", false},
        {"/path/?*", "/path", true},
        {"/path/?*", "/path/", true},
        {"/path/?*", "/path/blabla", true},

        {"/path/*?", "/pat", false},
        {"/path/*?", "/pathb", false},
        {"/path/*?", "/pathxx", false},
        {"/path/*?", "/path", true},
        {"/path/*?", "/path/", true},
        {"/path/*?", "/path/blabla", true},

        {"/path/*/xxx", "/path/", false},
        {"/path/*/xxx", "/path/*/xxx", true},
        {}
    };

    struct uritest *ut = &uris[0];

    while(ut->template != 0) {
        bool match = httpd_uri_match_wildcard(ut->template, ut->uri, strlen(ut->uri));
        TEST_ASSERT(match == ut->matches);
        ut++;
    }
}

TEST_CASE("Max Allowed Sockets Test", "[HTTP SERVER]")
{
    test_case_uses_tcpip();

    httpd_handle_t hd;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    /* Starting server with default config options should pass */
    TEST_ASSERT(httpd_start(&hd, &config) == ESP_OK);
    TEST_ASSERT(httpd_stop(hd) == ESP_OK);

    /* Default value of max_open_sockets is already set as per
     * maximum limit imposed by LWIP. Increasing this beyond the
     * maximum allowed value, without increasing LWIP limit,
     * should fail */
    config.max_open_sockets += 1;
    TEST_ASSERT(httpd_start(&hd, &config) != ESP_OK);
}

TEST_CASE("Interface Binding Test", "[HTTP SERVER]")
{
    test_case_uses_tcpip();

    httpd_handle_t hd;
    struct ifreq ifr;

    /* Test 1: Server starts successfully with NULL if_name (default behavior - INADDR_ANY) */
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 8080;
    TEST_ASSERT(config.if_name == NULL);
    TEST_ASSERT(httpd_start(&hd, &config) == ESP_OK);
    TEST_ASSERT(httpd_stop(hd) == ESP_OK);

    /* Test 2: Server starts successfully with loopback interface binding */
    memset(&ifr, 0, sizeof(ifr));
    strcpy(ifr.ifr_name, "lo0");  // Loopback interface
    config.server_port = 8081;
    config.if_name = &ifr;

    /* On embedded systems, loopback may not exist, so we test both success and expected failure */
    esp_err_t ret = httpd_start(&hd, &config);
    if (ret == ESP_OK) {
        /* If loopback exists and binding succeeds, verify we can stop cleanly */
        TEST_ASSERT(httpd_stop(hd) == ESP_OK);
    } else {
        /* If loopback doesn't exist or binding fails, that's also acceptable */
        /* The important part is that the server doesn't crash */
        ESP_LOGI(TAG, "Loopback binding failed as expected on this platform\n");
    }

    /* Test 3: Server handles empty interface name (should bind to all interfaces) */
    memset(&ifr, 0, sizeof(ifr));
    ifr.ifr_name[0] = '\0';  // Empty interface name
    config.server_port = 8082;
    config.if_name = &ifr;

    /* Empty interface name should be ignored and server should start normally */
    TEST_ASSERT(httpd_start(&hd, &config) == ESP_OK);
    TEST_ASSERT(httpd_stop(hd) == ESP_OK);

    /* Test 4: Server handles invalid interface name gracefully */
    memset(&ifr, 0, sizeof(ifr));
    strcpy(ifr.ifr_name, "nonex");  // Invalid interface
    config.server_port = 8083;
    config.if_name = &ifr;

    /* Starting with invalid interface should fail gracefully */
    ret = httpd_start(&hd, &config);
    TEST_ASSERT(ret != ESP_OK);
    if (ret != ESP_OK) {
        /* Expected failure - invalid interface */
        ESP_LOGI(TAG, "Invalid interface binding failed as expected\n");
    } else {
        /* On some platforms, the check might not happen until actual use */
        httpd_stop(hd);
    }

    /* Test 5: Verify backward compatibility - multiple servers without interface binding */
    httpd_handle_t hd1, hd2;
    httpd_config_t config1 = HTTPD_DEFAULT_CONFIG();
    httpd_config_t config2 = HTTPD_DEFAULT_CONFIG();
    config1.server_port = 8084;
    config1.ctrl_port = ESP_HTTPD_DEF_CTRL_PORT + 1;
    config2.server_port = 8085;
    config2.ctrl_port = ESP_HTTPD_DEF_CTRL_PORT + 2;

    TEST_ASSERT(httpd_start(&hd1, &config1) == ESP_OK);
    TEST_ASSERT(httpd_start(&hd2, &config2) == ESP_OK);
    TEST_ASSERT(httpd_stop(hd1) == ESP_OK);
    TEST_ASSERT(httpd_stop(hd2) == ESP_OK);
}

static int s_open_fn_calls;

static esp_err_t count_open_fn(httpd_handle_t hd, int sockfd)
{
    s_open_fn_calls++;
    return ESP_OK;
}

/* A new fd that matches a stale session record must be closed, not served through that record */
TEST_CASE("httpd_sess_new closes an fd that matches a stale session", "[HTTP SERVER][security]")
{
    test_case_uses_tcpip();

    struct httpd_data *hd = calloc(1, sizeof(*hd));
    struct sock_db *sessions = calloc(2, sizeof(*sessions));
    TEST_ASSERT_NOT_NULL(hd);
    TEST_ASSERT_NOT_NULL(sessions);

    hd->config = (httpd_config_t)HTTPD_DEFAULT_CONFIG();
    hd->config.max_open_sockets = 2;
    hd->config.open_fn = count_open_fn;
    hd->hd_sd = sessions;
    sessions[0].fd = -1;
    sessions[1].fd = -1;

    /* A fresh socket stands in for the fd that accept() returned. Its number
     * is already in the table, as if the old session's socket was closed and
     * the number was reused. */
    int newfd = socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT_GREATER_OR_EQUAL(0, newfd);
    sessions[0].fd = newfd;
    sessions[0].handle = (httpd_handle_t)hd;
    sessions[0].lru_counter = 42;
    hd->hd_sd_active_count = 1;
    s_open_fn_calls = 0;

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_sess_new(hd, newfd));

    /* The new socket is closed, so the client is refused. */
    errno = 0;
    TEST_ASSERT_EQUAL(-1, fcntl(newfd, F_GETFD));
    TEST_ASSERT_EQUAL(EBADF, errno);

    /* No new session was set up for it. */
    TEST_ASSERT_EQUAL(0, s_open_fn_calls);
    TEST_ASSERT_EQUAL(-1, sessions[1].fd);
    TEST_ASSERT_EQUAL(1, hd->hd_sd_active_count);

    free(sessions);
    free(hd);
}

static int s_close_fn_calls;
static int s_close_fn_fd;

static esp_err_t failing_open_fn(httpd_handle_t hd, int sockfd)
{
    s_open_fn_calls++;
    return ESP_ERR_INVALID_STATE;
}

static void record_close_fn(httpd_handle_t hd, int sockfd)
{
    /* Do not close: the test checks that the server leaves this to close_fn */
    s_close_fn_calls++;
    s_close_fn_fd = sockfd;
}

static void check_open_fn_failure(bool use_close_fn)
{
    struct httpd_data *hd = calloc(1, sizeof(*hd));
    struct sock_db *sessions = calloc(1, sizeof(*sessions));
    TEST_ASSERT_NOT_NULL(hd);
    TEST_ASSERT_NOT_NULL(sessions);

    hd->config = (httpd_config_t)HTTPD_DEFAULT_CONFIG();
    hd->config.max_open_sockets = 1;
    hd->config.open_fn = failing_open_fn;
    hd->config.close_fn = use_close_fn ? record_close_fn : NULL;
    hd->hd_sd = sessions;
    sessions[0].fd = -1;

    int newfd = socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT_GREATER_OR_EQUAL(0, newfd);
    s_open_fn_calls = 0;
    s_close_fn_calls = 0;
    s_close_fn_fd = -1;

    /* The open_fn error is returned to the caller */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_sess_new(hd, newfd));
    TEST_ASSERT_EQUAL(1, s_open_fn_calls);

    /* The session slot is free again */
    TEST_ASSERT_EQUAL(-1, sessions[0].fd);
    TEST_ASSERT_EQUAL(0, hd->hd_sd_active_count);

    if (use_close_fn) {
        /* close_fn got the socket, and the server did not close it itself */
        TEST_ASSERT_EQUAL(1, s_close_fn_calls);
        TEST_ASSERT_EQUAL(newfd, s_close_fn_fd);
        /* lwIP answers F_GETFD with ENOSYS even on an open socket, so use F_GETFL */
        TEST_ASSERT_GREATER_OR_EQUAL(0, fcntl(newfd, F_GETFL));
        close(newfd);
    } else {
        /* With no close_fn, the server closed the socket */
        TEST_ASSERT_EQUAL(0, s_close_fn_calls);
        errno = 0;
        TEST_ASSERT_EQUAL(-1, fcntl(newfd, F_GETFD));
        TEST_ASSERT_EQUAL(EBADF, errno);
    }

    free(sessions);
    free(hd);
}

/* A failing open_fn ends the session: the socket goes to close_fn if set, else the server closes it */
TEST_CASE("httpd_sess_new ends the session when open_fn fails", "[HTTP SERVER]")
{
    test_case_uses_tcpip();

    check_open_fn_failure(false);
    check_open_fn_failure(true);
}

TEST_CASE("httpd_resp_set_hdr rejects CRLF in header field and value", "[HTTP SERVER][security]")
{
    httpd_req_t fake_req = {0};

    /* \r\n in value */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_resp_set_hdr(&fake_req, "X-Field", "val\r\nX-Injected: pwned"));
    /* bare \n in value */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_resp_set_hdr(&fake_req, "X-Field", "val\nX-Injected: pwned"));
    /* \r\n in field name */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_resp_set_hdr(&fake_req, "X-Field\r\nX-Injected: pwned", "val"));
}

TEST_CASE("httpd_resp_set_status rejects CRLF in status string", "[HTTP SERVER][security]")
{
    httpd_req_t fake_req = {0};

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_resp_set_status(&fake_req, "200 OK\r\nX-Injected: pwned"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_resp_set_status(&fake_req, "200 OK\nX-Injected: pwned"));
}

TEST_CASE("httpd_resp_set_type rejects CRLF in content type", "[HTTP SERVER][security]")
{
    httpd_req_t fake_req = {0};

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_resp_set_type(&fake_req, "text/html\r\nX-Injected: pwned"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_resp_set_type(&fake_req, "text/html\nX-Injected: pwned"));
}

/* ---- httpd_queue_work backpressure ---- */

/* Default mode only: with CONFIG_HTTPD_QUEUE_WORK_BLOCKING these calls (not on the server task) wait, not fail */
#if !CONFIG_HTTPD_QUEUE_WORK_BLOCKING
static SemaphoreHandle_t s_qw_gate;
static volatile int s_qw_work_runs;

static void qw_blocking_work(void *arg)
{
    /* Hold the httpd thread inside this work fn so the ctrl-socket mbox
     * stops draining. Auto-release after 2 s as a safety net in case the
     * test asserts mid-way and never reaches the explicit give. */
    xSemaphoreTake((SemaphoreHandle_t)arg, pdMS_TO_TICKS(2000));
}

static void qw_counting_work(void *arg)
{
    (void)arg;
    s_qw_work_runs++;
}

TEST_CASE("httpd_queue_work fast-fails on ctrl mbox saturation", "[HTTP SERVER]")
{
    test_case_uses_tcpip();

    httpd_handle_t hd = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    TEST_ASSERT_EQUAL(ESP_OK, httpd_start(&hd, &config));

    s_qw_gate = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_qw_gate);
    s_qw_work_runs = 0;

    /* Park the httpd thread in a blocked work item so the mbox can fill. */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_queue_work(hd, qw_blocking_work, s_qw_gate));
    vTaskDelay(pdMS_TO_TICKS(100));

    /* Spam queue_work past the mbox cap; first ones succeed, rest must
     * return ESP_FAIL synchronously (default non-blocking behavior). */
    int ok_count = 0;
    int fail_count = 0;
    for (int i = 0; i < CONFIG_LWIP_UDP_RECVMBOX_SIZE * 2 + 4; i++) {
        esp_err_t err = httpd_queue_work(hd, qw_counting_work, NULL);
        if (err == ESP_OK) {
            ok_count++;
        } else {
            TEST_ASSERT_EQUAL(ESP_FAIL, err);
            fail_count++;
        }
    }
    TEST_ASSERT_GREATER_THAN(0, ok_count);
    TEST_ASSERT_LESS_OR_EQUAL(CONFIG_LWIP_UDP_RECVMBOX_SIZE, ok_count);
    TEST_ASSERT_GREATER_THAN(0, fail_count);

    /* Release the parked work; every accepted item must now actually run. */
    xSemaphoreGive(s_qw_gate);
    vTaskDelay(pdMS_TO_TICKS(300));
    TEST_ASSERT_EQUAL(ok_count, s_qw_work_runs);

    vSemaphoreDelete(s_qw_gate);
    s_qw_gate = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}
#endif /* !CONFIG_HTTPD_QUEUE_WORK_BLOCKING */

/* ---- Transfer-Encoding rejection (RFC 9112 section 6.1) ---- */

/* The server implements no transfer codings, so any request carrying a
 * Transfer-Encoding header must be answered with 501. Without the parser
 * check, a chunked body is misread as an empty body and its chunk framing
 * is then parsed as a separate pipelined request — a request-smuggling
 * primitive when the server sits behind a proxy. */
static httpd_handle_t start_plain_test_server(uint16_t server_port, uint16_t ctrl_port)
{
    httpd_handle_t hd = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = server_port;
    config.ctrl_port = ctrl_port;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_start(&hd, &config));
    return hd;
}

static esp_err_t te_ok_handler(httpd_req_t *req)
{
    return httpd_resp_sendstr(req, "OK");
}

/* Assert the captured wire data holds exactly one HTTP response and that the
 * server closed the session afterwards. This is what proves the bytes after
 * the rejected framing were NOT parsed and answered as a further request. */
static void assert_single_response_then_close(const mock_server_response_t *resp)
{
    TEST_ASSERT_TRUE_MESSAGE(resp->len > 0,
                             "no response received before session close");
    TEST_ASSERT_TRUE_MESSAGE(resp->server_closed,
                             "server must close the session after 501");
    TEST_ASSERT_NULL_MESSAGE(strstr(resp->data + 1, "HTTP/1."),
                             "trailing bytes were answered as a second request");
}

TEST_CASE("Chunked request is rejected with 501", "[HTTP SERVER][security]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_plain_test_server(8098, ESP_HTTPD_DEF_CTRL_PORT + 17);
    /* Register real handlers: without the parser-level reject, "POST /any"
     * would succeed with an empty body (keep-alive stays up) and the chunk
     * framing plus the pipelined GET would be parsed as further requests,
     * producing a second response on the same connection. */
    httpd_uri_t post_any = {
        .uri = "/any", .method = HTTP_POST, .handler = te_ok_handler,
    };
    httpd_uri_t get_smuggled = {
        .uri = "/smuggled", .method = HTTP_GET, .handler = te_ok_handler,
    };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &post_any));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &get_smuggled));
    mock_server_request_t req = {
        .data = "POST /any HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "Transfer-Encoding: chunked\r\n"
                "\r\n"
                "5\r\nhello\r\n0\r\n\r\n"
                "GET /smuggled HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8098, &req);
    TEST_ASSERT_NOT_NULL(resp);
    assert_single_response_then_close(resp);
    mock_server_assert_status(resp, 501);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

static esp_err_t err_501_keepalive_handler(httpd_req_t *req, httpd_err_code_t error)
{
    httpd_resp_send_err(req, error, NULL);
    /* Try to keep the session open. The server must ignore this for 501:
     * parsing aborted mid-request, so the stream has no safe continuation. */
    return ESP_OK;
}

TEST_CASE("Custom 501 handler cannot keep the session open", "[HTTP SERVER][security]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_plain_test_server(8100, ESP_HTTPD_DEF_CTRL_PORT + 19);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_err_handler(hd, HTTPD_501_METHOD_NOT_IMPLEMENTED,
                                                         err_501_keepalive_handler));
    mock_server_request_t req = {
        .data = "POST /any HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "Transfer-Encoding: chunked\r\n"
                "\r\n"
                "5\r\nhello\r\n0\r\n\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8100, &req);
    TEST_ASSERT_NOT_NULL(resp);
    assert_single_response_then_close(resp);
    mock_server_assert_status(resp, 501);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

TEST_CASE("Unknown Transfer-Encoding is rejected with 501", "[HTTP SERVER][security]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_plain_test_server(8099, ESP_HTTPD_DEF_CTRL_PORT + 18);
    /* "gzip" does not set the parser's chunked flag; presence of the header
     * alone must trigger the 501 so the body cannot be silently skipped. */
    mock_server_request_t req = {
        .data = "POST /any HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "Transfer-Encoding: gzip\r\n"
                "Content-Length: 5\r\n"
                "\r\n"
                "hello",
    };
    mock_server_response_t *resp = mock_server_send_request(8099, &req);
    TEST_ASSERT_NOT_NULL(resp);
    assert_single_response_then_close(resp);
    mock_server_assert_status(resp, 501);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

/* ---- Unrecognized request method (RFC 9110 section 15.6.2) ---- */

/* http_parser stops on a method token it does not know, before the URL
 * callback ever runs. The server must map that parser error to 501, not to
 * the generic 400 used for malformed syntax, and must close the session:
 * parsing aborted mid-request, so the stream has no safe continuation. */
TEST_CASE("Unknown HTTP method is rejected with 501", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_plain_test_server(8101, ESP_HTTPD_DEF_CTRL_PORT + 20);
    httpd_uri_t get_any = {
        .uri = "/any", .method = HTTP_GET, .handler = te_ok_handler,
    };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &get_any));
    /* "FOO" is a syntactically valid token that no server implements. The
     * pipelined GET behind it must never be answered. */
    mock_server_request_t req = {
        .data = "FOO /any HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "\r\n"
                "GET /any HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8101, &req);
    TEST_ASSERT_NOT_NULL(resp);
    assert_single_response_then_close(resp);
    mock_server_assert_status(resp, 501);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

static int s_query_method;
static char s_query_body[32];

static esp_err_t query_echo_handler(httpd_req_t *req)
{
    s_query_method = req->method;
    int ret = httpd_req_recv(req, s_query_body, sizeof(s_query_body) - 1);
    if (ret < 0) {
        return ESP_FAIL;
    }
    s_query_body[ret] = '\0';
    return httpd_resp_send(req, s_query_body, ret);
}

TEST_CASE("QUERY method is parsed and can carry a body", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_query_method = -1;
    s_query_body[0] = '\0';
    TEST_ASSERT_EQUAL_STRING("QUERY", http_method_str(HTTP_QUERY));
    httpd_handle_t hd = start_plain_test_server(8103, ESP_HTTPD_DEF_CTRL_PORT + 22);
    httpd_uri_t query_uri = {
        .uri = "/search", .method = HTTP_QUERY, .handler = query_echo_handler,
    };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &query_uri));
    mock_server_request_t req = {
        .data = "QUERY /search HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "Content-Type: application/json\r\n"
                "Content-Length: 7\r\n"
                "\r\n"
                "{\"q\":1}",
    };
    mock_server_response_t *resp = mock_server_send_request(8103, &req);
    TEST_ASSERT_NOT_NULL(resp);
    mock_server_assert_status(resp, 200);
    TEST_ASSERT_EQUAL(HTTP_QUERY, s_query_method);
    TEST_ASSERT_EQUAL_STRING("{\"q\":1}", s_query_body);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

/* Guard: only the unknown-method parser error maps to 501. Any other
 * request-line syntax error must still be answered with 400. */
TEST_CASE("Malformed request line is rejected with 400", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_plain_test_server(8102, ESP_HTTPD_DEF_CTRL_PORT + 21);
    mock_server_request_t req = {
        .data = "GET /any HTP/1.1\r\n"
                "Host: localhost\r\n"
                "\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8102, &req);
    TEST_ASSERT_NOT_NULL(resp);
    mock_server_assert_status(resp, 400);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

/* ---- Control characters in header values (RFC 9110 section 5.5) ---- */

/* A field value may hold visible characters, SP, HTAB and obs-text only;
 * http_parser rejects other CTLs, DEL and NUL in strict mode. For general
 * header values it used to miss most of them: the first byte was consumed
 * unchecked and, after the second byte, a memchr() fast path skipped to
 * CR/LF. Whether a CTL or NUL was caught therefore depended on its position
 * and on where the request happened to be split between recv() calls. */
#define HDR_REQ(v) "GET /any HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nX-Test: " v "\r\n\r\n"
#define HDR_CASE(v, valid) { HDR_REQ(v), sizeof(HDR_REQ(v)) - 1, valid }
static const struct {
    const char *data;
    size_t len;
    bool valid;
} s_hdr_ctl_cases[] = {
    HDR_CASE("abc", true),
    HDR_CASE("a\tb c", true),
    HDR_CASE("\x80\xff", true),
    HDR_CASE("\x15", false),
    HDR_CASE("a\x15", false),
    HDR_CASE("ab\x15", false),
    HDR_CASE("abc\x1b" "def", false),
    HDR_CASE("\x00" "abc", false),
    HDR_CASE("abc\x00" "def", false),
    HDR_CASE("abc\x7f", false),
};
#undef HDR_CASE
#undef HDR_REQ

/* Feed the request to the parser in chunks that break at every offset in
 * turn, then one byte at a time, so every byte gets its turn as both the
 * first and a later byte of a buffer. Returns true if the parser accepted the
 * whole request under every split. */
static bool parse_split_everywhere(const char *data, size_t len, size_t *bad_split)
{
    http_parser_settings settings = { 0 };
    http_parser parser;
    for (size_t split = 0; split <= len; split++) {
        size_t step = split == len ? 1 : len; /* last pass: byte by byte */
        http_parser_init(&parser, HTTP_REQUEST);
        size_t off = 0;
        if (split > 0 && split < len) {
            if (http_parser_execute(&parser, &settings, data, split) != split) {
                *bad_split = split;
                return false;
            }
            off = split;
        }
        for (; off < len; off += step) {
            size_t n = len - off < step ? len - off : step;
            if (http_parser_execute(&parser, &settings, data + off, n) != n) {
                *bad_split = split;
                return false;
            }
        }
        if (HTTP_PARSER_ERRNO(&parser) != HPE_OK) {
            *bad_split = split;
            return false;
        }
    }
    return true;
}

TEST_CASE("http_parser rejects control characters in header values at any buffer split", "[HTTP SERVER][security]")
{
    for (size_t i = 0; i < sizeof(s_hdr_ctl_cases) / sizeof(s_hdr_ctl_cases[0]); i++) {
        size_t bad_split = 0;
        bool accepted = parse_split_everywhere(s_hdr_ctl_cases[i].data,
                                               s_hdr_ctl_cases[i].len, &bad_split);
        char msg[64];
        if (accepted) {
            snprintf(msg, sizeof(msg), "case %u: accepted under every split", (unsigned)i);
        } else {
            snprintf(msg, sizeof(msg), "case %u: rejected at split %u", (unsigned)i, (unsigned)bad_split);
        }
        /* parse_split_everywhere() stops at the first rejection, and split 0
         * is the whole buffer, so an invalid value must be rejected there:
         * a later split means the whole-buffer parse let it through. */
        if (s_hdr_ctl_cases[i].valid) {
            TEST_ASSERT_TRUE_MESSAGE(accepted, msg);
        } else {
            TEST_ASSERT_FALSE_MESSAGE(accepted, msg);
            TEST_ASSERT_EQUAL_MESSAGE(0, bad_split, msg);
        }
    }
}

TEST_CASE("Control characters in header values are rejected with 400", "[HTTP SERVER][security]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_plain_test_server(8103, ESP_HTTPD_DEF_CTRL_PORT + 22);
    httpd_uri_t get_any = {
        .uri = "/any", .method = HTTP_GET, .handler = te_ok_handler,
    };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &get_any));

    /* End to end through the server, sent in one write and trickled one byte
     * per write (TCP may still coalesce the latter; the parser-level test
     * above covers buffer splits deterministically). */
    for (size_t i = 0; i < sizeof(s_hdr_ctl_cases) / sizeof(s_hdr_ctl_cases[0]); i++) {
        for (int trickle = 0; trickle < 2; trickle++) {
            mock_server_request_t req = {
                .data = s_hdr_ctl_cases[i].data,
                .len = s_hdr_ctl_cases[i].len,
                .max_bytes_per_write = trickle ? 1 : -1,
            };
            mock_server_response_t *resp = mock_server_send_request(8103, &req);
            TEST_ASSERT_NOT_NULL(resp);
            ESP_LOGI(TAG, "case %u (%s): status %d", (unsigned)i,
                     trickle ? "trickled" : "single write", resp->status_code);
            mock_server_assert_status(resp, s_hdr_ctl_cases[i].valid ? 200 : 400);
            mock_server_response_free(resp);
        }
    }
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

#ifdef CONFIG_HTTPD_WS_SUPPORT
/* ------------------------------------------------------------------------- *
 * White-box fixtures for the dedicated control-frame handler.
 *
 * These tests drive httpd_req_new() directly against a fake sock_db, feeding a
 * crafted (zero-masked) WebSocket frame through a recv_fn override and capturing
 * the server's reply through a send_fn override. No TCP/IP is involved, so they
 * run identically on hardware and under QEMU.
 * ------------------------------------------------------------------------- */
static int s_ws_data_handler_calls;
static int s_ws_control_handler_calls;
static httpd_ws_type_t s_ws_control_seen_type;
static size_t s_ws_control_seen_len;
static esp_err_t s_ws_control_ret;

static const uint8_t *s_ws_recv_data;
static size_t s_ws_recv_len;
static size_t s_ws_recv_off;

static uint8_t s_ws_sent[128];
static size_t s_ws_sent_len;

/* recv_fn override: serve the crafted frame byte stream, one chunk per call. */
static int ws_feed_recv(httpd_handle_t hd, int sockfd, char *buf, size_t buf_len, int flags)
{
    (void)hd; (void)sockfd; (void)flags;
    size_t remaining = s_ws_recv_len - s_ws_recv_off;
    if (remaining == 0) {
        return HTTPD_SOCK_ERR_FAIL;
    }
    size_t n = (buf_len < remaining) ? buf_len : remaining;
    memcpy(buf, s_ws_recv_data + s_ws_recv_off, n);
    s_ws_recv_off += n;
    return (int)n;
}

/* send_fn override: capture whatever the server sends back (the protocol reply). */
static int ws_capture_send(httpd_handle_t hd, int sockfd, const char *buf, size_t buf_len, int flags)
{
    (void)hd; (void)sockfd; (void)flags;
    for (size_t i = 0; i < buf_len && s_ws_sent_len < sizeof(s_ws_sent); i++) {
        s_ws_sent[s_ws_sent_len++] = (uint8_t)buf[i];
    }
    return (int)buf_len;
}

static esp_err_t ws_data_handler_spy(httpd_req_t *req)
{
    (void)req;
    s_ws_data_handler_calls++;
    return ESP_OK;
}

/* Mirrors what an application does: the control handler owns the protocol reply.
 * On a handler failure nothing is sent, because no other code replies for it. */
static esp_err_t ws_control_handler_spy(httpd_req_t *req, httpd_ws_frame_t *frame)
{
    s_ws_control_handler_calls++;
    s_ws_control_seen_type = frame->type;
    s_ws_control_seen_len = frame->len;
    if (s_ws_control_ret != ESP_OK) {
        return s_ws_control_ret;
    }

    switch (frame->type) {
    case HTTPD_WS_TYPE_PING:
        frame->type = HTTPD_WS_TYPE_PONG;
        return httpd_ws_send_frame(req, frame);
    case HTTPD_WS_TYPE_CLOSE:
        frame->len = 0;
        frame->payload = NULL;
        return httpd_ws_send_frame(req, frame);
    default:
        /* A PONG needs no reply */
        return ESP_OK;
    }
}

/* Wire a fake session/server and reset all fixtures around a single frame. */
static void ws_unit_ctx_init(struct httpd_data *hd, struct sock_db *session,
                             const uint8_t *frame, size_t frame_len)
{
    s_ws_data_handler_calls = 0;
    s_ws_control_handler_calls = 0;
    s_ws_control_seen_type = HTTPD_WS_TYPE_CONTINUE;
    s_ws_control_seen_len = 0;
    s_ws_control_ret = ESP_OK;
    s_ws_recv_data = frame;
    s_ws_recv_len = frame_len;
    s_ws_recv_off = 0;
    s_ws_sent_len = 0;
    memset(s_ws_sent, 0, sizeof(s_ws_sent));

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_open_sockets = 1;   /* keep any session enumeration in bounds */
    hd->config = config;
    hd->hd_sd = session;           /* non-NULL so httpd_sess_get() finds the reply target */
    hd->hd_req_aux.resp_hdrs = calloc(config.max_resp_headers, sizeof(*hd->hd_req_aux.resp_hdrs));
    TEST_ASSERT_NOT_NULL(hd->hd_req_aux.resp_hdrs);

    session->fd = 123;
    session->handle = (httpd_handle_t) hd;
    session->recv_fn = ws_feed_recv;
    session->send_fn = ws_capture_send;
    session->ws_handshake_done = true;
    session->ws_handler = ws_data_handler_spy;
    session->ws_close = false;
}

TEST_CASE("WS recv failure marks close without dispatching handler", "[HTTP SERVER][websocket]")
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    struct httpd_data hd = {0};
    struct sock_db session = {0};

    hd.config = config;
    hd.hd_req_aux.resp_hdrs = calloc(config.max_resp_headers, sizeof(*hd.hd_req_aux.resp_hdrs));
    TEST_ASSERT_NOT_NULL(hd.hd_req_aux.resp_hdrs);

    session.fd = 123;
    session.handle = (httpd_handle_t) &hd;
    session.recv_fn = ws_recv_fail_override;
    session.ws_handshake_done = true;
    session.ws_handler = ws_counting_handler;
    session.ws_control_frames = false;
    session.ws_close = false;

    ws_recv_fail_handler_calls = 0;

    esp_err_t ret = httpd_req_new(&hd, &session);

    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(0, ws_recv_fail_handler_calls);
    TEST_ASSERT_TRUE(session.ws_close);
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, hd.hd_req_aux.ws_type);

    free(hd.hd_req_aux.resp_hdrs);
}

/* Regression test: enabling CONFIG_HTTPD_WS_SUPPORT must not reject HTTP/1.0
 * traffic on non-WS endpoints. The HTTP/1.1 requirement only applies once
 * an "Upgrade: websocket" header confirms the request is a WS handshake. */
TEST_CASE("Non-WS HTTP/1.0 request is not rejected by WS version check", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_test_ws_server(8097, ESP_HTTPD_DEF_CTRL_PORT + 16);
    mock_server_request_t req = {
        .data = "GET /non-ws HTTP/1.0\r\n"
                "Host: localhost\r\n\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8097, &req);
    TEST_ASSERT_NOT_NULL(resp);
    /* No handler is registered for /non-ws, so the server returns 404.
     * The crucial assertion is that it is NOT 400 from the WS version check —
     * i.e., HTTP/1.0 was accepted at the parser level. */
    mock_server_assert_status(resp, 404);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

TEST_CASE("WS handshake missing Sec-WebSocket-Version returns 400", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_test_ws_server(8094, ESP_HTTPD_DEF_CTRL_PORT + 13);
    mock_server_request_t req = {
        .data = "GET /ws HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8094, &req);
    TEST_ASSERT_NOT_NULL(resp);
    mock_server_assert_status(resp, 400);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

TEST_CASE("WS handshake unsupported version returns 426 with Sec-WebSocket-Version header", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_test_ws_server(8093, ESP_HTTPD_DEF_CTRL_PORT + 12);
    mock_server_request_t req = {
        .data = "GET /ws HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                "Sec-WebSocket-Version: 12\r\n\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8093, &req);
    TEST_ASSERT_NOT_NULL(resp);
    mock_server_assert_status(resp, 426);
    TEST_ASSERT_NOT_NULL(strstr(resp->data, "Sec-WebSocket-Version: 13"));
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

#if CONFIG_HTTPD_WS_STRICTER_RFC6455
TEST_CASE("WS HTTP/1.0 upgrade request returns 400", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_test_ws_server(8091, ESP_HTTPD_DEF_CTRL_PORT + 10);
    mock_server_request_t req = {
        .data = "GET /ws HTTP/1.0\r\n"
                "Host: localhost\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                "Sec-WebSocket-Version: 13\r\n\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8091, &req);
    TEST_ASSERT_NOT_NULL(resp);

    mock_server_assert_status(resp, 400);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

TEST_CASE("WS handshake missing Host returns 400", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_test_ws_server(8090, ESP_HTTPD_DEF_CTRL_PORT + 9);
    mock_server_request_t req = {
        .data = "GET /ws HTTP/1.1\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                "Sec-WebSocket-Version: 13\r\n\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8090, &req);
    TEST_ASSERT_NOT_NULL(resp);
    mock_server_assert_status(resp, 400);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

TEST_CASE("WS handshake invalid Sec-WebSocket-Key returns 400", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = start_test_ws_server(8092, ESP_HTTPD_DEF_CTRL_PORT + 11);
    mock_server_request_t req = {
        .data = "GET /ws HTTP/1.1\r\n"
                "Host: localhost\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: AQID\r\n"
                "Sec-WebSocket-Version: 13\r\n\r\n",
    };
    mock_server_response_t *resp = mock_server_send_request(8092, &req);
    TEST_ASSERT_NOT_NULL(resp);
    mock_server_assert_status(resp, 400);
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
}

/* Common fake-session wiring for the strict recv-path tests: a single-socket
 * server whose scripted recv feeds `frame` and whose send is captured. */
static void ws_setup_recv_fixture(struct httpd_data *hd, httpd_req_t *req,
                                  struct httpd_req_aux *aux, struct sock_db *session,
                                  const uint8_t *frame, size_t frame_len)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    ws_scripted_recv_ctx = (ws_scripted_recv_ctx_t){ .data = frame, .len = frame_len };
    memset(&ws_send_capture_ctx, 0, sizeof(ws_send_capture_ctx));

    hd->config = config;
    hd->config.max_open_sockets = 1;
    hd->hd_sd = session;
    req->handle = hd;
    req->aux = aux;
    aux->sd = session;
    session->fd = 123;
    session->handle = (httpd_handle_t)hd;
    session->recv_fn = ws_scripted_recv_override;
    session->send_fn = ws_scripted_send_override;
    session->ws_handshake_done = true;
}

/* Common fake-session wiring for the send-path tests: a single-socket server
 * whose send is captured. ws_handshake_done is left to the caller so tests can
 * exercise the not-yet-handshaken path. */
static void ws_setup_send_fixture(struct httpd_data *hd, struct sock_db *session)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    memset(&ws_send_capture_ctx, 0, sizeof(ws_send_capture_ctx));

    hd->config = config;
    hd->config.max_open_sockets = 1;
    hd->hd_sd = session;
    session->fd = 123;
    session->handle = (httpd_handle_t)hd;
    session->send_fn = ws_scripted_send_override;
}

/* Asserts the session was marked closing and a CLOSE frame carrying the given
 * status code was emitted on the wire. */
static void ws_assert_close_sent(const struct sock_db *session, uint16_t code)
{
    const uint8_t expected_reply[] = { 0x88, 0x02, (uint8_t)(code >> 8U), (uint8_t)(code & 0xFFU) };

    TEST_ASSERT_TRUE(session->ws_close);
    TEST_ASSERT_EQUAL(sizeof(expected_reply), ws_send_capture_ctx.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_reply, ws_send_capture_ctx.data, sizeof(expected_reply));
}

TEST_CASE("WS recv RSV bit set sends CLOSE 1002 and marks close", "[HTTP SERVER][websocket]")
{
    static const uint8_t ws_frame[] = { 0xC1 }; /* RSV1=1, FIN=1, opcode TEXT */
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_get_frame_type(&req));
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv reserved non-control opcode sends CLOSE 1002", "[HTTP SERVER][websocket]")
{
    static const uint8_t ws_frame[] = { 0x83 }; /* FIN=1, opcode=0x3 (reserved) */
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv reserved control opcode sends CLOSE 1002", "[HTTP SERVER][websocket]")
{
    static const uint8_t ws_frame[] = { 0x8B }; /* FIN=1, opcode=0xB (reserved) */
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv fragmented control frame sends CLOSE 1002", "[HTTP SERVER][websocket]")
{
    static const uint8_t ws_frame[] = { 0x09 }; /* FIN=0, opcode=PING */
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv unmasked frame sends CLOSE 1002 and marks close", "[HTTP SERVER][websocket]")
{
    /* Length byte 0x02: MASK=0, payload len=2. recv_frame reads this as its
     * first byte (the opcode byte is taken from aux), so it exercises the
     * unmasked-client-frame rejection rather than the mask-key path. */
    static const uint8_t ws_frame[] = { 0x02 };
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));
    aux.ws_type = HTTPD_WS_TYPE_BINARY;
    aux.ws_final = true;

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_ws_recv_frame(&req, &frame, 0));
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv control frame with payload > 125 sends CLOSE 1002", "[HTTP SERVER][websocket]")
{
    /* PING (0x89), MASK=1 (0x80), length=126 (0x7E) — invalid extended length for control */
    static const uint8_t ws_frame[] = { 0x89, 0xFE };
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));
    session.ws_control_frames = false;

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv rejects non-minimal 16-bit payload length encoding", "[HTTP SERVER][websocket]")
{
    /* 0xFE = MASK=1 len=126; 0x00 0x7D = 125, which must use 7-bit form */
    static const uint8_t ws_frame[] = { 0xFE, 0x00, 0x7D };
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));
    aux.ws_type = HTTPD_WS_TYPE_TEXT;
    aux.ws_final = true;

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_recv_frame(&req, &frame, 0));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv rejects non-minimal 64-bit payload length encoding", "[HTTP SERVER][websocket]")
{
    /* 0xFF = MASK=1 len=127; value 65535 must use 16-bit form */
    static const uint8_t ws_frame[] = { 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF };
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));
    aux.ws_type = HTTPD_WS_TYPE_TEXT;
    aux.ws_final = true;

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_recv_frame(&req, &frame, 0));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS send refuses non-CLOSE frame once session is closing", "[HTTP SERVER][websocket]")
{
    /* RFC 6455 §5.5.1: after a CLOSE is sent/received, only a CLOSE may follow. */
    static const uint8_t payload[] = { 0x41, 0x42 };
    static const uint8_t expected_close[] = { 0x88, 0x00 }; /* CLOSE, zero-length */

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t data_frame = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)payload,
        .len = sizeof(payload),
    };
    httpd_ws_frame_t close_frame = {
        .type = HTTPD_WS_TYPE_CLOSE,
        .payload = NULL,
        .len = 0,
    };

    memset(&ws_send_capture_ctx, 0, sizeof(ws_send_capture_ctx));

    hd.config = config;
    hd.config.max_open_sockets = 1;
    hd.hd_sd = &session;
    session.fd = 123;
    session.handle = (httpd_handle_t)&hd;
    session.send_fn = ws_scripted_send_override;
    session.ws_close = true; /* a CLOSE has already been sent/received */

    /* A data frame must be refused and nothing may go on the wire. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_ws_send_frame_async(&hd, session.fd, &data_frame));
    TEST_ASSERT_EQUAL(0, ws_send_capture_ctx.len);

    /* The CLOSE frame itself is still permitted. */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_send_frame_async(&hd, session.fd, &close_frame));
    TEST_ASSERT_EQUAL(sizeof(expected_close), ws_send_capture_ctx.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_close, ws_send_capture_ctx.data, sizeof(expected_close));
}

TEST_CASE("WS auto CLOSE reply echoes received payload", "[HTTP SERVER][websocket]")
{
    /* CLOSE frame: FIN|CLOSE, MASK=1 len=4, zero mask, payload = 1000 + "OK" */
    static const uint8_t ws_frame[] = {
        0x88, 0x84, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE8, 'O', 'K'
    };
    static const uint8_t expected_reply[] = { 0x88, 0x04, 0x03, 0xE8, 'O', 'K' };

    struct httpd_data hd = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_req_t req = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(sizeof(expected_reply), ws_send_capture_ctx.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_reply, ws_send_capture_ctx.data, sizeof(expected_reply));
}

TEST_CASE("WS recv oversized frame fails connection with CLOSE 1009", "[HTTP SERVER][websocket]")
{
    /* A masked TEXT frame with a 4-byte payload, read with max_len = 2. The frame
     * does not fit, and the payload is still queued in the socket. The library
     * must fail the connection (CLOSE 1009). The scripted stream carries a second TEXT frame
     * after the payload to represent that queued data. */
    static const uint8_t ws_frame[] = {
        0x84, 0x00, 0x00, 0x00, 0x00, 'd', 'a', 't', 'a',   /* first frame, len 4, zero mask */
        0x81, 0x80, 0x00, 0x00, 0x00, 0x00                  /* a second frame that must never be read */
    };
    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));
    aux.ws_type = HTTPD_WS_TYPE_TEXT;
    aux.ws_final = true;

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, httpd_ws_recv_frame(&req, &frame, 2));
    ws_assert_close_sent(&session, 1009);

    /* The library must fail, not drain: only the length byte and the 4 mask
     * bytes are consumed. The 4 payload bytes and the whole second frame stay
     * unread. */
    TEST_ASSERT_EQUAL(5, ws_scripted_recv_ctx.offset);
}

TEST_CASE("WS recv rejects CLOSE frame with 1-byte payload", "[HTTP SERVER][websocket]")
{
    /* CLOSE with 1-byte body — always invalid */
    static const uint8_t ws_frame[] = { 0x88, 0x81, 0x00, 0x00, 0x00, 0x00, 0x00 };

    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv rejects CLOSE frame with invalid close code", "[HTTP SERVER][websocket]")
{
    /* Close code 1005 is reserved and must not appear on the wire */
    static const uint8_t ws_frame[] = { 0x88, 0x82, 0x00, 0x00, 0x00, 0x00, 0x03, 0xED };

    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("WS recv rejects CLOSE frame with invalid UTF-8 reason", "[HTTP SERVER][websocket]")
{
    /* Code 1000 (valid) but reason is overlong UTF-8 0xC0 0xAF */
    static const uint8_t ws_frame[] = {
        0x88, 0x84, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE8, 0xC0, 0xAF
    };

    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1007);
}

TEST_CASE("WS recv rejects invalid UTF-8 in text frame", "[HTTP SERVER][websocket]")
{
    /* recv_frame starts at the second byte (get_frame_type already consumed the
     * opcode). Second byte 0x82: MASK=1 len=2, zero mask key, payload 0xC0 0xAF
     * (an overlong UTF-8 encoding). aux.ws_type is forced to TEXT below so the
     * UTF-8 validator runs on this payload. */
    static const uint8_t ws_frame[] = { 0x82, 0x00, 0x00, 0x00, 0x00, 0xC0, 0xAF };

    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {0};
    uint8_t payload[2] = {0};

    frame.payload = payload;
    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));
    aux.ws_type = HTTPD_WS_TYPE_TEXT;
    aux.ws_final = true;

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_recv_frame(&req, &frame, 2));
    ws_assert_close_sent(&session, 1007);
}

TEST_CASE("WS recv accepts CLOSE frame with IANA close code 1013", "[HTTP SERVER][websocket]")
{
    /* CLOSE, MASK=1 len=2, zero mask, payload code 1013 (0x03F5) */
    static const uint8_t ws_frame[] = {
        0x88, 0x82, 0x00, 0x00, 0x00, 0x00, 0x03, 0xF5
    };
    /* Strict mode echoes the received CLOSE payload back to the client. */
    static const uint8_t expected_reply[] = { 0x88, 0x02, 0x03, 0xF5 };

    struct httpd_data hd = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_req_t req = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));

    /* Validator accepts 1013 → auto CLOSE-echo path runs successfully. */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_get_frame_type(&req));
    TEST_ASSERT_EQUAL(sizeof(expected_reply), ws_send_capture_ctx.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_reply, ws_send_capture_ctx.data, sizeof(expected_reply));
}

TEST_CASE("httpd_ws_validate_utf8 accepts valid and rejects malformed UTF-8", "[HTTP SERVER][websocket]")
{
    /* Empty buffer is valid; NULL with len=0 is also valid. */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_validate_utf8(NULL, 0));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_validate_utf8((const uint8_t *)"", 0));

    /* NULL with non-zero length is rejected. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(NULL, 4));

    /* Valid ASCII and well-formed multi-byte sequences. */
    static const uint8_t valid_ascii[]  = { 'h', 'e', 'l', 'l', 'o' };
    static const uint8_t valid_two[]    = { 0xC3, 0xB1 };                   /* U+00F1 */
    static const uint8_t valid_three[]  = { 0xE2, 0x82, 0xAC };             /* U+20AC */
    static const uint8_t valid_four[]   = { 0xF0, 0x9F, 0x98, 0x80 };       /* U+1F600 */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_validate_utf8(valid_ascii, sizeof(valid_ascii)));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_validate_utf8(valid_two,   sizeof(valid_two)));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_validate_utf8(valid_three, sizeof(valid_three)));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_validate_utf8(valid_four,  sizeof(valid_four)));

    /* Overlong 2-byte (C0 80 would encode U+0000). */
    static const uint8_t overlong2[]    = { 0xC0, 0x80 };
    /* Overlong 3-byte (E0 80 80). */
    static const uint8_t overlong3[]    = { 0xE0, 0x80, 0x80 };
    /* UTF-16 surrogate (ED A0 80 = U+D800). */
    static const uint8_t surrogate[]    = { 0xED, 0xA0, 0x80 };
    /* Beyond U+10FFFF (F4 90 80 80). */
    static const uint8_t beyond_max[]   = { 0xF4, 0x90, 0x80, 0x80 };
    /* Invalid lead byte F5. */
    static const uint8_t bad_lead[]     = { 0xF5, 0x80, 0x80, 0x80 };
    /* Stray continuation byte without a lead. */
    static const uint8_t stray_trail[]  = { 0x80 };
    /* Truncated 2-byte sequence (C3 without trail). */
    static const uint8_t truncated[]    = { 0xC3 };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(overlong2,   sizeof(overlong2)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(overlong3,   sizeof(overlong3)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(surrogate,   sizeof(surrogate)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(beyond_max,  sizeof(beyond_max)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(bad_lead,    sizeof(bad_lead)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(stray_trail, sizeof(stray_trail)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_validate_utf8(truncated,   sizeof(truncated)));
}

TEST_CASE("httpd_ws_close_session emits CLOSE with code and reason, marks closing", "[HTTP SERVER][websocket]")
{
    /* Expected wire bytes: FIN|CLOSE, len=5, 0x03E8 (=1000), "bye" */
    static const uint8_t expected[] = { 0x88, 0x05, 0x03, 0xE8, 'b', 'y', 'e' };

    struct httpd_data hd = {0};
    struct sock_db session = {0};

    ws_setup_send_fixture(&hd, &session);
    session.ws_handshake_done = true;

    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_close_session(&hd, session.fd, 1000, "bye"));
    TEST_ASSERT_TRUE(session.ws_close);
    TEST_ASSERT_EQUAL(sizeof(expected), ws_send_capture_ctx.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, ws_send_capture_ctx.data, sizeof(expected));
}

TEST_CASE("httpd_ws_close_session rejects invalid input and is idempotent", "[HTTP SERVER][websocket]")
{
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    /* Reason buffer 124 bytes (exceeds 123-byte cap). */
    char too_long[125];
    memset(too_long, 'x', sizeof(too_long) - 1);
    too_long[sizeof(too_long) - 1] = '\0';
    /* Reason containing overlong UTF-8. */
    static const char bad_utf8[] = { (char)0xC0, (char)0x80, '\0' };

    ws_setup_send_fixture(&hd, &session);

    /* Not-yet-handshaken socket → ESP_ERR_INVALID_STATE, no send. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, httpd_ws_close_session(&hd, session.fd, 1000, NULL));
    TEST_ASSERT_EQUAL(0, ws_send_capture_ctx.len);

    session.ws_handshake_done = true;

    /* Reserved close code → ESP_ERR_INVALID_ARG, no send. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_close_session(&hd, session.fd, 1005, NULL));
    TEST_ASSERT_EQUAL(0, ws_send_capture_ctx.len);

    /* Reason over 123 bytes → ESP_ERR_INVALID_ARG, no send. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_close_session(&hd, session.fd, 1000, too_long));
    TEST_ASSERT_EQUAL(0, ws_send_capture_ctx.len);

    /* Reason with malformed UTF-8 → ESP_ERR_INVALID_ARG, no send. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_ws_close_session(&hd, session.fd, 1000, bad_utf8));
    TEST_ASSERT_EQUAL(0, ws_send_capture_ctx.len);

    /* Valid close emits a CLOSE frame and marks ws_close. */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_close_session(&hd, session.fd, 1000, NULL));
    TEST_ASSERT_TRUE(session.ws_close);
    TEST_ASSERT_EQUAL(4, ws_send_capture_ctx.len); /* 0x88 0x02 0x03 0xE8 */

    /* Second call on an already-closing session is a no-op (returns OK, no second send). */
    size_t bytes_after_first = ws_send_capture_ctx.len;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_close_session(&hd, session.fd, 1001, "again"));
    TEST_ASSERT_EQUAL(bytes_after_first, ws_send_capture_ctx.len);

    /* Already-closing wins over argument validation: invalid code and reason
     * are not inspected because nothing will be sent. */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_close_session(&hd, session.fd, 1005, bad_utf8));
    TEST_ASSERT_EQUAL(bytes_after_first, ws_send_capture_ctx.len);
}

TEST_CASE("WS recv short mask-key read fails the connection", "[HTTP SERVER][websocket]")
{
    /* Second byte 0x82: MASK=1 len=2. The buffer ends here, so the mask-key
     * read returns short. The desynchronized stream must fail the connection
     * per RFC 6455 §7.1.7: session marked closing, CLOSE 1002 emitted. */
    static const uint8_t ws_frame[] = { 0x82 };

    struct httpd_data hd = {0};
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {0};

    ws_setup_recv_fixture(&hd, &req, &aux, &session, ws_frame, sizeof(ws_frame));
    aux.ws_type = HTTPD_WS_TYPE_BINARY;
    aux.ws_final = true;

    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_recv_frame(&req, &frame, 0));
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, aux.ws_type);
    ws_assert_close_sent(&session, 1002);
}

TEST_CASE("httpd_ws_close_session rolls back ws_close when send fails", "[HTTP SERVER][websocket]")
{
    struct httpd_data hd = {0};
    struct sock_db session = {0};

    ws_setup_send_fixture(&hd, &session);
    session.send_fn = ws_send_fail_override; /* every send returns -1 */
    session.ws_handshake_done = true;

    /* First attempt: transport send fails, ws_close must be rolled back so
     * the caller can retry and the post-CLOSE outbound gate doesn't strand
     * the session. */
    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_ws_close_session(&hd, session.fd, 1000, NULL));
    TEST_ASSERT_FALSE(session.ws_close);

    /* A second attempt with a working transport now succeeds (proving the
     * idempotency short-circuit didn't permanently no-op the session). */
    session.send_fn = ws_scripted_send_override;
    memset(&ws_send_capture_ctx, 0, sizeof(ws_send_capture_ctx));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_close_session(&hd, session.fd, 1000, NULL));
    TEST_ASSERT_TRUE(session.ws_close);
    TEST_ASSERT_EQUAL(4, ws_send_capture_ctx.len); /* 0x88 0x02 0x03 0xE8 */
}
#endif /* CONFIG_HTTPD_WS_STRICTER_RFC6455 */

TEST_CASE("WS send uses 16-bit length encoding for exactly 65535-byte payload", "[HTTP SERVER][websocket]")
{
    static const uint8_t expected_header[] = { 0x82, 0x7E, 0xFF, 0xFF };

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {
        .type = HTTPD_WS_TYPE_BINARY,
        .payload = NULL,
        .len = UINT16_MAX,
    };

    memset(&ws_send_capture_ctx, 0, sizeof(ws_send_capture_ctx));

    hd.config = config;
    hd.config.max_open_sockets = 1;
    hd.hd_sd = &session;
    session.fd = 123;
    session.handle = (httpd_handle_t)&hd;
    session.send_fn = ws_scripted_send_override;

    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_send_frame_async(&hd, session.fd, &frame));
    TEST_ASSERT_EQUAL(sizeof(expected_header), ws_send_capture_ctx.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_header, ws_send_capture_ctx.data, sizeof(expected_header));
}

TEST_CASE("WS control handler owns the PONG reply for PING", "[HTTP SERVER][websocket]")
{
    /* Masked (zero-key) PING carrying a 2-byte payload "Hi". */
    static const uint8_t ping_frame[] = { 0x89, 0x82, 0x00, 0x00, 0x00, 0x00, 'H', 'i' };
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    ws_unit_ctx_init(&hd, &session, ping_frame, sizeof(ping_frame));
    session.ws_control_frames = true;
    session.ws_control_handler = ws_control_handler_spy;

    esp_err_t ret = httpd_req_new(&hd, &session);

    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(1, s_ws_control_handler_calls);
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_PING, s_ws_control_seen_type);
    TEST_ASSERT_EQUAL(2, s_ws_control_seen_len);
    TEST_ASSERT_EQUAL(0, s_ws_data_handler_calls);   /* control frame must not reach data handler */
    TEST_ASSERT_GREATER_THAN(0, s_ws_sent_len);
    TEST_ASSERT_EQUAL_HEX8(0x8A, s_ws_sent[0]);      /* FIN | PONG, sent by the handler */
    TEST_ASSERT_FALSE(session.ws_close);

    free(hd.hd_req_aux.resp_hdrs);
}

TEST_CASE("WS control handler owns the CLOSE reply for CLOSE", "[HTTP SERVER][websocket]")
{
    static const uint8_t close_frame[] = { 0x88, 0x80, 0x00, 0x00, 0x00, 0x00 };
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    ws_unit_ctx_init(&hd, &session, close_frame, sizeof(close_frame));
    session.ws_control_frames = true;
    session.ws_control_handler = ws_control_handler_spy;

    esp_err_t ret = httpd_req_new(&hd, &session);

    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(1, s_ws_control_handler_calls);
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_CLOSE, s_ws_control_seen_type);
    TEST_ASSERT_EQUAL(0, s_ws_data_handler_calls);
    TEST_ASSERT_GREATER_THAN(0, s_ws_sent_len);
    TEST_ASSERT_EQUAL_HEX8(0x88, s_ws_sent[0]);      /* FIN | CLOSE, sent by the handler */
    TEST_ASSERT_TRUE(session.ws_close);              /* server marked the session for close */

    free(hd.hd_req_aux.resp_hdrs);
}

TEST_CASE("WS control handler receives PONG with no reply", "[HTTP SERVER][websocket]")
{
    static const uint8_t pong_frame[] = { 0x8A, 0x80, 0x00, 0x00, 0x00, 0x00 };
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    ws_unit_ctx_init(&hd, &session, pong_frame, sizeof(pong_frame));
    session.ws_control_frames = true;
    session.ws_control_handler = ws_control_handler_spy;

    esp_err_t ret = httpd_req_new(&hd, &session);

    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(1, s_ws_control_handler_calls);
    TEST_ASSERT_EQUAL(HTTPD_WS_TYPE_PONG, s_ws_control_seen_type);
    TEST_ASSERT_EQUAL(0, s_ws_data_handler_calls);
    TEST_ASSERT_EQUAL(0, s_ws_sent_len);             /* a PONG is never answered */
    TEST_ASSERT_FALSE(session.ws_close);

    free(hd.hd_req_aux.resp_hdrs);
}

TEST_CASE("WS without control handler auto-replies PING (backward compatible)", "[HTTP SERVER][websocket]")
{
    /* Mode 1: no control handler, flag off -> server must still auto-reply PONG and
     * must not dispatch the PING to the data handler (unchanged legacy behavior). */
    static const uint8_t ping_frame[] = { 0x89, 0x80, 0x00, 0x00, 0x00, 0x00 };
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    ws_unit_ctx_init(&hd, &session, ping_frame, sizeof(ping_frame));
    session.ws_control_frames = false;
    session.ws_control_handler = NULL;

    esp_err_t ret = httpd_req_new(&hd, &session);

    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(0, s_ws_control_handler_calls);
    TEST_ASSERT_EQUAL(0, s_ws_data_handler_calls);
    TEST_ASSERT_GREATER_THAN(0, s_ws_sent_len);
    TEST_ASSERT_EQUAL_HEX8(0x8A, s_ws_sent[0]);      /* auto PONG */

    free(hd.hd_req_aux.resp_hdrs);
}

TEST_CASE("WS control handler error sends no reply and closes socket", "[HTTP SERVER][websocket]")
{
    /* A PING is used so ws_close stays false and cleanup does not touch the fake
     * control socket. The handler owns the reply, so a handler failure puts nothing
     * on the wire, and httpd_req_new() propagates the error so the caller closes
     * the socket. */
    static const uint8_t ping_frame[] = { 0x89, 0x80, 0x00, 0x00, 0x00, 0x00 };
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    ws_unit_ctx_init(&hd, &session, ping_frame, sizeof(ping_frame));
    session.ws_control_frames = true;
    session.ws_control_handler = ws_control_handler_spy;
    s_ws_control_ret = ESP_FAIL;

    esp_err_t ret = httpd_req_new(&hd, &session);

    TEST_ASSERT_EQUAL(ESP_FAIL, ret);                /* error propagated to caller */
    TEST_ASSERT_EQUAL(1, s_ws_control_handler_calls);
    TEST_ASSERT_EQUAL(0, s_ws_sent_len);             /* no reply: the handler owns it */

    free(hd.hd_req_aux.resp_hdrs);
}

/* Fails if httpd_ws_send_data() queues the send on the server task, whose wait for itself never ends, or sends
 * directly on other tasks */
TEST_CASE("httpd_ws_send_data sends the frame directly on the server task", "[HTTP SERVER][websocket]")
{
    static const uint8_t payload[] = { 'h', 'i' };
    /* Expected wire bytes: FIN|TEXT, unmasked len=2, "hi" */
    static const uint8_t expected[] = { 0x81, 0x02, 'h', 'i' };
    const UBaseType_t slots = 2;
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)payload,
        .len = sizeof(payload),
    };

    ws_unit_ctx_init(&hd, &session, NULL, 0);
    /* No control socket: an attempt to queue fails at once instead of blocking the test */
    hd.msg_fd = -1;
    hd.ctrl_sock_semaphore = xSemaphoreCreateCounting(slots, slots);
    TEST_ASSERT_NOT_NULL(hd.ctrl_sock_semaphore);
    /* httpd_is_server_task() only compares the caller with this handle */
    hd.hd_td.handle = xTaskGetCurrentTaskHandle();
    esp_err_t direct_ret = httpd_ws_send_data(&hd, session.fd, &frame);
    size_t direct_len = s_ws_sent_len;
    UBaseType_t slots_after_direct = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);

    hd.hd_td.handle = NULL;
    esp_err_t queued_ret = httpd_ws_send_data(&hd, session.fd, &frame);
    UBaseType_t slots_after_queued = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);
    vSemaphoreDelete(hd.ctrl_sock_semaphore);
    free(hd.hd_req_aux.resp_hdrs);

    TEST_ASSERT_EQUAL(ESP_OK, direct_ret);
    TEST_ASSERT_EQUAL(sizeof(expected), direct_len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, s_ws_sent, sizeof(expected));
    TEST_ASSERT_EQUAL(slots, slots_after_direct);
    TEST_ASSERT_EQUAL(ESP_FAIL, queued_ret);
    TEST_ASSERT_EQUAL_MESSAGE(slots, slots_after_queued, "the failed attempt to queue left a slot taken");
    TEST_ASSERT_EQUAL_MESSAGE(sizeof(expected), s_ws_sent_len, "the second call put bytes on the wire");
}

#endif /* CONFIG_HTTPD_WS_SUPPORT */

/********* URL query / header pointer-accessor tests *********
 * These exercise httpd_req_get_url_query_str_ptr() and
 * httpd_req_get_hdr_value_str_ptr() against hand-built requests that mirror
 * the parser's output: the query is parsed with http_parser_parse_url() (the
 * exact mechanism the server uses), and the header scratch buffer reproduces
 * the parser layout ("Field: value" with the CRLF terminators replaced by
 * null bytes). The new pointer APIs are cross-checked against the existing
 * copy/length variants so any divergence is caught.
 *
 * Note: these assume CONFIG_HTTPD_VALIDATE_REQ is disabled (the default), so
 * httpd_valid_req() accepts the stack request used here. */

/* Parse a query-carrying URI into a stack request, like verify_url() does */
static void build_query_req(httpd_req_t *req, struct httpd_req_aux *aux, const char *uri)
{
    memset(req, 0, sizeof(*req));
    memset(aux, 0, sizeof(*aux));
    req->aux = aux;
    strlcpy((char *)req->uri, uri, sizeof(req->uri));
    http_parser_url_init(&aux->url_parse_res);
    TEST_ASSERT_EQUAL(0, http_parser_parse_url(req->uri, strlen(req->uri), 0,
                                               &aux->url_parse_res));
}

TEST_CASE("httpd_req_get_url_query_str_ptr returns query without copy", "[HTTP SERVER]")
{
    httpd_req_t req;
    struct httpd_req_aux aux;
    const char *expected = "foo=bar&baz=qux";
    build_query_req(&req, &aux, "/path?foo=bar&baz=qux");

    const char *q = NULL;
    size_t qlen = 0;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_req_get_url_query_str_ptr(&req, &q, &qlen));
    TEST_ASSERT_NOT_NULL(q);
    TEST_ASSERT_EQUAL(strlen(expected), qlen);
    TEST_ASSERT_EQUAL(0, memcmp(q, expected, qlen));

    /* Must point into the request URI buffer, i.e. no copy was made */
    TEST_ASSERT_TRUE(q >= req.uri && q < req.uri + sizeof(req.uri));

    /* Cross-check against the length and copy variants */
    TEST_ASSERT_EQUAL(qlen, httpd_req_get_url_query_len(&req));
    char buf[64];
    TEST_ASSERT_EQUAL(ESP_OK, httpd_req_get_url_query_str(&req, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL(0, strncmp(buf, q, qlen));
}

TEST_CASE("httpd_req_get_url_query_str_ptr handles empty and missing query", "[HTTP SERVER]")
{
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    req.aux = &aux;
    const char *q = NULL;
    size_t qlen = 0;

    /* Empty URI -> ESP_FAIL */
    TEST_ASSERT_EQUAL(ESP_FAIL, httpd_req_get_url_query_str_ptr(&req, &q, &qlen));

    /* URI without a query -> ESP_ERR_NOT_FOUND */
    build_query_req(&req, &aux, "/path/only");
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, httpd_req_get_url_query_str_ptr(&req, &q, &qlen));
}

TEST_CASE("httpd_req_get_url_query_str_ptr validates NULL args", "[HTTP SERVER][security]")
{
    httpd_req_t req;
    struct httpd_req_aux aux;
    build_query_req(&req, &aux, "/p?x=1");

    const char *q = NULL;
    size_t qlen = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_req_get_url_query_str_ptr(NULL, &q, &qlen));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_req_get_url_query_str_ptr(&req, NULL, &qlen));
    /* Regression: a query is present, so a NULL buf_len used to be written to */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, httpd_req_get_url_query_str_ptr(&req, &q, NULL));
}

TEST_CASE("httpd_req_get_hdr_value_str_ptr returns value without copy", "[HTTP SERVER]")
{
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    /* Parser layout: "Field: value" entries, CRLF terminators replaced by nulls */
    static char scratch[] = "Host: example.com\0\0X-Custom: hello world";
    aux.scratch = scratch;
    aux.req_hdrs_count = 2;
    req.aux = &aux;

    const char *val = NULL;
    size_t vlen = 0;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_req_get_hdr_value_str_ptr(&req, "X-Custom", &val, &vlen));
    TEST_ASSERT_EQUAL(strlen("hello world"), vlen);
    TEST_ASSERT_EQUAL(0, strcmp(val, "hello world"));

    /* Must point into the scratch buffer, i.e. no copy was made */
    TEST_ASSERT_TRUE(val >= scratch && val < scratch + sizeof(scratch));

    /* Field match is case-insensitive, like the copy variant */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_req_get_hdr_value_str_ptr(&req, "host", &val, &vlen));
    TEST_ASSERT_EQUAL(0, strcmp(val, "example.com"));

    /* Cross-check the new pointer API against the length and copy variants */
    TEST_ASSERT_EQUAL(strlen("hello world"), httpd_req_get_hdr_value_len(&req, "X-Custom"));
    char buf[32];
    TEST_ASSERT_EQUAL(ESP_OK, httpd_req_get_hdr_value_str(&req, "X-Custom", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL(0, strcmp(buf, "hello world"));

    /* Missing field -> ESP_ERR_NOT_FOUND */
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND,
                      httpd_req_get_hdr_value_str_ptr(&req, "Nonexistent", &val, &vlen));
}

TEST_CASE("httpd_req_get_hdr_value_str_ptr validates NULL args", "[HTTP SERVER][security]")
{
    httpd_req_t req = {0};
    struct httpd_req_aux aux = {0};
    static char scratch[] = "X-Custom: hello world";
    aux.scratch = scratch;
    aux.req_hdrs_count = 1;
    req.aux = &aux;

    const char *val = NULL;
    size_t vlen = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_req_get_hdr_value_str_ptr(NULL, "X-Custom", &val, &vlen));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_req_get_hdr_value_str_ptr(&req, NULL, &val, &vlen));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_req_get_hdr_value_str_ptr(&req, "X-Custom", NULL, &vlen));
    /* Regression-style guard: a value is present, so a NULL val_len must be
     * rejected rather than written to */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      httpd_req_get_hdr_value_str_ptr(&req, "X-Custom", &val, NULL));
}

/*
 * Each server loop turn runs one queued work item, then reads ready sessions,
 * then accepts new connections. A gate work item parks the server task, so a
 * test controls which turn sees which socket event.
 */
#define SC_GATE_TIMEOUT_MS  2000
#define SC_SETTLE_MS        50

static SemaphoreHandle_t s_sc_gate;
static SemaphoreHandle_t s_sc_gate_entered;
static const char s_sc_get_root[] = "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n";

static void sc_gate_work(void *arg)
{
    (void)arg;
    xSemaphoreGive(s_sc_gate_entered);
    /* Timeout: a failing test may never release the gate */
    xSemaphoreTake(s_sc_gate, pdMS_TO_TICKS(SC_GATE_TIMEOUT_MS));
}

static void sc_noop_work(void *arg)
{
    (void)arg;
}

static esp_err_t sc_root_handler(httpd_req_t *req)
{
    return httpd_resp_sendstr(req, "hello");
}

static httpd_handle_t sc_start_server_with_config(const httpd_config_t *config, const httpd_uri_t *uri)
{
    s_sc_gate = xSemaphoreCreateBinary();
    s_sc_gate_entered = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_gate);
    TEST_ASSERT_NOT_NULL(s_sc_gate_entered);

    httpd_handle_t hd = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_start(&hd, config));
    httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = sc_root_handler };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &root));
    if (uri) {
        TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, uri));
    }
    return hd;
}

static httpd_handle_t sc_start_server(uint16_t port, uint16_t ctrl_port, const httpd_uri_t *uri)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = port;
    config.ctrl_port = ctrl_port;
    return sc_start_server_with_config(&config, uri);
}

static void sc_stop_server(httpd_handle_t hd)
{
    /* Release a parked gate, so that httpd_stop() can finish */
    xSemaphoreGive(s_sc_gate);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
    vSemaphoreDelete(s_sc_gate);
    vSemaphoreDelete(s_sc_gate_entered);
    s_sc_gate = NULL;
    s_sc_gate_entered = NULL;
}

static int sc_connect_and_send(uint16_t port, const void *data, size_t len)
{
    int fd = mock_server_connect(port);
    TEST_ASSERT_GREATER_OR_EQUAL(0, fd);
    TEST_ASSERT_EQUAL(ESP_OK, mock_server_send_raw(fd, data, len));
    return fd;
}

static void sc_expect_status(int fd, int status, const char *msg)
{
    mock_server_response_t *resp = mock_server_recv_headers(fd, 2000);
    int got = resp ? resp->status_code : -1;
    mock_server_response_free(resp);
    TEST_ASSERT_EQUAL_MESSAGE(status, got, msg);
}

static void sc_wait_gate_entered(void)
{
    TEST_ASSERT_TRUE_MESSAGE(xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE,
                             "server task did not reach the gate work item");
}

static size_t sc_recv_upto(int fd, uint8_t *buf, size_t cap)
{
    struct timeval tv = { .tv_sec = 2 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    size_t len = 0;
    while (len < cap) {
        int n = recv(fd, buf + len, cap - len, 0);
        if (n <= 0) {
            break;
        }
        len += n;
    }
    return len;
}

static void sc_recv_all(int fd, char *buf, size_t cap)
{
    size_t len = sc_recv_upto(fd, (uint8_t *)buf, cap - 1);
    buf[len] = '\0';
}

/* True on EOF, a reset, or ENOTCONN (lwIP, once a recv read the FIN) within 2 s */
static bool sc_wait_closed(int fd)
{
    struct timeval tv = { .tv_sec = 2 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char c;
    int n = recv(fd, &c, 1, 0);
    return n == 0 || (n < 0 && (errno == ECONNRESET || errno == ENOTCONN));
}

static int sc_other_client_fd(httpd_handle_t hd, int exclude)
{
    int fds[4];
    size_t n = sizeof(fds) / sizeof(fds[0]);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_get_client_list(hd, &n, fds));
    for (size_t i = 0; i < n; i++) {
        if (fds[i] != exclude) {
            return fds[i];
        }
    }
    return -1;
}

#define SC_SERVER_PORT 8110

static struct {
    httpd_handle_t hd;
    int fd;
} s_sc_mark;

static void sc_mark_work(void *arg)
{
    (void)arg;
    httpd_socket_send(s_sc_mark.hd, s_sc_mark.fd, "MARK", 4, 0);
}

/* Queues [gate][no-op][no-op]. The test queues A's close from its own task, so A stays served and that close
 * goes stale once A's FIN deletes it. */
static esp_err_t sc_bye_handler(httpd_req_t *req)
{
    httpd_queue_work(req->handle, sc_gate_work, NULL);
    httpd_queue_work(req->handle, sc_noop_work, NULL);
    httpd_queue_work(req->handle, sc_noop_work, NULL);
    return httpd_resp_sendstr(req, "bye");
}

static esp_err_t sc_late_handler(httpd_req_t *req)
{
    /* B's own close, asked for on the server task, must still be queued after MARK */
    s_sc_mark.hd = req->handle;
    s_sc_mark.fd = httpd_req_to_sockfd(req);
    httpd_queue_work(req->handle, sc_mark_work, NULL);
    httpd_sess_trigger_close(req->handle, s_sc_mark.fd);
    return httpd_resp_sendstr(req, "late");
}

TEST_CASE("Queued session close does not close a newer connection in the same slot", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_uri_t bye = { .uri = "/bye", .method = HTTP_GET, .handler = sc_bye_handler };
    httpd_handle_t hd = sc_start_server(SC_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 30, &bye);
    httpd_uri_t late = { .uri = "/late", .method = HTTP_GET, .handler = sc_late_handler };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &late));

    static const char get_bye[] = "GET /bye HTTP/1.1\r\nHost: localhost\r\n\r\n";
    int a = sc_connect_and_send(SC_SERVER_PORT, get_bye, strlen(get_bye));
    sc_expect_status(a, 200, "GET /bye was not answered");
    sc_wait_gate_entered();
    int a_srv = sc_other_client_fd(hd, -1);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_sess_trigger_close(hd, a_srv));

    /* While parked, A ends and B connects. Turn 1 deletes A and accepts B into A's slot, turn 2 runs B's handler
     * (MARK, then B's close behind it), turn 3 runs the close queued for A. */
    close(a);
    static const char get_late[] = "GET /late HTTP/1.1\r\nHost: localhost\r\n\r\n";
    int b = sc_connect_and_send(SC_SERVER_PORT, get_late, strlen(get_late));
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);

    char buf[256];
    sc_recv_all(b, buf, sizeof(buf));
    bool b_closed = sc_wait_closed(b);
    /* Clean up before asserting: a failed assertion ends the test */
    close(b);
    sc_stop_server(hd);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, "HTTP/1.1 200"), "B got no response");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, "lateMARK"), "close queued for A closed B");
    TEST_ASSERT_TRUE_MESSAGE(b_closed, "B's own queued close did not run");
}

#define SC_ASYNC_SERVER_PORT 8114

static httpd_req_t *s_sc_async_req;
static SemaphoreHandle_t s_sc_async_ready;

static esp_err_t sc_async_handler(httpd_req_t *req)
{
    esp_err_t err = httpd_req_async_handler_begin(req, &s_sc_async_req);
    if (err == ESP_OK) {
        xSemaphoreGive(s_sc_async_ready);
    }
    return err;
}

/* On a timeout the server is left running: a late handler can still go async */
static void sc_wait_async_ready(int client)
{
    if (xSemaphoreTake(s_sc_async_ready, pdMS_TO_TICKS(1000)) != pdTRUE) {
        close(client);
        TEST_FAIL_MESSAGE("request did not go async in time, server left running");
    }
}

/* Does not assert, so the caller can clean up */
static bool sc_is_listed(httpd_handle_t hd, int fd)
{
    int fds[8];
    size_t n = sizeof(fds) / sizeof(fds[0]);
    if (httpd_get_client_list(hd, &n, fds) != ESP_OK) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (fds[i] == fd) {
            return true;
        }
    }
    return false;
}

/* Park the server, queue a second gate, complete @p req. True once the server parks
 * in the second gate, after the turn that saw the completion; the caller releases it. */
static bool sc_complete_parked(httpd_handle_t hd, httpd_req_t *req, esp_err_t *complete_err)
{
    bool parked = httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK &&
                  xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE;
    bool queued = httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK;
    *complete_err = httpd_req_async_handler_complete(req);
    xSemaphoreGive(s_sc_gate);
    return parked && queued && xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE;
}

TEST_CASE("Close triggered during an async request disconnects the client at once", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    httpd_uri_t async = { .uri = "/async", .method = HTTP_GET, .handler = sc_async_handler };
    httpd_handle_t hd = sc_start_server(SC_ASYNC_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 34, &async);

    static const char get_async[] = "GET /async HTTP/1.1\r\nHost: localhost\r\n\r\n";
    int a = sc_connect_and_send(SC_ASYNC_SERVER_PORT, get_async, strlen(get_async));
    sc_wait_async_ready(a);

    int srv_fd = httpd_req_to_sockfd(s_sc_async_req);
    esp_err_t trigger_err = httpd_sess_trigger_close(hd, srv_fd);
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));

    bool closed_before = sc_wait_closed(a);
    esp_err_t send_err = httpd_resp_sendstr(s_sc_async_req, "async");
    bool listed_before = sc_is_listed(hd, srv_fd);

    esp_err_t complete_err;
    bool synced = sc_complete_parked(hd, s_sc_async_req, &complete_err);
    bool listed_after = sc_is_listed(hd, srv_fd);
    xSemaphoreGive(s_sc_gate);

    close(a);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, trigger_err, "close could not be queued");
    TEST_ASSERT_TRUE_MESSAGE(closed_before, "client was not disconnected before the request completed");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK, send_err, "async copy could still send after the close");
    TEST_ASSERT_TRUE_MESSAGE(listed_before, "session was deleted while the async copy still used it");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, complete_err, "async request could not be completed");
    TEST_ASSERT_TRUE_MESSAGE(synced, "server did not reach the barrier after the request completed");
    TEST_ASSERT_FALSE_MESSAGE(listed_after, "session was not deleted when the request completed");
}

#define SC_ASYNC_RECV_SERVER_PORT 8116
#define SC_RECV_WAIT_S            5

static struct {
    int fd;
    volatile bool returned;
    int ret;
    TickType_t returned_at;
    SemaphoreHandle_t done;
} s_sc_recv;

static void sc_recv_worker(void *arg)
{
    httpd_req_t *copy = arg;
    char buf[100];
    xSemaphoreGive(s_sc_async_ready);
    s_sc_recv.ret = httpd_req_recv(copy, buf, sizeof(buf));
    s_sc_recv.returned_at = xTaskGetTickCount();
    s_sc_recv.returned = true;
    httpd_req_async_handler_complete(copy);
    xSemaphoreGive(s_sc_recv.done);
    vTaskDelete(NULL);
}

static esp_err_t sc_async_recv_handler(httpd_req_t *req)
{
    /* Consume the one body byte sent, so the worker's receive waits on the socket */
    char first;
    if (httpd_req_recv(req, &first, 1) != 1) {
        return ESP_FAIL;
    }
    httpd_req_t *copy = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &copy);
    if (err != ESP_OK) {
        return err;
    }
    s_sc_recv.fd = httpd_req_to_sockfd(req);
    if (xTaskCreate(sc_recv_worker, "sc_recv_worker", 4096, copy, tskIDLE_PRIORITY + 5, NULL) != pdPASS) {
        httpd_req_async_handler_complete(copy);
        return ESP_FAIL;
    }
    return ESP_OK;
}

TEST_CASE("Close during an async request wakes a worker blocked in a receive", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    s_sc_recv.done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    TEST_ASSERT_NOT_NULL(s_sc_recv.done);
    s_sc_recv.returned = false;
    httpd_uri_t uri = { .uri = "/upload", .method = HTTP_POST, .handler = sc_async_recv_handler };
    httpd_handle_t hd = sc_start_server(SC_ASYNC_RECV_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 36, &uri);
    int recv_wait_s = ((struct httpd_data *)hd)->config.recv_wait_timeout;

    static const char post_upload[] = "POST /upload HTTP/1.1\r\nHost: localhost\r\n"
                                      "Content-Length: 100\r\n\r\nx";
    int a = sc_connect_and_send(SC_ASYNC_RECV_SERVER_PORT, post_upload, strlen(post_upload));
    sc_wait_async_ready(a);

    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    bool blocked = !s_sc_recv.returned;
    TickType_t trigger_at = xTaskGetTickCount();
    esp_err_t trigger_err = httpd_sess_trigger_close(hd, s_sc_recv.fd);

    if (xSemaphoreTake(s_sc_recv.done, pdMS_TO_TICKS((SC_RECV_WAIT_S + 3) * 1000)) != pdTRUE) {
        /* The copy is still alive: stopping the server would free memory that it uses */
        close(a);
        TEST_FAIL_MESSAGE("worker did not complete the request, server left running");
    }
    int32_t waited_ms = (int32_t)(s_sc_recv.returned_at - trigger_at) * 1000 / configTICK_RATE_HZ;
    close(a);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);
    vSemaphoreDelete(s_sc_recv.done);
    TEST_ASSERT_EQUAL_MESSAGE(SC_RECV_WAIT_S, recv_wait_s, "server receive timeout is not SC_RECV_WAIT_S");
    TEST_ASSERT_TRUE_MESSAGE(blocked, "worker returned from the receive before the close");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, trigger_err, "close could not be queued");
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(0, s_sc_recv.ret, "receive got data that the client never sent");
    TEST_ASSERT_GREATER_OR_EQUAL_INT32_MESSAGE(0, waited_ms, "receive returned before the close");
    TEST_ASSERT_LESS_OR_EQUAL_INT32_MESSAGE(1000, waited_ms, "close did not wake the receive at once");
}

#define SC_ASYNC_FAIL_SERVER_PORT       8119
#define SC_ASYNC_FAIL_CLOSE_SERVER_PORT 8124

/* Does not block. lwIP consumes a peeked FIN, and unread data can hide one. */
static bool sc_is_open(int fd)
{
    char c;
    int n = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    return n > 0 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
}

static esp_err_t sc_async_fail_handler(httpd_req_t *req)
{
    sc_async_handler(req);
    return ESP_FAIL;
}

/* Wait until the server runs a gate queued now, then release it. By then it has run
 * all earlier work and finished the turn of a handler that signalled before. */
static bool sc_barrier(httpd_handle_t hd)
{
    if (httpd_queue_work(hd, sc_gate_work, NULL) != ESP_OK ||
            xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return false;
    }
    xSemaphoreGive(s_sc_gate);
    return true;
}

static bool sc_sync_settle(httpd_handle_t hd)
{
    bool synced = sc_barrier(hd);
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    return synced;
}

TEST_CASE("Handler that fails after going async keeps the session until complete", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    httpd_uri_t uri = { .uri = "/async_fail", .method = HTTP_GET, .handler = sc_async_fail_handler };
    httpd_handle_t hd = sc_start_server(SC_ASYNC_FAIL_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 39, &uri);

    static const char get_async_fail[] = "GET /async_fail HTTP/1.1\r\nHost: localhost\r\n\r\n";
    int a = sc_connect_and_send(SC_ASYNC_FAIL_SERVER_PORT, get_async_fail, strlen(get_async_fail));
    sc_wait_async_ready(a);

    /* A close would have reached the client by now */
    bool synced = sc_sync_settle(hd);
    bool open_after_fail = sc_is_open(a);
    esp_err_t send_err = httpd_resp_sendstr(s_sc_async_req, "async");
    /* Any response is the copy's. The session stays open, so this waits 2 s. */
    char resp[256];
    sc_recv_all(a, resp, sizeof(resp));
    bool open_after_send = sc_is_open(a);
    esp_err_t complete_err = httpd_req_async_handler_complete(s_sc_async_req);

    bool closed = sc_wait_closed(a);
    close(a);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);
    TEST_ASSERT_TRUE_MESSAGE(synced, "server did not reach the barrier after the failed request");
    TEST_ASSERT_TRUE_MESSAGE(open_after_fail, "session closed while the async copy still used it");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, send_err, "async response could not be sent");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(resp, "HTTP/1.1 200"), "client did not get the async response");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(resp, "\r\n\r\nasync"), "client did not get the async response body");
    TEST_ASSERT_TRUE_MESSAGE(open_after_send, "session closed before the request completed");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, complete_err, "async request could not be completed");
    TEST_ASSERT_TRUE_MESSAGE(closed, "session was not closed after the request completed");
}

TEST_CASE("A close asked after a handler failed in async mode disconnects the client", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    httpd_uri_t uri = { .uri = "/async_fail", .method = HTTP_GET, .handler = sc_async_fail_handler };
    httpd_handle_t hd = sc_start_server(SC_ASYNC_FAIL_CLOSE_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 44, &uri);

    static const char get_async_fail[] = "GET /async_fail HTTP/1.1\r\nHost: localhost\r\n\r\n";
    int a = sc_connect_and_send(SC_ASYNC_FAIL_CLOSE_SERVER_PORT, get_async_fail, strlen(get_async_fail));
    sc_wait_async_ready(a);
    int srv_fd = httpd_req_to_sockfd(s_sc_async_req);
    bool synced = sc_sync_settle(hd);
    bool open_after_fail = sc_is_open(a);

    esp_err_t trigger_err = httpd_sess_trigger_close(hd, srv_fd);
    bool close_synced = sc_sync_settle(hd);
    bool closed_before = sc_wait_closed(a);
    esp_err_t send_err = httpd_resp_sendstr(s_sc_async_req, "async");
    bool listed_before = sc_is_listed(hd, srv_fd);
    esp_err_t complete_err;
    bool complete_synced = sc_complete_parked(hd, s_sc_async_req, &complete_err);
    bool listed_after = sc_is_listed(hd, srv_fd);
    xSemaphoreGive(s_sc_gate);

    close(a);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);
    TEST_ASSERT_TRUE_MESSAGE(synced && close_synced, "server did not reach a barrier before the request completed");
    TEST_ASSERT_TRUE_MESSAGE(open_after_fail, "session closed while the async copy still used it");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, trigger_err, "close could not be queued");
    TEST_ASSERT_TRUE_MESSAGE(closed_before, "client was not disconnected before the request completed");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK, send_err, "async copy could still send after the close");
    TEST_ASSERT_TRUE_MESSAGE(listed_before, "session was deleted while the async copy still used it");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, complete_err, "async request could not be completed");
    TEST_ASSERT_TRUE_MESSAGE(complete_synced, "server did not reach the barrier after the request completed");
    TEST_ASSERT_FALSE_MESSAGE(listed_after, "session was not deleted when the request completed");
}

#define SC_FD_SERVER_PORT 8121

static bool sc_queue_close_and_sync(httpd_handle_t hd, struct sock_db *session, int sockfd)
{
    return httpd_sess_trigger_close_(hd, session, sockfd) == ESP_OK && sc_barrier(hd);
}

TEST_CASE("Queued close is skipped when the session no longer has the fd it was asked for", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = sc_start_server(SC_FD_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 41, NULL);

    /* No request, so that no unread data hides a FIN from sc_is_open() */
    int a = mock_server_connect(SC_FD_SERVER_PORT);
    TEST_ASSERT_GREATER_OR_EQUAL(0, a);
    int a_srv = -1;
    for (int i = 0; i < 100 && a_srv < 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        a_srv = sc_other_client_fd(hd, -1);
    }
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, a_srv, "server did not accept the connection");
    struct sock_db *session = httpd_sess_get((struct httpd_data *)hd, a_srv);
    TEST_ASSERT_NOT_NULL(session);

    /* As if the slot was reused by a connection on another fd */
    bool synced_wrong_fd = sc_queue_close_and_sync(hd, session, a_srv + 1);
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    bool open_after_wrong_fd = sc_is_open(a);
    bool synced_right_fd = sc_queue_close_and_sync(hd, session, a_srv);
    bool closed = sc_wait_closed(a);
    close(a);
    sc_stop_server(hd);
    TEST_ASSERT_TRUE_MESSAGE(synced_wrong_fd && synced_right_fd, "server did not run the queued closes");
    TEST_ASSERT_TRUE_MESSAGE(open_after_wrong_fd, "close asked for another fd closed the session");
    TEST_ASSERT_TRUE_MESSAGE(closed, "close with the session's fd did not close it");
}

#define SC_ID_SERVER_PORT       8122
#define SC_ID_ASYNC_SERVER_PORT 8123

static struct {
    uint32_t by_req;
    uint32_t by_fd;
    int fd;
} s_sc_id;

static esp_err_t sc_id_handler(httpd_req_t *req)
{
    s_sc_id.fd = httpd_req_to_sockfd(req);
    s_sc_id.by_req = httpd_req_get_sess_id(req);
    s_sc_id.by_fd = httpd_sess_get_id(req->handle, s_sc_id.fd);
    return httpd_resp_sendstr(req, "id");
}

TEST_CASE("Session id identifies a connection, and a reused fd gets a new id", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_uri_t uri = { .uri = "/id", .method = HTTP_GET, .handler = sc_id_handler };
    httpd_handle_t hd = sc_start_server(SC_ID_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 42, &uri);
    static const char get_id[] = "GET /id HTTP/1.1\r\nHost: localhost\r\n\r\n";

    int a = sc_connect_and_send(SC_ID_SERVER_PORT, get_id, strlen(get_id));
    sc_expect_status(a, 200, "GET /id was not answered for A");
    uint32_t a_by_req = s_sc_id.by_req;
    uint32_t a_by_fd = s_sc_id.by_fd;
    int a_srv = s_sc_id.fd;

    /* A's freed slot has fd -1 and keeps A's id: a lookup of fd -1 must not find it */
    close(a);
    uint32_t after_close = a_by_req;
    for (int i = 0; i < 100 && after_close != 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        after_close = httpd_sess_get_id(hd, a_srv);
    }
    uint32_t negative_fd = httpd_sess_get_id(hd, -1);

    /* B normally gets A's fd: lwIP gives out the lowest free one */
    int b = sc_connect_and_send(SC_ID_SERVER_PORT, get_id, strlen(get_id));
    sc_expect_status(b, 200, "GET /id was not answered for B");
    uint32_t b_by_req = s_sc_id.by_req;
    int b_srv = s_sc_id.fd;
    uint32_t null_handle = httpd_sess_get_id(NULL, b_srv);
    close(b);
    sc_stop_server(hd);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, a_by_req, "session id of A is 0");
    TEST_ASSERT_EQUAL_MESSAGE(a_by_req, a_by_fd, "request and fd gave different ids for A");
    TEST_ASSERT_EQUAL_MESSAGE(0, after_close, "closed session still has an id");
    TEST_ASSERT_EQUAL_MESSAGE(0, negative_fd, "fd -1 gave the id of a closed session");
    TEST_ASSERT_EQUAL_MESSAGE(0, null_handle, "NULL handle gave an id");
    TEST_ASSERT_EQUAL_MESSAGE(0, httpd_req_get_sess_id(NULL), "NULL request gave an id");
    if (b_srv != a_srv) {
        TEST_IGNORE_MESSAGE("B did not get A's fd; precondition not met");
    }
    TEST_ASSERT_NOT_EQUAL_MESSAGE(a_by_req, b_by_req, "reused fd kept the id of the closed session");
}

static uint32_t s_sc_async_handler_id;

static esp_err_t sc_id_async_handler(httpd_req_t *req)
{
    s_sc_async_handler_id = httpd_req_get_sess_id(req);
    return sc_async_handler(req);
}

TEST_CASE("Session id is available from an async request copy", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    httpd_uri_t uri = { .uri = "/id_async", .method = HTTP_GET, .handler = sc_id_async_handler };
    httpd_handle_t hd = sc_start_server(SC_ID_ASYNC_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 43, &uri);

    static const char get_id_async[] = "GET /id_async HTTP/1.1\r\nHost: localhost\r\n\r\n";
    int a = sc_connect_and_send(SC_ID_ASYNC_SERVER_PORT, get_id_async, strlen(get_id_async));
    sc_wait_async_ready(a);
    /* Called on this task, not on the server task */
    uint32_t copy_id = httpd_req_get_sess_id(s_sc_async_req);
    esp_err_t complete_err = httpd_req_async_handler_complete(s_sc_async_req);
    close(a);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, s_sc_async_handler_id, "session id in the handler is 0");
    TEST_ASSERT_EQUAL_MESSAGE(s_sc_async_handler_id, copy_id, "async copy gave another session id");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, complete_err, "async request could not be completed");
}

#define SC_OPEN_SERVER_PORT 8115

static esp_err_t s_sc_open_close_err;

static esp_err_t sc_open_close_fn(httpd_handle_t hd, int sockfd)
{
    /* On an error, httpd_sess_new() closes the socket itself */
    s_sc_open_close_err = httpd_sess_trigger_close(hd, sockfd);
    return ESP_OK;
}

TEST_CASE("Close triggered from open_fn closes the only session", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_open_close_err = ESP_FAIL;
    httpd_handle_t hd = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = SC_OPEN_SERVER_PORT;
    config.ctrl_port = ESP_HTTPD_DEF_CTRL_PORT + 35;
    config.open_fn = sc_open_close_fn;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_start(&hd, &config));

    int fd = mock_server_connect(SC_OPEN_SERVER_PORT);
    TEST_ASSERT_GREATER_OR_EQUAL(0, fd);
    bool closed = sc_wait_closed(fd);
    close(fd);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_sc_open_close_err, "open_fn could not queue the close");
    TEST_ASSERT_TRUE_MESSAGE(closed, "close queued from open_fn was skipped");
}

#if CONFIG_HTTPD_WS_SUPPORT
#define SC_WS_SEND_SERVER_PORT 8113

static esp_err_t sc_ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        return ESP_OK;
    }
    uint8_t buf[16];
    httpd_ws_frame_t frame = { .payload = buf };
    return httpd_ws_recv_frame(req, &frame, sizeof(buf));
}

static const char s_sc_ws_upgrade[] = "GET /ws HTTP/1.1\r\n"
                                      "Host: localhost\r\n"
                                      "Upgrade: websocket\r\n"
                                      "Connection: Upgrade\r\n"
                                      "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                                      "Sec-WebSocket-Version: 13\r\n\r\n";

static int sc_open_ws(uint16_t port)
{
    int fd = sc_connect_and_send(port, s_sc_ws_upgrade, strlen(s_sc_ws_upgrade));
    sc_expect_status(fd, 101, "WebSocket handshake failed");
    return fd;
}

static esp_err_t s_sc_send_err;
static SemaphoreHandle_t s_sc_send_done;

static void sc_send_done_cb(esp_err_t err, int socket, void *arg)
{
    (void)socket;
    (void)arg;
    s_sc_send_err = err;
    xSemaphoreGive(s_sc_send_done);
}

static bool sc_recv_ws_text4(int fd, const char *text)
{
    uint8_t expected[6] = { 0x81, 0x04 };   /* FIN + text opcode, length 4 */
    memcpy(expected + 2, text, 4);
    uint8_t got[sizeof(expected)];
    return sc_recv_upto(fd, got, sizeof(got)) == sizeof(got) && memcmp(expected, got, sizeof(got)) == 0;
}

/* Positive control for the test below. Needs an unparked server and no unread data
 * on @p client_fd. Returns what failed, or NULL, without asserting. */
static const char *sc_ws_send_live_error(httpd_handle_t hd, int client_fd, int srv_fd)
{
    httpd_ws_frame_t live = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)"live", .len = 4 };
    if (httpd_ws_send_data_async(hd, srv_fd, &live, sc_send_done_cb, NULL) != ESP_OK) {
        return "send to the live session was not queued";
    }
    /* Take this callback here, so that the stale-send check sees only its own */
    if (xSemaphoreTake(s_sc_send_done, pdMS_TO_TICKS(1000)) != pdTRUE || s_sc_send_err != ESP_OK) {
        return "queued send to the live session failed";
    }
    if (!sc_recv_ws_text4(client_fd, "live")) {
        return "live session did not get the queued frame";
    }
    httpd_ws_frame_t sync = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)"sync", .len = 4 };
    if (httpd_ws_send_data(hd, srv_fd, &sync) != ESP_OK) {
        return "blocking send to the live session failed";
    }
    if (!sc_recv_ws_text4(client_fd, "sync")) {
        return "live session did not get the blocking frame";
    }
    return NULL;
}

TEST_CASE("Queued WS send does not reach a newer connection on the same fd", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_uri_t ws = { .uri = "/ws", .method = HTTP_GET, .handler = sc_ws_handler, .is_websocket = true };
    httpd_handle_t hd = sc_start_server(SC_WS_SEND_SERVER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 33, &ws);
    s_sc_send_done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_send_done);

    int idle = sc_connect_and_send(SC_WS_SEND_SERVER_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(idle, 200, "idle keep-alive connection was not answered");
    int idle_srv = sc_other_client_fd(hd, -1);
    int a = sc_open_ws(SC_WS_SEND_SERVER_PORT);
    int a_srv = sc_other_client_fd(hd, idle_srv);
    const char *live_err = sc_ws_send_live_error(hd, a, a_srv);

    /* Behind the gate: [close A, no-op, send for A], while B connects. Turn 1 closes
     * A and accepts B on A's fd, turn 2 answers B, turn 3 runs the send queued for A. */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_queue_work(hd, sc_gate_work, NULL));
    sc_wait_gate_entered();
    TEST_ASSERT_EQUAL(ESP_OK, httpd_sess_trigger_close(hd, a_srv));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_queue_work(hd, sc_noop_work, NULL));
    httpd_ws_frame_t frame = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)"stale", .len = 5 };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_ws_send_data_async(hd, a_srv, &frame, sc_send_done_cb, NULL));
    int b = sc_connect_and_send(SC_WS_SEND_SERVER_PORT, s_sc_ws_upgrade, strlen(s_sc_ws_upgrade));
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);

    /* B stays open, so this returns after 2 s without data */
    char buf[256];
    sc_recv_all(b, buf, sizeof(buf));
    bool cb_ran = xSemaphoreTake(s_sc_send_done, pdMS_TO_TICKS(1000)) == pdTRUE;
    bool fd_reused = sc_other_client_fd(hd, idle_srv) == a_srv;
    close(a);
    close(b);
    close(idle);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_send_done);
    if (live_err) {
        TEST_FAIL_MESSAGE(live_err);
    }
    if (!fd_reused) {
        TEST_IGNORE_MESSAGE("B did not get A's fd; precondition not met");
    }
    TEST_ASSERT_TRUE_MESSAGE(cb_ran, "send callback did not run");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK, s_sc_send_err, "send queued for A reported success");
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE("HTTP/1.1 101", buf, 12, "B's handshake was not answered");
    TEST_ASSERT_NULL_MESSAGE(strstr(buf, "stale"), "frame queued for A reached B");
}
#endif /* CONFIG_HTTPD_WS_SUPPORT */

/********* On the server task, which alone gives ctrl slots back, no call may wait for one *********
 * Tests that fill the ctrl queue assert before httpd_stop(), so a failing run leaves the server running. */

#define CTRL_CALL_RETURN_MS     2000

/* A fake server with no free ctrl slot, and a helper task standing in for its server task, so that a call that waits
 * blocks the helper, not the test. Static: too large for the test task's stack, and its lifetime must not depend on
 * that frame. */
typedef struct ctrl_call_fixture {
    struct httpd_data hd;
    struct sock_db session;
    httpd_req_t req;
    struct httpd_req_aux aux;
    esp_err_t (*call)(struct ctrl_call_fixture *fx);
    TaskHandle_t helper;
    SemaphoreHandle_t done;     /* Given once the call returned */
    esp_err_t ret;
    esp_err_t begin_ret;
    bool marked_async;          /* for_async_req after begin */
} ctrl_call_fixture_t;

static ctrl_call_fixture_t s_ctrl_call_fx;

static void ctrl_call_helper_task(void *arg)
{
    ctrl_call_fixture_t *fx = arg;

    /* httpd_is_server_task() only compares the caller with this handle */
    fx->hd.hd_td.handle = xTaskGetCurrentTaskHandle();
    fx->ret = fx->call(fx);
    xSemaphoreGive(fx->done);
    vTaskSuspend(NULL);
}

static void ctrl_call_fixture_start(ctrl_call_fixture_t *fx, esp_err_t (*call)(ctrl_call_fixture_t *fx))
{
    memset(fx, 0, sizeof(*fx));
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    fx->hd.config = config;
    fx->call = call;
    /* No control socket: every send fails */
    fx->hd.msg_fd = -1;
    /* One slot, already taken */
    fx->hd.ctrl_sock_semaphore = xSemaphoreCreateCounting(1, 0);
    TEST_ASSERT_NOT_NULL(fx->hd.ctrl_sock_semaphore);
    fx->done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(fx->done);

    build_query_req(&fx->req, &fx->aux, "/async");
    fx->req.handle = &fx->hd;
    fx->aux.sd = &fx->session;
    /* httpd_req_async_handler_begin() copies max_resp_headers entries */
    fx->aux.resp_hdrs = calloc(config.max_resp_headers, sizeof(*fx->aux.resp_hdrs));
    TEST_ASSERT_NOT_NULL(fx->aux.resp_hdrs);

    fx->ret = ESP_ERR_INVALID_STATE;
    fx->begin_ret = ESP_ERR_INVALID_STATE;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(ctrl_call_helper_task, "fake_httpd", config.stack_size,
                                          fx, config.task_priority, &fx->helper));
}

static bool ctrl_call_returned(ctrl_call_fixture_t *fx, uint32_t wait_ms)
{
    return xSemaphoreTake(fx->done, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

/* Frees the fixture; false if the helper never suspended. Only for calls that block on nothing but
 * ctrl_sock_semaphore: one given slot must make them return. */
static bool ctrl_call_fixture_stop(ctrl_call_fixture_t *fx, bool returned)
{
    if (!returned) {
        xSemaphoreGive(fx->hd.ctrl_sock_semaphore);
        returned = ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    }
    /* "done" comes just before the helper suspends: do not delete it while it still runs */
    bool suspended = false;
    for (int i = 0; returned && !suspended && i < 100; i++) {
        suspended = (eTaskGetState(fx->helper) == eSuspended);
        if (!suspended) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    vTaskDelete(fx->helper);
    free(fx->aux.resp_hdrs);
    vSemaphoreDelete(fx->done);
    vSemaphoreDelete(fx->hd.ctrl_sock_semaphore);
    return suspended;
}

static esp_err_t async_begin_complete_call(ctrl_call_fixture_t *fx)
{
    httpd_req_t *async_req = NULL;

    fx->begin_ret = httpd_req_async_handler_begin(&fx->req, &async_req);
    if (fx->begin_ret != ESP_OK) {
        return fx->begin_ret;
    }
    fx->marked_async = fx->session.for_async_req;
    return httpd_req_async_handler_complete(async_req);
}

TEST_CASE("httpd_req_async_handler_complete never waits for a ctrl slot on the server task", "[HTTP SERVER]")
{
    ctrl_call_fixture_t *fx = &s_ctrl_call_fx;

    ctrl_call_fixture_start(fx, async_begin_complete_call);
    /* Before the teardown, which releases a waiting helper */
    bool returned = ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    UBaseType_t free_slots = uxSemaphoreGetCount(fx->hd.ctrl_sock_semaphore);
    bool stopped = ctrl_call_fixture_stop(fx, returned);

    TEST_ASSERT_TRUE_MESSAGE(returned, "async complete waited for a ctrl slot on the server task");
    TEST_ASSERT_TRUE_MESSAGE(stopped, "helper task did not stop");
    TEST_ASSERT_EQUAL(ESP_OK, fx->begin_ret);
    TEST_ASSERT_TRUE(fx->marked_async);
    /* ESP_OK and no slot given back: nothing was sent */
    TEST_ASSERT_EQUAL(ESP_OK, fx->ret);
    TEST_ASSERT_EQUAL(0, free_slots);
    TEST_ASSERT_FALSE(fx->session.for_async_req);
}

static volatile int s_async_full_queued;
static volatile int s_async_full_free_slots;
static volatile int s_async_full_pending_len;
static volatile esp_err_t s_async_full_complete_ret;

static void ctrl_noop_work(void *arg)
{
    (void)arg;
}

/* Runs on the server task: queues no-op work until no slot is free */
static int ctrl_queue_fill(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;
    int queued = 0;

    /* The loop ends: the server task gives no slot back while in the handler */
    while (uxSemaphoreGetCount(hd->ctrl_sock_semaphore) > 0) {
        if (httpd_queue_work(req->handle, ctrl_noop_work, NULL) != ESP_OK) {
            break;
        }
        queued++;
    }
    return queued;
}

/* Input httpd has read and keeps for the session's next request */
static int session_pending_len(httpd_req_t *req)
{
    return (int)((struct httpd_req_aux *)req->aux)->sd->pending_len;
}

static esp_err_t async_full_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;

    s_async_full_queued = ctrl_queue_fill(req);
    s_async_full_free_slots = (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    s_async_full_pending_len = session_pending_len(req);

    httpd_req_t *async_req = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &async_req);
    if (err == ESP_OK) {
        err = httpd_req_async_handler_complete(async_req);
    }
    s_async_full_complete_ret = err;

    /* Reply last: an earlier reply would arrive even if complete() then hangs */
    return httpd_resp_sendstr(req, "OK");
}

#define GET_REQUEST(uri)    "GET " uri " HTTP/1.1\r\nHost: localhost\r\n\r\n"

/* `uri` then /alive in one buffer, within one parser read, so that /alive is left in httpd's buffer */
#define DEFINE_PIPELINED_WITH_ALIVE(name, uri) \
    static const char name[] = GET_REQUEST(uri) GET_REQUEST("/alive"); \
    _Static_assert(sizeof(name) - 1 <= PARSER_BLOCK_SIZE, \
                   "the pipelined requests must fit in one parser block")

DEFINE_PIPELINED_WITH_ALIVE(s_async_full_requests, "/async_full");
DEFINE_PIPELINED_WITH_ALIVE(s_async_free_requests, "/async_free");
DEFINE_PIPELINED_WITH_ALIVE(s_plain_requests, "/plain");

/* /alive must wait in httpd's buffer, not the socket: select() would see it there and hide the bug */
#define PIPELINED_PENDING_LEN   ((int)sizeof(GET_REQUEST("/alive")) - 1)

#define CLIENT_RECV_WAIT_MS     2000

/* Returns the 200 responses that arrived within CLIENT_RECV_WAIT_MS, or -1 */
static int count_200_responses(uint16_t port, const char *requests)
{
    static const char status_200[] = "HTTP/1.1 200";
    mock_server_request_t req = { .data = requests, .recv_timeout_ms = CLIENT_RECV_WAIT_MS };
    mock_server_response_t *resp = mock_server_send_request(port, &req);
    if (resp == NULL) {
        return -1;
    }
    int count = 0;
    for (const char *p = strstr(resp->data, status_200); p != NULL; p = strstr(p + 1, status_200)) {
        count++;
    }
    mock_server_response_free(resp);
    return count;
}

/* /alive shows whether the server still serves */
static httpd_handle_t start_server_with_handler(uint16_t port, uint16_t ctrl_port, const char *uri,
                                                esp_err_t (*handler)(httpd_req_t *req))
{
    httpd_handle_t hd = start_plain_test_server(port, ctrl_port);
    httpd_uri_t under_test = {
        .uri = uri, .method = HTTP_GET, .handler = handler,
    };
    httpd_uri_t alive = {
        .uri = "/alive", .method = HTTP_GET, .handler = te_ok_handler,
    };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &under_test));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &alive));
    return hd;
}

TEST_CASE("Async complete in a URI handler with a full ctrl queue keeps the server running", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_async_full_queued = 0;
    s_async_full_free_slots = -1;
    s_async_full_pending_len = -1;
    s_async_full_complete_ret = ESP_FAIL;

    httpd_handle_t hd = start_server_with_handler(8104, ESP_HTTPD_DEF_CTRL_PORT + 23,
                                                  "/async_full", async_full_handler);

    int responses = count_200_responses(8104, s_async_full_requests);
    TEST_ASSERT_EQUAL_MESSAGE(2, responses, "the server did not reply to both requests of the session");
    TEST_ASSERT_EQUAL_MESSAGE(1, count_200_responses(8104, GET_REQUEST("/alive")),
                              "the server did not serve a new connection");
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    TEST_ASSERT_GREATER_THAN(0, s_async_full_queued);
    TEST_ASSERT_EQUAL(0, s_async_full_free_slots);
    TEST_ASSERT_EQUAL(ESP_OK, s_async_full_complete_ret);
    TEST_ASSERT_EQUAL_MESSAGE(PIPELINED_PENDING_LEN, s_async_full_pending_len,
                              "the second request was not buffered in httpd");
}

static volatile int s_async_free_avail_slots;
static volatile int s_async_free_pending_len;
static volatile esp_err_t s_async_free_complete_ret;

static esp_err_t async_free_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;
    httpd_req_t *async_req = NULL;

    s_async_free_avail_slots = (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    s_async_free_pending_len = session_pending_len(req);
    esp_err_t err = httpd_req_async_handler_begin(req, &async_req);
    if (err == ESP_OK) {
        err = httpd_req_async_handler_complete(async_req);
    }
    s_async_free_complete_ret = err;
    return httpd_resp_sendstr(req, "OK");
}

TEST_CASE("Async complete in a URI handler with a free ctrl slot gets buffered input served", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_async_free_avail_slots = -1;
    s_async_free_pending_len = -1;
    s_async_free_complete_ret = ESP_FAIL;

    httpd_handle_t hd = start_server_with_handler(8105, ESP_HTTPD_DEF_CTRL_PORT + 24,
                                                  "/async_free", async_free_handler);

    int responses = count_200_responses(8105, s_async_free_requests);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    TEST_ASSERT_EQUAL_MESSAGE(2, responses, "the buffered request was not served in time");
    TEST_ASSERT_GREATER_THAN(0, s_async_free_avail_slots);
    TEST_ASSERT_EQUAL(ESP_OK, s_async_free_complete_ret);
    TEST_ASSERT_EQUAL_MESSAGE(PIPELINED_PENDING_LEN, s_async_free_pending_len,
                              "the second request was not buffered in httpd");
}

static volatile int s_plain_pending_len;

/* Only replies: nothing here wakes the server again */
static esp_err_t plain_handler(httpd_req_t *req)
{
    s_plain_pending_len = session_pending_len(req);
    return httpd_resp_sendstr(req, "OK");
}

/* Both replies must arrive before the client gives up and closes the connection, which would wake the server too */
TEST_CASE("Pipelined request is served without another event", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_plain_pending_len = -1;

    httpd_handle_t hd = start_server_with_handler(8107, ESP_HTTPD_DEF_CTRL_PORT + 26,
                                                  "/plain", plain_handler);

    int responses = count_200_responses(8107, s_plain_requests);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    TEST_ASSERT_EQUAL_MESSAGE(2, responses, "the buffered request was not served in time");
    TEST_ASSERT_EQUAL_MESSAGE(PIPELINED_PENDING_LEN, s_plain_pending_len,
                              "the second request was not buffered in httpd");
}

/* A pass logs two expected errors: the refusal and the unsendable shutdown message */
TEST_CASE("httpd_stop is refused on the server task", "[HTTP SERVER]")
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    const UBaseType_t slots = 2;
    struct httpd_data hd = {0};

    hd.config = config;
    /* No control socket: a call not refused fails at the send, before it can wait or free anything */
    hd.msg_fd = -1;
    hd.ctrl_sock_semaphore = xSemaphoreCreateCounting(slots, slots);
    TEST_ASSERT_NOT_NULL(hd.ctrl_sock_semaphore);

    hd.hd_td.handle = xTaskGetCurrentTaskHandle();
    esp_err_t on_server_task = httpd_stop(&hd);
    UBaseType_t slots_after_refusal = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);

    hd.hd_td.handle = NULL;
    esp_err_t with_other_handle = httpd_stop(&hd);
    UBaseType_t slots_after_send = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);
    vSemaphoreDelete(hd.ctrl_sock_semaphore);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, on_server_task);
    TEST_ASSERT_EQUAL(slots, slots_after_refusal);
    TEST_ASSERT_EQUAL(ESP_FAIL, with_other_handle);
    TEST_ASSERT_EQUAL(slots, slots_after_send);
}

static esp_err_t queue_work_call(ctrl_call_fixture_t *fx)
{
    return httpd_queue_work(&fx->hd, ctrl_noop_work, NULL);
}

/* Fails only with CONFIG_HTTPD_QUEUE_WORK_BLOCKING=y, if httpd_queue_work() waits for a slot on the server task */
TEST_CASE("httpd_queue_work never waits for a ctrl slot on the server task", "[HTTP SERVER]")
{
    ctrl_call_fixture_t *fx = &s_ctrl_call_fx;

    ctrl_call_fixture_start(fx, queue_work_call);
    /* Before the teardown: a helper it releases returns ESP_FAIL too */
    bool returned = ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    UBaseType_t free_slots = uxSemaphoreGetCount(fx->hd.ctrl_sock_semaphore);
    bool stopped = ctrl_call_fixture_stop(fx, returned);

    TEST_ASSERT_TRUE_MESSAGE(returned, "httpd_queue_work waited for a ctrl slot on the server task");
    TEST_ASSERT_TRUE_MESSAGE(stopped, "helper task did not stop");
    TEST_ASSERT_EQUAL(ESP_FAIL, fx->ret);
    TEST_ASSERT_EQUAL(0, free_slots);
}

static volatile int s_work_full_free_slots;
static volatile esp_err_t s_work_full_ret;

static esp_err_t work_full_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;

    ctrl_queue_fill(req);
    s_work_full_free_slots = (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    s_work_full_ret = httpd_queue_work(req->handle, ctrl_noop_work, NULL);

    return httpd_resp_sendstr(req, "OK");
}

/* Fails only with CONFIG_HTTPD_QUEUE_WORK_BLOCKING=y, if httpd_queue_work() waits for a slot on the server task */
TEST_CASE("httpd_queue_work in a URI handler with a full ctrl queue fails fast and keeps the server running", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_work_full_free_slots = -1;
    s_work_full_ret = ESP_OK;

    httpd_handle_t hd = start_server_with_handler(8106, ESP_HTTPD_DEF_CTRL_PORT + 25,
                                                  "/work_full", work_full_handler);

    TEST_ASSERT_EQUAL_MESSAGE(1, count_200_responses(8106, GET_REQUEST("/work_full")),
                              "the server did not reply to the request");
    TEST_ASSERT_EQUAL_MESSAGE(1, count_200_responses(8106, GET_REQUEST("/alive")),
                              "the server did not serve a new connection");
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    TEST_ASSERT_EQUAL(0, s_work_full_free_slots);
    TEST_ASSERT_EQUAL(ESP_FAIL, s_work_full_ret);
}

/* ---- Close requested on the server task ----
 * Clients share the server's lwIP sockets (CONFIG_LWIP_MAX_SOCKETS), which limits how many a test can open. */
#define DC_CLOSE_FULL_PORT  8140
#define DC_WS_FULL_PORT     8141
#define DC_HANDOFF_PORT     8143
#define DC_EVERY_CLOSE_PORT 8144
#define DC_LOST_PORT        8146

static volatile int s_dc_free_slots;
static volatile esp_err_t s_dc_close_ret;
static volatile int s_dc_closes_ok;

/* Status of one response on @p fd, or -1. Does not assert, so the caller can clean up first. */
static int sc_recv_status(int fd)
{
    mock_server_response_t *resp = mock_server_recv_headers(fd, 2000);
    int status = resp ? resp->status_code : -1;
    mock_server_response_free(resp);
    return status;
}

static bool dc_recv_until_closed(int fd, char *buf, size_t cap)
{
    sc_recv_all(fd, buf, cap);
    /* Once sc_recv_all() has consumed the FIN, lwIP reports ENOTCONN, which sc_wait_closed() accepts */
    return sc_wait_closed(fd);
}

/* Runs on the server task; returns how many closes returned ESP_OK */
static int dc_close_all_clients(httpd_req_t *req)
{
    int fds[4];
    size_t n = sizeof(fds) / sizeof(fds[0]);
    if (httpd_get_client_list(req->handle, &n, fds) != ESP_OK) {
        return -1;
    }
    int ok = 0;
    for (size_t i = 0; i < n; i++) {
        if (httpd_sess_trigger_close(req->handle, fds[i]) == ESP_OK) {
            ok++;
        }
    }
    return ok;
}

static esp_err_t dc_close_full_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;

    ctrl_queue_fill(req);
    s_dc_free_slots = (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    s_dc_close_ret = httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
    return httpd_resp_sendstr(req, "OK");
}

TEST_CASE("Close requested in a URI handler with a full ctrl queue is not lost", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_dc_free_slots = -1;
    s_dc_close_ret = ESP_ERR_INVALID_STATE;
    httpd_handle_t hd = start_server_with_handler(DC_CLOSE_FULL_PORT, ESP_HTTPD_DEF_CTRL_PORT + 50,
                                                  "/close_full", dc_close_full_handler);

    static const char get_close_full[] = GET_REQUEST("/close_full");
    int fd = sc_connect_and_send(DC_CLOSE_FULL_PORT, get_close_full, strlen(get_close_full));
    /* No client close: its FIN would end the session for another reason */
    int status = sc_recv_status(fd);
    char buf[64];
    bool closed = dc_recv_until_closed(fd, buf, sizeof(buf));
    int served = count_200_responses(DC_CLOSE_FULL_PORT, GET_REQUEST("/alive"));
    TEST_ASSERT_EQUAL_MESSAGE(200, status, "the handler that asked for its close did not reply");
    TEST_ASSERT_EQUAL_MESSAGE(1, served, "the server did not serve a new connection");
    close(fd);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    TEST_ASSERT_EQUAL(0, s_dc_free_slots);
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_dc_close_ret, "the close could not be requested");
    TEST_ASSERT_TRUE_MESSAGE(closed, "the close requested with a full ctrl queue was lost");
}

#define DC_PRODUCER_ITEMS   (10 * CONFIG_LWIP_UDP_RECVMBOX_SIZE)
#define DC_PRODUCER_MS      5000
#define DC_SESSIONS         3

static struct {
    httpd_handle_t hd;
    volatile int queued;
    volatile int ran;
    volatile int closes;
    volatile int queued_at_close;
    SemaphoreHandle_t done;
} s_dc_prod;

static void dc_count_close_fn(httpd_handle_t hd, int sockfd)
{
    (void)hd;
    if (++s_dc_prod.closes == DC_SESSIONS) {
        s_dc_prod.queued_at_close = s_dc_prod.queued;
    }
    close(sockfd);
}

static void dc_count_work(void *arg)
{
    (void)arg;
    s_dc_prod.ran++;
}

static void dc_producer_task(void *arg)
{
    (void)arg;
    TickType_t start = xTaskGetTickCount();
    while (s_dc_prod.queued < DC_PRODUCER_ITEMS &&
            xTaskGetTickCount() - start < pdMS_TO_TICKS(DC_PRODUCER_MS)) {
        if (httpd_queue_work(s_dc_prod.hd, dc_count_work, NULL) == ESP_OK) {
            s_dc_prod.queued++;
        } else {
            /* At least one tick: pdMS_TO_TICKS(5) is 0 at 100 Hz */
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    xSemaphoreGive(s_dc_prod.done);
    vTaskDelete(NULL);
}

static esp_err_t dc_handoff_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;

    ctrl_queue_fill(req);
    s_dc_free_slots = (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    s_dc_closes_ok = dc_close_all_clients(req);
    return httpd_resp_sendstr(req, "OK");
}

static httpd_handle_t dc_start_counting_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = DC_HANDOFF_PORT;
    config.ctrl_port = ESP_HTTPD_DEF_CTRL_PORT + 53;
    config.close_fn = dc_count_close_fn;
    config.core_id = 0;
    httpd_uri_t driver = { .uri = "/handoff", .method = HTTP_GET, .handler = dc_handoff_handler };
    return sc_start_server_with_config(&config, &driver);
}

/* Producer one priority above the server, on its core, started while the server is parked: it takes every free slot */
static void dc_start_producer_parked(httpd_handle_t hd)
{
    const httpd_config_t *config = &((struct httpd_data *)hd)->config;
    s_dc_prod.hd = hd;
    s_dc_prod.queued = 0;
    s_dc_prod.ran = 0;
    s_dc_prod.closes = 0;
    s_dc_prod.queued_at_close = -1;
    s_dc_prod.done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_dc_prod.done);
    TEST_ASSERT_EQUAL(ESP_OK, httpd_queue_work(hd, sc_gate_work, NULL));
    sc_wait_gate_entered();
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(dc_producer_task, "dc_producer", 3072, NULL,
                                                      config->task_priority + 1, NULL, config->core_id));
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
}

/* Fails with =y without the handoff in httpd_ctrl_slot_release(): the producer takes each freed slot first, so the
 * closes wait until it is done. With =n it sleeps after ESP_FAIL, and the handoff is not shown. */
TEST_CASE("Closes requested on the server task complete with a concurrent producer", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_dc_free_slots = -1;
    s_dc_closes_ok = -1;
    httpd_handle_t hd = dc_start_counting_server();

    int idle1 = sc_connect_and_send(DC_HANDOFF_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(idle1, 200, "idle keep-alive connection 1 was not answered");
    int idle2 = sc_connect_and_send(DC_HANDOFF_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(idle2, 200, "idle keep-alive connection 2 was not answered");

    dc_start_producer_parked(hd);
    static const char get_handoff[] = GET_REQUEST("/handoff");
    int drv = sc_connect_and_send(DC_HANDOFF_PORT, get_handoff, strlen(get_handoff));
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);

    int status = sc_recv_status(drv);
    char buf[64];
    bool drv_closed = dc_recv_until_closed(drv, buf, sizeof(buf));
    bool idle1_closed = dc_recv_until_closed(idle1, buf, sizeof(buf));
    bool idle2_closed = dc_recv_until_closed(idle2, buf, sizeof(buf));
    bool producer_done = xSemaphoreTake(s_dc_prod.done, pdMS_TO_TICKS(DC_PRODUCER_MS + 1000)) == pdTRUE;
    /* A waiting producer must not outlive the server */
    TEST_ASSERT_EQUAL_MESSAGE(200, status, "the driver request was not answered");
    TEST_ASSERT_TRUE_MESSAGE(producer_done, "the producer did not finish");
    close(drv);
    close(idle1);
    close(idle2);
    sc_stop_server(hd);
    vSemaphoreDelete(s_dc_prod.done);

    TEST_ASSERT_EQUAL(0, s_dc_free_slots);
    TEST_ASSERT_EQUAL_MESSAGE(3, s_dc_closes_ok, "not every close could be requested");
    TEST_ASSERT_TRUE_MESSAGE(drv_closed, "the driver's own close did not complete");
    TEST_ASSERT_TRUE_MESSAGE(idle1_closed, "the close of idle connection 1 did not complete");
    TEST_ASSERT_TRUE_MESSAGE(idle2_closed, "the close of idle connection 2 did not complete");
    ESP_LOGI(TAG, "producer had queued %d of %d items when the last close ran",
             s_dc_prod.queued_at_close, DC_PRODUCER_ITEMS);
    TEST_ASSERT_GREATER_OR_EQUAL(0, s_dc_prod.queued_at_close);
    TEST_ASSERT_LESS_THAN_MESSAGE(DC_PRODUCER_ITEMS, s_dc_prod.queued_at_close,
                                  "the closes waited for the producer to finish");
    TEST_ASSERT_EQUAL_MESSAGE(DC_PRODUCER_ITEMS, s_dc_prod.queued, "the producer could not queue all its work");
    TEST_ASSERT_EQUAL_MESSAGE(DC_PRODUCER_ITEMS, s_dc_prod.ran, "not all of the producer's work ran");
}

#define DC_PROBES   3

_Static_assert(CONFIG_LWIP_UDP_RECVMBOX_SIZE >= DC_PROBES + 3,
               "the test needs a slot for each probe and each close");

static httpd_handle_t s_dc_probe_hd;
static volatile int s_dc_probe_runs;
static volatile int s_dc_probe_used[DC_PROBES];
static volatile int s_dc_probe_queued[DC_PROBES];
static volatile int s_dc_probe_held;
static volatile int s_dc_queued_at_call;

static void ds_give_back(httpd_handle_t hd, int n);

static int dc_count_close_queued(httpd_handle_t hd)
{
    struct httpd_data *data = (struct httpd_data *)hd;
    int queued = 0;
    for (int i = 0; i < data->config.max_open_sockets; i++) {
        queued += data->hd_sd[i].close_queued ? 1 : 0;
    }
    return queued;
}

/* A running work item still holds its own slot */
static void dc_probe_work(void *arg)
{
    (void)arg;
    struct httpd_data *hd = (struct httpd_data *)s_dc_probe_hd;
    int used = CONFIG_LWIP_UDP_RECVMBOX_SIZE - (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    if (s_dc_probe_runs < DC_PROBES) {
        s_dc_probe_used[s_dc_probe_runs] = used;
        s_dc_probe_queued[s_dc_probe_runs] = dc_count_close_queued(s_dc_probe_hd);
    }
    s_dc_probe_runs++;
}

/* Holds every free slot while it asks for the closes, so that only the queue step before select() can send them */
static esp_err_t dc_every_close_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;
    s_dc_probe_hd = req->handle;
    for (int i = 0; i < DC_PROBES; i++) {
        httpd_queue_work(req->handle, dc_probe_work, NULL);
    }
    int held = 0;
    while (xSemaphoreTake(hd->ctrl_sock_semaphore, 0) == pdTRUE) {
        held++;
    }
    s_dc_closes_ok = dc_close_all_clients(req);
    s_dc_queued_at_call = dc_count_close_queued(req->handle);
    ds_give_back(req->handle, held);
    s_dc_probe_held = held;
    return httpd_resp_sendstr(req, "OK");
}

static void dc_assert_probes(void)
{
    TEST_ASSERT_EQUAL(DC_PROBES, s_dc_probe_runs);
    static const int expected_used[DC_PROBES] = { 6, 5, 4 };
    static const int expected_queued[DC_PROBES] = { 3, 3, 3 };
    int used[DC_PROBES];
    int queued[DC_PROBES];
    for (int i = 0; i < DC_PROBES; i++) {
        used[i] = s_dc_probe_used[i];
        queued[i] = s_dc_probe_queued[i];
    }
    TEST_ASSERT_EQUAL_INT_ARRAY_MESSAGE(expected_queued, queued, DC_PROBES,
                                        "not every requested close was queued before select()");
    TEST_ASSERT_EQUAL_INT_ARRAY_MESSAGE(expected_used, used, DC_PROBES,
                                        "the closes did not take one slot each behind the probes");
}

/* [probe x3][close x3]: the probes see 6, 5, 4 slots in use and 3 closes queued. Fails if
 * httpd_ctrl_queue_close_before_select() queues one close and stops. */
TEST_CASE("Every close requested on the server task is queued", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_dc_probe_runs = 0;
    s_dc_closes_ok = -1;
    s_dc_probe_held = -1;
    s_dc_queued_at_call = -1;
    for (int i = 0; i < DC_PROBES; i++) {
        s_dc_probe_used[i] = -1;
        s_dc_probe_queued[i] = -1;
    }
    httpd_uri_t driver = { .uri = "/every_close", .method = HTTP_GET, .handler = dc_every_close_handler };
    httpd_handle_t hd = sc_start_server(DC_EVERY_CLOSE_PORT, ESP_HTTPD_DEF_CTRL_PORT + 54, &driver);

    int idle1 = sc_connect_and_send(DC_EVERY_CLOSE_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(idle1, 200, "idle keep-alive connection 1 was not answered");
    int idle2 = sc_connect_and_send(DC_EVERY_CLOSE_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(idle2, 200, "idle keep-alive connection 2 was not answered");

    static const char get_every_close[] = GET_REQUEST("/every_close");
    int drv = sc_connect_and_send(DC_EVERY_CLOSE_PORT, get_every_close, strlen(get_every_close));
    int status = sc_recv_status(drv);
    char buf[64];
    bool drv_closed = dc_recv_until_closed(drv, buf, sizeof(buf));
    bool idle1_closed = dc_recv_until_closed(idle1, buf, sizeof(buf));
    bool idle2_closed = dc_recv_until_closed(idle2, buf, sizeof(buf));
    close(drv);
    close(idle1);
    close(idle2);
    sc_stop_server(hd);

    ESP_LOGI(TAG, "slots in use seen by the probes: %d, %d, %d, closes queued: %d, %d, %d (runs %d)",
             s_dc_probe_used[0], s_dc_probe_used[1], s_dc_probe_used[2],
             s_dc_probe_queued[0], s_dc_probe_queued[1], s_dc_probe_queued[2], s_dc_probe_runs);
    TEST_ASSERT_EQUAL_MESSAGE(200, status, "the driver request was not answered");
    TEST_ASSERT_EQUAL_MESSAGE(3, s_dc_closes_ok, "not every close could be requested");
    TEST_ASSERT_EQUAL_MESSAGE(CONFIG_LWIP_UDP_RECVMBOX_SIZE - DC_PROBES, s_dc_probe_held,
                              "the handler did not hold every slot left after the probes");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_dc_queued_at_call, "a close was sent while the handler held every slot");
    dc_assert_probes();
    TEST_ASSERT_TRUE_MESSAGE(drv_closed, "the driver's own close did not complete");
    TEST_ASSERT_TRUE_MESSAGE(idle1_closed, "the close of idle connection 1 did not complete");
    TEST_ASSERT_TRUE_MESSAGE(idle2_closed, "the close of idle connection 2 did not complete");
}

/* Counts log lines with a needle; the marker shows the hook works, so that a count of 0 means something */
#define DC_HOOK_MARKER  "dc log hook marker"

static vprintf_like_t s_dc_prev_vprintf = vprintf;
static char s_dc_lost_needle[48];
static volatile int s_dc_lost_warnings;
static volatile int s_dc_hook_markers;

static int dc_count_lost_vprintf(const char *fmt, va_list args)
{
    char line[160];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (strstr(line, s_dc_lost_needle)) {
        s_dc_lost_warnings++;
    } else if (strstr(line, DC_HOOK_MARKER)) {
        s_dc_hook_markers++;
    }
    return s_dc_prev_vprintf(fmt, args);
}

/* The caller restores s_dc_prev_vprintf */
static void dc_log_hook_start(const char *needle)
{
    snprintf(s_dc_lost_needle, sizeof(s_dc_lost_needle), "%s", needle);
    s_dc_lost_warnings = 0;
    s_dc_hook_markers = 0;
    s_dc_prev_vprintf = esp_log_set_vprintf(dc_count_lost_vprintf);
    ESP_LOGW(TAG, DC_HOOK_MARKER);
}

static bool dc_open_and_idle(int fd)
{
    char c;
    int n = recv(fd, &c, 1, MSG_DONTWAIT);
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}

typedef struct {
    bool deferred;
    bool closed_while_async;
    int requeued;               /* Samples that found the close queued */
    esp_err_t send_err;
    bool listed_before;
    esp_err_t complete_err;
    bool complete_synced;       /* Barrier reached after complete */
    bool listed_after;
} dc_async_window_t;

#define DC_REQUEUE_SAMPLES  10
#define DC_DEFERRED_WAIT_MS 1000

/* httpd_sess_close_by_id() shuts the socket down before it defers, so the client can see the close first */
static bool dc_wait_deferred(const struct sock_db *session)
{
    for (int waited = 0; session && !session->close_deferred && waited < DC_DEFERRED_WAIT_MS; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return session && session->close_deferred;
}

/* On a timeout a late handler may still use the semaphore: the caller fails without stopping the server */
static bool dc_wait_async_started(int client)
{
    if (xSemaphoreTake(s_sc_async_ready, pdMS_TO_TICKS(1000)) == pdTRUE) {
        return true;
    }
    close(client);
    return false;
}

/* Samples once client a sees the close, so that one still on its way is not counted as resent; one tick apart, as a
 * server that resends it shows it queued at almost every sample */
static void dc_after_async_close(httpd_handle_t hd, int a, int srv_fd, dc_async_window_t *w)
{
    w->closed_while_async = sc_wait_closed(a);
    struct sock_db *session = httpd_sess_get((struct httpd_data *)hd, srv_fd);
    w->deferred = session && session->close_deferred;
    w->requeued = 0;
    for (int i = 0; i < DC_REQUEUE_SAMPLES; i++) {
        vTaskDelay(1);
        w->requeued += (session && session->close_queued) ? 1 : 0;
    }
    w->send_err = httpd_resp_sendstr(s_sc_async_req, "async");
    w->listed_before = sc_is_listed(hd, srv_fd);
    w->complete_synced = sc_complete_parked(hd, s_sc_async_req, &w->complete_err);
    w->listed_after = sc_is_listed(hd, srv_fd);
    xSemaphoreGive(s_sc_gate);
}

static httpd_handle_t s_dc_lost_hd;
static int s_dc_lost_fd;
static volatile bool s_dc_lost_set;

/* Server task only: marks the close requested, queued and sent, without sending it; takes no slot */
static void dc_mark_close_sent(struct httpd_data *hd, struct sock_db *session)
{
    session->close_requested = true;
    session->close_queued = true;
    session->close_sent_at = hd->ctrl_consumed;
}

static void dc_lose_close_work(void *arg)
{
    (void)arg;
    struct httpd_data *hd = (struct httpd_data *)s_dc_lost_hd;
    struct sock_db *session = httpd_sess_get(hd, s_dc_lost_fd);
    if (session) {
        dc_mark_close_sent(hd, session);
        s_dc_lost_set = true;
    }
}

/* Fails without httpd_ctrl_repair_lost_closes(): with every slot free, nothing else resends the close */
TEST_CASE("Lost close of the server task is sent again", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_dc_lost_set = false;
    httpd_uri_t alive = { .uri = "/alive", .method = HTTP_GET, .handler = te_ok_handler };
    httpd_handle_t hd = sc_start_server(DC_LOST_PORT, ESP_HTTPD_DEF_CTRL_PORT + 56, &alive);

    int idle = sc_connect_and_send(DC_LOST_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(idle, 200, "idle keep-alive connection was not answered");
    s_dc_lost_hd = hd;
    s_dc_lost_fd = sc_other_client_fd(hd, -1);

    TEST_ASSERT_EQUAL(ESP_OK, httpd_queue_work(hd, dc_lose_close_work, NULL));
    char buf[64];
    bool closed = dc_recv_until_closed(idle, buf, sizeof(buf));
    int served = count_200_responses(DC_LOST_PORT, GET_REQUEST("/alive"));
    close(idle);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(s_dc_lost_set, "the work item did not find the session");
    TEST_ASSERT_TRUE_MESSAGE(closed, "the lost close was not sent again");
    TEST_ASSERT_EQUAL_MESSAGE(1, served, "the server did not serve a new connection");
}

#if CONFIG_HTTPD_WS_SUPPORT
/* Masked CLOSE frame with status 1000 (mask 11 22 33 44) */
static const uint8_t s_dc_ws_close_frame[] = { 0x88, 0x82, 0x11, 0x22, 0x33, 0x44, 0x12, 0xCA };

static bool dc_ws_recv_close(httpd_req_t *req, esp_err_t *err)
{
    uint8_t buf[16];
    httpd_ws_frame_t frame = { .payload = buf };
    *err = httpd_ws_recv_frame(req, &frame, sizeof(buf));
    return *err == ESP_OK && frame.type == HTTPD_WS_TYPE_CLOSE;
}

/* Fills the ctrl queue on the CLOSE frame; request cleanup then asks for the close */
static esp_err_t dc_ws_close_full_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        return ESP_OK;
    }
    esp_err_t err;
    if (dc_ws_recv_close(req, &err)) {
        struct httpd_data *hd = (struct httpd_data *)req->handle;
        ctrl_queue_fill(req);
        s_dc_free_slots = (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    }
    return err;
}

/* Fails in both configurations if the close needs a free slot at once: lost with =n, server task stuck with =y */
TEST_CASE("WS CLOSE with a full ctrl queue is not lost", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    s_dc_free_slots = -1;
    httpd_uri_t ws = { .uri = "/ws", .method = HTTP_GET, .handler = dc_ws_close_full_handler,
                       .is_websocket = true, .handle_ws_control_frames = true };
    httpd_handle_t hd = sc_start_server(DC_WS_FULL_PORT, ESP_HTTPD_DEF_CTRL_PORT + 51, &ws);

    int a = sc_open_ws(DC_WS_FULL_PORT);
    /* No FIN: it would make the session readable, and a broken server would then retry the close */
    TEST_ASSERT_EQUAL(ESP_OK, mock_server_send_raw(a, s_dc_ws_close_frame, sizeof(s_dc_ws_close_frame)));
    char buf[64];
    bool closed = dc_recv_until_closed(a, buf, sizeof(buf));
    int served = count_200_responses(DC_WS_FULL_PORT, s_sc_get_root);
    TEST_ASSERT_EQUAL_MESSAGE(1, served, "the server did not serve a new connection");
    close(a);
    sc_stop_server(hd);

    TEST_ASSERT_EQUAL(0, s_dc_free_slots);
    TEST_ASSERT_TRUE_MESSAGE(closed, "the close after a WS CLOSE with a full ctrl queue was lost");
}

#endif /* CONFIG_HTTPD_WS_SUPPORT */

/* ---- LRU purge through the deferred close ----
 * The new connection waits until the victim's close has run, and every pass until then retries the accept. */
#define LP_ORDER_PORT           8148
#define LP_MAX_SESSIONS         2

typedef struct {
    int n;
    int fd[LP_MAX_SESSIONS];        /* Least recently used first */
    int srv_fd[LP_MAX_SESSIONS];
} lp_table_t;

typedef enum {
    LP_TASK_DEFAULT,
    LP_TASK_BELOW_TEST_TASK,
} lp_task_t;

/* While the purge waits the server never sleeps: LP_TASK_BELOW_TEST_TASK keeps it from starving the test */
static httpd_handle_t lp_start_server(uint16_t port, uint16_t ctrl_port, int max_sessions, lp_task_t task)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = port;
    config.ctrl_port = ctrl_port;
    config.lru_purge_enable = true;
    config.max_open_sockets = max_sessions;
    if (task == LP_TASK_BELOW_TEST_TASK) {
        UBaseType_t prio = uxTaskPriorityGet(NULL);
        TEST_ASSERT_GREATER_THAN_MESSAGE(0, prio, "no priority below the test task");
        config.task_priority = prio - 1;
    }
    httpd_uri_t alive = { .uri = "/alive", .method = HTTP_GET, .handler = te_ok_handler };
    return sc_start_server_with_config(&config, &alive);
}

static int lp_new_srv_fd(httpd_handle_t hd, const int *known, int n)
{
    int fds[LP_MAX_SESSIONS + 1];
    size_t count = sizeof(fds) / sizeof(fds[0]);
    if (httpd_get_client_list(hd, &count, fds) != ESP_OK) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        bool seen = false;
        for (int k = 0; k < n; k++) {
            seen = seen || fds[i] == known[k];
        }
        if (!seen) {
            return fds[i];
        }
    }
    return -1;
}

/* Sends GET /; returns the socket or -1. Does not assert, so the caller can clean up first. */
static int lp_connect(uint16_t port)
{
    int fd = mock_server_connect(port);
    if (fd >= 0 && mock_server_send_raw(fd, s_sc_get_root, strlen(s_sc_get_root)) != ESP_OK) {
        close(fd);
        fd = -1;
    }
    return fd;
}

/* First client least recently used. On failure t->n counts the sockets to close. Does not assert. */
static bool lp_fill_table(httpd_handle_t hd, uint16_t port, int n, lp_table_t *t)
{
    t->n = 0;
    for (int i = 0; i < LP_MAX_SESSIONS; i++) {
        t->fd[i] = -1;
        t->srv_fd[i] = -1;
    }
    for (int i = 0; i < n; i++) {
        t->fd[i] = lp_connect(port);
        if (t->fd[i] < 0) {
            return false;
        }
        t->n++;
        if (sc_recv_status(t->fd[i]) != 200) {
            return false;
        }
        t->srv_fd[i] = lp_new_srv_fd(hd, t->srv_fd, i);
        if (t->srv_fd[i] < 0) {
            return false;
        }
    }
    return true;
}

static void lp_close_table(lp_table_t *t)
{
    for (int i = 0; i < t->n; i++) {
        close(t->fd[i]);
    }
}

/* False if the server has closed fd */
static bool lp_drain(int fd)
{
    char buf[64];
    int n;
    while ((n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT)) > 0) {
    }
    return n != 0;
}

static bool lp_still_served(int fd)
{
    if (!lp_drain(fd)) {
        return false;
    }
    if (mock_server_send_raw(fd, s_sc_get_root, strlen(s_sc_get_root)) != ESP_OK) {
        return false;
    }
    return sc_recv_status(fd) == 200;
}

/* False if the server did not reach the gate. Does not assert. */
static bool lp_park_server(httpd_handle_t hd)
{
    return httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK &&
           xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE;
}

/* Fails with =y if httpd_sess_close_lru() deletes the victim at once, ahead of its queued work; =n never did */
TEST_CASE("LRU purge runs the work queued for the victim before it closes it", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = lp_start_server(LP_ORDER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 58, 2, LP_TASK_DEFAULT);
    lp_table_t t;
    bool ready = lp_fill_table(hd, LP_ORDER_PORT, 2, &t);

    /* [gate][no-op][MARK to V], then a client that needs a purge: the gate's pass misses it (select() returned
     * first), and the no-op's pass purges while MARK is still queued */
    ready = ready && lp_park_server(hd);
    s_sc_mark.hd = hd;
    s_sc_mark.fd = t.srv_fd[0];
    ready = ready && httpd_queue_work(hd, sc_noop_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, sc_mark_work, NULL) == ESP_OK;
    int n = lp_connect(LP_ORDER_PORT);
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);

    char buf[128];
    bool v_closed = dc_recv_until_closed(t.fd[0], buf, sizeof(buf));
    int n_status = sc_recv_status(n);
    close(n);
    lp_close_table(&t);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(ready, "the clients, the gate or the queued work could not be set up");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, "MARK"), "work queued for the purged session did not run before its close");
    TEST_ASSERT_TRUE_MESSAGE(v_closed, "the least recently used session was not closed");
    TEST_ASSERT_EQUAL_MESSAGE(200, n_status, "the new connection was not served");
}

/* ---- Closes with a full or failing control queue ----
 * uq_break_send_work() sets hd->msg_fd, which every task sends through, to -1: tests queue their work before it
 * runs, and restore the descriptor before httpd_stop(). */
#define UQ_LRU_PORT         8153
#define UQ_ORDER_PORT       8155
#define UQ_ASYNC_PORT       8156
#define UQ_WAIT_MS          1000
#define UQ_BROKEN_MS        300

static struct {
    httpd_handle_t hd;
    int fd;                         /* Session to close, or -1 */
    int saved_msg_fd;
    uint32_t sess_id;
    volatile bool queued;           /* Set by uq_record_work() */
    volatile bool broke;
    volatile esp_err_t close_ret;
} s_uq;

static void uq_prepare(httpd_handle_t hd, int fd)
{
    s_uq.hd = hd;
    s_uq.fd = fd;
    s_uq.saved_msg_fd = -1;
    s_uq.sess_id = 0;
    s_uq.queued = false;
    s_uq.broke = false;
    s_uq.close_ret = ESP_ERR_INVALID_STATE;
}

static void uq_break_send_work(void *arg)
{
    (void)arg;
    struct httpd_data *hd = (struct httpd_data *)s_uq.hd;
    s_uq.saved_msg_fd = hd->msg_fd;
    hd->msg_fd = -1;
    if (s_uq.fd >= 0) {
        struct sock_db *session = httpd_sess_get(hd, s_uq.fd);
        s_uq.sess_id = session ? session->sess_id : 0;
        s_uq.close_ret = httpd_sess_trigger_close(s_uq.hd, s_uq.fd);
    }
    s_uq.broke = true;
}

static void uq_restore_send_work(void *arg)
{
    (void)arg;
    ((struct httpd_data *)s_uq.hd)->msg_fd = s_uq.saved_msg_fd;
}

static bool uq_close_queued(void)
{
    struct sock_db *session = httpd_sess_get_by_id((struct httpd_data *)s_uq.hd, s_uq.fd, s_uq.sess_id);
    return session && session->close_queued;
}

static void uq_record_work(void *arg)
{
    (void)arg;
    s_uq.queued = uq_close_queued();
}

static bool uq_wait_broke(void)
{
    for (int waited = 0; !s_uq.broke && waited < UQ_WAIT_MS; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return s_uq.broke;
}

static bool uq_restore_send(void)
{
    bool broke = uq_wait_broke();
    if (broke) {
        ((struct httpd_data *)s_uq.hd)->msg_fd = s_uq.saved_msg_fd;
    }
    return broke;
}

/* While every send fails, the victim's close stays requested and the new client waits; once the send works it is
 * served. Fails if the queue step closed a failed close directly. */
TEST_CASE("LRU purge accepts a new connection once the close message can be sent", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = lp_start_server(UQ_LRU_PORT, ESP_HTTPD_DEF_CTRL_PORT + 63, 2, LP_TASK_BELOW_TEST_TASK);
    lp_table_t t;
    bool filled = lp_fill_table(hd, UQ_LRU_PORT, 2, &t);
    uq_prepare(hd, -1);
    bool broke = filled && httpd_queue_work(hd, uq_break_send_work, NULL) == ESP_OK && uq_wait_broke();

    int n = lp_connect(UQ_LRU_PORT);
    vTaskDelay(pdMS_TO_TICKS(UQ_BROKEN_MS));
    bool n_waiting = n >= 0 && dc_open_and_idle(n);
    uq_restore_send();
    int n_status = n >= 0 ? sc_recv_status(n) : -1;
    char buf[64];
    bool lru_closed = dc_recv_until_closed(t.fd[0], buf, sizeof(buf));
    if (n >= 0) {
        close(n);
    }
    lp_close_table(&t);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(filled, "the clients could not be set up");
    TEST_ASSERT_TRUE_MESSAGE(broke, "the work item did not run");
    TEST_ASSERT_TRUE_MESSAGE(n_waiting, "the new client was served or closed while the victim's close could not be sent");
    TEST_ASSERT_EQUAL_MESSAGE(200, n_status, "the new connection was not served once the send worked");
    TEST_ASSERT_TRUE_MESSAGE(lru_closed, "the least recently used session was not closed");
}

/* [break][no-op][MARK][restore][record]: only the handoff after the restore sends X's close. Fails if a failed send
 * is closed directly, or if the request is dropped. */
TEST_CASE("Close whose send failed is queued as its own message after the work queued before it", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = sc_start_server(UQ_ORDER_PORT, ESP_HTTPD_DEF_CTRL_PORT + 65, NULL);
    int x = sc_connect_and_send(UQ_ORDER_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(x, 200, "idle keep-alive connection was not answered");
    uq_prepare(hd, sc_other_client_fd(hd, -1));
    s_sc_mark.hd = hd;
    s_sc_mark.fd = s_uq.fd;

    bool ready = lp_park_server(hd);
    ready = ready && httpd_queue_work(hd, uq_break_send_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, sc_noop_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, sc_mark_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, uq_restore_send_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, uq_record_work, NULL) == ESP_OK;
    xSemaphoreGive(s_sc_gate);

    char buf[128];
    bool closed = dc_recv_until_closed(x, buf, sizeof(buf));
    bool broke = uq_restore_send();
    close(x);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(ready, "the gate or the queued work could not be set up");
    TEST_ASSERT_TRUE_MESSAGE(broke, "the work item did not run");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_uq.close_ret, "the close could not be requested");
    TEST_ASSERT_NOT_EQUAL(0, s_uq.sess_id);
    TEST_ASSERT_TRUE_MESSAGE(s_uq.queued, "the close was not queued once the send worked");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, "MARK"), "work queued before the close did not run before it");
    TEST_ASSERT_TRUE_MESSAGE(closed, "the close whose send failed did not run");
}

/* Fails if the queue step closed a failed close directly, or if httpd_sess_close_by_id() deletes an async session
 * instead of waiting for its request to complete */
TEST_CASE("Close that cannot be queued reaches an async session only through its message", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    httpd_uri_t async = { .uri = "/async", .method = HTTP_GET, .handler = sc_async_handler };
    httpd_handle_t hd = sc_start_server(UQ_ASYNC_PORT, ESP_HTTPD_DEF_CTRL_PORT + 66, &async);

    static const char get_async[] = GET_REQUEST("/async");
    int x = sc_connect_and_send(UQ_ASYNC_PORT, get_async, strlen(get_async));
    if (!dc_wait_async_started(x)) {
        TEST_FAIL_MESSAGE("handler did not start the async request in time, server left running");
    }
    int x_srv = httpd_req_to_sockfd(s_sc_async_req);
    uq_prepare(hd, x_srv);
    bool broke = httpd_queue_work(hd, uq_break_send_work, NULL) == ESP_OK && uq_wait_broke();
    vTaskDelay(pdMS_TO_TICKS(UQ_BROKEN_MS));
    struct sock_db *session = httpd_sess_get((struct httpd_data *)hd, x_srv);
    bool waiting = session && session->close_requested && !session->close_deferred;
    bool open_while_broken = dc_open_and_idle(x);
    /* The handoff of this no-op's slot sends the close */
    uq_restore_send();
    bool woken = httpd_queue_work(hd, sc_noop_work, NULL) == ESP_OK;
    bool deferred = woken && dc_wait_deferred(session);
    dc_async_window_t w;
    dc_after_async_close(hd, x, x_srv, &w);

    close(x);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);

    TEST_ASSERT_TRUE_MESSAGE(broke, "the work item did not run");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_uq.close_ret, "the close could not be requested");
    TEST_ASSERT_TRUE_MESSAGE(waiting, "the close reached the session while no message could carry it");
    TEST_ASSERT_TRUE_MESSAGE(open_while_broken, "the client was disconnected while no message could carry the close");
    TEST_ASSERT_TRUE_MESSAGE(woken, "the no-op could not be queued once the send worked");
    TEST_ASSERT_TRUE_MESSAGE(deferred, "the close did not reach the async session while it was async");
    TEST_ASSERT_TRUE_MESSAGE(w.closed_while_async, "the client was not disconnected before the request completed");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK, w.send_err, "the async copy could still send after the close");
    TEST_ASSERT_TRUE_MESSAGE(w.listed_before, "the session was deleted while the async copy still used it");
    TEST_ASSERT_EQUAL(ESP_OK, w.complete_err);
    TEST_ASSERT_TRUE_MESSAGE(w.complete_synced, "the server did not reach the barrier after the request completed");
    TEST_ASSERT_FALSE_MESSAGE(w.listed_after, "the session was not deleted when the request completed");
}

#define NS_PORT 8159

static void ns_request_close_work(void *arg)
{
    (void)arg;
    struct sock_db *session = httpd_sess_get((struct httpd_data *)s_uq.hd, s_uq.fd);
    s_uq.sess_id = session ? session->sess_id : 0;
    s_uq.close_ret = httpd_sess_trigger_close(s_uq.hd, s_uq.fd);
}

/* [close X][gate 2][no-op][X's close]: X sends while parked in gate 2, so the no-op's pass sees X readable before
 * the close runs. Fails without the close_requested check in httpd_process_session(). */
TEST_CASE("Session whose close was requested on the server task is not served", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = sc_start_server(NS_PORT, ESP_HTTPD_DEF_CTRL_PORT + 69, NULL);
    int x = sc_connect_and_send(NS_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(x, 200, "idle keep-alive connection was not answered");
    uq_prepare(hd, sc_other_client_fd(hd, -1));

    bool ready = lp_park_server(hd);
    ready = ready && httpd_queue_work(hd, ns_request_close_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, sc_noop_work, NULL) == ESP_OK;
    xSemaphoreGive(s_sc_gate);
    ready = ready && xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE;
    bool queued = uq_close_queued();
    bool sent = mock_server_send_raw(x, s_sc_get_root, strlen(s_sc_get_root)) == ESP_OK;
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);

    char buf[128];
    bool closed = dc_recv_until_closed(x, buf, sizeof(buf));
    close(x);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(ready, "the gates or the queued work could not be set up");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_uq.close_ret, "the close could not be requested");
    TEST_ASSERT_NOT_EQUAL(0, s_uq.sess_id);
    TEST_ASSERT_TRUE_MESSAGE(queued, "the close was not queued behind the second gate");
    TEST_ASSERT_TRUE_MESSAGE(sent, "the second request could not be sent");
    TEST_ASSERT_NULL_MESSAGE(strstr(buf, "HTTP/1.1"), "a session whose close was requested was served");
    TEST_ASSERT_TRUE_MESSAGE(closed, "the session was not closed");
}

#define FA_PORT 8147

/* Runs above the server, so that it can still sample if the server resends the close every pass. Asserts nothing, so
 * the priority is always restored. */
static bool fa_close_window(httpd_handle_t hd, int a, int srv_fd, dc_async_window_t *w)
{
    UBaseType_t prio = uxTaskPriorityGet(NULL);
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    vTaskPrioritySet(NULL, config.task_priority + 1);
    uq_prepare(hd, srv_fd);
    bool queued = httpd_queue_work(hd, ns_request_close_work, NULL) == ESP_OK;
    vTaskDelay(pdMS_TO_TICKS(2 * SC_SETTLE_MS));
    dc_after_async_close(hd, a, srv_fd, w);
    vTaskPrioritySet(NULL, prio);
    return queued;
}

/* A failed async handler defers without disconnecting. Fails if httpd_sess_needs_close_msg() skips close_deferred
 * sessions, or if httpd_sess_close_by_id() leaves close_requested set (the close is then resent). */
TEST_CASE("Close requested on the server task after a handler failed in async mode disconnects the client", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    httpd_uri_t uri = { .uri = "/async_fail", .method = HTTP_GET, .handler = sc_async_fail_handler };
    httpd_handle_t hd = sc_start_server(FA_PORT, ESP_HTTPD_DEF_CTRL_PORT + 45, &uri);

    static const char get_async_fail[] = GET_REQUEST("/async_fail");
    int a = sc_connect_and_send(FA_PORT, get_async_fail, strlen(get_async_fail));
    if (!dc_wait_async_started(a)) {
        TEST_FAIL_MESSAGE("handler did not start the async request in time, server left running");
    }
    int srv_fd = httpd_req_to_sockfd(s_sc_async_req);
    bool synced = sc_sync_settle(hd);
    bool open_after_fail = sc_is_open(a);
    dc_async_window_t w;
    bool queued = fa_close_window(hd, a, srv_fd, &w);

    close(a);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);

    TEST_ASSERT_TRUE_MESSAGE(synced, "the server did not reach the barrier after the handler failed");
    TEST_ASSERT_TRUE_MESSAGE(open_after_fail, "the session was closed when its handler failed");
    TEST_ASSERT_TRUE_MESSAGE(queued, "the work item that asks for the close could not be queued");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_uq.close_ret, "the close could not be requested");
    TEST_ASSERT_TRUE_MESSAGE(w.deferred, "the session of the failed handler was not deferred");
    TEST_ASSERT_TRUE_MESSAGE(w.closed_while_async, "the client was not disconnected before the request completed");
    TEST_ASSERT_EQUAL_MESSAGE(0, w.requeued, "the close was queued again while the request was async");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK, w.send_err, "the async copy could still send after the close");
    TEST_ASSERT_TRUE_MESSAGE(w.listed_before, "the session was deleted while the async copy still used it");
    TEST_ASSERT_EQUAL(ESP_OK, w.complete_err);
    TEST_ASSERT_TRUE_MESSAGE(w.complete_synced, "the server did not reach the barrier after the request completed");
    TEST_ASSERT_FALSE_MESSAGE(w.listed_after, "the session was not deleted when the request completed");
}

/* ---- A dropped close of the server task ----
 * lwIP can drop a ctrl datagram after sendto() succeeded; its slot stays taken. ds_drop_close_work() fakes it. */
#define DS_COUNTDOWN_PORT   8164
#define DS_AHEAD_PORT       8165
#define DS_ASYNC_PORT       8166
#define DS_NO_SLOT_PORT     8167
#define DS_LRU_RESEND_PORT  8168
#define DS_WAIT_MS          1000
#define DS_LRU_SERVE_MS     1000
#define DS_LRU_LOST_MS      100
#define DS_AHEAD_ITEMS      (CONFIG_LWIP_UDP_RECVMBOX_SIZE - 2)
/* Below lwIP's local ports (0xc000 and up) and unbound: lwIP drops what is sent there, yet sendto() succeeds */
#define DS_DEAD_CTRL_PORT   (ESP_HTTPD_DEF_CTRL_PORT + 79)

_Static_assert(CONFIG_LWIP_UDP_RECVMBOX_SIZE >= 6, "the test needs DS_AHEAD_ITEMS >= 4");

static struct {
    httpd_handle_t hd;
    int fd;
    uint32_t sess_id;
    volatile bool drop_ran;
    volatile bool dropped;
    volatile int slots;
    volatile int ran;
    volatile int ahead_queued;
    volatile int ahead_open;
    volatile esp_err_t close_ret;
} s_ds;

/* Runs on the server task: takes a slot and sends nothing, as a dropped datagram leaves it */
static void ds_drop_close_work(void *arg)
{
    (void)arg;
    struct httpd_data *hd = (struct httpd_data *)s_ds.hd;
    struct sock_db *session = httpd_sess_get(hd, s_ds.fd);
    if (session && xSemaphoreTake(hd->ctrl_sock_semaphore, 0) == pdTRUE) {
        s_ds.slots = 1;
        dc_mark_close_sent(hd, session);
        s_ds.dropped = true;
    }
    s_ds.drop_ran = true;
}

/* True if `drop` found srv_fd's session and took a slot */
static bool ds_drop_close_by(httpd_handle_t hd, int srv_fd, httpd_work_fn_t drop)
{
    s_ds.hd = hd;
    s_ds.fd = srv_fd;
    s_ds.drop_ran = false;
    s_ds.dropped = false;
    s_ds.slots = 0;
    s_ds.ran = 0;
    if (httpd_queue_work(hd, drop, NULL) != ESP_OK) {
        return false;
    }
    for (int waited = 0; !s_ds.drop_ran && waited < DS_WAIT_MS; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return s_ds.dropped;
}

static bool ds_drop_close(httpd_handle_t hd, int srv_fd)
{
    return ds_drop_close_by(hd, srv_fd, ds_drop_close_work);
}

/* httpd_stop() needs a free slot */
static void ds_give_back(httpd_handle_t hd, int n)
{
    for (int i = 0; i < n; i++) {
        xSemaphoreGive(((struct httpd_data *)hd)->ctrl_sock_semaphore);
    }
}

static void ds_count_work(void *arg)
{
    (void)arg;
    s_ds.ran++;
}

static bool ds_run_one(void)
{
    int before = s_ds.ran;
    if (httpd_queue_work(s_ds.hd, ds_count_work, NULL) != ESP_OK) {
        return false;
    }
    for (int waited = 0; s_ds.ran == before; waited += 10) {
        if (waited >= DS_WAIT_MS) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

/* RECVMBOX_SIZE + 1 messages: enough for httpd_close_dropped() */
static bool ds_run_countdown(void)
{
    bool ready = true;
    for (int i = 0; ready && i < CONFIG_LWIP_UDP_RECVMBOX_SIZE + 1; i++) {
        ready = ds_run_one();
    }
    return ready;
}

static bool ds_still_open(int fd)
{
    return lp_drain(fd) && dc_open_and_idle(fd);
}

static esp_err_t ds_close_self_handler(httpd_req_t *req)
{
    s_ds.close_ret = httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
    return httpd_resp_sendstr(req, "OK");
}

/* Returns the socket or -1, the status in *status. Does not assert, so the caller can clean up first. */
static int ds_request(uint16_t port, const char *request, int *status)
{
    *status = -1;
    int fd = mock_server_connect(port);
    if (fd >= 0 && mock_server_send_raw(fd, request, strlen(request)) == ESP_OK) {
        *status = sc_recv_status(fd);
    }
    return fd;
}

/* Fails without httpd_close_dropped(): X stays open, as the taken slot keeps httpd_ctrl_repair_lost_closes() from
 * running */
TEST_CASE("A dropped close of the server task is closed after the messages that follow it", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_ds.close_ret = ESP_ERR_INVALID_STATE;
    httpd_uri_t close_self = { .uri = "/close_self", .method = HTTP_GET, .handler = ds_close_self_handler };
    httpd_handle_t hd = sc_start_server(DS_COUNTDOWN_PORT, ESP_HTTPD_DEF_CTRL_PORT + 74, &close_self);
    int x = sc_connect_and_send(DS_COUNTDOWN_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(x, 200, "idle keep-alive connection was not answered");

    bool ready = ds_drop_close(hd, sc_other_client_fd(hd, -1));
    for (int i = 0; ready && i < CONFIG_LWIP_UDP_RECVMBOX_SIZE; i++) {
        ready = ds_run_one();
    }
    /* Time for the pass after the last no-op to check X */
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    bool open_at_bound = ds_still_open(x);
    ready = ready && ds_run_one();
    char buf[64];
    bool x_closed = dc_recv_until_closed(x, buf, sizeof(buf));
    close(x);

    static const char get_close_self[] = GET_REQUEST("/close_self");
    int d_status;
    int d = ds_request(DS_COUNTDOWN_PORT, get_close_self, &d_status);
    bool d_closed = d >= 0 && dc_recv_until_closed(d, buf, sizeof(buf));
    if (d >= 0) {
        close(d);
    }
    int served = count_200_responses(DS_COUNTDOWN_PORT, s_sc_get_root);
    ds_give_back(hd, s_ds.slots);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(s_ds.dropped, "the work item did not find the session or take a slot");
    TEST_ASSERT_TRUE_MESSAGE(ready, "a work item could not be queued or did not run");
    TEST_ASSERT_TRUE_MESSAGE(open_at_bound, "the dropped close ran after only RECVMBOX_SIZE messages");
    TEST_ASSERT_TRUE_MESSAGE(x_closed, "the dropped close did not run after RECVMBOX_SIZE + 1 messages");
    TEST_ASSERT_EQUAL_MESSAGE(200, d_status, "the handler that asked for its close did not reply");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_ds.close_ret, "the close could not be requested");
    TEST_ASSERT_TRUE_MESSAGE(d_closed, "a close asked for on the server task after the dropped one did not run");
    TEST_ASSERT_EQUAL_MESSAGE(1, served, "the server did not serve a new connection");
}

/* The item that completes the countdown breaks the send; the caller restores it */
static bool ds_countdown_then_break_send(httpd_handle_t hd)
{
    bool ready = true;
    for (int i = 0; ready && i < CONFIG_LWIP_UDP_RECVMBOX_SIZE; i++) {
        ready = ds_run_one();
    }
    uq_prepare(hd, -1);
    return ready && httpd_queue_work(hd, uq_break_send_work, NULL) == ESP_OK && uq_wait_broke();
}

/* Fails if httpd_close_dropped() only defers (the client stays connected), or deletes the session (gone before the
 * request completes) */
TEST_CASE("A dropped close of an async session disconnects the client when the countdown runs it", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    httpd_uri_t async = { .uri = "/async", .method = HTTP_GET, .handler = sc_async_handler };
    httpd_handle_t hd = sc_start_server(DS_ASYNC_PORT, ESP_HTTPD_DEF_CTRL_PORT + 46, &async);

    static const char get_async[] = GET_REQUEST("/async");
    int a = sc_connect_and_send(DS_ASYNC_PORT, get_async, strlen(get_async));
    if (!dc_wait_async_started(a)) {
        TEST_FAIL_MESSAGE("handler did not start the async request in time, server left running");
    }
    int srv_fd = httpd_req_to_sockfd(s_sc_async_req);

    bool ready = ds_drop_close(hd, srv_fd) && ds_countdown_then_break_send(hd);
    /* The handler sent nothing, so EOF or a reset is the first thing A reads */
    bool closed_before = sc_wait_closed(a);
    esp_err_t send_err = httpd_resp_sendstr(s_sc_async_req, "async");
    bool listed_before = sc_is_listed(hd, srv_fd);
    uq_restore_send();
    esp_err_t complete_err;
    bool complete_synced = sc_complete_parked(hd, s_sc_async_req, &complete_err);
    bool listed_after = sc_is_listed(hd, srv_fd);
    xSemaphoreGive(s_sc_gate);

    close(a);
    ds_give_back(hd, s_ds.slots);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);

    TEST_ASSERT_TRUE_MESSAGE(s_ds.dropped, "the work item did not find the session or take a slot");
    TEST_ASSERT_TRUE_MESSAGE(ready, "a work item could not be queued or did not run");
    TEST_ASSERT_TRUE_MESSAGE(closed_before, "the client was not disconnected when the countdown ran the dropped close");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK, send_err, "the async copy could still send after the close");
    TEST_ASSERT_TRUE_MESSAGE(listed_before, "the session was deleted while the async copy still used it");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, complete_err, "the async request could not be completed");
    TEST_ASSERT_TRUE_MESSAGE(complete_synced, "the server did not reach the barrier after the request completed");
    TEST_ASSERT_FALSE_MESSAGE(listed_after, "the session was not deleted when the request completed");
}

static void ds_ahead_work(void *arg)
{
    (void)arg;
    s_ds.ran++;
    if (httpd_sess_get_by_id((struct httpd_data *)s_ds.hd, s_ds.fd, s_ds.sess_id)) {
        s_ds.ahead_open++;
    }
}

static esp_err_t ds_ahead_handler(httpd_req_t *req)
{
    struct sock_db *session = httpd_sess_get((struct httpd_data *)req->handle, s_ds.fd);
    s_ds.sess_id = session ? session->sess_id : 0;
    for (int i = 0; i < DS_AHEAD_ITEMS; i++) {
        if (httpd_queue_work(req->handle, ds_ahead_work, NULL) == ESP_OK) {
            s_ds.ahead_queued++;
        }
    }
    s_ds.close_ret = httpd_sess_trigger_close(req->handle, s_ds.fd);
    return httpd_resp_sendstr(req, "OK");
}

/* X's close waits behind RECVMBOX_SIZE - 2 work items. Fails if httpd_close_dropped() uses a smaller bound
 * (e.g. > 1): X is then closed after the second item. */
TEST_CASE("A queued close is not taken for lost while the messages ahead of it run", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_ds.close_ret = ESP_ERR_INVALID_STATE;
    s_ds.ran = 0;
    s_ds.ahead_queued = 0;
    s_ds.ahead_open = 0;
    httpd_uri_t ahead = { .uri = "/ahead", .method = HTTP_GET, .handler = ds_ahead_handler };
    httpd_handle_t hd = sc_start_server(DS_AHEAD_PORT, ESP_HTTPD_DEF_CTRL_PORT + 75, &ahead);
    int x = sc_connect_and_send(DS_AHEAD_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(x, 200, "idle keep-alive connection was not answered");
    s_ds.hd = hd;
    s_ds.fd = sc_other_client_fd(hd, -1);

    dc_log_hook_start("not consumed after");
    static const char get_ahead[] = GET_REQUEST("/ahead");
    int d_status;
    int d = ds_request(DS_AHEAD_PORT, get_ahead, &d_status);
    char buf[64];
    bool x_closed = dc_recv_until_closed(x, buf, sizeof(buf));
    esp_log_set_vprintf(s_dc_prev_vprintf);
    if (d >= 0) {
        close(d);
    }
    close(x);
    sc_stop_server(hd);

    TEST_ASSERT_EQUAL_MESSAGE(200, d_status, "the handler that queued the work did not reply");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_ds.close_ret, "the close could not be requested");
    TEST_ASSERT_EQUAL_MESSAGE(DS_AHEAD_ITEMS, s_ds.ahead_queued, "not every work item could be queued");
    TEST_ASSERT_EQUAL_MESSAGE(DS_AHEAD_ITEMS, s_ds.ran, "not every work item ran");
    TEST_ASSERT_EQUAL_MESSAGE(DS_AHEAD_ITEMS, s_ds.ahead_open, "X was closed before the work queued ahead of its close");
    TEST_ASSERT_TRUE_MESSAGE(x_closed, "X was not closed");
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(1, s_dc_hook_markers, "the log hook did not see the marker");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_dc_lost_warnings, "the queued close was taken for lost");
}

#define NF_WATCH_MS     200

static struct {
    int srv_fd[2];                  /* S1 and S2 */
    volatile int taken;
    volatile int marked;
    volatile esp_err_t close_ret;
} s_nf;

/* Takes every free slot: one each for S1's and S2's dropped closes, the rest as producers holding theirs. Not a work
 * item: its own slot would be handed to S3's close. */
static esp_err_t nf_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;
    while (xSemaphoreTake(hd->ctrl_sock_semaphore, 0) == pdTRUE) {
        s_nf.taken++;
    }
    for (int i = 0; i < 2 && s_nf.marked < s_nf.taken; i++) {
        struct sock_db *session = httpd_sess_get(hd, s_nf.srv_fd[i]);
        if (session) {
            dc_mark_close_sent(hd, session);
            s_nf.marked++;
        }
    }
    s_nf.close_ret = httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
    return httpd_resp_sendstr(req, "OK");
}

static int nf_connect_idle(httpd_handle_t hd, int known, int *srv_fd)
{
    int fd = sc_connect_and_send(DS_NO_SLOT_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(fd, 200, "idle keep-alive connection was not answered");
    *srv_fd = sc_other_client_fd(hd, known);
    return fd;
}

/* S1's and S2's closes are dropped and every other slot is held. Fails if a close that found no free slot is
 * closed directly: S3 then closes before a slot frees. */
TEST_CASE("A close that finds no free slot is never closed without its message", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_nf.taken = 0;
    s_nf.marked = 0;
    s_nf.close_ret = ESP_ERR_INVALID_STATE;
    httpd_uri_t no_slot = { .uri = "/no_slot", .method = HTTP_GET, .handler = nf_handler };
    httpd_handle_t hd = sc_start_server(DS_NO_SLOT_PORT, ESP_HTTPD_DEF_CTRL_PORT + 77, &no_slot);
    int s1 = nf_connect_idle(hd, -1, &s_nf.srv_fd[0]);
    int s2 = nf_connect_idle(hd, s_nf.srv_fd[0], &s_nf.srv_fd[1]);
    s_ds.hd = hd;
    s_ds.ran = 0;

    dc_log_hook_start("not consumed after");
    static const char get_no_slot[] = GET_REQUEST("/no_slot");
    int s3_status;
    int s3 = ds_request(DS_NO_SLOT_PORT, get_no_slot, &s3_status);
    vTaskDelay(pdMS_TO_TICKS(NF_WATCH_MS));
    bool s3_open = s3 >= 0 && ds_still_open(s3);
    /* The slots of the dropped messages stay taken, as lwIP leaves them */
    ds_give_back(hd, s_nf.taken - s_nf.marked);
    bool ready = ds_run_countdown();
    char buf[64];
    bool s3_closed = s3 >= 0 && dc_recv_until_closed(s3, buf, sizeof(buf));
    bool s1_closed = dc_recv_until_closed(s1, buf, sizeof(buf));
    bool s2_closed = dc_recv_until_closed(s2, buf, sizeof(buf));
    esp_log_set_vprintf(s_dc_prev_vprintf);
    if (s3 >= 0) {
        close(s3);
    }
    close(s1);
    close(s2);
    ds_give_back(hd, s_nf.marked);
    sc_stop_server(hd);

    TEST_ASSERT_EQUAL_MESSAGE(200, s3_status, "the handler that asked for the close of S3 did not reply");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_nf.close_ret, "the close of S3 could not be requested");
    TEST_ASSERT_EQUAL_MESSAGE(2, s_nf.marked, "the handler did not find S1 and S2 or a slot for each");
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(1, s_dc_hook_markers, "the log hook did not see the marker");
    TEST_ASSERT_TRUE_MESSAGE(s3_open, "S3 was closed while no slot was free for its close message");
    TEST_ASSERT_TRUE_MESSAGE(ready, "a work item could not be queued or did not run");
    TEST_ASSERT_TRUE_MESSAGE(s3_closed, "S3 was not closed once a slot was handed to its close");
    TEST_ASSERT_TRUE_MESSAGE(s1_closed, "the dropped close of S1 did not run after RECVMBOX_SIZE + 1 messages");
    TEST_ASSERT_TRUE_MESSAGE(s2_closed, "the dropped close of S2 did not run after RECVMBOX_SIZE + 1 messages");
    TEST_ASSERT_EQUAL_MESSAGE(2, s_dc_lost_warnings,
                              "closes taken for lost are not S1 and S2 alone: S3 was not closed by its message");
}

static bool mc_wait_drained(httpd_handle_t hd);

/* Points the ctrl port at DS_DEAD_CTRL_PORT while the client connects, so each copy of the close is lost but keeps
 * its slot; gives those slots back and counts them in *lost */
static int ds_connect_while_copies_lost(httpd_handle_t hd, uint16_t port, int *lost)
{
    struct httpd_data *data = (struct httpd_data *)hd;
    uint16_t ctrl_port = data->config.ctrl_port;
    data->config.ctrl_port = DS_DEAD_CTRL_PORT;
    int n = lp_connect(port);
    vTaskDelay(pdMS_TO_TICKS(DS_LRU_LOST_MS));
    int in_use = CONFIG_LWIP_UDP_RECVMBOX_SIZE - (int)uxSemaphoreGetCount(data->ctrl_sock_semaphore);
    *lost = in_use - s_ds.slots;
    data->config.ctrl_port = ctrl_port;
    ds_give_back(hd, *lost);
    return n;
}

/* The victim's close is dropped (its slot stays taken: no repair) and its copies are lost for DS_LRU_LOST_MS, too
 * few messages for the countdown, so only a later copy can close it. Fails if httpd_sess_close_lru() sends one copy
 * per victim. */
TEST_CASE("LRU purge sends the victim's close again until it runs", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_ds.slots = 0;
    httpd_handle_t hd = lp_start_server(DS_LRU_RESEND_PORT, ESP_HTTPD_DEF_CTRL_PORT + 78, 2, LP_TASK_BELOW_TEST_TASK);
    lp_table_t t;
    bool filled = lp_fill_table(hd, DS_LRU_RESEND_PORT, 2, &t);
    bool dropped = filled && ds_drop_close(hd, t.srv_fd[0]);
    uint32_t consumed = ((struct httpd_data *)hd)->ctrl_consumed;
    int lost = 0;
    int n = dropped ? ds_connect_while_copies_lost(hd, DS_LRU_RESEND_PORT, &lost) : -1;
    mock_server_response_t *resp = mock_server_recv_headers(n, DS_LRU_SERVE_MS);
    int n_status = resp ? resp->status_code : -1;
    mock_server_response_free(resp);
    consumed = ((struct httpd_data *)hd)->ctrl_consumed - consumed;
    char buf[64];
    bool v_closed = dc_recv_until_closed(t.fd[0], buf, sizeof(buf));
    if (n >= 0) {
        close(n);
    }
    lp_close_table(&t);
    ds_give_back(hd, s_ds.slots);
    bool drained = mc_wait_drained(hd);
    sc_stop_server(hd);

    ESP_LOGI(TAG, "copies lost: %d, control messages read until the new client was served: %" PRIu32,
             lost, consumed);
    TEST_ASSERT_TRUE_MESSAGE(filled, "the clients could not be set up");
    TEST_ASSERT_TRUE_MESSAGE(dropped, "the work item did not find the victim or take a slot");
    TEST_ASSERT_EQUAL_MESSAGE(200, n_status,
                              "the new connection was not served after the victim's close and its copies were lost");
    TEST_ASSERT_TRUE_MESSAGE(v_closed, "the victim was not closed");
    TEST_ASSERT_GREATER_THAN_MESSAGE(1, lost, "no more than one copy of the victim's close was lost");
    TEST_ASSERT_TRUE_MESSAGE(drained, "the slots that the test took were not all given back");
}

/* ---- Closes of one session from several callers ----
 * The first close consumed closes it; later ones find it gone, or another sess_id in its slot. */
#define MC_MIXED_PORT       8161
#define MC_FULL_PORT        8162
#define MC_FAILED_PORT      8163
#define MC_WAIT_MS          2000
#define MC_HIGH_CLOSES      3

static struct {
    httpd_handle_t hd;
    int fd;
    volatile int closes;
    volatile esp_err_t srv_ret[2];
    volatile esp_err_t other_ret;
    volatile bool in_window;
    vprintf_like_t prev_vprintf;
    SemaphoreHandle_t go;
    SemaphoreHandle_t done;
} s_mc;

static void mc_close_fn(httpd_handle_t hd, int sockfd)
{
    (void)hd;
    s_mc.closes++;
    close(sockfd);
}

static httpd_handle_t mc_start_server(uint16_t port, uint16_t ctrl_port, const httpd_uri_t *uri)
{
    memset(&s_mc, 0, sizeof(s_mc));
    s_mc.srv_ret[0] = s_mc.srv_ret[1] = s_mc.other_ret = ESP_ERR_INVALID_STATE;
    s_mc.go = xSemaphoreCreateBinary();
    s_mc.done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_mc.go);
    TEST_ASSERT_NOT_NULL(s_mc.done);
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = port;
    config.ctrl_port = ctrl_port;
    config.close_fn = mc_close_fn;
    s_mc.hd = sc_start_server_with_config(&config, uri);
    return s_mc.hd;
}

static void mc_stop_server(httpd_handle_t hd)
{
    sc_stop_server(hd);
    vSemaphoreDelete(s_mc.go);
    vSemaphoreDelete(s_mc.done);
}

static int mc_free_slots(httpd_handle_t hd)
{
    return (int)uxSemaphoreGetCount(((struct httpd_data *)hd)->ctrl_sock_semaphore);
}

static bool mc_wait_drained(httpd_handle_t hd)
{
    for (int waited = 0; mc_free_slots(hd) != CONFIG_LWIP_UDP_RECVMBOX_SIZE; waited += 10) {
        if (waited >= MC_WAIT_MS) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

static void mc_server_close_work(void *arg)
{
    (void)arg;
    s_mc.srv_ret[0] = httpd_sess_trigger_close(s_mc.hd, s_mc.fd);
    s_mc.srv_ret[1] = httpd_sess_trigger_close(s_mc.hd, s_mc.fd);
}

/* Leaves the server in gate 2 with [server's close of X][gate 3][app's closes of X] queued. Returns the app's ESP_OK
 * count, or -1. */
static int mc_queue_mixed_closes(httpd_handle_t hd)
{
    bool ready = httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK &&
                 xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE &&
                 httpd_queue_work(hd, mc_server_close_work, NULL) == ESP_OK &&
                 httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK;
    xSemaphoreGive(s_sc_gate);
    ready = ready && xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE &&
            httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK;
    if (!ready) {
        return -1;
    }
    int calls = mc_free_slots(hd);
#if !CONFIG_HTTPD_QUEUE_WORK_BLOCKING
    calls += 2;
#endif
    int ok = 0;
    for (int i = 0; i < calls; i++) {
        ok += httpd_sess_trigger_close(hd, s_mc.fd) == ESP_OK;
    }
    return ok;
}

/* Fails if a close message is not skipped when its slot holds another session (the app's closes of X then close Y),
 * if X closes twice, or if a close leaves a ctrl slot taken */
TEST_CASE("Closes of one session from the server task and another task close it once", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = mc_start_server(MC_MIXED_PORT, ESP_HTTPD_DEF_CTRL_PORT + 71, NULL);
    int x = sc_connect_and_send(MC_MIXED_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(x, 200, "connection X was not answered");
    s_mc.fd = sc_other_client_fd(hd, -1);

    int app_ok = mc_queue_mixed_closes(hd);
    xSemaphoreGive(s_sc_gate);
    /* In gate 3: Y takes X's slot while the app's closes are still queued */
    bool parked = xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE;
    int closes_at_gate = s_mc.closes;
    int y = sc_connect_and_send(MC_MIXED_PORT, s_sc_get_root, strlen(s_sc_get_root));
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);

    int y_status = sc_recv_status(y);
    bool drained = mc_wait_drained(hd);
    bool y_served = lp_still_served(y);
    int closes = s_mc.closes;
    char buf[64];
    bool x_closed = dc_recv_until_closed(x, buf, sizeof(buf));
    close(x);
    close(y);
    mc_stop_server(hd);

    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_mc.srv_ret[0], "the first close on the server task failed");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_mc.srv_ret[1], "the second close on the server task failed");
    TEST_ASSERT_GREATER_THAN_MESSAGE(1, app_ok, "too few closes from the test task were queued");
    TEST_ASSERT_TRUE_MESSAGE(parked, "the server did not reach gate 3");
    TEST_ASSERT_EQUAL_MESSAGE(1, closes_at_gate, "the server's close did not close X before gate 3");
    TEST_ASSERT_TRUE_MESSAGE(x_closed, "X was not closed");
    TEST_ASSERT_TRUE_MESSAGE(drained, "the ctrl queue did not drain");
    TEST_ASSERT_EQUAL_MESSAGE(200, y_status, "the next connection in X's slot was not served");
    TEST_ASSERT_TRUE_MESSAGE(y_served, "a close of X reached the next connection in its slot");
    TEST_ASSERT_EQUAL_MESSAGE(1, closes, "close_fn did not run exactly once");
}

#if CONFIG_HTTPD_QUEUE_WORK_BLOCKING
/* Above the server task: takes each freed slot first */
static void mc_high_closer_task(void *arg)
{
    (void)arg;
    for (int i = 0; i < MC_HIGH_CLOSES; i++) {
        httpd_sess_trigger_close(s_mc.hd, s_mc.fd);
    }
    xSemaphoreGive(s_mc.done);
    vTaskDelete(NULL);
}

/* Fails if a close asked for on the server task waits for a slot: the closes of T from this task and from a task
 * above the server take every freed slot, so D's handler waits for one only its own task frees */
TEST_CASE("Closes from another task that fill the ctrl queue do not stop a close on the server task", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_uri_t close_self = { .uri = "/close_self", .method = HTTP_GET, .handler = ds_close_self_handler };
    httpd_handle_t hd = mc_start_server(MC_FULL_PORT, ESP_HTTPD_DEF_CTRL_PORT + 72, &close_self);
    int t = sc_connect_and_send(MC_FULL_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(t, 200, "connection T was not answered");
    s_mc.fd = sc_other_client_fd(hd, -1);
    int d = mock_server_connect(MC_FULL_PORT);
    TEST_ASSERT_GREATER_OR_EQUAL(0, d);
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));

    TEST_ASSERT_EQUAL(ESP_OK, httpd_queue_work(hd, sc_gate_work, NULL));
    sc_wait_gate_entered();
    for (int free_slots = mc_free_slots(hd); free_slots > 0; free_slots--) {
        httpd_sess_trigger_close(hd, s_mc.fd);
    }
    int left_free = mc_free_slots(hd);
    UBaseType_t prio = ((struct httpd_data *)hd)->config.task_priority + 1;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(mc_high_closer_task, "mc_high", 3072, NULL, prio, NULL));
    static const char get_close_self[] = GET_REQUEST("/close_self");
    TEST_ASSERT_EQUAL(ESP_OK, mock_server_send_raw(d, get_close_self, strlen(get_close_self)));
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);

    TEST_ASSERT_EQUAL_MESSAGE(200, sc_recv_status(d), "the handler that closes its own session did not reply");
    TEST_ASSERT_TRUE_MESSAGE(xSemaphoreTake(s_mc.done, pdMS_TO_TICKS(MC_WAIT_MS)) == pdTRUE,
                             "the task above the server still waits for a slot");
    bool drained = mc_wait_drained(hd);
    close(d);
    close(t);
    mc_stop_server(hd);

    TEST_ASSERT_EQUAL_MESSAGE(0, left_free, "the closes from the test task did not fill the ctrl queue");
    TEST_ASSERT_TRUE_MESSAGE(drained, "the ctrl queue did not drain");
}
#endif /* CONFIG_HTTPD_QUEUE_WORK_BLOCKING */

#if !CONFIG_HTTPD_QUEUE_WORK_BLOCKING
static void mc_second_caller_task(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_mc.go, portMAX_DELAY);
    s_mc.other_ret = httpd_sess_trigger_close(s_mc.hd, s_mc.fd);
    xSemaphoreGive(s_mc.done);
    vTaskDelete(NULL);
}

/* At the first caller's "failed to queue close" warning, the second caller makes its call */
static int mc_window_vprintf(const char *fmt, va_list args)
{
    char line[160];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (!s_mc.in_window && strstr(line, "failed to queue close")) {
        s_mc.in_window = true;
        xSemaphoreGive(s_mc.go);
        xSemaphoreTake(s_mc.done, pdMS_TO_TICKS(MC_WAIT_MS));
    }
    return s_mc.prev_vprintf(fmt, args);
}

/* Fails if a caller gets ESP_OK without a close queued while another caller's close of the session fails */
TEST_CASE("A close reported ESP_OK is not undone by another caller's failed close", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = mc_start_server(MC_FAILED_PORT, ESP_HTTPD_DEF_CTRL_PORT + 73, NULL);
    int a = sc_connect_and_send(MC_FAILED_PORT, s_sc_get_root, strlen(s_sc_get_root));
    sc_expect_status(a, 200, "keep-alive connection was not answered");
    s_mc.fd = sc_other_client_fd(hd, -1);
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(mc_second_caller_task, "mc_second", 3072, NULL,
                                          uxTaskPriorityGet(NULL), NULL));

    TEST_ASSERT_EQUAL(ESP_OK, httpd_queue_work(hd, sc_gate_work, NULL));
    sc_wait_gate_entered();
    for (int i = 0; i < CONFIG_LWIP_UDP_RECVMBOX_SIZE && mc_free_slots(hd) > 0; i++) {
        httpd_queue_work(hd, sc_noop_work, NULL);
    }
    s_mc.prev_vprintf = esp_log_set_vprintf(mc_window_vprintf);
    esp_err_t first_ret = httpd_sess_trigger_close(hd, s_mc.fd);
    esp_log_set_vprintf(s_mc.prev_vprintf);
    if (!s_mc.in_window) {
        xSemaphoreGive(s_mc.go);
        xSemaphoreTake(s_mc.done, pdMS_TO_TICKS(MC_WAIT_MS));
    }
    xSemaphoreGive(s_sc_gate);
    bool drained = mc_wait_drained(hd);

    char buf[64];
    bool closed = s_mc.other_ret == ESP_OK && dc_recv_until_closed(a, buf, sizeof(buf));
    close(a);
    mc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(s_mc.in_window, "the second caller was not let in during the first one's call");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_FAIL, first_ret, "the first close did not fail on the full queue");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_ERR_INVALID_STATE, s_mc.other_ret, "the second caller made no call");
    TEST_ASSERT_TRUE_MESSAGE(drained, "the ctrl queue did not drain");
    TEST_ASSERT_TRUE_MESSAGE(s_mc.other_ret != ESP_OK || closed,
                             "a close reported ESP_OK did not close the session");
}
#endif /* !CONFIG_HTTPD_QUEUE_WORK_BLOCKING */

/* ---- A parked session is still read ----
 * A parked session (close requested, message pending) is not served, but its input is dropped and it is deleted
 * when its peer leaves; a WebSocket session waits for its close. HTTP tests park X with its close dropped. */
#define PK_EOF_PORT     8169
#define PK_DATA_PORT    8170
#define PK_RESET_PORT   8171
#define PK_WS_PORT      8172
#define PK_WS_SPIN_PORT 8173
#define PK_WS_PARK_PORT 8174
#define PK_WAIT_MS      1000
#define PK_REPLY_MS     500
#define PK_DATA_LEN     3000    /* More than one drain pass (1 KB) */

static struct {
    int srv_fd;
    volatile int x_closes;
    uint32_t x_id;
    volatile int queued;
    volatile bool w_ran;
    volatile uint32_t w_id;
    volatile int w_closes;
} s_pk;

static char s_pk_data[PK_DATA_LEN];

static void pk_close_fn(httpd_handle_t hd, int sockfd)
{
    (void)hd;
    if (sockfd == s_pk.srv_fd) {
        s_pk.x_closes++;
    }
    close(sockfd);
}

/* Below the test task: a server spinning on an unread parked session must not starve the test */
static httpd_handle_t pk_start_server(uint16_t port, uint16_t ctrl_port, const httpd_uri_t *uri)
{
    memset(&s_pk, 0, sizeof(s_pk));
    s_pk.srv_fd = -1;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = port;
    config.ctrl_port = ctrl_port;
    config.close_fn = pk_close_fn;
    UBaseType_t prio = uxTaskPriorityGet(NULL);
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, prio, "no priority below the test task");
    config.task_priority = prio - 1;
    return sc_start_server_with_config(&config, uri);
}

/* Reads the whole reply, body by Content-Length, so that none of it arrives later; its status or -1 */
static int pk_recv_reply(int fd)
{
    static const char len_name[] = "Content-Length: ";
    mock_server_response_t *resp = mock_server_recv_headers(fd, 2000);
    if (!resp) {
        return -1;
    }
    int status = resp->status_code;
    const char *end = strstr(resp->data, "\r\n\r\n");
    const char *len_hdr = strstr(resp->data, len_name);
    if (!end || !len_hdr || len_hdr > end) {
        status = -1;
    } else {
        size_t got = resp->len - (size_t)(end + 4 - resp->data);
        size_t want = (size_t)atoi(len_hdr + strlen(len_name));
        uint8_t body[16];
        if (got > want || want - got > sizeof(body) || sc_recv_upto(fd, body, want - got) != want - got) {
            status = -1;
        }
    }
    mock_server_response_free(resp);
    return status;
}

/* Reads X's whole reply (so that its close is a FIN, not a reset) and parks it with `drop`. Does not assert. */
static int pk_connect_parked_by(httpd_handle_t hd, uint16_t port, httpd_work_fn_t drop, bool *parked)
{
    *parked = false;
    int x = lp_connect(port);
    if (x < 0 || pk_recv_reply(x) != 200) {
        return x;
    }
    s_pk.srv_fd = lp_new_srv_fd(hd, NULL, 0);
    *parked = s_pk.srv_fd >= 0 && ds_drop_close_by(hd, s_pk.srv_fd, drop);
    return x;
}

static bool pk_wait_x_closed(void)
{
    for (int waited = 0; s_pk.x_closes == 0; waited += 10) {
        if (waited >= PK_WAIT_MS) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

static bool pk_wait_readable(int fd)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = { .tv_sec = PK_WAIT_MS / 1000, .tv_usec = (PK_WAIT_MS % 1000) * 1000 };
    return select(fd + 1, &set, NULL, NULL, &tv) == 1;
}

/* Server held in the gate. The peek takes lwIP's queued error, but the error stays pending: the server's own recv()
 * still fails with ECONNRESET. */
static bool pk_peer_reset_seen(void)
{
    char c;
    for (int waited = 0; waited < PK_WAIT_MS; waited += 10) {
        int n = recv(s_pk.srv_fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
        if (n >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            return n < 0 && errno == ECONNRESET;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

/* Fails if parked sessions are left out of select() (`&& !session->close_requested` in HTTPD_TASK_SET_DESCRIPTOR) */
TEST_CASE("A parked session whose peer disconnects is closed without its close message", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = pk_start_server(PK_EOF_PORT, ESP_HTTPD_DEF_CTRL_PORT + 80, NULL);
    bool parked;
    int x = pk_connect_parked_by(hd, PK_EOF_PORT, ds_drop_close_work, &parked);
    uint32_t consumed = ((struct httpd_data *)hd)->ctrl_consumed;
    int closes_before = s_pk.x_closes;
    close(x);
    bool closed = pk_wait_x_closed();
    consumed = ((struct httpd_data *)hd)->ctrl_consumed - consumed;
    ds_give_back(hd, s_ds.slots);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(parked, "X could not be parked with its close dropped");
    TEST_ASSERT_EQUAL_MESSAGE(0, closes_before, "X was closed before its peer left");
    TEST_ASSERT_TRUE_MESSAGE(closed, "X was not closed after its peer left");
    TEST_ASSERT_EQUAL_MESSAGE(0, consumed, "a control message was read before X was closed");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_pk.x_closes, "close_fn did not run exactly once for X");
}

/* X's client closes with MARK unread, so lwIP sends RST, not FIN (CONFIG_LWIP_SO_LINGER is off). Fails if only EOF
 * counts as the peer leaving in httpd_discard_pending(). */
TEST_CASE("A parked session whose peer resets is closed without its close message", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = pk_start_server(PK_RESET_PORT, ESP_HTTPD_DEF_CTRL_PORT + 82, NULL);
    bool parked;
    int x = pk_connect_parked_by(hd, PK_RESET_PORT, ds_drop_close_work, &parked);
    uint32_t consumed = ((struct httpd_data *)hd)->ctrl_consumed;
    s_sc_mark.hd = hd;
    s_sc_mark.fd = s_pk.srv_fd;
    bool unread = parked && httpd_queue_work(hd, sc_mark_work, NULL) == ESP_OK &&
                  lp_park_server(hd) && pk_wait_readable(x);
    int closes_before = s_pk.x_closes;
    close(x);
    bool reset = unread && pk_peer_reset_seen();
    xSemaphoreGive(s_sc_gate);
    bool closed = pk_wait_x_closed();
    consumed = ((struct httpd_data *)hd)->ctrl_consumed - consumed;
    ds_give_back(hd, s_ds.slots);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(parked, "X could not be parked with its close dropped");
    TEST_ASSERT_TRUE_MESSAGE(unread, "MARK did not reach X's client while the server was held");
    TEST_ASSERT_EQUAL_MESSAGE(0, closes_before, "X was closed before its peer left");
    TEST_ASSERT_TRUE_MESSAGE(reset, "X's peer did not reset the connection");
    TEST_ASSERT_TRUE_MESSAGE(closed, "X was not closed after its peer reset");
    TEST_ASSERT_EQUAL_MESSAGE(2, consumed, "a control message other than MARK and the gate was read");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_pk.x_closes, "close_fn did not run exactly once for X");
}

/* Fails if httpd_discard_closing_input() is skipped (the data stays unread), or without the close_requested check in
 * httpd_process_session() (X is answered) */
TEST_CASE("Data on a parked session is discarded and not answered", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    httpd_handle_t hd = pk_start_server(PK_DATA_PORT, ESP_HTTPD_DEF_CTRL_PORT + 81, NULL);
    bool parked;
    int x = pk_connect_parked_by(hd, PK_DATA_PORT, ds_drop_close_work, &parked);
    memset(s_pk_data, 'x', sizeof(s_pk_data));
    memcpy(s_pk_data, s_sc_get_root, strlen(s_sc_get_root));
    bool sent = mock_server_send_raw(x, s_pk_data, sizeof(s_pk_data)) == ESP_OK;
    vTaskDelay(pdMS_TO_TICKS(PK_REPLY_MS));
    bool unanswered = dc_open_and_idle(x);
    char c;
    int peek = recv(s_pk.srv_fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    bool all_read = peek < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
    int y_status;
    int y = ds_request(PK_DATA_PORT, s_sc_get_root, &y_status);
    if (y >= 0) {
        close(y);
    }
    close(x);
    bool closed = pk_wait_x_closed();
    ds_give_back(hd, s_ds.slots);
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(parked, "X could not be parked with its close dropped");
    TEST_ASSERT_TRUE_MESSAGE(sent, "the data on X could not be sent");
    TEST_ASSERT_TRUE_MESSAGE(unanswered, "X was answered or closed while parked");
    TEST_ASSERT_TRUE_MESSAGE(all_read, "the data on X was left unread");
    TEST_ASSERT_EQUAL_MESSAGE(200, y_status, "another client was not served");
    TEST_ASSERT_TRUE_MESSAGE(closed, "X was not closed after its peer left");
}

#if CONFIG_HTTPD_WS_SUPPORT
static void pk_ws_work(void *arg)
{
    s_pk.w_id = httpd_sess_get_id((httpd_handle_t)arg, s_pk.srv_fd);
    s_pk.w_closes = s_pk.x_closes;
    s_pk.w_ran = true;
}

/* On X's CLOSE frame: queues [gate][no-op][pk_ws_work()]; request cleanup queues X's close behind them */
static esp_err_t pk_ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        return ESP_OK;
    }
    esp_err_t err;
    if (!dc_ws_recv_close(req, &err)) {
        return err;
    }
    s_pk.srv_fd = httpd_req_to_sockfd(req);
    s_pk.x_id = httpd_req_get_sess_id(req);
    s_pk.queued = (httpd_queue_work(req->handle, sc_gate_work, NULL) == ESP_OK) +
                  (httpd_queue_work(req->handle, sc_noop_work, NULL) == ESP_OK) +
                  (httpd_queue_work(req->handle, pk_ws_work, req->handle) == ESP_OK);
    httpd_ws_frame_t reply = { .final = true, .type = HTTPD_WS_TYPE_CLOSE };
    return httpd_ws_send_frame(req, &reply);
}

/* X's client leaves while the server is in the gate. Fails without the WebSocket exception in
 * httpd_discard_closing_input(): X is deleted in the no-op's pass, before pk_ws_work() runs. */
TEST_CASE("A WebSocket session closed by a Close frame waits for its close after its peer leaves", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_uri_t ws = { .uri = "/ws", .method = HTTP_GET, .handler = pk_ws_handler,
                       .is_websocket = true, .handle_ws_control_frames = true };
    httpd_handle_t hd = pk_start_server(PK_WS_PORT, ESP_HTTPD_DEF_CTRL_PORT + 83, &ws);
    int x = mock_server_connect(PK_WS_PORT);
    bool open = mock_server_send_raw(x, s_sc_ws_upgrade, strlen(s_sc_ws_upgrade)) == ESP_OK &&
                sc_recv_status(x) == 101;
    bool held = open && mock_server_send_raw(x, s_dc_ws_close_frame, sizeof(s_dc_ws_close_frame)) == ESP_OK &&
                xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE;
    uint8_t reply[2] = { 0 };
    bool replied = held && sc_recv_upto(x, reply, sizeof(reply)) == sizeof(reply) && reply[0] == 0x88;
    close(x);
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);
    bool closed = pk_wait_x_closed();
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(open, "X's WebSocket handshake failed");
    TEST_ASSERT_TRUE_MESSAGE(held, "the server did not reach the gate queued on X's Close frame");
    TEST_ASSERT_EQUAL_MESSAGE(3, s_pk.queued, "X's handler could not queue its work");
    TEST_ASSERT_TRUE_MESSAGE(replied, "X's client did not get the Close reply");
    TEST_ASSERT_TRUE_MESSAGE(s_pk.w_ran, "the work queued before X's close did not run");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_pk.w_closes, "X was closed before the work queued before its close");
    TEST_ASSERT_EQUAL_MESSAGE(s_pk.x_id, s_pk.w_id, "the work queued before X's close did not find X");
    TEST_ASSERT_TRUE_MESSAGE(closed, "X was not closed after the work queued before its close");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_pk.x_closes, "close_fn did not run exactly once for X");
}

#define PK_SPIN_WINDOW_MS   500
#define PK_SPIN_MIN_STEPS   10      /* One step per tick while the server sleeps */

static volatile uint32_t s_pk_steps;

/* Makes plain HTTP session X look like a WebSocket one to httpd_discard_closing_input(), and drops its close in the
 * same pass */
static void pk_ws_drop_close_work(void *arg)
{
    struct sock_db *session = httpd_sess_get((struct httpd_data *)s_ds.hd, s_ds.fd);
    if (session) {
        session->ws_handshake_done = true;
        session->ws_close = true;
    }
    ds_drop_close_work(arg);
}

static httpd_handle_t pk_start_server_on_core0(uint16_t port, uint16_t ctrl_port)
{
    memset(&s_pk, 0, sizeof(s_pk));
    s_pk.srv_fd = -1;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = port;
    config.ctrl_port = ctrl_port;
    config.close_fn = pk_close_fn;
    config.core_id = 0;
    return sc_start_server_with_config(&config, NULL);
}

static void pk_counter_task(void *arg)
{
    (void)arg;
    for (;;) {
        s_pk_steps++;
        vTaskDelay(1);
    }
}

typedef struct {
    bool counter_ok;
    uint32_t steps;
    bool peer_gone;
    int window_closes;
    bool ready;
    bool closed;
} pk_spin_t;

/* Runs above the server, a counter task below it on its core: a spinning server starves the counter, not this task.
 * Asserts nothing, so the priority is always restored and the counter deleted. */
static void pk_spin_window(httpd_handle_t hd, int x, pk_spin_t *w)
{
    const httpd_config_t *config = &((struct httpd_data *)hd)->config;
    UBaseType_t prio = uxTaskPriorityGet(NULL);
    TaskHandle_t counter = NULL;
    vTaskPrioritySet(NULL, config->task_priority + 1);
    w->counter_ok = xTaskCreatePinnedToCore(pk_counter_task, "pk_counter", 2048, NULL,
                                            config->task_priority - 1, &counter, config->core_id) == pdPASS;
    close(x);
    /* Time for the server to see X's FIN */
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    uint32_t start = s_pk_steps;
    vTaskDelay(pdMS_TO_TICKS(PK_SPIN_WINDOW_MS));
    w->steps = s_pk_steps - start;
    w->window_closes = s_pk.x_closes;
    struct sock_db *session = httpd_sess_get((struct httpd_data *)hd, s_pk.srv_fd);
    w->peer_gone = session && session->close_peer_gone;
    w->ready = true;
    for (int i = 0; w->ready && i < CONFIG_LWIP_UDP_RECVMBOX_SIZE + 1; i++) {
        w->ready = ds_run_one();
    }
    w->closed = pk_wait_x_closed();
    if (counter) {
        vTaskDelete(counter);
    }
    vTaskPrioritySet(NULL, prio);
}

/* Fails without the close_peer_gone check in HTTPD_TASK_SET_DESCRIPTOR: select() returns at once on X's EOF */
TEST_CASE("A WebSocket session whose peer left does not keep the loop busy", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    s_ds.slots = 0;
    httpd_handle_t hd = pk_start_server_on_core0(PK_WS_SPIN_PORT, ESP_HTTPD_DEF_CTRL_PORT + 84);
    bool parked;
    int x = pk_connect_parked_by(hd, PK_WS_SPIN_PORT, pk_ws_drop_close_work, &parked);
    pk_spin_t w = { 0 };
    if (parked) {
        pk_spin_window(hd, x, &w);
    } else if (x >= 0) {
        close(x);
    }
    ds_give_back(hd, s_ds.slots);
    sc_stop_server(hd);

    ESP_LOGI(TAG, "counter steps in %d ms after X's peer left: %" PRIu32, PK_SPIN_WINDOW_MS, w.steps);
    TEST_ASSERT_TRUE_MESSAGE(parked, "X could not be parked with ws_close and its close dropped");
    TEST_ASSERT_TRUE_MESSAGE(w.counter_ok, "the counter task could not be created");
    TEST_ASSERT_TRUE_MESSAGE(w.peer_gone, "X did not wait for its close with close_peer_gone set");
    TEST_ASSERT_EQUAL_MESSAGE(0, w.window_closes, "X was deleted when its peer left");
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(PK_SPIN_MIN_STEPS, w.steps, "the server spun after X's peer left");
    TEST_ASSERT_TRUE_MESSAGE(w.ready, "a work item could not be queued or did not run");
    TEST_ASSERT_TRUE_MESSAGE(w.closed, "X was not closed after RECVMBOX_SIZE + 1 messages");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_pk.x_closes, "close_fn did not run exactly once for X");
}

/* X's close is asked for ahead of [gate 2][no-op][pk_ws_work()], so its message queues behind them. Does not assert. */
static bool pk_close_behind_work(httpd_handle_t hd)
{
    uq_prepare(hd, s_pk.srv_fd);
    bool ready = lp_park_server(hd);
    ready = ready && httpd_queue_work(hd, ns_request_close_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, sc_gate_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, sc_noop_work, NULL) == ESP_OK;
    ready = ready && httpd_queue_work(hd, pk_ws_work, hd) == ESP_OK;
    xSemaphoreGive(s_sc_gate);
    return ready && xSemaphoreTake(s_sc_gate_entered, pdMS_TO_TICKS(1000)) == pdTRUE;
}

/* Fails if only ws_close sessions wait (`session->ws_close` alone in httpd_discard_closing_input()) */
TEST_CASE("A WebSocket session parked without a Close frame waits for its close after its peer leaves", "[HTTP SERVER][websocket]")
{
    test_case_uses_tcpip();
    httpd_uri_t ws = { .uri = "/ws", .method = HTTP_GET, .handler = pk_ws_handler,
                       .is_websocket = true, .handle_ws_control_frames = true };
    httpd_handle_t hd = pk_start_server(PK_WS_PARK_PORT, ESP_HTTPD_DEF_CTRL_PORT + 86, &ws);
    int x = mock_server_connect(PK_WS_PARK_PORT);
    bool open = x >= 0 && mock_server_send_raw(x, s_sc_ws_upgrade, strlen(s_sc_ws_upgrade)) == ESP_OK &&
                sc_recv_status(x) == 101;
    s_pk.srv_fd = open ? lp_new_srv_fd(hd, NULL, 0) : -1;
    bool held = s_pk.srv_fd >= 0 && pk_close_behind_work(hd);
    struct sock_db *session = httpd_sess_get((struct httpd_data *)hd, s_pk.srv_fd);
    bool no_close_frame = held && session && session->ws_handshake_done && !session->ws_close;
    bool queued = held && uq_close_queued();
    if (x >= 0) {
        close(x);
    }
    vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    xSemaphoreGive(s_sc_gate);
    bool closed = pk_wait_x_closed();
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(open, "X's WebSocket handshake failed");
    TEST_ASSERT_TRUE_MESSAGE(held, "the gates or the queued work could not be set up");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_uq.close_ret, "X's close could not be requested");
    TEST_ASSERT_NOT_EQUAL(0, s_uq.sess_id);
    TEST_ASSERT_TRUE_MESSAGE(no_close_frame, "X was not a WebSocket session without a Close frame");
    TEST_ASSERT_TRUE_MESSAGE(queued, "X's close was not queued behind the work");
    TEST_ASSERT_TRUE_MESSAGE(s_pk.w_ran, "the work queued before X's close did not run");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_pk.w_closes, "X was closed before the work queued before its close");
    TEST_ASSERT_EQUAL_MESSAGE(s_uq.sess_id, s_pk.w_id, "the work queued before X's close did not find X");
    TEST_ASSERT_TRUE_MESSAGE(closed, "X was not closed after the work queued before its close");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_pk.x_closes, "close_fn did not run exactly once for X");
}
#endif /* CONFIG_HTTPD_WS_SUPPORT */

#define OR_PORT     8175

static struct {
    volatile int free_slots;
    volatile esp_err_t close_ret;
    volatile esp_err_t work_ret;
    volatile bool ran;
    volatile int closes_seen;
} s_or;

static void or_after_close_work(void *arg)
{
    (void)arg;
    s_or.closes_seen = s_pk.x_closes;
    s_or.ran = true;
}

static esp_err_t or_close_then_work_handler(httpd_req_t *req)
{
    s_or.free_slots = (int)uxSemaphoreGetCount(((struct httpd_data *)req->handle)->ctrl_sock_semaphore);
    s_or.close_ret = httpd_sess_trigger_close(req->handle, s_pk.srv_fd);
    s_or.work_ret = httpd_queue_work(req->handle, or_after_close_work, NULL);
    return httpd_resp_sendstr(req, "OK");
}

static bool or_wait_ran(void)
{
    for (int waited = 0; !s_or.ran && waited < PK_WAIT_MS; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return s_or.ran;
}

/* Fails if httpd_sess_request_close() only records the close: the queue step before select() then sends it behind
 * the work */
TEST_CASE("Work queued after a close request on the server task runs after the close", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    memset(&s_or, 0, sizeof(s_or));
    s_or.free_slots = -1;
    s_or.closes_seen = -1;
    s_or.close_ret = s_or.work_ret = ESP_ERR_INVALID_STATE;
    httpd_uri_t order = { .uri = "/order", .method = HTTP_GET, .handler = or_close_then_work_handler };
    httpd_handle_t hd = pk_start_server(OR_PORT, ESP_HTTPD_DEF_CTRL_PORT + 85, &order);
    int x = lp_connect(OR_PORT);
    bool x_open = x >= 0 && pk_recv_reply(x) == 200;
    s_pk.srv_fd = x_open ? lp_new_srv_fd(hd, NULL, 0) : -1;

    static const char get_order[] = GET_REQUEST("/order");
    int d_status;
    int d = ds_request(OR_PORT, get_order, &d_status);
    bool ran = or_wait_ran();
    bool x_closed = pk_wait_x_closed();
    if (d >= 0) {
        close(d);
    }
    if (x >= 0) {
        close(x);
    }
    sc_stop_server(hd);

    TEST_ASSERT_TRUE_MESSAGE(x_open, "X could not be set up");
    TEST_ASSERT_EQUAL_MESSAGE(200, d_status, "the handler that asked for X's close did not reply");
    TEST_ASSERT_EQUAL_MESSAGE(CONFIG_LWIP_UDP_RECVMBOX_SIZE, s_or.free_slots,
                              "not every slot was free when X's close was asked for");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_or.close_ret, "X's close could not be requested");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_or.work_ret, "the work after X's close could not be queued");
    TEST_ASSERT_TRUE_MESSAGE(ran, "the work queued after X's close did not run");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_or.closes_seen, "the work queued after X's close ran before it");
    TEST_ASSERT_TRUE_MESSAGE(x_closed, "X was not closed");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_pk.x_closes, "close_fn did not run exactly once for X");
}

/* ---- LRU purge while a completed async session waits to be deleted ----
 * Such a session keeps its slot until the next pass, so the purge must count it as closing. */
#define LD_PORT     8150
#define LD_SESSIONS 3

static struct {
    int s_srv_fd;
    httpd_req_t *copy;
    volatile bool completed;
    volatile bool s_was_deferred;
    volatile esp_err_t complete_err;
} s_ld;

typedef struct {
    int v;      /* Idle, least recently used */
    int s;      /* Async, then closed */
    int t;      /* Completes S's request */
    int n;      /* Needs a slot */
} ld_clients_t;

static portMUX_TYPE s_ld_lock = portMUX_INITIALIZER_UNLOCKED;

/* Only one of T's handler and the cleanup gets the copy */
static httpd_req_t *ld_take_copy(void)
{
    taskENTER_CRITICAL(&s_ld_lock);
    httpd_req_t *copy = s_ld.copy;
    s_ld.copy = NULL;
    taskEXIT_CRITICAL(&s_ld_lock);
    return copy;
}

static esp_err_t ld_complete_handler(httpd_req_t *req)
{
    httpd_req_t *copy = ld_take_copy();
    if (copy) {
        struct sock_db *s = httpd_sess_get((struct httpd_data *)req->handle, s_ld.s_srv_fd);
        s_ld.s_was_deferred = s && s->for_async_req && s->close_deferred;
        s_ld.complete_err = httpd_req_async_handler_complete(copy);
        s_ld.completed = true;
    }
    return httpd_resp_sendstr(req, "OK");
}

/* Fills the last slot with T, has S's close run while async, then closes S's client to stay within the lwIP sockets.
 * Does not assert. */
static bool ld_close_async_session(httpd_handle_t hd, ld_clients_t *c)
{
    c->t = lp_connect(LD_PORT);
    if (c->t < 0 || sc_recv_status(c->t) != 200) {
        return false;
    }
    struct sock_db *s = httpd_sess_get((struct httpd_data *)hd, s_ld.s_srv_fd);
    uq_prepare(hd, s_ld.s_srv_fd);
    bool closed = httpd_queue_work(hd, ns_request_close_work, NULL) == ESP_OK && sc_wait_closed(c->s);
    bool deferred = closed && dc_wait_deferred(s);
    close(c->s);
    c->s = -1;
    return deferred && s->for_async_req && !s->close_requested;
}

/* N connects and T sends while the server is parked, so that one pass skips S (async), runs T's handler, which
 * completes S, and finds the table full for N */
static bool ld_complete_and_accept_in_one_pass(httpd_handle_t hd, ld_clients_t *c)
{
    static const char get_complete[] = GET_REQUEST("/complete");
    bool parked = lp_park_server(hd);
    if (parked) {
        lp_drain(c->t);
        c->n = lp_connect(LD_PORT);
        parked = mock_server_send_raw(c->t, get_complete, strlen(get_complete)) == ESP_OK;
        /* Time for lwIP to deliver both before the server selects again */
        vTaskDelay(pdMS_TO_TICKS(SC_SETTLE_MS));
    }
    xSemaphoreGive(s_sc_gate);
    return parked;
}

static void ld_release(ld_clients_t *c)
{
    httpd_req_t *copy = ld_take_copy();
    if (copy) {
        httpd_req_async_handler_complete(copy);
    }
    int fds[] = { c->v, c->s, c->t, c->n };
    for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
        if (fds[i] >= 0) {
            close(fds[i]);
        }
    }
}

/* Fails if close_deferred is left out of HTTPD_TASK_GET_CLOSING: the purge then closes V as well */
TEST_CASE("LRU purge closes no second session while a completed async session waits to be deleted", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_sc_async_ready = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_sc_async_ready);
    memset(&s_ld, 0, sizeof(s_ld));
    httpd_handle_t hd = lp_start_server(LD_PORT, ESP_HTTPD_DEF_CTRL_PORT + 47, LD_SESSIONS, LP_TASK_DEFAULT);
    httpd_uri_t async = { .uri = "/async", .method = HTTP_GET, .handler = sc_async_handler };
    httpd_uri_t complete = { .uri = "/complete", .method = HTTP_GET, .handler = ld_complete_handler };
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &async));
    TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(hd, &complete));

    static const char get_async[] = GET_REQUEST("/async");
    ld_clients_t c = { .v = lp_connect(LD_PORT), .s = -1, .t = -1, .n = -1 };
    int v_status = c.v >= 0 ? sc_recv_status(c.v) : -1;
    c.s = mock_server_connect(LD_PORT);
    bool started = c.s >= 0 && mock_server_send_raw(c.s, get_async, strlen(get_async)) == ESP_OK;
    if (started && !dc_wait_async_started(c.s)) {
        close(c.v);
        TEST_FAIL_MESSAGE("handler did not start the async request in time, server left running");
    }
    if (started) {
        s_ld.copy = s_sc_async_req;
        s_ld.s_srv_fd = httpd_req_to_sockfd(s_sc_async_req);
    }
    bool ready = started && v_status == 200 && ld_close_async_session(hd, &c);
    bool raced = ready && ld_complete_and_accept_in_one_pass(hd, &c);
    int t_status = raced ? sc_recv_status(c.t) : -1;
    int n_status = c.n >= 0 ? sc_recv_status(c.n) : -1;
    bool v_served = lp_still_served(c.v);
    /* The copy must be completed before the server stops */
    ld_release(&c);
    sc_stop_server(hd);
    vSemaphoreDelete(s_sc_async_ready);

    TEST_ASSERT_EQUAL_MESSAGE(200, v_status, "V was not answered");
    TEST_ASSERT_TRUE_MESSAGE(started, "S could not be connected, or its request could not be sent");
    TEST_ASSERT_TRUE_MESSAGE(ready, "T was not served, or the close of S did not disconnect and defer it while async");
    TEST_ASSERT_TRUE_MESSAGE(raced, "the server did not reach the gate, or T's request could not be sent");
    TEST_ASSERT_EQUAL_MESSAGE(200, t_status, "T's request that completes S's request was not answered");
    TEST_ASSERT_TRUE_MESSAGE(s_ld.completed, "T's handler did not complete S's request");
    TEST_ASSERT_TRUE_MESSAGE(s_ld.s_was_deferred, "S was not async and deferred when T's handler completed it");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_ld.complete_err, "S's request could not be completed");
    TEST_ASSERT_EQUAL_MESSAGE(200, n_status, "the new client was not accepted once S was deleted");
    TEST_ASSERT_TRUE_MESSAGE(v_served, "the LRU purge closed V although S was about to be deleted");
}

void app_main(void)
{
    unity_run_menu();
}
