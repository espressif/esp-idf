/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include "esp_attr.h"
#include "soc/soc_caps.h"
#include "esp_err.h"
#include "esp_riscv_trace_snapshot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Magic "RVOC" (RISC-V trace OpenOCD control) and ABI version. */
#define ESP_RISCV_TRACE_OCD_MAGIC           (0x434F5652)
#define ESP_RISCV_TRACE_OCD_ABI_VERSION     2

/* ABI v2 structure sizes. */
#define ESP_RISCV_TRACE_OCD_HDR_SIZE        20
#define ESP_RISCV_TRACE_OCD_CORE_SIZE       40

/* Ping-pong banks per core in stream mode. */
#define ESP_RISCV_TRACE_OCD_BANK_COUNT      2

/* Capture mode requested by OpenOCD. */
typedef enum {
    ESP_RISCV_TRACE_OCD_MODE_NONE   = 0,
    ESP_RISCV_TRACE_OCD_MODE_STREAM = 1,
    ESP_RISCV_TRACE_OCD_MODE_LOOP   = 2,
} esp_riscv_trace_ocd_mode_t;

/* Per-core capture state. */
typedef enum {
    ESP_RISCV_TRACE_OCD_STATE_IDLE      = 0,
    ESP_RISCV_TRACE_OCD_STATE_STREAMING = 1,
    ESP_RISCV_TRACE_OCD_STATE_LOOPING   = 2,
    ESP_RISCV_TRACE_OCD_STATE_STOPPED   = 3,
    ESP_RISCV_TRACE_OCD_STATE_ERROR     = 4,
} esp_riscv_trace_ocd_state_t;

/* Per-core error code. */
typedef enum {
    ESP_RISCV_TRACE_OCD_ERR_NONE         = 0,
    ESP_RISCV_TRACE_OCD_ERR_FIFO_OVF     = 1,
    ESP_RISCV_TRACE_OCD_ERR_HEAD_INVALID = 2,
    ESP_RISCV_TRACE_OCD_ERR_FIFO_TIMEOUT = 3,
    ESP_RISCV_TRACE_OCD_ERR_BANK_LOST    = 4,
} esp_riscv_trace_ocd_error_t;

/*
 * Object graph in target memory.
 *
 * debug stubs table[ESP_DBG_STUB_ENTRY_RISCV_TRACE]
 *   `-- g_esp_riscv_trace_ocd (esp_riscv_trace_ocd_t)
 *         |-- snapshot --> g_esp_riscv_trace_snapshot (esp_riscv_trace_snapshot_desc_t)
 *         |                  `-- cores_addr --> esp_riscv_trace_snapshot_core_desc_t[core_count]
 *         |                        `-- buffer_addr --> trace buffer
 *         |-- start, stop --> functions OpenOCD runs on a halted core
 *         `-- cores[core_id] (esp_riscv_trace_ocd_core_t)
 *               `-- bank_addr[0], bank_addr[1] --> two halves of the same trace buffer
 *
 * Streaming handshake for one core.
 *
 * Firmware fills bank 0 and bank 1 in turn. It must not overwrite a bank that OpenOCD has
 * not copied yet. After OpenOCD copies a bank, it writes the bank's number to ack_seq.
 *
 * When bank 0 is done, firmware writes bank_len[0], then the bank's number to bank_seq[0],
 * then the same number to seq. Bank 1 uses bank_len[1] and bank_seq[1]. OpenOCD reads seq
 * first, then reads the bank fields in a separate read.
 *
 * For example, bank 0 fills and gets number 1, and firmware starts filling bank 1. Bank 1
 * fills and gets number 2. Firmware can fill bank 0 again once ack_seq is 1 or more. Until
 * then the core waits in the memory-full interrupt with interrupts masked. If OpenOCD ends
 * the stream by writing 0 to session_tag during the wait, the core stops tracing and
 * leaves bank 0 as it is.
 *
 * Numbers wrap from UINT32_MAX to 0, so a bank_seq of 0 does not mean the bank is unused.
 * Compare numbers with esp_riscv_trace_ocd_seq_after().
 */

