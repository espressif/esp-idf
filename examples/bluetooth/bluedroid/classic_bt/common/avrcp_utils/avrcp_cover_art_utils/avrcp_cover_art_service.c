/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "sdkconfig.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "jpeg_decoder.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "avrcp_common_utils.h"
#include "avrcp_cover_art_service.h"

/* tags*/
#define RC_CA_SRV_TAG  "RC_CA_SRV"

//Define the height and width of the jpeg file. Make sure this matches the actual jpeg
//dimensions.
#define IMAGE_W 200
#define IMAGE_H 200

// Using SPI2 in the example, as it also supports octal modes on some targets
#define LCD_HOST       SPI2_HOST
// To speed up transfers, every SPI transfer sends a bunch of lines. This define specifies how many.
// More means more memory use, but less overhead for setting up / finishing transfers. Make sure 240
// is dividable by this.
#define PARALLEL_LINES CONFIG_EXAMPLE_LCD_FLUSH_PARALLEL_LINES

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//////////////////// Please update the following configuration according to your LCD spec //////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
#define EXAMPLE_LCD_PIXEL_CLOCK_HZ (20 * 1000 * 1000)
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL  0
#define EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL
#define EXAMPLE_PIN_NUM_DATA0          23  /*!< for 1-line SPI, this also referred as MOSI */
#define EXAMPLE_PIN_NUM_PCLK           19
#define EXAMPLE_PIN_NUM_CS             22
#define EXAMPLE_PIN_NUM_DC             21
#define EXAMPLE_PIN_NUM_RST            18
#define EXAMPLE_PIN_NUM_BK_LIGHT       5

// The pixel number in horizontal and vertical
#define EXAMPLE_LCD_H_RES              200
#define EXAMPLE_LCD_V_RES              200
// Bit number used to represent command and parameter
#define EXAMPLE_LCD_CMD_BITS           8
#define EXAMPLE_LCD_PARAM_BITS         8

#ifdef CONFIG_BT_A2DP_SINK_MAX_CONN
#define AVRC_CA_MAX_PEER    CONFIG_BT_A2DP_SINK_MAX_CONN
#else
#define AVRC_CA_MAX_PEER    1
#endif

/**
 * @brief Per-peer Cover Art session
 */
typedef struct {
    bool used;
    esp_avrc_conn_hdl_t conn_hdl;
    esp_bd_addr_t bda;
    bool ca_connected;
    bool ca_connecting;
    bool obex_busy;                          /* One GET is outstanding on this BIP session */
    bool accept_body;                        /* Append that gets body to the LCD buffer */
    uint8_t image_hdl_old[ESP_AVRC_CA_IMAGE_HANDLE_LEN];
    uint8_t image_hdl_pending[ESP_AVRC_CA_IMAGE_HANDLE_LEN]; /* Newest handle seen while a GET is in flight */
    bool image_pending;
} avrc_ca_peer_t;

/**
 * @brief AVRCP cover art service control block structure
 */
typedef struct {
    int open_count;                          /* Number of AVRCP peers using the LCD */
    avrc_ca_peer_t peers[AVRC_CA_MAX_PEER];
    esp_avrc_conn_hdl_t display_hdl;          /* Peer currently allowed to update the LCD */
    esp_avrc_conn_hdl_t getting_hdl;          /* Peer whose image is being assembled */
    uint32_t image_size;                     /* Size of the image data in bytes */
    uint8_t *image_data;                     /* Pointer to the image data buffer */
    uint16_t *pixels;                        /* Pointer to decoded pixel data */
    esp_lcd_panel_io_handle_t io_handle;     /* LCD panel IO handle */
    esp_lcd_panel_handle_t panel_handle;     /* LCD panel handle */
} avrc_cover_art_srv_cb_t;

/*******************************
 * STATIC FUNCTION DECLARATIONS
 ******************************/

/* find / allocate a peer slot */
static avrc_ca_peer_t *avrc_cover_art_srv_peer_find(esp_avrc_conn_hdl_t conn_hdl);
static avrc_ca_peer_t *avrc_cover_art_srv_peer_get(esp_avrc_conn_hdl_t conn_hdl);
static void avrc_cover_art_srv_peer_clear(avrc_ca_peer_t *p_peer);
/* start a linked-thumbnail GET; returns false if the request was not sent */
static bool avrc_cover_art_srv_start_thumbnail(avrc_ca_peer_t *p_peer, esp_avrc_conn_hdl_t conn_hdl,
                                               const uint8_t *image_handle);
