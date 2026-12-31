/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "soc/soc_caps.h"
#include "hal/i2s_periph.h"
#include "hal/i2s_hal.h"
#include "hal/lp_i2s_hal.h"
#if SOC_LP_I2S_SUPPORTED
#include "hal/lp_i2s_ll.h"
#endif
#include "hal/i2s_types.h"
#include "driver/i2s_types.h"
#if CONFIG_IDF_TARGET_ESP32
#include "esp_clock_output.h"
#endif
#if SOC_GDMA_SUPPORTED
#include "esp_private/gdma.h"
#endif
#include "esp_private/gdma_link.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/esp_gpio_reserve.h"
#if SOC_HAS(PAU)
#include "soc/regdma.h"
#include "soc/retention_periph_defs.h"
#include "esp_private/sleep_retention.h"
#endif
#include "esp_pm.h"
#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

// If ISR handler is allowed to run whilst cache is disabled,
// Make sure all the code and related variables used by the handler are in the SRAM
#if CONFIG_I2S_ISR_IRAM_SAFE
#define I2S_INTR_ALLOC_FLAGS    (ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_INTRDISABLED | ESP_INTR_FLAG_SHARED)
#define I2S_MEM_ALLOC_CAPS      (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#else
#define I2S_INTR_ALLOC_FLAGS    (ESP_INTR_FLAG_INTRDISABLED | ESP_INTR_FLAG_SHARED)
#define I2S_MEM_ALLOC_CAPS      MALLOC_CAP_DEFAULT
#endif //CONFIG_I2S_ISR_IRAM_SAFE
#define I2S_DMA_ALLOC_CAPS      (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT)

#define I2S_USE_RETENTION_LINK  (SOC_HAS(PAU) && CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP)

#define I2S_NULL_POINTER_CHECK(tag, p)          ESP_RETURN_ON_FALSE((p), ESP_ERR_INVALID_ARG, tag, "input parameter '"#p"' is NULL")
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

/**
 * @brief Whether this channel uses the DMA memory data path
 */
#define I2S_CHANNEL_USES_DMA(handle)   ((handle)->destination == I2S_DESTINATION_DMA)

#if SOC_I2S_SUPPORTS_RX_RECOMB
#define I2S_CHANNEL_RX_RECOMB_ENABLED(handle)   ((handle)->recomb_group != NULL)
#else
#define I2S_CHANNEL_RX_RECOMB_ENABLED(handle)   (false)
#endif

/**
 * @brief i2s channel state for checking if the operation in under right driver state
 */
typedef enum {
    I2S_CHAN_STATE_REGISTER,                /*!< i2s channel is registered (not initialized)  */
    I2S_CHAN_STATE_READY,                   /*!< i2s channel is disabled (initialized) */
    I2S_CHAN_STATE_RUNNING,                 /*!< i2s channel is idling (initialized and enabled) */
    I2S_CHAN_STATE_STOPPING,                /*!< i2s channel is waiting for its data path to stop */
} i2s_state_t;

/**
 * @brief Group of I2S callbacks
 * @note The callbacks are all running under ISR environment
 * @note When CONFIG_I2S_ISR_IRAM_SAFE is enabled, the callback itself and functions called by it should be placed in IRAM.
 *       The variables used in the function should be in the SRAM as well.
 * @note Declare the internal type to remove the dependency of `i2s_common.h`
 */
typedef struct {
    i2s_isr_callback_t on_recv;             /**< Callback of data received event, only for rx channel
                                             *   The event data includes DMA buffer address and size that just finished receiving data
                                             */
    i2s_isr_callback_t on_recv_q_ovf;       /**< Callback of receiving queue overflowed event, only for rx channel
                                             *   The event data includes buffer size that has been overwritten
                                             */
    i2s_isr_callback_t on_sent;             /**< Callback of data sent event, only for tx channel
                                             *   The event data includes DMA buffer address and size that just finished sending data
                                             */
    i2s_isr_callback_t on_send_q_ovf;       /**< Callback of sending queue overflowed event, only for tx channel
                                             *   The event data includes buffer size that has been overwritten
                                             */
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    i2s_tx_fifo_sync_callback_t on_tx_sync_evt;      /**< Callback when the TX sync difference count exceeds the manual threshold */
#endif
} i2s_event_callbacks_internal_t;

/**
 * @brief LP I2S callbacks
 */
