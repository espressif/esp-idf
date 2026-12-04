/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef __AVRCP_COVER_ART_SERVICE_H__
#define __AVRCP_COVER_ART_SERVICE_H__

#include <stdint.h>
#include <stdbool.h>
#include "esp_avrc_api.h"
#include "esp_err.h"

/**
 * @brief  open AVRCP cover art service for a peer (LCD is opened on the first peer)
 */
void avrc_cover_art_srv_open(esp_avrc_conn_hdl_t conn_hdl, const uint8_t *remote_bda);

/**
 * @brief  close AVRCP cover art service for a peer (LCD is closed when the last peer leaves)
 */
void avrc_cover_art_srv_close(esp_avrc_conn_hdl_t conn_hdl);

/**
 * @brief  start the cover art connection to a peer
 *
 * @param [in] conn_hdl: AVRCP connection handle of the AVRCP peer
 * @param [in] mtu: maximum transmission unit
 */
void avrc_cover_art_srv_connect(esp_avrc_conn_hdl_t conn_hdl, uint16_t mtu);

/**
 * @brief  set AVRCP cover art image final, and then if image final is true, display the image
 *
 * A download that finishes after a newer track has already been reported is not
 * displayed; the latest image handle is fetched instead.
 *
 * @param [in] conn_hdl: AVRCP connection handle of the peer that sent the data
 * @param [in] final: true if image reception has been completed, false otherwise
 * @param [in] success: true if this chunk belongs to a successful GET
 */
void avrc_cover_art_srv_set_image_final(esp_avrc_conn_hdl_t conn_hdl, bool final, bool success);

/**
 * @brief  set AVRCP cover art connected
 *
 * @param [in] conn_hdl: AVRCP connection handle of the AVRCP peer
 * @param [in] connected: true if connected, false otherwise
 */
void avrc_cover_art_srv_set_connected(esp_avrc_conn_hdl_t conn_hdl, bool connected);

/**
 * @brief  request AVRCP cover art from a peer
 *
 * @param [in] conn_hdl: AVRCP connection handle of the AVRCP peer
 */
void avrc_cover_art_srv_ca_req(esp_avrc_conn_hdl_t conn_hdl);

/**
 * @brief  Show this peer's cover on the LCD. This selects the only peer whose
 *         later metadata may start or replace a download. It aborts assembling
 *         an in-flight get from another peer, then fetches the current track
 *         art (connects Cover Art first if that session is not up yet). A get
 *         that is already running for this peer is left intact; a newer handle
 *         is fetched when that download finishes.
 *
 * @param [in] conn_hdl: AVRCP connection handle of the peer that is being rendered
 */
void avrc_cover_art_srv_show_peer(esp_avrc_conn_hdl_t conn_hdl);

/**
 * @brief  Same as avrc_cover_art_srv_show_peer(), selected by Bluetooth address.
 *
 * The A2DP active-device event carries an A2DP handle. Cover Art peers are
 * keyed by the AVRCP handle, so the rendered phone is matched by address.
 */
void avrc_cover_art_srv_show_peer_bda(const uint8_t *remote_bda);

/**
 * @brief  Resolve a Cover Art peer's AVRCP handle to its Bluetooth address.
 *
 * @param [in]  conn_hdl: AVRCP connection handle of the peer
 * @param [out] remote_bda: buffer receiving the peer's Bluetooth address
 *
 * @return true if the peer is known, otherwise false
 */
bool avrc_cover_art_srv_get_peer_bda(esp_avrc_conn_hdl_t conn_hdl, esp_bd_addr_t remote_bda);

/**
 * @brief  Append one Cover Art chunk to the shared image buffer.
 *
 * Called from the AVRCP data callback, whose payload is invalid after return.
 * A mutex covers this append and every BtAppTask path that frees or reads the
 * same buffer. p_data is not used after this function returns.
 *
 * @param [in] conn_hdl: AVRCP connection handle of the peer that sent the data
 * @param [in] p_data: pointer to the cover art data
 * @param [in] data_len: length of the cover art data
 */
void avrc_cover_art_srv_save_image_data(esp_avrc_conn_hdl_t conn_hdl, uint8_t *p_data, uint16_t data_len);

/**
 * @brief  handle the cover art update when metadata response. A response from a
 *         peer other than the one selected by avrc_cover_art_srv_show_peer() is
 *         ignored while a selection is active.
 *
 * @param [in] conn_hdl: AVRCP connection handle of the AVRCP peer
 * @param [in] image_handle: pointer to the image handle
 * @param [in] len: length of the image handle
 */
void avrc_cover_art_srv_ct_metadata_update(esp_avrc_conn_hdl_t conn_hdl, uint8_t *image_handle, int len);

#endif /* __AVRCP_COVER_ART_SERVICE_H__ */
