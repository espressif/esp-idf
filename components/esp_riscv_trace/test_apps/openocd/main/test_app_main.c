/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_bit_defs.h"
#include "esp_err.h"
#include "esp_ipc_isr.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "esp_riscv_trace.h"
#include "esp_riscv_trace_ocd.h"

#define WORKLOAD_STACK_SIZE 2048
#define WORKLOAD_PRIORITY   1
#define WORKLOAD_ITERATIONS 1000
#define CMD_MAX_LEN         32
/* The console task is traced too, so it checks for input only once a second.
 * A command then waits at most 1 s, well within the 10 s host test timeout. */
#define CMD_POLL_MS         1000
/* Any nonzero tag, since 0 ends a stream. */
#define TEST_STREAM_TAG     0x5354
#define STREAM_START_CMD    "stream_start"

typedef enum {
    WORKLOAD_BRANCHY,   /* Trace far above the host read rate */
    WORKLOAD_IDLE,      /* Trace below the host read rate */
} workload_t;

static volatile uint32_t s_sink;
static volatile workload_t s_workload = WORKLOAD_BRANCHY;
static TaskHandle_t s_workload_tasks[SOC_CPU_CORES_NUM];

/* Branchy loop that fills and wraps the trace buffer within milliseconds. */
static void IRAM_ATTR branchy_work(void)
{
    uint32_t acc = s_sink;
    for (volatile int i = 0; i < WORKLOAD_ITERATIONS; i++) {
        if ((i & 3) == 0) {
            acc += (uint32_t)i;
        } else {
            acc ^= ((uint32_t)i << 1);
        }
    }
    s_sink = acc;
}

static void workload_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (s_workload == WORKLOAD_IDLE) {
            /* The branchy command wakes the task, so an idle core only traces the tick. */
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        } else {
            branchy_work();
        }
    }
}

static bool core_is_traced(int core)
{
    return (CONFIG_ESP_RISCV_TRACE_CORE_MASK & BIT(core)) != 0;
}

/* Reads one command line from the console. Polls, so no UART driver is needed. */
static void read_command(char *buf, size_t size)
{
    size_t len = 0;
    for (;;) {
        int c = getchar();
        if (c == EOF) {
            /* The end-of-file flag is sticky, so later reads would not poll the console */
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(CMD_POLL_MS));
        } else if (c == '\r' || c == '\n') {
            if (len > 0) {
                buf[len] = '\0';
                return;
            }
        } else if (len < size - 1) {
            buf[len++] = (char)c;
        }
    }
}

static void print_status(void)
{
    for (int core = 0; core < SOC_CPU_CORES_NUM; core++) {
        if (!core_is_traced(core)) {
            continue;
        }
        esp_riscv_trace_status_t status = {0};
        esp_err_t err = esp_riscv_trace_get_status((esp_riscv_trace_core_t)core, &status);
        printf("status: core %d err %s work %d overflowed %d\n", core, esp_err_to_name(err),
               (int)status.work_status, (int)status.fifo_overflowed);
    }
}

#if CONFIG_ESP_RISCV_TRACE_OPENOCD_CONTROL
/* Starts a stream without an OpenOCD session, so the host test does the handshake itself. */
static esp_err_t start_test_stream(uint32_t core_mask)
{
    /* No other code runs on any core during start, as when OpenOCD calls it with every core halted. */
#if CONFIG_ESP_IPC_ISR_ENABLE
    /* The stall masks interrupts on this core and fails while the other core is in a critical section
     * or an interrupt. */
    while (esp_ipc_isr_stall_other_cpu_safe() != ESP_OK) {
    }
#else
    static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
    portENTER_CRITICAL(&lock);
#endif
    esp_err_t err = g_esp_riscv_trace_ocd.hdr.start(core_mask, ESP_RISCV_TRACE_OCD_MODE_STREAM, TEST_STREAM_TAG);
#if CONFIG_ESP_IPC_ISR_ENABLE
    esp_ipc_isr_release_other_cpu();
#else
    portEXIT_CRITICAL(&lock);
#endif
    return err;
}
#endif

void app_main(void)
{
    for (int core = 0; core < SOC_CPU_CORES_NUM && core < portNUM_PROCESSORS; core++) {
        if (core_is_traced(core)) {
            xTaskCreatePinnedToCore(workload_task, "workload", WORKLOAD_STACK_SIZE, NULL, WORKLOAD_PRIORITY,
                                    &s_workload_tasks[core], core);
        }
    }
    printf("riscv_trace_ocd: ready\n");

    char cmd[CMD_MAX_LEN];
    for (;;) {
        read_command(cmd, sizeof(cmd));
        if (strcmp(cmd, "panic") == 0) {
            abort();
        } else if (strcmp(cmd, "api_start") == 0) {
            esp_err_t err = esp_riscv_trace_start(ESP_RISCV_TRACE_CORE_0);
            printf("api_start: %s\n", esp_err_to_name(err));
        } else if (strcmp(cmd, "status") == 0) {
            print_status();
        } else if (strcmp(cmd, "idle") == 0) {
            s_workload = WORKLOAD_IDLE;
            printf("workload: idle\n");
        } else if (strcmp(cmd, "branchy") == 0) {
            s_workload = WORKLOAD_BRANCHY;
            for (int core = 0; core < SOC_CPU_CORES_NUM; core++) {
                if (s_workload_tasks[core] != NULL) {
                    xTaskNotifyGive(s_workload_tasks[core]);
                }
            }
            printf("workload: branchy\n");
#if CONFIG_ESP_RISCV_TRACE_OPENOCD_CONTROL
        } else if (strncmp(cmd, STREAM_START_CMD, strlen(STREAM_START_CMD)) == 0) {
            /* An optional core mask follows. Without one every traced core streams. */
            uint32_t core_mask = strtoul(cmd + strlen(STREAM_START_CMD), NULL, 0);
            if (core_mask == 0) {
                core_mask = CONFIG_ESP_RISCV_TRACE_CORE_MASK;
            }
            printf("stream_start: %s\n", esp_err_to_name(start_test_stream(core_mask)));
#endif
        } else {
            printf("unknown command: %s\n", cmd);
        }
    }
}
