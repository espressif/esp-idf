/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef __ESP_BLUFI_H__
#define __ESP_BLUFI_H__

#include <stdbool.h>

#include "esp_blufi_api.h"
#include "esp_err.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#ifdef CONFIG_BT_NIMBLE_ENABLED
#include "nimble/ble.h"
#include "host/ble_gap.h"
#include "modlog/modlog.h"
#endif

#ifdef CONFIG_BT_BLUEDROID_ENABLED
#include "esp_gap_ble_api.h"
#include "esp_gatt_defs.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define BLUFI_APP_UUID      0xFFFF
#define BLUFI_DEVICE_NAME            "BLUFI_DEVICE"

#ifdef CONFIG_BT_NIMBLE_ENABLED
struct ble_hs_cfg;
struct ble_gatt_register_ctxt;
struct gatt_value {
    struct os_mbuf *buf;
    uint16_t val_handle;
    uint8_t type;
    void *ptr;
};
#define SERVER_MAX_VALUES       3
#define MAX_VAL_SIZE            512
extern struct gatt_value gatt_values[SERVER_MAX_VALUES];
/* GATT server callback */
void esp_blufi_gatt_svr_register_cb(struct ble_gatt_register_ctxt *ctxt, void *arg);

/* Initialise gatt server */
int esp_blufi_gatt_svr_init(void);
int esp_blufi_gatt_svr_deinit(void);

#if !SOC_MPI_SUPPORTED
/**
 * @brief Drop the DH receive worker after the session key exists.
 *
 * Call this from the negotiate handler once the AES key is installed, and
 * only for NimBLE on targets without an MPI accelerator. When the caller is
 * the worker, that task finishes the current frame and exits, freeing its
 * stack. Later writes then run on the NimBLE host callback. A new connection
 * arms the worker again. A release from a link that has already been replaced
 * does nothing.
 */
void esp_blufi_rx_worker_release(void);
#endif

/**
 * @brief Initialize the BTC task used by NimBLE BluFi.
 *
 * On failure the BTC task is not left running. The caller can retry or
 * report the error.
 *
 * @return
 *     - ESP_OK on success
 *     - ESP_ERR_NO_MEM if BTC could not allocate its task or memory
 *     - ESP_FAIL if btc_init() returns a future status other than
 *       BT_STATUS_NOMEM. btc_init() has no such status today.
 */
esp_err_t esp_blufi_btc_init(void);
void esp_blufi_btc_deinit(void);
#endif

#ifdef CONFIG_BT_BLUEDROID_ENABLED
/**
 * @brief           Close a connection  a remote device.
 *
 * @param[in]       gatts_if: GATT server access interface
 * @param[in]       conn_id: connection ID to be closed.
 *
 * @return
 *                  - ESP_OK : success
 *                  - other  : failed
 *
 */
esp_err_t esp_blufi_close(esp_gatt_if_t gatts_if, uint16_t conn_id);
void esp_blufi_gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);
#endif

/* Initialise blufi profile */
uint8_t esp_blufi_init(void);

/* start advertising */
void bleprph_advertise(void);

/* send notifications */
void esp_blufi_send_notify(void *arg);

/* Deinitialise blufi.
 * Caller must ensure BLE events have already stopped, for example advertising
 * is stopped and the connection is disconnected. */
void esp_blufi_deinit(void);
/* disconnect */
void esp_blufi_disconnect(void);

/* Stop advertisement */
void esp_blufi_adv_stop(void);

/* Start advertisement */
void esp_blufi_adv_start(void);

/* Start advertisement with specified name. if the name is NULL just start advertisement */
void esp_blufi_adv_start_with_name(const char *name);

bool esp_blufi_can_send(void);
bool esp_blufi_send_encap(void *arg);

/*
 * @brief Initiate BLE security request with the connected peer device.
 *
 * This function triggers the BLE Security Manager Protocol (SMP) procedure
 * to establish a secure, encrypted connection with the specified remote device.
 * It should be called after a BLE connection is established.
 *
 * @param[in] remote_bda  Bluetooth device address of the connected peer.
 *
 * @return
 *     - ESP_OK: Security request initiated successfully
 *     - ESP_FAIL: Security request failed
 *     - ESP_ERR_INVALID_STATE: BluFi BLE SMP is not enabled
 */
esp_err_t esp_blufi_start_security_request(esp_blufi_bd_addr_t remote_bda);

#ifdef CONFIG_BT_NIMBLE_ENABLED
/**
 * @brief Handle gap event for BluFi.
 *        This function can be called inside custom use gap event handler.
 *        It provide minimal event management for BluFi purpose.
 *
 * @param[in] event The type of event being signalled.
 * @param[in] arg Application-specified argument. Currently unused
 * @return int 0 in case of success.
 *             Other in case of failure.
 */
int esp_blufi_handle_gap_events(struct ble_gap_event *event, void *arg);
#endif

#ifdef __cplusplus
}
#endif
#endif/* _ESP_BLUFI_ */
