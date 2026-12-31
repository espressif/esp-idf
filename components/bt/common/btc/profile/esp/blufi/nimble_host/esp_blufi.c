/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>

#include "btc_blufi_prf.h"
#include "blufi_int.h"
#include "esp_log.h"
#include "esp_blufi_api.h"
#include "esp_err.h"
#include "btc/btc_task.h"
#include "esp_blufi.h"
#include "osi/allocator.h"
#include "console/console.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

/*nimBLE Host*/
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "host/ble_uuid.h"
#include "host/ble_gatt.h"

#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "soc/soc_caps.h"

#if (BLUFI_INCLUDED == TRUE)

static uint8_t own_addr_type;

struct gatt_value gatt_values[SERVER_MAX_VALUES];
const static char *TAG = "BLUFI_EXAMPLE";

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
static bool s_blufi_rx_retired;
static portMUX_TYPE s_blufi_rx_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_blufi_link_epoch;
static uint32_t s_blufi_dispatch_epoch;
static int s_blufi_rx_enqueue_hold;

static void blufi_rx_arm_link(void)
{
    taskENTER_CRITICAL(&s_blufi_rx_lock);
    s_blufi_link_epoch++;
    s_blufi_rx_retired = false;
    taskEXIT_CRITICAL(&s_blufi_rx_lock);
}

static void blufi_rx_note_dispatch(void)
{
    taskENTER_CRITICAL(&s_blufi_rx_lock);
    s_blufi_dispatch_epoch = s_blufi_link_epoch;
    taskEXIT_CRITICAL(&s_blufi_rx_lock);
}

static bool blufi_rx_take_inline(void)
{
    bool direct;

    taskENTER_CRITICAL(&s_blufi_rx_lock);
    direct = s_blufi_rx_retired && s_blufi_rx_task_hdl == NULL;
    if (direct) {
        s_blufi_dispatch_epoch = s_blufi_link_epoch;
    } else {
        s_blufi_rx_enqueue_hold++;
    }
    taskEXIT_CRITICAL(&s_blufi_rx_lock);
    return direct;
}

static void blufi_rx_enqueue_done(void)
{
    taskENTER_CRITICAL(&s_blufi_rx_lock);
    s_blufi_rx_enqueue_hold--;
    taskEXIT_CRITICAL(&s_blufi_rx_lock);
}

static bool blufi_rx_try_exit(void)
{
    taskENTER_CRITICAL(&s_blufi_rx_lock);
    if (s_blufi_rx_queue != NULL &&
            uxQueueMessagesWaiting(s_blufi_rx_queue) == 0 &&
            s_blufi_rx_enqueue_hold == 0) {
        s_blufi_rx_task_hdl = NULL;
        taskEXIT_CRITICAL(&s_blufi_rx_lock);
        return true;
    }
    taskEXIT_CRITICAL(&s_blufi_rx_lock);
    return false;
}

static void blufi_rx_dispatch(blufi_rx_item_t *item)
{
    if (item->data == NULL) {
        return;
    }
    blufi_rx_note_dispatch();
    btc_blufi_recv_handler_with_session(item->data, item->len, item->session_id);
    free(item->data);
    item->data = NULL;
}

static void blufi_rx_task(void *arg)
{
    blufi_rx_item_t item;
    (void)arg;

    while (xQueueReceive(s_blufi_rx_queue, &item, portMAX_DELAY) == pdTRUE) {
        if (item.data == NULL) {
            break;
        }
        blufi_rx_dispatch(&item);
        if (!s_blufi_rx_retired) {
            continue;
        }
        for (;;) {
            if (xQueueReceive(s_blufi_rx_queue, &item, 0) == pdTRUE) {
                if (item.data == NULL) {
                    goto exit_task;
                }
                blufi_rx_dispatch(&item);
                continue;
            }
            if (blufi_rx_try_exit()) {
                goto exit_task;
            }
            /* A host write owns an enqueue that is not in the queue yet. */
            vTaskDelay(1);
        }
    }

exit_task:
    /* Leave the queue for blufi_rx_worker_stop(). Deleting it here races
     * with stop(), which wakes up once this handle is cleared. Only clear
     * our own handle: a new connection and its first write may already
     * have created and published the next worker. */
    taskENTER_CRITICAL(&s_blufi_rx_lock);
    if (s_blufi_rx_task_hdl == xTaskGetCurrentTaskHandle()) {
        s_blufi_rx_task_hdl = NULL;
    }
    taskEXIT_CRITICAL(&s_blufi_rx_lock);
    vTaskDelete(NULL);
}

