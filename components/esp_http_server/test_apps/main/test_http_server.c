/*
 * SPDX-FileCopyrightText: 2018-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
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

/* This case is about the default mode only. With
 * CONFIG_HTTPD_QUEUE_WORK_BLOCKING the calls it makes, from a task that is not
 * the server task, wait for a slot instead of failing. */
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

/* httpd_ws_send_data() normally queues the send and waits until the server
 * task has done it. On the server task that wait could never end, so there
 * the frame must be sent directly.
 * The second call of this case is a guard. It cannot fail without the fix; it
 * fails if the fix is too broad and sends directly on other tasks as well. */
TEST_CASE("httpd_ws_send_data sends the frame directly on the server task", "[HTTP SERVER][websocket]")
{
    static const uint8_t payload[] = { 'h', 'i' };
    /* Expected wire bytes: FIN|TEXT, unmasked len=2, "hi" */
    static const uint8_t expected[] = { 0x81, 0x02, 'h', 'i' };
    /* The size is the test's choice: the fake server has no lwIP mailbox */
    const UBaseType_t slots = 2;
    struct httpd_data hd = {0};
    struct sock_db session = {0};
    httpd_ws_frame_t frame = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)payload,
        .len = sizeof(payload),
    };

    ws_unit_ctx_init(&hd, &session, NULL, 0);
    /* Free slots but no control socket: an attempt to queue the send takes a
     * slot, fails to send the control message, gives the slot back and
     * returns ESP_FAIL. It cannot block the test. */
    hd.msg_fd = -1;
    hd.ctrl_sock_semaphore = xSemaphoreCreateCounting(slots, slots);
    TEST_ASSERT_NOT_NULL(hd.ctrl_sock_semaphore);
    /* The server was never started, so the test task can stand in for its
     * task: httpd_is_server_task() only compares the caller with this handle */
    hd.hd_td.handle = xTaskGetCurrentTaskHandle();
    esp_err_t direct_ret = httpd_ws_send_data(&hd, session.fd, &frame);
    size_t direct_len = s_ws_sent_len;
    UBaseType_t slots_after_direct = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);

    /* The same task with a different handle stands in for another task: the
     * caller no longer counts as the server task. The send must then be
     * queued, which fails here, and the frame must not be sent. */
    hd.hd_td.handle = NULL;
    esp_err_t queued_ret = httpd_ws_send_data(&hd, session.fd, &frame);
    UBaseType_t slots_after_queued = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);
    vSemaphoreDelete(hd.ctrl_sock_semaphore);
    free(hd.hd_req_aux.resp_hdrs);

    TEST_ASSERT_EQUAL(ESP_OK, direct_ret);
    TEST_ASSERT_EQUAL(sizeof(expected), direct_len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, s_ws_sent, sizeof(expected));
    /* No slot is left taken. This count cannot show that no attempt was made
     * to queue the send, because a failed attempt gives its slot back. ESP_OK
     * and the exact capture above are what exclude such an attempt. */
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

/********* httpd_req_async_handler_complete() on the server task *********
 * The server task is the only consumer of the control queue, so it is the
 * only task that gives a slot of ctrl_sock_semaphore back. If it waits for a
 * slot itself, the server stops for good. Completing an async request ends
 * with a control message, and a URI handler may complete the request that it
 * has just begun, so this call must never wait on the server task. */

#define CTRL_CALL_RETURN_MS     2000    /* Bound for a call that is expected to return */
#define CTRL_CALL_BLOCKED_MS    300     /* How long a call that must wait is watched */

/* A server that was never started, with one session and one request on it,
 * and a helper task that makes one call on that server. The call runs on a
 * task of its own so that a wait for a slot blocks the helper and not the
 * test, which can then report it.
 * The fixture is static so that its lifetime does not depend on the test's
 * stack frame, and because it is large for the stack of the main task, which
 * runs the tests. */
