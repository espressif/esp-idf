/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "argtable3/argtable3.h"
#include "esp_console.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "cmd_tps55288.h"

static const char *TAG = "example";

/* IOUT_LIMIT bit6:0 is 0.5 mV per LSB. */
/* I(mA) = code * 500 / R(mohm). */
#define TPS55288_IOUT_LIMIT_LSB_UV      500
#define TPS55288_IOUT_LIMIT_MAX_CODE    127

#define TPS55288_STATUS_SCP             (1U << 7)
#define TPS55288_STATUS_OCP             (1U << 6)
#define TPS55288_STATUS_OVP             (1U << 5)

static tps55288_handle_t s_tps;

void tps55288_log_status(uint8_t status)
{
    const char *mode;

    switch (status & 0x03) {
    case 0x00:
        mode = "boost";
        break;
    case 0x01:
        mode = "buck";
        break;
    case 0x02:
        mode = "buck-boost";
        break;
    default:
        mode = "not switching";
        break;
    }

    ESP_LOGI(TAG, "STATUS=0x%02X SCP=%d OCP=%d OVP=%d mode=%s",
             status,
             (status & TPS55288_STATUS_SCP) ? 1 : 0,
             (status & TPS55288_STATUS_OCP) ? 1 : 0,
             (status & TPS55288_STATUS_OVP) ? 1 : 0,
             mode);
}

static esp_err_t tps55288_require(void)
{
    if (s_tps == NULL) {
        printf("TPS55288 is not available\n");
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static int do_status_cmd(int argc, char **argv)
{
    uint8_t status = 0;
    esp_err_t err;

    (void)argc;
    (void)argv;
    err = tps55288_require();
    if (err != ESP_OK) {
        return err;
    }
    err = tps55288_read_status(s_tps, &status);
    if (err != ESP_OK) {
        return err;
    }
    tps55288_log_status(status);
    return ESP_OK;
}

static struct {
    struct arg_int *mv;
    struct arg_end *end;
} vout_args;

static int do_vout_cmd(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&vout_args);
    esp_err_t err;

    if (nerrors != 0) {
        arg_print_errors(stderr, vout_args.end, argv[0]);
        return ESP_ERR_INVALID_ARG;
    }
    err = tps55288_require();
    if (err != ESP_OK) {
        return err;
    }
    return tps55288_set_vout_mv(s_tps, vout_args.mv->ival[0]);
}

static struct {
    struct arg_int *ma;
    struct arg_end *end;
} ilimit_args;

static int do_ilimit_cmd(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&ilimit_args);
    esp_err_t err;

    if (nerrors != 0) {
        arg_print_errors(stderr, ilimit_args.end, argv[0]);
        return ESP_ERR_INVALID_ARG;
    }
    err = tps55288_require();
    if (err != ESP_OK) {
        return err;
    }
    return tps55288_set_iout_limit_ma(s_tps, ilimit_args.ma->ival[0]);
}

static struct {
    struct arg_str *state;
    struct arg_end *end;
} output_args;

static int do_output_cmd(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&output_args);
    const char *state;
    esp_err_t err;

    if (nerrors != 0) {
        arg_print_errors(stderr, output_args.end, argv[0]);
        return ESP_ERR_INVALID_ARG;
    }

    state = output_args.state->sval[0];
    err = tps55288_require();
    if (err != ESP_OK) {
        return err;
    }
    if (strcmp(state, "on") == 0) {
        return tps55288_enable_output(s_tps, true);
    }
    if (strcmp(state, "off") == 0) {
        return tps55288_enable_output(s_tps, false);
    }

    printf("state must be on or off\n");
    return ESP_ERR_INVALID_ARG;
}

static struct {
    struct arg_int *reg;
    struct arg_int *value;
    struct arg_end *end;
} reg_args;

static int do_reg_cmd(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&reg_args);
    int reg;
    esp_err_t err;

    if (nerrors != 0) {
        arg_print_errors(stderr, reg_args.end, argv[0]);
        return ESP_ERR_INVALID_ARG;
    }

    reg = reg_args.reg->ival[0];
    if ((reg < 0) || (reg > 0x07)) {
        printf("register address must be 0x00-0x07\n");
        return ESP_ERR_INVALID_ARG;
    }
    err = tps55288_require();
    if (err != ESP_OK) {
        return err;
    }

    if (reg_args.value->count) {
        int value = reg_args.value->ival[0];
        if ((value < 0) || (value > 0xFF)) {
            printf("register value out of range\n");
            return ESP_ERR_INVALID_ARG;
        }
        return tps55288_write_reg(s_tps, reg, value);
    }

    uint8_t data = 0;
    err = tps55288_read_reg(s_tps, reg, &data);
    if (err == ESP_OK) {
        printf("reg 0x%02X = 0x%02X\n", reg, data);
    }
    return err;
}

void tps55288_register_console_cmd(tps55288_handle_t handle)
{
    static char ilimit_hint[48];
    uint32_t sense_resistor_mohm = CONFIG_TPS55288_SENSE_RESISTOR_MOHM;
    uint32_t limit_step_ma = TPS55288_IOUT_LIMIT_LSB_UV / sense_resistor_mohm;
    uint32_t limit_max_ma = (TPS55288_IOUT_LIMIT_MAX_CODE * TPS55288_IOUT_LIMIT_LSB_UV) / sense_resistor_mohm;

    s_tps = handle;

    const esp_console_cmd_t status_cmd = {
        .command = "status",
        .help = "Read TPS55288 STATUS",
        .hint = NULL,
        .func = &do_status_cmd,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&status_cmd));

    vout_args.mv = arg_int1(NULL, NULL, "<mV>", "Output voltage in millivolts (800-21260, 20 mV step)");
    vout_args.end = arg_end(1);
    const esp_console_cmd_t vout_cmd = {
        .command = "vout",
        .help = "Set the TPS55288 output voltage",
        .hint = NULL,
        .func = &do_vout_cmd,
        .argtable = &vout_args,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&vout_cmd));

    snprintf(ilimit_hint, sizeof(ilimit_hint), "0-%" PRIu32 " mA, %" PRIu32 " mA step",
             limit_max_ma, limit_step_ma);
    ilimit_args.ma = arg_int1(NULL, NULL, "<mA>", ilimit_hint);
    ilimit_args.end = arg_end(1);
    const esp_console_cmd_t ilimit_cmd = {
        .command = "ilimit",
        .help = "Set the TPS55288 output current limit",
        .hint = NULL,
        .func = &do_ilimit_cmd,
        .argtable = &ilimit_args,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&ilimit_cmd));

    output_args.state = arg_str1(NULL, NULL, "<on|off>", "Enable or disable the converter output");
    output_args.end = arg_end(1);
    const esp_console_cmd_t output_cmd = {
        .command = "output",
        .help = "Turn the TPS55288 output on or off",
        .hint = NULL,
        .func = &do_output_cmd,
        .argtable = &output_args,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&output_cmd));

    reg_args.reg = arg_int1(NULL, NULL, "<reg>", "Register address 0x00-0x07");
    reg_args.value = arg_int0(NULL, NULL, "<value>", "Value to write; omit to read");
    reg_args.end = arg_end(2);
    const esp_console_cmd_t reg_cmd = {
        .command = "reg",
        .help = "Read or write one TPS55288 register",
        .hint = NULL,
        .func = &do_reg_cmd,
        .argtable = &reg_args,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&reg_cmd));
}
