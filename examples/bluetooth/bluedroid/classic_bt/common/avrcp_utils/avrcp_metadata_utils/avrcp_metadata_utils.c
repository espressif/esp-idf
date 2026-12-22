/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "esp_log.h"
#include "esp_bt_main.h"
#include "esp_avrc_api.h"

#include "avrcp_metadata_utils.h"
#include "avrcp_utils_tags.h"
#include "avrcp_metadata_service.h"

/********************************
 * EXTERNAL FUNCTION DEFINITIONS
 *******************************/

void bt_avrc_md_ct_evt_hdl(uint16_t event, void *param)
{
    ESP_LOGD(BT_RC_CT_TAG, "%s event: %d", __func__, event);

    esp_avrc_ct_cb_param_t *rc = (esp_avrc_ct_cb_param_t *)(param);

    switch (event) {
    /* when connection state changed, this event comes */
    case ESP_AVRC_CT_CONNECTION_STATE_EVT: {
        uint8_t *bda = rc->conn_stat.remote_bda;
        ESP_LOGI(BT_RC_CT_TAG, "AVRC conn_state event: state %d, [%02x:%02x:%02x:%02x:%02x:%02x]",
                 rc->conn_stat.connected, bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);

        if (rc->conn_stat.connected) {
            /* get remote supported event_ids of peer AVRCP Target */
            avrc_metadata_srv_open(rc->conn_stat.conn_hdl);
        } else {
            /* clear peer notification capability record */
            avrc_metadata_srv_close(rc->conn_stat.conn_hdl);
        }
        break;
    }
    /* when metadata response, this event comes */
    case ESP_AVRC_CT_METADATA_RSP_EVT: {
        if (rc->meta_rsp.attr_text) {
            ESP_LOGI(BT_RC_CT_TAG, "AVRC metadata rsp: attribute id 0x%x, %s, conn_hdl %" PRIu16,
                     rc->meta_rsp.attr_id, rc->meta_rsp.attr_text, rc->meta_rsp.conn_hdl);
            /* save metadata to avrcp metadata service and then if there is a need to handle metadata,
            functions can be added in the avrcp metadata service for processing */
            avrc_metadata_srv_md_save((avrc_metadata_srv_param_t *)rc);
        } else {
            ESP_LOGE(BT_RC_CT_TAG, "AVRC metadata rsp: attr_text NULL");
        }
        break;
    }
    /* when notified, this event comes */
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "AVRC event notification: %d", rc->change_ntf.event_id);
        if (rc->change_ntf.event_id == ESP_AVRC_RN_TRACK_CHANGE) {
            /* request metadata from the peer that reported the track change */
            avrc_metadata_srv_md_req(rc->change_ntf.conn_hdl);
        }
        break;
    }
    /* when notification capability of peer device got, this event comes */
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT: {
        ESP_LOGI(BT_RC_CT_TAG, "remote rn_cap: count %d, bitmask 0x%x", rc->get_rn_caps_rsp.cap_count,
                 rc->get_rn_caps_rsp.evt_set.bits);
        /* request metadata from the peer that reported its notification capabilities */
        avrc_metadata_srv_md_req(rc->get_rn_caps_rsp.conn_hdl);
        break;
    }
    /* others */
    default:
        ESP_LOGE(BT_RC_CT_TAG, "%s unhandled event: %d", __func__, event);
        break;
    }
}
