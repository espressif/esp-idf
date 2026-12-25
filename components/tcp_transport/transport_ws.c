/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ctype.h>
#include <sys/random.h>
#include <arpa/inet.h>
#include "esp_log.h"
#include "esp_transport.h"
#include "esp_transport_tcp.h"
#include "esp_transport_ws.h"
#include "esp_transport_internal.h"
#include "errno.h"
#include "esp_tls_crypto.h"

static const char *TAG = "transport_ws";

#define WS_BUFFER_SIZE              CONFIG_WS_BUFFER_SIZE
#define WS_FIN                      0x80
#define WS_OPCODE_CONT              0x00
#define WS_OPCODE_TEXT              0x01
#define WS_OPCODE_BINARY            0x02
#define WS_OPCODE_CLOSE             0x08
#define WS_OPCODE_PING              0x09
#define WS_OPCODE_PONG              0x0a
#define WS_OPCODE_CONTROL_FRAME     0x08

// Second byte
#define WS_MASK                     0x80
#define WS_SIZE16                   126
#define WS_SIZE64                   127
#define MAX_WEBSOCKET_HEADER_SIZE   16
#define WS_TRANSPORT_MAX_CONTROL_FRAME_BUFFER_LEN 125
#define WS_MASK_CHUNK_SIZE          256

// HTTP status codes for redirection as described in RFC 9110.
#define WS_HTTP_CODE_MOVED_PERMANENTLY      301
#define WS_HTTP_CODE_FOUND                  302
#define WS_HTTP_CODE_SEE_OTHER              303
#define WS_HTTP_CODE_TEMPORARY_REDIRECT     307
#define WS_HTTP_CODE_PERMANENT_REDIRECT     308
// Grouped HTTP status codes for redirection types.
#define WS_HTTP_PERMANENT_REDIRECT(code) ((code == WS_HTTP_CODE_MOVED_PERMANENTLY) || (code == WS_HTTP_CODE_PERMANENT_REDIRECT))
#define WS_HTTP_TEMPORARY_REDIRECT(code) ((code == WS_HTTP_CODE_FOUND) || (code == WS_HTTP_CODE_SEE_OTHER) || (code == WS_HTTP_CODE_TEMPORARY_REDIRECT))

typedef struct {
    uint8_t opcode;
    bool fin;                           /*!< Frame fin flag, for continuations */
    int payload_len;                    /*!< Total length of the payload */
    int bytes_remaining;                /*!< Bytes left to read of the payload  */
    bool header_received;               /*!< Flag to indicate that a new message header was received */
} ws_transport_frame_state_t;

typedef struct {
    bool is_text;                       /*!< The data message being received is TEXT (set by its first frame) */
    uint8_t needed;                     /*!< Continuation bytes still expected for the current code point */
    uint8_t min;                        /*!< Lowest valid value of the next continuation byte */
    uint8_t max;                        /*!< Highest valid value of the next continuation byte */
} ws_utf8_state_t;

typedef struct {
    char *path;
    char *sub_protocol;
    char *user_agent;
    char *headers;
    ws_header_hook_t header_hook;
    void * header_user_context;
    char *auth;
    char *buffer;             /*!< Initial HTTP connection buffer, which may include data beyond the handshake headers, such as the next WebSocket packet*/
    size_t buffer_len;        /*!< The buffer length */
    int http_status_code;
    bool propagate_control_frames;
    ws_transport_frame_state_t frame_state;
    bool fragmented_msg_in_progress;    /*!< A data frame with FIN=0 was received, continuation frames are expected */
    ws_utf8_state_t utf8_state;         /*!< UTF-8 decoder state, carried across reads and continuation frames */
    bool rx_failed;                     /*!< The connection was failed; reads, writes, and polls return -1 until the next ws_connect */
    esp_transport_handle_t parent;
    char *redir_host;
    char *response_header;
    size_t response_header_len;
} transport_ws_t;

/**
 * @brief               Handles control frames
 *
 * This API is used internally to handle control frames at the transport layer.
 * The API could be possibly promoted to a public API if needed by some clients
 *
 * @param t             Websocket transport handle
 * @param buffer        Buffer with the actual payload of the control packet to be processed
 * @param len           Length of the buffer (typically the same as the payload buffer)
 * @param timeout_ms    The timeout milliseconds
 * @param client_closed To indicate that the connection has been closed by the client
*                       (to prevent echoing the CLOSE packet if true, as this is the actual echo from the server)
 *
 * @return
 *      0 - no activity, or successfully responded to PING
 *      -1 - Failure: Error on read or the actual payload longer then buffer
 *      1 - Close handshake success
 *      2 - Got PONG message
 */

static int esp_transport_ws_handle_control_frames(esp_transport_handle_t t, char *buffer, int len, int timeout_ms, bool client_closed);

static inline uint8_t ws_get_bin_opcode(ws_transport_opcodes_t opcode)
{
    return (uint8_t)opcode;
}

static esp_transport_handle_t ws_get_payload_transport_handle(esp_transport_handle_t t)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);

    /* Reading parts of a frame directly will disrupt the WS internal frame state,
        reset bytes_remaining to prepare for reading a new frame */
    ws->frame_state.bytes_remaining = 0;

    return ws->parent;
}

static int esp_transport_read_internal(transport_ws_t *ws, char *buffer, int len, int timeout_ms)
{
    ESP_STATIC_ANALYZER_CHECK(buffer == NULL, 0);

    // No buffered data to read from, directly attempt to read from the transport.
    if (ws->buffer_len == 0) {
        return esp_transport_read(ws->parent, buffer, len, timeout_ms);
    }

    // At this point, buffer_len is guaranteed to be > 0.
    int to_read = (ws->buffer_len >= len) ? len : ws->buffer_len;

    // Copy the available or requested data to the buffer.
    memcpy(buffer, ws->buffer, to_read);

    if (to_read < ws->buffer_len) {
        // Shift remaining data if not all was read.
        memmove(ws->buffer, ws->buffer + to_read, ws->buffer_len - to_read);
        ws->buffer_len -= to_read;
    } else {
        // All buffer data was consumed.
#ifdef CONFIG_WS_DYNAMIC_BUFFER
        free(ws->buffer);
        ws->buffer = NULL;
#endif
        ws->buffer_len = 0;
    }

    return to_read;
}

