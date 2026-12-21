/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "argtable3/argtable3.h"
#include "esp_console.h"
#include "class_driver_priv.h"

static const char *TAG = "multi_class";

static cdc_acm_dev_hdl_t s_cdc_cmd;

/**
 * @brief Append one decoded character when keyboard.txt exists
 */
void write_key_char(unsigned char key_char)
{
    int slot = -1;

    /*
    * A zero character is not written.
    */
    if (!key_char) {
        return;
    }
    /*
    * When APP_LOG_KEYBOARD_CHAR is set, log before the file write.
    * CR is logged as the text CR.
    */
#if APP_LOG_KEYBOARD_CHAR
    if (key_char == '\r') {
        ESP_LOGI(TAG, "Keyboard character CR");
    } else {
        ESP_LOGI(TAG, "Keyboard character '%c'", key_char);
    }
#endif

    /*
    * Append only when /usb<slot>/keyboard.txt is already on a mounted
    * drive. Enter is CR in this table, so also write LF. The HID
    * example writes that LF in hid_keyboard_print_char(). The no-drive
    * and missing-file sentences go out on CDC.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        if (s_msc[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        const char line[] = "No mounted MSC drive for this keyboard character";
        ESP_LOGI(TAG, "%s", line);
        cdc_tx_first(line);
        return;
    }

    char file_path[32];
    struct stat file_stat = {0};
    snprintf(file_path, sizeof(file_path), APP_MSC_MNT_PATH "%d" APP_KBD_FILE, slot);
    if (stat(file_path, &file_stat) != 0) {
        char line[80];
        snprintf(line, sizeof(line), "No %s for this keyboard character", file_path);
        ESP_LOGI(TAG, "%s", line);
        cdc_tx_first(line);
        return;
    }

    FILE *file = fopen(file_path, "a");
    if (file == NULL) {
        ESP_LOGE(TAG, "Failed to open file for writing");
        return;
    }
    fprintf(file, "%c", key_char);
    if (key_char == '\r') {
        fprintf(file, "\n");
    }
    fclose(file);
}

static void terminal_no_drive(cdc_acm_dev_hdl_t handle, bool any);

/**
 * @brief Send the MSC device info for the mounted drive
 */
static void terminal_status(cdc_acm_dev_hdl_t handle)
{
    bool any = false;

    /*
    * Read each mounted drive. A drive that does not answer is skipped.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        msc_host_device_info_t info;
        char text[160];
        const size_t megabyte = 1024 * 1024;
        uint64_t capacity;
        if (!s_msc[i].in_use) {
            continue;
        }
        any = true;
        if (msc_host_get_device_info(s_msc[i].handle.msc, &info) != ESP_OK) {
            ESP_LOGW(TAG, "Failed to read MSC device info");
            continue;
        }
        /*
        * Send capacity, sector size, sector count, PID, and VID.
        * print_device_info() in the MSC example prints these lines.
        */
        capacity = ((uint64_t)info.sector_size * info.sector_count) / megabyte;
        snprintf(text, sizeof(text),
                 "Device info:\n"
                 "\t Capacity: %llu MB\n"
                 "\t Sector size: %" PRIu32 "\n"
                 "\t Sector count: %" PRIu32 "\n"
                 "\t PID: 0x%04X \n"
                 "\t VID: 0x%04X \n",
                 capacity, info.sector_size, info.sector_count, info.idProduct, info.idVendor);
        cdc_tx(handle, text);
#ifndef CONFIG_LIBC_NEWLIB_NANO_FORMAT
        /*
        * Send the three strings when wcstombs() succeeds. The MSC
        * example prints them with wprintf().
        */
        char narrow[MSC_STR_DESC_SIZE];
        char row[80];
        if (wcstombs(narrow, info.iProduct, sizeof(narrow)) != (size_t) -1) {
            snprintf(row, sizeof(row), "\t iProduct: %s \n", narrow);
            cdc_tx(handle, row);
        }
        if (wcstombs(narrow, info.iManufacturer, sizeof(narrow)) != (size_t) -1) {
            snprintf(row, sizeof(row), "\t iManufacturer: %s \n", narrow);
            cdc_tx(handle, row);
        }
        if (wcstombs(narrow, info.iSerialNumber, sizeof(narrow)) != (size_t) -1) {
            snprintf(row, sizeof(row), "\t iSerialNumber: %s \n", narrow);
            cdc_tx(handle, row);
        }
#endif
    }
    /*
    * No mounted drive.
    */
    terminal_no_drive(handle, any);
}

