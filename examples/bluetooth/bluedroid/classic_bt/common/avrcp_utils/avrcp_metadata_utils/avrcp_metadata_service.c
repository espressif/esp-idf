/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <inttypes.h>
#include <string.h>
#include <stdlib.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_avrc_api.h"
#include "avrcp_metadata_service.h"
#include "avrcp_common_utils.h"

/* tags*/
#define RC_MD_SRV_TAG  "RC_MD_SRV"

#ifdef CONFIG_BT_A2DP_SINK_MAX_CONN
#define AVRC_MD_MAX_PEER    CONFIG_BT_A2DP_SINK_MAX_CONN
#else
#define AVRC_MD_MAX_PEER    1
#endif

typedef struct {
    bool used;
    esp_avrc_conn_hdl_t conn_hdl;
    avrc_metadata_srv_param_t attr_title;
    avrc_metadata_srv_param_t attr_artist;
    avrc_metadata_srv_param_t attr_album;
    avrc_metadata_srv_param_t attr_genre;
} avrc_metadata_peer_t;

/*******************************
 * STATIC VARIABLE DEFINITIONS
 ******************************/

/* AVRCP metadata service control block */
static avrc_metadata_peer_t s_avrc_metadata_peers[AVRC_MD_MAX_PEER];

/********************************
 * STATIC FUNCTION DEFINITIONS
 *******************************/

static avrc_metadata_peer_t *avrc_metadata_srv_peer_find(esp_avrc_conn_hdl_t conn_hdl)
{
    for (int i = 0; i < AVRC_MD_MAX_PEER; i++) {
        if (s_avrc_metadata_peers[i].used &&
                s_avrc_metadata_peers[i].conn_hdl == conn_hdl) {
            return &s_avrc_metadata_peers[i];
        }
    }
    return NULL;
}

static avrc_metadata_peer_t *avrc_metadata_srv_peer_get(esp_avrc_conn_hdl_t conn_hdl)
{
    avrc_metadata_peer_t *p_peer = avrc_metadata_srv_peer_find(conn_hdl);

    if (p_peer) {
        return p_peer;
    }

    for (int i = 0; i < AVRC_MD_MAX_PEER; i++) {
        if (!s_avrc_metadata_peers[i].used) {
            s_avrc_metadata_peers[i].used = true;
            s_avrc_metadata_peers[i].conn_hdl = conn_hdl;
            return &s_avrc_metadata_peers[i];
        }
    }

    ESP_LOGW(RC_MD_SRV_TAG, "No metadata slot for conn_hdl %" PRIu16, conn_hdl);
    return NULL;
}

static void avrc_metadata_srv_free_peer(avrc_metadata_peer_t *p_peer)
{
    free(p_peer->attr_title.attr_text);
    free(p_peer->attr_artist.attr_text);
    free(p_peer->attr_album.attr_text);
    free(p_peer->attr_genre.attr_text);
    memset(p_peer, 0, sizeof(*p_peer));
}

static void avrc_metadata_srv_copy_metadata(avrc_metadata_srv_param_t *p_dest, avrc_metadata_srv_param_t *p_src)
{
    if (p_src->attr_length < 0) {
        ESP_LOGE(RC_MD_SRV_TAG, "Invalid attribute length: %d", p_src->attr_length);
        return;
    }
    p_dest->attr_id = p_src->attr_id;
    p_dest->attr_length = p_src->attr_length;

    if (p_dest->attr_text) {
        free(p_dest->attr_text);
        p_dest->attr_text = NULL;
    }

    p_dest->attr_text = (uint8_t *)malloc(p_dest->attr_length + 1);
    if (p_dest->attr_text == NULL) {
        ESP_LOGE(RC_MD_SRV_TAG, "Memory allocation failed.");
        return;
    }

    memcpy(p_dest->attr_text, p_src->attr_text, p_dest->attr_length);
    p_dest->attr_text[p_dest->attr_length] = 0;
}

/********************************
 * EXTERNAL FUNCTION DEFINITIONS
 *******************************/

