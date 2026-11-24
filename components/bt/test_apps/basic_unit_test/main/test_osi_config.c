/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * config_new() parses the bt_cfg_keyN blobs config_save() writes.
 * A value longer than 1023 bytes must not drop the sections after it.
 * A blob that does not end in '\n' must stop at the buffer and keep the
 * whole lines in front of that tail.
 * A failed read must leave the stored blob in place. btc_config_init()
 * starts empty instead of saving that empty config back.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "esp_err.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "osi/config.h"

extern void test_case_cleanup_set(void (*cleanup)(void));
void config_test_fail_nvs_read(unsigned skip, esp_err_t err);
bool btc_config_init(void);
bool btc_config_clean_up(void);
bool btc_config_has_section(const char *section);
int btc_config_file_path_get(char *file_path);
int btc_config_file_path_update(const char *file_path);

/* config.c chunks a save at this size and only reads the next key when a blob is full. */
#define OSI_CFG_NS     "osi_cfg"
#define OSI_CFG_CHUNK  1536
#define OSI_CFG_LONG_VALUE   1700
#define OSI_CFG_LONG_NAME    1100

static char *s_buf;
static config_t *s_cfg;

static void cfg_reset_nvs(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, nvs_flash_erase());
    TEST_ASSERT_EQUAL(ESP_OK, nvs_flash_init());
}

static void cfg_end(void)
{
    config_free(s_cfg);
    s_cfg = NULL;
    free(s_buf);
    s_buf = NULL;
    cfg_reset_nvs();
}

static char *cfg_alloc(size_t size)
{
    free(s_buf);
    s_buf = calloc(1, size);
    TEST_ASSERT_NOT_NULL(s_buf);
    return s_buf;
}

static void cfg_begin(void)
{
    cfg_end();
    test_case_cleanup_set(cfg_end);
}

static void cfg_put_ns(const char *ns, int index, const void *data, size_t len)
{
    nvs_handle_t handle;
    char key[16];

    snprintf(key, sizeof(key), "bt_cfg_key%d", index);
    TEST_ASSERT_EQUAL(ESP_OK, nvs_open(ns, NVS_READWRITE, &handle));
    TEST_ASSERT_EQUAL(ESP_OK, nvs_set_blob(handle, key, data, len));
    TEST_ASSERT_EQUAL(ESP_OK, nvs_commit(handle));
    nvs_close(handle);
}

static void cfg_put(int index, const void *data, size_t len)
{
    cfg_put_ns(OSI_CFG_NS, index, data, len);
}

static size_t cfg_read_ns(const char *ns, int index, void *data, size_t cap)
{
    nvs_handle_t handle;
    char key[16];
    size_t len = cap;

    snprintf(key, sizeof(key), "bt_cfg_key%d", index);
    TEST_ASSERT_EQUAL(ESP_OK, nvs_open(ns, NVS_READWRITE, &handle));
    TEST_ASSERT_EQUAL(ESP_OK, nvs_get_blob(handle, key, data, &len));
    nvs_close(handle);
    return len;
}

static size_t cfg_append(char *dst, size_t used, size_t cap, const char *text)
{
    size_t len = strlen(text);

    TEST_ASSERT_TRUE(used <= cap);
    TEST_ASSERT_TRUE(len <= cap - used);
    memcpy(dst + used, text, len);
    return used + len;
}

static config_t *cfg_reload(void)
{
    config_free(s_cfg);
    s_cfg = config_new(OSI_CFG_NS);
    TEST_ASSERT_NOT_NULL(s_cfg);
    return s_cfg;
}

static config_t *cfg_empty(void)
{
    s_cfg = config_new_empty();
    TEST_ASSERT_NOT_NULL(s_cfg);
    return s_cfg;
}