static int get_http_status_code(const char *buffer)
{
    const char http[] = "HTTP/";
    const char *found = strcasestr(buffer, http);
    char status_code[4];
    if (found) {
        found += sizeof(http) - 1;
        found = strchr(found, ' ');
        if (found) {
            found++;
            strncpy(status_code, found, 3);
            status_code[3] = '\0';
            int code = atoi(status_code);
            ESP_LOGD(TAG, "HTTP status code is %d", code);
            return code == 0 ? -1 : code;
        }
    }
    return -1;
}

static int ws_connect(esp_transport_handle_t t, const char *host, int port, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    const char delimiter[] = "\r\n\r\n";

    free(ws->redir_host);
    ws->redir_host = NULL;
    ws->fragmented_msg_in_progress = false;
    memset(&ws->utf8_state, 0, sizeof(ws->utf8_state));
    ws->rx_failed = false;
    ws->frame_state.bytes_remaining = 0;

    if (esp_transport_connect(ws->parent, host, port, timeout_ms) < 0) {
        ESP_LOGE(TAG, "Error connecting to host %s:%d", host, port);
        return -1;
    }

    unsigned char random_key[16];
    ssize_t rc;
    if ((rc = getrandom(random_key, sizeof(random_key), 0)) < 0) {
        ESP_LOGD(TAG, "getrandom() returned %zd", rc);
        return -1;
    }

    // Size of base64 coded string is equal '((input_size * 4) / 3) + (input_size / 96) + 6' including Z-term
    unsigned char client_key[28] = {0};

    const char *user_agent_ptr = (ws->user_agent) ? (ws->user_agent) : "ESP32 Websocket Client";
#ifdef CONFIG_WS_DYNAMIC_BUFFER
    if (!ws->buffer) {
        ws->buffer = malloc(WS_BUFFER_SIZE);
        if (!ws->buffer) {
            ESP_LOGE(TAG, "Cannot allocate buffer for connect, need-%d", WS_BUFFER_SIZE);
            return -1;
        }
    }
#endif

    size_t outlen = 0;
    esp_crypto_base64_encode(client_key, sizeof(client_key), &outlen, random_key, sizeof(random_key));
    int len = snprintf(ws->buffer, WS_BUFFER_SIZE,
                       "GET %s HTTP/1.1\r\n"
                       "Connection: Upgrade\r\n"
                       "Host: %s:%d\r\n"
                       "User-Agent: %s\r\n"
                       "Upgrade: websocket\r\n"
                       "Sec-WebSocket-Version: 13\r\n"
                       "Sec-WebSocket-Key: %s\r\n",
                       ws->path,
                       host, port, user_agent_ptr,
                       client_key);
    if (len <= 0 || len >= WS_BUFFER_SIZE) {
        ESP_LOGE(TAG, "Error in request generation, desired request len: %d, buffer size: %d", len, WS_BUFFER_SIZE);
        return -1;
    }
    if (ws->sub_protocol) {
        ESP_LOGD(TAG, "sub_protocol: %s", ws->sub_protocol);
        int r = snprintf(ws->buffer + len, WS_BUFFER_SIZE - len, "Sec-WebSocket-Protocol: %s\r\n", ws->sub_protocol);
        len += r;
        if (r <= 0 || len >= WS_BUFFER_SIZE) {
            ESP_LOGE(TAG, "Error in request generation"
                     "(snprintf of subprotocol returned %d, desired request len: %d, buffer size: %d", r, len, WS_BUFFER_SIZE);
            return -1;
        }
    }
    if (ws->auth) {
        ESP_LOGD(TAG, "Authorization: %s", ws->auth);
        int r = snprintf(ws->buffer + len, WS_BUFFER_SIZE - len, "Authorization: %s\r\n", ws->auth);
        len += r;
        if (r <= 0 || len >= WS_BUFFER_SIZE) {
            ESP_LOGE(TAG, "Error in request generation"
                     "(snprintf of authorization returned %d, desired request len: %d, buffer size: %d", r, len, WS_BUFFER_SIZE);
            return -1;
        }
    }
    if (ws->headers) {
        ESP_LOGD(TAG, "headers: %s", ws->headers);
        int r = snprintf(ws->buffer + len, WS_BUFFER_SIZE - len, "%s", ws->headers);
        len += r;
        if (r <= 0 || len >= WS_BUFFER_SIZE) {
            ESP_LOGE(TAG, "Error in request generation"
                     "(strncpy of headers returned %d, desired request len: %d, buffer size: %d", r, len, WS_BUFFER_SIZE);
            return -1;
        }
    }
    int r = snprintf(ws->buffer + len, WS_BUFFER_SIZE - len, "\r\n");
    len += r;
    if (r <= 0 || len >= WS_BUFFER_SIZE) {
        ESP_LOGE(TAG, "Error in request generation"
                 "(snprintf of header terminal returned %d, desired request len: %d, buffer size: %d", r, len, WS_BUFFER_SIZE);
        return -1;
    }
    ESP_LOGD(TAG, "Write upgrade request\r\n%s", ws->buffer);
    if (esp_transport_write(ws->parent, ws->buffer, len, timeout_ms) <= 0) {
        ESP_LOGE(TAG, "Error write Upgrade header %s", ws->buffer);
        return -1;
    }
    int header_len = 0;
    do {
        if ((len = esp_transport_read(ws->parent, ws->buffer + header_len, WS_BUFFER_SIZE - 1 - header_len, timeout_ms)) <= 0) {
            ESP_LOGE(TAG, "Error read response for Upgrade header");
            return -1;
        }
        header_len += len;
        ws->buffer_len = header_len;
        ws->buffer[header_len] = '\0'; // We will mark the end of the header to ensure that strstr operations for parsing the headers don't fail.
        ESP_LOGD(TAG, "Read header chunk %d, current header size: %d", len, header_len);
    } while (NULL == strstr(ws->buffer, delimiter) && header_len < WS_BUFFER_SIZE - 1);

    if (header_len > WS_BUFFER_SIZE - 1) {
        ESP_LOGE(TAG, "Header size exceeded buffer size (need=%d, max=%d)", header_len + 1, WS_BUFFER_SIZE);
        return -1;
    }

    if(ws->response_header) {
        int copy_len = header_len;
        if(ws->response_header_len - 1 < header_len) {
            ESP_LOGW(TAG, "Received header length exceedes the allocated buffer size (need=%d, allocated=%d), truncating to allocated size", header_len, ws->response_header_len);
            copy_len = ws->response_header_len - 1;
        }
        // Copy response header to the static array
        strncpy(ws->response_header, ws->buffer, copy_len);
        ws->response_header[copy_len] = '\0';
    }

    char* delim_ptr = strstr(ws->buffer, delimiter);
    if (!delim_ptr) {
        ESP_LOGE(TAG, "Header size exceeded buffer size or delimiter not found");
        return -1;
    }

    ws->http_status_code = get_http_status_code(ws->buffer);
    if (ws->http_status_code == -1)  {
        ESP_LOGE(TAG, "HTTP upgrade failed");
        return -1;
    }

    const char *location = NULL;
    int location_len = 0;

    const char *server_key = NULL;
    int server_key_len = 0;
    const char * header_cursor = strnstr(ws->buffer, "\r\n", header_len);
    if (!header_cursor){
        ESP_LOGE(TAG, "HTTP Header locate failed");
        return -1;
    }
    header_cursor += strlen("\r\n");

    while(header_cursor < delim_ptr){
        const char * end_of_line = strnstr(header_cursor, "\r\n", header_len - (header_cursor - ws->buffer));
        if(!end_of_line){
            ESP_LOGE(TAG, "HTTP Header walk failed");
            return -1;
        }
        else if(end_of_line == header_cursor){
            ESP_LOGD(TAG, "HTTP Header walk found end");
            break;
        }
        int line_len = end_of_line - header_cursor;
        ESP_LOGD(TAG, "HTTP Header walk line:%.*s", line_len, header_cursor);

        // Check for Sec-WebSocket-Accept header
        const char * header_sec_websocket_accept = "Sec-WebSocket-Accept: ";
        size_t header_sec_websocket_accept_len = strlen(header_sec_websocket_accept);
        if (line_len >= header_sec_websocket_accept_len && !strncasecmp(header_cursor, header_sec_websocket_accept, header_sec_websocket_accept_len)) {
            ESP_LOGD(TAG, "found server-key");
            if(server_key || server_key_len){
                // RFC6455: The |Sec-WebSocket-Accept| header MUST NOT appear more than once in an HTTP response.
                ESP_LOGE(TAG, "Multiple Sec-WebSocket-Accept headers");
                return -1;
            }
            server_key = header_cursor + header_sec_websocket_accept_len;
            server_key_len = line_len - header_sec_websocket_accept_len;
        }
        else if (ws->header_hook) {
            ws->header_hook(ws->header_user_context, header_cursor, line_len);
        }

        // Check for Location: header
        const char * header_location = "Location: ";
        size_t header_location_len = strlen(header_location);
        if (line_len >= header_location_len && !strncasecmp(header_cursor, header_location, header_location_len)) {
            location = header_cursor + header_location_len;
            location_len = line_len - header_location_len;
        }

        // Adjust cursor to the start of the next line
        header_cursor += line_len;
        header_cursor += strlen("\r\n");
    }

    if (WS_HTTP_TEMPORARY_REDIRECT(ws->http_status_code) || WS_HTTP_PERMANENT_REDIRECT(ws->http_status_code)) {
        if (location == NULL || location_len <= 0) {
            ESP_LOGE(TAG, "Location header not found");
            return -1;
        }
        ws->redir_host = strndup(location, location_len);
        return ws->http_status_code;
    }

    if (server_key == NULL) {
        ESP_LOGE(TAG, "Sec-WebSocket-Accept not found");
        return -1;
    }

    // See esp_crypto_sha1() arg size
    unsigned char expected_server_sha1[20];
    // Size of base64 coded string see above
    unsigned char expected_server_key[33] = {0};
    // If you are interested, see https://tools.ietf.org/html/rfc6455
    const char expected_server_magic[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char expected_server_text[sizeof(client_key) + sizeof(expected_server_magic) + 1];
    strcpy((char *)expected_server_text, (char *)client_key);
    strcat((char *)expected_server_text, expected_server_magic);

    size_t key_len = strlen((char *)expected_server_text);
    esp_crypto_sha1(expected_server_text, key_len, expected_server_sha1);
    esp_crypto_base64_encode(expected_server_key, sizeof(expected_server_key),  &outlen, expected_server_sha1, sizeof(expected_server_sha1));
    expected_server_key[ (outlen < sizeof(expected_server_key)) ? outlen : (sizeof(expected_server_key) - 1) ] = 0;
    ESP_LOGD(TAG, "server key=%s, send_key=%s, expected_server_key=%s", (char *)server_key, (char *)client_key, expected_server_key);
    if (strncmp((char *)expected_server_key, (char *)server_key, server_key_len) != 0) {
        ESP_LOGE(TAG, "Invalid websocket key");
        return -1;
    }

    if (delim_ptr != NULL) {
        size_t delim_pos = delim_ptr - ws->buffer + sizeof(delimiter) - 1;
        size_t remaining_len = ws->buffer_len - delim_pos;
        if (remaining_len > 0) {
            memmove(ws->buffer, ws->buffer + delim_pos, remaining_len);
            ws->buffer_len = remaining_len;
        } else {
#ifdef CONFIG_WS_DYNAMIC_BUFFER
            free(ws->buffer);
            ws->buffer = NULL;
#endif
            ws->buffer_len = 0;
        }
    }

    return 0;
}

static int _ws_write(esp_transport_handle_t t, int opcode, int mask_flag, const char *b, int len, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    const char *buffer = b;
    char ws_header[MAX_WEBSOCKET_HEADER_SIZE];
    char *mask = NULL;
    int header_len = 0;

    if (len < 0 || (len > 0 && buffer == NULL)) {
        ESP_LOGE(TAG, "Invalid buffer or length");
        return -1;
    }

    int poll_write;
    if ((poll_write = esp_transport_poll_write(ws->parent, timeout_ms)) <= 0) {
        ESP_LOGE(TAG, "Error transport_poll_write(%d)", poll_write);
        return poll_write;
    }
    ws_header[header_len++] = opcode;

    if (len <= 125) {
        ws_header[header_len++] = (uint8_t)(len | mask_flag);
    } else if (len < 65536) {
        ws_header[header_len++] = WS_SIZE16 | mask_flag;
        ws_header[header_len++] = (uint8_t)(len >> 8);
        ws_header[header_len++] = (uint8_t)(len & 0xFF);
    } else {
        ws_header[header_len++] = WS_SIZE64 | mask_flag;
        /* Support maximum 4 bytes length */
        ws_header[header_len++] = 0; //(uint8_t)((len >> 56) & 0xFF);
        ws_header[header_len++] = 0; //(uint8_t)((len >> 48) & 0xFF);
        ws_header[header_len++] = 0; //(uint8_t)((len >> 40) & 0xFF);
        ws_header[header_len++] = 0; //(uint8_t)((len >> 32) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 24) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 16) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 8) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 0) & 0xFF);
    }

    if (mask_flag) {
        mask = &ws_header[header_len];
        ssize_t rc;
        if ((rc = getrandom(ws_header + header_len, 4, 0)) < 0) {
            ESP_LOGD(TAG, "getrandom() returned %zd", rc);
            return -1;
        }
        header_len += 4;
    }

    if (esp_transport_write(ws->parent, ws_header, header_len, timeout_ms) != header_len) {
        ESP_LOGE(TAG, "Error write header");
        return -1;
    }
    if (len == 0) {
        return 0;
    }

    if (!mask_flag) {
        return esp_transport_write(ws->parent, buffer, len, timeout_ms);
    }

    char masked_buf[WS_MASK_CHUNK_SIZE];
    int total_written = 0;
    while (total_written < len) {
        int chunk_len = len - total_written;
        if (chunk_len > WS_MASK_CHUNK_SIZE) {
            chunk_len = WS_MASK_CHUNK_SIZE;
        }
        for (int i = 0; i < chunk_len; ++i) {
            masked_buf[i] = (char)(buffer[total_written + i] ^ mask[(total_written + i) % 4]);
        }
        int ret = esp_transport_write(ws->parent, masked_buf, chunk_len, timeout_ms);
        if (ret < 0) {
            return ret;
        }
        total_written += ret;
        if (ret < chunk_len) {
            break;
        }
    }
    return total_written;
}

int esp_transport_ws_send_raw(esp_transport_handle_t t, ws_transport_opcodes_t opcode, const char *b, int len, int timeout_ms)
{
    uint8_t op_code = ws_get_bin_opcode(opcode);
    if (t == NULL) {
        ESP_LOGE(TAG, "Transport must be a valid ws handle");
        return ESP_ERR_INVALID_ARG;
    }
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->rx_failed) {
        return -1;
    }
    ESP_LOGD(TAG, "Sending raw ws message with opcode %d", op_code);
    return _ws_write(t, op_code, WS_MASK, b, len, timeout_ms);
}