typedef struct {
    lp_i2s_callback_t on_thresh_met;           ///< Triggered when the received bytes are bigger than `lp_i2s_chan_config_t:threshold`
    lp_i2s_callback_t on_request_new_trans;    ///< Triggered when a new transaction buffer is needed, when this callback is registered, you don't need to use `lp_i2s_channel_read` to get data, you can get data via this callback asynchronously
} lp_i2s_evt_cbs_internal_t;

/**
 * @brief i2s channel level configurations
 * @note  It performs as channel handle
 */
typedef struct {
#if SOC_GDMA_SUPPORTED
    gdma_channel_handle_t   dma_chan;       /*!< gdma channel handle */
#else
    intr_handle_t           dma_chan;       /*!< interrupt channel handle */
#endif
    gdma_link_list_handle_t dma_link;       /*!< DMA descriptor link list */
    uint32_t                link_index;      /*!< Index of the next completed DMA link item */
    uint32_t                desc_num;       /*!< I2S DMA buffer number, it is also the number of DMA descriptor */
    uint32_t                frame_num;      /*!< I2S frame number in one DMA buffer. One frame means one-time sample data in all slots */
    uint32_t                burst_size;     /*!< Resolved DMA data burst size in bytes */
    uint32_t                buf_size;       /*!< dma buffer size */
    size_t                  buf_alignment;  /*!< DMA buffer alignment required for address and size */
    bool                    buffer_in_psram; /*!< Whether the DMA buffers are allocated in PSRAM */
#if SOC_GDMA_SUPPORTED
    bool                    connected;      /*!< Whether the GDMA channel is connected to I2S */
#endif
    bool                    auto_clear_after_cb;     /*!< Set to auto clear DMA TX descriptor after callback, i2s will always send zero automatically if no data to send */
    bool                    auto_clear_before_cb;    /*!< Set to auto clear DMA TX descriptor before callback, i2s will always send zero automatically if no data to send */
    uint32_t                rw_pos;         /*!< reading/writing pointer position */
    void                    *curr_ptr;      /*!< Pointer to current dma buffer */
    uint8_t                 **bufs;         /*!< dma buffer array */
} i2s_dma_t;

/**
 * @brief Duplex candidate information extracted from channel configuration
 * @note  Used by the generic duplex constitution function to check whether two channels can form duplex.
 *        Two channels can share the BCLK/WS lines only when the BCLK/WS configurations are identical
 *        and the per-frame bit count (sample_rate * total_frame_bits) is the same. The slot layout,
 *        clock source, external clock frequency and MCLK configuration are allowed to differ as long
 *        as the BCLK/WS frequency and frame timing match.
 */
typedef struct {
    int ws_pin;                 /*!< WS GPIO pin number, -1 if unused */
    int bclk_pin;               /*!< BCLK GPIO pin number, -1 if unused */
    uint32_t sample_rate_hz;    /*!< Sample rate in Hz */
    uint32_t total_frame_bits;  /*!< Total bits per frame: total_slot * slot_bit_width */
    i2s_clock_src_t clk_src;    /*!< Clock source (informational, not compared) */
    bool bclk_inv;              /*!< Whether the BCLK is inverted */
    bool ws_inv;                /*!< Whether the WS is inverted */
} i2s_duplex_candidate_t;

#if SOC_I2S_SUPPORTS_APLL
/**
 * @brief Controller-owned state for adjustable APLL users
 *
 * Fixed APLL users keep independent clock-tree references. Adjustable APLL is
 * physically acquired once and can only have multiple logical users when the
 * channels constitute active duplex.
 */
typedef struct {
    uint8_t user_mask;          /*!< Bit mask of logical adjustable users, using i2s_dir_t values as bits */
    uint8_t valid_user_mask;    /*!< Bit mask of users whose divider matches actual_hz */
    uint8_t first_user;         /*!< Earliest remaining logical user. It decides the frequency when no internal master uses APLL */
    bool acquired;              /*!< Whether the controller owns the physical adjustable APLL reference */
    uint32_t target_hz;         /*!< Ideal frequency requested from the clock tree */
    uint32_t actual_hz;         /*!< Frequency returned by the clock tree */
} i2s_apll_state_t;
#endif

/**
 * @brief Try to constitute full-duplex between two channels on the same controller
 * @note  The two channels can constitute full-duplex only when they share the same valid WS/BCK pins,
 *        the same BCLK/WS invert flags, the same sample rate and the same total frame bits.
 *        The slot layout, clock source, external clock frequency and MCLK configuration may differ
 *        as long as the BCLK/WS frequency and frame timing match (e.g. STD 2ch/32bit can pair
 *        with TDM 4ch/16bit).
 *        If the conditions match, mark the controller as full-duplex. If both channels are master,
 *        the later one is forced to slave.
 * @param handle       Current channel being initialized
 * @param candidate    Duplex configuration of the current channel
 */
