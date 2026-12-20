/* WebSocket Echo Server Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#include <esp_wifi.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <sys/param.h>
#include "esp_netif.h"
#include "esp_eth.h"
#include "protocol_examples_common.h"

#include <esp_http_server.h>

/* A simple example that demonstrates using websocket echo server
 */
static const char *TAG = "ws_echo_server";

/*
 * Structure holding server handle, internal socket fd and session id
 * in order to use out of request send
 */
struct async_resp_arg {
    httpd_handle_t hd;
    int fd;
    uint32_t sess_id;
};

/* A new client can get the fd before the queued work runs: check the session id */
static bool ws_client_unchanged(const struct async_resp_arg *resp_arg)
{
    if (resp_arg->sess_id != 0 &&
            httpd_sess_get_id(resp_arg->hd, resp_arg->fd) == resp_arg->sess_id) {
        return true;
    }
    ESP_LOGW(TAG, "Client on fd %d closed or replaced, dropping async frame", resp_arg->fd);
    return false;
}

/*
 * async send function, which we put into the httpd work queue
 */
static void ws_async_send(void *arg)
{
    static const char * data = "Async data";
    struct async_resp_arg *resp_arg = arg;
    if (!ws_client_unchanged(resp_arg)) {
        free(resp_arg);
        return;
    }
    httpd_handle_t hd = resp_arg->hd;
    int fd = resp_arg->fd;
    httpd_ws_frame_t ws_pkt;
    memset(&ws_pkt, 0, sizeof(httpd_ws_frame_t));
    ws_pkt.payload = (uint8_t*)data;
    ws_pkt.len = strlen(data);
    ws_pkt.type = HTTPD_WS_TYPE_TEXT;

    httpd_ws_send_frame_async(hd, fd, &ws_pkt);
    free(resp_arg);
}

static void ws_ping_send(void *arg)
{
    struct async_resp_arg *resp_arg = arg;
    if (!ws_client_unchanged(resp_arg)) {
        free(resp_arg);
        return;
    }
    httpd_handle_t hd = resp_arg->hd;
    int fd = resp_arg->fd;
    httpd_ws_frame_t ping_pkt;
    memset(&ping_pkt, 0, sizeof(httpd_ws_frame_t));
    ping_pkt.type = HTTPD_WS_TYPE_PING;
    httpd_ws_send_frame_async(hd, fd, &ping_pkt);
    free(resp_arg);
}

static esp_err_t trigger_async_send(httpd_handle_t handle, httpd_req_t *req)
{
    struct async_resp_arg *resp_arg = malloc(sizeof(struct async_resp_arg));
    if (resp_arg == NULL) {
        return ESP_ERR_NO_MEM;
    }
    resp_arg->hd = req->handle;
    resp_arg->fd = httpd_req_to_sockfd(req);
    resp_arg->sess_id = httpd_req_get_sess_id(req);
    esp_err_t ret = httpd_queue_work(handle, ws_async_send, resp_arg);
    if (ret != ESP_OK) {
        free(resp_arg);
    }
    return ret;
}


static esp_err_t trigger_ping_send(httpd_handle_t handle, httpd_req_t *req)
{
    struct async_resp_arg *resp_arg = malloc(sizeof(struct async_resp_arg));
    if (resp_arg == NULL) {
        return ESP_ERR_NO_MEM;
    }
    resp_arg->hd = req->handle;
    resp_arg->fd = httpd_req_to_sockfd(req);
    resp_arg->sess_id = httpd_req_get_sess_id(req);
    esp_err_t ret = httpd_queue_work(handle, ws_ping_send, resp_arg);
    if (ret != ESP_OK) {
        free(resp_arg);
    }
    return ret;
}

#ifdef CONFIG_EXAMPLE_ENABLE_WS_PRE_HANDSHAKE_CB
static esp_err_t ws_pre_handshake_cb(httpd_req_t *req)
{
    ESP_LOGI(TAG, "=== ws_pre_handshake_cb called ===");

    // Get the URI with query string
    const char *uri = req->uri;
    ESP_LOGI(TAG, "Requested URI: %s", uri ? uri : "NULL");

    // Check if the query string contains token=valid
    if (uri && strstr(uri, "token=valid") != NULL) {
        ESP_LOGI(TAG, "Valid token found, accepting handshake");
        return ESP_OK;
    } else {
        ESP_LOGI(TAG, "No valid token found, rejecting handshake");
        return ESP_FAIL;
    }
}
#endif

#ifdef CONFIG_EXAMPLE_ENABLE_WS_POST_HANDSHAKE_CB
static esp_err_t ws_post_handshake_cb(httpd_req_t *req)
{
    ESP_LOGI(TAG, "=== ws_post_handshake_cb called ===");

    // Get the URI with query string
    const char *uri = req->uri;
    ESP_LOGI(TAG, "WebSocket connection established for URI: %s", uri ? uri : "NULL");

    // Send a welcome message to the client
    httpd_ws_frame_t ws_pkt;
    memset(&ws_pkt, 0, sizeof(httpd_ws_frame_t));
    ws_pkt.type = HTTPD_WS_TYPE_TEXT;
    ws_pkt.payload = (uint8_t *)"Welcome to the WebSocket Echo Server (post-handshake)!";
    ws_pkt.len = strlen((char *)ws_pkt.payload);
    esp_err_t ret = httpd_ws_send_frame(req, &ws_pkt);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_ws_send_frame failed with %d", ret);
        return ret;
    }
    return ESP_OK;
}
#endif /* CONFIG_EXAMPLE_ENABLE_WS_POST_HANDSHAKE_CB */

#ifdef CONFIG_EXAMPLE_ENABLE_WS_CONTROL_FRAME_HANDLER
/*
 * Dedicated control-frame handler: keeps PING/PONG/CLOSE out of the data handler
 * below, which therefore only deals with TEXT/BINARY frames.
 *
 * The server has already received the frame body (no allocation needed here) but
 * does not reply, so this handler owns the protocol reply: a PONG echoing the
 * payload for a PING, an empty CLOSE for a CLOSE, nothing for a PONG. The frame
 * is owned by the server and is reused in place for the reply; it must not be
 * freed, retained, or grown past the received length.
 *
 * Type "Ping" in the client to see the full heartbeat round trip: the server
 * sends a PING and the client's PONG response lands here.
 */
static esp_err_t ws_control_frame_handler(httpd_req_t *req, httpd_ws_frame_t *frame)
{
    switch (frame->type) {
    case HTTPD_WS_TYPE_PING:
        ESP_LOGI(TAG, "Control frame: PING (len %d), replying PONG", frame->len);
        frame->type = HTTPD_WS_TYPE_PONG;
        return httpd_ws_send_frame(req, frame);
    case HTTPD_WS_TYPE_PONG:
        /* Reply to our own PING; nothing to send back (RFC 6455, section 5.5.3) */
        ESP_LOGI(TAG, "Control frame: PONG, heartbeat alive");
        return ESP_OK;
    case HTTPD_WS_TYPE_CLOSE:
        ESP_LOGI(TAG, "Control frame: CLOSE (len %d), replying CLOSE", frame->len);
        frame->len = 0;
        frame->payload = NULL;
        return httpd_ws_send_frame(req, frame);
    default:
        /* Reserved control opcode: fail the connection (RFC 6455, section 5.2) */
        ESP_LOGW(TAG, "Control frame: reserved opcode %d, closing connection", frame->type);
        return ESP_FAIL;
    }
}
#endif /* CONFIG_EXAMPLE_ENABLE_WS_CONTROL_FRAME_HANDLER */

/*
 * This handler echos back the received ws data
 * and triggers an async send if certain message received
 */
static esp_err_t echo_handler(httpd_req_t *req)
{
    httpd_ws_frame_t ws_pkt;
    uint8_t *buf = NULL;
    memset(&ws_pkt, 0, sizeof(httpd_ws_frame_t));
    ws_pkt.type = HTTPD_WS_TYPE_TEXT;
    /* Set max_len = 0 to get the frame len */
    esp_err_t ret = httpd_ws_recv_frame(req, &ws_pkt, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_ws_recv_frame failed to get frame len with %d", ret);
        return ret;
    }
    ESP_LOGI(TAG, "frame len is %d", ws_pkt.len);
    if (ws_pkt.len) {
        /* ws_pkt.len + 1 is for NULL termination as we are expecting a string */
        buf = calloc(1, ws_pkt.len + 1);
        if (buf == NULL) {
            ESP_LOGE(TAG, "Failed to calloc memory for buf");
            return ESP_ERR_NO_MEM;
        }
        ws_pkt.payload = buf;
        /* Set max_len = ws_pkt.len to get the frame payload */
        ret = httpd_ws_recv_frame(req, &ws_pkt, ws_pkt.len);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "httpd_ws_recv_frame failed with %d", ret);
            free(buf);
            return ret;
        }
        ESP_LOGI(TAG, "Got packet with message: %s", ws_pkt.payload);
    }
    ESP_LOGI(TAG, "Packet type: %d", ws_pkt.type);
    if (ws_pkt.type == HTTPD_WS_TYPE_TEXT &&
        ws_pkt.payload != NULL) {
        if (strncmp((char *)ws_pkt.payload, "Trigger async", strlen("Trigger async")) == 0) {
            free(buf);
            return trigger_async_send(req->handle, req);
        } else if (strncmp((char *)ws_pkt.payload, "Ping", strlen("Ping")) == 0) {
            free(buf);
            return trigger_ping_send(req->handle, req);
        }
    }

    if (ws_pkt.type == HTTPD_WS_TYPE_TEXT || ws_pkt.type == HTTPD_WS_TYPE_BINARY) {
        ret = httpd_ws_send_frame(req, &ws_pkt);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "httpd_ws_send_frame failed with %d", ret);
        }
    }
    free(buf);
    return ret;
}

/*
 * This handler demonstrates partial frame reading using httpd_ws_recv_frame_part()
 * It reads frames in small chunks and sends them immediately in fragmented mode.
 * This approach avoids allocating a large buffer equal to the frame length.
 */
static esp_err_t echo_partial_handler(httpd_req_t *req)
{
    httpd_ws_frame_t ws_pkt;
    uint8_t *chunk_buf = NULL;
    memset(&ws_pkt, 0, sizeof(httpd_ws_frame_t));
    ws_pkt.type = HTTPD_WS_TYPE_TEXT;

    /* Set max_len = 0 to get the frame len */
    esp_err_t ret = httpd_ws_recv_frame_part(req, &ws_pkt, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_ws_recv_frame_part failed to get frame len with %d", ret);
        return ret;
    }
    ESP_LOGI(TAG, "Frame len is %d", ws_pkt.len);

    if (ws_pkt.len) {
        /* Allocate only a small chunk buffer instead of full frame length */
        /* Use a small chunk size (64 bytes) to demonstrate memory efficiency */
        #define CHUNK_SIZE 64
        chunk_buf = calloc(1, CHUNK_SIZE);
        if (chunk_buf == NULL) {
            ESP_LOGE(TAG, "Failed to calloc memory for chunk buffer");
            return ESP_ERR_NO_MEM;
        }
        ws_pkt.payload = chunk_buf;
        ws_pkt.fragmented = true;
        bool is_first_chunk = true;

        /* Read and send frame in chunks using partial read API */
        while (ws_pkt.left_len > 0) {
            size_t chunk_size = (ws_pkt.left_len < CHUNK_SIZE) ? ws_pkt.left_len : CHUNK_SIZE;
            ESP_LOGI(TAG, "Reading chunk: left_len=%d, chunk_size=%d", ws_pkt.left_len, chunk_size);

            /* Read chunk into small buffer */
            /* Note: ws_pkt.len remains the total frame length, chunk_size is what we read now */
            ret = httpd_ws_recv_frame_part(req, &ws_pkt, chunk_size);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "httpd_ws_recv_frame_part failed with %d", ret);
                free(chunk_buf);
                return ret;
            }

            /* Prepare frame for sending - use chunk_size for the send length */
            httpd_ws_frame_t send_pkt;
            memset(&send_pkt, 0, sizeof(httpd_ws_frame_t));
            send_pkt.payload = chunk_buf;
            send_pkt.len = chunk_size;
            send_pkt.fragmented = true;

            if (is_first_chunk) {
                /* First chunk: use original frame type (TEXT or BINARY) */
                send_pkt.type = HTTPD_WS_TYPE_TEXT;
                send_pkt.final = (ws_pkt.left_len == 0);  /* Final if this is the only chunk */
                is_first_chunk = false;
            } else {
                /* Subsequent chunks: use CONTINUE frame type */
                send_pkt.type = HTTPD_WS_TYPE_CONTINUE;
                send_pkt.final = (ws_pkt.left_len == 0);  /* Final if this is the last chunk */
            }

            ret = httpd_ws_send_frame(req, &send_pkt);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "httpd_ws_send_frame failed with %d", ret);
                free(chunk_buf);
                return ret;
            }
            ESP_LOGI(TAG, "Sent fragmented chunk: len=%d, final=%d", chunk_size, send_pkt.final);
        }
    }
    ESP_LOGI(TAG, "Packet type: %d", ws_pkt.type);

    free(chunk_buf);
    return ESP_OK;
}