/**
 * @brief Send the root names of the mounted drive
 */
static void terminal_ls(cdc_acm_dev_hdl_t handle)
{
    bool any = false;

    /*
    * Open the root of each mounted drive.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        char mount_path[16];
        DIR *dh;
        struct dirent *entry;
        if (!s_msc[i].in_use) {
            continue;
        }
        any = true;
        snprintf(mount_path, sizeof(mount_path), APP_MSC_MNT_PATH "%d", i);
        dh = opendir(mount_path);
        if (!dh) {
            ESP_LOGE(TAG, "Failed to open directory: %s", mount_path);
            continue;
        }
        /*
        * The root has no "." entry. An empty directory would send
        * nothing, so send the mount path itself.
        */
        bool named = false;
        while ((entry = readdir(dh)) != NULL) {
            char row[280];
            named = true;
            snprintf(row, sizeof(row), "%s/%s\n", mount_path, entry->d_name);
            cdc_tx(handle, row);
        }
        closedir(dh);
        if (!named) {
            char row[32];
            snprintf(row, sizeof(row), "%s/\n", mount_path);
            cdc_tx(handle, row);
        }
    }
    /*
    * No mounted drive.
    */
    terminal_no_drive(handle, any);
}

/**
 * @brief Tell the terminal that no MSC drive is mounted
 */
static void terminal_no_drive(cdc_acm_dev_hdl_t handle, bool any)
{
    /*
    * Nothing to say when a drive was mounted.
    */
    if (any) {
        return;
    }
    /*
    * Say that no MSC drive is mounted.
    */
    const char line[] = "No mounted MSC drive\n";
    ESP_LOGI(TAG, "No mounted MSC drive");
    cdc_tx(handle, line);
}

/**
 * @brief Build /usb<slot>/<name> when the name fits
 */
static bool msc_file_path(char *file_path, size_t size, int slot, const char *name)
{
    int n = snprintf(file_path, size, APP_MSC_MNT_PATH "%d/%s", slot, name);
    return n > 0 && n < (int)size;
}

/**
 * @brief Create an empty file on the mounted drive
 *
 * name is keyboard.txt when the command omits it.
 */
static void terminal_create(cdc_acm_dev_hdl_t handle, const char *name)
{
    bool any = false;

    /*
    * Create keyboard.txt on each mounted drive.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        char file_path[32];
        char row[80];
        struct stat file_stat = {0};
        if (!s_msc[i].in_use) {
            continue;
        }
        any = true;
        if (!msc_file_path(file_path, sizeof(file_path), i, name)) {
            cdc_tx(handle, "File name is too long\n");
            continue;
        }
        /*
        * An existing file is left as it is.
        */
        if (stat(file_path, &file_stat) == 0) {
            snprintf(row, sizeof(row), "%s already exists\n", file_path);
            cdc_tx(handle, row);
            continue;
        }
        /*
        * Otherwise create an empty file.
        */
        ESP_LOGI(TAG, "Creating file");
        FILE *file = fopen(file_path, "w");
        if (file == NULL) {
            ESP_LOGE(TAG, "Failed to open file for writing");
            cdc_tx(handle, "Failed to open file for writing\n");
            continue;
        }
        fclose(file);
        snprintf(row, sizeof(row), "Created %s\n", file_path);
        cdc_tx(handle, row);
    }
    /*
    * Say so when no drive is mounted.
    */
    terminal_no_drive(handle, any);
}

/**
 * @brief Send the start of one file on the mounted drive
 *
 * name is keyboard.txt when the command omits it.
 */