typedef struct ctrl_call_fixture {
    struct httpd_data hd;
    struct sock_db session;
    httpd_req_t req;
    struct httpd_req_aux aux;
    esp_err_t (*call)(struct ctrl_call_fixture *fx);    /* What the helper runs */
    bool on_server_task;        /* The helper counts as the server task of hd */
    TaskHandle_t helper;
    SemaphoreHandle_t done;     /* Given by the helper once the call has returned */
    esp_err_t ret;              /* What the call returned */
    esp_err_t begin_ret;
    bool marked_async;          /* for_async_req as seen between begin and complete */
} ctrl_call_fixture_t;

static ctrl_call_fixture_t s_ctrl_call_fx;

static void ctrl_call_helper_task(void *arg)
{
    ctrl_call_fixture_t *fx = arg;

    if (fx->on_server_task) {
        /* httpd_is_server_task() only compares the caller with this handle */
        fx->hd.hd_td.handle = xTaskGetCurrentTaskHandle();
    }
    fx->ret = fx->call(fx);
    xSemaphoreGive(fx->done);
    /* Wait here to be deleted by ctrl_call_fixture_stop() */
    vTaskSuspend(NULL);
}

/* Sets the fake server up with the given number of free slots and starts the
 * helper task on it */
static void ctrl_call_fixture_start(ctrl_call_fixture_t *fx,
                                    esp_err_t (*call)(ctrl_call_fixture_t *fx),
                                    UBaseType_t free_slots, bool on_server_task)
{
    memset(fx, 0, sizeof(*fx));
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    fx->hd.config = config;
    fx->call = call;
    fx->on_server_task = on_server_task;
    /* No control socket: a control message that is sent fails with ESP_FAIL */
    fx->hd.msg_fd = -1;
    /* The size is the test's choice: the fake server has no lwIP mailbox
     * behind it. With one slot, taking it is all it needs to be full. */
    fx->hd.ctrl_sock_semaphore = xSemaphoreCreateCounting(1, free_slots);
    TEST_ASSERT_NOT_NULL(fx->hd.ctrl_sock_semaphore);
    fx->done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(fx->done);

    build_query_req(&fx->req, &fx->aux, "/async");
    fx->req.handle = &fx->hd;
    fx->aux.sd = &fx->session;
    /* httpd_req_async_handler_begin() copies max_resp_headers entries */
    fx->aux.resp_hdrs = calloc(config.max_resp_headers, sizeof(*fx->aux.resp_hdrs));
    TEST_ASSERT_NOT_NULL(fx->aux.resp_hdrs);

    /* Not ESP_OK, so that a call that never ran cannot pass for a success */
    fx->ret = ESP_ERR_INVALID_STATE;
    fx->begin_ret = ESP_ERR_INVALID_STATE;
    /* Same stack size and priority as a real server task */
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(ctrl_call_helper_task, "fake_httpd", config.stack_size,
                                          fx, config.task_priority, &fx->helper));
}

static bool ctrl_call_returned(ctrl_call_fixture_t *fx, uint32_t wait_ms)
{
    return xSemaphoreTake(fx->done, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

/* Ends the helper task and frees the fixture. `returned` says if the call has
 * returned already. Returns false if the helper could not be brought to its
 * final suspended state; it is deleted in any case.
 * The fixture is meant for calls that can only block on ctrl_sock_semaphore.
 * Both the release step and the final delete rely on that: giving a slot is
 * all that is done to make a blocked call return, and a helper that is
 * deleted while it still waits must not hold anything else. */
static bool ctrl_call_fixture_stop(ctrl_call_fixture_t *fx, bool returned)
{
    if (!returned) {
        /* The call still waits for a slot. Give it one: with no control
         * socket its send fails, it gives the slot back and returns. */
        xSemaphoreGive(fx->hd.ctrl_sock_semaphore);
        returned = ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    }
    /* The helper gives "done" just before it suspends itself. Delete it only
     * once it is suspended, so that it is never deleted while it still runs. */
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

    /* No free slot, and the helper is the server task */
    ctrl_call_fixture_start(fx, async_begin_complete_call, 0, true);
    /* Both are taken before the teardown, which gives a slot to a helper that
     * still waits. A helper released that way must not turn into a pass. */
    bool returned = ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    UBaseType_t free_slots = uxSemaphoreGetCount(fx->hd.ctrl_sock_semaphore);
    bool stopped = ctrl_call_fixture_stop(fx, returned);

    TEST_ASSERT_TRUE_MESSAGE(returned, "async complete waited for a ctrl slot on the server task");
    TEST_ASSERT_TRUE_MESSAGE(stopped, "helper task did not stop");
    TEST_ASSERT_EQUAL(ESP_OK, fx->begin_ret);
    TEST_ASSERT_TRUE(fx->marked_async);
    /* ESP_OK, not the ESP_FAIL of a send to the missing control socket:
     * nothing was sent */
    TEST_ASSERT_EQUAL(ESP_OK, fx->ret);
    /* Still no free slot. With none free a take cannot succeed, so this does
     * not show that no slot was taken. A count of 1 would mean that the call
     * went through the path of a failed send, which gives a slot back. */
    TEST_ASSERT_EQUAL(0, free_slots);
    TEST_ASSERT_FALSE(fx->session.for_async_req);
}

/* Guard: it cannot fail without the fix. It fails if the fix is too broad and
 * skips the control message on the server task even when a slot is free. The
 * message is still needed there: it forces one more loop pass, which handles
 * input that is already buffered for the session. */
TEST_CASE("httpd_req_async_handler_complete sends its ctrl message when a slot is free", "[HTTP SERVER]")
{
    ctrl_call_fixture_t *fx = &s_ctrl_call_fx;

    /* One free slot, and the helper is the server task */
    ctrl_call_fixture_start(fx, async_begin_complete_call, 1, true);
    bool returned = ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    UBaseType_t free_slots = uxSemaphoreGetCount(fx->hd.ctrl_sock_semaphore);
    bool stopped = ctrl_call_fixture_stop(fx, returned);

    TEST_ASSERT_TRUE_MESSAGE(returned, "async complete did not return");
    TEST_ASSERT_TRUE_MESSAGE(stopped, "helper task did not stop");
    TEST_ASSERT_EQUAL(ESP_OK, fx->begin_ret);
    /* The send was attempted: it fails on the missing control socket */
    TEST_ASSERT_EQUAL(ESP_FAIL, fx->ret);
    /* The slot taken for that send was given back */
    TEST_ASSERT_EQUAL(1, free_slots);
    TEST_ASSERT_FALSE(fx->session.for_async_req);
}

/* Guard: it cannot fail without the fix. It fails if the fix is too broad and
 * stops other tasks from waiting as well. A task that is not the server task
 * must still wait for a slot, so that its control message is always sent. */
TEST_CASE("httpd_req_async_handler_complete still waits for a ctrl slot on other tasks", "[HTTP SERVER]")
{
    ctrl_call_fixture_t *fx = &s_ctrl_call_fx;

    /* No free slot, and the helper is not the server task */
    ctrl_call_fixture_start(fx, async_begin_complete_call, 0, false);
    bool returned_early = ctrl_call_returned(fx, CTRL_CALL_BLOCKED_MS);
    /* Give the slot that the call waits for. Its send then fails on the
     * missing control socket and it gives the slot back. */
    xSemaphoreGive(fx->hd.ctrl_sock_semaphore);
    bool returned = returned_early || ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    UBaseType_t free_slots = uxSemaphoreGetCount(fx->hd.ctrl_sock_semaphore);
    bool stopped = ctrl_call_fixture_stop(fx, returned);

    TEST_ASSERT_FALSE_MESSAGE(returned_early, "async complete did not wait for a ctrl slot");
    TEST_ASSERT_TRUE_MESSAGE(returned, "async complete did not return after a slot was given");
    TEST_ASSERT_TRUE_MESSAGE(stopped, "helper task did not stop");
    TEST_ASSERT_EQUAL(ESP_OK, fx->begin_ret);
    TEST_ASSERT_EQUAL(ESP_FAIL, fx->ret);
    TEST_ASSERT_EQUAL(1, free_slots);
    TEST_ASSERT_FALSE(fx->session.for_async_req);
}

static volatile int s_async_full_queued;                /* Work items the handler queued */
static volatile int s_async_full_free_slots;            /* Free slots when complete() was called */
static volatile int s_async_full_pending_len;           /* Buffered input when complete() was called */
static volatile esp_err_t s_async_full_complete_ret;    /* Result of begin, then of complete */

static void ctrl_noop_work(void *arg)
{
    (void)arg;
}

/* Runs on the server task, in a URI handler: queues no-op work until the
 * control queue has no free slot. Returns the number of work items queued. */
static int ctrl_queue_fill(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;
    int queued = 0;

    /* Work is queued only while a slot is free. httpd_queue_work() is never
     * called with a full queue here, so filling the queue does not depend on
     * what that call does then. The server task gives no slot back while it
     * is in the handler, so the loop ends after at most one pass per slot. */
    while (uxSemaphoreGetCount(hd->ctrl_sock_semaphore) > 0) {
        if (httpd_queue_work(req->handle, ctrl_noop_work, NULL) != ESP_OK) {
            break;
        }
        queued++;
    }
    return queued;
}

/* Length of the input that httpd has already read from the socket of the
 * session of `req` and keeps for the next request on it */
static int session_pending_len(httpd_req_t *req)
{
    return (int)((struct httpd_req_aux *)req->aux)->sd->pending_len;
}

/* Runs on the server task: takes every slot of the control queue, then begins
 * and completes an async request, and replies last. */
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

    /* The reply is sent only after complete() has returned. If complete()
     * waits for a slot, the client gets no reply and the test fails. Sent
     * earlier, the reply would arrive even from a server that then hangs. */
    return httpd_resp_sendstr(req, "OK");
}

#define GET_REQUEST(uri)    "GET " uri " HTTP/1.1\r\nHost: localhost\r\n\r\n"

/* Defines `name` as two requests in one buffer: one for `uri`, then one for
 * /alive. They must arrive in the first read of the server, which reads
 * blocks of PARSER_BLOCK_SIZE bytes: the second request is then left in the
 * buffer that httpd keeps for the session. The size check is part of the
 * definition, so that no such buffer can be defined without it. */
#define DEFINE_PIPELINED_WITH_ALIVE(name, uri) \
    static const char name[] = GET_REQUEST(uri) GET_REQUEST("/alive"); \
    _Static_assert(sizeof(name) - 1 <= PARSER_BLOCK_SIZE, \
                   "the pipelined requests must fit in one parser block")

DEFINE_PIPELINED_WITH_ALIVE(s_async_full_requests, "/async_full");
DEFINE_PIPELINED_WITH_ALIVE(s_async_free_requests, "/async_free");

/* The size check cannot show that both requests did arrive in one read, so
 * each case checks at run time what it relies on: while the handler of the
 * first request runs, httpd holds exactly the second one for the session. If
 * that request were still in the socket instead, select() would see it, and
 * the case would pass even on code that leaves buffered input unserved. */
#define PIPELINED_PENDING_LEN   ((int)sizeof(GET_REQUEST("/alive")) - 1)

/* How long the client waits for replies. The test sets it and does not leave
 * it to the client's default, because a reply counts only if it comes within
 * this time: one that is sent when the client has given up is not counted. */
#define CLIENT_RECV_WAIT_MS     2000

/* Sends `requests`, one or more requests in a single buffer, on one new
 * connection. Returns how many 200 responses arrived within
 * CLIENT_RECV_WAIT_MS, or -1 if the client could not connect or send. The
 * response is freed here, so a caller can assert on the count directly. */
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

/* Starts a server with the handler under test at `uri`, and a plain handler
 * at /alive that shows if the server still serves requests */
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
    /* Not a possible length, so that a handler that never ran cannot pass */
    s_async_full_pending_len = -1;
    s_async_full_complete_ret = ESP_FAIL;

    httpd_handle_t hd = start_server_with_handler(8104, ESP_HTTPD_DEF_CTRL_PORT + 23,
                                                  "/async_full", async_full_handler);

    /* Both requests are sent in one buffer on one connection. The handler of
     * the first one completes its async request with no free slot, so it
     * sends no control message. The reply to the second one shows that the
     * same session is served again after that.
     * A request without a reply means that the server task is stuck in the
     * handler. These asserts come before httpd_stop() on purpose, because
     * httpd_stop() would wait for a slot of the same full queue and the test
     * would hang instead of fail. On a failing run the server is therefore
     * left behind until the next reset: its blocked task, the ports 8104 and
     * ESP_HTTPD_DEF_CTRL_PORT + 23, and its sockets. It holds 4 sockets (the
     * listening one, two for control messages and the session), and lwIP has
     * 10 by default. */
    int responses = count_200_responses(8104, s_async_full_requests);
    TEST_ASSERT_EQUAL_MESSAGE(2, responses, "the server did not reply to both requests of the session");
    /* The server still accepts and serves a new connection */
    TEST_ASSERT_EQUAL_MESSAGE(1, count_200_responses(8104, GET_REQUEST("/alive")),
                              "the server did not serve a new connection");
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    /* The handler did complete the request while no slot was free */
    TEST_ASSERT_GREATER_THAN(0, s_async_full_queued);
    TEST_ASSERT_EQUAL(0, s_async_full_free_slots);
    TEST_ASSERT_EQUAL(ESP_OK, s_async_full_complete_ret);
    /* The second request was buffered in httpd then, and not still in the
     * socket where select() sees it: see PIPELINED_PENDING_LEN */
    TEST_ASSERT_EQUAL_MESSAGE(PIPELINED_PENDING_LEN, s_async_full_pending_len,
                              "the second request was not buffered in httpd");
}

static volatile int s_async_free_avail_slots;           /* Free slots when complete() was called */
static volatile int s_async_free_pending_len;           /* Buffered input when complete() was called */
static volatile esp_err_t s_async_free_complete_ret;    /* Result of begin, then of complete */

/* Runs on the server task: begins and completes an async request while the
 * control queue has free slots, and replies last. */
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

/* Guard: it cannot fail without the fix. It fails if the fix is too broad and
 * skips the control message on the server task even when a slot is free.
 * The second request arrives together with the first one and is left in the
 * buffer that httpd keeps for the session, where select() does not see it.
 * The control message of complete() is what makes the server task go round
 * once more and serve it. Without the message the request stays there until
 * something else wakes the server task, here the client that gives up after
 * CLIENT_RECV_WAIT_MS. */
TEST_CASE("Async complete in a URI handler with a free ctrl slot gets buffered input served", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_async_free_avail_slots = -1;
    /* Not a possible length, so that a handler that never ran cannot pass */
    s_async_free_pending_len = -1;
    s_async_free_complete_ret = ESP_FAIL;

    httpd_handle_t hd = start_server_with_handler(8105, ESP_HTTPD_DEF_CTRL_PORT + 24,
                                                  "/async_free", async_free_handler);

    int responses = count_200_responses(8105, s_async_free_requests);
    /* No version of this handler leaves the server task waiting, so the
     * server can be stopped before the asserts and a failing run leaves
     * nothing behind */
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    TEST_ASSERT_EQUAL_MESSAGE(2, responses, "the buffered request was not served in time");
    TEST_ASSERT_GREATER_THAN(0, s_async_free_avail_slots);
    TEST_ASSERT_EQUAL(ESP_OK, s_async_free_complete_ret);
    /* The second request was buffered in httpd then, and not still in the
     * socket where select() sees it: see PIPELINED_PENDING_LEN */
    TEST_ASSERT_EQUAL_MESSAGE(PIPELINED_PENDING_LEN, s_async_free_pending_len,
                              "the second request was not buffered in httpd");
}