static int blufi_rx_worker_start(void)
{
    if (s_blufi_rx_queue != NULL && s_blufi_rx_task_hdl != NULL) {
        return 0;
    }

    if (s_blufi_rx_queue != NULL && s_blufi_rx_task_hdl == NULL) {
        /* Recover from partial state: stale queue left after worker exit. */
        blufi_rx_item_t item;
        while (xQueueReceive(s_blufi_rx_queue, &item, 0) == pdTRUE) {
            free(item.data);
        }
        vQueueDelete(s_blufi_rx_queue);
        s_blufi_rx_queue = NULL;
    }

    s_blufi_rx_queue = xQueueCreate(BLUFI_RX_QUEUE_LEN, sizeof(blufi_rx_item_t));
    if (s_blufi_rx_queue == NULL) {
        ESP_LOGE(TAG, "failed to create BLUFI RX queue");
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    BaseType_t ret = xTaskCreate(blufi_rx_task, "blufi_rx", BLUFI_RX_TASK_STACK_SIZE,
                                 NULL, BLUFI_RX_TASK_PRIO, &s_blufi_rx_task_hdl);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "failed to create BLUFI RX task");
        vQueueDelete(s_blufi_rx_queue);
        s_blufi_rx_queue = NULL;
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    return 0;
}

static void blufi_rx_worker_stop(void)
{
    if (s_blufi_rx_queue == NULL) {
        return;
    }

    blufi_rx_item_t stop = {
        .data = NULL,
        .len = 0,
    };
    if (xQueueSend(s_blufi_rx_queue, &stop, 0) != pdTRUE) {
        /* Queue is full; free pending packets and resend stop marker. */
        blufi_rx_item_t item;
        while (xQueueReceive(s_blufi_rx_queue, &item, 0) == pdTRUE) {
            free(item.data);
        }
        (void)xQueueSend(s_blufi_rx_queue, &stop, 0);
    }

    while (s_blufi_rx_task_hdl != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (s_blufi_rx_queue == NULL) {
        return;
    }

    /* Drain and free any queued packets before deleting the queue. */
    blufi_rx_item_t item;
    while (xQueueReceive(s_blufi_rx_queue, &item, 0) == pdTRUE) {
        free(item.data);
    }

    vQueueDelete(s_blufi_rx_queue);
    s_blufi_rx_queue = NULL;
}

void esp_blufi_rx_worker_release(void)
{
    bool on_worker;

    taskENTER_CRITICAL(&s_blufi_rx_lock);
    if (s_blufi_link_epoch != s_blufi_dispatch_epoch) {
        taskEXIT_CRITICAL(&s_blufi_rx_lock);
        return;
    }
    s_blufi_rx_retired = true;
    on_worker = xTaskGetCurrentTaskHandle() == s_blufi_rx_task_hdl;
    taskEXIT_CRITICAL(&s_blufi_rx_lock);
    if (on_worker) {
        return;
    }
    blufi_rx_worker_stop();
}
#else /* SOC_MPI_SUPPORTED */
void esp_blufi_rx_worker_release(void)
{
    /* Writes are handled on the NimBLE host task. There is no worker. */
}
#endif /* !SOC_MPI_SUPPORTED */

enum {
    GATT_VALUE_TYPE_CHR,
    GATT_VALUE_TYPE_DSC,
};

static int gatt_svr_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt,
                              void *arg);

static const ble_uuid16_t uuid_svc_blufi = BLE_UUID16_INIT(BLUFI_SERVICE_UUID);
static const ble_uuid16_t uuid_chr_p2e = BLE_UUID16_INIT(BLUFI_CHAR_P2E_UUID);
static const ble_uuid16_t uuid_chr_e2p = BLE_UUID16_INIT(BLUFI_CHAR_E2P_UUID);

static const struct ble_gatt_svc_def gatt_svr_svcs[] = {
    {
        /*** Service: Blufi */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &uuid_svc_blufi.u,
        .characteristics = (const struct ble_gatt_chr_def[])
        { {
                /* BLE_GATT_CHR_F_WRITE_ENC/READ_ENC are not set because BLUFI uses its
                 * own application-layer security (DH key exchange + AES-128 + CRC).
                 * BLE pairing cannot occur before Wi-Fi credentials are provisioned. */
                /*** Characteristic: P2E */
                .uuid = &uuid_chr_p2e.u,
                .access_cb = gatt_svr_access_cb,
                .flags = BLE_GATT_CHR_F_WRITE,
                .arg = &gatt_values[0],
                .val_handle = &gatt_values[0].val_handle,
            }, {
                /*** Characteristic: E2P  */
                .uuid = &uuid_chr_e2p.u,
                .access_cb = gatt_svr_access_cb,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
                .arg = &gatt_values[1],
                .val_handle = &gatt_values[1].val_handle,
            }, {
                0, /* No more characteristics in this service. */
            }
        },
    },

    {
        0, /* No more services. */
    },
};

