/*
 * SPDX-FileCopyrightText: 2018-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <inttypes.h>
#include <sys/socket.h>
#include <sys/param.h>
#include <errno.h>
#include <esp_log.h>
#include <esp_err.h>
#include <assert.h>
#include <netinet/tcp.h>
#include <net/if.h>

#include <esp_http_server.h>
#include "esp_httpd_priv.h"
#include "ctrl_sock.h"
#if CONFIG_HTTPD_QUEUE_WORK_BLOCKING
#include "freertos/semphr.h"
#endif

#if defined(CONFIG_LWIP_MAX_SOCKETS)
#define HTTPD_MAX_SOCKETS CONFIG_LWIP_MAX_SOCKETS
#else
/* LwIP component is not included into the build, use a default value */
#define HTTPD_MAX_SOCKETS 15
#endif

static const int DEFAULT_KEEP_ALIVE_IDLE = 5;
static const int DEFAULT_KEEP_ALIVE_INTERVAL= 5;
static const int DEFAULT_KEEP_ALIVE_COUNT= 3;

typedef struct {
    fd_set *fdset;
    struct httpd_data *hd;
} process_session_context_t;

static const char *TAG = "httpd";

#ifdef CONFIG_HTTPD_ENABLE_EVENTS
ESP_EVENT_DEFINE_BASE(ESP_HTTP_SERVER_EVENT);

void esp_http_server_dispatch_event(int32_t event_id, const void* event_data, size_t event_data_size)
{
    esp_err_t err = esp_event_post(ESP_HTTP_SERVER_EVENT, event_id, event_data, event_data_size, ESP_HTTP_SERVER_EVENT_POST_TIMEOUT);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to post esp_http_server event: %s", esp_err_to_name(err));
    }
}
#endif // CONFIG_HTTPD_ENABLE_EVENTS

static esp_err_t httpd_accept_conn(struct httpd_data *hd)
{
    /* If no space is available for new session, close the least recently used one */
    if (hd->config.lru_purge_enable == true) {
        if (!httpd_is_sess_available(hd)) {
            /* The close runs later, so the connection waits in the listen
             * backlog and this accept is retried each pass until a slot frees */
            return httpd_sess_close_lru(hd);
        }
    }

    struct sockaddr_storage addr_from;
    socklen_t addr_from_len = sizeof(addr_from);

    int new_fd = accept(hd->listen_fd, (struct sockaddr *)&addr_from, &addr_from_len);
    if (new_fd < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in accept (%d)"), errno);
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, LOG_FMT("newfd = %d"), new_fd);

    struct timeval tv;
    /* Set recv timeout of this fd as per config */
    tv.tv_sec = hd->config.recv_wait_timeout;
    tv.tv_usec = 0;
    if (setsockopt(new_fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv)) < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in setsockopt SO_RCVTIMEO (%d)"), errno);
        goto exit;
    }

    /* Set send timeout of this fd as per config */
    tv.tv_sec = hd->config.send_wait_timeout;
    tv.tv_usec = 0;
    if (setsockopt(new_fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv)) < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in setsockopt SO_SNDTIMEO (%d)"), errno);
        goto exit;
    }

    if (hd->config.keep_alive_enable) {
        int keep_alive_enable = 1;
        int keep_alive_idle = hd->config.keep_alive_idle ? hd->config.keep_alive_idle : DEFAULT_KEEP_ALIVE_IDLE;
        int keep_alive_interval = hd->config.keep_alive_interval ? hd->config.keep_alive_interval : DEFAULT_KEEP_ALIVE_INTERVAL;
        int keep_alive_count = hd->config.keep_alive_count ? hd->config.keep_alive_count : DEFAULT_KEEP_ALIVE_COUNT;
        ESP_LOGD(TAG, "Enable TCP keep alive. idle: %d, interval: %d, count: %d", keep_alive_idle, keep_alive_interval, keep_alive_count);

        if (setsockopt(new_fd, SOL_SOCKET, SO_KEEPALIVE, &keep_alive_enable, sizeof(keep_alive_enable)) < 0) {
            ESP_LOGE(TAG, LOG_FMT("error in setsockopt SO_KEEPALIVE (%d)"), errno);
            goto exit;
        }
#ifndef __APPLE__
        if (setsockopt(new_fd, IPPROTO_TCP, TCP_KEEPIDLE, &keep_alive_idle, sizeof(keep_alive_idle)) < 0) {
            ESP_LOGE(TAG, LOG_FMT("error in setsockopt TCP_KEEPIDLE (%d)"), errno);
            goto exit;
        }
        if (setsockopt(new_fd, IPPROTO_TCP, TCP_KEEPINTVL, &keep_alive_interval, sizeof(keep_alive_interval)) < 0) {
            ESP_LOGE(TAG, LOG_FMT("error in setsockopt TCP_KEEPINTVL (%d)"), errno);
            goto exit;
        }
        if (setsockopt(new_fd, IPPROTO_TCP, TCP_KEEPCNT, &keep_alive_count, sizeof(keep_alive_count)) < 0) {
            ESP_LOGE(TAG, LOG_FMT("error in setsockopt TCP_KEEPCNT (%d)"), errno);
            goto exit;
        }
#else // __APPLE__
        if (setsockopt(new_fd, IPPROTO_TCP, TCP_KEEPALIVE, &keep_alive_idle, sizeof(keep_alive_idle)) < 0) {
            ESP_LOGE(TAG, LOG_FMT("error in setsockopt TCP_KEEPALIVE (%d)"), errno);
            goto exit;
        }
#endif // __APPLE__
    }
    if (ESP_OK != httpd_sess_new(hd, new_fd)) {
        ESP_LOGE(TAG, LOG_FMT("session creation failed"));
        // Once we pass the fd to a new session, it is responsible for closing it
        return ESP_FAIL;
    }
    ESP_LOGD(TAG, LOG_FMT("complete"));
    hd->http_server_state = HTTP_SERVER_EVENT_ON_CONNECTED;
    esp_http_server_dispatch_event(HTTP_SERVER_EVENT_ON_CONNECTED, &new_fd, sizeof(int));
    return ESP_OK;