static int ws_write(esp_transport_handle_t t, const char *b, int len, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->rx_failed) {
        return -1;
    }
    if (len == 0) {
        // Default transport write of zero length in ws layer sends out a ping message.
        // This behaviour could however be altered in IDF 5.0, since a separate API for sending
        // messages with user defined opcodes has been introduced.
        ESP_LOGD(TAG, "Write PING message");
        return _ws_write(t, WS_OPCODE_PING | WS_FIN, WS_MASK, NULL, 0, timeout_ms);
    }
    return _ws_write(t, WS_OPCODE_BINARY | WS_FIN, WS_MASK, b, len, timeout_ms);
}


static int ws_read_payload(esp_transport_handle_t t, char *buffer, int len, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);

    int bytes_to_read;
    int rlen = 0;

    if (ws->frame_state.bytes_remaining > len) {
        ESP_LOGD(TAG, "Actual data to receive (%d) are longer than ws buffer (%d)", ws->frame_state.bytes_remaining, len);
        bytes_to_read = len;

    } else {
        bytes_to_read = ws->frame_state.bytes_remaining;
    }

    // Receive and process payload
    if (bytes_to_read != 0 && (rlen = esp_transport_read_internal(ws, buffer, bytes_to_read, timeout_ms)) <= 0) {
        if (rlen < 0) {
            ESP_LOGE(TAG, "Error read data(%d)", rlen);
        }
        return rlen;
    }
    ws->frame_state.bytes_remaining -= rlen;
    return rlen;
}