void esp_blufi_gatt_svr_register_cb(struct ble_gatt_register_ctxt *ctxt, void *arg)
{
    char buf[BLE_UUID_STR_LEN];
    switch (ctxt->op) {
    case BLE_GATT_REGISTER_OP_SVC:
        ESP_LOGI(TAG, "registered service %s with handle=%d",
                 ble_uuid_to_str(ctxt->svc.svc_def->uuid, buf),
                 ctxt->svc.handle);
        break;

    case BLE_GATT_REGISTER_OP_CHR:
        ESP_LOGI(TAG, "registering characteristic %s with "
                 "def_handle=%d val_handle=%d",
                 ble_uuid_to_str(ctxt->chr.chr_def->uuid, buf),
                 ctxt->chr.def_handle,
                 ctxt->chr.val_handle);
        break;

    case BLE_GATT_REGISTER_OP_DSC:
        ESP_LOGI(TAG, "registering descriptor %s with handle=%d",
                 ble_uuid_to_str(ctxt->dsc.dsc_def->uuid, buf),
                 ctxt->dsc.handle);
        break;

    default:
        assert(0);
        break;
    }
}

static uint16_t blufi_calc_frag_size(uint16_t mtu)
{
    if (mtu < GATT_DEF_BLE_MTU_SIZE) {
        mtu = GATT_DEF_BLE_MTU_SIZE;
    } else if (mtu > BLUFI_MAX_DATA_LEN) {
        mtu = BLUFI_MAX_DATA_LEN;
    }
    return mtu - BLUFI_MTU_RESERVED_SIZE;
}

static size_t write_value(uint16_t conn_handle, uint16_t attr_handle,
                          struct ble_gatt_access_ctxt *ctxt,
                          void *arg)
{
    struct gatt_value *value = (struct gatt_value *)arg;
    uint8_t *flat_buf = NULL;
    uint16_t len;
    uint16_t pkt_len;
#if !SOC_MPI_SUPPORTED
    uint32_t session_id;
#endif
    int rc;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if (ctxt->chr->flags & BLE_GATT_CHR_F_WRITE_AUTHOR) {
            return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
        }
    } else {
        if (ctxt->dsc->att_flags & BLE_ATT_F_WRITE_AUTHOR) {
            return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
        }
    }

    /* blufi_env holds a single session; reject writes from any other link. */
    btc_blufi_env_lock();
    if (!blufi_env.is_connected || conn_handle != blufi_env.conn_id) {
        btc_blufi_env_unlock();
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    }
#if !SOC_MPI_SUPPORTED
    session_id = blufi_env.session_id;
#endif
    btc_blufi_env_unlock();

    pkt_len = OS_MBUF_PKTLEN(ctxt->om);
    if (pkt_len > MAX_VAL_SIZE) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    flat_buf = malloc(pkt_len);
    if (flat_buf == NULL) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    rc = ble_hs_mbuf_to_flat(ctxt->om, flat_buf, pkt_len, &len);
    if (rc != 0 || len != pkt_len) {
        free(flat_buf);
        return BLE_ATT_ERR_UNLIKELY;
    }

    if (value->buf != NULL) {
        os_mbuf_free_chain(value->buf);
        value->buf = NULL;
    }

