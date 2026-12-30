/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file test_http_client_redirect.c
 * @brief P0 Critical Tests: auto redirect, disabled redirect, max redirect count
 *
 * This file characterizes:
 * - A 301 from HTTP to HTTPS switches transports even if the port stays the same.
 * - A 302 response is followed automatically within a single perform() call,
 *   and the second request lands on the Location target.
 * - disable_auto_redirect surfaces the 302 to the caller instead of following it.
 * - max_redirection_count stops a redirect loop and reports it as an error.
 * - A followed 303 turns the request into a GET without a body or its content
 *   headers; a 303 that is not followed leaves the request as the app set it,
 *   and a 303 to a HEAD is followed with a HEAD.
 * - A 3xx without Location is returned to the caller; with
 *   disable_auto_redirect the app still gets HTTP_EVENT_REDIRECT for it.
 * - A Digest response sent after a followed 303 hashes the method sent, GET.
 */

#include <string.h>
#include "esp_http_client.h"
#include "unity.h"
#include "sdkconfig.h"
#include "test_http_client_mock_transport.h"
#include "test_http_client_event_post.h"

#if CONFIG_ESP_HTTP_CLIENT_ENABLE_HTTPS
/* Injecting cfg.transport bypasses scheme selection. Substitute the list only
 * during perform() so the client still looks up each scheme itself. */
static esp_transport_list_handle_t s_mock_list;

esp_transport_handle_t __real_esp_transport_list_get_transport(esp_transport_list_handle_t list, const char *scheme);

esp_transport_handle_t __wrap_esp_transport_list_get_transport(esp_transport_list_handle_t list, const char *scheme)
{
    return __real_esp_transport_list_get_transport(s_mock_list ? s_mock_list : list, scheme);
}

static void check_https_redirect(const char *url, const char *redirect)
{
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = redirect;
    esp_transport_handle_t http = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(http);
    mc.response_data = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    esp_transport_handle_t https = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(https);
    esp_transport_list_handle_t list = esp_transport_list_init();
    TEST_ASSERT_NOT_NULL(list);
    TEST_ASSERT_EQUAL(ESP_OK, esp_transport_list_add(list, http, "http"));
    TEST_ASSERT_EQUAL(ESP_OK, esp_transport_list_add(list, https, "https"));

    esp_http_client_config_t cfg = { .url = url, .max_redirection_count = 1 };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);
    s_mock_list = list;
    esp_err_t err = esp_http_client_perform(client);
    s_mock_list = NULL;
    int status = esp_http_client_get_status_code(client);
    mock_http_transport_stats_t http_stats, https_stats;
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_stats(http, &http_stats));
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_stats(https, &https_stats));
    esp_http_client_cleanup(client);
    esp_transport_list_destroy(list);

    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(200, status);
    TEST_ASSERT_EQUAL(1, http_stats.connect_calls);
    TEST_ASSERT_EQUAL(1, https_stats.connect_calls);
}

TEST_CASE("HTTP to HTTPS redirect switches transport even on the same port", "[esp_http_client][redirect][p0]")
{
    check_https_redirect("http://test-server.local/old",
                         "HTTP/1.1 301 Moved Permanently\r\n"
                         "Location: https://test-server.local/new\r\n"
                         "Content-Length: 0\r\n\r\n");
    check_https_redirect("http://test-server.local:8080/old",
                         "HTTP/1.1 301 Moved Permanently\r\n"
                         "Location: https://test-server.local:8080/new\r\n"
                         "Content-Length: 0\r\n\r\n");
}
#endif

/* The remaining cases inject a mock via esp_http_client_config_t::transport. */
#if CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT

#if !CONFIG_ESP_HTTP_CLIENT_ENABLE_DIGEST_AUTH
#error "The Digest case requires CONFIG_ESP_HTTP_CLIENT_ENABLE_DIGEST_AUTH=y; keep every sdkconfig.ci.* with CUSTOM_TRANSPORT in sync"
#endif

static const char *resp_302 =
    "HTTP/1.1 302 Found\r\n"
    "Location: http://test-server.local/new\r\n"
    "Content-Length: 0\r\n"
    "\r\n";

static const char *resp_200 =
    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 4\r\n"
    "\r\n"
    "done";