/* Caller holds the image lock. Drops it before decode, display, and the next GET. */
static void avrc_cover_art_srv_complete_get(avrc_ca_peer_t *p_peer, esp_avrc_conn_hdl_t conn_hdl, bool display);
/* free image data; caller holds the image lock */
static void avrc_cover_art_srv_free_image_data(void);
static bool avrc_cover_art_srv_image_lock(void);
static void avrc_cover_art_srv_image_unlock(void);
/* initialize display (currently supports LCD only) */
static void avrc_cover_art_srv_init_display(void);
/* deinitialize display (currently supports LCD only) */
static void avrc_cover_art_srv_deinit_display(void);
/* free pixels */
static void avrc_cover_art_srv_free_pixels(void);
/* decode a JPEG that is no longer reachable from the shared image buffer */
static esp_err_t avrc_cover_art_srv_decode_image(const uint8_t *image, uint32_t image_size);
/* display image */
static void avrc_cover_art_srv_display_image(void);

/*******************************
 * STATIC VARIABLE DEFINITIONS
 ******************************/

/* avrcp cover art service control block */
static avrc_cover_art_srv_cb_t s_avrc_cover_art_srv_cb;
/* Serializes the BT callback appending image_data with BtAppTask freeing it. */
static SemaphoreHandle_t s_image_lock;

/********************************
 * STATIC FUNCTION DEFINITIONS
 *******************************/

static bool avrc_cover_art_srv_image_lock(void)
{
    if (s_image_lock == NULL) {
        /* Created on BtAppTask before a GET starts. Later data callbacks only take it. */
        s_image_lock = xSemaphoreCreateMutex();
        if (s_image_lock == NULL) {
            ESP_LOGE(RC_CA_SRV_TAG, "cover art image lock create failed");
            return false;
        }
    }
    xSemaphoreTake(s_image_lock, portMAX_DELAY);
    return true;
}

static void avrc_cover_art_srv_image_unlock(void)
{
    if (s_image_lock != NULL) {
        xSemaphoreGive(s_image_lock);
    }
}

static avrc_ca_peer_t *avrc_cover_art_srv_peer_find(esp_avrc_conn_hdl_t conn_hdl)
{
    if (conn_hdl == ESP_AVRC_INVALID_CONN_HDL) {
        return NULL;
    }
    for (int i = 0; i < AVRC_CA_MAX_PEER; i++) {
        if (s_avrc_cover_art_srv_cb.peers[i].used &&
                s_avrc_cover_art_srv_cb.peers[i].conn_hdl == conn_hdl) {
            return &s_avrc_cover_art_srv_cb.peers[i];
        }
    }
    return NULL;
}

static avrc_ca_peer_t *avrc_cover_art_srv_peer_get(esp_avrc_conn_hdl_t conn_hdl)
{
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_find(conn_hdl);

    if (p_peer != NULL || conn_hdl == ESP_AVRC_INVALID_CONN_HDL) {
        return p_peer;
    }
    for (int i = 0; i < AVRC_CA_MAX_PEER; i++) {
        if (!s_avrc_cover_art_srv_cb.peers[i].used) {
            memset(&s_avrc_cover_art_srv_cb.peers[i], 0, sizeof(avrc_ca_peer_t));
            s_avrc_cover_art_srv_cb.peers[i].used = true;
            s_avrc_cover_art_srv_cb.peers[i].conn_hdl = conn_hdl;
            return &s_avrc_cover_art_srv_cb.peers[i];
        }
    }
    return NULL;
}