/* Incremental UTF-8 validation (RFC 3629): rejects overlong forms, surrogates and code points above U+10FFFF */
static bool ws_utf8_validate(ws_utf8_state_t *s, const uint8_t *data, int len)
{
    for (int i = 0; i < len; i++) {
        uint8_t c = data[i];
        if (s->needed) {
            if (c < s->min || c > s->max) {
                return false;
            }
            s->needed--;
            s->min = 0x80;
            s->max = 0xBF;
        } else if (c >= 0x80) {
            s->min = 0x80;
            s->max = 0xBF;
            if (c >= 0xC2 && c <= 0xDF) {
                s->needed = 1;
            } else if (c >= 0xE0 && c <= 0xEF) {
                s->needed = 2;
                if (c == 0xE0) {
                    s->min = 0xA0;      // overlong
                } else if (c == 0xED) {
                    s->max = 0x9F;      // UTF-16 surrogates
                }
            } else if (c >= 0xF0 && c <= 0xF4) {
                s->needed = 3;
                if (c == 0xF0) {
                    s->min = 0x90;      // overlong
                } else if (c == 0xF4) {
                    s->max = 0x8F;      // above U+10FFFF
                }
            } else {
                return false;
            }
        }
    }
    return true;
}

/* RFC 6455 Section 7.1.7: fail the connection. Close the underlying transport and discard
 * any buffered input; reads, writes and polls return -1 until the next ws_connect. */
static int ws_fail_connection(transport_ws_t *ws)
{
    if (!ws->rx_failed) {
        ws->rx_failed = true;
#ifdef CONFIG_WS_DYNAMIC_BUFFER
        free(ws->buffer);
        ws->buffer = NULL;
#endif
        ws->buffer_len = 0;
        esp_transport_close(ws->parent);
    }
    return -1;
}

/* Validates a chunk of the current frame's payload; control frames are not part of the text message.
 * RFC 6455 Section 8.1: invalid UTF-8 fails the connection. */
static int ws_check_text_payload(transport_ws_t *ws, const char *data, int len)
{
    if (!ws->utf8_state.is_text || (ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME)) {
        return 0;
    }
    if (!ws_utf8_validate(&ws->utf8_state, (const uint8_t *)data, len) ||
            (ws->frame_state.fin && ws->frame_state.bytes_remaining == 0 && ws->utf8_state.needed)) {
        ESP_LOGE(TAG, "Invalid UTF-8 in text message - protocol violation");
        return ws_fail_connection(ws);
    }
    return 0;
}