TEST_CASE("auto redirect follows 302 within one perform", "[esp_http_client][redirect][p0]")
{
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = resp_302;
    esp_transport_handle_t mock = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(mock);
    mock_http_transport_queue_response(mock, resp_200, 0);

    esp_http_client_config_t cfg = {
        .url = "http://test-server.local/old",
        .transport = mock,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);

    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    TEST_ASSERT_EQUAL(200, esp_http_client_get_status_code(client));

    char req[2048];
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_last_request(mock, req, sizeof(req), NULL));
    /* resp_302 has neither "Connection: close" nor an HTTP/1.0 status line,
     * so http_should_keep_alive() keeps the connection open and
     * esp_http_client.c never closes/reconnects between the two requests
     * (observed in the QEMU transport log: a single "Mock connect
     * succeeded" and two "Mock write" calls for this case). The mock's
     * request capture therefore never resets via mock_connect(), and
     * mock_write()'s FIFO-advance-on-boundary logic pops resp_200 for the
     * second write, so this assert depends on the connection staying open
     * across the redirect, not merely on Location being followed. */
    TEST_ASSERT_NOT_NULL(strstr(req, "GET /new"));   /* second request hit the new path */

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

TEST_CASE("disable_auto_redirect returns the 302 to the caller", "[esp_http_client][redirect][p0]")
{
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = resp_302;
    esp_transport_handle_t mock = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(mock);

    esp_http_client_config_t cfg = {
        .url = "http://test-server.local/old",
        .disable_auto_redirect = true,
        .transport = mock,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);

    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    TEST_ASSERT_EQUAL(302, esp_http_client_get_status_code(client));

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

TEST_CASE("max_redirection_count stops a redirect loop", "[esp_http_client][redirect][p0][negative]")
{
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = resp_302;
    esp_transport_handle_t mock = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(mock);
    mock_http_transport_queue_response(mock, resp_302, 0);
    mock_http_transport_queue_response(mock, resp_302, 0);
    mock_http_transport_queue_response(mock, resp_302, 0);

    esp_http_client_config_t cfg = {
        .url = "http://test-server.local/loop",
        .max_redirection_count = 2,
        .transport = mock,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);

    esp_err_t err = esp_http_client_perform(client);
    /* with max_redirection_count=2, redirect_counter starts at 0 and is
     * checked (>= max) BEFORE each redirect is taken: 1st 302 -> counter
     * 0>=2 false, redirect, counter=1; 2nd 302 -> 1>=2 false, redirect,
     * counter=2; 3rd 302 -> 2>=2 true, esp_http_check_response() returns
     * ESP_ERR_HTTP_MAX_REDIRECT. Only 3 of the 4 queued 302 responses are
     * ever consumed - the loop guard trips before the 4th is read. */
    TEST_ASSERT_EQUAL(ESP_ERR_HTTP_MAX_REDIRECT, err);

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

static const char *resp_303 =
    "HTTP/1.1 303 See Other\r\n"
    "Location: http://test-server.local/done\r\n"
    "Content-Length: 0\r\n"
    "\r\n";

/* The answer to a HEAD has headers only, though it announces a length. */
static const char *resp_200_head =
    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 4\r\n"
    "\r\n";

/* A POST client with the body "k=v", on a mock that answers first with first_resp
 * and then with resp_200. A non-NULL content_type is set by the app under the
 * lower-case key "content-type" before the body; with NULL, set_post_field()
 * adds its own "Content-Type: application/x-www-form-urlencoded". It must be set
 * before set_post_field(): then set_post_field() keeps it and the stored key stays
 * lower case. Set afterwards, it would only replace the value of "Content-Type". */
static esp_http_client_handle_t post_client_create(esp_transport_handle_t *mock, const char *first_resp,
                                                   bool disable_auto_redirect, const char *content_type)
{
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = first_resp;
    *mock = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(*mock);
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_queue_response(*mock, resp_200, 0));

    esp_http_client_config_t cfg = {
        .url = "http://test-server.local/old",
        .method = HTTP_METHOD_POST,
        .disable_auto_redirect = disable_auto_redirect,
        .transport = *mock,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);
    if (content_type) {
        TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_set_header(client, "content-type", content_type));
    }
    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_set_post_field(client, "k=v", 3));
    return client;
}