void i2s_channel_try_to_constitute_duplex(i2s_chan_handle_t handle, const i2s_duplex_candidate_t *candidate);

/**
 * @brief i2s controller level configurations
 * @note  Both i2s rx and tx channel are under its control
 */
typedef struct {
    int                     id;             /*!< i2s port id */
    i2s_hal_context_t       hal;            /*!< hal context */
    uint32_t                chan_occupancy; /*!< channel occupancy (rx/tx) */
    bool                    full_duplex;    /*!< is full_duplex */
    i2s_chan_handle_t       tx_chan;        /*!< tx channel handler */
    i2s_chan_handle_t       rx_chan;        /*!< rx channel handler */
    SemaphoreHandle_t       mutex;          /*!< Control-plane mutex for the controller and both of its channels */
#if SOC_I2S_SUPPORTS_APLL
    i2s_apll_state_t        apll;           /*!< Controller-owned adjustable APLL state */
#endif
#if SOC_HAS(PAU)
    sleep_retention_module_t slp_retention_mod; /*!< Sleep retention module */
    bool                    retention_link_created;  /*!< Whether the retention link is created */
#endif
    int                     mclk;           /*!< MCK out pin, shared by tx/rx*/
#if CONFIG_IDF_TARGET_ESP32
    esp_clock_output_mapping_handle_t mclk_out_hdl; /*!< The handle of MCLK output signal */
#endif
} i2s_controller_t;

#if SOC_HAS(PAU)
typedef struct {
    const periph_retention_module_t retention_module;
    const regdma_entries_config_t *entry_array;
    uint32_t array_size;
} i2s_reg_retention_info_t;

extern const i2s_reg_retention_info_t i2s_reg_retention_info[I2S_LL_GET(INST_NUM)];
#endif

#if SOC_I2S_SUPPORTS_RX_RECOMB
/**
 * @brief Shared RX data recombination group state owned by the original RX channel handle (controller->rx_chan)
 */
typedef struct {
    i2s_chan_handle_t endpoints[SOC_I2S_RX_RECOMB_CHANNEL_NUM]; /*!< Active endpoints indexed by DMA interface id; endpoints[0] is the original handle */
    uint32_t endpoint_count;                                   /*!< Number of active endpoints in this group */
    uint32_t slot_mask_generation;                             /*!< Incremented when shared TDM slot_mask changes */
} i2s_recomb_group_t;

typedef struct i2s_recomb_buf_txn_t i2s_recomb_buf_txn_t;
#endif