#if !SOC_MPI_SUPPORTED
    if (pkt_len == 0) {
        free(flat_buf);
    } else if (blufi_rx_take_inline()) {
        btc_blufi_recv_handler_with_session(flat_buf, pkt_len, session_id);
        free(flat_buf);
    } else {
        if (blufi_rx_worker_start() != 0) {
            blufi_rx_enqueue_done();
            free(flat_buf);
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        blufi_rx_item_t item = {
            .data = flat_buf,
            .len = pkt_len,
            .session_id = session_id,
        };
        if (xQueueSend(s_blufi_rx_queue, &item, 0) != pdTRUE) {
            blufi_rx_enqueue_done();
            free(flat_buf);
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        blufi_rx_enqueue_done();
    }
#else /* SOC_MPI_SUPPORTED */
    value->buf = os_msys_get(0, 0);
    if (value->buf == NULL) {
        free(flat_buf);
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    if (pkt_len > 0) {
        if (os_mbuf_append(value->buf, flat_buf, pkt_len) != 0) {
            os_mbuf_free_chain(value->buf);
            value->buf = NULL;
            free(flat_buf);
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
    }

    btc_blufi_recv_handler(flat_buf, pkt_len);
    free(flat_buf);
#endif

    return 0;
}

static size_t read_value(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt,
                         void *arg)
{
    const struct gatt_value *value = (const struct gatt_value *) arg;
    int rc;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        if (ctxt->chr->flags & BLE_GATT_CHR_F_READ_AUTHOR) {
            return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
        }
    } else {
        if (ctxt->dsc->att_flags & BLE_ATT_F_READ_AUTHOR) {
            return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
        }
    }

    btc_blufi_env_lock();
    if (!blufi_env.is_connected || conn_handle != blufi_env.conn_id) {
        btc_blufi_env_unlock();
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
    btc_blufi_env_unlock();

    if (value->buf == NULL) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    rc = os_mbuf_appendfrom(ctxt->om, value->buf, 0, OS_MBUF_PKTLEN(value->buf));
    return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int gatt_svr_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt,
                              void *arg)
{
    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_READ_CHR:
        return read_value(conn_handle, attr_handle,
                          ctxt, arg);
    case BLE_GATT_ACCESS_OP_WRITE_CHR:
        return write_value(conn_handle, attr_handle,
                           ctxt, arg);
    default:
        assert(0);
        return BLE_ATT_ERR_UNLIKELY;
    }

    /* Unknown characteristic; the nimble stack should not have called this
     * function.
     */
    assert(0);
    return BLE_ATT_ERR_UNLIKELY;
}

static void init_gatt_values(void)
{
    int i = 0;
    const struct ble_gatt_svc_def *svc;
    const struct ble_gatt_chr_def *chr;
    const struct ble_gatt_dsc_def *dsc;

    for (svc = gatt_svr_svcs; svc && svc->uuid; svc++) {
        for (chr = svc->characteristics; chr && chr->uuid; chr++) {
            assert(i < SERVER_MAX_VALUES);
            gatt_values[i].type = GATT_VALUE_TYPE_CHR;
            gatt_values[i].ptr = (void *)chr;
            gatt_values[i].buf = os_msys_get(0, 0);
            os_mbuf_extend(gatt_values[i].buf, 1);
            ++i;

            for (dsc = chr->descriptors; dsc && dsc->uuid; dsc++) {
                assert(i < SERVER_MAX_VALUES);
                gatt_values[i].type = GATT_VALUE_TYPE_DSC;
                gatt_values[i].ptr = (void *)dsc;
                gatt_values[i].buf = os_msys_get(0, 0);
                os_mbuf_extend(gatt_values[i].buf, 1);
                ++i;
            }
        }
    }

}

static void deinit_gatt_values(void)
{
    int i = 0;
    const struct ble_gatt_svc_def *svc;
    const struct ble_gatt_chr_def *chr;
    const struct ble_gatt_dsc_def *dsc;

    for (svc = gatt_svr_svcs; svc && svc->uuid; svc++) {
        for (chr = svc->characteristics; chr && chr->uuid; chr++) {
            if (i < SERVER_MAX_VALUES && gatt_values[i].buf != NULL) {
                os_mbuf_free_chain(gatt_values[i].buf);  /* Free the buffer */
                gatt_values[i].buf = NULL;         /* Nullify the pointer to avoid dangling references */
            }
            ++i;

            for (dsc = chr->descriptors; dsc && dsc->uuid; dsc++) {
                if (i < SERVER_MAX_VALUES && gatt_values[i].buf != NULL) {
                    os_mbuf_free_chain(gatt_values[i].buf);  /* Free the buffer */
                    gatt_values[i].buf = NULL;         /* Nullify the pointer to avoid dangling references */
                }
                ++i;
            }
        }
    }
}

int esp_blufi_gatt_svr_init(void)
{
    int rc;

#if !SOC_MPI_SUPPORTED
    /* A new host session may negotiate DH again. */
    blufi_rx_arm_link();
#endif

    ble_svc_gap_init();
    ble_svc_gatt_init();

    rc = ble_gatts_count_cfg(gatt_svr_svcs);
    if (rc != 0) {
        return rc;
    }

    rc = ble_gatts_add_svcs(gatt_svr_svcs);
    if (rc != 0) {
        return rc;
    }

    init_gatt_values();
    return 0;
}

int esp_blufi_gatt_svr_deinit(void)
{
#if !SOC_MPI_SUPPORTED
    blufi_rx_worker_stop();
#endif

    deinit_gatt_values();

    ble_gatts_free_svcs();
    /* Deinitialize BLE GATT and GAP services */
    ble_svc_gatt_deinit();
    ble_svc_gap_deinit();

    return 0;
}

int
esp_blufi_gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    int rc;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        /* A new connection was established or a connection attempt failed. */
        ESP_LOGI(TAG, "connection %s; status=%d",
                 event->connect.status == 0 ? "established" : "failed",
                 event->connect.status);
        if (event->connect.status == 0) {
            bool is_connected;

            btc_blufi_env_lock();
            is_connected = blufi_env.is_connected;
            btc_blufi_env_unlock();
            if (is_connected) {
                /* Global blufi_env holds one session; a second link would overwrite it. */
                ESP_LOGW(TAG, "BLUFI already connected; rejecting new connection conn_handle=%d",
                         event->connect.conn_handle);
                ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                return 0;
            }

            rc = ble_gap_conn_find(event->connect.conn_handle, &desc);
            if (rc != 0) {
                ESP_LOGE(TAG, "ble_gap_conn_find failed; rc=%d", rc);
                return rc;
            }

            btc_blufi_reset_session();
            btc_blufi_env_lock();
            memcpy(blufi_env.remote_bda, desc.peer_id_addr.val, ESP_BLUFI_BD_ADDR_LEN);
            blufi_env.conn_id = event->connect.conn_handle;
            blufi_env.notify_enabled = false;
            blufi_env.frag_size = blufi_calc_frag_size(ble_att_mtu(event->connect.conn_handle));
            blufi_env.recv_seq = blufi_env.send_seq = 0;
            blufi_env.sec_mode = 0x0;
            blufi_env.is_connected = true;
            btc_blufi_env_unlock();
#if !SOC_MPI_SUPPORTED
            blufi_rx_arm_link();
#endif

            btc_msg_t msg = {0};
            esp_blufi_cb_param_t param = {0};
            msg.sig = BTC_SIG_API_CB;
            msg.pid = BTC_PID_BLUFI;
            msg.act = ESP_BLUFI_EVENT_BLE_CONNECT;
            memcpy(param.connect.remote_bda, desc.peer_id_addr.val, ESP_BLUFI_BD_ADDR_LEN);
            param.connect.conn_id = event->connect.conn_handle;
            btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);
        }
        if (event->connect.status != 0) {
            /* Connection failed; resume advertising only when no session is active. */
            bool is_connected;
            btc_blufi_env_lock();
            is_connected = blufi_env.is_connected;
            btc_blufi_env_unlock();
            if (!is_connected && arg != NULL) {
                ((void(*)(void))arg)();
            }
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnect; reason=%d", event->disconnect.reason);
        btc_blufi_env_lock();
        bool active_disconnect = blufi_env.is_connected &&
                event->disconnect.conn.conn_handle == blufi_env.conn_id;
        uint16_t active_conn_id = blufi_env.conn_id;
        bool active_session = blufi_env.is_connected;
        btc_blufi_env_unlock();
        if (!active_disconnect) {
            ESP_LOGW(TAG, "ignoring disconnect for non-active conn_handle=%d (active=%d, is_connected=%d)",
                     event->disconnect.conn.conn_handle, active_conn_id,
                     active_session);
            return 0;
        }
        btc_blufi_reset_session();
        btc_blufi_env_lock();
        memcpy(blufi_env.remote_bda, event->disconnect.conn.peer_id_addr.val, ESP_BLUFI_BD_ADDR_LEN);
        blufi_env.is_connected = false;
        blufi_env.conn_id = BLE_HS_CONN_HANDLE_NONE;
        blufi_env.notify_enabled = false;
        blufi_env.frag_size = BLUFI_FRAG_DATA_DEFAULT_LEN;
        blufi_env.recv_seq = blufi_env.send_seq = 0;
        blufi_env.sec_mode = 0x0;
        blufi_env.offset = 0;
        blufi_env.total_len = 0;
        bool enabled = blufi_env.enabled;
        btc_blufi_env_unlock();

        if (!enabled) {
            return 0;
        }

        btc_msg_t msg = {0};
        esp_blufi_cb_param_t param = {0};

        msg.sig = BTC_SIG_API_CB;
        msg.pid = BTC_PID_BLUFI;
        msg.act = ESP_BLUFI_EVENT_BLE_DISCONNECT;
        memcpy(param.disconnect.remote_bda, event->disconnect.conn.peer_id_addr.val, ESP_BLUFI_BD_ADDR_LEN);
        btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);

        return 0;
    case BLE_GAP_EVENT_CONN_UPDATE:
        /* The central has updated the connection parameters. */
        ESP_LOGI(TAG, "connection updated; status=%d",
                 event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        ESP_LOGI(TAG, "advertise complete; reason=%d",
                 event->adv_complete.reason);
        btc_blufi_env_lock();
        bool is_connected = blufi_env.is_connected;
        btc_blufi_env_unlock();
        if (!is_connected && event->adv_complete.reason != 0 && arg != NULL) {
            ((void(*)(void))arg)();
        }
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "subscribe event; conn_handle=%d attr_handle=%d "
                 "reason=%d prevn=%d curn=%d previ=%d curi=%d",
                 event->subscribe.conn_handle,
                 event->subscribe.attr_handle,
                 event->subscribe.reason,
                 event->subscribe.prev_notify,
                 event->subscribe.cur_notify,
                 event->subscribe.prev_indicate,
                 event->subscribe.cur_indicate);
        btc_blufi_env_lock();
        if (blufi_env.is_connected &&
                event->subscribe.conn_handle == blufi_env.conn_id &&
                event->subscribe.attr_handle == gatt_values[1].val_handle) {
            blufi_env.notify_enabled = (event->subscribe.cur_notify == 1);
        }
        btc_blufi_env_unlock();
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "mtu update event; conn_handle=%d cid=%d mtu=%d",
                 event->mtu.conn_handle,
                 event->mtu.channel_id,
                 event->mtu.value);
        btc_blufi_env_lock();
        if (blufi_env.is_connected &&
                event->mtu.conn_handle == blufi_env.conn_id &&
                event->mtu.channel_id == BLE_L2CAP_CID_ATT) {
            blufi_env.frag_size = blufi_calc_frag_size(event->mtu.value);
        }
        btc_blufi_env_unlock();
        return 0;

    }
    return 0;
}