/* Per-core state. OpenOCD writes ack_seq. Firmware writes the other fields, and zeroes ack_seq at stream start. */
typedef struct {
    uint32_t bank_addr[ESP_RISCV_TRACE_OCD_BANK_COUNT];  /*!< Target address of each ping-pong bank */
    uint32_t bank_size;                                  /*!< Bytes per bank. A full bank has 4 bytes less data */
    uint32_t bank_len[ESP_RISCV_TRACE_OCD_BANK_COUNT];   /*!< Valid bytes of each bank's last completion */
    uint32_t bank_seq[ESP_RISCV_TRACE_OCD_BANK_COUNT];   /*!< seq of each bank's last completion, 0 at start */
    uint32_t seq;                                        /*!< Last completed seq */
    uint32_t ack_seq;                                    /*!< Last seq read by OpenOCD */
    uint8_t  mode;                                       /*!< esp_riscv_trace_ocd_mode_t */
    uint8_t  state;                                      /*!< esp_riscv_trace_ocd_state_t */
    uint8_t  error;                                      /*!< esp_riscv_trace_ocd_error_t */
    uint8_t  active_bank;                                /*!< Bank the encoder writes now */
} esp_riscv_trace_ocd_core_t;

static_assert(sizeof(esp_riscv_trace_ocd_core_t) == ESP_RISCV_TRACE_OCD_CORE_SIZE,
              "OpenOCD core entry must be 40 bytes");

/* OpenOCD uses fixed offsets. Change abi_version if the header or core entry layout changes. */
typedef struct {
    uint32_t magic;                                   /*!< ESP_RISCV_TRACE_OCD_MAGIC */
    uint8_t  abi_version;                             /*!< ESP_RISCV_TRACE_OCD_ABI_VERSION */
    uint8_t  core_count;                              /*!< Number of entries in cores[] */
    uint16_t session_tag;                             /*!< OpenOCD capture tag. OpenOCD writes 0 to end a stream */
    esp_riscv_trace_snapshot_desc_t *snapshot;        /*!< Snapshot root */
    esp_err_t (*start)(uint32_t core_mask, int mode, uint32_t session_tag); /*!< Starts all core_mask cores or none */
    esp_err_t (*stop)(uint32_t core_mask);            /*!< Stops the OpenOCD captures in core_mask */
} esp_riscv_trace_ocd_hdr_t;

static_assert(sizeof(esp_riscv_trace_ocd_hdr_t) == ESP_RISCV_TRACE_OCD_HDR_SIZE,
              "OpenOCD descriptor header must be 20 bytes");

/* Root descriptor. Registered at ESP_DBG_STUB_ENTRY_RISCV_TRACE. */
typedef struct {
    esp_riscv_trace_ocd_hdr_t hdr;
    esp_riscv_trace_ocd_core_t cores[SOC_CPU_CORES_NUM];
} esp_riscv_trace_ocd_t;

extern esp_riscv_trace_ocd_t g_esp_riscv_trace_ocd;

/** @brief True when sequence number a comes after b modulo 2^32. */
FORCE_INLINE_ATTR bool esp_riscv_trace_ocd_seq_after(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

/** @brief Publishes len bytes of bank under the next sequence number. */
FORCE_INLINE_ATTR void esp_riscv_trace_ocd_publish(esp_riscv_trace_ocd_core_t *ocd, uint8_t bank, uint32_t len)
{
    uint32_t seq = ocd->seq + 1;
    ocd->bank_len[bank] = len;
    /* OpenOCD trusts bank_len once it sees bank_seq, and both once it sees seq. */
    __atomic_store_n(&ocd->bank_seq[bank], seq, __ATOMIC_RELEASE);
    __atomic_store_n(&ocd->seq, seq, __ATOMIC_RELEASE);
}

/** @brief True when OpenOCD has acknowledged the last number published in bank. */
FORCE_INLINE_ATTR bool esp_riscv_trace_ocd_bank_acked(esp_riscv_trace_ocd_core_t *ocd, uint8_t bank)
{
    return !esp_riscv_trace_ocd_seq_after(ocd->bank_seq[bank], __atomic_load_n(&ocd->ack_seq, __ATOMIC_ACQUIRE));
}

#ifdef __cplusplus
}
#endif
