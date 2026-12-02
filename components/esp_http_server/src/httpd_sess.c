/*
 * SPDX-FileCopyrightText: 2018-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>
#include <inttypes.h>
#include <esp_log.h>
#include <esp_err.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>

#include <esp_http_server.h>
#include "esp_httpd_priv.h"

static const char *TAG = "httpd_sess";

typedef enum {
    HTTPD_TASK_NONE = 0,
    HTTPD_TASK_INIT,            // Init session
    HTTPD_TASK_GET_ACTIVE,      // Get active session (fd!=-1)
    HTTPD_TASK_GET_FREE,        // Get free session slot (fd<0)
    HTTPD_TASK_FIND_FD,         // Find session with specific fd
    HTTPD_TASK_SET_DESCRIPTOR,  // Set descriptor
    HTTPD_TASK_DELETE_INVALID,  // Delete invalid session
    HTTPD_TASK_FIND_LOWEST_LRU, // Find session with lowest lru
    HTTPD_TASK_CLOSE,           // Close session
    HTTPD_TASK_GET_CLOSE_REQUESTED, // Get session whose requested close has no message yet
    HTTPD_TASK_GET_CLOSING,         // Get non-async session whose slot is freed soon
} task_t;

typedef struct {
    task_t task;
    int fd;
    fd_set *fdset;
    int max_fd;
    struct httpd_data *hd;
    uint64_t lru_counter;
    struct sock_db    *session;
} enum_context_t;

void httpd_sess_enum(struct httpd_data *hd, httpd_session_enum_function enum_function, void *context)
{
    if ((!hd) || (!hd->hd_sd) || (!hd->config.max_open_sockets)) {
        return;
    }

    struct sock_db *current = hd->hd_sd;
    struct sock_db *end = hd->hd_sd + hd->config.max_open_sockets - 1;

    while (current <= end) {
        if (enum_function && (!enum_function(current, context))) {
            break;
        }
        current++;
    }
}

// Check if a FD is valid
static int fd_is_valid(int fd)
{
    return fcntl(fd, F_GETFD) != -1 || errno != EBADF;
}

/* True if the requested close of @p session has no message queued yet. Async sessions
 * count too: they stay connected until a close reaches them. */
static bool httpd_sess_needs_close_msg(const struct sock_db *session)
{
    return session->fd != -1 && session->close_requested && !session->close_queued;
}

static int enum_function(struct sock_db *session, void *context)
{
    if ((!session) || (!context)) {
        return 0;
    }
    enum_context_t *ctx = (enum_context_t *) context;
    int found = 0;
    switch (ctx->task) {
    // Initialize session
    case HTTPD_TASK_INIT:
        session->fd = -1;
        session->ctx = NULL;
        session->for_async_req = false;
        break;
    // Get active session
    case HTTPD_TASK_GET_ACTIVE:
        found = (session->fd != -1);
        break;
    // Get free slot
    case HTTPD_TASK_GET_FREE:
        found = (session->fd < 0);
        break;
    // Find fd
    case HTTPD_TASK_FIND_FD:
        found = (session->fd == ctx->fd);
        break;
    // Set descriptor. A session with a requested close is watched too, to drop its input,
    // but not once its WebSocket peer left (close_peer_gone): its EOF would make select() spin.
    case HTTPD_TASK_SET_DESCRIPTOR:
        if (session->fd != -1 && !session->for_async_req && !session->close_peer_gone) {
            FD_SET(session->fd, ctx->fdset);
            if (session->fd > ctx->max_fd) {
                ctx->max_fd = session->fd;
            }
        }
        break;
    // Delete invalid session
    case HTTPD_TASK_DELETE_INVALID:
        if (!fd_is_valid(session->fd)) {
            ESP_LOGW(TAG, LOG_FMT("Closing invalid socket %d"), session->fd);
            httpd_sess_delete(ctx->hd, session);
        }
        break;
    // Find lowest lru
    case HTTPD_TASK_FIND_LOWEST_LRU:
        // Found free slot - no need to check other sessions
        if (session->fd == -1) {
            return 0;
        }
        // Only close sockets that are not in use
        if (session->for_async_req == false) {
            // Check/update lowest lru
            if (session->lru_counter < ctx->lru_counter) {
                ctx->lru_counter = session->lru_counter;
                ctx->session = session;
            }
        }
        break;
    case HTTPD_TASK_CLOSE:
        if (session->fd != -1) {
            ESP_LOGD(TAG, LOG_FMT("cleaning up socket %d"), session->fd);
            httpd_sess_delete(ctx->hd, session);
        }
        break;
    case HTTPD_TASK_GET_CLOSE_REQUESTED:
        found = httpd_sess_needs_close_msg(session);
        break;
    // So that the LRU purge picks no second victim. Not an async session: its request
    // may never complete, and counting it would stall accepts.
    case HTTPD_TASK_GET_CLOSING:
        found = (session->fd != -1 && !session->for_async_req && (session->close_requested || session->close_deferred));
        break;
    default:
        return 0;
    }
    if (found) {
        ctx->session = session;
        return 0;
    }
    return 1;
}

struct sock_db *httpd_sess_get_free(struct httpd_data *hd)
{
    if ((!hd) || (hd->hd_sd_active_count == hd->config.max_open_sockets)) {
        return NULL;
    }
    enum_context_t context = {
        .task = HTTPD_TASK_GET_FREE
    };
    httpd_sess_enum(hd, enum_function, &context);
    return context.session;
}

bool httpd_is_sess_available(struct httpd_data *hd)
{
    return httpd_sess_get_free(hd) ? true : false;
}

struct sock_db *httpd_sess_get(struct httpd_data *hd, int sockfd)
{
    if ((!hd) || (!hd->hd_sd) || (!hd->config.max_open_sockets)) {
        return NULL;
    }

    // Check if called inside a request handler, and the session sockfd in use is same as the parameter
    // => Just return the pointer to the sock_db corresponding to the request
    if ((hd->hd_req_aux.sd) && (hd->hd_req_aux.sd->fd == sockfd)) {
        return hd->hd_req_aux.sd;
    }

    enum_context_t context = {
        .task = HTTPD_TASK_FIND_FD,
        .fd = sockfd
    };
    httpd_sess_enum(hd, enum_function, &context);
    return context.session;
}

struct sock_db *httpd_sess_get_by_id(struct httpd_data *hd, int sockfd, uint32_t sess_id)
{
    struct sock_db *session = httpd_sess_get(hd, sockfd);
    if (!session || sess_id == 0 || session->sess_id != sess_id) {
        return NULL;
    }
    return session;
}

/* The pointer in a control message must be a slot of this server's socket DB */
static bool httpd_sess_is_slot(struct httpd_data *hd, const struct sock_db *session)
{
    uintptr_t base = (uintptr_t)hd->hd_sd;
    uintptr_t p = (uintptr_t)session;
    size_t size = hd->config.max_open_sockets * sizeof(struct sock_db);
    return p >= base && p < base + size && ((p - base) % sizeof(struct sock_db)) == 0;
}

static void httpd_sess_set_linger(struct httpd_data *hd, struct sock_db *session)
{
    if (hd->config.enable_so_linger) {
        struct linger so_linger = {
            .l_onoff = true,
            .l_linger = hd->config.linger_timeout,
        };
        if (setsockopt(session->fd, SOL_SOCKET, SO_LINGER, &so_linger, sizeof(struct linger)) < 0) {
            ESP_LOGW(TAG, LOG_FMT("error enabling SO_LINGER (%d)"), errno);
        }
    }
}

void httpd_sess_close_by_id(struct httpd_data *hd, struct sock_db *session, uint32_t sess_id, int sockfd)
{
    if (!hd || !hd->hd_sd || !httpd_sess_is_slot(hd, session)) {
        ESP_LOGW(TAG, LOG_FMT("close request for an invalid session"));
        return;
    }
    /* The slot or the fd may belong to a newer connection */
    if (session->fd < 0 || session->sess_id != sess_id || session->fd != sockfd) {
        ESP_LOGD(TAG, LOG_FMT("skipping stale close (id %" PRIu32 ")"), sess_id);
        return;
    }
    /* Disconnect an async session now, so the copy's sends fail and a blocked receive
     * wakes. The fd stays open until the delete, so no new connection can take it. */
    if (session->for_async_req) {
        /* lwIP closes at SHUT_RDWR and would ignore SO_LINGER set later */
        httpd_sess_set_linger(hd, session);
        /* ENOTCONN: already shut down, or reset by the peer */
        if (shutdown(session->fd, SHUT_RDWR) != 0 && errno != ENOTCONN) {
            ESP_LOGW(TAG, LOG_FMT("shutdown of fd %d failed (%d)"), session->fd, errno);
        }
    }
    session->close_queued = false;
    session->close_requested = false;
    httpd_sess_close_or_defer(hd, session);
}

bool httpd_sess_close_or_defer(struct httpd_data *hd, struct sock_db *session)
{
    /* httpd_process_session() deletes it once the async request completes */
    if (session->for_async_req) {
        session->close_deferred = true;
        return true;
    }
    httpd_sess_delete(hd, session);
    return false;
}

/* Server task only. 0 means "no session", so skip it when the counter wraps. */
static uint32_t httpd_sess_next_id(struct httpd_data *hd)
{
    if (++hd->next_sess_id == 0) {
        hd->next_sess_id = 1;
    }
    return hd->next_sess_id;
}

esp_err_t httpd_sess_new(struct httpd_data *hd, int newfd)
{
    ESP_LOGD(TAG, LOG_FMT("fd = %d"), newfd);

    if (httpd_sess_get(hd, newfd)) {
        ESP_LOGE(TAG, LOG_FMT("session already exists with fd = %d"), newfd);
        // The matching record is stale, so no session owns newfd: close it
        close(newfd);
        return ESP_FAIL;
    }

    struct sock_db *session = httpd_sess_get_free(hd);
    if (!session) {
        ESP_LOGD(TAG, LOG_FMT("unable to launch session for fd = %d"), newfd);
        // Close this fd now as no session will own it
        close(newfd);
        return ESP_FAIL;
    }

    // Clear session data
    memset(session, 0, sizeof (struct sock_db));
    session->fd = newfd;
    session->sess_id = httpd_sess_next_id(hd);
    session->handle = (httpd_handle_t) hd;
    session->send_fn = httpd_default_send;
    session->recv_fn = httpd_default_recv;
    session->lru_counter = hd->lru_counter;

    // increment number of sessions
    hd->hd_sd_active_count++;

    // Call user-defined session opening function
    if (hd->config.open_fn) {
        esp_err_t ret = hd->config.open_fn(hd, session->fd);
        if (ret != ESP_OK) {
            httpd_sess_delete(hd, session);
            ESP_LOGD(TAG, LOG_FMT("open_fn failed for fd = %d"), newfd);
            return ret;
        }
    }


    ESP_LOGD(TAG, LOG_FMT("active sockets: %d"), hd->hd_sd_active_count);
    return ESP_OK;
}

void httpd_sess_free_ctx(void **ctx, httpd_free_ctx_fn_t free_fn)
{
    if ((!ctx) || (!*ctx)) {
        return;
    }
    if (free_fn) {
        free_fn(*ctx);
    } else {
        free(*ctx);
    }
    *ctx = NULL;
}

void httpd_sess_clear_ctx(struct sock_db *session)
{
    if ((!session) || ((!session->ctx) && (!session->transport_ctx))) {
        return;
    }

    // free user ctx
    if (session->ctx) {
        httpd_sess_free_ctx(&session->ctx, session->free_ctx);
        session->free_ctx = NULL;
    }

    // Free 'transport' context
    if (session->transport_ctx) {
        httpd_sess_free_ctx(&session->transport_ctx, session->free_transport_ctx);
        session->free_transport_ctx = NULL;
    }
}

uint32_t httpd_sess_get_id(httpd_handle_t handle, int sockfd)
{
    /* A free slot has fd -1 and keeps its last session's id */
    if (sockfd < 0) {
        return 0;
    }
    struct sock_db *session = httpd_sess_get(handle, sockfd);
    return session ? session->sess_id : 0;
}

void *httpd_sess_get_ctx(httpd_handle_t handle, int sockfd)
{
    struct sock_db *session = httpd_sess_get(handle, sockfd);
    if (!session) {
        return NULL;
    }

    // Check if the function has been called from inside a
    // request handler, in which case fetch the context from
    // the httpd_req_t structure
    struct httpd_data *hd = (struct httpd_data *) handle;
    if (hd->hd_req_aux.sd == session) {
        return hd->hd_req.sess_ctx;
    }
    return session->ctx;
}

void httpd_sess_set_ctx(httpd_handle_t handle, int sockfd, void *ctx, httpd_free_ctx_fn_t free_fn)
{
    struct sock_db *session = httpd_sess_get(handle, sockfd);
    if (!session) {
        return;
    }

    // Check if the function has been called from inside a
    // request handler, in which case set the context inside
    // the httpd_req_t structure
    struct httpd_data *hd = (struct httpd_data *) handle;
    if (hd->hd_req_aux.sd == session) {
        if (hd->hd_req.sess_ctx != ctx) {
            // Don't free previous context if it is in sockdb
            // as it will be freed inside httpd_req_cleanup()
            if (session->ctx != hd->hd_req.sess_ctx) {
                httpd_sess_free_ctx(&hd->hd_req.sess_ctx, hd->hd_req.free_ctx); // Free previous context
            }
            hd->hd_req.sess_ctx = ctx;
        }
        hd->hd_req.free_ctx = free_fn;
        return;
    }

    // Else set the context inside the sock_db structure
    if (session->ctx != ctx) {
        // Free previous context
        httpd_sess_free_ctx(&session->ctx, session->free_ctx);
        session->ctx = ctx;
    }
    session->free_ctx = free_fn;
}

void *httpd_sess_get_transport_ctx(httpd_handle_t handle, int sockfd)
{
    struct sock_db *session = httpd_sess_get(handle, sockfd);
    return session ? session->transport_ctx : NULL;
}

void httpd_sess_set_transport_ctx(httpd_handle_t handle, int sockfd, void *ctx, httpd_free_ctx_fn_t free_fn)
{
    struct sock_db *session = httpd_sess_get(handle, sockfd);
    if (!session) {
        return;
    }

    if (session->transport_ctx != ctx) {
        // Free previous transport context
        httpd_sess_free_ctx(&session->transport_ctx, session->free_transport_ctx);
        session->transport_ctx = ctx;
    }
    session->free_transport_ctx = free_fn;
}

void httpd_sess_set_descriptors(struct httpd_data *hd, fd_set *fdset, int *maxfd)
{
    enum_context_t context = {
        .task = HTTPD_TASK_SET_DESCRIPTOR,
        .max_fd = -1,
        .fdset = fdset
    };
    httpd_sess_enum(hd, enum_function, &context);
    if (maxfd) {
        *maxfd = context.max_fd;
    }
}

void httpd_sess_delete_invalid(struct httpd_data *hd)
{
    enum_context_t context = {
        .task = HTTPD_TASK_DELETE_INVALID,
        .hd = hd
    };
    httpd_sess_enum(hd, enum_function, &context);
}

void httpd_sess_delete(struct httpd_data *hd, struct sock_db *session)
{
    if ((!hd) || (!session) || (session->fd < 0)) {
        return;
    }

    ESP_LOGD(TAG, LOG_FMT("fd = %d"), session->fd);
    httpd_sess_set_linger(hd, session);

    // Call close function if defined
    if (hd->config.close_fn) {
        hd->config.close_fn(hd, session->fd);
    } else {
        close(session->fd);
    }
    hd->http_server_state = HTTP_SERVER_EVENT_DISCONNECTED;
    esp_http_server_dispatch_event(HTTP_SERVER_EVENT_DISCONNECTED, &session->fd, sizeof(int));

    // clear all contexts
    httpd_sess_clear_ctx(session);

    // mark session slot as available
    session->fd = -1;
    session->close_requested = false;
    session->close_queued = false;
    session->close_peer_gone = false;

    // decrement number of sessions
    hd->hd_sd_active_count--;
    ESP_LOGD(TAG, LOG_FMT("active sockets: %d"), hd->hd_sd_active_count);
    if (!hd->hd_sd_active_count) {
        hd->lru_counter = 0;
    }
}

void httpd_sess_init(struct httpd_data *hd)
{
    enum_context_t context = {
        .task = HTTPD_TASK_INIT
    };
    httpd_sess_enum(hd, enum_function, &context);
}

bool httpd_sess_pending(struct httpd_data *hd, struct sock_db *session)
{
    if (!session) {
        return false;
    }
    if (session->pending_fn) {
        // test if there's any data to be read (besides read() function, which is handled by select() in the main httpd loop)
        // this should check e.g. for the SSL data buffer
        if (session->pending_fn(hd, session->fd) > 0) {
            return true;
        }
    }
    return (session->pending_len != 0);
}

/* This MUST return ESP_OK on successful execution. If any other
 * value is returned, everything related to this socket will be
 * cleaned up and the socket will be closed (after the async request
 * completes, if the handler started one).
 */
esp_err_t httpd_sess_process(struct httpd_data *hd, struct sock_db *session)
{
    if ((!hd) || (!session)) {
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, LOG_FMT("httpd_req_new"));
    if (httpd_req_new(hd, session) != ESP_OK) {
        return ESP_FAIL;
    }
    ESP_LOGD(TAG, LOG_FMT("httpd_req_delete"));
    if (httpd_req_delete(hd) != ESP_OK) {
        return ESP_FAIL;
    }
    ESP_LOGD(TAG, LOG_FMT("success"));
    session->lru_counter = ++hd->lru_counter;
    return ESP_OK;
}

esp_err_t httpd_sess_update_lru_counter(httpd_handle_t handle, int sockfd)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    struct httpd_data *hd = (struct httpd_data *) handle;

    enum_context_t context = {
        .task = HTTPD_TASK_FIND_FD,
        .fd = sockfd
    };
    httpd_sess_enum(hd, enum_function, &context);
    if (context.session) {
        context.session->lru_counter = ++hd->lru_counter;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

static struct sock_db *httpd_sess_get_closing(struct httpd_data *hd)
{
    enum_context_t closing = {
        .task = HTTPD_TASK_GET_CLOSING
    };
    httpd_sess_enum(hd, enum_function, &closing);
    return closing.session;
}

esp_err_t httpd_sess_close_lru(struct httpd_data *hd)
{
    /* A slot is freed soon: purging another session would close one too many */
    struct sock_db *closing = httpd_sess_get_closing(hd);
    if (closing) {
        /* Send the close again on each accept retry: the control socket can drop it
         * silently. Copies go behind it; once one has run, the rest are skipped by sess_id. */
        if (closing->close_queued) {
            struct httpd_ctrl_data msg = httpd_sess_close_msg(closing, closing->fd);
            (void)httpd_ctrl_send(hd, &msg, 0);
        }
        return ESP_OK;
    }

    enum_context_t context = {
        .task = HTTPD_TASK_FIND_LOWEST_LRU,
        .lru_counter = UINT64_MAX,
        .fd = -1
    };
    httpd_sess_enum(hd, enum_function, &context);
    if (!context.session) {
        return ESP_OK;
    }
    ESP_LOGD(TAG, LOG_FMT("Closing session with fd %d"), context.session->fd);
    httpd_sess_request_close(hd, context.session);
    return ESP_OK;
}

esp_err_t httpd_sess_trigger_close_(httpd_handle_t handle, struct sock_db *session, int sockfd)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!session) {
        return ESP_ERR_NOT_FOUND;
    }
    /* The server task must not wait for a slot that only it can free */
    if (httpd_is_server_task(handle)) {
        httpd_sess_request_close(handle, session);
        return ESP_OK;
    }
    /* From another task, the slot can be reused during this call by a connection
     * on another fd: the server's fd check stops the close from reaching it. */
    struct httpd_ctrl_data msg = httpd_sess_close_msg(session, sockfd);
    if (httpd_ctrl_send(handle, &msg, HTTPD_CTRL_QUEUE_WAIT) != ESP_OK) {
        ESP_LOGW(TAG, LOG_FMT("failed to queue close for fd %d"), sockfd);
        return ESP_FAIL;
    }
    return ESP_OK;
}

void httpd_sess_request_close(struct httpd_data *hd, struct sock_db *session)
{
    if (!session || session->fd == -1) {
        return;
    }
    ESP_LOGD(TAG, LOG_FMT("close requested for fd %d"), session->fd);
    session->close_requested = true;
    /* Not while stopping: the server closes every session on its way out */
    if (!httpd_sess_needs_close_msg(session) || hd->hd_td.status == THREAD_STOPPING) {
        return;
    }
    struct httpd_ctrl_data msg = httpd_sess_close_msg(session, session->fd);
    httpd_ctrl_close_sent(hd, session, httpd_ctrl_send(hd, &msg, 0));
}

struct sock_db *httpd_sess_get_close_requested(struct httpd_data *hd)
{
    enum_context_t context = {
        .task = HTTPD_TASK_GET_CLOSE_REQUESTED
    };
    httpd_sess_enum(hd, enum_function, &context);
    return context.session;
}

esp_err_t httpd_sess_trigger_close(httpd_handle_t handle, int sockfd)
{
    struct sock_db *session = httpd_sess_get(handle, sockfd);
    if (!session) {
        return ESP_ERR_NOT_FOUND;
    }
    return httpd_sess_trigger_close_(handle, session, sockfd);
}

void httpd_sess_close_all(struct httpd_data *hd)
{
    enum_context_t context = {
        .task = HTTPD_TASK_CLOSE,
        .hd = hd
    };
    httpd_sess_enum(hd, enum_function, &context);
}
