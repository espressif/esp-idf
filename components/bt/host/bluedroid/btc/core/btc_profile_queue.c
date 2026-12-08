/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "common/bt_target.h"
#include <string.h>
#include "esp_bt_main.h"
#include "common/bt_trace.h"
#include "common/bt_defs.h"
#include "btc/btc_profile_queue.h"
#include "osi/list.h"
#include "osi/allocator.h"

#if BTC_PRF_QUEUE_INCLUDED
/*******************************************************************************
**  Local type definitions
*******************************************************************************/
/*******************************************************************************
**  Static variables
*******************************************************************************/

static list_t *connect_queue;

static const size_t MAX_REASONABLE_REQUESTS = 10;

/*******************************************************************************
**  Queue helper functions
*******************************************************************************/

static void queue_int_add(connect_node_t *p_param)
{
    if (!connect_queue) {
        connect_queue = list_new(osi_free_func);
        assert(connect_queue != NULL);
    }

    for (const list_node_t *node = list_begin(connect_queue); node != list_end(connect_queue); node = list_next(node)) {
        connect_node_t *p_node = (connect_node_t *)list_node(node);

        /* One sink can be asked to connect to several sources under the same
         * UUID. Only the same peer is a duplicate. */
        if (p_node->uuid == p_param->uuid &&
                memcmp(&p_node->bda, &p_param->bda, sizeof(bt_bdaddr_t)) == 0) {
            BTC_TRACE_DEBUG("%s dropping duplicate connect request for uuid: %04x", __func__, p_param->uuid);
            return;
        }
    }

    /* This is a shared queue, and different peers can legitimately use the
     * same profile UUID. Do not abort the Bluetooth stack when it is full. */
    if (list_length(connect_queue) >= MAX_REASONABLE_REQUESTS) {
        BTC_TRACE_WARNING("%s dropping connect request because the queue is full, uuid: %04x",
                          __func__, p_param->uuid);
        return;
    }

    connect_node_t *p_node = osi_malloc(sizeof(connect_node_t));
    assert(p_node != NULL);
    memcpy(p_node, p_param, sizeof(connect_node_t));
    list_append(connect_queue, p_node);
}

static void queue_int_advance(void)
{
    if (connect_queue && !list_is_empty(connect_queue)) {
        list_remove(connect_queue, list_front(connect_queue));
    }
}

/* Remove every request for this UUID. A sink keeps one UUID for all of its
 * sources, so more than one node can match. */
static void queue_int_remove_uuid(uint16_t uuid)
{
    if (!connect_queue || list_is_empty(connect_queue)) {
        return;
    }

    /* list_remove() frees the node, so save the next one first. */
    for (list_node_t *node = list_begin(connect_queue); node != NULL; ) {
        list_node_t *next = list_next(node);
        connect_node_t *p_node = (connect_node_t *)list_node(node);

        if (p_node->uuid == uuid) {
            list_remove(connect_queue, p_node);
        }
        node = next;
    }
}

static void queue_int_advance_busy_connect(const connect_node_t *p_param)
{
    connect_node_t *p_head;

    if (!connect_queue || list_is_empty(connect_queue)) {
        return;
    }

    p_head = list_front(connect_queue);
    if (p_head->busy && p_head->uuid == p_param->uuid &&
            memcmp(&p_head->bda, &p_param->bda, sizeof(bt_bdaddr_t)) == 0) {
        list_remove(connect_queue, p_head);
    }
}

void btc_profile_queue_handler(btc_msg_t *msg)
{
    btc_prf_que_args_t *arg = (btc_prf_que_args_t *)(msg->arg);

    BTC_TRACE_DEBUG("%s act %d", __func__, msg->act);

    switch (msg->act) {
    case BTC_PRF_QUE_CONNECT:
        queue_int_add(&(arg->connect_node));
        break;

    case BTC_PRF_QUE_ADVANCE:
        queue_int_advance();
        break;

    case BTC_PRF_QUE_REMOVE_UUID:
        queue_int_remove_uuid(arg->uuid);
        break;

    case BTC_PRF_QUE_ADVANCE_BUSY_CONNECT:
        queue_int_advance_busy_connect(&arg->connect_node);
        break;
    }

    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) {
        btc_queue_connect_next();
    }
}

