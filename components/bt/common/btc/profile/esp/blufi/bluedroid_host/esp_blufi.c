/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "osi/allocator.h"
#include "btc/btc_task.h"
#include "btc/btc_manage.h"
#include "blufi_int.h"
#include "btc_blufi_prf.h"
#include "esp_log.h"
#include "esp_blufi_api.h"

#include "common/bt_target.h"
#include "common/bt_trace.h"
#include "stack/bt_types.h"
#include "stack/gatt_api.h"
#include "bta/bta_api.h"
#include "bta/bta_gatt_api.h"
#include "bta_gatts_int.h"
#include "btc_gatt_util.h"
#include "btc_gatts.h"

#include "esp_bt_defs.h"
#include "esp_gap_ble_api.h"
#include "esp_gatt_common_api.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_err.h"
#include "esp_blufi.h"
#include <esp_gap_ble_api.h>

#if (BLUFI_INCLUDED == TRUE)

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "soc/soc_caps.h"

#if !SOC_MPI_SUPPORTED
#define BLUFI_RX_QUEUE_LEN       8
#define BLUFI_RX_TASK_STACK_SIZE 4096
#define BLUFI_RX_TASK_PRIO       (tskIDLE_PRIORITY + 1)

typedef struct {
    uint8_t *data;
    uint16_t len;
    uint32_t session_id;
} blufi_rx_item_t;

static QueueHandle_t s_blufi_rx_queue;
static TaskHandle_t s_blufi_rx_task_hdl;
static StaticSemaphore_t s_blufi_rx_gate_storage;
static SemaphoreHandle_t s_blufi_rx_gate;
static portMUX_TYPE s_blufi_rx_gate_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_blufi_rx_stopping;

static void blufi_rx_gate_lock(void)
{
    portENTER_CRITICAL(&s_blufi_rx_gate_mux);
    if (s_blufi_rx_gate == NULL) {
        s_blufi_rx_gate = xSemaphoreCreateMutexStatic(&s_blufi_rx_gate_storage);
    }
    portEXIT_CRITICAL(&s_blufi_rx_gate_mux);
    xSemaphoreTake(s_blufi_rx_gate, portMAX_DELAY);
}

static void blufi_rx_gate_unlock(void)
{
    xSemaphoreGive(s_blufi_rx_gate);
}

static void blufi_rx_task(void *arg)
{
    blufi_rx_item_t item;

    while (xQueueReceive(s_blufi_rx_queue, &item, portMAX_DELAY) == pdTRUE) {
        if (item.data == NULL) {
            break;
        }

        btc_blufi_recv_handler_with_session(item.data, item.len, item.session_id);
        free(item.data);
    }

    blufi_rx_gate_lock();
    s_blufi_rx_task_hdl = NULL;
    if (s_blufi_rx_stopping && s_blufi_rx_queue != NULL) {
        blufi_rx_item_t leftover;
        while (xQueueReceive(s_blufi_rx_queue, &leftover, 0) == pdTRUE) {
            free(leftover.data);
        }
        vQueueDelete(s_blufi_rx_queue);
        s_blufi_rx_queue = NULL;
        s_blufi_rx_stopping = false;
    }
    blufi_rx_gate_unlock();
    vTaskDelete(NULL);
}

static int blufi_rx_worker_start(void)
{
    if (s_blufi_rx_queue != NULL && s_blufi_rx_task_hdl != NULL) {
        return 0;
    }

    if (s_blufi_rx_queue != NULL && s_blufi_rx_task_hdl == NULL) {
        blufi_rx_item_t item;
        while (xQueueReceive(s_blufi_rx_queue, &item, 0) == pdTRUE) {
            free(item.data);
        }
        vQueueDelete(s_blufi_rx_queue);
        s_blufi_rx_queue = NULL;
    }

    s_blufi_rx_queue = xQueueCreate(BLUFI_RX_QUEUE_LEN, sizeof(blufi_rx_item_t));
    if (s_blufi_rx_queue == NULL) {
        BTC_TRACE_ERROR("failed to create BLUFI RX queue");
        return -1;
    }

    BaseType_t ret = xTaskCreate(blufi_rx_task, "blufi_rx", BLUFI_RX_TASK_STACK_SIZE,
                                 NULL, BLUFI_RX_TASK_PRIO, &s_blufi_rx_task_hdl);
    if (ret != pdPASS) {
        BTC_TRACE_ERROR("failed to create BLUFI RX task");
        vQueueDelete(s_blufi_rx_queue);
        s_blufi_rx_queue = NULL;
        return -1;
    }

    return 0;
}