static void terminal_read(cdc_acm_dev_hdl_t handle, const char *name)
{
    bool any = false;

    /*
    * Open keyboard.txt on each mounted drive.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        char file_path[32];
        char line[64];
        char row[96];
        FILE *file;
        if (!s_msc[i].in_use) {
            continue;
        }
        any = true;
        if (!msc_file_path(file_path, sizeof(file_path), i, name)) {
            cdc_tx(handle, "File name is too long\n");
            continue;
        }
        ESP_LOGI(TAG, "Reading file");
        file = fopen(file_path, "r");
        if (file == NULL) {
            ESP_LOGE(TAG, "Failed to open file for reading");
            cdc_tx(handle, "Failed to open file for reading\n");
            continue;
        }
        /*
        * fgets() fills a 64-byte buffer and stops at 63 characters.
        * One LF is removed.
        */
        if (fgets(line, sizeof(line), file) == NULL) {
            line[0] = '\0';
        }
        fclose(file);
        char *pos = strchr(line, '\n');
        if (pos) {
            *pos = '\0';
        }
        ESP_LOGI(TAG, "Read from file '%s': '%s'", file_path, line);
        snprintf(row, sizeof(row), "%s\n", line);
        cdc_tx(handle, row);
    }
    /*
    * Say so when no drive is mounted.
    */
    terminal_no_drive(handle, any);
}

/**
 * @brief Remove one file on the mounted drive
 *
 * name is keyboard.txt when the command omits it.
 */
static void terminal_delete(cdc_acm_dev_hdl_t handle, const char *name)
{
    bool any = false;

    /*
    * Delete keyboard.txt on each mounted drive, or say why it was not
    * deleted.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        char file_path[32];
        char row[80];
        struct stat file_stat = {0};
        if (!s_msc[i].in_use) {
            continue;
        }
        any = true;
        if (!msc_file_path(file_path, sizeof(file_path), i, name)) {
            cdc_tx(handle, "File name is too long\n");
            continue;
        }
        if (stat(file_path, &file_stat) != 0) {
            snprintf(row, sizeof(row), "No %s\n", file_path);
            cdc_tx(handle, row);
        } else if (remove(file_path) != 0) {
            ESP_LOGE(TAG, "remove failed with errno: %s", strerror(errno));
            snprintf(row, sizeof(row), "Failed to delete %s\n", file_path);
            cdc_tx(handle, row);
            continue;
        } else {
            snprintf(row, sizeof(row), "Deleted %s\n", file_path);
            cdc_tx(handle, row);
        }
    }
    /*
    * Say so when no drive is mounted.
    */
    terminal_no_drive(handle, any);
}

/**
 * @brief Format the mounted drive with msc_host_vfs_format()
 */
static void terminal_format(cdc_acm_dev_hdl_t handle)
{
    bool any = false;

    /*
    * Format each mounted drive, then mount that path again.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        const esp_vfs_fat_mount_config_t mount_config = {
            .format_if_mount_failed = false,
            .max_files = 3,
            .allocation_unit_size = 8192,
        };
        char mount_path[16];
        char row[80];
        msc_host_vfs_handle_t vfs_handle = NULL;
        esp_err_t err;
        if (!s_msc[i].in_use) {
            continue;
        }
        any = true;
        snprintf(mount_path, sizeof(mount_path), APP_MSC_MNT_PATH "%d", i);
        /*
        * f_mkfs uses FM_ANY | FM_SFD, so the logical drive becomes one
        * FAT volume and the partition table is not kept. f_mkfs clears
        * the mounted filesystem object.
        */
        err = msc_host_vfs_format(s_msc[i].handle.msc, &mount_config, s_msc_vfs[i]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to format MSC device: %s", esp_err_to_name(err));
            snprintf(row, sizeof(row), "Format failed: %s\n", esp_err_to_name(err));
            cdc_tx(handle, row);
            continue;
        }
        /*
        * unregister frees the VFS handle. Register the same path so
        * create and ls open the new volume.
        */
        msc_host_vfs_unregister(s_msc_vfs[i]);
        s_msc_vfs[i] = NULL;
        err = msc_host_vfs_register(s_msc[i].handle.msc, mount_path, &mount_config, &vfs_handle);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to mount MSC device after format: %s", esp_err_to_name(err));
            cdc_tx(handle, "Failed to mount MSC device after format\n");
            esp_err_t close_err = msc_host_uninstall_device(s_msc[i].handle.msc);
            if (close_err != ESP_OK) {
                ESP_LOGW(TAG, "Failed to close MSC device after format: %s",
                         esp_err_to_name(close_err));
            }
            s_msc[i].in_use = false;
            s_msc[i].handle.msc = NULL;
            continue;
        }
        s_msc_vfs[i] = vfs_handle;
        ESP_LOGI(TAG, "Formatted %s", mount_path);
        snprintf(row, sizeof(row), "Formatted %s\n", mount_path);
        cdc_tx(handle, row);
    }
    /*
    * Say so when no drive is mounted.
    */
    terminal_no_drive(handle, any);
}