struct i2s_channel_obj_t {
    /* Channel basic information */
    i2s_controller_t        *controller;    /*!< Parent pointer to controller object */
    i2s_comm_mode_t         mode;           /*!< i2s channel communication mode */
    i2s_role_t              role;           /*!< i2s role */
    i2s_dir_t               dir;            /*!< i2s channel direction */
    i2s_dma_t               dma;            /*!< i2s dma object */
    i2s_state_t             state;          /*!< i2s driver state. Ensuring the driver working in a correct sequence */
    /* Stored configurations */
    int                     intr_prio_flags;/*!< i2s interrupt priority flags */
    void                    *mode_info;     /*!< Slot, clock and gpio information of each mode */
    struct {
        bool                is_port_auto: 1;   /*!< Whether the port is auto-assigned */
        bool                is_etm_start: 1;   /*!< Whether start by etm tasks */
        bool                is_etm_stop: 1;    /*!< Whether stop by etm tasks */
        bool                is_raw_pdm: 1;     /*!< Flag of whether send/receive PDM in raw data, i.e., no PCM2PDM/PDM2PCM filter enabled */
        bool                is_external: 1;    /*!< Whether use external clock */
        bool                full_duplex_slave: 1; /*!< whether the channel is forced to switch to slave role for full duplex */
    };
    uint32_t                active_slot;    /*!< Active slot number */
    uint32_t                total_slot;     /*!< Total slot number */
    i2s_destination_t       destination;    /*!< Data path destination (DMA memory path vs Bluetooth controller where supported) */
    i2s_clock_src_t         clk_src;        /*!< Clock source */
#if SOC_I2S_SUPPORTS_APLL
    bool                    apll_adjustable; /*!< Whether the current APLL acquisition is adjustable */
#endif
    uint32_t                sclk_hz;        /*!< Source clock frequency */
    uint32_t                target_mclk_hz; /*!< Requested MCLK used by the adjustable APLL planner */
    uint32_t                origin_mclk_hz; /*!< Original mclk frequency */
    uint32_t                curr_mclk_hz;   /*!< Current mclk frequency */
    uint32_t                bclk_hz;        /*!< BCLK frequency */
    /* Locks and queues */
    SemaphoreHandle_t       binary;         /*!< Binary semaphore for writing / reading / enabling / disabling */
#if CONFIG_PM_ENABLE
    esp_pm_lock_handle_t    pm_lock;        /*!< Power management lock held while the channel is enabled */
#endif
    QueueHandle_t           msg_queue;      /*!< Message queue handler, used for transporting data between interrupt and read/write task */
    uint64_t                reserve_gpio_mask; /*!< The gpio mask that has been reserved by I2S */
    i2s_event_callbacks_internal_t   callbacks;      /*!< Callback functions */
    void                    *user_data;     /*!< User data for callback functions */
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    i2s_tx_fifo_sync_callback_t     on_tx_sync;        /*!< TX FIFO sync manual supplement threshold callback */
    void                    *sync_user_data; /*!< User data for TX FIFO sync callback */
    intr_handle_t           i2s_intr;       /*!< I2S peripheral interrupt handle */
    bool                    tx_fifo_sync_configured; /*!< Whether TX FIFO sync has been configured */
    bool                    tx_fifo_sync_enabled; /*!< Whether TX FIFO sync is enabled */
#endif
#if SOC_I2S_SUPPORTS_RX_RECOMB
    i2s_recomb_group_t      *recomb_group;                     /*!< Shared RX recomb group (NULL before lazy activation) */
    int                     recomb_id;                         /*!< Assigned recomb DMA interface id [0..3], -1 when unassigned */
    uint8_t                 recomb_slot_order[SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN]; /*!< Output slot indices for this endpoint */
    uint32_t                recomb_slot_num;                   /*!< Number of output slots selected by this endpoint */
    uint32_t                recomb_style;                      /*!< Hardware recomb style bitmask */
    uint32_t                recomb_order;                      /*!< Hardware recomb order register value */
    uint32_t                recomb_order_generation;           /*!< slot_mask_generation for which this order is valid */
#endif
    void (*start)(i2s_chan_handle_t);       /*!< start tx/rx channel */
    void (*stop)(i2s_chan_handle_t);        /*!< stop tx/rx channel */
};

/**
 * @brief Return the opposite-direction channel registered on the same controller
 *
 * @note The returned channel may be NULL and is not necessarily paired in full-duplex mode.
 */
static inline i2s_chan_handle_t i2s_channel_get_peer(i2s_chan_handle_t handle)
{
    return handle->dir == I2S_DIR_TX ? handle->controller->rx_chan : handle->controller->tx_chan;
}

/**
 * @brief lp i2s controller type
 */
typedef struct {
    int                     id;             /*!< lp i2s port id */
    lp_i2s_hal_context_t    hal;            /*!< hal context */
    uint32_t                chan_occupancy; /*!< channel occupancy (rx/tx) */
    lp_i2s_chan_handle_t    rx_chan;        /*!< rx channel handle */
    intr_handle_t           intr;           /*!< interrupt handle */
} lp_i2s_controller_t;

/**
 * @brief lp i2s channel object type
 */
struct lp_i2s_channel_obj_t {
    /* Channel basic information */
    lp_i2s_controller_t        *ctlr;          /*!< Parent pointer to controller object */
    i2s_comm_mode_t            mode;           /*!< lp i2s channel communication mode */
    i2s_role_t                 role;           /*!< lp i2s role */
    i2s_dir_t                  dir;            /*!< lp i2s channel direction */
    _Atomic i2s_state_t        state;          /*!< lp i2s driver state. Ensuring the driver working in a correct sequence */
    SemaphoreHandle_t          semphr;         /*!< lp i2s event semphr*/
    lp_i2s_trans_t             trans;          /*!< transaction */
    size_t                     threshold;      /*!< lp i2s threshold*/
    lp_i2s_evt_cbs_internal_t  cbs;            /*!< callbacks */
    void                       *user_data;     /*!< user data */
};

/**
 * @brief i2s platform level configurations
 * @note  All i2s controllers' resources are involved
 */
typedef struct {
    portMUX_TYPE            spinlock;                          /*!< Platform level lock */
    i2s_controller_t        *controller[I2S_LL_GET(INST_NUM)];          /*!< Controller object */
    const char              *comp_name[I2S_LL_GET(INST_NUM)];           /*!< The component name that occupied i2s controller */
#if SOC_LP_I2S_SUPPORTED
    lp_i2s_controller_t     *lp_controller[SOC_LP_I2S_NUM];    /*!< LP controller object*/
    const char              *lp_comp_name[I2S_LL_GET(INST_NUM)];        /*!< The component name that occupied lp i2s controller */
#endif
} i2s_platform_t;

extern i2s_platform_t g_i2s;  /*!< Global i2s instance for driver internal use */

/**
 * @brief Initialize I2S DMA interrupt
 *
 * @param handle        I2S channel handle
 * @param intr_flag     I2S interrupt flags, `ESP_INTR_FLAG_XXX` defined in `esp_intr_alloc.h`
 * @return
 *      - ESP_OK                Initialize interrupt success
 *      - ESP_ERR_INVALID_ARG   Wrong port id or NULL pointer
 */
esp_err_t i2s_init_dma_intr(i2s_chan_handle_t handle, int intr_flag);

/**
 * @brief Release interrupts connected during a failed channel initialization
 *
 * @param handle I2S channel handle
 */
void i2s_deinit_channel_intr(i2s_chan_handle_t handle);

/**
 * @brief Prepare the DMA engine and query the memory alignment constraints
 *
 * @param handle I2S channel handle
 * @return
 *      - ESP_OK                DMA engine prepared
 *      - ESP_ERR_NOT_SUPPORTED External-memory DMA is unsupported
 *      - ESP_ERR_NOT_FOUND     DMA channel not found
 */
esp_err_t i2s_prepare_dma(i2s_chan_handle_t handle);

#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
/**
 * @brief Initialize I2S peripheral interrupt
 *
 * @param handle        I2S channel handle
 * @return
 *      - ESP_OK                Initialize interrupt success
 *      - ESP_ERR_INVALID_ARG   Wrong port id or NULL pointer
 */
esp_err_t i2s_init_i2s_intr(i2s_chan_handle_t handle);
#endif

/**
 * @brief Free I2S DMA buffers and the DMA link list
 *
 * @param handle        I2S channel handle
 * @return
 *      - ESP_OK                Free success
 *      - ESP_ERR_INVALID_ARG   NULL pointer
 */
esp_err_t i2s_free_dma_resources(i2s_chan_handle_t handle);

/**
 * @brief Allocate I2S DMA buffers and mount them to the DMA link list
 *
 * @param handle        I2S channel handle
 * @param bufsize       The DMA buffer size
 *
 * @return
 *      - ESP_OK                Allocate memory success
 *      - ESP_ERR_INVALID_ARG   NULL pointer or bufsize is too big
 *      - ESP_ERR_NO_MEM        No memory for DMA buffers or DMA link list
 */
esp_err_t i2s_alloc_dma_resources(i2s_chan_handle_t handle, uint32_t bufsize);

/**
 * @brief Allocate DMA buffers and mount them to a new link list for an i2s_dma_t instance
 */
esp_err_t i2s_dma_setup_buffers(i2s_dma_t *dma, uint32_t bufsize);

/**
 * @brief Release DMA buffers and link list owned by an i2s_dma_t instance
 */
void i2s_dma_release_buffers(i2s_dma_t *dma);

/**
 * @brief Flush and invalidate all DMA buffers owned by an i2s_dma_t instance before starting DMA
 */
void i2s_dma_sync_buffers_for_start(const i2s_dma_t *dma);

/**
 * @brief Allocate the message queue and binary semaphore used by a DMA-backed channel handle
 */
esp_err_t i2s_channel_alloc_data_sync(i2s_chan_handle_t handle, uint32_t desc_num);

/**
 * @brief Release DMA buffers, GDMA/interrupt handle, queue, semaphore, and callbacks owned by a channel handle
 */
void i2s_channel_free_data_resources(i2s_chan_handle_t handle);

#if SOC_I2S_SUPPORTS_RX_RECOMB
static inline bool i2s_recomb_is_forked(i2s_chan_handle_t handle)
{
    return handle && handle->recomb_group && handle->recomb_id > 0;
}

static inline i2s_chan_handle_t i2s_recomb_get_owner(i2s_chan_handle_t handle)
{
    return (handle && handle->recomb_group) ? handle->recomb_group->endpoints[0] : handle;
}

