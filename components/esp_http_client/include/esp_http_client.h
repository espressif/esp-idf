/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _ESP_HTTP_CLIENT_H
#define _ESP_HTTP_CLIENT_H

#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"
#include <stdint.h>
#include "esp_err.h"
#include "esp_key_config.h"
#include <sys/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DEFAULT_HTTP_BUF_SIZE (512)

#include "esp_event.h"
ESP_EVENT_DECLARE_BASE(ESP_HTTP_CLIENT_EVENT);

typedef struct esp_http_client *esp_http_client_handle_t;
typedef struct esp_http_client_event *esp_http_client_event_handle_t;

#if CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT
// Forward declares transport handle item to keep the dependency private (even if ENABLE_CUSTOM_TRANSPORT=y)
struct esp_transport_item_t;
#endif

/**
 * @brief   HTTP Client events id
 */
typedef enum {
    HTTP_EVENT_ERROR = 0,       /*!< This event occurs when there are any errors during execution.
                                     error holds the esp_err_t the failing call returns. data is the
                                     transport's esp_tls_error_handle_t (NULL when no transport was
                                     selected yet) with what the transport recorded: last_error, and
                                     the TLS detail in esp_tls_error_code and esp_tls_flags */
    HTTP_EVENT_ON_CONNECTED,    /*!< Once the HTTP has been connected to the server, no data exchange has been performed */
    HTTP_EVENT_HEADERS_SENT,     /*!< After sending all the headers to the server */
    HTTP_EVENT_HEADER_SENT = HTTP_EVENT_HEADERS_SENT, /*!< This header has been kept for backward compatibility
                                                           and will be deprecated in future versions esp-idf */
    HTTP_EVENT_ON_HEADER,       /*!< Occurs when receiving each header sent from the server, interim (1xx) responses included */
    HTTP_EVENT_ON_HEADERS_COMPLETE, /*!< Occurs when all headers are received on the client side */
    HTTP_EVENT_ON_STATUS_CODE,  /*!< Occurs when receiving the HTTP status code from the server, not for interim (1xx) responses */
    HTTP_EVENT_ON_DATA,         /*!< Occurs when receiving data from the server, possibly multiple portions of the packet */
    HTTP_EVENT_ON_FINISH,       /*!< Occurs when complete data is received */
    HTTP_EVENT_DISCONNECTED,    /*!< The connection has been disconnected */
    HTTP_EVENT_REDIRECT,        /*!< Intercepting HTTP redirects to handle them manually */
} esp_http_client_event_id_t;

/**
 * @brief      HTTP Client events data
 */
typedef struct esp_http_client_event {
    esp_http_client_event_id_t event_id;    /*!< event_id, to know the cause of the event */
    esp_http_client_handle_t client;        /*!< esp_http_client_handle_t context */
    void *data;                             /*!< data of the event, see the event_id description */
    int data_len;                           /*!< data length of data */
    void *user_data;                        /*!< user_data context, from esp_http_client_config_t user_data */
    char *header_key;                       /*!< For HTTP_EVENT_ON_HEADER event_id, it's store current http header key */
    char *header_value;                     /*!< For HTTP_EVENT_ON_HEADER event_id, it's store current http header value */
    esp_err_t error;                        /*!< For HTTP_EVENT_ERROR: the esp_err_t the failing call returns: an ESP_ERR_HTTP_* code,
                                                 ESP_FAIL where the call reports a plain failure (for example a failed POST body write),
                                                 or the esp_err_t of a failed connect or prepare (ESP_ERR_INVALID_ARG,
                                                 ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM). ESP_OK for every other event */
} esp_http_client_event_t;

/**
 * @brief      Argument structure for HTTP_EVENT_ON_DATA event
 */
typedef struct esp_http_client_on_data {
    esp_http_client_handle_t client;    /*!< Client handle */
    int64_t data_process;               /*!< Total data processed */
} esp_http_client_on_data_t;

/**
 * @brief      Argument structure for HTTP_EVENT_REDIRECT event
 */
typedef struct esp_http_client_redirect_event_data {
    esp_http_client_handle_t client;    /*!< Client handle */
    int status_code;                    /*!< Status Code */
} esp_http_client_redirect_event_data_t;

/**
 * @brief      HTTP Client transport
 */
typedef enum {
    HTTP_TRANSPORT_UNKNOWN = 0x0,   /*!< Unknown */
    HTTP_TRANSPORT_OVER_TCP,        /*!< Transport over tcp */
    HTTP_TRANSPORT_OVER_SSL,        /*!< Transport over ssl */
} esp_http_client_transport_t;

/*
* @brief TLS Protocol version
*/
typedef enum {
   ESP_HTTP_CLIENT_TLS_VER_ANY = 0,         /* No preference */
   ESP_HTTP_CLIENT_TLS_VER_TLS_1_2 = 0x1,   /* (D)TLS 1.2 */
   ESP_HTTP_CLIENT_TLS_VER_TLS_1_3 = 0x2,   /* (D)TLS 1.3 */
   ESP_HTTP_CLIENT_TLS_VER_MAX,             /* to indicate max */
} esp_http_client_proto_ver_t;

typedef esp_err_t (*http_event_handle_cb)(esp_http_client_event_t *evt);

/**
 * @brief ECDSA curve options for TLS connections
 */
typedef enum {
    ESP_HTTP_CLIENT_ECDSA_CURVE_SECP256R1 = 0,   /*!< Use SECP256R1 curve */
#if SOC_ECDSA_SUPPORT_CURVE_P384
    ESP_HTTP_CLIENT_ECDSA_CURVE_SECP384R1,       /*!< Use SECP384R1 curve */
#endif
    ESP_HTTP_CLIENT_ECDSA_CURVE_MAX,            /*!< to indicate max */
} esp_http_client_ecdsa_curve_t;

/**
 * @brief HTTP method
 */
