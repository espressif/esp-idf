/*
 * SPDX-FileCopyrightText: 2017-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <inttypes.h>
#include <string.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_hid_common.h"
#if (CONFIG_GATTS_ENABLE || CONFIG_GATTC_ENABLE)
#include "esp_gatt_defs.h"
#endif
#if CONFIG_BT_NIMBLE_ENABLED
#include "host/ble_hs.h"
#endif
static const char *TAG = "hid_parser";

typedef struct {
    uint16_t appearance;
    uint8_t usage_mask;
    uint8_t reports_len;
    esp_hid_report_item_t reports[64];
} temp_hid_report_map_t;

typedef struct {
    uint8_t cmd;
    uint8_t len;
    union {
        uint32_t value;
        uint8_t data[4];
    };
} hid_report_cmd_t;

typedef struct {
    uint16_t usage_page;
    uint16_t usage;
    uint16_t inner_usage_page;
    uint16_t inner_usage;
    uint8_t report_id;
    uint16_t input_len;
    uint16_t output_len;
    uint16_t feature_len;
} hid_report_params_t;

typedef enum {
    PARSE_WAIT_USAGE_PAGE, PARSE_WAIT_USAGE, PARSE_WAIT_COLLECTION_APPLICATION, PARSE_WAIT_END_COLLECTION
} parse_step_t;

typedef struct {
    parse_step_t parse_step;
    uint8_t collection_depth;
    hid_report_params_t report_params;
    uint16_t report_size;
    uint16_t report_count;
    bool new_map;
    temp_hid_report_map_t *temp_map;
} hid_parse_ctx_t;

static int add_report(temp_hid_report_map_t *map, esp_hid_report_item_t *item)
{
    if (map->reports_len >= 64) {
        ESP_LOGE(TAG, "reports overflow");
        return -1;
    }
    memcpy(&(map->reports[map->reports_len]), item, sizeof(esp_hid_report_item_t));
    map->reports_len++;
    return 0;
}

static int add_report_len_bits_to(uint16_t *len_bits, uint16_t size, uint16_t count)
{
    uint32_t add = (uint32_t)size * (uint32_t)count;
    uint32_t new_len = (uint32_t)(*len_bits) + add;

    if (new_len > UINT16_MAX) {
        ESP_LOGE(TAG, "report length overflow: %u + %u * %u", *len_bits, size, count);
        return -1;
    }
    *len_bits = (uint16_t)new_len;
    return 0;
}

static int handle_report(hid_parse_ctx_t *ctx, hid_report_params_t *report, bool first)
{
    if (ctx->temp_map == NULL) {
        ctx->temp_map = (temp_hid_report_map_t *)calloc(1, sizeof(temp_hid_report_map_t));
        if (ctx->temp_map == NULL) {
            ESP_LOGE(TAG, "malloc failed");
            return -1;
        }
    }
    temp_hid_report_map_t *map = ctx->temp_map;
    if (first) {
        memset(map, 0, sizeof(temp_hid_report_map_t));
    }

    if (report->usage_page == HID_USAGE_PAGE_GENERIC_DESKTOP && report->usage == HID_USAGE_KEYBOARD) {
        //Keyboard
        map->usage_mask |= ESP_HID_USAGE_KEYBOARD;
        if (report->input_len > 0) {
            esp_hid_report_item_t item = {
                .usage = ESP_HID_USAGE_KEYBOARD,
                .report_id = report->report_id,
                .report_type = ESP_HID_REPORT_TYPE_INPUT,
                .protocol_mode = ESP_HID_PROTOCOL_MODE_REPORT,
                .value_len = report->input_len / 8,
            };
            if (add_report(map, &item) != 0) {
                return -1;
            }

            item.protocol_mode = ESP_HID_PROTOCOL_MODE_BOOT;
            item.value_len = 8;
            if (add_report(map, &item) != 0) {
                return -1;
            }
        }
        if (report->output_len > 0) {
            esp_hid_report_item_t item = {
                .usage = ESP_HID_USAGE_KEYBOARD,
                .report_id = report->report_id,
                .report_type = ESP_HID_REPORT_TYPE_OUTPUT,
                .protocol_mode = ESP_HID_PROTOCOL_MODE_REPORT,
                .value_len = report->output_len / 8,
            };
            if (add_report(map, &item) != 0) {
                return -1;
            }

            item.protocol_mode = ESP_HID_PROTOCOL_MODE_BOOT;
            item.value_len = 1;
            if (add_report(map, &item) != 0) {
                return -1;
            }
        }
    } else if (report->usage_page == HID_USAGE_PAGE_GENERIC_DESKTOP && report->usage == HID_USAGE_MOUSE) {
        //Mouse
        map->usage_mask |= ESP_HID_USAGE_MOUSE;
        if (report->input_len > 0) {
            esp_hid_report_item_t item = {
                .usage = ESP_HID_USAGE_MOUSE,
                .report_id = report->report_id,
                .report_type = ESP_HID_REPORT_TYPE_INPUT,
                .protocol_mode = ESP_HID_PROTOCOL_MODE_REPORT,
                .value_len = report->input_len / 8,
            };
            if (add_report(map, &item) != 0) {
                return -1;
            }

            item.protocol_mode = ESP_HID_PROTOCOL_MODE_BOOT;
            item.value_len = 3;
            if (add_report(map, &item) != 0) {
                return -1;
            }
        }
    } else {
        esp_hid_usage_t cusage = ESP_HID_USAGE_GENERIC;
        if (report->usage_page == HID_USAGE_PAGE_GENERIC_DESKTOP) {
            if (report->usage == HID_USAGE_JOYSTICK) {
                //Joystick
                map->usage_mask |= ESP_HID_USAGE_JOYSTICK;
                cusage = ESP_HID_USAGE_JOYSTICK;
            } else if (report->usage == HID_USAGE_GAMEPAD) {
                //Gamepad
                map->usage_mask |= ESP_HID_USAGE_GAMEPAD;
                cusage = ESP_HID_USAGE_GAMEPAD;
            }
        } else if (report->usage_page == HID_USAGE_PAGE_CONSUMER_DEVICE && report->usage == HID_USAGE_CONSUMER_CONTROL) {
            //Consumer Control
            map->usage_mask |= ESP_HID_USAGE_CCONTROL;
            cusage = ESP_HID_USAGE_CCONTROL;
        } else if (report->usage_page >= 0xFF) {
            //Vendor
            map->usage_mask |= ESP_HID_USAGE_VENDOR;
            cusage = ESP_HID_USAGE_VENDOR;
        }
        //Generic
        esp_hid_report_item_t item = {
            .usage = cusage,
            .report_id = report->report_id,
            .report_type = ESP_HID_REPORT_TYPE_INPUT,
            .protocol_mode = ESP_HID_PROTOCOL_MODE_REPORT,
            .value_len = report->input_len / 8,
        };
        if (report->input_len > 0) {
            if (add_report(map, &item) != 0) {
                return -1;
            }
        }
        if (report->output_len > 0) {
            item.report_type = ESP_HID_REPORT_TYPE_OUTPUT;
            item.value_len = report->output_len / 8;
            if (add_report(map, &item) != 0) {
                return -1;
            }
        }
        if (report->feature_len > 0) {
            item.report_type = ESP_HID_REPORT_TYPE_FEATURE;
            item.value_len = report->feature_len / 8;
            if (add_report(map, &item) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int parse_cmd(const uint8_t *data, size_t len, size_t index, hid_report_cmd_t **out)
{
    if (index == len) {
        return 0;
    }
    hid_report_cmd_t *cmd = (hid_report_cmd_t *)malloc(sizeof(hid_report_cmd_t));
    if (cmd == NULL) {
        return -1;
    }
    const uint8_t *dp = data + index;
    cmd->cmd = *dp & 0xFC;
    cmd->len = *dp & 0x03;
    cmd->value = 0;
    if (cmd->len == 3) {
        cmd->len = 4;
    }
    if ((len - index - 1) < cmd->len) {
        ESP_LOGE(TAG, "not enough bytes! cmd: 0x%02x, len: %u, index: %u", cmd->cmd, cmd->len, index);
        free(cmd);
        return -1;
    }
    memcpy(cmd->data, dp + 1, cmd->len);
    *out = cmd;
    return cmd->len + 1;
}

static int handle_cmd(hid_parse_ctx_t *ctx, hid_report_cmd_t *cmd)
{
    switch (ctx->parse_step) {
    case PARSE_WAIT_USAGE_PAGE: {
        if (cmd->cmd != HID_RM_USAGE_PAGE) {
            ESP_LOGE(TAG, "expected USAGE_PAGE, but got 0x%02x", cmd->cmd);
            return -1;
        }
        ctx->report_size = 0;
        ctx->report_count = 0;
        memset(&ctx->report_params, 0, sizeof(hid_report_params_t));
        ctx->report_params.usage_page = cmd->value;
        ctx->parse_step = PARSE_WAIT_USAGE;
        break;
    }
    case PARSE_WAIT_USAGE: {
        if (cmd->cmd != HID_RM_USAGE) {
            ESP_LOGE(TAG, "expected USAGE, but got 0x%02x", cmd->cmd);
            ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
            return -1;
        }
        ctx->report_params.usage = cmd->value;
        ctx->parse_step = PARSE_WAIT_COLLECTION_APPLICATION;
        break;
    }
    case PARSE_WAIT_COLLECTION_APPLICATION: {
        if (cmd->cmd != HID_RM_COLLECTION) {
            ESP_LOGE(TAG, "expected COLLECTION, but got 0x%02x", cmd->cmd);
            ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
            return -1;
        }
        if (cmd->value != 1) {
            ESP_LOGE(TAG, "expected APPLICATION, but got 0x%02x", cmd->value);
            ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
            return -1;
        }
        ctx->report_params.report_id = 0;
        ctx->collection_depth = 1;
        ctx->parse_step = PARSE_WAIT_END_COLLECTION;
        break;
    }
    case PARSE_WAIT_END_COLLECTION: {
        if (cmd->cmd == HID_RM_REPORT_ID) {
            if (ctx->report_params.report_id && ctx->report_params.report_id != cmd->value) {
                //report id changed mid collection
                if (ctx->report_params.input_len & 0x7) {
                    ESP_LOGE(TAG, "ERROR: INPUT report does not amount to full bytes! %d (%d)", ctx->report_params.input_len, ctx->report_params.input_len & 0x7);
                } else if (ctx->report_params.output_len & 0x7) {
                    ESP_LOGE(TAG, "ERROR: OUTPUT report does not amount to full bytes! %d (%d)", ctx->report_params.output_len, ctx->report_params.output_len & 0x7);
                } else if (ctx->report_params.feature_len & 0x7) {
                    ESP_LOGE(TAG, "ERROR: FEATURE report does not amount to full bytes! %d (%d)", ctx->report_params.feature_len, ctx->report_params.feature_len & 0x7);
                } else {
                    //SUCCESS!!!
                    int res = handle_report(ctx, &ctx->report_params, ctx->new_map);
                    if (res != 0) {
                        ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
                        return -1;
                    }
                    ctx->new_map = false;

                    ctx->report_params.input_len = 0;
                    ctx->report_params.output_len = 0;
                    ctx->report_params.feature_len = 0;
                    ctx->report_params.usage = ctx->report_params.inner_usage;
                    ctx->report_params.usage_page = ctx->report_params.inner_usage_page;
                }
            }
            ctx->report_params.report_id = cmd->value;
        } else if (cmd->cmd == HID_RM_USAGE_PAGE) {
            ctx->report_params.inner_usage_page = cmd->value;
        } else if (cmd->cmd == HID_RM_USAGE) {
            ctx->report_params.inner_usage = cmd->value;
        } else if (cmd->cmd == HID_RM_REPORT_SIZE) {
            if (cmd->value > UINT16_MAX) {
                ESP_LOGE(TAG, "REPORT_SIZE too large: %" PRIu32, cmd->value);
                ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
                return -1;
            }
            ctx->report_size = (uint16_t)cmd->value;
        } else if (cmd->cmd == HID_RM_REPORT_COUNT) {
            if (cmd->value > UINT16_MAX) {
                ESP_LOGE(TAG, "REPORT_COUNT too large: %" PRIu32, cmd->value);
                ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
                return -1;
            }
            ctx->report_count = (uint16_t)cmd->value;
        } else if (cmd->cmd == HID_RM_INPUT) {
            if (add_report_len_bits_to(&ctx->report_params.input_len, ctx->report_size, ctx->report_count) != 0) {
                ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
                return -1;
            }
        } else if (cmd->cmd == HID_RM_OUTPUT) {
            if (add_report_len_bits_to(&ctx->report_params.output_len, ctx->report_size, ctx->report_count) != 0) {
                ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
                return -1;
            }
        } else if (cmd->cmd == HID_RM_FEATURE) {
            if (add_report_len_bits_to(&ctx->report_params.feature_len, ctx->report_size, ctx->report_count) != 0) {
                ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
                return -1;
            }
        } else if (cmd->cmd == HID_RM_COLLECTION) {
            ctx->collection_depth += 1;
        } else if (cmd->cmd == HID_RM_END_COLLECTION) {
            ctx->collection_depth -= 1;
            if (ctx->collection_depth == 0) {
                if (ctx->report_params.input_len & 0x7) {
                    ESP_LOGE(TAG, "ERROR: INPUT report does not amount to full bytes! %d (%d)", ctx->report_params.input_len, ctx->report_params.input_len & 0x7);
                } else if (ctx->report_params.output_len & 0x7) {
                    ESP_LOGE(TAG, "ERROR: OUTPUT report does not amount to full bytes! %d (%d)", ctx->report_params.output_len, ctx->report_params.output_len & 0x7);
                } else if (ctx->report_params.feature_len & 0x7) {
                    ESP_LOGE(TAG, "ERROR: FEATURE report does not amount to full bytes! %d (%d)", ctx->report_params.feature_len, ctx->report_params.feature_len & 0x7);
                } else {
                    //SUCCESS!!!
                    int res = handle_report(ctx, &ctx->report_params, ctx->new_map);
                    if (res != 0) {
                        ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
                        return -1;
                    }
                    ctx->new_map = false;
                }
                ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
            }
        }

        break;
    }
    default:
        ctx->parse_step = PARSE_WAIT_USAGE_PAGE;
        break;
    }
    return 0;
}

esp_hid_report_map_t *esp_hid_parse_report_map(const uint8_t *hid_rm, size_t hid_rm_len)
{
    size_t index = 0;
    int res;
    hid_parse_ctx_t ctx = {
        .parse_step = PARSE_WAIT_USAGE_PAGE,
        .new_map = true,
    };

    while (index < hid_rm_len) {
        hid_report_cmd_t *cmd;
        res = parse_cmd(hid_rm, hid_rm_len, index, &cmd);
        if (res < 0) {
            ESP_LOGE(TAG, "Failed parsing the descriptor at index: %u", index);
            free(ctx.temp_map);
            return NULL;
        }
        index += res;
        res = handle_cmd(&ctx, cmd);
        free(cmd);
        if (res != 0) {
            free(ctx.temp_map);
            return NULL;
        }
    }

    temp_hid_report_map_t *map = ctx.temp_map;
    if (map == NULL) {
        return NULL;
    }

    esp_hid_report_map_t *out = (esp_hid_report_map_t *)calloc(1, sizeof(esp_hid_report_map_t));
    if (out == NULL) {
        ESP_LOGE(TAG, "hid_report_map malloc failed");
        free(ctx.temp_map);
        return NULL;
    }

    esp_hid_report_item_t *reports = (esp_hid_report_item_t *)calloc(1, map->reports_len * sizeof(esp_hid_report_item_t));
    if (reports == NULL) {
        ESP_LOGE(TAG, "hid_report_items malloc failed! %u maps", map->reports_len);
        free(out);
        free(ctx.temp_map);
        return NULL;
    }

    if (map->usage_mask & ESP_HID_USAGE_KEYBOARD) {
        out->usage = ESP_HID_USAGE_KEYBOARD;
        out->appearance = ESP_HID_APPEARANCE_KEYBOARD;
    } else if (map->usage_mask & ESP_HID_USAGE_MOUSE) {
        out->usage = ESP_HID_USAGE_MOUSE;
        out->appearance = ESP_HID_APPEARANCE_MOUSE;
    } else if (map->usage_mask & ESP_HID_USAGE_JOYSTICK) {
        out->usage = ESP_HID_USAGE_JOYSTICK;
        out->appearance = ESP_HID_APPEARANCE_JOYSTICK;
    } else if (map->usage_mask & ESP_HID_USAGE_GAMEPAD) {
        out->usage = ESP_HID_USAGE_GAMEPAD;
        out->appearance = ESP_HID_APPEARANCE_GAMEPAD;
    } else if (map->usage_mask & ESP_HID_USAGE_CCONTROL) {
        out->usage = ESP_HID_USAGE_CCONTROL;
        out->appearance = ESP_HID_APPEARANCE_KEYBOARD;
    } else {
        out->usage = ESP_HID_USAGE_GENERIC;
        out->appearance = ESP_HID_APPEARANCE_GENERIC;
    }
    out->reports_len = map->reports_len;
    memcpy(reports, map->reports, map->reports_len * sizeof(esp_hid_report_item_t));
    out->reports = reports;
    free(ctx.temp_map);

    return out;
}

void esp_hid_free_report_map(esp_hid_report_map_t *map)
{
    if (map != NULL) {
        free(map->reports);
        free(map);
    }
}

esp_hid_usage_t esp_hid_usage_from_appearance(uint16_t appearance)
{
    return ESP_HID_USAGE_GENERIC;
}

esp_hid_usage_t esp_hid_usage_from_cod(uint32_t cod)
{
    return ESP_HID_USAGE_GENERIC;
}

static const char *s_unknown_str = "UNKNOWN";
static const char *s_hid_protocol_names[] = {"BOOT", "REPORT"};
static const char *s_hid_report_type_names[] = {"NULL", "INPUT", "OUTPUT", "FEATURE"};
static const char *s_hid_cod_major_names[] = {"MISC", "COMPUTER", "PHONE", "LAN_NAP", "AV", "PERIPHERAL", "IMAGING", "WEARABLE", "TOY", "HEALTH"};
static const char *s_hid_cod_minor_names[7] = {"GENERIC", "JOYSTICK", "GAMEPAD", "REMOTE", "SENSOR", "TABLET", "CARD_READER"};

const char *esp_hid_usage_str(esp_hid_usage_t usage)
{
    switch (usage) {
    case ESP_HID_USAGE_GENERIC: return "GENERIC";
    case ESP_HID_USAGE_KEYBOARD: return "KEYBOARD";
    case ESP_HID_USAGE_MOUSE: return "MOUSE";
    case ESP_HID_USAGE_JOYSTICK: return "JOYSTICK";
    case ESP_HID_USAGE_GAMEPAD: return "GAMEPAD";
    case ESP_HID_USAGE_CCONTROL: return "CCONTROL";
    case ESP_HID_USAGE_VENDOR: return "VENDOR";
    default: break;
    }
    return s_unknown_str;
}

const char *esp_hid_protocol_mode_str(uint8_t protocol)
{
    if (protocol >= (sizeof(s_hid_protocol_names) / sizeof(s_hid_protocol_names[0]))) {
        return s_unknown_str;
    }
    return s_hid_protocol_names[protocol];
}

const char *esp_hid_report_type_str(uint8_t report_type)
{
    if (report_type >= (sizeof(s_hid_report_type_names) / sizeof(s_hid_report_type_names[0]))) {
        return s_unknown_str;
    }
    return s_hid_report_type_names[report_type];
}

const char *esp_hid_cod_major_str(uint8_t cod_major)
{
    if (cod_major >= (sizeof(s_hid_cod_major_names) / sizeof(s_hid_cod_major_names[0]))) {
        return s_unknown_str;
    }
    return s_hid_cod_major_names[cod_major];
}

void esp_hid_cod_minor_print(uint8_t cod_min, FILE *fp)
{
    if (cod_min & ESP_HID_COD_MIN_KEYBOARD) {
        fputs("KEYBOARD", fp);
    }
    if (cod_min & ESP_HID_COD_MIN_MOUSE) {
        if (cod_min & ESP_HID_COD_MIN_KEYBOARD) {
            fputs("+", fp);
        }
        fputs("MOUSE", fp);
    }
    if (cod_min & 0xF0) {
        if (cod_min & 0x0F) {
            fputs("+", fp);
        } else {
            return;
        }
    }
    cod_min &= 0x0F;
    if (cod_min < ESP_HID_COD_MIN_MAX) {
        fprintf(fp, "%s", s_hid_cod_minor_names[cod_min]);
    }
}

/* Core HCI disconnect statuses (Vol 1 Part F). Shared by Bluedroid GATT
 * conn reasons and NimBLE BLE_HS_HCI_ERR(hci_status).
 */