static const httpd_uri_t ws = {
        .uri        = "/ws",
        .method     = HTTP_GET,
        .handler    = echo_handler,
        .user_ctx   = NULL,
        .is_websocket = true,
#ifdef CONFIG_EXAMPLE_ENABLE_WS_CONTROL_FRAME_HANDLER
        /* Route control frames to the dedicated handler, which owns the
         * protocol replies; echo_handler() then only sees data frames. */
        .handle_ws_control_frames = true,
        .ws_control_handler = ws_control_frame_handler,
#endif /* CONFIG_EXAMPLE_ENABLE_WS_CONTROL_FRAME_HANDLER */
};

static const httpd_uri_t ws_partial = {
    .uri        = "/ws_partial",
    .method     = HTTP_GET,
    .handler    = echo_partial_handler,
    .user_ctx   = NULL,
    .is_websocket = true
};

static const httpd_uri_t ws_auth = {
        .uri        = "/auth",
        .method     = HTTP_GET,
        .handler    = echo_handler,
        .user_ctx   = NULL,
        .is_websocket = true,
#ifdef CONFIG_EXAMPLE_ENABLE_WS_PRE_HANDSHAKE_CB
        .ws_pre_handshake_cb = ws_pre_handshake_cb,
#endif /* CONFIG_EXAMPLE_ENABLE_WS_PRE_HANDSHAKE_CB */
#ifdef CONFIG_EXAMPLE_ENABLE_WS_POST_HANDSHAKE_CB
        .ws_post_handshake_cb = ws_post_handshake_cb,
#endif /* CONFIG_EXAMPLE_ENABLE_WS_POST_HANDSHAKE_CB */
};


static httpd_handle_t start_webserver(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    // Start the httpd server
    ESP_LOGI(TAG, "Starting server on port: '%d'", config.server_port);
    if (httpd_start(&server, &config) == ESP_OK) {
        // Registering the ws handler
        ESP_LOGI(TAG, "Registering URI handlers");
        httpd_register_uri_handler(server, &ws);
        httpd_register_uri_handler(server, &ws_partial);
        httpd_register_uri_handler(server, &ws_auth);
        return server;
    }

    ESP_LOGI(TAG, "Error starting server!");
    return NULL;
}

static esp_err_t stop_webserver(httpd_handle_t server)
{
    // Stop the httpd server
    return httpd_stop(server);
}

static void disconnect_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data)
{
    httpd_handle_t* server = (httpd_handle_t*) arg;
    if (*server) {
        ESP_LOGI(TAG, "Stopping webserver");
        if (stop_webserver(*server) == ESP_OK) {
            *server = NULL;
        } else {
            ESP_LOGE(TAG, "Failed to stop http server");
        }
    }
}

static void connect_handler(void* arg, esp_event_base_t event_base,
                            int32_t event_id, void* event_data)
{
    httpd_handle_t* server = (httpd_handle_t*) arg;
    if (*server == NULL) {
        ESP_LOGI(TAG, "Starting webserver");
        *server = start_webserver();
    }
}

void app_main(void)
{
    static httpd_handle_t server = NULL;

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    /* This helper function configures Wi-Fi or Ethernet, as selected in menuconfig.
     * Read "Establishing Wi-Fi or Ethernet Connection" section in
     * examples/protocols/README.md for more information about this function.
     */
    ESP_ERROR_CHECK(example_connect());

    /* Register event handlers to stop the server when Wi-Fi or Ethernet is disconnected,
     * and re-start it upon connection.
     */
#ifdef CONFIG_EXAMPLE_CONNECT_WIFI
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &connect_handler, &server));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &disconnect_handler, &server));
#endif // CONFIG_EXAMPLE_CONNECT_WIFI
#ifdef CONFIG_EXAMPLE_CONNECT_ETHERNET
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &connect_handler, &server));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED, &disconnect_handler, &server));
#endif // CONFIG_EXAMPLE_CONNECT_ETHERNET

    /* Start the server for the first time */
    server = start_webserver();
}