/* RFC 6455 §7.4.1/§7.4.2: 1000-1003, 1007-1014 and 3000-4999 may appear in a
 * Close frame. Everything else (0-999, 1004-1006, 1015-2999, 5000+) fails the connection. */
static bool ws_close_code_valid(uint16_t code)
{
    return (code >= 1000 && code <= 1003) ||
           (code >= 1007 && code <= 1014) ||
           (code >= 3000 && code <= 4999);
}

/* RFC 6455 §5.5.1: an empty body is valid. A 1-byte body cannot hold a status
 * code and fails the connection. A forbidden status code (§7.4.1, §7.4.2)
 * fails the connection. The bytes after a 2-byte status code must be UTF-8.
 * The same check applies whether the CLOSE frame is handled here or returned
 * to the caller. */
static int ws_check_close_reason(transport_ws_t *ws, const char *buffer, int payload_len)
{
    if (ws->frame_state.opcode != WS_OPCODE_CLOSE || buffer == NULL || payload_len == 0) {
        return 0;
    }
    if (payload_len < (int)sizeof(uint16_t)) {
        ESP_LOGE(TAG, "CLOSE payload of length 1 - protocol violation");
        return ws_fail_connection(ws);
    }
    uint16_t code_network_order;
    memcpy(&code_network_order, buffer, sizeof(code_network_order));
    uint16_t code = ntohs(code_network_order);
    if (!ws_close_code_valid(code)) {
        ESP_LOGE(TAG, "CLOSE status code %u - protocol violation", code);
        return ws_fail_connection(ws);
    }
    ws_utf8_state_t reason_state = { 0 };
    if (!ws_utf8_validate(&reason_state, (const uint8_t *)buffer + sizeof(uint16_t),
                          payload_len - (int)sizeof(uint16_t)) || reason_state.needed) {
        ESP_LOGE(TAG, "Invalid UTF-8 in CLOSE reason - protocol violation");
        return ws_fail_connection(ws);
    }
    return 0;
}

static int esp_transport_read_exact_size(transport_ws_t *ws, char *buffer, int requested_len, int timeout_ms)
{
    int total_read = 0;
    int len = requested_len;

    while (len > 0) {
        int bytes_read = esp_transport_read_internal(ws, buffer, len, timeout_ms);

        if (bytes_read < 0) {
            return bytes_read; // Return error from the underlying read
        }

        if (bytes_read == 0) {
            // If we read 0 bytes, we return an error, since reading exact number of bytes resulted in a timeout operation
            ESP_LOGW(TAG, "Requested to read %d, actually read %d bytes", requested_len, total_read);
            return -1;
        }

        // Update buffer and remaining length
        buffer += bytes_read;
        len -= bytes_read;
        total_read += bytes_read;

        ESP_LOGV(TAG, "Read fragment of %d bytes", bytes_read);
    }
    return total_read;
}


/* Read and parse the WS header, determine length of payload */

static int ws_read_header(esp_transport_handle_t t, char *buffer, int len, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    int payload_len;

    char ws_header[MAX_WEBSOCKET_HEADER_SIZE];
    char *data_ptr = ws_header;
    int rlen;
    ws->frame_state.header_received = false;
    if (ws->buffer_len == 0) {
        int poll_read = esp_transport_poll_read(ws->parent, timeout_ms);
        if (poll_read <= 0) {
            return poll_read;
        }
    }

    // Receive and process header first (based on header size)
    int header = 2;
    if ((rlen = esp_transport_read_exact_size(ws, data_ptr, header, timeout_ms)) <= 0) {
        ESP_LOGE(TAG, "Error read data(%d)", rlen);
        return rlen;
    }
    ws->frame_state.header_received = true;
    ws->frame_state.fin = (*data_ptr & 0x80) != 0;
    ws->frame_state.opcode = (*data_ptr & 0x0F);
    uint8_t rsv = (*data_ptr & 0x70);
    data_ptr ++;
    bool mask = (*data_ptr & 0x80) != 0;
    payload_len = (*data_ptr & 0x7F);
    data_ptr++;
    ESP_LOGD(TAG, "Opcode: %d, mask: %d, len: %d, rsv: 0x%02X", ws->frame_state.opcode, mask, payload_len, rsv);

    // RFC 6455 Section 5.2: RSV bits MUST be 0 unless an extension is negotiated
    if (rsv != 0) {
        ESP_LOGE(TAG, "Non-zero RSV bits detected (rsv=0x%02X) - protocol violation, no extensions negotiated", rsv);
        return -1;
    }

    // RFC 6455 Section 5.1: a client MUST close the connection if it detects a masked frame
    if (mask) {
        ESP_LOGE(TAG, "Masked frame from server detected - protocol violation");
        return ws_fail_connection(ws);
    }

    // RFC 6455 Section 5.2: Validate opcode (only 0x0-0x2 for data, 0x8-0xA for control are defined)
    if ((ws->frame_state.opcode >= 0x3 && ws->frame_state.opcode <= 0x7) ||
        (ws->frame_state.opcode >= 0xB && ws->frame_state.opcode <= 0xF)) {
        ESP_LOGE(TAG, "Reserved opcode detected (opcode=0x%02X) - protocol violation", ws->frame_state.opcode);
        return -1;
    }

    // RFC 6455 Section 5.5: Control frames MUST NOT be fragmented
    if ((ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME) && !ws->frame_state.fin) {
        ESP_LOGE(TAG, "Fragmented control frame detected (opcode=0x%02X, fin=%d) - protocol violation",
                ws->frame_state.opcode, ws->frame_state.fin);
        return -1;
    }

    // RFC 6455 Section 5.4: Continuation frames are only valid inside a fragmented message, and a new
    // data message must not start before it completes. Control frames may be interleaved.
    if (!(ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME)) {
        if (ws->frame_state.opcode == WS_OPCODE_CONT && !ws->fragmented_msg_in_progress) {
            ESP_LOGE(TAG, "Continuation frame without a fragmented message in progress - protocol violation");
            return -1;
        }
        if (ws->frame_state.opcode != WS_OPCODE_CONT && ws->fragmented_msg_in_progress) {
            ESP_LOGE(TAG, "Data frame (opcode=0x%02X) received before fragmented message completed - protocol violation",
                     ws->frame_state.opcode);
            return -1;
        }
        ws->fragmented_msg_in_progress = !ws->frame_state.fin;
        if (ws->frame_state.opcode != WS_OPCODE_CONT) {
            ws->utf8_state = (ws_utf8_state_t) {
                .is_text = (ws->frame_state.opcode == WS_OPCODE_TEXT),
            };
        }
    }

    if (payload_len == 126) {
        // headerLen += 2;
        if ((rlen = esp_transport_read_exact_size(ws, data_ptr, header, timeout_ms)) <= 0) {
            ESP_LOGE(TAG, "Error read data(%d)", rlen);
            return rlen;
        }
        payload_len = (uint8_t)data_ptr[0] << 8 | (uint8_t)data_ptr[1];
    } else if (payload_len == 127) {
        // headerLen += 8;
        header = 8;
        if ((rlen = esp_transport_read_exact_size(ws, data_ptr, header, timeout_ms)) <= 0) {
            ESP_LOGE(TAG, "Error read data(%d)", rlen);
            return rlen;
        }

        if (data_ptr[0] != 0 || data_ptr[1] != 0 || data_ptr[2] != 0 || data_ptr[3] != 0 ||
            ((uint8_t)data_ptr[4] & 0x80)) {
            ESP_LOGE(TAG, "Payload length out of range");
            return -1;
        }
        payload_len = (int)((uint32_t)(uint8_t)data_ptr[4] << 24 |
                            (uint32_t)(uint8_t)data_ptr[5] << 16 |
                            (uint32_t)(uint8_t)data_ptr[6] << 8 |
                            (uint32_t)(uint8_t)data_ptr[7]);
    }
    // RFC 6455 Section 5.5: Control frames MUST have payload length of 125 bytes or less
    if ((ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME) && payload_len > 125) {
        ESP_LOGE(TAG, "Control frame with excessive payload detected (opcode=0x%02X, payload_len=%d) - protocol violation",
                 ws->frame_state.opcode, payload_len);
        return -1;
    }
    ws->frame_state.payload_len = payload_len;
    ws->frame_state.bytes_remaining = payload_len;

    return payload_len;
}