static const char *ble_hci_disconn_reason_str(int hci_reason)
{
    switch (hci_reason) {
    case 0x05: return "AUTH_FAIL";
    case 0x06: return "PINKEY_MISSING";
    case 0x08: return "TIMEOUT";
    case 0x13: return "TERMINATE_PEER_USER";
    case 0x14: return "TERMINATE_PEER_RESOURCES";
    case 0x15: return "TERMINATE_PEER_POWER_OFF";
    case 0x16: return "TERMINATE_LOCAL_HOST";
    case 0x1f: return "UNSPECIFIED";
    case 0x22: return "LMP_TIMEOUT";
    case 0x28: return "INSTANT_PASSED";
    case 0x3b: return "UNACCEPTABLE_CONN_PARAMS";
    case 0x3d: return "MIC_FAILURE";
    case 0x3e: return "FAIL_ESTABLISH";
    default: return NULL;
    }
}

const char *esp_hid_disconnect_reason_str(esp_hid_transport_t transport, int reason)
{
    const char *str;

    if (transport != ESP_HID_TRANSPORT_BLE) {
        return s_unknown_str;
    }

#if CONFIG_BT_NIMBLE_ENABLED
    /* NimBLE GAP posts BLE_HS_HCI_ERR(hci) = 0x200 + hci. Do not fall through:
     * HCI 0x01 would collide with Bluedroid ESP_GATT_CONN_L2C_FAILURE.
     */
    if (reason > BLE_HS_ERR_HCI_BASE && reason < BLE_HS_ERR_L2C_BASE) {
        str = ble_hci_disconn_reason_str(reason - BLE_HS_ERR_HCI_BASE);
        return str ? str : s_unknown_str;
    }
#endif

#if (CONFIG_GATTS_ENABLE || CONFIG_GATTC_ENABLE)
    switch ((esp_gatt_conn_reason_t)reason) {
    case ESP_GATT_CONN_L2C_FAILURE: return "L2C_FAILURE";
    case ESP_GATT_CONN_CONN_CANCEL: return "CONN_CANCEL";
    case ESP_GATT_CONN_NONE: return "NONE";
    default:
        break;
    }
#endif /* CONFIG_GATTS_ENABLE || CONFIG_GATTC_ENABLE */

    str = ble_hci_disconn_reason_str(reason);
    return str ? str : s_unknown_str;
}