/* Caller holds the image lock. */
static void avrc_cover_art_srv_peer_clear(avrc_ca_peer_t *p_peer)
{
    if (p_peer == NULL) {
        return;
    }
    if (p_peer->conn_hdl == s_avrc_cover_art_srv_cb.display_hdl) {
        s_avrc_cover_art_srv_cb.display_hdl = ESP_AVRC_INVALID_CONN_HDL;
    }
    if (p_peer->conn_hdl == s_avrc_cover_art_srv_cb.getting_hdl) {
        avrc_cover_art_srv_free_image_data();
        s_avrc_cover_art_srv_cb.getting_hdl = ESP_AVRC_INVALID_CONN_HDL;
    }
    memset(p_peer, 0, sizeof(*p_peer));
}

static bool avrc_cover_art_srv_start_thumbnail(avrc_ca_peer_t *p_peer, esp_avrc_conn_hdl_t conn_hdl,
                                               const uint8_t *image_handle)
{
    esp_err_t err;
    uint8_t handle[ESP_AVRC_CA_IMAGE_HANDLE_LEN];

    /* The GET API copies the handle before returning. */
    memcpy(handle, image_handle, sizeof(handle));
    if (!avrc_cover_art_srv_image_lock()) {
        return false;
    }
    /* This BIP session already has a GET. The caller keeps the new handle in
     * image_hdl_pending and starts it from the current gets final event. */
    if (!p_peer->used || p_peer->conn_hdl != conn_hdl || p_peer->obex_busy) {
        avrc_cover_art_srv_image_unlock();
        return false;
    }
    /* Stop appending another peer's body. Its GET stays outstanding. */
    for (int i = 0; i < AVRC_CA_MAX_PEER; i++) {
        avrc_ca_peer_t *p_other = &s_avrc_cover_art_srv_cb.peers[i];
        if (p_other != p_peer && p_other->used) {
            p_other->accept_body = false;
        }
    }
    avrc_cover_art_srv_free_image_data();
    memcpy(p_peer->image_hdl_old, handle, sizeof(handle));
    p_peer->image_pending = false;
    p_peer->obex_busy = true;
    p_peer->accept_body = true;
    s_avrc_cover_art_srv_cb.getting_hdl = conn_hdl;
    avrc_cover_art_srv_image_unlock();

    err = esp_avrc_ct_cover_art_get_linked_thumbnail_by_handle(conn_hdl, handle);
    if (err == ESP_OK) {
        return true;
    }
    ESP_LOGW(RC_CA_SRV_TAG, "cover art thumbnail request failed: %s", esp_err_to_name(err));
    if (!avrc_cover_art_srv_image_lock()) {
        return false;
    }
    if (p_peer->used && p_peer->conn_hdl == conn_hdl) {
        p_peer->obex_busy = false;
        p_peer->accept_body = false;
        memset(p_peer->image_hdl_old, 0, sizeof(p_peer->image_hdl_old));
        if (s_avrc_cover_art_srv_cb.getting_hdl == conn_hdl) {
            s_avrc_cover_art_srv_cb.getting_hdl = ESP_AVRC_INVALID_CONN_HDL;
        }
    }
    avrc_cover_art_srv_image_unlock();
    return false;
}