exit:
    close(new_fd);
    return ESP_FAIL;
}

/* Send @p msg with a slot the caller holds; the slot is given back if the send fails */
static esp_err_t httpd_ctrl_send_held(struct httpd_data *hd, struct httpd_ctrl_data *msg)
{
    if (cs_send_to_ctrl_sock(hd->msg_fd, hd->config.ctrl_port, msg, sizeof(*msg)) < 0) {
        xSemaphoreGive(hd->ctrl_sock_semaphore);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t httpd_ctrl_send(struct httpd_data *hd, struct httpd_ctrl_data *msg, TickType_t wait)
{
    /* The server task drains the control queue, so it must never wait for a slot */
    if (httpd_is_server_task(hd)) {
        wait = 0;
    }
    if (xSemaphoreTake(hd->ctrl_sock_semaphore, wait) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return httpd_ctrl_send_held(hd, msg);
}

void httpd_ctrl_close_sent(struct httpd_data *hd, struct sock_db *session, esp_err_t err)
{
    if (err == ESP_OK) {
        session->close_queued = true;
        session->close_sent_at = hd->ctrl_consumed;
    } else if (err == ESP_FAIL) {
        ESP_LOGW(TAG, LOG_FMT("failed to queue close for fd %d"), session->fd);
    }
}

/* Server task only. Hand the slot of a consumed message to a requested close that has no
 * message yet, else give it back. Giving it back and taking it again would let a waiting
 * higher-priority producer take it. Not while stopping: all sessions are closed then. */
static void httpd_ctrl_slot_release(struct httpd_data *hd)
{
    struct sock_db *session = NULL;
    if (hd->hd_td.status != THREAD_STOPPING) {
        session = httpd_sess_get_close_requested(hd);
    }
    if (!session) {
        xSemaphoreGive(hd->ctrl_sock_semaphore);
        return;
    }
    struct httpd_ctrl_data msg = httpd_sess_close_msg(session, session->fd);
    httpd_ctrl_close_sent(hd, session, httpd_ctrl_send_held(hd, &msg));
}

/* Server task only, called when every slot reads free: a session still marked close_queued
 * then most likely lost its close (an unbalanced give after a failed recv() lets lwIP drop
 * one). Unmark it so that its close is sent again; a duplicate is harmless. */
static void httpd_ctrl_repair_lost_closes(struct httpd_data *hd)
{
    for (int i = 0; i < hd->config.max_open_sockets; i++) {
        struct sock_db *session = &hd->hd_sd[i];
        if (session->fd != -1 && session->close_queued) {
            ESP_LOGW(TAG, LOG_FMT("queued close (id %" PRIu32 ") was lost, queueing it again"), session->sess_id);
            session->close_queued = false;
        }
    }
}

/* Server task only. Before select(), queue the requested closes that have no message yet,
 * while slots are free, so that the task does not sleep on a close nobody will send. With
 * no slot free, each held slot's message wakes the loop and hands its slot to a close. */
static void httpd_ctrl_queue_close_before_select(struct httpd_data *hd)
{
    if (uxSemaphoreGetCount(hd->ctrl_sock_semaphore) == CONFIG_LWIP_UDP_RECVMBOX_SIZE) {
        httpd_ctrl_repair_lost_closes(hd);
    }
    struct sock_db *session;
    while ((session = httpd_sess_get_close_requested(hd)) != NULL) {
        struct httpd_ctrl_data msg = httpd_sess_close_msg(session, session->fd);
        httpd_ctrl_close_sent(hd, session, httpd_ctrl_send(hd, &msg, 0));
        if (!session->close_queued) {
            return;
        }
    }
}

/* Server task only. Close each session whose queued close lwIP dropped. Datagrams are
 * read in order and each holds a slot until read, so once more than RECVMBOX_SIZE were
 * read since the close was sent, it is taken for lost and the work queued before it has run.
 * On an idle server the count does not move, so the close waits for other control messages
 * (IDF-16858). */
static void httpd_close_dropped(struct httpd_data *hd)
{
    for (int i = 0; i < hd->config.max_open_sockets; i++) {
        struct sock_db *session = &hd->hd_sd[i];
        uint32_t read_since = hd->ctrl_consumed - session->close_sent_at;
        if (session->fd == -1 || !session->close_queued || read_since <= CONFIG_LWIP_UDP_RECVMBOX_SIZE) {
            continue;
        }
        ESP_LOGW(TAG, LOG_FMT("close of fd %d (id %" PRIu32 ") not consumed after %" PRIu32
                              " control messages; closing it now"), session->fd, session->sess_id, read_since);
        /* Run the close as its message would have */
        httpd_sess_close_by_id(hd, session, session->sess_id, session->fd);
    }
}

esp_err_t httpd_queue_work(httpd_handle_t handle, httpd_work_fn_t work, void *arg)
{
    if (handle == NULL || work == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    struct httpd_data *hd = (struct httpd_data *) handle;
    struct httpd_ctrl_data msg = {
        .hc_msg = HTTPD_CTRL_WORK,
        .hc_work = work,
        .hc_work_arg = arg,
    };

    /* In blocking mode the caller waits for a slot; in the default non-blocking
     * mode we fail fast so the caller knows the work was not queued. The server
     * task is the only consumer of the control queue, so httpd_ctrl_send() never
     * lets it wait for a slot: calls made on it (from a URI handler, a work
     * function or the server's own session-close path) fail fast too. */
    esp_err_t err = httpd_ctrl_send(hd, &msg, HTTPD_CTRL_QUEUE_WAIT);
    if (err == ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, LOG_FMT("ctrl socket queue full, work not queued"));
    } else if (err != ESP_OK) {
        ESP_LOGW(TAG, LOG_FMT("failed to queue work"));
    }
    return (err == ESP_OK) ? ESP_OK : ESP_FAIL;
}

esp_err_t httpd_get_client_list(httpd_handle_t handle, size_t *fds, int *client_fds)
{
    struct httpd_data *hd = (struct httpd_data *) handle;
    if (hd == NULL || fds == NULL || *fds == 0 || client_fds == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t max_fds = *fds;
    *fds = 0;
    for (int i = 0; i < hd->config.max_open_sockets; ++i) {
        if (hd->hd_sd[i].fd != -1) {
            if (*fds < max_fds) {
                client_fds[(*fds)++] = hd->hd_sd[i].fd;
            } else {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    return ESP_OK;
}

void *httpd_get_global_user_ctx(httpd_handle_t handle)
{
    return ((struct httpd_data *)handle)->config.global_user_ctx;
}

void *httpd_get_global_transport_ctx(httpd_handle_t handle)
{
    return ((struct httpd_data *)handle)->config.global_transport_ctx;
}


static void httpd_process_ctrl_msg(struct httpd_data *hd)
{
    struct httpd_ctrl_data msg;
    int ret = recv(hd->ctrl_fd, &msg, sizeof(msg), 0);
    /* Count every datagram read, whatever it holds (httpd_close_dropped()) */
    if (ret >= 0) {
        hd->ctrl_consumed++;
    }
    if (ret <= 0) {
        if (ret < 0) {
            ESP_LOGW(TAG, LOG_FMT("error in recv (%d)"), errno);
            /* No packet was actually consumed from the mbox here, so this give
             * is unbalanced. It's tolerated because the counting semaphore is
             * capped at its max — excess gives become no-ops. Spurious recv
             * errors after select() are rare in practice. */
        } else {
            /* No httpd sender sends an empty datagram, so it took no slot. Give one
             * back anyway: a message of ours may have been dropped while it filled the mailbox. */
            ESP_LOGW(TAG, LOG_FMT("empty datagram read"));
        }
        xSemaphoreGive(hd->ctrl_sock_semaphore);
        return;
    }
    if (ret != sizeof(msg)) {
        ESP_LOGW(TAG, LOG_FMT("incomplete msg"));
        xSemaphoreGive(hd->ctrl_sock_semaphore);
        return;
    }

    switch (msg.hc_msg) {
    case HTTPD_CTRL_WORK:
        if (msg.hc_work) {
            ESP_LOGD(TAG, LOG_FMT("work"));
            (*msg.hc_work)(msg.hc_work_arg);
        }
        break;
    case HTTPD_CTRL_SHUTDOWN:
        ESP_LOGD(TAG, LOG_FMT("shutdown"));
        hd->hd_td.status = THREAD_STOPPING;
        break;
    case HTTPD_CTRL_CLOSE_SESSION:
        ESP_LOGD(TAG, LOG_FMT("close session"));
        httpd_sess_close_by_id(hd, msg.hc_work_arg, msg.hc_sess_id, msg.hc_fd);
        break;
    default:
        break;
    }
    httpd_ctrl_slot_release(hd);
}

/* Bounds what httpd_discard_pending() reads in one pass: 1 KB */
#define HTTPD_DISCARD_BUF_LEN   128
#define HTTPD_DISCARD_READS     8

/* Read and drop what waits on @p fd, at most HTTPD_DISCARD_READS times per pass. Reads
 * the raw socket, not recv_fn: a TLS read could wait for the rest of a record.
 * Returns false once the peer is gone (EOF or a hard error). */
static bool httpd_discard_pending(int fd)
{
    char buf[HTTPD_DISCARD_BUF_LEN];
    for (int i = 0; i < HTTPD_DISCARD_READS; i++) {
        int ret = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (ret > 0) {
            continue;
        }
        if (ret < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            return true;
        }
        ESP_LOGD(TAG, LOG_FMT("peer of fd %d left (errno %d) while its close was pending"),
                 fd, ret < 0 ? errno : 0);
        return false;
    }
    return true;
}

/* Drop the input of a readable session whose close was requested, so that select() does
 * not spin, and delete it once its peer left, as a served session is. */
static void httpd_discard_closing_input(struct httpd_data *hd, struct sock_db *session)
{
    if (httpd_discard_pending(session->fd)) {
        return;
    }
#ifdef CONFIG_HTTPD_WS_SUPPORT
    /* A WebSocket session is kept until its close runs: the work queued before the close
     * may still send by fd. Its EOF would make select() spin, so it leaves the set. */
    if (session->ws_handshake_done || session->ws_close) {
        session->close_peer_gone = true;
        return;
    }
#endif
    httpd_sess_delete(hd, session);
}

// Called for each session from httpd_server
static int httpd_process_session(struct sock_db *session, void *context)
{
    if ((!session) || (!context)) {
        return 0;
    }

    if (session->fd < 0) {
        return 1;
    }

    // session is busy in an async task, do not process here.
    if (session->for_async_req) {
        return 1;
    }

    process_session_context_t *ctx = (process_session_context_t *)context;

    /* The async request that deferred this close has completed */
    if (session->close_deferred) {
        httpd_sess_delete(ctx->hd, session);
        return 1;
    }

    /* Not served while its requested close is pending. Checked after close_deferred, so a
     * deferred session whose request completed is deleted above instead of waiting for its close. */
    if (session->close_requested) {
        if (FD_ISSET(session->fd, ctx->fdset)) {
            httpd_discard_closing_input(ctx->hd, session);
        }
        return 1;
    }

    int fd = session->fd;

    if (FD_ISSET(fd, ctx->fdset) || httpd_sess_pending(ctx->hd, session)) {
        ESP_LOGD(TAG, LOG_FMT("processing socket %d"), fd);
        if (httpd_sess_process(ctx->hd, session) != ESP_OK) {
            if (httpd_sess_close_or_defer(ctx->hd, session)) {
                ESP_LOGW(TAG, LOG_FMT("handler failed after httpd_req_async_handler_begin(), "
                                      "closing fd %d after httpd_req_async_handler_complete()"), fd);
            }
        }
    }
    return 1;
}

typedef struct {
    struct httpd_data *hd;
    bool found;
} find_pending_context_t;

/* Finds a session with input that is already off its socket: left over from the block that
 * ended the previous request, or decrypted by TLS. */
static int httpd_find_pending_session(struct sock_db *session, void *context)
{
    find_pending_context_t *ctx = (find_pending_context_t *)context;

    /* Their buffered input is not read now, so the server task could spin on it */
    if (session->fd < 0 || session->for_async_req || session->close_requested) {
        return 1;
    }
#ifdef CONFIG_HTTPD_WS_SUPPORT
    /* It is closing, and serving it closes the connection. That is left to the next event,
     * such as the peer's Close frame. */
    if (session->ws_close) {
        return 1;
    }
#endif
    ctx->found = httpd_sess_pending(ctx->hd, session);
    return ctx->found ? 0 : 1;
}

/* Manage in-coming connection or data requests */
static esp_err_t httpd_server(struct httpd_data *hd)
{
    httpd_close_dropped(hd);
    httpd_ctrl_queue_close_before_select(hd);

    fd_set read_set;
    FD_ZERO(&read_set);
    if (hd->config.lru_purge_enable || httpd_is_sess_available(hd)) {
        /* Only listen for new connections if server has capacity to
         * handle more (or when LRU purge is enabled, in which case
         * older connections will be closed) */
        FD_SET(hd->listen_fd, &read_set);
    }
    FD_SET(hd->ctrl_fd, &read_set);

    int tmp_max_fd;
    httpd_sess_set_descriptors(hd, &read_set, &tmp_max_fd);
    int maxfd = MAX(hd->listen_fd, tmp_max_fd);
    tmp_max_fd = maxfd;
    maxfd = MAX(hd->ctrl_fd, tmp_max_fd);

    /* select() cannot see input that a session has already buffered, so do not wait in it
     * while there is some: only check the sockets, and go on */
    find_pending_context_t pending = { .hd = hd };
    httpd_sess_enum(hd, httpd_find_pending_session, &pending);
    struct timeval no_wait = { 0 };

    ESP_LOGD(TAG, LOG_FMT("doing select maxfd+1 = %d"), maxfd + 1);
    int active_cnt = select(maxfd + 1, &read_set, NULL, NULL, pending.found ? &no_wait : NULL);
    if (active_cnt < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in select (%d)"), errno);
        httpd_sess_delete_invalid(hd);
        return ESP_OK;
    }

    /* Case0: Do we have a control message? */
    if (FD_ISSET(hd->ctrl_fd, &read_set)) {
        ESP_LOGD(TAG, LOG_FMT("processing ctrl message"));
        httpd_process_ctrl_msg(hd);
        if (hd->hd_td.status == THREAD_STOPPING) {
            ESP_LOGD(TAG, LOG_FMT("stopping thread"));
            return ESP_FAIL;
        }
    }

    /* Case1: Do we have any activity on the current data
     * sessions? */
    process_session_context_t context = {
        .fdset = &read_set,
        .hd = hd
    };
    httpd_sess_enum(hd, httpd_process_session, &context);

    /* Case2: Do we have any incoming connection requests to
     * process? */
    if (FD_ISSET(hd->listen_fd, &read_set)) {
        ESP_LOGD(TAG, LOG_FMT("processing listen socket %d"), hd->listen_fd);
        if (httpd_accept_conn(hd) != ESP_OK) {
            ESP_LOGW(TAG, LOG_FMT("error accepting new connection"));
        }
    }
    return ESP_OK;
}

/* The main HTTPD thread */
static void httpd_thread(void *arg)
{
    int ret;
    struct httpd_data *hd = (struct httpd_data *) arg;
    hd->hd_td.handle = httpd_os_thread_handle();
    hd->hd_td.status = THREAD_RUNNING;

    ESP_LOGD(TAG, LOG_FMT("web server started"));
    while (1) {
        ret = httpd_server(hd);
        if (ret != ESP_OK) {
            break;
        }
    }

    ESP_LOGD(TAG, LOG_FMT("web server exiting"));
    close(hd->msg_fd);
    cs_free_ctrl_sock(hd->ctrl_fd);
    httpd_sess_close_all(hd);
    close(hd->listen_fd);
    hd->hd_td.status = THREAD_STOPPED;
    httpd_os_thread_delete();
}

static esp_err_t httpd_server_init(struct httpd_data *hd)
{
#if CONFIG_LWIP_IPV6
    int fd = socket(PF_INET6, SOCK_STREAM, 0);
#else
    int fd = socket(PF_INET, SOCK_STREAM, 0);
#endif
    if (fd < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in socket (%d)"), errno);
        return ESP_FAIL;
    }
#if CONFIG_LWIP_IPV6
    struct in6_addr inaddr_any = IN6ADDR_ANY_INIT;
    struct sockaddr_in6 serv_addr = {
        .sin6_family  = PF_INET6,
        .sin6_addr    = inaddr_any,
        .sin6_port    = htons(hd->config.server_port)
    };
#else
    struct sockaddr_in serv_addr = {
        .sin_family   = PF_INET,
        .sin_addr     = {
            .s_addr = htonl(INADDR_ANY)
        },
        .sin_port     = htons(hd->config.server_port)
    };
#endif
    /* Enable SO_REUSEADDR to allow binding to the same
     * address and port when restarting the server */
    int enable = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)) < 0) {
        /* This will fail if CONFIG_LWIP_SO_REUSE is not enabled. But
         * it does not affect the normal working of the HTTP Server */
        ESP_LOGW(TAG, LOG_FMT("error in setsockopt SO_REUSEADDR (%d)"), errno);
    }

    /* Bind to specific network interface if configured */
    if (hd->config.if_name && hd->config.if_name->ifr_name[0] != 0) {
        ESP_LOGI(TAG, LOG_FMT("Binding server to interface: %s"), hd->config.if_name->ifr_name);
#ifndef __APPLE__
        if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, hd->config.if_name, sizeof(struct ifreq)) < 0) {
#else
        int idx = if_nametoindex(hd->config.if_name->ifr_name);
        if (idx == 0) {
            ESP_LOGE(TAG, LOG_FMT("Invalid interface name %s"), hd->config.if_name->ifr_name);
            close(fd);
            return ESP_FAIL;
        }
        if (setsockopt(fd, IPPROTO_IP, IP_BOUND_IF, &idx, sizeof(idx)) < 0) {
#endif
            ESP_LOGE(TAG, LOG_FMT("Failed to bind to interface %s (%d)"), hd->config.if_name->ifr_name, errno);
            close(fd);
            return ESP_FAIL;
        }
    }

    int ret = bind(fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr));
    if (ret < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in bind (%d)"), errno);
        close(fd);
        return ESP_FAIL;
    }

    ret = listen(fd, hd->config.backlog_conn);
    if (ret < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in listen (%d)"), errno);
        close(fd);
        return ESP_FAIL;
    }

    int ctrl_fd = cs_create_ctrl_sock(hd->config.ctrl_port);
    if (ctrl_fd < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in creating ctrl socket (%d)"), errno);
        close(fd);
        return ESP_FAIL;
    }

    int msg_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (msg_fd < 0) {
        ESP_LOGE(TAG, LOG_FMT("error in creating msg socket (%d)"), errno);
        close(fd);
        close(ctrl_fd);
        return ESP_FAIL;
    }

    hd->listen_fd = fd;
    hd->ctrl_fd = ctrl_fd;
    hd->msg_fd  = msg_fd;
    return ESP_OK;
}

static struct httpd_data *httpd_create(const httpd_config_t *config)
{
    /* Allocate memory for httpd instance data */
    struct httpd_data *hd = calloc(1, sizeof(struct httpd_data));
    if (!hd) {
        ESP_LOGE(TAG, LOG_FMT("Failed to allocate memory for HTTP server instance"));
        return NULL;
    }
    hd->hd_calls = calloc(config->max_uri_handlers, sizeof(httpd_uri_t *));
    if (!hd->hd_calls) {
        ESP_LOGE(TAG, LOG_FMT("Failed to allocate memory for HTTP URI handlers"));
        free(hd);
        return NULL;
    }
    hd->hd_sd = calloc(config->max_open_sockets, sizeof(struct sock_db));
    if (!hd->hd_sd) {
        ESP_LOGE(TAG, LOG_FMT("Failed to allocate memory for HTTP session data"));
        free(hd->hd_calls);
        free(hd);
        return NULL;
    }
    struct httpd_req_aux *ra = &hd->hd_req_aux;
    ra->resp_hdrs = calloc(config->max_resp_headers, sizeof(struct resp_hdr));
    if (!ra->resp_hdrs) {
        ESP_LOGE(TAG, LOG_FMT("Failed to allocate memory for HTTP response headers"));
        free(hd->hd_sd);
        free(hd->hd_calls);
        free(hd);
        return NULL;
    }
    hd->err_handler_fns = calloc(HTTPD_ERR_CODE_MAX, sizeof(httpd_err_handler_func_t));
    if (!hd->err_handler_fns) {
        ESP_LOGE(TAG, LOG_FMT("Failed to allocate memory for HTTP error handlers"));
        free(ra->resp_hdrs);
        free(hd->hd_sd);
        free(hd->hd_calls);
        free(hd);
        return NULL;
    }
    /* Save the configuration for this instance */
    hd->config = *config;
    return hd;
}

static void httpd_delete(struct httpd_data *hd)
{
    struct httpd_req_aux *ra = &hd->hd_req_aux;
    /* Free memory of httpd instance data */
    free(hd->err_handler_fns);
    free(ra->resp_hdrs);
    free(hd->hd_sd);
    if (hd->ctrl_sock_semaphore) {
        vSemaphoreDelete(hd->ctrl_sock_semaphore);
        hd->ctrl_sock_semaphore = NULL;
    }

    /* Free registered URI handlers */
    httpd_unregister_all_uri_handlers(hd);
    free(hd->hd_calls);
    free(hd);
}

esp_err_t httpd_start(httpd_handle_t *handle, const httpd_config_t *config)
{
    if (handle == NULL || config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Sanity check about whether LWIP is configured for providing the
     * maximum number of open sockets sufficient for the server. Though,
     * this check doesn't guarantee that many sockets will actually be
     * available at runtime as other processes may use up some sockets.
     * Note that server also uses 3 sockets for its internal use :
     *     1) listening for new TCP connections
     *     2) for sending control messages over UDP
     *     3) for receiving control messages over UDP
     * So the total number of required sockets is max_open_sockets + 3
     */
    if (HTTPD_MAX_SOCKETS < config->max_open_sockets + 3) {
        ESP_LOGE(TAG, "Config option max_open_sockets is too large (max allowed %d, 3 sockets used by HTTP server internally)\n\t"
                 "Either decrease this or configure LWIP_MAX_SOCKETS to a larger value",
                 HTTPD_MAX_SOCKETS - 3);
        return ESP_ERR_INVALID_ARG;
    }

    struct httpd_data *hd = httpd_create(config);
    if (hd == NULL) {
        /* Failed to allocate memory */
        return ESP_ERR_HTTPD_ALLOC_MEM;
    }
    /* Counting semaphore sized to the UDP control-socket recv mbox. Each
     * httpd_queue_work() take reserves one mbox slot; httpd_process_ctrl_msg()
     * gives one back per drain. This bounds the producer to the mbox capacity
     * and prevents silent lwIP-mbox overflow drops that would otherwise leak
     * the caller's async-send context. Always created so the default
     * (non-blocking) httpd_queue_work() path can also rely on it. */
    hd->ctrl_sock_semaphore = xSemaphoreCreateCounting(CONFIG_LWIP_UDP_RECVMBOX_SIZE, CONFIG_LWIP_UDP_RECVMBOX_SIZE);
    if (hd->ctrl_sock_semaphore == NULL) {
        ESP_LOGE(TAG, "Failed to create Semaphore");
        httpd_delete(hd);
        return ESP_ERR_HTTPD_ALLOC_MEM;
    }

    if (httpd_server_init(hd) != ESP_OK) {
        httpd_delete(hd);
        return ESP_FAIL;
    }

    httpd_sess_init(hd);
    if (httpd_os_thread_create(&hd->hd_td.handle, "httpd",
                               hd->config.stack_size,
                               hd->config.task_priority,
                               httpd_thread, hd,
                               hd->config.core_id,
                               hd->config.task_caps) != ESP_OK) {
        /* Close the open socket */
        close(hd->listen_fd);
        /* Close the control socket */
        cs_free_ctrl_sock(hd->ctrl_fd);
        /* Close the message socket */
        close(hd->msg_fd);
        /* Failed to launch task */
        httpd_delete(hd);
        return ESP_ERR_HTTPD_TASK;
    }

    *handle = (httpd_handle_t)hd;
    hd->http_server_state = HTTP_SERVER_EVENT_START;
    esp_http_server_dispatch_event(HTTP_SERVER_EVENT_START, NULL, 0);

    return ESP_OK;
}