bool i2s_recomb_find_registered_controller(const i2s_controller_t *controller, i2s_chan_handle_t handle);
bool i2s_recomb_all_orders_valid(i2s_chan_handle_t owner);
void i2s_recomb_reset_dma(i2s_chan_handle_t owner);
void i2s_recomb_start_dma(i2s_chan_handle_t owner);
void i2s_recomb_stop_dma(i2s_chan_handle_t owner);
void i2s_recomb_delete_forked(i2s_chan_handle_t handle);
void i2s_recomb_deinit_group(i2s_chan_handle_t owner);
esp_err_t i2s_recomb_slot_reconfig_begin(i2s_chan_handle_t owner, i2s_slot_mode_t slot_mode,
                                         uint32_t slot_mask, uint32_t data_bit_width,
                                         i2s_recomb_buf_txn_t **out_txn);
void i2s_recomb_slot_reconfig_commit(i2s_chan_handle_t owner, i2s_recomb_buf_txn_t *txn,
                                     uint32_t active_slots, bool slot_mask_changed);
void i2s_recomb_slot_reconfig_abort(i2s_recomb_buf_txn_t *txn);
#else
static inline bool i2s_recomb_is_forked(i2s_chan_handle_t handle)
{
    (void)handle;
    return false;
}

static inline i2s_chan_handle_t i2s_recomb_get_owner(i2s_chan_handle_t handle)
{
    return handle;
}
#endif

/**
 * @brief Get DMA buffer size
 *
 * @param handle        I2S channel handle
 * @param data_bit_width Data bit width in one slot
 * @param dma_frame_num  Frame number in one DMA buffer
 *
 * @return
 *      - DMA buffer size
 */
uint32_t i2s_get_buf_size(i2s_chan_handle_t handle, uint32_t data_bit_width, uint32_t dma_frame_num);

/**
 * @brief Reset the channel's internal DMA buffer pointers and message queue
 *
 * @param handle        I2S channel handle
 */
void i2s_reset_dma_state(i2s_chan_handle_t handle);

/**
 * @brief Lock the control plane of the controller that the channel is bound to
 *
 * All control APIs hold this lock while accessing the channel, its peer or the
 * controller. Read/write data paths only use the channel binary semaphore.
 *
 * @return The locked controller. Pass this exact pointer to i2s_channel_unlock()
 *         because HW v1 initialization can migrate a REGISTER channel.
 */
i2s_controller_t *i2s_channel_lock(i2s_chan_handle_t handle);

/**
 * @brief Unlock the controller returned by i2s_channel_lock()
 */
void i2s_channel_unlock(i2s_controller_t *locked_controller);

/**
 * @brief Reject initialization while the peer is still stopping
 *
 * @note The caller must hold the controller lock.
 */
esp_err_t i2s_channel_check_init_state(i2s_chan_handle_t handle);

/**
 * @brief Check the common state requirements for a reconfiguration
 *
 * The channel must be READY. A duplex peer may be running, but must not be stopping.
 *
 * @note The caller must hold the controller lock.
 */
esp_err_t i2s_channel_check_reconfig_state(i2s_chan_handle_t handle);

#if SOC_I2S_SUPPORTS_APLL
/**
 * @brief Remove a channel from controller-managed adjustable APLL ownership
 *
 * The current frequency is kept while another logical user remains. The
 * physical reference is released only after the last user leaves.
 *
 * @note The caller must hold the controller lock.
 */
esp_err_t i2s_apll_remove_logical_user(i2s_chan_handle_t handle);

/**
 * @brief Release controller-managed adjustable APLL ownership
 */
esp_err_t i2s_apll_release_controller(i2s_controller_t *controller);

/**
 * @brief Check whether this channel has a valid APLL hardware state for enable
 */
esp_err_t i2s_apll_check_enable(i2s_chan_handle_t handle);
#endif

/**
 * @brief Roll back a failed initialization to a simplex REGISTER channel
 *
 * @note The caller must hold the controller lock.
 *
 * @param handle            I2S channel handle
 * @param clock_configured  Whether the channel clock has been applied and owns its clock source
 */
void i2s_channel_rollback_init(i2s_chan_handle_t handle, bool clock_configured, bool restore_simplex);

typedef enum {
    I2S_APLL_OP_NONE,                   /*!< This transaction does not use APLL */
    I2S_APLL_OP_CHANNEL_FIXED,          /*!< Per-channel fixed APLL ownership */
    I2S_APLL_OP_CHANNEL_ADJUSTABLE,     /*!< Per-channel adjustable APLL ownership */
    I2S_APLL_OP_CONTROLLER_ADJUSTABLE,  /*!< Controller-managed adjustable APLL ownership */
} i2s_apll_operation_mode_t;