void esp_blufi_adv_start(void)
{
    int rc;

    rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "error ensuring address; rc=%d", rc);
        return;
    }

    /* Figure out address to use while advertising (no privacy for now) */
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        ESP_LOGI(TAG, "error determining address type; rc=%d ", rc);
        return;
    }

    /* Printing ADDR */
    uint8_t addr_val[6] = {0};
    rc = ble_hs_id_copy_addr(own_addr_type, addr_val, NULL);

    /* Begin advertising. */
    struct ble_gap_adv_params adv_params;
    struct ble_hs_adv_fields fields;
#if CONFIG_BT_NIMBLE_GAP_SERVICE
    const char *name;
#endif

    /**
     *  Set the advertisement data included in our advertisements:
     *     o Flags (indicates advertisement type and other general info).
     *     o Advertising tx power.
     *     o Device name.
     *     o 16-bit service UUIDs (alert notifications).
     */

    memset(&fields, 0, sizeof fields);

    /* Advertise two flags:
    *     o Discoverability in forthcoming advertisement (general)
     *     o BLE-only (BR/EDR unsupported).
     */
    fields.flags = BLE_HS_ADV_F_DISC_GEN |
                   BLE_HS_ADV_F_BREDR_UNSUP;

    /* Indicate that the TX power level field should be included; have the
     * stack fill this value automatically.  This is done by assigning the
     * special value BLE_HS_ADV_TX_PWR_LVL_AUTO.
     */
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