/********* httpd_stop() on the server task *********
 * httpd_stop() waits until the server task has stopped, so on the server task
 * of the server that is being stopped it would wait for itself. The call must
 * be refused there, before anything is taken, sent or freed. */

/* A passing run prints two "E (...) httpd:" lines, one for each call below:
 * the refusal, and the shutdown message that could not be sent. Both are
 * expected. */
TEST_CASE("httpd_stop is refused on the server task", "[HTTP SERVER]")
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* The size is the test's choice: the fake server has no lwIP mailbox */
    const UBaseType_t slots = 2;
    struct httpd_data hd = {0};

    hd.config = config;
    /* Free slots but no control socket: a call that is not refused takes a
     * slot, fails to send the shutdown message, gives the slot back and
     * returns ESP_FAIL. It gets neither to the wait for the server task nor
     * to freeing the server, so it cannot block or corrupt the test. */
    hd.msg_fd = -1;
    hd.ctrl_sock_semaphore = xSemaphoreCreateCounting(slots, slots);
    TEST_ASSERT_NOT_NULL(hd.ctrl_sock_semaphore);

    /* The server was never started, so the test task can stand in for its
     * task: httpd_is_server_task() only compares the caller with this handle */
    hd.hd_td.handle = xTaskGetCurrentTaskHandle();
    esp_err_t on_server_task = httpd_stop(&hd);
    UBaseType_t slots_after_refusal = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);

    /* The same task with a different handle stands in for another task: the
     * caller no longer counts as the server task. Such a call is not refused:
     * it goes on to the send, which fails here. */
    hd.hd_td.handle = NULL;
    esp_err_t with_other_handle = httpd_stop(&hd);
    UBaseType_t slots_after_send = uxSemaphoreGetCount(hd.ctrl_sock_semaphore);
    vSemaphoreDelete(hd.ctrl_sock_semaphore);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, on_server_task);
    TEST_ASSERT_EQUAL(slots, slots_after_refusal);
    TEST_ASSERT_EQUAL(ESP_FAIL, with_other_handle);
    TEST_ASSERT_EQUAL(slots, slots_after_send);
}