typedef struct {
    i2s_apll_operation_mode_t mode; /*!< APLL ownership and adjustment mode */
    bool acquired_in_transaction;   /*!< Whether this transaction acquired the physical APLL reference */
    bool frequency_changed;         /*!< Whether this transaction changed the physical APLL frequency */
    bool keep_divider;              /*!< Whether to keep the current integer divider of the deciding user */
    uint32_t frequency_hz;          /*!< Actual APLL frequency produced by this transaction */
    uint32_t target_hz;             /*!< Ideal frequency requested from the clock tree */
} i2s_apll_operation_t;

/**
 * @brief Clock-source transaction state for channel clock configuration
 *
 * The mode-specific code calculates its requested MCLK/BCLK before starting
 * this transaction. The transaction then owns any newly acquired source
 * reference and APLL side effects until it is committed or aborted.
 */
typedef struct {
    i2s_clock_src_t clk_src;        /*!< Normalized target clock source */
    bool source_acquired;           /*!< Whether this operation acquired a per-channel source reference */
#if SOC_I2S_SUPPORTS_APLL
    i2s_apll_operation_t apll;      /*!< APLL-specific transaction state */
#endif
} i2s_clock_src_transaction_t;

/**
 * @brief Acquire the target source and begin a clock-source transaction
 */
esp_err_t i2s_clock_src_acquire(i2s_chan_handle_t handle, i2s_clock_src_t clk_src,
                                bool clk_src_adjustable, i2s_clock_src_transaction_t *transaction);

/**
 * @brief Resolve the frequency of a prepared source clock, configuring APLL when selected and permitted
 *
 * @param handle        I2S channel handle
 * @param clk_src       clock source
 * @param clk_src_adjustable Whether the clock source frequency can be adjusted
 * @param mclk_freq_hz  Expected mclk frequency in Hz
 * @param transaction   Clock-source transaction containing any pending APLL side effects
 * @param clk_freq_hz   Actual source clock frequency
 * @return
 *      - ESP_OK: Source clock frequency obtained
 *      - ESP_ERR_INVALID_ARG: Invalid source clock frequency
 *      - ESP_ERR_INVALID_STATE: APLL resource conflict or access mode change
 */
esp_err_t i2s_resolve_source_clk_freq(i2s_chan_handle_t handle, i2s_clock_src_t clk_src,
                                      bool clk_src_adjustable, uint32_t mclk_freq_hz,
                                      i2s_clock_src_transaction_t *transaction, uint32_t *clk_freq_hz);

/**
 * @brief Commit the clock-source transaction and retain its acquired source
 */
void i2s_clock_src_commit(i2s_chan_handle_t handle, i2s_clock_src_transaction_t *transaction);

/**
 * @brief Abort the clock-source transaction and release any source acquired by it
 */
esp_err_t i2s_clock_src_abort(i2s_chan_handle_t handle, i2s_clock_src_transaction_t *transaction);

/**
 * @brief Whether the channel currently owns its clock source as adjustable APLL
 */
static inline bool i2s_channel_is_apll_adjustable(i2s_chan_handle_t handle)
{
#if SOC_I2S_SUPPORTS_APLL
    return handle->apll_adjustable;
#else
    (void)handle;
    return false;
#endif
}

/**
 * @brief Release the clock source owned by a channel
 *
 * @param handle            I2S channel handle
 * @param clk_src           Clock source owned by the channel
 * @param apll_adjustable   Whether the channel owns the source as adjustable APLL
 */
esp_err_t i2s_channel_release_clk_src(i2s_chan_handle_t handle, i2s_clock_src_t clk_src, bool apll_adjustable);

/**
 * @brief Release the clock source of the replaced clock configuration
 *
 * @note Call it after the new clock configuration has been applied. APLL ownership is kept
 *       when the new configuration still uses APLL.
 *
 * @param handle                I2S channel handle
 * @param old_clk_src           Clock source of the replaced configuration
 * @param old_apll_adjustable   Whether the replaced configuration owned adjustable APLL
 */
esp_err_t i2s_channel_release_replaced_clk_src(i2s_chan_handle_t handle, i2s_clock_src_t old_clk_src, bool old_apll_adjustable);