#if CONFIG_BT_NIMBLE_GAP_SERVICE
    name = ble_svc_gap_device_name();
    if (name != NULL) {
        fields.name = (uint8_t *)name;
        fields.name_len = strlen(name);
        fields.name_is_complete = 1;
    }
#endif

    fields.uuids16 = (ble_uuid16_t[]) {
        BLE_UUID16_INIT(BLUFI_APP_UUID)
    };
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;
    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "error setting advertisement data; rc=%d", rc);
        return;
    }

    /* Begin advertising. */
    memset(&adv_params, 0, sizeof adv_params);
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, esp_blufi_gap_event, esp_blufi_adv_start);
    if (rc != 0) {
        ESP_LOGE(TAG, "error enabling advertisement; rc=%d", rc);
        return;
    }
}

void esp_blufi_adv_start_with_name(const char *name)
{
    if (name != NULL) {
        ble_svc_gap_device_name_set(name);
    }

    esp_blufi_adv_start();
}

uint8_t esp_blufi_init(void)
{
    btc_blufi_env_lock();
    blufi_env.conn_id = BLE_HS_CONN_HANDLE_NONE;
    blufi_env.enabled = true;
    btc_blufi_env_unlock();
    esp_blufi_cb_param_t param = {0};
    param.init_finish.state = ESP_BLUFI_INIT_OK;
    btc_blufi_cb_to_app(ESP_BLUFI_EVENT_INIT_FINISH, &param);
    return ESP_BLUFI_SUCCESS;
}

void esp_blufi_deinit(void)
{
    uint16_t conn_handle = BLE_HS_CONN_HANDLE_NONE;
    bool drop_link = false;

    btc_blufi_env_lock();
    drop_link = blufi_env.is_connected;
    conn_handle = blufi_env.conn_id;
    blufi_env.enabled = false;
    blufi_env.is_connected = false;
    btc_blufi_env_unlock();
    btc_blufi_reset_session();
    btc_blufi_env_lock();
    blufi_env.conn_id = BLE_HS_CONN_HANDLE_NONE;
    blufi_env.notify_enabled = false;
    blufi_env.offset = 0;
    blufi_env.total_len = 0;
    btc_blufi_env_unlock();

    /* Bluedroid drops the link in GATT_Deregister. NimBLE does not, so a
     * profile deinit with the host still running would leave the peer
     * connected and holding a connection slot. After nimble_port_stop the
     * host is already down and this returns BLE_HS_EDISABLED. The later
     * disconnect event is ignored: the session is already cleared. */
    if (drop_link) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }

    esp_blufi_cb_param_t param = {0};
    btc_msg_t msg;
    memset (&msg, 0x0, sizeof (msg));
    msg.sig = BTC_SIG_API_CB;
    msg.pid = BTC_PID_BLUFI;
    msg.act = ESP_BLUFI_EVENT_DEINIT_FINISH;
    param.deinit_finish.state = ESP_BLUFI_DEINIT_OK;
    btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);
}

void esp_blufi_send_notify(void *arg)
{
    struct pkt_info *pkts = (struct pkt_info *) arg;
    struct os_mbuf *om;
    uint16_t conn_handle;
    bool can_notify;

    btc_blufi_env_lock();
    can_notify = blufi_env.is_connected && blufi_env.notify_enabled;
    conn_handle = blufi_env.conn_id;
    btc_blufi_env_unlock();
    if (!can_notify) {
        ESP_LOGW(TAG, "esp_blufi_send_notify: client not connected or not subscribed, dropping notification");
        return;
    }

    om = ble_hs_mbuf_from_flat(pkts->pkt, pkts->pkt_len);
    if (om == NULL) {
        ESP_LOGE(TAG, "Error in allocating memory");
        return;
    }
    int rc = 0;
    rc = ble_gatts_notify_custom(conn_handle, gatt_values[1].val_handle, om);
    if (rc != 0) {
        ESP_LOGE(TAG, "Error in sending notification");
    }
}