/********* httpd_queue_work() on the server task *********
 * With CONFIG_HTTPD_QUEUE_WORK_BLOCKING enabled, httpd_queue_work() waits for
 * a free slot of ctrl_sock_semaphore. Only the server task gives slots back,
 * so on that task the call must fail fast instead, as it does on every task
 * in the default mode. */

static esp_err_t queue_work_call(ctrl_call_fixture_t *fx)
{
    return httpd_queue_work(&fx->hd, ctrl_noop_work, NULL);
}

/* This case is built in both configurations of the test app, because the
 * claim holds in both. Only the blocking one can fail without the fix: in the
 * default mode the call does not wait on any task. */
TEST_CASE("httpd_queue_work never waits for a ctrl slot on the server task", "[HTTP SERVER]")
{
    ctrl_call_fixture_t *fx = &s_ctrl_call_fx;

    /* No free slot, and the helper is the server task */
    ctrl_call_fixture_start(fx, queue_work_call, 0, true);
    /* Both are taken before the teardown, which gives a slot to a helper that
     * still waits. A helper released that way returns ESP_FAIL as well (its
     * send fails), so only the timeout tells the two apart. */
    bool returned = ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    UBaseType_t free_slots = uxSemaphoreGetCount(fx->hd.ctrl_sock_semaphore);
    bool stopped = ctrl_call_fixture_stop(fx, returned);

    TEST_ASSERT_TRUE_MESSAGE(returned, "httpd_queue_work waited for a ctrl slot on the server task");
    TEST_ASSERT_TRUE_MESSAGE(stopped, "helper task did not stop");
    TEST_ASSERT_EQUAL(ESP_FAIL, fx->ret);
    /* Still no free slot. A count of 1 would mean that the call went through
     * the path of a failed send, which gives a slot back. */
    TEST_ASSERT_EQUAL(0, free_slots);
}

#if CONFIG_HTTPD_QUEUE_WORK_BLOCKING
/* Guard: it cannot fail without the fix. It fails if the fix is too broad and
 * stops other tasks from waiting as well: in blocking mode a task that is not
 * the server task must still wait until a slot is free. */