void test_osi_config_prepare(void)
{
    esp_err_t err = nvs_flash_init();
    nvs_handle_t handle;
    uint8_t *blob;
    config_t *cfg;

    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Full chunk, then a real save. Both one-time NVS allocs must sit under the leak baseline. */
    blob = calloc(1, OSI_CFG_CHUNK);
    ESP_ERROR_CHECK(blob != NULL ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(nvs_open(OSI_CFG_NS, NVS_READWRITE, &handle));
    ESP_ERROR_CHECK(nvs_set_blob(handle, "bt_cfg_key0", blob, OSI_CFG_CHUNK));
    ESP_ERROR_CHECK(nvs_commit(handle));
    nvs_close(handle);
    free(blob);

    cfg = config_new(OSI_CFG_NS);
    ESP_ERROR_CHECK(cfg != NULL ? ESP_OK : ESP_FAIL);
    config_free(cfg);

    cfg_reset_nvs();
}

TEST_CASE("osi config round-trips sections and the last line", "[osi_config]")
{
    config_t *cfg;

    cfg_begin();
    cfg = cfg_empty();
    config_set_string(cfg, "DevA", "LinkKey", "abc", true);
    config_set_string(cfg, "DevB", "LinkKey", "def", true);
    TEST_ASSERT_TRUE(config_save(cfg, OSI_CFG_NS));

    cfg = cfg_reload();
    TEST_ASSERT_EQUAL_STRING("abc", config_get_string(cfg, "DevA", "LinkKey", NULL));
    TEST_ASSERT_EQUAL_STRING("def", config_get_string(cfg, "DevB", "LinkKey", NULL));
}

TEST_CASE("osi config keeps later sections after a long value", "[osi_config]")
{
    config_t *cfg;
    char *value;
    const char *got;

    /* Past the old 1023-byte line cap, and the saved line crosses a 1536-byte chunk. */
    cfg_begin();
    value = cfg_alloc(OSI_CFG_LONG_VALUE + 1);
    memset(value, 'a', OSI_CFG_LONG_VALUE);

    cfg = cfg_empty();
    config_set_string(cfg, "DevA", "HidDescriptor", value, true);
    config_set_string(cfg, "DevB", "LinkKey", "kept", true);
    TEST_ASSERT_TRUE(config_save(cfg, OSI_CFG_NS));

    cfg = cfg_reload();
    got = config_get_string(cfg, "DevA", "HidDescriptor", NULL);
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL(OSI_CFG_LONG_VALUE, strlen(got));
    TEST_ASSERT_EQUAL_MEMORY(value, got, OSI_CFG_LONG_VALUE);
    TEST_ASSERT_EQUAL_STRING("kept", config_get_string(cfg, "DevB", "LinkKey", NULL));
}

TEST_CASE("osi config keeps a long section name and the following section", "[osi_config]")
{
    config_t *cfg;
    char *name;
    const char *got;

    cfg_begin();
    name = cfg_alloc(OSI_CFG_LONG_NAME + 1);
    memset(name, 'S', OSI_CFG_LONG_NAME);

    cfg = cfg_empty();
    config_set_string(cfg, name, "LinkKey", "v", true);
    config_set_string(cfg, "Tail", "LinkKey", "ok", true);
    TEST_ASSERT_TRUE(config_save(cfg, OSI_CFG_NS));

    cfg = cfg_reload();
    TEST_ASSERT_TRUE(config_has_section(cfg, name));
    got = config_get_string(cfg, name, "LinkKey", NULL);
    TEST_ASSERT_EQUAL_STRING("v", got);
    TEST_ASSERT_EQUAL_STRING("ok", config_get_string(cfg, "Tail", "LinkKey", NULL));
}

TEST_CASE("osi config keeps complete lines when the blob ends mid-line", "[osi_config]")
{
    static const char text[] = "[DevA]\nLinkKey = abc\nHidDescriptor = 0011";
    config_t *cfg;

    cfg_begin();
    cfg_put(0, text, sizeof(text) - 1);

    cfg = cfg_reload();
    TEST_ASSERT_EQUAL_STRING("abc", config_get_string(cfg, "DevA", "LinkKey", NULL));
    TEST_ASSERT_NULL(config_get_string(cfg, "DevA", "HidDescriptor", NULL));

    TEST_ASSERT_TRUE(config_save(cfg, OSI_CFG_NS));
    cfg = cfg_reload();
    TEST_ASSERT_EQUAL_STRING("abc", config_get_string(cfg, "DevA", "LinkKey", NULL));
    TEST_ASSERT_NULL(config_get_string(cfg, "DevA", "HidDescriptor", NULL));
}

TEST_CASE("osi config keeps complete lines when a full chunk ends mid-line", "[osi_config]")
{
    char *buf;
    size_t used;
    config_t *cfg;

    cfg_begin();
    buf = cfg_alloc(OSI_CFG_CHUNK);
    used = cfg_append(buf, 0, OSI_CFG_CHUNK, "[DevA]\nLinkKey = abc\nHidDescriptor = ");
    memset(buf + used, 'b', OSI_CFG_CHUNK - used);
    cfg_put(0, buf, OSI_CFG_CHUNK);

    cfg = cfg_reload();
    TEST_ASSERT_EQUAL_STRING("abc", config_get_string(cfg, "DevA", "LinkKey", NULL));
    TEST_ASSERT_NULL(config_get_string(cfg, "DevA", "HidDescriptor", NULL));
    TEST_ASSERT_FALSE(config_has_section(cfg, "DevB"));
}

TEST_CASE("osi config loads a full chunk that ends on a newline", "[osi_config]")
{
    char *buf;
    size_t used;
    size_t value_len;
    const char *got;
    config_t *cfg;

    cfg_begin();
    buf = cfg_alloc(OSI_CFG_CHUNK);
    used = cfg_append(buf, 0, OSI_CFG_CHUNK, "[DevA]\nLinkKey = ");
    TEST_ASSERT_TRUE(used + 1 < OSI_CFG_CHUNK);
    value_len = OSI_CFG_CHUNK - used - 1;
    memset(buf + used, 'c', value_len);
    buf[OSI_CFG_CHUNK - 1] = '\n';
    cfg_put(0, buf, OSI_CFG_CHUNK);

    cfg = cfg_reload();
    got = config_get_string(cfg, "DevA", "LinkKey", NULL);
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL(value_len, strlen(got));
    TEST_ASSERT_EQUAL_MEMORY(buf + used, got, value_len);
}

TEST_CASE("osi config loads no section from a blob with no newline", "[osi_config]")
{
    char *buf;
    config_t *cfg;

    cfg_begin();
    buf = cfg_alloc(321);
    memset(buf, 'x', 321);
    cfg_put(0, buf, 321);

    cfg = cfg_reload();
    TEST_ASSERT_EQUAL_PTR(config_section_end(cfg), config_section_begin(cfg));
}

TEST_CASE("osi config skips blank, comment, and broken lines", "[osi_config]")
{
    static const char text[] =
        "\n"
        "# comment\n"
        "[]\n"
        "[open\n"
        "not a pair\n"
        "[DevA]\n"
        "LinkKey = abc\n"
        "[DevB]\n"
        "LinkKey = def\n";
    config_t *cfg;

    cfg_begin();
    cfg_put(0, text, sizeof(text) - 1);

    cfg = cfg_reload();
    TEST_ASSERT_EQUAL_STRING("abc", config_get_string(cfg, "DevA", "LinkKey", NULL));
    TEST_ASSERT_EQUAL_STRING("def", config_get_string(cfg, "DevB", "LinkKey", NULL));
}

static char s_btc_path[NVS_NS_NAME_MAX_SIZE];
static bool s_btc_path_set;
static bool s_btc_up;

static void btc_case_end(void)
{
    config_test_fail_nvs_read(0, ESP_OK);
    if (s_btc_up) {
        btc_config_clean_up();
        s_btc_up = false;
    }
    if (s_btc_path_set) {
        btc_config_file_path_update(s_btc_path);
        s_btc_path_set = false;
    }
    cfg_end();
}

/* |skip| reads still hit NVS, then one read fails. 0 is the size probe, 1 is the data read. */
static void btc_init_keeps_blob_after_read_fault(unsigned skip)
{
    static const char text[] = "[DevA]\nLinkKey = abc\n";
    uint8_t saved[64];
    uint8_t after[64];
    size_t saved_len;
    size_t after_len;
    config_t *loaded;

    cfg_end();
    test_case_cleanup_set(btc_case_end);
    TEST_ASSERT_EQUAL(0, btc_config_file_path_get(s_btc_path));
    s_btc_path_set = true;
    TEST_ASSERT_EQUAL(0, btc_config_file_path_update(OSI_CFG_NS));

    cfg_put(0, text, sizeof(text) - 1);
    saved_len = cfg_read_ns(OSI_CFG_NS, 0, saved, sizeof(saved));
    TEST_ASSERT_EQUAL(sizeof(text) - 1, saved_len);

    config_test_fail_nvs_read(skip, ESP_FAIL);
    TEST_ASSERT_TRUE(btc_config_init());
    s_btc_up = true;
    TEST_ASSERT_FALSE(btc_config_has_section("DevA"));

    after_len = cfg_read_ns(OSI_CFG_NS, 0, after, sizeof(after));
    TEST_ASSERT_EQUAL(saved_len, after_len);
    TEST_ASSERT_EQUAL_MEMORY(saved, after, saved_len);

    loaded = config_new(OSI_CFG_NS);
    TEST_ASSERT_NOT_NULL(loaded);
    TEST_ASSERT_EQUAL_STRING("abc", config_get_string(loaded, "DevA", "LinkKey", NULL));
    config_free(loaded);
}

TEST_CASE("osi config init does not write nvs when the blob cannot be read", "[osi_config]")
{
    btc_init_keeps_blob_after_read_fault(0);
}

TEST_CASE("osi config init does not write nvs when the blob data read fails", "[osi_config]")
{
    btc_init_keeps_blob_after_read_fault(1);
}