static int ws_handle_control_frame_internal(esp_transport_handle_t t, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    char *control_frame_buffer = NULL;
    int control_frame_buffer_len = 0;
    int payload_len = ws->frame_state.payload_len;
    int ret = 0;

    // If no new header reception in progress, or not a control frame
    // just pass 0 -> no need to handle control frames
    if (ws->frame_state.header_received == false ||
            !(ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME)) {
        return 0;
    }

    if (payload_len > WS_TRANSPORT_MAX_CONTROL_FRAME_BUFFER_LEN) {
        ESP_LOGE(TAG, "Not enough room for reading control frames (need=%d, max_allowed=%d)",
                ws->frame_state.payload_len, WS_TRANSPORT_MAX_CONTROL_FRAME_BUFFER_LEN);
        return -1;
    }

    // Now we can handle the control frame correctly (either zero payload, or a short one for which we allocate mem)
    control_frame_buffer_len = payload_len;
    if (control_frame_buffer_len > 0) {
        control_frame_buffer = malloc(control_frame_buffer_len);
        if (control_frame_buffer == NULL) {
            ESP_LOGE(TAG, "Cannot allocate buffer for control frames, need-%d", control_frame_buffer_len);
            return -1;
        }
    } else {
        control_frame_buffer_len = 0;
    }

    // read the payload of the control frame
    int actual_len = ws_read_payload(t, control_frame_buffer, control_frame_buffer_len, timeout_ms);
    if (actual_len != payload_len) {
        ESP_LOGE(TAG, "Control frame (opcode=%d) payload read failed (payload_len=%d, read_len=%d)",
                ws->frame_state.opcode, payload_len, actual_len);
        ret = -1;
        goto free_payload_buffer;
    }

    ret = esp_transport_ws_handle_control_frames(t, control_frame_buffer, control_frame_buffer_len, timeout_ms, false);

free_payload_buffer:
    free(control_frame_buffer);
    return ret > 0 ? 0 : ret; // We don't propagate control frames, pass 0 to upper layers

}

static int ws_read(esp_transport_handle_t t, char *buffer, int len, int timeout_ms)
{
    int rlen = 0;
    transport_ws_t *ws = esp_transport_get_context_data(t);

    if (ws->rx_failed) {
        return -1;
    }

    // If message exceeds buffer len then subsequent reads will skip reading header and read whatever is left of the payload
    if (ws->frame_state.bytes_remaining <= 0) {

        if ( (rlen = ws_read_header(t, buffer, len, timeout_ms)) < 0) {
            // A protocol violation or read error leaves the stream at an unknown offset
            return ws_fail_connection(ws);
        }

        // If the new opcode is a control frame and we don't pass it to the app
        //  - try to handle it internally using the application buffer
        if (ws->frame_state.header_received && (ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME) &&
                ws->propagate_control_frames == false) {
            // automatically handle only 0 payload frames and make the transport read to return 0 on success
            // which might be interpreted as timeouts
            if (ws_handle_control_frame_internal(t, timeout_ms) < 0) {
                return ws_fail_connection(ws);
            }
            return 0;
        }

        // Read the full control frame payload into the caller's buffer in one shot.
        // This prevents the client from receiving the payload in chunks and
        // incorrectly echoing only the last chunk as a PONG response.
        if ((ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME) && ws->frame_state.payload_len > 0) {
            int payload_len = ws->frame_state.payload_len;
            if (payload_len > len) {
                ESP_LOGE(TAG, "Control frame payload (%d) exceeds caller buffer (%d)", payload_len, len);
                return ws_fail_connection(ws);
            }
            int bytes_read = esp_transport_read_exact_size(ws, buffer, payload_len, timeout_ms);
            if (bytes_read != payload_len) {
                ESP_LOGE(TAG, "Control frame payload read failed (expected=%d, got=%d)", payload_len, bytes_read);
                return ws_fail_connection(ws);
            }
            ws->frame_state.bytes_remaining = 0;
            if (ws_check_close_reason(ws, buffer, payload_len) < 0) {
                return -1;
            }
            return payload_len;
        }

        if (rlen == 0) {
            ws->frame_state.bytes_remaining = 0;
            // An empty final frame can still end a text message inside a UTF-8 sequence
            if (ws->frame_state.header_received && !(ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME) &&
                    ws_check_text_payload(ws, NULL, 0) < 0) {
                return -1;
            }
            return 0; // timeout
        }
    }

    if (ws->frame_state.payload_len) {
        if ( (rlen = ws_read_payload(t, buffer, len, timeout_ms)) <= 0) {
            if (rlen < 0) {
                ESP_LOGE(TAG, "Error reading payload data(%d)", rlen);
                return ws_fail_connection(ws);
            }
            return rlen;
        }
        if (ws_check_text_payload(ws, buffer, rlen) < 0) {
            /* Leave bytes_remaining set so the unread tail is not parsed as a new header.
             * The connection has been failed: further reads and writes return -1 until ws_connect.
             */
            return -1;
        }
    }

    return rlen;
}