/*******************************************************************************
**
** Function         btc_queue_connect
**
** Description      Add a new connection to the queue and trigger the next
**                  scheduled connection. The request is posted to the BTC
**                  task, which owns the queue.
**
** Returns          bt_status_t from btc_transfer_context()
**
*******************************************************************************/
bt_status_t btc_queue_connect(uint16_t uuid, const bt_bdaddr_t *bda, btc_connect_cb_t connect_cb)
{
    btc_msg_t msg;
    btc_prf_que_args_t arg;

    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_PRF_QUE;
    msg.act = BTC_PRF_QUE_CONNECT;

    memset(&arg, 0, sizeof(btc_prf_que_args_t));
    memcpy(&arg.connect_node.bda, bda, sizeof(bt_bdaddr_t));
    arg.connect_node.uuid = uuid;
    arg.connect_node.connect_cb = connect_cb;

    return btc_transfer_context(&msg, &arg, sizeof(btc_prf_que_args_t), NULL, NULL);
}
/*******************************************************************************
**
** Function         btc_queue_advance
**
** Description      Clear the queue's busy status and advance to the next
**                  scheduled connection.
**
** Returns          void
**
*******************************************************************************/
void btc_queue_advance(void)
{
    btc_msg_t msg;

    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_PRF_QUE;
    msg.act = BTC_PRF_QUE_ADVANCE;

    btc_transfer_context(&msg, NULL, 0, NULL, NULL);
}

/*******************************************************************************
**
** Function         btc_queue_remove_uuid
**
** Description      Drop the pending connect request that matches `uuid`, if any.
**                  Other profiles in the queue are left untouched.
**
** Returns          void
**
*******************************************************************************/
void btc_queue_remove_uuid(uint16_t uuid)
{
    btc_msg_t msg;
    btc_prf_que_args_t arg;

    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_PRF_QUE;
    msg.act = BTC_PRF_QUE_REMOVE_UUID;

    memset(&arg, 0, sizeof(btc_prf_que_args_t));
    arg.uuid = uuid;

    btc_transfer_context(&msg, &arg, sizeof(btc_prf_que_args_t), NULL, NULL);
}

/*******************************************************************************
**
** Function         btc_queue_advance_busy_connect
**
** Description      Retire the queued connect only when it is the active head
**                  and belongs to the specified peer and profile.
**
** Returns          void
**
*******************************************************************************/
void btc_queue_advance_busy_connect(uint16_t uuid, const bt_bdaddr_t *bda)
{
    btc_msg_t msg;
    btc_prf_que_args_t arg;

    msg.sig = BTC_SIG_API_CALL;
    msg.pid = BTC_PID_PRF_QUE;
    msg.act = BTC_PRF_QUE_ADVANCE_BUSY_CONNECT;

    memset(&arg, 0, sizeof(btc_prf_que_args_t));
    memcpy(&arg.connect_node.bda, bda, sizeof(bt_bdaddr_t));
    arg.connect_node.uuid = uuid;

    btc_transfer_context(&msg, &arg, sizeof(btc_prf_que_args_t), NULL, NULL);
}

// This function dispatches the next pending connect request. It is called from
// stack_manager when the stack comes up.
bt_status_t btc_queue_connect_next(void)
{
    if (!connect_queue || list_is_empty(connect_queue)) {
        return BT_STATUS_FAIL;
    }

    connect_node_t *p_head = list_front(connect_queue);

    // If the queue is currently busy, we return success anyway,
    // since the connection has been queued...
    if (p_head->busy) {
        return BT_STATUS_SUCCESS;
    }

    p_head->busy = true;
    bt_status_t status = p_head->connect_cb(&p_head->bda, p_head->uuid);
    if (status != BT_STATUS_SUCCESS) {
        btc_queue_advance();
    }
    return status;
}


/*******************************************************************************
**
** Function         btc_queue_release
**
** Description      Free up all the queue nodes and set the queue head to NULL
**
** Returns          void
**
*******************************************************************************/
void btc_queue_release(void)
{
    list_free(connect_queue);
    connect_queue = NULL;
}

#endif /* if BTC_PRF_QUEUE_INCLUDED */