TEST_CASE("a 303 turns a POST into a GET without a body or its content headers", "[esp_http_client][redirect][p0]")
{
    esp_transport_handle_t mock;
    esp_http_client_handle_t client = post_client_create(&mock, resp_303, false, NULL);
    /* Content-Type comes from set_post_field() and Content-Length from the request
     * writer; the app sets the other content headers RFC 9110 and RFC 9530 list,
     * plus one header that is not about the content. */
    static const char *const app_content_headers[] = {
        "Content-Encoding", "Content-Language", "Content-Location", "Digest", "Content-Digest",
        "Repr-Digest", "Last-Modified",
    };
    for (size_t i = 0; i < sizeof(app_content_headers) / sizeof(app_content_headers[0]); i++) {
        TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_set_header(client, app_content_headers[i], "x"));
    }
    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_set_header(client, "X-App", "kept"));

    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    TEST_ASSERT_EQUAL(200, esp_http_client_get_status_code(client));

    /* RFC 9110, section 15.4.4: the redirect is followed with GET and no body. */
    char req[2048];
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_last_request(mock, req, sizeof(req), NULL));
    TEST_ASSERT_EQUAL_MESSAGE(0, strncmp(req, "GET /done HTTP/1.1\r\n", 20), req);
    TEST_ASSERT_NULL_MESSAGE(strstr(req, "k=v"), req);
    TEST_ASSERT_NULL_MESSAGE(strstr(req, "Content-Length"), req);
    /* RFC 9110, section 15.4, item 5: every content header goes with the body,
     * including the ones the app set; a header about something else is kept. */
    TEST_ASSERT_NULL_MESSAGE(strstr(req, "Content-Type"), req);
    for (size_t i = 0; i < sizeof(app_content_headers) / sizeof(app_content_headers[0]); i++) {
        TEST_ASSERT_NULL_MESSAGE(strstr(req, app_content_headers[i]), req);
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(req, "\r\nX-App: kept\r\n"), req);

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

TEST_CASE("a 303 drops a Content-Type the app set in lower case", "[esp_http_client][redirect][p0]")
{
    esp_transport_handle_t mock;
    esp_http_client_handle_t client = post_client_create(&mock, resp_303, false, "application/json");

    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    TEST_ASSERT_EQUAL(200, esp_http_client_get_status_code(client));

    /* The header is matched case-insensitively: the app's "content-type" goes too. */
    char req[2048];
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_last_request(mock, req, sizeof(req), NULL));
    TEST_ASSERT_EQUAL_MESSAGE(0, strncmp(req, "GET /done HTTP/1.1\r\n", 20), req);
    TEST_ASSERT_NULL_MESSAGE(strstr(req, "content-type"), req);
    TEST_ASSERT_NULL_MESSAGE(strstr(req, "application/json"), req);

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

TEST_CASE("a 303 that is not followed leaves the POST as it was", "[esp_http_client][redirect][p0]")
{
    esp_transport_handle_t mock;
    esp_http_client_handle_t client = post_client_create(&mock, resp_303, true, NULL);

    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    TEST_ASSERT_EQUAL(303, esp_http_client_get_status_code(client));

    /* The app did not follow the 303: its next request is the POST it set up. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    char req[2048];
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_last_request(mock, req, sizeof(req), NULL));
    TEST_ASSERT_EQUAL_MESSAGE(0, strncmp(req, "POST /old HTTP/1.1\r\n", 20), req);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(req, "\r\n\r\nk=v"), req);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(req, "\r\nContent-Type: application/x-www-form-urlencoded\r\n"), req);

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

TEST_CASE("a 303 to a HEAD is followed with a HEAD", "[esp_http_client][redirect][p0]")
{
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = resp_303;
    esp_transport_handle_t mock = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(mock);
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_queue_response(mock, resp_200_head, 0));

    esp_http_client_config_t cfg = {
        .url = "http://test-server.local/old",
        .method = HTTP_METHOD_HEAD,
        .transport = mock,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);
    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_set_header(client, "Content-Type", "text/plain"));

    esp_err_t err = esp_http_client_perform(client);

    /* RFC 9110, section 15.4.4: a HEAD stays a HEAD, so the caller still gets
     * headers only, and its request is left as the app set it. Checked before
     * the result, which a GET here would turn into a read error. */
    char req[2048];
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_last_request(mock, req, sizeof(req), NULL));
    TEST_ASSERT_EQUAL_MESSAGE(0, strncmp(req, "HEAD /done HTTP/1.1\r\n", 21), req);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(req, "\r\nContent-Type: text/plain\r\n"), req);

    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(200, esp_http_client_get_status_code(client));
    /* The target's announced size is still reported, as a HEAD probe needs. */
    TEST_ASSERT_EQUAL(4, esp_http_client_get_content_length(client));

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

static const char *resp_401_digest =
    "HTTP/1.1 401 Unauthorized\r\n"
    "WWW-Authenticate: Digest realm=\"r\", nonce=\"n\"\r\n"
    "Content-Length: 0\r\n"
    "\r\n";