static void avrc_cover_art_srv_complete_get(avrc_ca_peer_t *p_peer, esp_avrc_conn_hdl_t conn_hdl, bool display)
{
    uint8_t pending[ESP_AVRC_CA_IMAGE_HANDLE_LEN];
    bool has_pending = p_peer->image_pending;
    /* The shared buffer is appending for getting_hdl only. Another peer's GET
     * can still be outstanding on its own BIP session when this one completes.
     * Record ownership before getting_hdl is cleared below. */
    bool owns_body = (s_avrc_cover_art_srv_cb.getting_hdl == conn_hdl);
    uint8_t *jpeg = NULL;
    uint32_t jpeg_size = 0;

    if (has_pending) {
        memcpy(pending, p_peer->image_hdl_pending, sizeof(pending));
    }
    /* show_peer() may have selected another source while this body was arriving. */
    if (s_avrc_cover_art_srv_cb.display_hdl != ESP_AVRC_INVALID_CONN_HDL &&
            s_avrc_cover_art_srv_cb.display_hdl != conn_hdl) {
        display = false;
        has_pending = false;
    }
    /* The body was discarded after a source switch. A pending handle still
     * belongs to this phone when it is the one being shown. */
    if (!p_peer->accept_body) {
        display = false;
    }

    /* Take the buffer out of the shared pointer before decoding. JPEG decode
     * runs without the lock, and a data callback must not realloc it then. */
    if (display && !has_pending && owns_body) {
        jpeg = s_avrc_cover_art_srv_cb.image_data;
        jpeg_size = s_avrc_cover_art_srv_cb.image_size;
        s_avrc_cover_art_srv_cb.image_data = NULL;
        s_avrc_cover_art_srv_cb.image_size = 0;
    } else if (has_pending) {
        ESP_LOGI(RC_CA_SRV_TAG, "Cover art changed while downloading, fetch the latest image");
    }

    p_peer->obex_busy = false;
    p_peer->accept_body = false;
    p_peer->image_pending = false;
    if (s_avrc_cover_art_srv_cb.getting_hdl == conn_hdl) {
        s_avrc_cover_art_srv_cb.getting_hdl = ESP_AVRC_INVALID_CONN_HDL;
    }

    if (!has_pending && !display) {
        /* The body was not kept, so the same handle must be allowed to start again. */
        memset(p_peer->image_hdl_old, 0, sizeof(p_peer->image_hdl_old));
        /* Drop the buffer only while this GET owns it. When another peer owns
         * it, that body belongs to the peer being assembled now. INVALID means
         * no GET is appending and the buffer is stale. */
        if (owns_body || s_avrc_cover_art_srv_cb.getting_hdl == ESP_AVRC_INVALID_CONN_HDL) {
            avrc_cover_art_srv_free_image_data();
        }
    }
    avrc_cover_art_srv_image_unlock();

    if (jpeg != NULL) {
        if (avrc_cover_art_srv_decode_image(jpeg, jpeg_size) == ESP_OK) {
            avrc_cover_art_srv_display_image();
        }
        free(jpeg);
    }
    if (has_pending) {
        avrc_cover_art_srv_start_thumbnail(p_peer, conn_hdl, pending);
    }
}

static void avrc_cover_art_srv_free_image_data(void)
{
    if (s_avrc_cover_art_srv_cb.image_data) {
        free(s_avrc_cover_art_srv_cb.image_data);
        s_avrc_cover_art_srv_cb.image_data = NULL;
    }
    s_avrc_cover_art_srv_cb.image_size = 0;
}

static void avrc_cover_art_srv_init_display(void)
{
    gpio_config_t bk_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_BK_LIGHT
    };
    /* Initialize the GPIO of backlight */
    ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

    spi_bus_config_t buscfg = {
        .sclk_io_num = EXAMPLE_PIN_NUM_PCLK,
        .mosi_io_num = EXAMPLE_PIN_NUM_DATA0,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = PARALLEL_LINES * EXAMPLE_LCD_H_RES * 2 + 8
    };
    /* Initialize the SPI bus */
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = EXAMPLE_PIN_NUM_DC,
        .cs_gpio_num = EXAMPLE_PIN_NUM_CS,
        .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = EXAMPLE_LCD_CMD_BITS,
        .lcd_param_bits = EXAMPLE_LCD_PARAM_BITS,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    /* Attach the LCD to the SPI bus */
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &s_avrc_cover_art_srv_cb.io_handle));

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = EXAMPLE_PIN_NUM_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    /* Initialize the LCD configuration */
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_avrc_cover_art_srv_cb.io_handle, &panel_config, &s_avrc_cover_art_srv_cb.panel_handle));

    /* Turn off backlight to avoid unpredictable display on the LCD screen while initializing
     * the LCD panel driver. (Different LCD screens may need different levels) */
    ESP_ERROR_CHECK(gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL));

    /* Reset the display */
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_avrc_cover_art_srv_cb.panel_handle));

    /* Initialize LCD panel */
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_avrc_cover_art_srv_cb.panel_handle));

    /* Turn on the screen */
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_avrc_cover_art_srv_cb.panel_handle, true));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_avrc_cover_art_srv_cb.panel_handle, true));

    /* Swap x and y axis (Different LCD screens may need different options) */
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_avrc_cover_art_srv_cb.panel_handle, true));

    /* Turn on backlight (Different LCD screens may need different levels) */
    ESP_ERROR_CHECK(gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL));
}

static void avrc_cover_art_srv_deinit_display(void)
{
    /* Check if initialized by looking at handles */
    if (s_avrc_cover_art_srv_cb.panel_handle == NULL && s_avrc_cover_art_srv_cb.io_handle == NULL) {
        return;
    }

    /* Turn off backlight first */
    ESP_ERROR_CHECK(gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL));

    /* Turn off the display */
    if (s_avrc_cover_art_srv_cb.panel_handle) {
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_avrc_cover_art_srv_cb.panel_handle, false));
        /* Delete the LCD panel */
        ESP_ERROR_CHECK(esp_lcd_panel_del(s_avrc_cover_art_srv_cb.panel_handle));
        s_avrc_cover_art_srv_cb.panel_handle = NULL;
    }

    /* Delete the LCD panel IO */
    if (s_avrc_cover_art_srv_cb.io_handle) {
        ESP_ERROR_CHECK(esp_lcd_panel_io_del(s_avrc_cover_art_srv_cb.io_handle));
        s_avrc_cover_art_srv_cb.io_handle = NULL;
    }

    /* Free the SPI bus */
    ESP_ERROR_CHECK(spi_bus_free(LCD_HOST));

    /* Reset backlight GPIO */
    ESP_ERROR_CHECK(gpio_reset_pin(EXAMPLE_PIN_NUM_BK_LIGHT));
}

static void avrc_cover_art_srv_free_pixels(void)
{
    if (s_avrc_cover_art_srv_cb.pixels) {
        free(s_avrc_cover_art_srv_cb.pixels);
        s_avrc_cover_art_srv_cb.pixels = NULL;
    }
}

static esp_err_t avrc_cover_art_srv_decode_image(const uint8_t *image, uint32_t image_size)
{
    esp_err_t ret = ESP_OK;

    if (image == NULL || image_size == 0) {
        return ESP_FAIL;
    }

    avrc_cover_art_srv_free_pixels();

    /* Allocate pixel memory. Each line is an array of IMAGE_W 16-bit pixels; the `s_avrc_cover_art_srv_cb.pixels` array itself contains pointers to these lines. */
    s_avrc_cover_art_srv_cb.pixels = calloc(IMAGE_H * IMAGE_W, sizeof(uint16_t));

    ESP_GOTO_ON_FALSE(s_avrc_cover_art_srv_cb.pixels, ESP_ERR_NO_MEM, err, RC_CA_SRV_TAG, "Error allocating memory for lines");

    /* JPEG decode config */
    esp_jpeg_image_cfg_t jpeg_cfg = {
        .indata = (uint8_t *)image,
        .indata_size = image_size,
        .outbuf = (uint8_t*)(s_avrc_cover_art_srv_cb.pixels),
        .outbuf_size = IMAGE_W * IMAGE_H * sizeof(uint16_t),
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags = {
            .swap_color_bytes = 1,
        }
    };

    /* JPEG decode */
    esp_jpeg_image_output_t outimg = {0};
    ret = esp_jpeg_decode(&jpeg_cfg, &outimg);
    if (ret != ESP_OK) {
        ESP_LOGE(RC_CA_SRV_TAG, "JPEG decode failed: %s", esp_err_to_name(ret));
        avrc_cover_art_srv_free_pixels();
        return ret;
    }

    ESP_LOGI(RC_CA_SRV_TAG, "JPEG image decoded! Size of the decoded image is: %dpx x %dpx.", outimg.width, outimg.height);

    return ret;
err:
    /* Something went wrong! Exit cleanly, de-allocating everything we allocated. */
    avrc_cover_art_srv_free_pixels();
    return ret;
}

static void avrc_cover_art_srv_display_image(void)
{
    if (s_avrc_cover_art_srv_cb.panel_handle && s_avrc_cover_art_srv_cb.pixels) {
        esp_lcd_panel_draw_bitmap(s_avrc_cover_art_srv_cb.panel_handle, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, s_avrc_cover_art_srv_cb.pixels);
    }
}

/********************************
 * EXTERNAL FUNCTION DEFINITIONS
 *******************************/

void avrc_cover_art_srv_open(esp_avrc_conn_hdl_t conn_hdl, const uint8_t *remote_bda)
{
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    /* The disconnect of the previous session may have been reported without a
     * connection handle, start this one from a clean slot. */
    avrc_cover_art_srv_peer_clear(avrc_cover_art_srv_peer_find(conn_hdl));
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_get(conn_hdl);
    if (p_peer == NULL && conn_hdl != ESP_AVRC_INVALID_CONN_HDL) {
        avrc_cover_art_srv_image_unlock();
        ESP_LOGW(RC_CA_SRV_TAG, "no free Cover Art peer slot");
        return;
    }
    if (p_peer != NULL && remote_bda != NULL) {
        memcpy(p_peer->bda, remote_bda, sizeof(esp_bd_addr_t));
    }
    if (s_avrc_cover_art_srv_cb.open_count == 0) {
        avrc_cover_art_srv_image_unlock();
        avrc_cover_art_srv_init_display();
        if (!avrc_cover_art_srv_image_lock()) {
            return;
        }
    }
    s_avrc_cover_art_srv_cb.open_count++;
    avrc_cover_art_srv_image_unlock();
}

void avrc_cover_art_srv_close(esp_avrc_conn_hdl_t conn_hdl)
{
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    avrc_cover_art_srv_peer_clear(avrc_cover_art_srv_peer_find(conn_hdl));
    if (s_avrc_cover_art_srv_cb.open_count == 0) {
        avrc_cover_art_srv_image_unlock();
        return;
    }
    s_avrc_cover_art_srv_cb.open_count--;
    if (s_avrc_cover_art_srv_cb.open_count > 0) {
        avrc_cover_art_srv_image_unlock();
        return;
    }
    avrc_cover_art_srv_image_unlock();
    avrc_cover_art_srv_deinit_display();
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    avrc_cover_art_srv_free_image_data();
    avrc_cover_art_srv_free_pixels();
    memset(&s_avrc_cover_art_srv_cb, 0, sizeof(avrc_cover_art_srv_cb_t));
    avrc_cover_art_srv_image_unlock();
}

void avrc_cover_art_srv_connect(esp_avrc_conn_hdl_t conn_hdl, uint16_t mtu)
{
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_get(conn_hdl);
    esp_err_t err;

    if (p_peer == NULL) {
        ESP_LOGW(RC_CA_SRV_TAG, "no Cover Art peer for connect");
        return;
    }
    if (p_peer->ca_connected || p_peer->ca_connecting) {
        return;
    }

    ESP_LOGW(RC_CA_SRV_TAG, "Start cover art connection...");
    err = esp_avrc_ct_cover_art_connect_by_handle(conn_hdl, mtu);
    if (err != ESP_OK) {
        ESP_LOGW(RC_CA_SRV_TAG, "cover art connect failed: %s", esp_err_to_name(err));
        return;
    }
    p_peer->ca_connecting = true;
}

void avrc_cover_art_srv_set_image_final(esp_avrc_conn_hdl_t conn_hdl, bool final, bool success)
{
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_find(conn_hdl);

    if (p_peer == NULL || !p_peer->obex_busy) {
        avrc_cover_art_srv_image_unlock();
        return;
    }
    if (!success) {
        ESP_LOGW(RC_CA_SRV_TAG, "Cover art download failed");
        avrc_cover_art_srv_complete_get(p_peer, conn_hdl, false);
        return;
    }
    if (final) {
        if (s_avrc_cover_art_srv_cb.getting_hdl == conn_hdl) {
            ESP_LOGI(RC_CA_SRV_TAG, "Cover Art Client final data event, image size: %lu bytes",
                     s_avrc_cover_art_srv_cb.image_size);
        }
        avrc_cover_art_srv_complete_get(p_peer, conn_hdl, true);
        return;
    }
    avrc_cover_art_srv_image_unlock();
}

void avrc_cover_art_srv_set_connected(esp_avrc_conn_hdl_t conn_hdl, bool connected)
{
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    avrc_ca_peer_t *p_peer = connected ? avrc_cover_art_srv_peer_get(conn_hdl)
                                       : avrc_cover_art_srv_peer_find(conn_hdl);

    if (p_peer == NULL) {
        avrc_cover_art_srv_image_unlock();
        return;
    }
    p_peer->ca_connected = connected;
    p_peer->ca_connecting = false;
    if (!connected && p_peer->obex_busy) {
        p_peer->obex_busy = false;
        p_peer->accept_body = false;
        p_peer->image_pending = false;
        if (s_avrc_cover_art_srv_cb.getting_hdl == conn_hdl) {
            avrc_cover_art_srv_free_image_data();
            s_avrc_cover_art_srv_cb.getting_hdl = ESP_AVRC_INVALID_CONN_HDL;
        }
    }
    avrc_cover_art_srv_image_unlock();
}

void avrc_cover_art_srv_ca_req(esp_avrc_conn_hdl_t conn_hdl)
{
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_get(conn_hdl);

    if (p_peer == NULL) {
        return;
    }
    if (!p_peer->ca_connected) {
        avrc_cover_art_srv_connect(conn_hdl, ESP_AVRC_CA_MTU_MAX);
        return;
    }

    uint8_t attr_mask = ESP_AVRC_MD_ATTR_COVER_ART;
    esp_avrc_ct_send_metadata_cmd_by_handle(conn_hdl, bt_avrc_common_alloc_tl(), attr_mask);
}

void avrc_cover_art_srv_show_peer(esp_avrc_conn_hdl_t conn_hdl)
{
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_get(conn_hdl);

    if (p_peer == NULL) {
        avrc_cover_art_srv_image_unlock();
        ESP_LOGW(RC_CA_SRV_TAG, "no Cover Art peer to show");
        return;
    }
    /* Metadata from every connected phone can arrive. Only this selection may
     * replace the image; show_peer() is what changes the selection. */
    s_avrc_cover_art_srv_cb.display_hdl = conn_hdl;
    /* Another phone's GET cannot be cancelled. Stop storing its body, and drop
     * a handle queued for a phone that is no longer on screen. */
    for (int i = 0; i < AVRC_CA_MAX_PEER; i++) {
        if (s_avrc_cover_art_srv_cb.peers[i].used &&
                &s_avrc_cover_art_srv_cb.peers[i] != p_peer) {
            s_avrc_cover_art_srv_cb.peers[i].accept_body = false;
            s_avrc_cover_art_srv_cb.peers[i].image_pending = false;
        }
    }
    if (s_avrc_cover_art_srv_cb.getting_hdl != conn_hdl) {
        avrc_cover_art_srv_free_image_data();
        s_avrc_cover_art_srv_cb.getting_hdl = ESP_AVRC_INVALID_CONN_HDL;
    }
    /* This phone's GET is still on the air. Leave obex_busy set so metadata
     * queues the newest handle instead of starting a GET the stack will drop. */
    if (p_peer->obex_busy) {
        if (s_avrc_cover_art_srv_cb.getting_hdl != conn_hdl) {
            p_peer->accept_body = false;
        }
        avrc_cover_art_srv_image_unlock();
        avrc_cover_art_srv_ca_req(conn_hdl);
        return;
    }
    memset(p_peer->image_hdl_old, 0, sizeof(p_peer->image_hdl_old));
    p_peer->image_pending = false;
    p_peer->accept_body = false;
    avrc_cover_art_srv_image_unlock();
    avrc_cover_art_srv_ca_req(conn_hdl);
}

void avrc_cover_art_srv_show_peer_bda(const uint8_t *remote_bda)
{
    esp_avrc_conn_hdl_t conn_hdl = ESP_AVRC_INVALID_CONN_HDL;

    if (remote_bda == NULL || !avrc_cover_art_srv_image_lock()) {
        return;
    }
    for (int i = 0; i < AVRC_CA_MAX_PEER; i++) {
        if (s_avrc_cover_art_srv_cb.peers[i].used &&
                memcmp(s_avrc_cover_art_srv_cb.peers[i].bda, remote_bda, sizeof(esp_bd_addr_t)) == 0) {
            conn_hdl = s_avrc_cover_art_srv_cb.peers[i].conn_hdl;
            break;
        }
    }
    avrc_cover_art_srv_image_unlock();
    if (conn_hdl != ESP_AVRC_INVALID_CONN_HDL) {
        avrc_cover_art_srv_show_peer(conn_hdl);
    }
}

bool avrc_cover_art_srv_get_peer_bda(esp_avrc_conn_hdl_t conn_hdl, esp_bd_addr_t remote_bda)
{
    bool found = false;

    if (remote_bda == NULL || !avrc_cover_art_srv_image_lock()) {
        return false;
    }
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_find(conn_hdl);
    if (p_peer != NULL) {
        memcpy(remote_bda, p_peer->bda, sizeof(esp_bd_addr_t));
        found = true;
    }
    avrc_cover_art_srv_image_unlock();
    return found;
}

void avrc_cover_art_srv_save_image_data(esp_avrc_conn_hdl_t conn_hdl, uint8_t *p_data, uint16_t data_len)
{
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_find(conn_hdl);

    if (p_peer == NULL || !p_peer->obex_busy || !p_peer->accept_body ||
            s_avrc_cover_art_srv_cb.getting_hdl != conn_hdl) {
        avrc_cover_art_srv_image_unlock();
        return;
    }
    if (s_avrc_cover_art_srv_cb.image_size > UINT32_MAX - data_len) {
        ESP_LOGE(RC_CA_SRV_TAG, "Image size overflow");
        avrc_cover_art_srv_free_image_data();
        avrc_cover_art_srv_image_unlock();
        return;
    }
    s_avrc_cover_art_srv_cb.image_size += data_len;

    uint8_t *p_buf = (uint8_t *)realloc(s_avrc_cover_art_srv_cb.image_data, s_avrc_cover_art_srv_cb.image_size * sizeof(uint8_t));
    if (!p_buf) {
        ESP_LOGE(RC_CA_SRV_TAG, "%s: The memory allocation of Cover art image data failed", __func__);
        avrc_cover_art_srv_free_image_data();
        avrc_cover_art_srv_image_unlock();
        return;
    }
    s_avrc_cover_art_srv_cb.image_data = p_buf;
    memcpy(s_avrc_cover_art_srv_cb.image_data + s_avrc_cover_art_srv_cb.image_size - data_len, p_data, data_len);
    avrc_cover_art_srv_image_unlock();
}

void avrc_cover_art_srv_ct_metadata_update(esp_avrc_conn_hdl_t conn_hdl, uint8_t *image_handle, int len)
{
    if (!avrc_cover_art_srv_image_lock()) {
        return;
    }
    avrc_ca_peer_t *p_peer = avrc_cover_art_srv_peer_find(conn_hdl);

    if (p_peer == NULL || !p_peer->ca_connected || image_handle == NULL ||
            len != ESP_AVRC_CA_IMAGE_HANDLE_LEN) {
        avrc_cover_art_srv_image_unlock();
        return;
    }
    /* A phone that is connected but not being rendered still answers the Cover
     * Art metadata request. Ignore it: cancelling the rendered peer's GET here
     * would discard that download and then draw this phone's thumbnail. */
    if (s_avrc_cover_art_srv_cb.display_hdl != ESP_AVRC_INVALID_CONN_HDL &&
            s_avrc_cover_art_srv_cb.display_hdl != conn_hdl) {
        avrc_cover_art_srv_image_unlock();
        return;
    }
    /* One OBEX GET per connection. Remember the newest handle and request it
     * when the body that is already on the air completes. A source switch
     * clears accept_body but leaves obex_busy set, so the same image handle
     * still needs a complete GET after the discarded body finishes. */
    if (p_peer->obex_busy) {
        if (p_peer->accept_body &&
                memcmp(p_peer->image_hdl_old, image_handle, ESP_AVRC_CA_IMAGE_HANDLE_LEN) == 0) {
            p_peer->image_pending = false;
        } else {
            memcpy(p_peer->image_hdl_pending, image_handle, ESP_AVRC_CA_IMAGE_HANDLE_LEN);
            p_peer->image_pending = true;
        }
        avrc_cover_art_srv_image_unlock();
        return;
    }
    bool start = memcmp(p_peer->image_hdl_old, image_handle, ESP_AVRC_CA_IMAGE_HANDLE_LEN) != 0;
    avrc_cover_art_srv_image_unlock();
    if (start) {
        avrc_cover_art_srv_start_thumbnail(p_peer, conn_hdl, image_handle);
    }
}