static void blufi_rx_worker_stop(void)
{
    blufi_rx_gate_lock();
    s_blufi_rx_stopping = true;
    QueueHandle_t queue = s_blufi_rx_queue;
    bool self = s_blufi_rx_task_hdl == xTaskGetCurrentTaskHandle();
    blufi_rx_gate_unlock();

    if (queue == NULL) {
        blufi_rx_gate_lock();
        s_blufi_rx_stopping = false;
        blufi_rx_gate_unlock();
        return;
    }

    blufi_rx_item_t stop = { .data = NULL, .len = 0 };
    if (xQueueSend(queue, &stop, 0) != pdTRUE) {
        blufi_rx_item_t item;
        while (xQueueReceive(queue, &item, 0) == pdTRUE) {
            free(item.data);
        }
        (void)xQueueSend(queue, &stop, 0);
    }

    /* esp_blufi_deinit runs on the BTC task for the public API. A protocol
     * callback dispatched on blufi_rx can call esp_blufi_deinit directly.
     * Waiting here would wait for this task. The task deletes the queue on exit. */
    if (self) {
        return;
    }

    while (true) {
        blufi_rx_gate_lock();
        bool running = s_blufi_rx_task_hdl != NULL;
        blufi_rx_gate_unlock();
        if (!running) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    blufi_rx_gate_lock();
    if (s_blufi_rx_queue != NULL) {
        blufi_rx_item_t item;
        while (xQueueReceive(s_blufi_rx_queue, &item, 0) == pdTRUE) {
            free(item.data);
        }
        vQueueDelete(s_blufi_rx_queue);
        s_blufi_rx_queue = NULL;
    }
    s_blufi_rx_stopping = false;
    blufi_rx_gate_unlock();
}

static bool blufi_rx_enqueue(const uint8_t *data, uint16_t len, uint32_t session_id)
{
    if (len == 0) {
        return false;
    }

    uint8_t *copy = malloc(len);
    if (copy == NULL) {
        return false;
    }
    memcpy(copy, data, len);

    blufi_rx_gate_lock();
    if (s_blufi_rx_stopping) {
        blufi_rx_gate_unlock();
        free(copy);
        return false;
    }
    if (s_blufi_rx_queue == NULL && blufi_rx_worker_start() != 0) {
        blufi_rx_gate_unlock();
        free(copy);
        return false;
    }

    blufi_rx_item_t item = { .data = copy, .len = len, .session_id = session_id };
    bool queued = xQueueSend(s_blufi_rx_queue, &item, 0) == pdTRUE;
    blufi_rx_gate_unlock();
    if (!queued) {
        free(copy);
        return false;
    }
    return true;
}
#endif /* !SOC_MPI_SUPPORTED */

void esp_blufi_rx_worker_release(void)
{
    /* The Bluedroid worker, if any, stays until profile deinit. */
}

static uint8_t server_if;
static uint16_t conn_id;

/* Forward declaration used by the GATTS event handler. */
esp_err_t esp_blufi_close(esp_gatt_if_t gatts_if, uint16_t conn_id);
static uint8_t blufi_service_uuid128[32] = {
    /* LSB <--------------------------------------------------------------------------------> MSB */
    //first uuid, 16bit, [12],[13] is the value
    0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00,
};

static esp_ble_adv_data_t blufi_adv_data = {
    .set_scan_rsp = false,
    .include_name = true,
    .include_txpower = true,
    .min_interval = 0x0006, //slave connection min interval, Time = min_interval * 1.25 msec
    .max_interval = 0x0010, //slave connection max interval, Time = max_interval * 1.25 msec
    .appearance = 0x00,
    .manufacturer_len = 0,
    .p_manufacturer_data =  NULL,
    .service_data_len = 0,
    .p_service_data = NULL,
    .service_uuid_len = 16,
    .p_service_uuid = blufi_service_uuid128,
    .flag = 0x6,
};

static esp_ble_adv_params_t blufi_adv_params = {
    .adv_int_min        = 0x100,
    .adv_int_max        = 0x100,
    .adv_type           = ADV_TYPE_IND,
    .own_addr_type      = BLE_ADDR_TYPE_PUBLIC,
    //.peer_addr            =
    //.peer_addr_type       =
    .channel_map        = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

#ifdef CONFIG_BT_BLUFI_BLE_SMP_ENABLE
static char *esp_auth_req_to_str(esp_ble_auth_req_t auth_req)
{
   char *auth_str = NULL;
   switch(auth_req) {
    case ESP_LE_AUTH_NO_BOND:
        auth_str = "ESP_LE_AUTH_NO_BOND";
        break;
    case ESP_LE_AUTH_BOND:
        auth_str = "ESP_LE_AUTH_BOND";
        break;
    case ESP_LE_AUTH_REQ_MITM:
        auth_str = "ESP_LE_AUTH_REQ_MITM";
        break;
    case ESP_LE_AUTH_REQ_BOND_MITM:
        auth_str = "ESP_LE_AUTH_REQ_BOND_MITM";
        break;
    case ESP_LE_AUTH_REQ_SC_ONLY:
        auth_str = "ESP_LE_AUTH_REQ_SC_ONLY";
        break;
    case ESP_LE_AUTH_REQ_SC_BOND:
        auth_str = "ESP_LE_AUTH_REQ_SC_BOND";
        break;
    case ESP_LE_AUTH_REQ_SC_MITM:
        auth_str = "ESP_LE_AUTH_REQ_SC_MITM";
        break;
    case ESP_LE_AUTH_REQ_SC_MITM_BOND:
        auth_str = "ESP_LE_AUTH_REQ_SC_MITM_BOND";
        break;
    default:
        auth_str = "INVALID BLE AUTH REQ";
        break;
   }

   return auth_str;
}

static char *esp_key_type_to_str(esp_ble_key_type_t key_type)
{
   char *key_str = NULL;
   switch(key_type) {
    case ESP_LE_KEY_NONE:
        key_str = "ESP_LE_KEY_NONE";
        break;
    case ESP_LE_KEY_PENC:
        key_str = "ESP_LE_KEY_PENC";
        break;
    case ESP_LE_KEY_PID:
        key_str = "ESP_LE_KEY_PID";
        break;
    case ESP_LE_KEY_PCSRK:
        key_str = "ESP_LE_KEY_PCSRK";
        break;
    case ESP_LE_KEY_PLK:
        key_str = "ESP_LE_KEY_PLK";
        break;
    case ESP_LE_KEY_LLK:
        key_str = "ESP_LE_KEY_LLK";
        break;
    case ESP_LE_KEY_LENC:
        key_str = "ESP_LE_KEY_LENC";
        break;
    case ESP_LE_KEY_LID:
        key_str = "ESP_LE_KEY_LID";
        break;
    case ESP_LE_KEY_LCSRK:
        key_str = "ESP_LE_KEY_LCSRK";
        break;
    default:
        key_str = "INVALID BLE KEY TYPE";
        break;
   }
   return key_str;
}
#endif

void esp_blufi_gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    BLUFI_TRACE_DEBUG("GAP_EVT, event %d", event);
    switch (event) {
    case ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT:
        if (param->adv_data_cmpl.status != ESP_BT_STATUS_SUCCESS) {
            BTC_TRACE_ERROR("Advertising data set failed, status %x", param->adv_data_cmpl.status);
            break;
        }
        esp_ble_gap_start_advertising(&blufi_adv_params);
        break;
    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
        //advertising start complete event to indicate advertising start successfully or failed
        if (param->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
            BTC_TRACE_ERROR("Advertising start failed, status %x", param->adv_start_cmpl.status);
            break;
        }
        BLUFI_TRACE_API("Advertising start successfully");
        break;
#ifdef CONFIG_BT_BLUFI_BLE_SMP_ENABLE
    case ESP_GAP_BLE_PASSKEY_REQ_EVT:                           /* passkey request event */
        BLUFI_TRACE_API("Passkey request");
        break;
    case ESP_GAP_BLE_OOB_REQ_EVT: {
        BLUFI_TRACE_API("OOB request");
        uint8_t tk[16] = {1}; //If you paired with OOB, both devices need to use the same tk
        esp_ble_oob_req_reply(param->ble_security.ble_req.bd_addr, tk, sizeof(tk));
        break;
    }
    case ESP_GAP_BLE_LOCAL_IR_EVT:                               /* BLE local IR event */
        BLUFI_TRACE_API("Local identity root");
        break;
    case ESP_GAP_BLE_LOCAL_ER_EVT:                               /* BLE local ER event */
        BLUFI_TRACE_API("Local encryption root");
        break;
    case ESP_GAP_BLE_NC_REQ_EVT:
        /* The app will receive this evt when the IO has DisplayYesNO capability and the peer device IO also has DisplayYesNo capability.
        show the passkey number to the user to confirm it with the number displayed by peer device. */
        /*
         * Security note:
         * Auto-accepting Numeric Comparison would bypass the user confirmation step and
         * effectively weaken MITM protection. Reject by default; applications that want
         * MITM protection must implement explicit user confirmation logic.
         */
        esp_ble_confirm_reply(param->ble_security.ble_req.bd_addr, false);
        BLUFI_TRACE_WARNING("Numeric Comparison request rejected by default, passkey %" PRIu32,
                            param->ble_security.key_notif.passkey);
        break;
    case ESP_GAP_BLE_SEC_REQ_EVT:
        /* send the positive(true) security response to the peer device to accept the security request.
        If not accept the security request, should send the security response with negative(false) accept value*/
        esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
        break;
    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:  ///the app will receive this evt when the IO  has Output capability and the peer device IO has Input capability.
        ///show the passkey number to the user to input it in the peer device.
        BLUFI_TRACE_WARNING("Passkey notify, passkey %06" PRIu32, param->ble_security.key_notif.passkey);
        break;
    case ESP_GAP_BLE_KEY_EVT:
        //shows the ble key info share with peer device to the user.
        BLUFI_TRACE_API("Key exchanged, key_type %s", esp_key_type_to_str(param->ble_security.ble_key.key_type));
        break;
    case ESP_GAP_BLE_AUTH_CMPL_EVT: {
        esp_bd_addr_t bd_addr;
        memcpy(bd_addr, param->ble_security.auth_cmpl.bd_addr, sizeof(esp_bd_addr_t));
        BLUFI_TRACE_API("Authentication complete, addr_type %u, addr "ESP_BD_ADDR_STR"",
                 param->ble_security.auth_cmpl.addr_type, ESP_BD_ADDR_HEX(bd_addr));
        if(!param->ble_security.auth_cmpl.success) {
            BLUFI_TRACE_WARNING("Pairing failed, reason 0x%x",param->ble_security.auth_cmpl.fail_reason);
        } else {
            BLUFI_TRACE_WARNING("Pairing successfully, auth_mode %s",esp_auth_req_to_str(param->ble_security.auth_cmpl.auth_mode));
        }
        break;
    }
    case ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT: {
        BLUFI_TRACE_DEBUG("Bond device remove, status %d, device "ESP_BD_ADDR_STR"",
                 param->remove_bond_dev_cmpl.status, ESP_BD_ADDR_HEX(param->remove_bond_dev_cmpl.bd_addr));
        break;
    }
    case ESP_GAP_BLE_SET_LOCAL_PRIVACY_COMPLETE_EVT:
        if (param->local_privacy_cmpl.status != ESP_BT_STATUS_SUCCESS){
            BLUFI_TRACE_WARNING("Local privacy config failed, status %x", param->local_privacy_cmpl.status);
        }
        break;
#endif // CONFIG_BT_BLUFI_BLE_SMP_ENABLE
    default:
        break;
    }
}

// static functions declare
static void blufi_profile_cb(tBTA_GATTS_EVT event,  tBTA_GATTS *p_data);

void blufi_create_service(void)
{
    uint8_t gatt_if;

    btc_blufi_env_lock();
    bool enabled = blufi_env.enabled;
    gatt_if = blufi_env.gatt_if;
    btc_blufi_env_unlock();
    if (!enabled) {
        BTC_TRACE_ERROR("blufi service added error.");
        return;
    }

    BTA_GATTS_CreateService(gatt_if, &blufi_srvc_uuid, 0x00, BLUFI_HDL_NUM, true);
}

uint8_t esp_blufi_init(void)
{

    /* register the BLUFI profile to the BTA_GATTS module*/
    BTA_GATTS_AppRegister(&blufi_app_uuid, blufi_profile_cb);
    return GATT_SUCCESS;
}

static void blufi_profile_cb(tBTA_GATTS_EVT event, tBTA_GATTS *p_data)
{
    tBTA_GATTS_RSP rsp;
    BLUFI_TRACE_DEBUG("blufi profile cb event = %x\n", event);

    switch (event) {
    case BTA_GATTS_REG_EVT:
        BLUFI_TRACE_DEBUG("REG: status %d, app_uuid %04x, gatt_if %d\n", p_data->reg_oper.status, p_data->reg_oper.uuid.uu.uuid16, p_data->reg_oper.server_if);

        if (p_data->reg_oper.status != BTA_GATT_OK) {
            BLUFI_TRACE_ERROR("BLUFI profile register failed\n");
            return;
        }

        btc_blufi_env_lock();
        blufi_env.gatt_if = p_data->reg_oper.server_if;
        blufi_env.enabled = true;
        btc_blufi_env_unlock();

        //create the blufi service to the service data base.
        if (p_data->reg_oper.uuid.uu.uuid16 == BLUFI_APP_UUID) {
            BLUFI_TRACE_DEBUG("%s %d\n", __func__, __LINE__);
            blufi_create_service();
        }
        break;
    case BTA_GATTS_DEREG_EVT: {
        esp_blufi_cb_param_t param;
        btc_msg_t msg;

        BLUFI_TRACE_DEBUG("DEREG: status %d, gatt_if %d\n", p_data->reg_oper.status, p_data->reg_oper.server_if);

        if (p_data->reg_oper.status != BTA_GATT_OK) {
            BLUFI_TRACE_ERROR("BLUFI profile unregister failed\n");
            return;
        }

        btc_blufi_env_lock();
        blufi_env.enabled = false;
        btc_blufi_env_unlock();

        msg.sig = BTC_SIG_API_CB;
        msg.pid = BTC_PID_BLUFI;
        msg.act = ESP_BLUFI_EVENT_DEINIT_FINISH;
        param.deinit_finish.state = ESP_BLUFI_DEINIT_OK;

        btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);

        break;
    }
    case BTA_GATTS_READ_EVT:
        memset(&rsp, 0, sizeof(rsp));
        rsp.attr_value.handle = p_data->req_data.p_data->read_req.handle;
        rsp.attr_value.len = 1;
        rsp.attr_value.value[0] = 0x00;
        BTA_GATTS_SendRsp(p_data->req_data.conn_id, p_data->req_data.trans_id,
                          p_data->req_data.status, &rsp);
        break;
    case BTA_GATTS_WRITE_EVT: {
        if (p_data->req_data.p_data->write_req.is_prep) {
            tBTA_GATT_STATUS status = GATT_SUCCESS;

            btc_blufi_env_lock();
            do {
                if (!blufi_env.is_connected ||
                        p_data->req_data.conn_id != blufi_env.conn_id) {
                    status = GATT_WRITE_NOT_PERMIT;
                    break;
                }
                if (p_data->req_data.p_data->write_req.offset > BLUFI_PREPARE_BUF_MAX_SIZE) {
                   status = ESP_GATT_INVALID_OFFSET;
                   break;
                }

                if ((p_data->req_data.p_data->write_req.offset + p_data->req_data.p_data->write_req.len) > BLUFI_PREPARE_BUF_MAX_SIZE) {
                   status = ESP_GATT_INVALID_ATTR_LEN;
                   break;
                }

                if (blufi_env.prepare_buf == NULL) {
                    if (p_data->req_data.p_data->write_req.offset != 0) {
                        status = GATT_INVALID_OFFSET;
                        break;
                    }
                    /* Use calloc so any unwritten gaps are deterministic (0) if peer sends
                     * out-of-order/overlapping fragments and later executes the write. */
                    blufi_env.prepare_buf = osi_calloc(BLUFI_PREPARE_BUF_MAX_SIZE);
                    blufi_env.prepare_len = 0;
                    if (blufi_env.prepare_buf == NULL) {
                        BLUFI_TRACE_ERROR("Blufi prep no mem\n");
                        status = GATT_NO_RESOURCES;
                        break;
                    }
                }
            } while (0);

            memset(&rsp, 0, sizeof(tGATTS_RSP));
            rsp.attr_value.handle = p_data->req_data.p_data->write_req.handle;
            rsp.attr_value.len = p_data->req_data.p_data->write_req.len;
            rsp.attr_value.offset = p_data->req_data.p_data->write_req.offset;
            memcpy(rsp.attr_value.value, p_data->req_data.p_data->write_req.value, p_data->req_data.p_data->write_req.len);

            BLUFI_TRACE_DEBUG("prep write, len=%d, offset=%d\n", p_data->req_data.p_data->write_req.len, p_data->req_data.p_data->write_req.offset);

            BTA_GATTS_SendRsp(p_data->req_data.conn_id, p_data->req_data.trans_id,
                              status, &rsp);

            if (status != GATT_SUCCESS) {
                /* A second link is rejected with WRITE_NOT_PERMIT. Its error
                 * must not free the prepared-write buffer of the active session. */
                if (status != GATT_WRITE_NOT_PERMIT && blufi_env.prepare_buf) {
                    osi_free(blufi_env.prepare_buf);
                    blufi_env.prepare_buf = NULL;
                    blufi_env.prepare_len = 0;
                }
                btc_blufi_env_unlock();
                BLUFI_TRACE_ERROR("write data error , error code 0x%x\n", status);
                return;
            }
            memcpy(blufi_env.prepare_buf + p_data->req_data.p_data->write_req.offset,
                   p_data->req_data.p_data->write_req.value,
                   p_data->req_data.p_data->write_req.len);
            /* Maintain the maximum written extent rather than summing lengths.
             * Summation breaks on retransmissions/overlaps and can exceed the actual
             * written range, causing parsing of unwritten bytes. */
            const uint16_t end =
                (uint16_t)(p_data->req_data.p_data->write_req.offset + p_data->req_data.p_data->write_req.len);
            if (end > blufi_env.prepare_len) {
                blufi_env.prepare_len = end;
            }
            btc_blufi_env_unlock();

            return;
        } else {
            BLUFI_TRACE_DEBUG("norm write, len=%d, offset=%d\n", p_data->req_data.p_data->write_req.len, p_data->req_data.p_data->write_req.offset);
            BTA_GATTS_SendRsp(p_data->req_data.conn_id, p_data->req_data.trans_id,
                              p_data->req_data.status, NULL);
        }

        btc_blufi_env_lock();
        bool active_write = blufi_env.is_connected &&
                p_data->req_data.conn_id == blufi_env.conn_id;
#if !SOC_MPI_SUPPORTED
        uint32_t session_id = blufi_env.session_id;
#endif
        uint16_t p2e_handle = blufi_env.handle_char_p2e;
        btc_blufi_env_unlock();
        if (!active_write) {
            return;
        }

        if (p_data->req_data.p_data->write_req.handle == p2e_handle) {
#if !SOC_MPI_SUPPORTED
            if (!blufi_rx_enqueue(&p_data->req_data.p_data->write_req.value[0],
                                  p_data->req_data.p_data->write_req.len,
                                  session_id)) {
                BLUFI_TRACE_ERROR("failed to enqueue BLUFI RX data");
            }
#else
            btc_blufi_recv_handler(&p_data->req_data.p_data->write_req.value[0],
                                   p_data->req_data.p_data->write_req.len);
#endif
        }
        break;
    }
    case BTA_GATTS_EXEC_WRITE_EVT:
        BLUFI_TRACE_DEBUG("exec write exec %d\n", p_data->req_data.p_data->exec_write);

        BTA_GATTS_SendRsp(p_data->req_data.conn_id, p_data->req_data.trans_id,
                          GATT_SUCCESS, NULL);

        btc_blufi_env_lock();
        bool active_write = blufi_env.is_connected &&
                p_data->req_data.conn_id == blufi_env.conn_id;
        uint8_t *prepare_buf = NULL;
        uint16_t prepare_len = 0;
        uint32_t session_id = blufi_env.session_id;
        if (active_write) {
            prepare_buf = blufi_env.prepare_buf;
            prepare_len = blufi_env.prepare_len;
            blufi_env.prepare_buf = NULL;
            blufi_env.prepare_len = 0;
        }
        btc_blufi_env_unlock();

        if (prepare_buf && active_write &&
                p_data->req_data.p_data->exec_write == GATT_PREP_WRITE_EXEC) {
#if !SOC_MPI_SUPPORTED
            if (!blufi_rx_enqueue(prepare_buf, prepare_len, session_id)) {
                BLUFI_TRACE_ERROR("failed to enqueue BLUFI RX exec data");
            }
#else
            btc_blufi_recv_handler_with_session(prepare_buf, prepare_len, session_id);
#endif
        }
        osi_free(prepare_buf);

        break;
    case BTA_GATTS_MTU_EVT:
        BLUFI_TRACE_DEBUG("MTU size %d\n", p_data->req_data.p_data->mtu);
        btc_blufi_env_lock();
        if (blufi_env.is_connected && p_data->req_data.conn_id == blufi_env.conn_id) {
            blufi_env.frag_size = (p_data->req_data.p_data->mtu < BLUFI_MAX_DATA_LEN ?
                                   p_data->req_data.p_data->mtu : BLUFI_MAX_DATA_LEN) - BLUFI_MTU_RESERVED_SIZE;
        }
        btc_blufi_env_unlock();
        break;
    case BTA_GATTS_CONF_EVT:
        BLUFI_TRACE_DEBUG("CONFIRM EVT\n");
        /* Nothing */
        break;
    case BTA_GATTS_CREATE_EVT:
        blufi_env.handle_srvc = p_data->create.service_id;
        #if CONFIG_BT_BLUFI_BLE_SMP_ENABLE
        BLUFI_TRACE_WARNING("BLE SMP support in BLUFI is ENABLED!");
        #endif // CONFIG_BT_BLUFI_BLE_SMP_ENABLE
        //add the first blufi characteristic --> write characteristic
        BTA_GATTS_AddCharacteristic(blufi_env.handle_srvc, &blufi_char_uuid_p2e,
                                    #if CONFIG_BT_BLUFI_BLE_SMP_ENABLE
                                    GATT_PERM_WRITE_ENC_MITM,
                                    #else
                                    GATT_PERM_WRITE,
                                    #endif
                                    (GATT_CHAR_PROP_BIT_WRITE),
                                    NULL, NULL);
        break;
    case BTA_GATTS_ADD_CHAR_EVT:
        switch (p_data->add_result.char_uuid.uu.uuid16) {
        case BLUFI_CHAR_P2E_UUID:  /* Phone to ESP32 */
            blufi_env.handle_char_p2e = p_data->add_result.attr_id;

            BTA_GATTS_AddCharacteristic(blufi_env.handle_srvc, &blufi_char_uuid_e2p,
                                        #if CONFIG_BT_BLUFI_BLE_SMP_ENABLE
                                        (GATT_PERM_READ_ENC_MITM),
                                        #else
                                        (GATT_PERM_READ),
                                        #endif
                                        (GATT_CHAR_PROP_BIT_READ | GATT_CHAR_PROP_BIT_NOTIFY),
                                        NULL, NULL);
            break;
        case BLUFI_CHAR_E2P_UUID:  /* ESP32 to Phone */
            blufi_env.handle_char_e2p = p_data->add_result.attr_id;

            BTA_GATTS_AddCharDescriptor (blufi_env.handle_srvc,
                                         #if CONFIG_BT_BLUFI_BLE_SMP_ENABLE
                                         (GATT_PERM_READ_ENC_MITM | GATT_PERM_WRITE_ENC_MITM),
                                         #else
                                         (GATT_PERM_READ | GATT_PERM_WRITE),
                                         #endif
                                         &blufi_descr_uuid_e2p,
                                         NULL, NULL);
            break;
        default:
            break;
        }
        break;
    case BTA_GATTS_ADD_CHAR_DESCR_EVT: {
        /* call init finish */
        esp_blufi_cb_param_t param;
        btc_msg_t msg;

        blufi_env.handle_descr_e2p = p_data->add_result.attr_id;
        //start the blufi service after created
        BTA_GATTS_StartService(blufi_env.handle_srvc, BTA_GATT_TRANSPORT_LE);

        msg.sig = BTC_SIG_API_CB;
        msg.pid = BTC_PID_BLUFI;
        msg.act = ESP_BLUFI_EVENT_INIT_FINISH;
        param.init_finish.state = ESP_BLUFI_INIT_OK;

        btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);
        break;
    }
    case BTA_GATTS_CONNECT_EVT: {
        btc_msg_t msg;
        esp_blufi_cb_param_t param;

        btc_blufi_env_lock();
        bool is_connected = blufi_env.is_connected;
        btc_blufi_env_unlock();
        if (is_connected) {
            BLUFI_TRACE_WARNING("BLUFI already connected; rejecting new connection from "BT_BD_ADDR_STR", connect_id=%d",
                                BT_BD_ADDR_HEX(p_data->conn.remote_bda), p_data->conn.conn_id);
            (void)esp_blufi_close(p_data->conn.server_if, BTC_GATT_GET_CONN_ID(p_data->conn.conn_id));
            break;
        }

        //set the connection flag to true
        BLUFI_TRACE_API("\ndevice is connected "BT_BD_ADDR_STR", server_if=%d,reason=0x%x,connect_id=%d\n",
                        BT_BD_ADDR_HEX(p_data->conn.remote_bda), p_data->conn.server_if,
                        p_data->conn.reason, p_data->conn.conn_id);

        btc_blufi_reset_session();
        btc_blufi_env_lock();
        memcpy(blufi_env.remote_bda, p_data->conn.remote_bda, ESP_BLUFI_BD_ADDR_LEN);
        blufi_env.conn_id = p_data->conn.conn_id;
        blufi_env.is_connected = true;
        blufi_env.recv_seq = blufi_env.send_seq = 0;
        btc_blufi_env_unlock();

        msg.sig = BTC_SIG_API_CB;
        msg.pid = BTC_PID_BLUFI;
        msg.act = ESP_BLUFI_EVENT_BLE_CONNECT;
        memcpy(param.connect.remote_bda, p_data->conn.remote_bda, ESP_BLUFI_BD_ADDR_LEN);
        param.connect.conn_id = BTC_GATT_GET_CONN_ID(p_data->conn.conn_id);
        conn_id = param.connect.conn_id;
        server_if = p_data->conn.server_if;
        btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);
        break;
    }
    case BTA_GATTS_DISCONNECT_EVT: {
        btc_msg_t msg;
        esp_blufi_cb_param_t param;

        /* Ignore disconnects that do not belong to the active BLUFI connection.
         * Even though we reject concurrent connections, the stack may still
         * deliver disconnect events for transient/previous connections; blindly
         * resetting the global env would corrupt the active session. */
        btc_blufi_env_lock();
        bool active_disconnect = blufi_env.is_connected &&
                blufi_env.conn_id == p_data->conn.conn_id;
        uint16_t active_conn_id = blufi_env.conn_id;
        bool active_session = blufi_env.is_connected;
        btc_blufi_env_unlock();
        if (!active_disconnect) {
            BLUFI_TRACE_WARNING("Ignoring BLUFI disconnect for non-active conn_id=%d (active=%d, is_connected=%d) from "
                                BT_BD_ADDR_STR,
                                p_data->conn.conn_id, active_conn_id, active_session,
                                BT_BD_ADDR_HEX(p_data->conn.remote_bda));
            break;
        }

        btc_blufi_reset_session();
        btc_blufi_env_lock();
        blufi_env.is_connected = false;
        //set the connection flag to true
        BLUFI_TRACE_API("\ndevice is disconnected "BT_BD_ADDR_STR", server_if=%d,reason=0x%x,connect_id=%d\n",
                        BT_BD_ADDR_HEX(p_data->conn.remote_bda), p_data->conn.server_if,
                        p_data->conn.reason, p_data->conn.conn_id);

        memcpy(blufi_env.remote_bda, p_data->conn.remote_bda, ESP_BLUFI_BD_ADDR_LEN);
        blufi_env.conn_id = p_data->conn.conn_id;
        blufi_env.recv_seq = blufi_env.send_seq = 0;
        blufi_env.sec_mode = 0x0;
        blufi_env.offset = 0;

        btc_blufi_env_unlock();

        msg.sig = BTC_SIG_API_CB;
        msg.pid = BTC_PID_BLUFI;
        msg.act = ESP_BLUFI_EVENT_BLE_DISCONNECT;
        memcpy(param.disconnect.remote_bda, p_data->conn.remote_bda, ESP_BLUFI_BD_ADDR_LEN);
        btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);
        break;
    }
    case BTA_GATTS_OPEN_EVT:
        break;
    case BTA_GATTS_CLOSE_EVT:
        break;
    case BTA_GATTS_CONGEST_EVT:
        break;
    default:
        break;
    }
}

void esp_blufi_send_notify(void *arg)
{
    struct pkt_info *pkts = (struct pkt_info *) arg;
    uint16_t conn_id;
    uint16_t attr_id;
    bool rsp = false;

    btc_blufi_env_lock();
    conn_id = blufi_env.conn_id;
    attr_id = blufi_env.handle_char_e2p;
    btc_blufi_env_unlock();
    BTA_GATTS_HandleValueIndication(conn_id, attr_id, pkts->pkt_len,
                                    pkts->pkt, rsp);

}

void esp_blufi_deinit(void)
{
    uint16_t service_handle;
    uint8_t gatt_if;

    btc_blufi_env_lock();
    blufi_env.enabled = false;
    blufi_env.is_connected = false;
    btc_blufi_env_unlock();
    btc_blufi_reset_session();
    btc_blufi_env_lock();
    blufi_env.offset = 0;
    blufi_env.total_len = 0;
    service_handle = blufi_env.handle_srvc;
    gatt_if = blufi_env.gatt_if;
    btc_blufi_env_unlock();

#if !SOC_MPI_SUPPORTED
    blufi_rx_worker_stop();
#endif
    BTA_GATTS_StopService(service_handle);
    BTA_GATTS_DeleteService(service_handle);
    /* register the BLUFI profile to the BTA_GATTS module*/
    BTA_GATTS_AppDeregister(gatt_if);
}

void esp_blufi_adv_start(void)
{
    esp_ble_gap_config_adv_data(&blufi_adv_data);
}

void esp_blufi_adv_start_with_name(const char *name)
{
    if (name != NULL) {
        esp_ble_gap_set_device_name(name);
    }

    esp_ble_gap_config_adv_data(&blufi_adv_data);
}

void esp_blufi_adv_stop(void)
{
    esp_ble_gap_stop_advertising();
}


esp_err_t esp_blufi_start_security_request(esp_blufi_bd_addr_t remote_bda)
{
    #ifdef CONFIG_BT_BLUFI_BLE_SMP_ENABLE
    return esp_ble_set_encryption(remote_bda, ESP_BLE_SEC_ENCRYPT_MITM);
    #else
    return ESP_ERR_INVALID_STATE;
    #endif // CONFIG_BT_BLUFI_BLE_SMP_ENABLE
}

static bool blufi_wait_tx_credit(void)
{
    while (true) {
        uint16_t send_conn_id;
        bool is_connected;

        btc_blufi_env_lock();
        is_connected = blufi_env.is_connected;
        send_conn_id = blufi_env.conn_id;
        btc_blufi_env_unlock();
        if (!is_connected) {
            BTC_TRACE_WARNING("%s ble connection is broken\n", __func__);
            return false;
        }
        if (esp_ble_get_cur_sendable_packets_num(BTC_GATT_GET_CONN_ID(send_conn_id)) > 0) {
            return true;
        }
        /* Credit returns when BTU handles completed-packet events. Waiting on
         * BTU stalls that path. Any other task waits until credit returns or
         * the link drops. A timer here drops a frame whose sequence the phone
         * has already accounted for, and the phone then rejects every later frame. */
        if (btc_blufi_on_btu_task()) {
            BTC_TRACE_WARNING("%s L2CAP credit unavailable\n", __func__);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool esp_blufi_can_send(void)
{
    return blufi_wait_tx_credit();
}

bool esp_blufi_send_encap(void *arg)
{
    struct blufi_hdr *hdr = (struct blufi_hdr *)arg;

    if (!blufi_wait_tx_credit()) {
        return false;
    }
    btc_blufi_send_notify((uint8_t *)hdr,
                          ((hdr->fc & BLUFI_FC_CHECK) ?
                           hdr->data_len + sizeof(struct blufi_hdr) + 2 :
                           hdr->data_len + sizeof(struct blufi_hdr)));
    return true;
}

esp_err_t esp_blufi_close(esp_gatt_if_t gatts_if, uint16_t conn_id)
{
    ESP_BLE_HOST_STATUS_CHECK(ESP_BLE_HOST_STATUS_ENABLED);
    btc_msg_t msg;
    btc_ble_gatts_args_t arg;
    memset(&msg, 0, sizeof(msg));
    memset(&arg, 0, sizeof(arg));
    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_GATTS;
    msg.act = BTC_GATTS_ACT_CLOSE;
    arg.close.conn_id = BTC_GATT_CREATE_CONN_ID(gatts_if, conn_id);
    return (btc_transfer_context(&msg, &arg, sizeof(btc_ble_gatts_args_t), NULL, NULL)
            == BT_STATUS_SUCCESS ? ESP_OK : ESP_FAIL);
}

void  esp_blufi_disconnect()
{
    int rc;
    rc = esp_blufi_close(server_if, conn_id);
    assert (rc == 0);
}

#endif