TEST_CASE("a Digest request after a followed 303 hashes GET", "[esp_http_client][redirect][auth][p0]")
{
    /* POST -> 401 Digest -> POST with credentials -> 303 -> GET. The challenge
     * has no qop, so the response has no random cnonce and can be a constant. */
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = resp_401_digest;
    esp_transport_handle_t mock = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(mock);
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_queue_response(mock, resp_303, 0));
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_queue_response(mock, resp_200, 0));
    esp_http_client_config_t cfg = {
        .url = "http://test-server.local/old",
        .method = HTTP_METHOD_POST,
        .username = "user",
        .password = "pass",
        .transport = mock,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);
    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_set_post_field(client, "k=v", 3));

    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    TEST_ASSERT_EQUAL(200, esp_http_client_get_status_code(client));

    /* RFC 7616, section 3.4.3: A2 = Method ":" request-uri, the method of the
     * request the digest is sent with. response = MD5(HA1 ":n:" MD5("GET:/done"))
     * with HA1 = MD5("user:r:pass"); over "POST:/done" it would be
     * ecaf4f6cc8ab194037c0e1bfec841dfb. */
    char req[2048];
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_get_last_request(mock, req, sizeof(req), NULL));
    TEST_ASSERT_EQUAL_MESSAGE(0, strncmp(req, "GET /done HTTP/1.1\r\n", 20), req);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(req, "uri=\"/done\""), req);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(req, "response=\"b1f515c000d0ea50a21e278f6794742d\""), req);

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
}

/* Counts HTTP_EVENT_REDIRECT into the int that user_data points to. */
static esp_err_t count_redirect_events(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_REDIRECT) {
        (*(int *)evt->user_data)++;
    }
    return ESP_OK;
}

/* HTTP_EVENT_REDIRECT as the app sees it: in the client's event_handler, which
 * gets it only with disable_auto_redirect, and on the default event loop, which
 * gets it whenever the client follows or reports a redirect. */
typedef struct {
    int handler;
    int event_loop;
} redirect_events_t;

/* Performs a GET answered with first_resp (and then resp_200 if the client
 * follows), checks the final status, and returns the HTTP_EVENT_REDIRECT counts. */
static redirect_events_t perform_get_counting_redirects(const char *first_resp, bool disable_auto_redirect,
                                                        int expected_status)
{
    mock_http_transport_config_t mc = MOCK_HTTP_TRANSPORT_DEFAULT_CONFIG();
    mc.response_data = first_resp;
    esp_transport_handle_t mock = mock_http_transport_create(&mc);
    TEST_ASSERT_NOT_NULL(mock);
    TEST_ASSERT_EQUAL(ESP_OK, mock_http_transport_queue_response(mock, resp_200, 0));
    redirect_events_t events = { 0 };
    esp_http_client_config_t cfg = {
        .url = "http://test-server.local/old",
        .disable_auto_redirect = disable_auto_redirect,
        .event_handler = count_redirect_events,
        .user_data = &events.handler,
        .transport = mock,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    TEST_ASSERT_NOT_NULL(client);

    test_event_post_reset();
    TEST_ASSERT_EQUAL(ESP_OK, esp_http_client_perform(client));
    TEST_ASSERT_EQUAL(expected_status, esp_http_client_get_status_code(client));
    events.event_loop = test_event_post_redirect_count();

    esp_http_client_cleanup(client);
    mock_http_transport_destroy(mock);
    return events;
}

static const char *resp_302_without_location =
    "HTTP/1.1 302 Found\r\n"
    "Content-Length: 0\r\n"
    "\r\n";

TEST_CASE("a followed redirect is posted to the event loop only", "[esp_http_client][redirect][p0]")
{
    /* Shows that the counts below can see a redirect event: a followed 302
     * reaches the event loop, with its status, and not the event_handler. */
    redirect_events_t events = perform_get_counting_redirects(resp_302, false, 200);
    TEST_ASSERT_EQUAL(0, events.handler);
    TEST_ASSERT_EQUAL(1, events.event_loop);
    TEST_ASSERT_EQUAL(302, test_event_post_last_redirect_status());
}

TEST_CASE("a 3xx without Location is returned to the caller", "[esp_http_client][redirect][p0][negative]")
{
    /* Nothing to follow: the 302 is the answer, not an error, and no redirect
     * event is raised anywhere. */
    redirect_events_t events = perform_get_counting_redirects(resp_302_without_location, false, 302);
    TEST_ASSERT_EQUAL(0, events.handler);
    TEST_ASSERT_EQUAL(0, events.event_loop);
}

TEST_CASE("disable_auto_redirect reports a 3xx without Location", "[esp_http_client][redirect][p0][negative]")
{
    /* An app that follows redirects itself still gets the event and decides. */
    redirect_events_t events = perform_get_counting_redirects(resp_302_without_location, true, 302);
    TEST_ASSERT_EQUAL(1, events.handler);
    TEST_ASSERT_EQUAL(1, events.event_loop);
}

#endif // CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT
