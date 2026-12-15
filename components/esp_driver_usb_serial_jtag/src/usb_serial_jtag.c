/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#include "esp_log.h"
#include "hal/usb_serial_jtag_ll.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/ringbuf.h"
#include "esp_intr_alloc.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_select.h"
#include "soc/periph_defs.h"
#include "soc/soc_caps.h"
#include "esp_check.h"
#include "esp_private/periph_ctrl.h"

/*
 Note: Before you add a workaround for an issue in this driver, please please try
 to figure out the actual root cause first. The USB-serial-JTAG is a simple device,
 it shouldn't need anything more than a simple, straightforward driver.
*/

// The hardware buffer max size is 64, both for RX and TX.
#define USB_SER_JTAG_ENDP_SIZE          (64)
#define USB_SER_JTAG_RX_MAX_SIZE        (USB_SER_JTAG_ENDP_SIZE)

#define USB_SER_JTAG_ALLOW_INTR_PRIORITY_MASK ESP_INTR_FLAG_LOWMED

typedef struct {
    intr_handle_t intr_handle;          /*!< USB-SERIAL-JTAG interrupt handler */

    // RX parameters
    RingbufHandle_t rx_ring_buf;        /*!< RX ring buffer handler */

    // TX parameters
    RingbufHandle_t tx_ring_buf;        /*!< TX ring buffer handler */
    uint8_t tx_stash_buf[USB_SER_JTAG_ENDP_SIZE];  /*!< Data buffer to stash TX FIFO data */
    size_t tx_stash_cnt;                           /*!< Number of stashed TX FIFO bytes */

    //Synchronization stuff, only used for flush for now
    SemaphoreHandle_t tx_mux;
    SemaphoreHandle_t tx_idle_sem;

    usj_select_notif_callback_t usj_select_notif_callback; /*!< Notification about select() events */
} usb_serial_jtag_obj_t;

static usb_serial_jtag_obj_t *p_usb_serial_jtag_obj = NULL;

// Serializes driver INT_ENA read-modify-write updates across task and ISR.
static portMUX_TYPE s_intr_lock = portMUX_INITIALIZER_UNLOCKED;

static const char* USB_SERIAL_JTAG_TAG = "usb_serial_jtag";

static void usb_serial_jtag_isr_handler_default(void *arg)
{
    BaseType_t xTaskWoken = 0;
    uint32_t usbjtag_intr_status = usb_serial_jtag_ll_get_intsts_mask();
    bool trigger_tx = false;

    // Handle TOKEN_REC_IN_EP1 first so an arm set by SERIAL_IN_EMPTY is kept.
    if (usbjtag_intr_status & USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1) {
        portENTER_CRITICAL_ISR(&s_intr_lock);
        usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
        usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
        portEXIT_CRITICAL_ISR(&s_intr_lock);

        if (!(usbjtag_intr_status & USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY)) {
            if (usb_serial_jtag_ll_txfifo_stuck()) {
                // Recover stuck EP1 once host starts polling.
                usb_serial_jtag_ll_txfifo_flush();
            } else if (usb_serial_jtag_ll_txfifo_writable()) {
                // Resume TX if EP1 became writable after EMPTY was cleared.
                trigger_tx = true;
            }
        }
    }

    if ((usbjtag_intr_status & USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY) || trigger_tx) {
        if (usbjtag_intr_status & USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY) {
            // Clear interrupt so we won't be called until the next transfer finishes.
            usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
        }

        // Interrupt tells us the host picked up the data we sent.
        // If we have more data, we can put it in the buffer and the host will pick that up next.
        // We expect the TX FIFO to be writable for this. If it's not, arm TOKEN_REC_IN_EP1
        // to recover once the host polls.
        if (usb_serial_jtag_ll_txfifo_writable() == 1) {
            portENTER_CRITICAL_ISR(&s_intr_lock);
            usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
            portEXIT_CRITICAL_ISR(&s_intr_lock);
            // Retrieve data from either the stash buffer or, if that's empty, from the ring buffer.
            size_t queued_size;
            uint8_t *queued_buf = NULL;
            if (p_usb_serial_jtag_obj->tx_stash_cnt != 0) {
                // Send stashed tx bytes before reading bytes from ring buffer
                queued_buf = p_usb_serial_jtag_obj->tx_stash_buf;
                queued_size = p_usb_serial_jtag_obj->tx_stash_cnt;
            } else {
                // Max 64 data payload size in a single EndPoint
                queued_buf = (uint8_t *)xRingbufferReceiveUpToFromISR(p_usb_serial_jtag_obj->tx_ring_buf, &queued_size, USB_SER_JTAG_ENDP_SIZE);
            }

            if (queued_buf != NULL && queued_size > 0) {
                // We have some data to send. Send it.
                uint32_t sent_size = usb_serial_jtag_ll_write_txfifo(queued_buf, queued_size);
                if (sent_size > 0) {
                    usb_serial_jtag_ll_txfifo_flush();
                }

                // Check if we were able to send everything.
                if (sent_size < queued_size) {
                    // Not all bytes could be sent at once; stash the unwritten bytes in a buffer
                    // This will happen if e.g. the rom output functions manage to sneak a few bytes into the
                    // TX FIFO before this interrupt triggers. Note stash_size will not larger than
                    // USB_SER_JTAG_ENDP_SIZE because queued_size is obtained from xRingbufferReceiveUpToFromISR.
                    size_t stash_size = queued_size - sent_size;
                    memcpy(p_usb_serial_jtag_obj->tx_stash_buf, &queued_buf[sent_size], stash_size);
                    p_usb_serial_jtag_obj->tx_stash_cnt = stash_size;
                } else {
                    p_usb_serial_jtag_obj->tx_stash_cnt = 0;
                }
                // Return the buffer if we got it from the ring buffer.
                if (queued_buf != p_usb_serial_jtag_obj->tx_stash_buf) {
                    vRingbufferReturnItemFromISR(p_usb_serial_jtag_obj->tx_ring_buf, queued_buf, &xTaskWoken);

                    // We just moved items out of the TX ring buffer, the driver is considered write ready, since
                    // the TX ring buffer is assured to be not full.
                    if (p_usb_serial_jtag_obj->usj_select_notif_callback) {
                        p_usb_serial_jtag_obj->usj_select_notif_callback(USJ_SELECT_WRITE_NOTIF, &xTaskWoken);
                    }
                }
            } else {
                // No data to send.
                // The last transmit may have sent a full EP worth of data. The host will interpret
                // this as a transaction that hasn't finished yet and keep the data in its internal
                // buffers rather than releasing it to the program listening on the CDC serial port.
                // We need to flush again in order to send a 0-byte packet that ends the transaction.
                if (usb_serial_jtag_ll_txfifo_writable()) {
                    usb_serial_jtag_ll_txfifo_flush();
                }

                // We will also disable the interrupt as for now there's no need to handle the
                // TX interrupt again. We'll re-enable this externally if we need data sent.
                portENTER_CRITICAL_ISR(&s_intr_lock);
                usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
                portEXIT_CRITICAL_ISR(&s_intr_lock);

                // Technically something could have been pushed into the ringbuffer between us checking
                // here and us disabling the interrupt. That would mean that data would not be
                // transmitted anymore. Check for that case.
                UBaseType_t bytes_waiting;
                vRingbufferGetInfo(p_usb_serial_jtag_obj->tx_ring_buf, NULL, NULL, NULL, NULL, &bytes_waiting);
                if (bytes_waiting) {
                    // Uh-oh, it happened. Re-enable interrupts so we can process the data the next run.
                    portENTER_CRITICAL_ISR(&s_intr_lock);
                    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
                    portEXIT_CRITICAL_ISR(&s_intr_lock);
                } else {
                    //Nope, still nothing. Mark tx as idle.
                    xSemaphoreGiveFromISR(p_usb_serial_jtag_obj->tx_idle_sem, &xTaskWoken);
                }
            }
        } else {
            // Arm one-shot TOKEN_REC_IN_EP1 to check/recover on next host IN poll.
            portENTER_CRITICAL_ISR(&s_intr_lock);
            usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
            usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
            portEXIT_CRITICAL_ISR(&s_intr_lock);
        }
    }

    if (usbjtag_intr_status & USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT) {
        // Acknowledge interrupt
        usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
        // Read RX FIFO and send available data to ringbuffer.
        uint8_t buf[USB_SER_JTAG_RX_MAX_SIZE];
        uint32_t rx_fifo_len = usb_serial_jtag_ll_read_rxfifo(buf, USB_SER_JTAG_RX_MAX_SIZE);
        xRingbufferSendFromISR(p_usb_serial_jtag_obj->rx_ring_buf, buf, rx_fifo_len, &xTaskWoken);

        if (p_usb_serial_jtag_obj->usj_select_notif_callback) {
            p_usb_serial_jtag_obj->usj_select_notif_callback(USJ_SELECT_READ_NOTIF, &xTaskWoken);
        }
    }

    if (xTaskWoken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *usb_serial_jtag_config)
{
    esp_err_t err = ESP_OK;
    ESP_RETURN_ON_FALSE((p_usb_serial_jtag_obj == NULL), ESP_ERR_INVALID_STATE, USB_SERIAL_JTAG_TAG, "Driver already installed");
    ESP_RETURN_ON_FALSE((usb_serial_jtag_config->rx_buffer_size > 0), ESP_ERR_INVALID_ARG, USB_SERIAL_JTAG_TAG, "RX buffer is not prepared");
    ESP_RETURN_ON_FALSE((usb_serial_jtag_config->rx_buffer_size > USB_SER_JTAG_RX_MAX_SIZE), ESP_ERR_INVALID_ARG, USB_SERIAL_JTAG_TAG, "RX buffer prepared is so small, should larger than 64");
    ESP_RETURN_ON_FALSE((usb_serial_jtag_config->tx_buffer_size > 0), ESP_ERR_INVALID_ARG, USB_SERIAL_JTAG_TAG, "TX buffer is not prepared");
    if (usb_serial_jtag_config->intr_priority) {
        ESP_RETURN_ON_FALSE((usb_serial_jtag_config->intr_priority > 0) && ((1 << usb_serial_jtag_config->intr_priority) & USB_SER_JTAG_ALLOW_INTR_PRIORITY_MASK),
                            ESP_ERR_INVALID_ARG, USB_SERIAL_JTAG_TAG, "invalid interrupt priority:%d", usb_serial_jtag_config->intr_priority);
    }
    p_usb_serial_jtag_obj = (usb_serial_jtag_obj_t*) heap_caps_calloc(1, sizeof(usb_serial_jtag_obj_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p_usb_serial_jtag_obj == NULL) {
        ESP_LOGE(USB_SERIAL_JTAG_TAG, "memory allocate error");
        // no `goto _exit` here as there's nothing to clean up and that would make the uninstall
        // routine unhappy.
        return ESP_ERR_NO_MEM;
    }
    p_usb_serial_jtag_obj->tx_stash_cnt = 0;

    p_usb_serial_jtag_obj->rx_ring_buf = xRingbufferCreate(usb_serial_jtag_config->rx_buffer_size, RINGBUF_TYPE_BYTEBUF);
    if (p_usb_serial_jtag_obj->rx_ring_buf == NULL) {
        ESP_LOGE(USB_SERIAL_JTAG_TAG, "ringbuffer create error");
        err = ESP_ERR_NO_MEM;
        goto _exit;
    }

    p_usb_serial_jtag_obj->tx_ring_buf = xRingbufferCreate(usb_serial_jtag_config->tx_buffer_size, RINGBUF_TYPE_BYTEBUF);
    if (p_usb_serial_jtag_obj->tx_ring_buf == NULL) {
        ESP_LOGE(USB_SERIAL_JTAG_TAG, "ringbuffer create error");
        err = ESP_ERR_NO_MEM;
        goto _exit;
    }

    p_usb_serial_jtag_obj->tx_mux = xSemaphoreCreateMutex();
    if (p_usb_serial_jtag_obj->tx_mux == NULL) {
        ESP_LOGE(USB_SERIAL_JTAG_TAG, "tx_mux create error");
        err = ESP_ERR_NO_MEM;
        goto _exit;
    }

    p_usb_serial_jtag_obj->tx_idle_sem = xSemaphoreCreateBinary();
    if (p_usb_serial_jtag_obj->tx_idle_sem == NULL) {
        ESP_LOGE(USB_SERIAL_JTAG_TAG, "tx_idle_sem create error");
        err = ESP_ERR_NO_MEM;
        goto _exit;
    }

    // Enable USB-Serial-JTAG peripheral module clock
    PERIPH_RCC_ATOMIC() {
        usb_serial_jtag_ll_enable_bus_clock(true);
    }

    // Configure PHY
#if USB_SERIAL_JTAG_LL_EXT_PHY_SUPPORTED
    usb_serial_jtag_ll_phy_enable_external(false);  // Use internal PHY
    usb_serial_jtag_ll_phy_enable_pad(true);        // Enable USB PHY pads
#else // USB_SERIAL_JTAG_LL_EXT_PHY_SUPPORTED
    usb_serial_jtag_ll_phy_set_defaults();          // External PHY not supported. Set default values.
#endif // USB_WRAP_LL_EXT_PHY_SUPPORTED

    // Note: DO NOT clear the interrupt status bits here. The output routine needs
    // USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY set because it needs the ISR to trigger
    // as soon as data is sent; the input routine needs the status to retrieve any
    // data that is still in the FIFOs.

    // We only enable the RX interrupt; we'll enable the TX one when we actually
    // have anything to send.
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);

    //Assume tx is idle; if any we have nothing in the ringbuffer so this is probably true.
    xSemaphoreGive(p_usb_serial_jtag_obj->tx_idle_sem);

    int isr_flags = 0;
    if (usb_serial_jtag_config->intr_priority) {
        isr_flags |= 1 << (usb_serial_jtag_config->intr_priority);
    }

    err = esp_intr_alloc(ETS_USB_SERIAL_JTAG_INTR_SOURCE, isr_flags, usb_serial_jtag_isr_handler_default, NULL, &p_usb_serial_jtag_obj->intr_handle);
    if (err != ESP_OK) {
        goto _exit;
    }
    return ESP_OK;

_exit:
    usb_serial_jtag_driver_uninstall();
    return err;
}

int usb_serial_jtag_read_bytes(void* buf, uint32_t length, uint32_t ticks_to_wait)
{
    uint8_t *data = NULL;
    size_t data_read_len = 0;

    if (length == 0) {
        return 0;
    }

    // Receive new data from ISR
    data = (uint8_t*) xRingbufferReceiveUpTo(p_usb_serial_jtag_obj->rx_ring_buf, &data_read_len, (TickType_t) ticks_to_wait, length);
    if (data == NULL) {
        // If there is no data received from ringbuffer, return 0 directly.
        return 0;
    }

    memcpy((uint8_t*)buf, data, data_read_len);
    vRingbufferReturnItem(p_usb_serial_jtag_obj->rx_ring_buf, data);
    data = NULL;

    return data_read_len;
}

int usb_serial_jtag_write_bytes(const void* src, size_t size, uint32_t ticks_to_wait)
{
    ESP_RETURN_ON_FALSE(src && size, 0, USB_SERIAL_JTAG_TAG, "invalid buffer or size");
    ESP_RETURN_ON_FALSE(p_usb_serial_jtag_obj != NULL, 0, USB_SERIAL_JTAG_TAG, "driver is not initialized yet");

    //This will block when something else is waiting in wait_tx_done, making sure we don't add data to the ringbuffer.
    //Note that the ringbuffer itself is thread-safe, so this is only needed to handle wait_tx_done.
    BaseType_t result = xSemaphoreTake(p_usb_serial_jtag_obj->tx_mux, ticks_to_wait);
    if (result == pdFALSE) {
        return 0;
    }

    //Mark TX as not idle so flush function knows to wait. Note we don't care if it was already not idle, so no
    //timeout and we don't check if this succeeds; we just want to make sure the semaphore is taken.
    xSemaphoreTake(p_usb_serial_jtag_obj->tx_idle_sem, 0);

    result = xRingbufferSend(p_usb_serial_jtag_obj->tx_ring_buf, (void*)src, size, ticks_to_wait);
    // Re-enable TX interrupt; also arm TOKEN_REC_IN_EP1 if EP1 is already stuck.
    portENTER_CRITICAL(&s_intr_lock);
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
    if (usb_serial_jtag_ll_txfifo_stuck()) {
        usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
        usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
    }
    portEXIT_CRITICAL(&s_intr_lock);
    xSemaphoreGive(p_usb_serial_jtag_obj->tx_mux);
    return (result == pdFALSE) ? 0 : size;
}

esp_err_t usb_serial_jtag_wait_tx_done(uint32_t ticks_to_wait)
{
    int r;
    TimeOut_t timeout;
    vTaskSetTimeOutState(&timeout);
    // Make sure write_bytes blocks so nothing is added to the ringbuffer.
    // Note that this can time out (e.g. blocked ringbuffer while writing)
    r = xSemaphoreTake(p_usb_serial_jtag_obj->tx_mux, ticks_to_wait);
    if (r) {
        // Adjust timeout to compensate for the time we waited for tx_mux. Note xTaskCheckForTimeOut
        // changes ticks_to_wait accordingly.
        if (xTaskCheckForTimeOut(&timeout, &ticks_to_wait)) {
            // if this triggers, we timed out: we got tx_mux at the exact time of the timeout? Probably
            // never happens, but handle correctly anyway.
            ticks_to_wait = 0;
        }
        // Check if we're idle or wait until we are (or time out)
        r = xSemaphoreTake(p_usb_serial_jtag_obj->tx_idle_sem, ticks_to_wait);
        if (r) {
            // We could take the semaphore, meaning tx is done now. Immediately give it again so
            // the next run of usb_serial_jtag_wait_tx_done also succeeds.
            xSemaphoreGive(p_usb_serial_jtag_obj->tx_idle_sem);
        }
        // Re-allow writes.
        xSemaphoreGive(p_usb_serial_jtag_obj->tx_mux);
    }
    return r ? ESP_OK : ESP_ERR_TIMEOUT;
}

//Note that this is also called when usb_serial_jtag_driver_install errors out and as such should
//work on a half-initialized driver as well.
esp_err_t usb_serial_jtag_driver_uninstall(void)
{
    if (p_usb_serial_jtag_obj == NULL) {
        ESP_LOGE(USB_SERIAL_JTAG_TAG, "uninstall without install called");
        return ESP_OK;
    }

    /* Don't disable the module clock and usb_pad_enable here since the USJ stdout might still depends on it. */

    portENTER_CRITICAL(&s_intr_lock);
    usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY | USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT | USB_SERIAL_JTAG_INTR_TOKEN_REC_IN_EP1);
    portEXIT_CRITICAL(&s_intr_lock);
    if (p_usb_serial_jtag_obj->intr_handle) {
        esp_intr_free(p_usb_serial_jtag_obj->intr_handle);
    }

    if (p_usb_serial_jtag_obj->rx_ring_buf) {
        vRingbufferDelete(p_usb_serial_jtag_obj->rx_ring_buf);
        p_usb_serial_jtag_obj->rx_ring_buf = NULL;
    }
    if (p_usb_serial_jtag_obj->tx_ring_buf) {
        vRingbufferDelete(p_usb_serial_jtag_obj->tx_ring_buf);
        p_usb_serial_jtag_obj->tx_ring_buf = NULL;
    }
    if (p_usb_serial_jtag_obj->tx_idle_sem) {
        vSemaphoreDelete(p_usb_serial_jtag_obj->tx_idle_sem);
        p_usb_serial_jtag_obj->tx_idle_sem  = NULL;
    }
    if (p_usb_serial_jtag_obj->tx_mux) {
        vSemaphoreDelete(p_usb_serial_jtag_obj->tx_mux);
        p_usb_serial_jtag_obj->tx_mux  = NULL;
    }
    heap_caps_free(p_usb_serial_jtag_obj);
    p_usb_serial_jtag_obj = NULL;
    return ESP_OK;
}

bool usb_serial_jtag_is_driver_installed(void)
{
    return (p_usb_serial_jtag_obj != NULL);
}

void usb_serial_jtag_set_select_notif_callback(usj_select_notif_callback_t usj_select_notif_callback)
{
    if (usb_serial_jtag_is_driver_installed()) {
        p_usb_serial_jtag_obj->usj_select_notif_callback = usj_select_notif_callback;
    }
}

size_t usb_serial_jtag_get_read_bytes_available(void)
{
    // sign the the driver is read ready is that data is waiting in the RX ringbuffer
    UBaseType_t bytes_available = 0;
    if (usb_serial_jtag_is_driver_installed()) {
        vRingbufferGetInfo(p_usb_serial_jtag_obj->rx_ring_buf, NULL, NULL, NULL, NULL, &bytes_available);
        if (bytes_available <= 0) {
            return 0;
        }
    }

    return (size_t)bytes_available;
}

bool usb_serial_jtag_read_ready(void)
{
    return usb_serial_jtag_get_read_bytes_available() != 0;
}

bool usb_serial_jtag_write_ready(void)
{
    // sign that the driver is write ready is that the TX ring buffer is not full
    return (xRingbufferGetCurFreeSize(p_usb_serial_jtag_obj->tx_ring_buf) > 0);
}