void esp_blufi_disconnect(void)
{
    uint16_t conn_handle;
    bool is_connected;

    btc_blufi_env_lock();
    is_connected = blufi_env.is_connected;
    conn_handle = blufi_env.conn_id;
    btc_blufi_env_unlock();
    if (is_connected) {
       ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
}

void esp_blufi_adv_stop(void)
{
    ble_gap_adv_stop();
}

bool esp_blufi_can_send(void)
{
    bool is_connected;

    btc_blufi_env_lock();
    is_connected = blufi_env.is_connected;
    btc_blufi_env_unlock();
    return is_connected;
}

bool esp_blufi_send_encap(void *arg)
{
    struct blufi_hdr *hdr = (struct blufi_hdr *)arg;
    bool is_connected;

    btc_blufi_env_lock();
    is_connected = blufi_env.is_connected;
    btc_blufi_env_unlock();
    if (!is_connected) {
        BTC_TRACE_WARNING("%s ble connection is broken\n", __func__);
        return false;
    }
    btc_blufi_send_notify((uint8_t *)hdr,
                          ((hdr->fc & BLUFI_FC_CHECK) ?
                           hdr->data_len + sizeof(struct blufi_hdr) + 2 :
                           hdr->data_len + sizeof(struct blufi_hdr)));
    return true;
}

esp_err_t esp_blufi_btc_init(void)
{
    bt_status_t rc;

    rc = btc_init();
    if (rc == BT_STATUS_SUCCESS) {
        return ESP_OK;
    }

    ESP_LOGE(TAG, "btc_init failed; rc=%d", rc);
    if (rc == BT_STATUS_NOMEM) {
        return ESP_ERR_NO_MEM;
    }

    /* btc_init() returns only BT_STATUS_NOMEM on failure today. */
    return ESP_FAIL;
}

void esp_blufi_btc_deinit(void)
{
    /* btc_deinit() destroys the shared global BTC thread. In the NimBLE path
     * BTC is only used by BLUFI, so this is safe. If another profile ever uses
     * BTC alongside BLUFI, add reference counting to btc_init/btc_deinit. */
    btc_deinit();
}

int esp_blufi_handle_gap_events(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    int rc;

    if (event != NULL) {
        switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                btc_blufi_env_lock();
                bool is_connected = blufi_env.is_connected;
                btc_blufi_env_unlock();
                if (is_connected) {
                    ESP_LOGW(TAG, "BLUFI already connected; rejecting new connection conn_handle=%d",
                             event->connect.conn_handle);
                    ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                    return 0;
                }

                rc = ble_gap_conn_find(event->connect.conn_handle, &desc);
                if (rc != 0) {
                    ESP_LOGE(TAG, "ble_gap_conn_find failed; rc=%d", rc);
                    return rc;
                }

                btc_blufi_reset_session();
                btc_blufi_env_lock();
                memcpy(blufi_env.remote_bda, desc.peer_id_addr.val, ESP_BLUFI_BD_ADDR_LEN);
                blufi_env.conn_id = event->connect.conn_handle;
                blufi_env.notify_enabled = false;
                blufi_env.frag_size = blufi_calc_frag_size(ble_att_mtu(event->connect.conn_handle));
                blufi_env.recv_seq = blufi_env.send_seq = 0;
                blufi_env.sec_mode = 0x0;
                blufi_env.is_connected = true;
                btc_blufi_env_unlock();
#if !SOC_MPI_SUPPORTED
                blufi_rx_arm_link();
#endif

                btc_msg_t msg = {0};
                esp_blufi_cb_param_t param = {0};
                msg.sig = BTC_SIG_API_CB;
                msg.pid = BTC_PID_BLUFI;
                msg.act = ESP_BLUFI_EVENT_BLE_CONNECT;
                memcpy(param.connect.remote_bda, desc.peer_id_addr.val, ESP_BLUFI_BD_ADDR_LEN);
                param.connect.conn_id = event->connect.conn_handle;
                btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);
            }
            return 0;
        case BLE_GAP_EVENT_DISCONNECT: {
            btc_blufi_env_lock();
            bool active_disconnect = blufi_env.is_connected &&
                    event->disconnect.conn.conn_handle == blufi_env.conn_id;
            uint16_t active_conn_id = blufi_env.conn_id;
            bool active_session = blufi_env.is_connected;
            btc_blufi_env_unlock();
            if (!active_disconnect) {
                ESP_LOGW(TAG, "ignoring disconnect for non-active conn_handle=%d (active=%d, is_connected=%d)",
                         event->disconnect.conn.conn_handle, active_conn_id,
                         active_session);
                return 0;
            }

            btc_blufi_reset_session();
            btc_blufi_env_lock();
            memcpy(blufi_env.remote_bda,
                   event->disconnect.conn.peer_id_addr.val,
                   ESP_BLUFI_BD_ADDR_LEN);
            blufi_env.is_connected = false;
            blufi_env.conn_id = BLE_HS_CONN_HANDLE_NONE;
            blufi_env.notify_enabled = false;
            blufi_env.frag_size = BLUFI_FRAG_DATA_DEFAULT_LEN;
            blufi_env.recv_seq = blufi_env.send_seq = 0;
            blufi_env.sec_mode = 0x0;
            blufi_env.offset = 0;
            blufi_env.total_len = 0;
            bool enabled = blufi_env.enabled;
            btc_blufi_env_unlock();

            if (!enabled) {
                return 0;
            }

            btc_msg_t msg = {0};
            esp_blufi_cb_param_t param = {0};
            msg.sig = BTC_SIG_API_CB;
            msg.pid = BTC_PID_BLUFI;
            msg.act = ESP_BLUFI_EVENT_BLE_DISCONNECT;
            memcpy(param.disconnect.remote_bda,
                   event->disconnect.conn.peer_id_addr.val,
                   ESP_BLUFI_BD_ADDR_LEN);
            btc_transfer_context(&msg, &param, sizeof(esp_blufi_cb_param_t), NULL, NULL);
            return 0;
        }

        case BLE_GAP_EVENT_MTU:
            btc_blufi_env_lock();
            if (blufi_env.is_connected &&
                    event->mtu.conn_handle == blufi_env.conn_id &&
                    event->mtu.channel_id == BLE_L2CAP_CID_ATT) {
                blufi_env.frag_size = blufi_calc_frag_size(event->mtu.value);
            }
            btc_blufi_env_unlock();
            return 0;

        case BLE_GAP_EVENT_SUBSCRIBE:
            btc_blufi_env_lock();
            if (blufi_env.is_connected &&
                    event->subscribe.conn_handle == blufi_env.conn_id &&
                    event->subscribe.attr_handle == gatt_values[1].val_handle) {
                blufi_env.notify_enabled = (event->subscribe.cur_notify == 1);
            }
            btc_blufi_env_unlock();
            return 0;
        }
    }

    return 0;
}

#endif