esp_err_t httpd_stop(httpd_handle_t handle)
{
    struct httpd_data *hd = (struct httpd_data *) handle;
    if (hd == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* This function waits until the server task has stopped and then frees
     * the server data. Called on the server task itself, it would wait for
     * itself and never return. Reject the call before anything is taken,
     * sent or freed. */
    if (httpd_is_server_task(hd)) {
        ESP_LOGE(TAG, LOG_FMT("must not be called from the HTTP server task"));
        return ESP_ERR_INVALID_STATE;
    }

    struct httpd_ctrl_data msg;
    memset(&msg, 0, sizeof(msg));
    msg.hc_msg = HTTPD_CTRL_SHUTDOWN;

    /* Blocking is safe: the httpd task drains the queue until it sees SHUTDOWN */
    esp_err_t err = httpd_ctrl_send(hd, &msg, portMAX_DELAY);
    if (err == ESP_ERR_TIMEOUT) {
        ESP_LOGE(TAG, "Failed to acquire ctrl socket semaphore");
        return ESP_FAIL;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to send shutdown signal");
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, LOG_FMT("sent control msg to stop server"));
    while (hd->hd_td.status != THREAD_STOPPED) {
        httpd_os_thread_sleep(100);
    }

    /* Release global user context, if not NULL */
    if (hd->config.global_user_ctx) {
        if (hd->config.global_user_ctx_free_fn) {
            hd->config.global_user_ctx_free_fn(hd->config.global_user_ctx);
        } else {
            free(hd->config.global_user_ctx);
        }
        hd->config.global_user_ctx = NULL;
    }

    /* Release global transport context, if not NULL */
    if (hd->config.global_transport_ctx) {
        if (hd->config.global_transport_ctx_free_fn) {
            hd->config.global_transport_ctx_free_fn(hd->config.global_transport_ctx);
        } else {
            free(hd->config.global_transport_ctx);
        }
        hd->config.global_transport_ctx = NULL;
    }

    ESP_LOGD(TAG, LOG_FMT("server stopped"));
    httpd_delete(hd);
    esp_http_server_dispatch_event(HTTP_SERVER_EVENT_STOP, NULL, 0);
    return ESP_OK;
}

esp_http_server_event_id_t httpd_get_server_state(httpd_handle_t handle)
{
    struct httpd_data *hd = (struct httpd_data *) handle;
    if (hd == NULL) {
        return HTTP_SERVER_EVENT_ERROR;
    }
    return hd->http_server_state;
}