static int ws_poll_read(esp_transport_handle_t t, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->rx_failed) {
        return -1;
    }
    if (ws->buffer_len > 0) {
        ESP_LOGD(TAG, "ws_poll_read: buffered data available (%zu bytes)", ws->buffer_len);
        return 1;
    }
    return esp_transport_poll_read(ws->parent, timeout_ms);
}

static int ws_poll_write(esp_transport_handle_t t, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->rx_failed) {
        return -1;
    }
    return esp_transport_poll_write(ws->parent, timeout_ms);;
}

static int ws_close(esp_transport_handle_t t)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    return esp_transport_close(ws->parent);
}

static esp_err_t ws_destroy(esp_transport_handle_t t)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    free(ws->buffer);
    free(ws->redir_host);
    free(ws->path);
    free(ws->sub_protocol);
    free(ws->user_agent);
    free(ws->headers);
    free(ws->auth);
    free(ws);
    return 0;
}
static esp_err_t internal_esp_transport_ws_set_path(esp_transport_handle_t t, const char *path)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->path) {
        free(ws->path);
    }
    if (path == NULL) {
        ws->path = NULL;
        return ESP_OK;
    }
    ws->path = strdup(path);
    if (ws->path == NULL) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void esp_transport_ws_set_path(esp_transport_handle_t t, const char *path)
{
    esp_err_t err = internal_esp_transport_ws_set_path(t, path);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_transport_ws_set_path has internally failed with err=%d", err);
    }
}

static int ws_get_socket(esp_transport_handle_t t)
{
    if (t) {
        transport_ws_t *ws = esp_transport_get_context_data(t);
        if (ws) {
            return esp_transport_get_socket(ws->parent);
        }
    }
    return -1;
}

esp_transport_handle_t esp_transport_ws_init(esp_transport_handle_t parent_handle)
{
    if (parent_handle == NULL) {
    ESP_LOGE(TAG, "Invalid parent ptotocol");
    return NULL;
    }
    esp_transport_handle_t t = esp_transport_init();
    if (t == NULL) {
        return NULL;
    }
    transport_ws_t *ws = calloc(1, sizeof(transport_ws_t));
    ESP_TRANSPORT_MEM_CHECK(TAG, ws, {
        esp_transport_destroy(t);
        return NULL;
    });
    ws->parent = parent_handle;
    t->foundation = parent_handle->foundation;


    ws->path = strdup("/");
    ESP_TRANSPORT_MEM_CHECK(TAG, ws->path, {
        free(ws);
        esp_transport_destroy(t);
        return NULL;
    });
    ws->buffer = malloc(WS_BUFFER_SIZE);
    ESP_TRANSPORT_MEM_CHECK(TAG, ws->buffer, {
        free(ws->path);
        free(ws);
        esp_transport_destroy(t);
        return NULL;
    });

    esp_transport_set_func(t, ws_connect, ws_read, ws_write, ws_close, ws_poll_read, ws_poll_write, ws_destroy);
    // websocket underlying transfer is the payload transfer handle
    esp_transport_set_parent_transport_func(t, ws_get_payload_transport_handle);

    esp_transport_set_context_data(t, ws);
    t->_get_socket = ws_get_socket;
    return t;
}

esp_err_t esp_transport_ws_set_subprotocol(esp_transport_handle_t t, const char *sub_protocol)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->sub_protocol) {
        free(ws->sub_protocol);
    }
    if (sub_protocol == NULL) {
        ws->sub_protocol = NULL;
        return ESP_OK;
    }
    ws->sub_protocol = strdup(sub_protocol);
    if (ws->sub_protocol == NULL) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t esp_transport_ws_set_user_agent(esp_transport_handle_t t, const char *user_agent)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->user_agent) {
        free(ws->user_agent);
    }
    if (user_agent == NULL) {
        ws->user_agent = NULL;
        return ESP_OK;
    }
    ws->user_agent = strdup(user_agent);
    if (ws->user_agent == NULL) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t esp_transport_ws_set_headers(esp_transport_handle_t t, const char *headers)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->headers) {
        free(ws->headers);
    }
    if (headers == NULL) {
        ws->headers = NULL;
        return ESP_OK;
    }
    ws->headers = strdup(headers);
    if (ws->headers == NULL) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t esp_transport_ws_set_header_hook(esp_transport_handle_t t, ws_header_hook_t hook, void * user_context)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (hook == NULL) {
        ESP_LOGE(TAG, "Header hook is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGV(TAG, "User has context: %s", user_context != NULL ? "true" : "false");

    transport_ws_t *ws = esp_transport_get_context_data(t);
    ws->header_hook = hook;
    ws->header_user_context = user_context;
    return ESP_OK;
}

esp_err_t esp_transport_ws_set_auth(esp_transport_handle_t t, const char *auth)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->auth) {
        free(ws->auth);
    }
    if (auth == NULL) {
        ws->auth = NULL;
        return ESP_OK;
    }
    ws->auth = strdup(auth);
    if (ws->auth == NULL) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t esp_transport_ws_set_response_headers(esp_transport_handle_t t, char *response_header, size_t response_header_len)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (response_header != NULL && response_header_len == 0) {
        ESP_LOGE(TAG, "Invalid response header length");
        return ESP_ERR_INVALID_ARG;
    }

    transport_ws_t *ws = esp_transport_get_context_data(t);

    if (ws == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    ws->response_header = response_header;
    ws->response_header_len = response_header_len;
    return ESP_OK;
}