void avrc_metadata_srv_open(esp_avrc_conn_hdl_t conn_hdl)
{
    avrc_metadata_peer_t *p_peer;

    if (conn_hdl == ESP_AVRC_INVALID_CONN_HDL) {
        return;
    }

    p_peer = avrc_metadata_srv_peer_find(conn_hdl);
    if (p_peer) {
        avrc_metadata_srv_free_peer(p_peer);
    }
    avrc_metadata_srv_peer_get(conn_hdl);
}

void avrc_metadata_srv_close(esp_avrc_conn_hdl_t conn_hdl)
{
    avrc_metadata_peer_t *p_peer = avrc_metadata_srv_peer_find(conn_hdl);

    if (p_peer) {
        avrc_metadata_srv_free_peer(p_peer);
    }
}

void avrc_metadata_srv_md_req(esp_avrc_conn_hdl_t conn_hdl)
{
    /* request metadata */
    uint8_t attr_mask = ESP_AVRC_MD_ATTR_TITLE |
                        ESP_AVRC_MD_ATTR_ARTIST |
                        ESP_AVRC_MD_ATTR_ALBUM |
                        ESP_AVRC_MD_ATTR_GENRE;

    /* The notification names the peer whose track changed. The cached handle is
     * whichever phone connected last, so it must not select the command target. */
    esp_avrc_ct_send_metadata_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(), attr_mask);
}

void avrc_metadata_srv_md_save(avrc_metadata_srv_param_t *param)
{
    avrc_metadata_peer_t *p_peer = avrc_metadata_srv_peer_find(param->conn_hdl);
    avrc_metadata_srv_param_t *rc = param;

    if (!p_peer) {
        ESP_LOGW(RC_MD_SRV_TAG, "Metadata response for unknown conn_hdl %" PRIu16,
                 param->conn_hdl);
        return;
    }

    switch (rc->attr_id) {
    case ESP_AVRC_MD_ATTR_TITLE: {
        avrc_metadata_srv_copy_metadata(&p_peer->attr_title, rc);
        break;
    }
    case ESP_AVRC_MD_ATTR_ARTIST: {
        avrc_metadata_srv_copy_metadata(&p_peer->attr_artist, rc);
        break;
    }
    case ESP_AVRC_MD_ATTR_ALBUM: {
        avrc_metadata_srv_copy_metadata(&p_peer->attr_album, rc);
        break;
    }
    case ESP_AVRC_MD_ATTR_GENRE: {
        avrc_metadata_srv_copy_metadata(&p_peer->attr_genre, rc);
        break;
    }

    default:
        ESP_LOGW(RC_MD_SRV_TAG, "%s unhandled attr_id: %d", __func__, rc->attr_id);
        break;
    }
}

void avrc_metadata_srv_md_free(esp_avrc_conn_hdl_t conn_hdl, uint8_t attr_id)
{
    avrc_metadata_peer_t *p_peer = avrc_metadata_srv_peer_find(conn_hdl);

    if (!p_peer) {
        return;
    }

    switch (attr_id) {
    case ESP_AVRC_MD_ATTR_TITLE: {
        if (p_peer->attr_title.attr_text) {
            free(p_peer->attr_title.attr_text);
            p_peer->attr_title.attr_text = NULL;
        }
        break;
    }
    case ESP_AVRC_MD_ATTR_ARTIST: {
        if (p_peer->attr_artist.attr_text) {
            free(p_peer->attr_artist.attr_text);
            p_peer->attr_artist.attr_text = NULL;
        }
        break;
    }
    case ESP_AVRC_MD_ATTR_ALBUM: {
        if (p_peer->attr_album.attr_text) {
            free(p_peer->attr_album.attr_text);
            p_peer->attr_album.attr_text = NULL;
        }
        break;
    }
    case ESP_AVRC_MD_ATTR_GENRE: {
        if (p_peer->attr_genre.attr_text) {
            free(p_peer->attr_genre.attr_text);
            p_peer->attr_genre.attr_text = NULL;
        }
        break;
    }

    default:
        ESP_LOGW(RC_MD_SRV_TAG, "%s unhandled attr_id: %d", __func__, attr_id);
        break;
    }
}
