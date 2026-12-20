/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "unity.h"

#include "mock_http_server_client.h"

static const char *TAG = "mock_srv_client";

/* -----------------------------------------------------------------------
 * Internal helpers
 * --------------------------------------------------------------------- */

/**
 * Parse the HTTP status code from the beginning of a raw response buffer.
 * Expects "HTTP/1.x NNN ..." format.  Returns -1 on any parse failure.
 */
static int parse_status_code(const char *data, size_t len)
{
    /* Minimum: "HTTP/1.1 200 " = 13 chars */
    if (len < 13) {
        return -1;
    }
    /* Find the first space (end of "HTTP/1.x") */
    const char *p = memchr(data, ' ', len < 16 ? len : 16);
    if (!p) {
        return -1;
    }
    p++; /* point at status code digits */
    if ((size_t)(p - data) + 3 > len) {
        return -1;
    }
    int code = 0;
    for (int i = 0; i < 3; i++) {
        if (p[i] < '0' || p[i] > '9') {
            return -1;
        }
        code = code * 10 + (p[i] - '0');
    }
    /* Sanity: valid HTTP status codes are 100–599 */
    if (code < 100 || code > 599) {
        return -1;
    }
    return code;
}

static int connect_loopback(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket() failed: errno=%d", errno);
        return -1;
    }

    struct sockaddr_in addr = {
        .sin_family      = AF_INET,
        .sin_port        = htons(port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "connect() to 127.0.0.1:%u failed: errno=%d", port, errno);
        close(fd);
        return -1;
    }
    ESP_LOGD(TAG, "connected to 127.0.0.1:%u", port);
    return fd;
}

/* Store the time left until @p deadline in @p remaining. False once it passed. */
static bool time_left(const struct timeval *deadline, struct timeval *remaining)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    remaining->tv_sec  = deadline->tv_sec  - now.tv_sec;
    remaining->tv_usec = deadline->tv_usec - now.tv_usec;
    if (remaining->tv_usec < 0) {
        remaining->tv_sec--;
        remaining->tv_usec += 1000000;
    }
    return remaining->tv_sec >= 0;
}

/* Wait for @p fd to be readable, then read once into @p resp. Returns the recv()
 * result, -1 on a timeout or an error, or -2 to retry (EINTR/EAGAIN). */
static int recv_once(int fd, mock_server_response_t *resp, struct timeval *remaining)
{
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(fd, &read_fds);
    int ready = select(fd + 1, &read_fds, NULL, NULL, remaining);
    if (ready < 0) {
        if (errno == EINTR) {
            return -2;
        }
        ESP_LOGE(TAG, "select() error: errno=%d", errno);
        return -1;
    }
    if (ready == 0) {
        ESP_LOGD(TAG, "recv deadline elapsed after %zu bytes", resp->len);
        return -1;
    }
    int n = recv(fd, resp->data + resp->len, sizeof(resp->data) - 1 - resp->len, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
        return -2;
    }
    if (n < 0) {
        ESP_LOGE(TAG, "recv() error after %zu bytes: errno=%d", resp->len, errno);
    } else if (n == 0) {
        ESP_LOGD(TAG, "server closed connection after %zu bytes", resp->len);
    }
    return n;
}

/* Read into zeroed @p resp until close, full, timeout or (@p stop_at_headers) end of headers */
static void recv_response(int fd, mock_server_response_t *resp, int timeout_ms, bool stop_at_headers)
{
    /* Absolute deadline, so that EINTR retries don't reset the clock. */
    struct timeval deadline;
    gettimeofday(&deadline, NULL);
    deadline.tv_sec  += timeout_ms / 1000;
    deadline.tv_usec += (timeout_ms % 1000) * 1000;
    if (deadline.tv_usec >= 1000000) {
        deadline.tv_sec++;
        deadline.tv_usec -= 1000000;
    }

    struct timeval remaining;
    while (resp->len < sizeof(resp->data) - 1 && time_left(&deadline, &remaining)) {
        int n = recv_once(fd, resp, &remaining);
        if (n == -2) {
            continue;
        }
        if (n <= 0) {
            resp->server_closed = (n == 0);
            break;
        }
        resp->len += (size_t)n;
        resp->data[resp->len] = '\0';
        if (stop_at_headers && strstr(resp->data, "\r\n\r\n")) {
            break;
        }
    }

    if (resp->len > 0) {
        resp->status_code = parse_status_code(resp->data, resp->len);
        ESP_LOGD(TAG, "response: status=%d, len=%zu", resp->status_code, resp->len);
    } else {
        ESP_LOGW(TAG, "no response received from server");
    }
}

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

mock_server_response_t *mock_server_send_request(uint16_t port,
                                                   const mock_server_request_t *req)
{
    mock_server_response_t *resp = calloc(1, sizeof(*resp));
    if (!resp) {
        ESP_LOGE(TAG, "calloc() failed");
        return NULL;
    }
    resp->status_code = -1;

    /* ---- Create socket and connect ---- */
    int fd = connect_loopback(port);
    if (fd < 0) {
        free(resp);
        return NULL;
    }

    /* ---- Send the scripted request ---- */
    size_t total_len = req->len ? req->len : strlen(req->data);
    size_t sent      = 0;

    /* How many bytes to send in each write() call */
    int max_per_write = (req->max_bytes_per_write > 0)
                        ? req->max_bytes_per_write
                        : (int)total_len;

    /* After how many sent bytes to stop writing.
     * 0 or negative = send everything (zero is the zero-init default for
     * unset struct fields, so it must mean "no early close"). */
    int close_after = req->close_after_bytes;

    while (sent < total_len) {
        /* Honour early-close limit */
        if (close_after > 0 && (int)sent >= close_after) {
            break;
        }

        int chunk = max_per_write;
        /* Don't exceed the early-close byte count */
        if (close_after > 0 && (int)(sent + chunk) > close_after) {
            chunk = close_after - (int)sent;
        }
        /* Don't exceed total length */
        if ((size_t)chunk > total_len - sent) {
            chunk = (int)(total_len - sent);
        }

        int n = send(fd, req->data + sent, (size_t)chunk, 0);
        if (n <= 0) {
            ESP_LOGE(TAG, "send() failed after %zu bytes: errno=%d", sent, errno);
            close(fd);
            free(resp);
            return NULL;
        }
        sent += (size_t)n;
        ESP_LOGD(TAG, "sent %d bytes (%zu/%zu total)", n, sent, total_len);

        if (req->write_delay_ms > 0 && sent < total_len) {
            vTaskDelay(pdMS_TO_TICKS(req->write_delay_ms));
        }
    }

    /* Signal end-of-request to the server if we stopped sending early */
    if (close_after > 0) {
        shutdown(fd, SHUT_WR);
        ESP_LOGD(TAG, "shutdown(SHUT_WR) after %zu bytes", sent);
    }

    /* ---- Read the response ---- */
    int timeout_ms = (req->recv_timeout_ms > 0) ? req->recv_timeout_ms : 2000;
    recv_response(fd, resp, timeout_ms, false);

    close(fd);
    return resp;
}

void mock_server_response_free(mock_server_response_t *resp)
{
    free(resp);
}

void mock_server_assert_status(const mock_server_response_t *resp, int expected_status)
{
    if (resp->len == 0) {
        TEST_FAIL_MESSAGE("mock_server: no response received from server");
        return;
    }
    if (resp->status_code == -1) {
        /* Print the raw response to help diagnose the issue */
        ESP_LOGE(TAG, "unparsable response (%zu bytes): %.80s", resp->len, resp->data);
        TEST_FAIL_MESSAGE("mock_server: server response is not a valid HTTP status line");
        return;
    }
    TEST_ASSERT_EQUAL_MESSAGE(expected_status, resp->status_code,
                              "HTTP status code mismatch");
}

int mock_server_connect(uint16_t port)
{
    return connect_loopback(port);
}

esp_err_t mock_server_send_raw(int fd, const void *data, size_t len)
{
    if (fd < 0 || (data == NULL && len > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t sent = 0;
    while (sent < len) {
        int n = send(fd, (const char *)data + sent, len - sent, 0);
        if (n <= 0) {
            ESP_LOGE(TAG, "send() failed after %zu bytes: errno=%d", sent, errno);
            return ESP_FAIL;
        }
        sent += (size_t)n;
    }
    return ESP_OK;
}

mock_server_response_t *mock_server_recv_headers(int fd, int timeout_ms)
{
    if (fd < 0) {
        return NULL;
    }
    mock_server_response_t *resp = calloc(1, sizeof(*resp));
    if (!resp) {
        ESP_LOGE(TAG, "calloc() failed");
        return NULL;
    }
    resp->status_code = -1;
    recv_response(fd, resp, (timeout_ms > 0) ? timeout_ms : 2000, true);
    return resp;
}