esp_err_t esp_transport_ws_set_config(esp_transport_handle_t t, const esp_transport_ws_config_t *config)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (config->ws_path) {
        err = internal_esp_transport_ws_set_path(t, config->ws_path);
        ESP_TRANSPORT_ERR_OK_CHECK(TAG, err, return err;)
    }
    if (config->sub_protocol) {
        err = esp_transport_ws_set_subprotocol(t, config->sub_protocol);
        ESP_TRANSPORT_ERR_OK_CHECK(TAG, err, return err;)
    }
    if (config->user_agent) {
        err = esp_transport_ws_set_user_agent(t, config->user_agent);
        ESP_TRANSPORT_ERR_OK_CHECK(TAG, err, return err;)
    }
    if (config->headers) {
        err = esp_transport_ws_set_headers(t, config->headers);
        ESP_TRANSPORT_ERR_OK_CHECK(TAG, err, return err;)
    }
    if (config->header_hook || config->header_user_context) {
        err = esp_transport_ws_set_header_hook(t, config->header_hook, config->header_user_context);
        ESP_TRANSPORT_ERR_OK_CHECK(TAG, err, return err;)
    }
    if (config->auth) {
        err = esp_transport_ws_set_auth(t, config->auth);
        ESP_TRANSPORT_ERR_OK_CHECK(TAG, err, return err;)
    }
    if(config->response_headers) {
        err = esp_transport_ws_set_response_headers(t, config->response_headers, config->response_headers_len);
        ESP_TRANSPORT_ERR_OK_CHECK(TAG, err, return err;)
    }

    ws->propagate_control_frames = config->propagate_control_frames;

    return err;
}

bool esp_transport_ws_get_fin_flag(esp_transport_handle_t t)
{
transport_ws_t *ws = esp_transport_get_context_data(t);
return ws->frame_state.fin;
}

int esp_transport_ws_get_upgrade_request_status(esp_transport_handle_t t)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    return ws->http_status_code;
}

char* esp_transport_ws_get_redir_uri(esp_transport_handle_t t)
{
    if (!t) {
        ESP_LOGE(TAG, "Invalid Transport handle (null)");
        return NULL;
    }

    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (!ws) {
        ESP_LOGE(TAG, "Invalid ws context data (null)");
        return NULL;
    }

    return ws->redir_host;
}

ws_transport_opcodes_t esp_transport_ws_get_read_opcode(esp_transport_handle_t t)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    if (ws->frame_state.header_received) {
        // convert the header byte to enum if correctly received
        return (ws_transport_opcodes_t)ws->frame_state.opcode;
    }
    return WS_TRANSPORT_OPCODES_NONE;
}

int esp_transport_ws_get_read_payload_len(esp_transport_handle_t t)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    return ws->frame_state.payload_len;
}

static int esp_transport_ws_handle_control_frames(esp_transport_handle_t t, char *buffer, int len, int timeout_ms, bool client_closed)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);

    // If no new header reception in progress, or not a control frame
    // just pass 0 -> no need to handle control frames
    if (ws->frame_state.header_received == false ||
            !(ws->frame_state.opcode & WS_OPCODE_CONTROL_FRAME)) {
        return 0;
    }
    int actual_len;
    int payload_len = ws->frame_state.payload_len;

    ESP_LOGD(TAG, "Handling control frame with %d bytes payload", payload_len);
    if (payload_len > len) {
        ESP_LOGE(TAG, "Not enough room for processing the payload (need=%d, available=%d)", payload_len, len);
        ws->frame_state.bytes_remaining = payload_len - len;
        return -1;
    }

    if (ws->frame_state.opcode == WS_OPCODE_PING) {
        // handle PING frames internally: just send a PONG with the same payload
        actual_len = _ws_write(t, WS_OPCODE_PONG | WS_FIN, WS_MASK, buffer,
                            payload_len, timeout_ms);
        if (actual_len != payload_len) {
            ESP_LOGE(TAG, "PONG send failed (payload_len=%d, written_len=%d)", payload_len, actual_len);
            return -1;
        }
        ESP_LOGD(TAG, "PONG sent correctly (payload_len=%d)", payload_len);

        // control frame handled correctly, reset the flag indicating new header received
        ws->frame_state.header_received = false;
        return 0;

    } else if (ws->frame_state.opcode == WS_OPCODE_CLOSE) {
        // handle CLOSE by the server: send a zero payload frame
        if (ws_check_close_reason(ws, buffer, payload_len) < 0) {
            return -1;
        }
        if (buffer && payload_len >= (int)sizeof(uint16_t)) {     // if a status code is present, print it out
            uint16_t code_network_order;
            memcpy(&code_network_order, buffer, sizeof(code_network_order));
            ESP_LOGI(TAG, "Got CLOSE frame with status code=%u", ntohs(code_network_order));
        }

        if (client_closed == false) {
            // Only echo the closing frame if not initiated by the client
            if (_ws_write(t, WS_OPCODE_CLOSE | WS_FIN, WS_MASK, NULL, 0, timeout_ms) < 0) {
                ESP_LOGE(TAG, "Sending CLOSE frame with 0 payload failed");
                return -1;
            }
            ESP_LOGD(TAG, "CLOSE frame with no payload sent correctly");
        }

        // control frame handled correctly, reset the flag indicating new header received
        ws->frame_state.header_received = false;
        int ret = esp_transport_poll_connection_closed(ws->parent, timeout_ms);
        if (ret == 0) {
            ESP_LOGW(TAG, "Connection cannot be terminated gracefully within timeout=%d", timeout_ms);
            return -1;
        }
        if (ret < 0) {
            ESP_LOGW(TAG, "Connection terminated while waiting for clean TCP close");
            return -1;
        }
        ESP_LOGI(TAG, "Connection terminated gracefully");
        return 1;
    } else if (ws->frame_state.opcode == WS_OPCODE_PONG) {
        // handle PONG: just indicate return code
        ESP_LOGD(TAG, "Received PONG frame with payload=%d", payload_len);
        // control frame handled correctly, reset the flag indicating new header received
        ws->frame_state.header_received = false;
        return 2;
    }
    return 0;
}

int esp_transport_ws_poll_connection_closed(esp_transport_handle_t t, int timeout_ms)
{
    transport_ws_t *ws = esp_transport_get_context_data(t);
    return esp_transport_poll_connection_closed(ws->parent, timeout_ms);
}