static struct {
    struct arg_end *end;
} s_no_args;

static struct {
    struct arg_str *name;
    struct arg_end *end;
} s_file_args;

static struct {
    struct arg_str *command;
    struct arg_end *end;
} s_help_args;

typedef enum {
    CDC_ARG_NONE = 0,
    CDC_ARG_FILE,
    CDC_ARG_HELP,
} cdc_arg_t;

static int cmd_status(int argc, char **argv);
static int cmd_ls(int argc, char **argv);
static int cmd_create(int argc, char **argv);
static int cmd_read(int argc, char **argv);
static int cmd_delete(int argc, char **argv);
static int cmd_format(int argc, char **argv);
static int cmd_help(int argc, char **argv);

static const struct {
    const char *name;
    const char *help;
    const char *hint;
    esp_console_cmd_func_t func;
    cdc_arg_t arg;
} s_cdc_commands[] = {
    {"status", "drive capacity, sector size, PID, VID, strings", NULL, cmd_status, CDC_ARG_NONE},
    {"ls", "names in /usb0, or /usb0/ when empty", NULL, cmd_ls, CDC_ARG_NONE},
    {"create", "empty /usb0 file. keyboard.txt if omitted", "[file]", cmd_create, CDC_ARG_FILE},
    {"read", "first line of the file. keyboard.txt if omitted", "[file]", cmd_read, CDC_ARG_FILE},
    {"delete", "remove the file. keyboard.txt if omitted", "[file]", cmd_delete, CDC_ARG_FILE},
    {"format", "one FAT volume on the whole drive", NULL, cmd_format, CDC_ARG_NONE},
    {"help", "this list, or one command", "[command]", cmd_help, CDC_ARG_HELP},
};

/**
 * @brief Send argtable's parse errors on the CDC terminal
 */
static void cdc_tx_parse_errors(const char *progname, struct arg_end *end)
{
    arg_dstr_t errors = arg_dstr_create();
    if (errors == NULL) {
        cdc_tx(s_cdc_cmd, "Invalid command arguments\n");
        return;
    }
    arg_print_errors_ds(errors, end, progname);
    cdc_tx(s_cdc_cmd, arg_dstr_cstr(errors));
    arg_dstr_destroy(errors);
}

/**
 * @brief Reject extra words, then run one command
 */
static int cmd_no_arg(int argc, char **argv, void (*command)(cdc_acm_dev_hdl_t))
{
    int nerrors = arg_parse(argc, argv, (void **)&s_no_args);
    if (nerrors != 0) {
        cdc_tx_parse_errors(argv[0], s_no_args.end);
        return 1;
    }
    command(s_cdc_cmd);
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    return cmd_no_arg(argc, argv, terminal_status);
}

static int cmd_ls(int argc, char **argv)
{
    return cmd_no_arg(argc, argv, terminal_ls);
}

/**
 * @brief True when name is one file name, not a path
 */
static bool cdc_file_name_ok(const char *name)
{
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL) {
        return false;
    }
    return true;
}

/**
 * @brief Parse an optional file name and run one file command
 *
 * No name selects keyboard.txt.
 */
static int cmd_file(int argc, char **argv, void (*command)(cdc_acm_dev_hdl_t, const char *))
{
    const char *name = "keyboard.txt";
    int nerrors = arg_parse(argc, argv, (void **)&s_file_args);
    if (nerrors != 0) {
        cdc_tx_parse_errors(argv[0], s_file_args.end);
        return 1;
    }
    if (s_file_args.name->count > 0) {
        char file_path[32];
        name = s_file_args.name->sval[0];
        if (!cdc_file_name_ok(name)) {
            cdc_tx(s_cdc_cmd, "File name must be one name, without a slash\n");
            return 1;
        }
        if (!msc_file_path(file_path, sizeof(file_path), 0, name)) {
            cdc_tx(s_cdc_cmd, "File name is too long\n");
            return 1;
        }
    }
    command(s_cdc_cmd, name);
    return 0;
}

static int cmd_create(int argc, char **argv)
{
    return cmd_file(argc, argv, terminal_create);
}

static int cmd_read(int argc, char **argv)
{
    return cmd_file(argc, argv, terminal_read);
}

static int cmd_delete(int argc, char **argv)
{
    return cmd_file(argc, argv, terminal_delete);
}

static int cmd_format(int argc, char **argv)
{
    return cmd_no_arg(argc, argv, terminal_format);
}

/**
 * @brief List the terminal commands, or describe one command
 *
 * The text goes out through cdc_tx(). The console help command
 * prints on stdout, so this example registers its own.
 */
static int cmd_help(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&s_help_args);
    if (nerrors != 0) {
        cdc_tx_parse_errors(argv[0], s_help_args.end);
        return 1;
    }

    const char *name = NULL;
    if (s_help_args.command->count > 0) {
        name = s_help_args.command->sval[0];
    }
    bool found = false;
    for (size_t i = 0; i < sizeof(s_cdc_commands) / sizeof(s_cdc_commands[0]); i++) {
        char row[96];
        if (name != NULL && strcmp(name, s_cdc_commands[i].name) != 0) {
            continue;
        }
        if (s_cdc_commands[i].hint != NULL) {
            snprintf(row, sizeof(row), "%s %s  %s\n",
                     s_cdc_commands[i].name, s_cdc_commands[i].hint, s_cdc_commands[i].help);
        } else {
            snprintf(row, sizeof(row), "%s  %s\n",
                     s_cdc_commands[i].name, s_cdc_commands[i].help);
        }
        cdc_tx(s_cdc_cmd, row);
        found = true;
    }
    if (name != NULL && !found) {
        ESP_LOGI(TAG, "No command for this line");
        cdc_tx(s_cdc_cmd, "No command for this line\n");
        return 1;
    }
    return 0;
}

/**
 * @brief Register the CDC terminal commands with esp_console
 *
 * Lines are parsed with esp_console_run(). Replies stay on the CDC
 * terminal, so the stock help command and the system commands are
 * left unregistered.
 */
void register_cdc_commands(void)
{
    void *argtable = &s_no_args;
    s_no_args.end = arg_end(2);
    s_file_args.name = arg_str0(NULL, NULL, "<file>", "file name on /usb0");
    s_file_args.end = arg_end(2);
    s_help_args.command = arg_str0(NULL, NULL, "<command>", "command name");
    s_help_args.end = arg_end(2);
    assert(s_no_args.end);
    assert(s_file_args.name);
    assert(s_file_args.end);
    assert(s_help_args.command);
    assert(s_help_args.end);

    for (size_t i = 0; i < sizeof(s_cdc_commands) / sizeof(s_cdc_commands[0]); i++) {
        if (s_cdc_commands[i].arg == CDC_ARG_FILE) {
            argtable = &s_file_args;
        } else if (s_cdc_commands[i].arg == CDC_ARG_HELP) {
            argtable = &s_help_args;
        } else {
            argtable = &s_no_args;
        }
        const esp_console_cmd_t cmd = {
            .command = s_cdc_commands[i].name,
            .help = s_cdc_commands[i].help,
            .hint = s_cdc_commands[i].hint,
            .func = s_cdc_commands[i].func,
            .argtable = argtable,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
    }
}

/**
 * @brief Free the argument tables shared by the CDC commands after console deinit
 */
void free_cdc_command_args(void)
{
    arg_freetable((void **)&s_no_args, sizeof(s_no_args) / sizeof(void *));
    arg_freetable((void **)&s_file_args, sizeof(s_file_args) / sizeof(void *));
    arg_freetable((void **)&s_help_args, sizeof(s_help_args) / sizeof(void *));
}

/**
 * @brief Run one queued terminal line
 *
 * The reply goes out through cdc_acm_host_data_tx_blocking().
 */
void run_cdc_line(const app_message_t *msg)
{
    /*
    * Drop the line when that CDC slot is no longer open.
    */
    int slot = msg->data.line.slot;
    const char *line = msg->data.line.text;
    if (slot < 0 || slot >= APP_MAX_DEVICES || !s_cdc[slot].in_use) {
        return;
    }

    /*
    * esp_console_run() splits the line and calls the registered
    * command. s_cdc_cmd is the terminal that command answers on.
    */
    s_cdc_cmd = s_cdc[slot].handle.cdc;
    int cmd_ret = 0;
    esp_err_t err = esp_console_run(line, &cmd_ret);
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGI(TAG, "No command for this line");
        cdc_tx(s_cdc_cmd, "No command for this line\n");
    } else if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to run CDC line: %s", esp_err_to_name(err));
    }
}