#if SOC_I2S_SUPPORTS_APLL
/**
 * @brief Check whether the channel uses controller-managed adjustable APLL
 *
 * @note STD and TDM channels share one controller-owned adjustable APLL reference.
 *       Other modes keep per-channel ownership.
 */
bool i2s_apll_is_controller_managed(i2s_chan_handle_t handle);

/**
 * @brief Begin a controller-managed adjustable APLL operation
 */
esp_err_t i2s_apll_controller_operation_begin(i2s_chan_handle_t handle, i2s_apll_operation_t *operation);

/**
 * @brief Resolve an APLL frequency according to the selected access mode
 */
esp_err_t i2s_apll_resolve_freq(i2s_chan_handle_t handle, bool clk_src_adjustable,
                                uint32_t mclk_freq_hz, i2s_apll_operation_t *operation,
                                uint32_t *real_freq_hz);

/**
 * @brief Commit an APLL operation after applying a valid I2S clock configuration
 */
void i2s_apll_operation_commit(i2s_chan_handle_t handle, i2s_apll_operation_t *operation);

/**
 * @brief Abort an APLL operation after an I2S clock configuration fails
 */
void i2s_apll_operation_abort(i2s_chan_handle_t handle, i2s_apll_operation_t *operation);
#endif

/**
 * @brief Check gpio validity and attach to corresponding signal
 *
 * @param handle        I2S channel handle
 * @param gpio          GPIO number
 * @param signal_idx    Signal index
 * @param is_input      Is input gpio
 * @param is_invert     Is invert gpio
 */
void i2s_gpio_check_and_set(i2s_chan_handle_t handle, int gpio, uint32_t signal_idx, bool is_input, bool is_invert);

/**
 * @brief Check gpio validity and output mclk signal
 *
 * @param handle        I2S channel handle
 * @param id            I2S port id
 * @param gpio_num      GPIO number
 * @param clk_src       The clock source of this I2S port
 * @param is_invert     Is invert the GPIO
 * @return
 *      - ESP_OK                Set mclk output gpio success
 *      - ESP_ERR_INVALID_ARG   Invalid GPIO number
 */
esp_err_t i2s_check_set_mclk(i2s_chan_handle_t handle, int id, int gpio_num, i2s_clock_src_t clk_src, bool is_invert);

/**
 * @brief Attach data out signal and data in signal to a same gpio
 *
 * @param handle        I2S channel handle
 * @param gpio          GPIO number
 * @param out_sig_idx   Data out signal index
 * @param in_sig_idx    Data in signal index
 */
void i2s_gpio_loopback_set(i2s_chan_handle_t handle, int gpio, uint32_t out_sig_idx, uint32_t in_sig_idx);

/**
 * @brief Reserve the GPIO that configured as I2S output signal
 *
 * @param handle    I2S channel handle
 * @param gpio_num  The output gpio number to be reserved
 */
void i2s_output_gpio_reserve(i2s_chan_handle_t handle, int gpio_num);

/**
 * @brief Revoke the GPIO that configured as I2S output signal
 *
 * @param handle    I2S channel handle
 * @param gpio_mask The output gpio mask to be revoked
 */
void i2s_output_gpio_revoke(i2s_chan_handle_t handle, uint64_t gpio_mask);

#if SOC_I2S_HW_VERSION_1
/**
 * @brief Change the port of the I2S channel
 *
 * @param handle        I2S channel handle
 * @param id            I2S port id
 * @param locked_controller Pointer to the controller currently locked by the caller.
 *                          On success, the lock is transferred to the target controller.
 * @return
 *      - ESP_OK                Change port success
 *      - ESP_ERR_NOT_FOUND     No available I2S port found
 */
esp_err_t i2s_channel_change_port(i2s_chan_handle_t handle, int id, i2s_controller_t **locked_controller);
#endif

#if CONFIG_PM_ENABLE
/**
 * @brief Select the target-specific power-management lock for a resolved clock source
 *
 * @param clk_src Resolved I2S clock source
 * @return Power-management lock type required while the clock source is in use
 */
esp_pm_lock_type_t i2s_clk_src_select_pm_lock(i2s_clock_src_t clk_src);

/**
 * @brief Select the power-management lock held while an I2S channel is enabled.
 *
 * A DMA buffer in PSRAM requires the maximum CPU frequency. Otherwise the lock
 * type is determined by the target-specific clock-source policy.
 */
esp_pm_lock_type_t i2s_select_pm_lock_type(bool dma_buf_in_psram, i2s_clock_src_t clk_src);
#endif

#ifdef __cplusplus
}
#endif