TEST_CASE("httpd_queue_work still waits for a ctrl slot on other tasks in blocking mode", "[HTTP SERVER]")
{
    ctrl_call_fixture_t *fx = &s_ctrl_call_fx;

    /* No free slot, and the helper is not the server task */
    ctrl_call_fixture_start(fx, queue_work_call, 0, false);
    bool returned_early = ctrl_call_returned(fx, CTRL_CALL_BLOCKED_MS);
    /* Give the slot that the call waits for. Its send then fails on the
     * missing control socket and it gives the slot back. */
    xSemaphoreGive(fx->hd.ctrl_sock_semaphore);
    bool returned = returned_early || ctrl_call_returned(fx, CTRL_CALL_RETURN_MS);
    UBaseType_t free_slots = uxSemaphoreGetCount(fx->hd.ctrl_sock_semaphore);
    bool stopped = ctrl_call_fixture_stop(fx, returned);

    TEST_ASSERT_FALSE_MESSAGE(returned_early, "httpd_queue_work did not wait for a ctrl slot");
    TEST_ASSERT_TRUE_MESSAGE(returned, "httpd_queue_work did not return after a slot was given");
    TEST_ASSERT_TRUE_MESSAGE(stopped, "helper task did not stop");
    TEST_ASSERT_EQUAL(ESP_FAIL, fx->ret);
    TEST_ASSERT_EQUAL(1, free_slots);
}
#endif /* CONFIG_HTTPD_QUEUE_WORK_BLOCKING */

static volatile int s_work_full_free_slots;     /* Free slots before the extra call */
static volatile esp_err_t s_work_full_ret;      /* Result of the extra call */

/* Runs on the server task: takes every slot of the control queue, then queues
 * work once more, and replies last. */
static esp_err_t work_full_handler(httpd_req_t *req)
{
    struct httpd_data *hd = (struct httpd_data *)req->handle;

    ctrl_queue_fill(req);
    s_work_full_free_slots = (int)uxSemaphoreGetCount(hd->ctrl_sock_semaphore);
    s_work_full_ret = httpd_queue_work(req->handle, ctrl_noop_work, NULL);

    /* The reply is sent only after the extra call has returned. If that call
     * waits for a slot, the client gets no reply and the test fails. */
    return httpd_resp_sendstr(req, "OK");
}

/* This case is built in both configurations of the test app, because the
 * claim holds in both. Only the blocking one can fail without the fix: in the
 * default mode the extra call fails fast on any task. */
TEST_CASE("httpd_queue_work in a URI handler with a full ctrl queue fails fast and keeps the server running", "[HTTP SERVER]")
{
    test_case_uses_tcpip();
    s_work_full_free_slots = -1;
    /* Not ESP_FAIL, so that a handler that never ran cannot pass */
    s_work_full_ret = ESP_OK;

    httpd_handle_t hd = start_server_with_handler(8106, ESP_HTTPD_DEF_CTRL_PORT + 25,
                                                  "/work_full", work_full_handler);

    /* A request without a reply means that the server task is stuck in the
     * handler. These asserts come before httpd_stop() on purpose, because
     * httpd_stop() would wait for a slot of the same full queue and the test
     * would hang instead of fail. On a failing run the server is therefore
     * left behind until the next reset: its blocked task, the ports 8106 and
     * ESP_HTTPD_DEF_CTRL_PORT + 25, and its sockets. It holds 4 sockets (the
     * listening one, two for control messages and the session), and lwIP has
     * 10 by default. */
    TEST_ASSERT_EQUAL_MESSAGE(1, count_200_responses(8106, GET_REQUEST("/work_full")),
                              "the server did not reply to the request");
    /* The server still accepts and serves a new connection */
    TEST_ASSERT_EQUAL_MESSAGE(1, count_200_responses(8106, GET_REQUEST("/alive")),
                              "the server did not serve a new connection");
    TEST_ASSERT_EQUAL(ESP_OK, httpd_stop(hd));

    /* The handler did make the extra call while no slot was free */
    TEST_ASSERT_EQUAL(0, s_work_full_free_slots);
    TEST_ASSERT_EQUAL(ESP_FAIL, s_work_full_ret);
}

void app_main(void)
{
    unity_run_menu();
}