typedef enum {
    HTTP_METHOD_GET = 0,    /*!< HTTP GET Method */
    HTTP_METHOD_POST,       /*!< HTTP POST Method */
    HTTP_METHOD_PUT,        /*!< HTTP PUT Method */
    HTTP_METHOD_PATCH,      /*!< HTTP PATCH Method */
    HTTP_METHOD_DELETE,     /*!< HTTP DELETE Method */
    HTTP_METHOD_HEAD,       /*!< HTTP HEAD Method */
    HTTP_METHOD_NOTIFY,     /*!< HTTP NOTIFY Method */
    HTTP_METHOD_SUBSCRIBE,  /*!< HTTP SUBSCRIBE Method */
    HTTP_METHOD_UNSUBSCRIBE,/*!< HTTP UNSUBSCRIBE Method */
    HTTP_METHOD_OPTIONS,    /*!< HTTP OPTIONS Method */
    HTTP_METHOD_COPY,       /*!< HTTP COPY Method */
    HTTP_METHOD_MOVE,       /*!< HTTP MOVE Method */
    HTTP_METHOD_LOCK,       /*!< HTTP LOCK Method */
    HTTP_METHOD_UNLOCK,     /*!< HTTP UNLOCK Method */
    HTTP_METHOD_PROPFIND,   /*!< HTTP PROPFIND Method */
    HTTP_METHOD_PROPPATCH,  /*!< HTTP PROPPATCH Method */
    HTTP_METHOD_MKCOL,      /*!< HTTP MKCOL Method */
    HTTP_METHOD_REPORT,     /*!< HTTP REPORT Method */
    HTTP_METHOD_MAX,
} esp_http_client_method_t;

/**
 * @brief HTTP Authentication type
 */
typedef enum {
    HTTP_AUTH_TYPE_NONE = 0,    /*!< No authention */
    HTTP_AUTH_TYPE_BASIC,       /*!< HTTP Basic authentication */
    HTTP_AUTH_TYPE_DIGEST,      /*!< HTTP Digest authentication */
} esp_http_client_auth_type_t;

/*
* @brief HTTP Address type
*/
typedef enum {
    HTTP_ADDR_TYPE_UNSPEC = AF_UNSPEC,      /**< Unspecified address family. */
    HTTP_ADDR_TYPE_INET = AF_INET,          /**< IPv4 address family. */
    HTTP_ADDR_TYPE_INET6 = AF_INET6,        /**< IPv6 address family. */
} esp_http_client_addr_type_t;

typedef enum {
    HTTP_TLS_DYN_BUF_RX_STATIC = 1,     /*!< Strategy to disable dynamic RX buffer allocations and convert to static allocation post-handshake, reducing memory fragmentation */
    HTTP_TLS_DYN_BUF_STRATEGY_MAX,      /*!< to indicate max */
} esp_http_client_tls_dyn_buf_strategy_t;

/**
 * @brief HTTP Client states
 */
typedef enum {
    HTTP_STATE_UNINIT = 0,              /*!< HTTP client uninitialized */
    HTTP_STATE_INIT,                    /*!< HTTP client initialized */
    HTTP_STATE_CONNECTING,              /*!< HTTP client connecting to server */
    HTTP_STATE_CONNECTED,               /*!< HTTP client connected to server */
    HTTP_STATE_REQ_COMPLETE_HEADER,     /*!< HTTP request headers sent */
    HTTP_STATE_REQ_COMPLETE_DATA,       /*!< HTTP request data sent */
    HTTP_STATE_RES_COMPLETE_HEADER,     /*!< HTTP response headers received */
    HTTP_STATE_RES_ON_DATA_START,       /*!< HTTP response data started */
    HTTP_STATE_RES_COMPLETE_DATA,       /*!< HTTP response data completed */
    HTTP_STATE_CLOSE                    /*!< HTTP client connection closed */
} esp_http_state_t;

/**
 * @brief HTTP configuration
 */
typedef struct {
    const char                  *url;                /*!< HTTP URL, the information on the URL is most important, it overrides the other fields below, if any */
    const char                  *host;               /*!< Domain or IP as string. Must not contain CR or LF */
    int                         port;                /*!< Port to connect, default depend on esp_http_client_transport_t (80 or 443) */
    const char                  *username;           /*!< Using for Http authentication */
    const char                  *password;           /*!< Using for Http authentication */
    esp_http_client_auth_type_t auth_type;           /*!< Http authentication type, see `esp_http_client_auth_type_t` */
    const char                  *path;               /*!< HTTP Path, if not set, default is `/`. Must not contain CR or LF */
    const char                  *query;              /*!< HTTP query. Must not contain CR or LF */
    union {
        const char              *cert_pem;           /*!< SSL server certification, PEM format as string, if the client requires to verify server */
        const char              *cert_der;           /*!< SSL server certification, DER format as binary, if the client requires to verify server */
    };
    size_t                      cert_len;            /*!< Length of the buffer pointed to by cert_pem or cert_der.
                                                     PEM Certificate - Length of the buffer pointed to by cert_pem. Length should be the length of the certificate including NULL terminator or 0.
                                                     DER Certificate - Length of the buffer pointed to by cert_der. Should be the length of the certificate. */
    union {
        const char              *client_cert_pem;    /*!< SSL client certification, PEM format as string, if the server requires to verify client */
        const char              *client_cert_der;    /*!< SSL client certification, DER format as binary, if the server requires to verify client */
    };
    size_t                      client_cert_len;     /*!< Length of the buffer pointed to by client_cert_pem or client_cert_der.
                                                     PEM Certificate - Length of the buffer pointed to by client_cert_pem. Length should be the length of the certificate including NULL terminator or 0.
                                                     DER Certificate - Length of the buffer pointed to by client_cert_der. Should be the length of the certificate. */
    const char                  *client_key_pem;     /*!< SSL client key, PEM format as string, if the server requires to verify client */
    size_t                      client_key_len;      /*!< Length of the buffer pointed to by client_key_pem. May be 0 for null-terminated pem */
    const esp_key_config_t      *client_key;         /*!< Unified client key configuration. Takes precedence over client_key_pem when set */
    const char                  *client_key_password;      /*!< Client key decryption password string */
    size_t                      client_key_password_len;   /*!< String length of the password pointed to by client_key_password */
    esp_http_client_proto_ver_t tls_version;         /*!< TLS protocol version of the connection, e.g., TLS 1.2, TLS 1.3 (default - no preference) */
#ifdef CONFIG_MBEDTLS_HARDWARE_ECDSA_SIGN
    bool                        use_ecdsa_peripheral;       /*!< Use ECDSA peripheral to use private key. */
    uint8_t                     ecdsa_key_efuse_blk;        /*!< The efuse block where ECDSA key is stored. For SECP384R1 curve, if two blocks are used, set this to the low block and use ecdsa_key_efuse_blk_high for the high block. */
    uint8_t                     ecdsa_key_efuse_blk_high;   /*!< The high efuse block for ECDSA key (used only for SECP384R1 curve). If not set (0), only ecdsa_key_efuse_blk is used. */
    esp_http_client_ecdsa_curve_t       ecdsa_curve;        /*!< ECDSA curve to use (SECP256R1 or SECP384R1) */
#endif
    const char                  *user_agent;         /*!< The User Agent string to send with HTTP requests */
    esp_http_client_method_t    method;                   /*!< HTTP Method */
    int                         timeout_ms;               /*!< Network timeout in milliseconds. 0 defaults to 5 seconds */
    bool                        disable_auto_redirect;    /*!< Disable HTTP automatic redirects */
    int                         max_redirection_count;    /*!< Max number of redirections on receiving HTTP redirect status code, using default value if zero*/
    int                         max_authorization_retries;    /*!< Max connection retries on receiving HTTP unauthorized status code, using default value if zero. Disables authorization retry if -1*/
    int                         max_interim_responses;    /*!< Max number of interim (1xx) responses accepted before the final response of a request, using default value (10) if zero. A negative value rejects any interim response */
    http_event_handle_cb        event_handler;             /*!< HTTP Event Handle */
    esp_http_client_transport_t transport_type;           /*!< HTTP transport type, see `esp_http_client_transport_t` */
    int                         buffer_size;              /*!< HTTP receive buffer size */
    int                         buffer_size_tx;           /*!< HTTP transmit buffer size */
    void                        *user_data;               /*!< HTTP user_data context */
    bool                        is_async;                 /*!< Set asynchronous mode, only supported with HTTPS for now */
    bool                        use_global_ca_store;      /*!< Use a global ca_store for all the connections in which this bool is set. */
    bool                        skip_cert_common_name_check;    /*!< Skip any validation of server certificate CN field */
    const char                  *common_name;             /*!< Pointer to the string containing server certificate common name.
                                                               If non-NULL, server certificate CN must match this name,
                                                               If NULL, server certificate CN must match hostname. */
    esp_err_t (*crt_bundle_attach)(void *conf);      /*!< Function pointer to esp_crt_bundle_attach. Enables the use of certification
                                                          bundle for server verification, must be enabled in menuconfig */
    bool                        keep_alive_enable;   /*!< Enable keep-alive timeout */
    int                         keep_alive_idle;     /*!< Keep-alive idle time. Default is 5 (second) */
    int                         keep_alive_interval; /*!< Keep-alive interval time. Default is 5 (second) */
    int                         keep_alive_count;    /*!< Keep-alive packet retry send count. Default is 3 counts */
    struct ifreq                *if_name;            /*!< The name of interface for data to go through. Use the default interface without setting */
#if CONFIG_ESP_HTTP_CLIENT_ENABLE_HTTPS
    const char                  **alpn_protos;       /*!< Application protocols required for HTTP2. If HTTP2/ALPN support is required, a list of protocols that should be negotiated. The format is length followed by protocol
                                                     name. For the most common cases the following is ok: const char **alpn_protos = { "h2", NULL }; - where 'h2' is the protocol name */
    const int                   *ciphersuites_list;  /*!< Pointer to a zero-terminated array of IANA identifiers of TLS ciphersuites.
                                                          The array is not copied. It must stay valid until the client is cleaned up.
                                                          Please check the list validity by esp_tls_get_ciphersuites_list() API.
                                                          NULL keeps the default ciphersuites. */
    const uint16_t              *groups_list;        /*!< Pointer to a zero-terminated array of IANA identifiers of TLS supported groups,
                                                          the named groups that are used for key exchange. The array is not copied. It must
                                                          stay valid until the client is cleaned up. Please check the list validity by
                                                          esp_tls_get_supported_groups_list() API. NULL keeps the default groups. */
#endif
#if CONFIG_ESP_TLS_USE_DS_PERIPHERAL
    void *ds_data;                          /*!< Pointer for digital signature peripheral context, see ESP-TLS Documentation for more details */
#endif
#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    bool save_client_session;
#endif
#if CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT
    struct esp_transport_item_t *transport;
#endif
    esp_http_client_addr_type_t addr_type;  /*!< Address type used in http client configurations */

#if CONFIG_MBEDTLS_DYNAMIC_BUFFER
    esp_http_client_tls_dyn_buf_strategy_t tls_dyn_buf_strategy; /*!< TLS dynamic buffer strategy */
#endif
} esp_http_client_config_t;

/**
 * Enum for the HTTP status codes.
 */
typedef enum {
    /* 2xx - Success */
    HttpStatus_Ok                = 200,
    HttpStatus_NoContent         = 204,
    HttpStatus_PartialContent    = 206,

    /* 3xx - Redirection */
    HttpStatus_MultipleChoices   = 300,
    HttpStatus_MovedPermanently  = 301,
    HttpStatus_Found             = 302,
    HttpStatus_SeeOther          = 303,
    HttpStatus_NotModified       = 304,
    HttpStatus_TemporaryRedirect = 307,
    HttpStatus_PermanentRedirect = 308,

    /* 4xx - Client Error */
    HttpStatus_BadRequest        = 400,
    HttpStatus_Unauthorized      = 401,
    HttpStatus_Forbidden         = 403,
    HttpStatus_NotFound          = 404,
    HttpStatus_RangeNotSatisfiable = 416,

    /* 5xx - Server Error */
    HttpStatus_InternalError     = 500
} HttpStatus_Code;

#define ESP_ERR_HTTP_BASE               (0x7000)                    /*!< Starting number of HTTP error codes */
#define ESP_ERR_HTTP_MAX_REDIRECT       (ESP_ERR_HTTP_BASE + 1)     /*!< The error exceeds the number of HTTP redirects */
#define ESP_ERR_HTTP_CONNECT            (ESP_ERR_HTTP_BASE + 2)     /*!< Error open the HTTP connection */
#define ESP_ERR_HTTP_WRITE_DATA         (ESP_ERR_HTTP_BASE + 3)     /*!< Error write HTTP data */
#define ESP_ERR_HTTP_FETCH_HEADER       (ESP_ERR_HTTP_BASE + 4)     /*!< Error read HTTP header from server */
#define ESP_ERR_HTTP_INVALID_TRANSPORT  (ESP_ERR_HTTP_BASE + 5)     /*!< There are no transport support for the input scheme */
#define ESP_ERR_HTTP_CONNECTING         (ESP_ERR_HTTP_BASE + 6)     /*!< HTTP connection hasn't been established yet */
#define ESP_ERR_HTTP_EAGAIN             (ESP_ERR_HTTP_BASE + 7)     /*!< Mapping of errno EAGAIN to esp_err_t */
#define ESP_ERR_HTTP_CONNECTION_CLOSED  (ESP_ERR_HTTP_BASE + 8)     /*!< Read FIN from peer and the connection closed */
#define ESP_ERR_HTTP_NOT_MODIFIED       (ESP_ERR_HTTP_BASE + 9)     /*!< HTTP 304 Not Modified, no update available */
#define ESP_ERR_HTTP_RANGE_NOT_SATISFIABLE (ESP_ERR_HTTP_BASE + 10) /*!< HTTP 416 Range Not Satisfiable, requested range in header is incorrect */
#define ESP_ERR_HTTP_READ_TIMEOUT       (ESP_ERR_HTTP_BASE + 11)    /*!< HTTP data read timeout */
#define ESP_ERR_HTTP_INCOMPLETE_DATA    (ESP_ERR_HTTP_BASE + 12)    /*!< Incomplete data received, less than Content-Length or last chunk */
#define ESP_ERR_HTTP_REDIRECT_DOWNGRADE (ESP_ERR_HTTP_BASE + 13)   /*!< HTTPS origin redirected to a non-HTTPS scheme (downgrade blocked) */
#define ESP_ERR_HTTP_HEADER_TOO_LONG    (ESP_ERR_HTTP_BASE + 14)   /*!< A single request header is larger than buffer_size_tx and cannot be sent (only when CONFIG_ESP_HTTP_CLIENT_STRICT_HEADER_BUFFER is enabled) */

/**
 * @brief      Start a HTTP session
 *             This function must be the first function to call,
 *             and it returns a esp_http_client_handle_t that you must use as input to other functions in the interface.
 *             This call MUST have a corresponding call to esp_http_client_cleanup when the operation is complete.
 *
 * @param[in]  config   The configurations, see `http_client_config_t`
 *
 * @return
 *     - `esp_http_client_handle_t`
 *     - NULL if any errors
 */
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);

/**
 * @brief      Invoke this function after `esp_http_client_init` and all the options calls are made, and will perform the
 *             transfer as described in the options. It must be called with the same esp_http_client_handle_t as input as the esp_http_client_init call returned.
 *             esp_http_client_perform performs the entire request in either blocking or non-blocking manner. By default, the API performs request in a blocking manner and returns when done,
 *             or if it failed, and in non-blocking manner, it returns if EAGAIN/EWOULDBLOCK or EINPROGRESS is encountered, or if it failed. And in case of non-blocking request,
 *             the user may call this API multiple times unless request & response is complete or there is a failure. To enable non-blocking esp_http_client_perform(), `is_async` member of esp_http_client_config_t
 *             must be set while making a call to esp_http_client_init() API.
 *             You can do any amount of calls to esp_http_client_perform while using the same esp_http_client_handle_t. The underlying connection may be kept open if the server allows it.
 *             If you intend to transfer more than one file, you are even encouraged to do so.
 *             esp_http_client will then attempt to reuse the same connection for the following transfers, thus making the operations faster, less CPU intense and using less network resources.
 *             Just note that you will have to use `esp_http_client_set_**` between the invokes to set options for the following esp_http_client_perform.
 *
 * @note       You must never call this function simultaneously from two places using the same client handle.
 *             Let the function return first before invoking it another time.
 *             If you want parallel transfers, you must use several esp_http_client_handle_t.
 *             This function include `esp_http_client_open` -> `esp_http_client_write` -> `esp_http_client_fetch_headers` -> `esp_http_client_read` (and option) `esp_http_client_close`.
 *
 * @param      client  The esp_http_client handle
 *
 * @return
 *  - ESP_OK on successful
 *  - ESP_FAIL on error
 *  - ESP_ERR_HTTP_CONNECTING is timed-out before connection is made
 *  - ESP_ERR_HTTP_WRITE_DATA is timed-out before request fully sent
 *  - ESP_ERR_HTTP_EAGAIN is timed-out before any data was ready
 *  - ESP_ERR_HTTP_READ_TIMEOUT if read operation times out
 *  - ESP_ERR_HTTP_INCOMPLETE_DATA if read operation returns less data than expected
 *  - ESP_ERR_HTTP_CONNECTION_CLOSED if server closes the connection
 */
esp_err_t esp_http_client_perform(esp_http_client_handle_t client);

/**
 * @brief      Prepare HTTP client for a new request
 *             This function initializes the client state and prepares authentication if needed.
 *             It should be called before sending a request.
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *  - ESP_OK on successful
 *  - ESP_FAIL on error
 */
esp_err_t esp_http_client_prepare(esp_http_client_handle_t client);

/**
 * @brief      Send HTTP request headers and data
 *             This function sends the HTTP request line, headers, and any post data to the server.
 *
 * @param[in]  client     The esp_http_client handle
 * @param[in]  write_len  Length of data to write (for POST/PUT requests)
 *
 * @return
 *  - ESP_OK on successful
 *  - ESP_FAIL on error
 *  - ESP_ERR_HTTP_WRITE_DATA if write operation fails
 *  - ESP_ERR_HTTP_HEADER_TOO_LONG if a single request header is larger than buffer_size_tx
 *    (only when CONFIG_ESP_HTTP_CLIENT_STRICT_HEADER_BUFFER is enabled)
 */
esp_err_t esp_http_client_request_send(esp_http_client_handle_t client, int write_len);

/**
 * @brief       Cancel an ongoing HTTP request. This API closes the current socket and opens a new socket with the same esp_http_client context.
 *
 * @note        Do not call this from the client's own event handler.
 *
 * @param       client  The esp_http_client handle
 * @return
 *  - ESP_OK on successful
 *  - ESP_FAIL on error
 *  - ESP_ERR_INVALID_ARG
 *  - ESP_ERR_INVALID_STATE
 */
esp_err_t esp_http_client_cancel_request(esp_http_client_handle_t client);

/**
 * @brief      Set URL for client, when performing this behavior, the options in the URL will replace the old ones
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  url     The url
 *
 * @return
 *  - ESP_OK
 *  - ESP_FAIL
 */
esp_err_t esp_http_client_set_url(esp_http_client_handle_t client, const char *url);

/**
 * @brief      Set post data, this function must be called before `esp_http_client_perform`.
 *             Note: Post data persists between requests and must be cleared manually.
 *             To avoid post data carryover, set the post data to NULL before starting any subsequent requests.
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  data    post data pointer
 * @param[in]  len     post length
 *
 * @return
 *  - ESP_OK
 *  - ESP_FAIL
 */
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t client, const char *data, int len);

/**
 * @brief      Get current post field information
 *
 * @param[in]  client  The client
 * @param[out] data    Point to post data pointer
 *
 * @return     Size of post data
 */
int esp_http_client_get_post_field(esp_http_client_handle_t client, char **data);

/**
 * @brief      Set http request header, this function must be called after esp_http_client_init and before any
 *             perform function
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  key     The header key
 * @param[in]  value   The header value
 *
 * @note       A key or value that contains CR or LF is refused, because it would end
 *             the header line early and let the rest be read as another header.
 *
 * @return
 *  - ESP_OK
 *  - ESP_ERR_INVALID_ARG: client or key is NULL, or the key or value contains CR or LF
 *  - ESP_FAIL
 */
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value);

/**
 * @brief      Get http request header.
 *             The value parameter will be set to NULL if there is no header which is same as
 *             the key specified, otherwise the address of header value will be assigned to value parameter.
 *             This function must be called after `esp_http_client_init`.
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  key     The header key
 * @param[out] value   The header value
 *
 * @return
 *     - ESP_OK: Header found
 *     - ESP_ERR_INVALID_ARG: Invalid arguments
 *     - ESP_ERR_NOT_FOUND: Header not found
 */
esp_err_t esp_http_client_get_header(esp_http_client_handle_t client, const char *key, char **value);

#if CONFIG_ESP_HTTP_CLIENT_SAVE_RESPONSE_HEADERS || __DOXYGEN__
/**
 * @brief Get a response header value by key
 *        The value parameter will be set to NULL if there is no header which is same as
 *        the key specified, otherwise the address of header value will be assigned to value parameter.
 *        This function must be called after `esp_http_client_init`.
 *
 * @note Limitations:
 *       - Only first CONFIG_ESP_HTTP_CLIENT_MAX_SAVED_RESPONSE_HEADERS (default: 10) headers are saved
 *       - Headers exceeding CONFIG_ESP_HTTP_CLIENT_MAX_RESPONSE_HEADER_SIZE (default: 128) bytes are discarded
 *       - Multi-value headers (e.g., Set-Cookie) only retain the last value
 *       - Headers are case-insensitive for lookup but case-preserving for storage
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  key     The header key
 * @param[out] value   Pointer to store the header value. This pointer should not be freed by the user.
 *
 * @return
 *     - ESP_OK: Header found
 *     - ESP_ERR_INVALID_ARG: Invalid arguments
 *     - ESP_ERR_NOT_FOUND: Header not found
 */
esp_err_t esp_http_client_get_response_header(esp_http_client_handle_t client, const char *key, char **value);
#endif // CONFIG_ESP_HTTP_CLIENT_SAVE_RESPONSE_HEADERS || __DOXYGEN__

/**
 * @brief      Get http request username.
 *             The address of username buffer will be assigned to value parameter.
 *             This function must be called after `esp_http_client_init`.
 *
 * @param[in]  client  The esp_http_client handle
 * @param[out] value   The username value
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_get_username(esp_http_client_handle_t client, char **value);

/**
 * @brief      Set http request username.
 *             The value of username parameter will be assigned to username buffer.
 *             If the username parameter is NULL then username buffer will be freed.
 *
 * @param[in]  client    The esp_http_client handle
 * @param[in]  username  The username value
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_set_username(esp_http_client_handle_t client, const char *username);

/**
 * @brief      Get http request password.
 *             The address of password buffer will be assigned to value parameter.
 *             This function must be called after `esp_http_client_init`.
 *
 * @param[in]  client  The esp_http_client handle
 * @param[out] value   The password value
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_get_password(esp_http_client_handle_t client, char **value);

/**
 * @brief      Set http request password.
 *             The value of password parameter will be assigned to password buffer.
 *             If the password parameter is NULL then password buffer will be freed.
 *
 * @param[in]  client    The esp_http_client handle
 * @param[in]  password  The password value
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_set_password(esp_http_client_handle_t client, const char *password);

/**
 * @brief      Set http request auth_type.
 *
 * @param[in]  client    The esp_http_client handle
 * @param[in]  auth_type The esp_http_client auth type
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_set_authtype(esp_http_client_handle_t client, esp_http_client_auth_type_t auth_type);

/**
 * @brief      Get http request user_data.
 *             The value stored from the esp_http_client_config_t will be written
 *             to the address passed into data.
 *
 * @param[in]  client       The esp_http_client handle
 * @param[out]  data        A pointer to the pointer that will be set to user_data.
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_get_user_data(esp_http_client_handle_t client, void **data);

/**
 * @brief      Set http request user_data.
 *             The value passed in +data+ will be available during event callbacks.
 *             No memory management will be performed on the user's behalf.
 *
 * @param[in]  client     The esp_http_client handle
 * @param[in]  data       The pointer to the user data
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_set_user_data(esp_http_client_handle_t client, void *data);

/**
 * @brief      Set the event handler for the client
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  event_handler     The event handler
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_set_event_handler(esp_http_client_handle_t client, http_event_handle_cb event_handler);

/**
 * @brief      Get HTTP client session errno
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *         - (-1) if invalid argument
 *         - errno
 */
int esp_http_client_get_errno(esp_http_client_handle_t client);

/**
 * @brief      Returns last error in esp_tls with detailed mbedtls related error codes.
 *             The error information is cleared internally upon return
 *
 * @param[in]  client               The esp_http_client handle
 * @param[out] esp_tls_error_code   last error code returned from mbedtls api (set to zero if none)
 *                                  This pointer could be NULL if caller does not care about esp_tls_code
 * @param[out] esp_tls_flags        last certification verification flags (set to zero if none)
 *                                  This pointer could be NULL if caller does not care about esp_tls_code
 *
 * @return
 *         - ESP_FAIL if invalid parameters
 *         - ESP_OK (0) if no error occurred
 *         - specific error code (based on ESP_ERR_ESP_TLS_BASE) otherwise
 */
esp_err_t esp_http_client_get_and_clear_last_tls_error(esp_http_client_handle_t client, int *esp_tls_error_code, int *esp_tls_flags);

/**
 * @brief      Set http request method
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  method  The method
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_set_method(esp_http_client_handle_t client, esp_http_client_method_t method);

/**
 * @brief      Set http request timeout
 *
 * @param[in]  client      The esp_http_client handle
 * @param[in]  timeout_ms  The timeout value
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout_ms);

/**
 * @brief      Delete http request header
 *
 * @param[in]  client  The esp_http_client handle
 * @param[in]  key     The key
 *
 * @return
 *  - ESP_OK
 *  - ESP_FAIL
 */
esp_err_t esp_http_client_delete_header(esp_http_client_handle_t client, const char *key);

/**
 * @brief      Delete all http request headers
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *  - ESP_OK
 *  - ESP_FAIL
 */
esp_err_t esp_http_client_delete_all_headers(esp_http_client_handle_t client);

/**
 * @brief      This function will be open the connection, write all header strings and return
 *
 * @param[in]  client     The esp_http_client handle
 * @param[in]  write_len  HTTP Content length need to write to the server
 *                        - If write_len >= 0: Sets Content-Length header with the specified value; use esp_http_client_write() for the body.
 *                        - If write_len = -1: Enables chunked transfer encoding (Transfer-Encoding: chunked); use
 *                          esp_http_client_chunk_write_begin() / esp_http_client_write() / esp_http_client_chunk_write_end() for each chunk.
 *                          Pass last_chunk=true in esp_http_client_chunk_write_end() for the final chunk to send the terminator.
 *
 * @return
 *  - ESP_OK
 *  - ESP_FAIL
 *  - ESP_ERR_HTTP_CONNECTING if timed-out before connection is made
 */
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len);

/**
 * @brief     This function will write data to the HTTP connection previously opened by esp_http_client_open()
 *
 * @param[in]  client  The esp_http_client handle (must not be NULL)
 * @param      buffer  The buffer (may be NULL only if len is 0)
 * @param[in]  len     Length of data to write. Value must not be larger than write_len passed to esp_http_client_open()
 *
 * @return
 *     - (-1) if any errors
 *     - Length of data written on success
 *
 * @note      When esp_http_client_open() was called with write_len = -1 (chunked encoding), wrap each chunk with
 *            esp_http_client_chunk_write_begin() and esp_http_client_chunk_write_end(). Pass last_chunk=true in
 *            esp_http_client_chunk_write_end() for the final chunk.
 */
int esp_http_client_write(esp_http_client_handle_t client, const char *buffer, int len);

/**
 * @brief     Begin writing a chunk in chunked transfer encoding mode.
 *
 * Sends the chunk header (<hex-size>\\r\\n) per RFC 7230. After this call, use esp_http_client_write()
 * to send the chunk body data, then call esp_http_client_chunk_write_end() to finish the chunk.
 * For normal (non-chunked) write operations this API is not used.
 *
 * @pre Transfer-Encoding: chunked header must be set and esp_http_client_open() called with write_len = -1.
 *
 * @param[in]  client  The esp_http_client handle (must not be NULL)
 * @param[in]  len     Length of the chunk body that will follow (must be > 0)
 *
 * @return
 *     - 0 on success
 *     - -1 on failure (NULL client, invalid state, len <= 0, or transport write error)
 */
int esp_http_client_chunk_write_begin(esp_http_client_handle_t client, const int len);

/**
 * @brief     End writing a chunk in chunked transfer encoding mode.
 *
 * Sends the chunk trailer (\\r\\n) per RFC 7230 to complete a chunk started by esp_http_client_chunk_write_begin().
 * When last_chunk is true, also sends the final terminator (0\\r\\n\\r\\n) to signal end of chunked body.
 * For normal (non-chunked) write operations this API is not used.
 *
 * @pre A chunk must have been started with esp_http_client_chunk_write_begin().
 *
 * @param[in]  client      The esp_http_client handle (must not be NULL)
 * @param[in]  last_chunk  If true, sends the final chunk terminator (0\\r\\n\\r\\n) after the chunk trailer
 *
 * @return
 *     - 0 on success
 *     - -1 on failure (NULL client, invalid state, or transport write error)
 */
int esp_http_client_chunk_write_end(esp_http_client_handle_t client, bool last_chunk);

/**
 * @brief      This function need to call after esp_http_client_open, it will read from http stream, process all receive headers
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - (0) if stream doesn't contain content-length header, or chunked encoding (checked by `esp_http_client_is_chunked_response`)
 *     - (0) if the status is 204 No Content or 304 Not Modified and the request is not HEAD,
 *       because no body follows. `esp_http_client_get_content_length()` still reports the
 *       Content-Length header value.
 *     - (-1: ESP_FAIL) if any errors
 *     - (-ESP_ERR_HTTP_EAGAIN = -0x7007) if call is timed-out before any data was ready
 *     - Download data length defined by content-length header. For a response to a HEAD
 *       request, with any status, this is the length that the server declares for the
 *       resource. No body follows, and `esp_http_client_read()` returns 0.
 *
 * @note       Interim (1xx) responses other than 101 are skipped: their headers are
 *             reported as HTTP_EVENT_ON_HEADER, and the call returns with the final
 *             response. A request with `Expect: 100-continue` must therefore send its
 *             body without waiting for the 100. The call fails after more than
 *             `max_interim_responses` interim responses, or if an interim response
 *             closes the connection (HTTP/1.0 or `Connection: close`).
 */
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client);


/**
 * @brief      Check response data is chunked
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return     true or false
 */
bool esp_http_client_is_chunked_response(esp_http_client_handle_t client);

/**
 * @brief      Read data from http stream
 *
 * @param[in]  client  The esp_http_client handle
 * @param      buffer  The buffer
 * @param[in]  len     The length
 *
 * @return
 *     - (-1) if any errors
 *     - Length of data was read
 *
 * @note  (-ESP_ERR_HTTP_EAGAIN = -0x7007) is returned when call is timed-out before any data was ready
 */
int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len);


/**
 * @brief      Get http response status code, the valid value if this function invoke after `esp_http_client_perform`
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return     Status code
 */
int esp_http_client_get_status_code(esp_http_client_handle_t client);

/**
 * @brief      Get http response content length (from header Content-Length)
 *             the valid value if this function invoke after `esp_http_client_perform`
 *
 * @note       A response to a HEAD request, a 204 No Content and a 304 Not Modified
 *             carry no body, although the server can still send a Content-Length
 *             header. This function reports the declared value, but
 *             `esp_http_client_read()` returns 0 at once for such a response. Check
 *             the status code and the request method before you read that many bytes.
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - (-1) Chunked transfer
 *     - Content-Length value as bytes
 */
int64_t esp_http_client_get_content_length(esp_http_client_handle_t client);

#if CONFIG_ESP_HTTP_CLIENT_ENABLE_GET_CONTENT_RANGE || __DOXYGEN__
/**
 * @brief      Get http response content range (from header Content-Range)
 *             The returned value is valid only if this function is invoked after
 *             a successful call to `esp_http_client_perform`.
 *             Content-Range is set to -1 if parsing fails or if the Content-Range header is not present.
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - Content-Range value as bytes
 */
int64_t esp_http_client_get_content_range(esp_http_client_handle_t client);
#endif

/**
 * @brief      Close http connection, still kept all http request resources
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - ESP_OK
 *     - ESP_FAIL
 */
esp_err_t esp_http_client_close(esp_http_client_handle_t client);

/**
 * @brief      Clear cached response buffer (e.g. data received during fetch headers).
 *             Use this when reusing the same client handle for a new request after
 *             closing the connection, so the next request does not see stale data.
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG if client is NULL
 */
esp_err_t esp_http_client_clear_response_buffer(esp_http_client_handle_t client);

/**
 * @brief      This function must be the last function to call for an session.
 *             It is the opposite of the esp_http_client_init function and must be called with the same handle as input that a esp_http_client_init call returned.
 *             This might close all connections this handle has used and possibly has kept open until now.
 *             Don't call this function if you intend to transfer more files, re-using handles is a key to good performance with esp_http_client.
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - ESP_OK
 *     - ESP_FAIL
 */
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);

/**
 * @brief      Get transport type
 *
 * @param[in]  client   The esp_http_client handle
 *
 * @return
 *     - HTTP_TRANSPORT_UNKNOWN
 *     - HTTP_TRANSPORT_OVER_TCP
 *     - HTTP_TRANSPORT_OVER_SSL
 */
esp_http_client_transport_t esp_http_client_get_transport_type(esp_http_client_handle_t client);

/**
 * @brief      Set redirection URL.
 *             When received the 30x code from the server, the client stores the redirect URL provided by the server.
 *             This function will set the current URL to redirect to enable client to execute the redirection request.
 *             When `disable_auto_redirect` is set, the client will not call this function but the event `HTTP_EVENT_REDIRECT` will be dispatched giving the user control over the redirection event.
 *
 * @note       A 303 See Other is followed with a GET and no body (RFC 9110, section 15.4.4).
 *             These content headers are removed with the body (RFC 9110, section 15.4, item 5,
 *             and RFC 9530), whether the client or the app set them: Content-Encoding,
 *             Content-Language, Content-Location, Content-Type, Content-Length, Digest,
 *             Content-Digest, Repr-Digest and Last-Modified. Other headers are kept.
 *             The method, post field and these headers are changed only when the redirect is followed.
 *             To send a request with a body on the same handle afterwards, set the method,
 *             post field and content headers again.
 *             A HEAD is the exception: it is followed with a HEAD, and its post field and
 *             headers are left as the app set them.
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - ESP_OK
 *     - ESP_FAIL
 */
esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t client);

/**
 * @brief      Reset the redirection counter.
 *             This is useful to reset redirect counter in cases where the same handle is used for multiple requests.
 *
 * @param[in]  client  The esp_http_client handle
 *
 * @return
 *     - ESP_OK
 *     - ESP_ERR_INVALID_ARG
 */
esp_err_t esp_http_client_reset_redirect_counter(esp_http_client_handle_t client);

/**
 * @brief      On receiving a custom authentication header, this API can be invoked to set the
 *             authentication information from the header. This API can be called from the event
 *             handler.
 *
 * @param[in]  client       The esp_http_client handle
 * @param[in]  auth_data    The authentication data received in the header
 * @param[in]  len          length of auth_data.
 *
 * @return
 *      - ESP_ERR_INVALID_ARG
 *      - ESP_OK
 */
esp_err_t esp_http_client_set_auth_data(esp_http_client_handle_t client, const char *auth_data, int len);

/**
 * @brief      On receiving HTTP Status code 401, this API can be invoked to add authorization
 *             information.
 *
 * @note       There is a possibility of receiving body message with redirection status codes, thus make sure
 *             to flush off body data after calling this API.
 *
 * @param[in]  client   The esp_http_client handle
 *
 * @return
 *             - ESP_OK: Successfully added the authentication information.
 *             - ESP_ERR_INVALID_ARG: Invalid client handle passed.
 *             - ESP_ERR_NO_MEM: Memory allocation failed for the required fields.
 *             - ESP_ERR_NOT_SUPPORTED: Unsupported authentication type in the header.
 *             - ESP_FAIL: Failed to add authentication information due to other reasons.
 */
esp_err_t esp_http_client_add_auth(esp_http_client_handle_t client);

/**
 * @brief      Checks if entire data in the response has been read without any error.
 *
 * @note       A response to a HEAD request, a 204 No Content and a 304 Not Modified
 *             carry no body, so this function returns true for them after the
 *             headers are read, even if the server sent a Content-Length header.
 *
 * @param[in]  client   The esp_http_client handle
 *
 * @return
 *     - true
 *     - false
 */
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t client);

/**
 * @brief      Helper API to read larger data chunks
 *             This is a helper API which internally calls `esp_http_client_read` multiple times till the end of data is reached or till the buffer gets full.
 *
 * @param[in]  client   The esp_http_client handle
 * @param      buffer   The buffer
 * @param[in]  len      The buffer length
 *
 * @return
 *     - Length of data was read
 */

int esp_http_client_read_response(esp_http_client_handle_t client, char *buffer, int len);

/**
 * @brief       Process all remaining response data
 *              This uses an internal buffer to repeatedly receive, parse, and discard response data until complete data is processed.
 *              As no additional user-supplied buffer is required, this may be preferable to `esp_http_client_read_response` in situations where the content of the response may be ignored.
 *
 * @param[in]  client  The esp_http_client handle
 * @param      len     Length of data discarded
 *
 * @return
 *     - ESP_OK                 If successful, len will have discarded length
 *     - ESP_FAIL               If failed to read response
 *     - ESP_ERR_INVALID_ARG    If the client is NULL
 */
esp_err_t esp_http_client_flush_response(esp_http_client_handle_t client, int *len);

/**
 * @brief          Get URL from client
 *
 * @param[in]      client   The esp_http_client handle
 * @param[inout]   url      The buffer to store URL
 * @param[in]      len      The buffer length
 *
 * @return
 *     - ESP_OK
 *     - ESP_FAIL
 */

esp_err_t esp_http_client_get_url(esp_http_client_handle_t client, char *url, const int len);

/**
 * @brief          Get Chunk-Length from client
 *
 * @param[in]      client   The esp_http_client handle
 * @param[out]     len      Variable to store length
 *
 * @return
 *     - ESP_OK                 If successful, len will have length of current chunk
 *     - ESP_FAIL               If the server is not a chunked server
 *     - ESP_ERR_INVALID_ARG    If the client or len are NULL
 */
esp_err_t esp_http_client_get_chunk_length(esp_http_client_handle_t client, int *len);

/**
 * @brief      Get the current state of the HTTP client
 *
 * @param[in]  client  The HTTP client handle
 *
 * @return     Current state of the HTTP client
 */
esp_http_state_t esp_http_client_get_state(esp_http_client_handle_t client);

/**
 * @brief      Check if persistent connection is supported by the server
 *
 * @param[in]  client  The HTTP client handle
 *
 * @return     true if persistent connection is supported, false otherwise
 */
bool esp_http_client_is_persistent_connection(esp_http_client_handle_t client);

/**
 * @brief       Get the socket from the underlying transport
 *
 * @param client The HTTP client handle
 *
 * @return
 *     - -1 if the client is NULL or the transport is not initialized
 *     - The socket file descriptor if successful
 */
int esp_http_client_get_socket(esp_http_client_handle_t client);

#ifdef __cplusplus
}
#endif


#endif
