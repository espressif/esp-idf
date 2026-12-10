/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef __AVRCP_METADATA_SERVICE_H__
#define __AVRCP_METADATA_SERVICE_H__

#include <stdint.h>
#include "esp_avrc_api.h"

typedef struct {
    uint8_t attr_id;               /*!< id of metadata attribute */
    uint8_t *attr_text;            /*!< attribute itself */
    int attr_length;               /*!< attribute character length */
    esp_avrc_conn_hdl_t conn_hdl;  /*!< AVRCP connection handle */
} avrc_metadata_srv_param_t;

/**
 * @brief  open AVRCP metadata service for one peer
 *
 * @param [in] conn_hdl  AVRCP connection handle of the peer
 */
void avrc_metadata_srv_open(esp_avrc_conn_hdl_t conn_hdl);

/**
 * @brief  close AVRCP metadata service for one peer
 *
 * @param [in] conn_hdl  AVRCP connection handle of the peer
 */
void avrc_metadata_srv_close(esp_avrc_conn_hdl_t conn_hdl);

/**
 * @brief  request AVRCP metadata from one peer
 *
 * @param [in] conn_hdl  AVRCP connection handle of the peer that should answer
 */
void avrc_metadata_srv_md_req(esp_avrc_conn_hdl_t conn_hdl);

/**
 * @brief  save AVRCP metadata response data from ESP_AVRC_CT_METADATA_RSP_EVT
 *
 * @param [in] param  AVRCP metadata response data
 */
void avrc_metadata_srv_md_save(avrc_metadata_srv_param_t *param);

/**
 * @brief  free AVRCP metadata response data from ESP_AVRC_CT_METADATA_RSP_EVT
 *
 * @param [in] conn_hdl  AVRCP connection handle of the peer
 * @param [in] attr_id  attribute id
 */
void avrc_metadata_srv_md_free(esp_avrc_conn_hdl_t conn_hdl, uint8_t attr_id);

#endif /* __AVRCP_METADATA_SERVICE_H__ */
