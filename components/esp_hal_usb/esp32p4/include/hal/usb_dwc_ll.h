/*
 * SPDX-FileCopyrightText: 2020-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_attr.h"
#include "soc/usb_dwc_struct.h"
#include "hal/usb_dwc_types.h"
#include "hal/misc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------- Helper Macros ------------------------------ */

// Get USB hardware instance
#define USB_DWC_LL_GET_HW(num) (((num) == 1) ? &USB_DWC_FS : &USB_DWC_HS)

/* -----------------------------------------------------------------------------
--------------------------------- DWC Constants --------------------------------
----------------------------------------------------------------------------- */

#define USB_DWC_QTD_LIST_MEM_ALIGN              512
#define USB_DWC_FRAME_LIST_MEM_ALIGN            512        // The frame list needs to be 512 bytes aligned (contrary to the databook)
#define USB_DWC_CORE_REG_GSNPSID_4_20a          0x4F54420A // From 4.20a upward, the reset sequence is changed

/* -----------------------------------------------------------------------------
------------------------------- Global Registers -------------------------------
----------------------------------------------------------------------------- */

/*
 * Interrupt bit masks of the GINTSTS and GINTMSK registers
 */
#define USB_DWC_LL_INTR_CORE_WKUPINT        (1 << 31)
#define USB_DWC_LL_INTR_CORE_SESSREQINT     (1 << 30)
#define USB_DWC_LL_INTR_CORE_DISCONNINT     (1 << 29)
#define USB_DWC_LL_INTR_CORE_CONIDSTSCHNG   (1 << 28)
#define USB_DWC_LL_INTR_CORE_PTXFEMP        (1 << 26)
#define USB_DWC_LL_INTR_CORE_HCHINT         (1 << 25)
#define USB_DWC_LL_INTR_CORE_PRTINT         (1 << 24)
#define USB_DWC_LL_INTR_CORE_RESETDET       (1 << 23)
#define USB_DWC_LL_INTR_CORE_FETSUSP        (1 << 22)
#define USB_DWC_LL_INTR_CORE_INCOMPIP       (1 << 21)
#define USB_DWC_LL_INTR_CORE_INCOMPISOIN    (1 << 20)
#define USB_DWC_LL_INTR_CORE_OEPINT         (1 << 19)
#define USB_DWC_LL_INTR_CORE_IEPINT         (1 << 18)
#define USB_DWC_LL_INTR_CORE_EPMIS          (1 << 17)
#define USB_DWC_LL_INTR_CORE_EOPF           (1 << 15)
#define USB_DWC_LL_INTR_CORE_ISOOUTDROP     (1 << 14)
#define USB_DWC_LL_INTR_CORE_ENUMDONE       (1 << 13)
#define USB_DWC_LL_INTR_CORE_USBRST         (1 << 12)
#define USB_DWC_LL_INTR_CORE_USBSUSP        (1 << 11)
#define USB_DWC_LL_INTR_CORE_ERLYSUSP       (1 << 10)
#define USB_DWC_LL_INTR_CORE_GOUTNAKEFF     (1 << 7)
#define USB_DWC_LL_INTR_CORE_GINNAKEFF      (1 << 6)
#define USB_DWC_LL_INTR_CORE_NPTXFEMP       (1 << 5)
#define USB_DWC_LL_INTR_CORE_RXFLVL         (1 << 4)
#define USB_DWC_LL_INTR_CORE_SOF            (1 << 3)
#define USB_DWC_LL_INTR_CORE_OTGINT         (1 << 2)
#define USB_DWC_LL_INTR_CORE_MODEMIS        (1 << 1)
#define USB_DWC_LL_INTR_CORE_CURMOD         (1 << 0)

/*
 * Bit mask of interrupt generating bits of the the HPRT register. These bits
 * are ORd into the USB_DWC_LL_INTR_CORE_PRTINT interrupt.
 *
 * Note: Some fields of the HPRT are W1C (write 1 clear), this we cannot do a
 * simple read and write-back to clear the HPRT interrupt bits. Instead we need
 * a W1C mask the non-interrupt related bits
 */
#define USB_DWC_LL_HPRT_W1C_MSK             (0x2E)
#define USB_DWC_LL_HPRT_ENA_MSK             (0x04)
#define USB_DWC_LL_INTR_HPRT_PRTOVRCURRCHNG (1 << 5)
#define USB_DWC_LL_INTR_HPRT_PRTENCHNG      (1 << 3)
#define USB_DWC_LL_INTR_HPRT_PRTCONNDET     (1 << 1)

/*
 * Bit mask of channel interrupts (HCINTi and HCINTMSKi registers)
 *
 * Note: Under Scatter/Gather DMA mode, only the following interrupts can be unmasked
 * - DESC_LS_ROLL
 * - XCS_XACT_ERR (always unmasked)
 * - BNAINTR
 * - CHHLTD
 * - XFERCOMPL
 * The remaining interrupt bits will still be set (when the corresponding event occurs)
 * but will not generate an interrupt. Therefore we must proxy through the
 * USB_DWC_LL_INTR_CHAN_CHHLTD interrupt to check the other interrupt bits.
 *
 * Note: Bits 31:14 of the HCINTi/HCINTMSKi registers are reserved, so all defined
 * channel interrupts occupy bits 13:0 (i.e. the full set of interrupts is listed below).
 *
 * Interrupt availability by DMA mode (per the DWC_OTG databook):
 * - Available only in Scatter/Gather (Descriptor) DMA mode (reserved in Buffer DMA mode):
 *   DESC_LS_ROLL, XCS_XACT_ERR, BNAINTR (XCS_XACT_ERR and BNAINTR are not generated for isochronous channels)
 * - Available only in Buffer DMA mode (the interrupt is masked by the core in Scatter/Gather DMA mode):
 *   DATATGLERR, FRMOVRUN, XACTERR, NYET, ACK, NAK
 * - Status bit set in both DMA modes, but the interrupt cannot be unmasked in Scatter/Gather DMA
 *   mode (proxied through CHHLTD): BBLEER, STALL
 * - Available in both DMA modes:
 *   AHBERR, CHHLTD, XFERCOMPL
 */
#define USB_DWC_LL_INTR_CHAN_DESC_LS_ROLL   (1 << 13)  /**< Descriptor list rollover */
#define USB_DWC_LL_INTR_CHAN_XCS_XACT_ERR   (1 << 12)  /**< Excessive (3 consecutive) transaction errors */
#define USB_DWC_LL_INTR_CHAN_BNAINTR        (1 << 11)  /**< Buffer Not Available */
#define USB_DWC_LL_INTR_CHAN_DATATGLERR     (1 << 10)  /**< Data toggle error */
#define USB_DWC_LL_INTR_CHAN_FRMOVRUN       (1 << 9)   /**< Frame overrun */
#define USB_DWC_LL_INTR_CHAN_BBLEER         (1 << 8)   /**< Babble error */
#define USB_DWC_LL_INTR_CHAN_XACTERR        (1 << 7)   /**< Transaction error (CRC failure, timeout, bit stuff error, false EOP) */
#define USB_DWC_LL_INTR_CHAN_NYET           (1 << 6)   /**< NYET response received */
#define USB_DWC_LL_INTR_CHAN_ACK            (1 << 5)   /**< ACK response received/transmitted */
#define USB_DWC_LL_INTR_CHAN_NAK            (1 << 4)   /**< NAK response received */
#define USB_DWC_LL_INTR_CHAN_STALL          (1 << 3)   /**< STALL response received */
#define USB_DWC_LL_INTR_CHAN_AHBERR         (1 << 2)   /**< AHB error during AHB read/write */
#define USB_DWC_LL_INTR_CHAN_CHHLTD         (1 << 1)   /**< Channel halted */
#define USB_DWC_LL_INTR_CHAN_XFERCOMPL      (1 << 0)   /**< Transfer completed */

/*
 * OTG mode configuration values for the GHWCFG2 register
 */
#define USB_DWC_LL_GHWCFG_OTG_MODE_HNP_SRP_OTG 0
#define USB_DWC_LL_GHWCFG_OTG_MODE_SRP_OTG     1
#define USB_DWC_LL_GHWCFG_OTG_MODE_OTG         2
#define USB_DWC_LL_GHWCFG_OTG_MODE_SRP_DEVICE  3
#define USB_DWC_LL_GHWCFG_OTG_MODE_DEVICE      4
#define USB_DWC_LL_GHWCFG_OTG_MODE_SRP_HOST    5
#define USB_DWC_LL_GHWCFG_OTG_MODE_HOST        6

/*
 * QTD (Queue Transfer Descriptor) structure used in Scatter/Gather DMA mode.
 * Each QTD describes one transfer. Scatter gather mode will automatically split
 * a transfer into multiple MPS packets. Each QTD is 64bits in size
 *
 * Note: The status information part of the QTD is interpreted differently depending
 * on IN or OUT, and ISO or non-ISO
 */
typedef struct {
    union {
        struct {
            uint32_t xfer_size: 17;
            uint32_t aqtd_offset: 6;
            uint32_t aqtd_valid: 1;
            uint32_t reserved_24: 1;
            uint32_t intr_cplt: 1;
            uint32_t eol: 1;
            uint32_t reserved_27: 1;
            uint32_t rx_status: 2;
            uint32_t reserved_30: 1;
            uint32_t active: 1;
        } in_non_iso;
        struct {
            uint32_t xfer_size: 12;
            uint32_t reserved_12_24: 13;
            uint32_t intr_cplt: 1;
            uint32_t reserved_26_27: 2;
            uint32_t rx_status: 2;
            uint32_t reserved_30: 1;
            uint32_t active: 1;
        } in_iso;
        struct {
            uint32_t xfer_size: 17;
            uint32_t reserved_17_23: 7;
            uint32_t is_setup: 1;
            uint32_t intr_cplt: 1;
            uint32_t eol: 1;
            uint32_t reserved_27: 1;
            uint32_t tx_status: 2;
            uint32_t reserved_30: 1;
            uint32_t active: 1;
        } out_non_iso;
        struct {
            uint32_t xfer_size: 12;
            uint32_t reserved_12_24: 13;
            uint32_t intr_cplt: 1;
            uint32_t eol: 1;
            uint32_t reserved_27: 1;
            uint32_t tx_status: 2;
            uint32_t reserved_30: 1;
            uint32_t active: 1;
        } out_iso;
        uint32_t buffer_status_val;
    };
    uint8_t *buffer;
} usb_dwc_ll_dma_qtd_t;

/* -----------------------------------------------------------------------------
------------------------------- Global Registers -------------------------------
----------------------------------------------------------------------------- */

// --------------------------- GAHBCFG Register --------------------------------

static inline void usb_dwc_ll_gahbcfg_en_dma_mode(usb_dwc_dev_t *hw)
{
    hw->gahbcfg_reg.dmaen = 1;
}

static inline void usb_dwc_ll_gahbcfg_en_slave_mode(usb_dwc_dev_t *hw)
{
    hw->gahbcfg_reg.dmaen = 0;
}

static inline void usb_dwc_ll_gahbcfg_set_hbstlen(usb_dwc_dev_t *hw, uint32_t burst_len)
{
    hw->gahbcfg_reg.hbstlen = burst_len;
}

static inline void usb_dwc_ll_gahbcfg_en_global_intr(usb_dwc_dev_t *hw)
{
    hw->gahbcfg_reg.glbllntrmsk = 1;
}

static inline void usb_dwc_ll_gahbcfg_dis_global_intr(usb_dwc_dev_t *hw)
{
    hw->gahbcfg_reg.glbllntrmsk = 0;
}

// --------------------------- GUSBCFG Register --------------------------------

static inline void usb_dwc_ll_gusbcfg_force_host_mode(usb_dwc_dev_t *hw)
{
    hw->gusbcfg_reg.forcehstmode = 1;
}

static inline void usb_dwc_ll_gusbcfg_set_hnp_cap(usb_dwc_dev_t *hw, bool hnp_cap)
{
    hw->gusbcfg_reg.hnpcap = hnp_cap;
}

static inline void usb_dwc_ll_gusbcfg_set_srp_cap(usb_dwc_dev_t *hw, bool srp_cap)
{
    hw->gusbcfg_reg.srpcap = srp_cap;
}

static inline void usb_dwc_ll_gusbcfg_set_timeout_cal(usb_dwc_dev_t *hw, uint8_t tout_cal)
{
    hw->gusbcfg_reg.toutcal = tout_cal;
}

static inline void usb_dwc_ll_gusbcfg_set_utmi_phy(usb_dwc_dev_t *hw)
{
    hw->gusbcfg_reg.phyif = 1;       // 16 bits interface
    hw->gusbcfg_reg.ulpiutmisel = 0; // UTMI+
    hw->gusbcfg_reg.physel = 0;      // HS PHY
}

// --------------------------- GRSTCTL Register --------------------------------

static inline bool usb_dwc_ll_grstctl_is_ahb_idle(usb_dwc_dev_t *hw)
{
    return hw->grstctl_reg.ahbidle;
}

static inline bool usb_dwc_ll_grstctl_is_dma_req_in_progress(usb_dwc_dev_t *hw)
{
    return hw->grstctl_reg.dmareq;
}

static inline void usb_dwc_ll_grstctl_flush_nptx_fifo(usb_dwc_dev_t *hw)
{
    hw->grstctl_reg.txfnum = 0;     //Set the TX FIFO number to 0 to select the non-periodic TX FIFO
    hw->grstctl_reg.txfflsh = 1;    //Flush the selected TX FIFO
    //Wait for the flushing to complete
    while (hw->grstctl_reg.txfflsh) {
        ;
    }
}

static inline void usb_dwc_ll_grstctl_flush_ptx_fifo(usb_dwc_dev_t *hw)
{
    hw->grstctl_reg.txfnum = 1;     //Set the TX FIFO number to 1 to select the periodic TX FIFO
    hw->grstctl_reg.txfflsh = 1;    //FLush the select TX FIFO
    //Wait for the flushing to complete
    while (hw->grstctl_reg.txfflsh) {
        ;
    }
}

static inline void usb_dwc_ll_grstctl_flush_rx_fifo(usb_dwc_dev_t *hw)
{
    hw->grstctl_reg.rxfflsh = 1;
    //Wait for the flushing to complete
    while (hw->grstctl_reg.rxfflsh) {
        ;
    }
}

static inline void usb_dwc_ll_grstctl_reset_frame_counter(usb_dwc_dev_t *hw)
{
    hw->grstctl_reg.frmcntrrst = 1;
}

static inline void usb_dwc_ll_grstctl_core_soft_reset(usb_dwc_dev_t *hw)
{
    const uint32_t gnspsid = hw->gsnpsid_reg.val;

    // Start core soft reset
    hw->grstctl_reg.csftrst = 1;

    // Wait for the reset to complete
    if (gnspsid < USB_DWC_CORE_REG_GSNPSID_4_20a) {
        // Version < 4.20a
        while (hw->grstctl_reg.csftrst) {
            ;
        }
    } else {
        // Version >= 4.20a
        while (!(hw->grstctl_reg.csftrstdone)) {
            ;
        }
        usb_dwc_grstctl_reg_t grstctl;
        grstctl.val = hw->grstctl_reg.val;
        grstctl.csftrst     = 0; // Clear RESET bit once reset is done
        grstctl.csftrstdone = 1; // Write 1 to clear RESET_DONE bit
        hw->grstctl_reg.val = grstctl.val;
    }
}

// --------------------------- GINTSTS Register --------------------------------

/**
 * @brief Reads and clears the global interrupt register
 *
 * @param hw Start address of the DWC_OTG registers
 * @return uint32_t Mask of interrupts
 */
static inline uint32_t usb_dwc_ll_gintsts_read_and_clear_intrs(usb_dwc_dev_t *hw)
{
    usb_dwc_gintsts_reg_t gintsts;
    gintsts.val = hw->gintsts_reg.val;
    hw->gintsts_reg.val = gintsts.val;  //Write back to clear
    return gintsts.val;
}

/**
 * @brief Clear specific interrupts
 *
 * @param hw Start address of the DWC_OTG registers
 * @param intr_msk Mask of interrupts to clear
 */
static inline void usb_dwc_ll_gintsts_clear_intrs(usb_dwc_dev_t *hw, uint32_t intr_msk)
{
    //All GINTSTS fields are either W1C or read only. So safe to write directly
    hw->gintsts_reg.val = intr_msk;
}

/**
 * @brief Reads the pending interrupts, i.e. those which are both asserted and unmasked
 *
 * @param hw Start address of the DWC_OTG registers
 * @return uint32_t Mask of pending interrupts
 */
static inline uint32_t usb_dwc_ll_gintsts_read_pending_intrs(usb_dwc_dev_t *hw)
{
    return hw->gintsts_reg.val & hw->gintmsk_reg.val;
}

// --------------------------- GINTMSK Register --------------------------------

static inline void usb_dwc_ll_gintmsk_en_intrs(usb_dwc_dev_t *hw, uint32_t intr_mask)
{
    hw->gintmsk_reg.val |= intr_mask;
}

static inline void usb_dwc_ll_gintmsk_dis_intrs(usb_dwc_dev_t *hw, uint32_t intr_mask)
{
    hw->gintmsk_reg.val &= ~intr_mask;
}

// --------------------------- GRXFSIZ Register --------------------------------

static inline void usb_dwc_ll_grxfsiz_set_fifo_size(usb_dwc_dev_t *hw, uint32_t num_lines)
{
    //Set size in words
    HAL_FORCE_MODIFY_U32_REG_FIELD(hw->grxfsiz_reg, rxfdep, num_lines);
}

// -------------------------- GNPTXFSIZ Register -------------------------------

static inline void usb_dwc_ll_gnptxfsiz_set_fifo_size(usb_dwc_dev_t *hw, uint32_t addr, uint32_t num_lines)
{
    usb_dwc_gnptxfsiz_reg_t gnptxfsiz;
    gnptxfsiz.val = hw->gnptxfsiz_reg.val;
    HAL_FORCE_MODIFY_U32_REG_FIELD(gnptxfsiz, nptxfstaddr, addr);
    HAL_FORCE_MODIFY_U32_REG_FIELD(gnptxfsiz, nptxfdep, num_lines);
    hw->gnptxfsiz_reg.val = gnptxfsiz.val;
}

// --------------------------- GSNPSID Register --------------------------------

static inline uint32_t usb_dwc_ll_gsnpsid_get_id(usb_dwc_dev_t *hw)
{
    return hw->gsnpsid_reg.val;
}

// --------------------------- GHWCFGx Register --------------------------------

static inline void usb_dwc_ll_ghwcfg_get_hnp_srp_cap(usb_dwc_dev_t *hw, bool *hnp_cap, bool *srp_cap)
{
    const uint32_t otg_mode = hw->ghwcfg2_reg.otgmode;

    if (otg_mode == USB_DWC_LL_GHWCFG_OTG_MODE_HNP_SRP_OTG) {
        *hnp_cap = true;
        *srp_cap = true;
    } else if (otg_mode == USB_DWC_LL_GHWCFG_OTG_MODE_SRP_OTG ||
               otg_mode == USB_DWC_LL_GHWCFG_OTG_MODE_SRP_DEVICE ||
               otg_mode == USB_DWC_LL_GHWCFG_OTG_MODE_SRP_HOST) {
        *hnp_cap = false;
        *srp_cap = true;
    } else {
        *hnp_cap = false;
        *srp_cap = false;
    }
}

static inline unsigned usb_dwc_ll_ghwcfg_get_fifo_depth(usb_dwc_dev_t *hw)
{
    return hw->ghwcfg3_reg.dfifodepth;
}

/**
 * @brief Get transfer size counter width
 *
 * For each transfer, the USB-DWC core keeps track of number of bytes for the particular transfer.
 * Hence, maximum transfer size is limited by (2^xfer_size_width - 1) bytes
 *
 * Minimum transfer size counter width is 11. So value of 0 of xfersizewidth field in the register must be interpreted as 11.
 *
 * @see USB-DWC databook Table 5-26
 * @param[in] hw Start address of the DWC_OTG registers
 * @return Effective bitwidth of the transfer size counter
 */
static inline unsigned usb_dwc_ll_ghwcfg_get_xfer_size_width(usb_dwc_dev_t *hw)
{
    return hw->ghwcfg3_reg.xfersizewidth + 11;
}

/**
 * @brief Get packet counter width
 *
 * For each transfer, the USB-DWC core keeps track of the number of packets needed for the particular transfer
 * and its endpoint's Maximum Packet Size.
 * Hence, maximum transfer size is limited by MPS * (2^packet_counter_width - 1)
 *
 * Minimum packet counter width is 4. So value of 0 of pktsizewidth field in the register must be interpreted as 4.
 *
 * @see USB-DWC databook Table 5-26
 * @param[in] hw Start address of the DWC_OTG registers
 * @return Effective bitwidth of the packet counter
 */
static inline unsigned usb_dwc_ll_ghwcfg_get_packet_size_width(usb_dwc_dev_t *hw)
{
    return hw->ghwcfg3_reg.pktsizewidth + 4;
}

static inline unsigned usb_dwc_ll_ghwcfg_get_hsphy_type(usb_dwc_dev_t *hw)
{
    return hw->ghwcfg2_reg.hsphytype;
}

static inline unsigned usb_dwc_ll_ghwcfg_get_channel_num(usb_dwc_dev_t *hw)
{
    return hw->ghwcfg2_reg.numhstchnl + 1;
}

// --------------------------- HPTXFSIZ Register -------------------------------

static inline void usb_dwc_ll_hptxfsiz_set_ptx_fifo_size(usb_dwc_dev_t *hw, uint32_t addr, uint32_t num_lines)
{
    usb_dwc_hptxfsiz_reg_t hptxfsiz;
    hptxfsiz.val = hw->hptxfsiz_reg.val;
    HAL_FORCE_MODIFY_U32_REG_FIELD(hptxfsiz, ptxfstaddr, addr);
    HAL_FORCE_MODIFY_U32_REG_FIELD(hptxfsiz, ptxfsize, num_lines);
    hw->hptxfsiz_reg.val = hptxfsiz.val;
}

/* -----------------------------------------------------------------------------
-------------------------------- Host Registers --------------------------------
----------------------------------------------------------------------------- */

// ----------------------------- HCFG Register ---------------------------------

static inline void usb_dwc_ll_hcfg_en_perio_sched(usb_dwc_dev_t *hw)
{
    hw->hcfg_reg.perschedena = 1;
}

static inline void usb_dwc_ll_hcfg_dis_perio_sched(usb_dwc_dev_t *hw)
{
    hw->hcfg_reg.perschedena = 0;
}

/**
 * Sets the length of the frame list
 *
 * @param num_entires Number of entries in the frame list
 */
static inline void usb_dwc_ll_hcfg_set_num_frame_list_entries(usb_dwc_dev_t *hw, usb_hal_frame_list_len_t num_entries)
{
    uint32_t frlisten;
    switch (num_entries) {
    case USB_HAL_FRAME_LIST_LEN_8:
        frlisten = 0;
        break;
    case USB_HAL_FRAME_LIST_LEN_16:
        frlisten = 1;
        break;
    case USB_HAL_FRAME_LIST_LEN_32:
        frlisten = 2;
        break;
    default: //USB_HAL_FRAME_LIST_LEN_64
        frlisten = 3;
        break;
    }
    hw->hcfg_reg.frlisten = frlisten;
}

/**
 * @brief Enable Scatter-Gather (Descriptor) DMA mode
 *
 * Sets the HCFG.descdma bit to select Scatter-Gather (Descriptor) DMA instead of Buffer DMA.
 * In Scatter-Gather DMA mode, each host channel uses a QTD descriptor list pointed to by HCDMA,
 * rather than HCTSIZ.xfersize for the transfer length and HCDMA for the buffer address.
 *
 * @attention Must be called before any host channel transfers are started, typically from
 *            usb_dwc_hal_port_enable(). Mutually exclusive with usb_dwc_ll_hcfg_en_buffer_dma().
 *
 * @param[in] hw Start address of the DWC_OTG registers
 */
static inline void usb_dwc_ll_hcfg_en_scatt_gatt_dma(usb_dwc_dev_t *hw)
{
    hw->hcfg_reg.descdma = 1;
}

/**
 * @brief Enable Buffer DMA mode
 *
 * Clears the HCFG.descdma bit to select Buffer DMA instead of Scatter-Gather (Descriptor) DMA.
 * In Buffer DMA mode, each host channel uses HCTSIZ.xfersize for the transfer length and
 * HCDMA for the buffer address, rather than a QTD descriptor list.
 *
 * @attention Must be called before any host channel transfers are started, typically from
 *            usb_dwc_hal_port_enable(). Mutually exclusive with usb_dwc_ll_hcfg_en_scatt_gatt_dma().
 *
 * @param[in] hw Start address of the DWC_OTG registers
 */
static inline void usb_dwc_ll_hcfg_en_buffer_dma(usb_dwc_dev_t *hw)
{
    hw->hcfg_reg.descdma = 0;
}

static inline void usb_dwc_ll_hcfg_set_fsls_supp_only(usb_dwc_dev_t *hw)
{
    hw->hcfg_reg.fslssupp = 1;
}

/**
 * @brief Set FSLS PHY clock
 *
 * @attention This function should only be called if FSLS PHY is selected
 * @param[in] hw    Start address of the DWC_OTG registers
 */
static inline void usb_dwc_ll_hcfg_set_fsls_phy_clock(usb_dwc_dev_t *hw)
{
    /*
    Indicate to the OTG core what speed the PHY clock is at
    Note: FSLS PHY has an implicit 8 divider applied when in LS mode,
          so the values of FSLSPclkSel and FrInt have to be adjusted accordingly.
    */
    usb_dwc_speed_t speed = (usb_dwc_speed_t)hw->hprt_reg.prtspd;
    hw->hcfg_reg.fslspclksel = (speed == USB_DWC_SPEED_FULL) ? 1 : 2;
}

// ----------------------------- HFIR Register ---------------------------------

/**
 * @brief Set Frame Interval
 *
 * @attention This function should only be called if FSLS PHY is selected
 * @param[in] hw    Start address of the DWC_OTG registers
 */
static inline void usb_dwc_ll_hfir_set_frame_interval(usb_dwc_dev_t *hw)
{
    usb_dwc_hfir_reg_t hfir;
    hfir.val = hw->hfir_reg.val;
    hfir.hfirrldctrl = 0;       // Disable dynamic loading
    /*
    Set frame interval to be equal to 1ms
    Note: FSLS PHY has an implicit 8 divider applied when in LS mode,
          so the values of FSLSPclkSel and FrInt have to be adjusted accordingly.
    */
    usb_dwc_speed_t speed = (usb_dwc_speed_t)hw->hprt_reg.prtspd;
    hfir.frint = (speed == USB_DWC_SPEED_FULL) ? 48000 : 6000;
    hw->hfir_reg.val = hfir.val;
}

// ----------------------------- HFNUM Register --------------------------------

// HFNUM.FrNum is a 14-bit counter that wraps from 0x3FFF to 0.
#define USB_DWC_LL_HFNUM_FRAME_COUNT    (1U << 14)

static inline uint32_t usb_dwc_ll_hfnum_get_frame_time_rem(usb_dwc_dev_t *hw)
{
    return HAL_FORCE_READ_U32_REG_FIELD(hw->hfnum_reg, frrem);
}

static inline uint32_t usb_dwc_ll_hfnum_get_frame_num(usb_dwc_dev_t *hw)
{
    return hw->hfnum_reg.frnum;
}

// ---------------------------- HPTXSTS Register -------------------------------

static inline uint32_t usb_dwc_ll_hptxsts_get_ptxq_top(usb_dwc_dev_t *hw)
{
    return HAL_FORCE_READ_U32_REG_FIELD(hw->hptxsts_reg, ptxqtop);
}

static inline uint32_t usb_dwc_ll_hptxsts_get_ptxq_space_avail(usb_dwc_dev_t *hw)
{
    return hw->hptxsts_reg.ptxqspcavail;
}

static inline uint32_t usb_dwc_ll_ptxsts_get_ptxf_space_avail(usb_dwc_dev_t *hw)
{
    return HAL_FORCE_READ_U32_REG_FIELD(hw->hptxsts_reg, ptxfspcavail);
}

// ----------------------------- HAINT Register --------------------------------

static inline uint32_t usb_dwc_ll_haint_get_chan_intrs(usb_dwc_dev_t *hw)
{
    return HAL_FORCE_READ_U32_REG_FIELD(hw->haint_reg, haint);
}

// --------------------------- HAINTMSK Register -------------------------------

static inline void usb_dwc_ll_haintmsk_en_chan_intr(usb_dwc_dev_t *hw, uint32_t mask)
{

    hw->haintmsk_reg.val |= mask;
}

static inline void usb_dwc_ll_haintmsk_dis_chan_intr(usb_dwc_dev_t *hw, uint32_t mask)
{
    hw->haintmsk_reg.val &= ~mask;
}

// --------------------------- HFLBAddr Register -------------------------------

/**
 * @brief Set the base address of the scheduling frame list
 *
 * @note For some reason, this address must be 512 bytes aligned or else a bunch of frames will not be scheduled when
 *       the frame list rolls over. However, according to the databook, there is no mention of the HFLBAddr needing to
 *       be aligned.
 *
 * @param hw Start address of the DWC_OTG registers
 * @param addr Base address of the scheduling frame list
 */
static inline void usb_dwc_ll_hflbaddr_set_base_addr(usb_dwc_dev_t *hw, uint32_t addr)
{
    hw->hflbaddr_reg.hflbaddr = addr;
}

/**
 * @brief Get the base address of the scheduling frame list
 *
 * @param hw Start address of the DWC_OTG registers
 * @return uint32_t Base address of the scheduling frame list
 */
static inline uint32_t usb_dwc_ll_hflbaddr_get_base_addr(usb_dwc_dev_t *hw)
{
    return hw->hflbaddr_reg.hflbaddr;
}

// ----------------------------- HPRT Register ---------------------------------

static inline usb_dwc_speed_t usb_dwc_ll_hprt_get_speed(usb_dwc_dev_t *hw)
{
    return (usb_dwc_speed_t)hw->hprt_reg.prtspd;
}

static inline uint32_t usb_dwc_ll_hprt_get_test_ctl(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prttstctl;
}

static inline void usb_dwc_ll_hprt_set_test_ctl(usb_dwc_dev_t *hw, uint32_t test_mode)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prttstctl = test_mode;
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_W1C_MSK);
}

static inline void usb_dwc_ll_hprt_en_pwr(usb_dwc_dev_t *hw)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prtpwr = 1;
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_W1C_MSK);
}

static inline void usb_dwc_ll_hprt_dis_pwr(usb_dwc_dev_t *hw)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prtpwr = 0;
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_W1C_MSK);
}

static inline uint32_t usb_dwc_ll_hprt_get_pwr_line_status(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prtlnsts;
}

static inline void usb_dwc_ll_hprt_set_port_reset(usb_dwc_dev_t *hw, bool reset)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prtrst = reset;
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_W1C_MSK);
}

static inline bool usb_dwc_ll_hprt_get_port_reset(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prtrst;
}

static inline void usb_dwc_ll_hprt_set_port_suspend(usb_dwc_dev_t *hw)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prtsusp = 1;
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_W1C_MSK);
}

static inline bool usb_dwc_ll_hprt_get_port_suspend(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prtsusp;
}

static inline void usb_dwc_ll_hprt_set_port_resume(usb_dwc_dev_t *hw)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prtres = 1;
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_W1C_MSK);
}

static inline void usb_dwc_ll_hprt_clr_port_resume(usb_dwc_dev_t *hw)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prtres = 0;
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_W1C_MSK);
}

static inline bool usb_dwc_ll_hprt_get_port_resume(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prtres;
}

static inline bool usb_dwc_ll_hprt_get_port_overcur(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prtovrcurract;
}

static inline bool usb_dwc_ll_hprt_get_port_en(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prtena;
}

static inline void usb_dwc_ll_hprt_port_dis(usb_dwc_dev_t *hw)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hprt.prtena = 1;        //W1C to disable
    //we want to W1C ENA but not W1C the interrupt bits
    hw->hprt_reg.val = hprt.val & ((~USB_DWC_LL_HPRT_W1C_MSK) | USB_DWC_LL_HPRT_ENA_MSK);
}

static inline bool usb_dwc_ll_hprt_get_conn_status(usb_dwc_dev_t *hw)
{
    return hw->hprt_reg.prtconnsts;
}

static inline uint32_t usb_dwc_ll_hprt_intr_read_and_clear(usb_dwc_dev_t *hw)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    //We want to W1C the interrupt bits but not that ENA
    hw->hprt_reg.val = hprt.val & (~USB_DWC_LL_HPRT_ENA_MSK);
    //Return only the interrupt bits
    return (hprt.val & (USB_DWC_LL_HPRT_W1C_MSK & ~(USB_DWC_LL_HPRT_ENA_MSK)));
}

static inline void usb_dwc_ll_hprt_intr_clear(usb_dwc_dev_t *hw, uint32_t intr_mask)
{
    usb_dwc_hprt_reg_t hprt;
    hprt.val = hw->hprt_reg.val;
    hw->hprt_reg.val = ((hprt.val & ~USB_DWC_LL_HPRT_ENA_MSK) & ~USB_DWC_LL_HPRT_W1C_MSK) | intr_mask;
}

//Per Channel registers

// --------------------------- HCCHARi Register --------------------------------

static inline void usb_dwc_ll_hcchar_enable_chan(volatile usb_dwc_host_chan_regs_t *chan)
{
    chan->hcchar_reg.chena = 1;
}

static inline bool usb_dwc_ll_hcchar_chan_is_enabled(volatile usb_dwc_host_chan_regs_t *chan)
{
    return chan->hcchar_reg.chena;
}

static inline void usb_dwc_ll_hcchar_disable_chan(volatile usb_dwc_host_chan_regs_t *chan)
{
    chan->hcchar_reg.chdis = 1;
}

static inline void usb_dwc_ll_hcchar_set_odd_frame(volatile usb_dwc_host_chan_regs_t *chan)
{
    chan->hcchar_reg.oddfrm = 1;
}

static inline void usb_dwc_ll_hcchar_set_even_frame(volatile usb_dwc_host_chan_regs_t *chan)
{
    chan->hcchar_reg.oddfrm = 0;
}

static inline void usb_dwc_ll_hcchar_set_dev_addr(volatile usb_dwc_host_chan_regs_t *chan, uint32_t addr)
{
    chan->hcchar_reg.devaddr = addr;
}

static inline void usb_dwc_ll_hcchar_set_ep_type(volatile usb_dwc_host_chan_regs_t *chan, usb_dwc_xfer_type_t type)
{
    chan->hcchar_reg.eptype = (uint32_t)type;
}

//Indicates whether channel is commuunicating with a LS device connected via a FS hub. Setting this bit to 1 will cause
//each packet to be preceded by a PREamble packet
static inline void usb_dwc_ll_hcchar_set_lspddev(volatile usb_dwc_host_chan_regs_t *chan, bool is_ls)
{
    chan->hcchar_reg.lspddev = is_ls;
}

static inline void usb_dwc_ll_hcchar_set_dir(volatile usb_dwc_host_chan_regs_t *chan, bool is_in)
{
    chan->hcchar_reg.epdir = is_in;
}

static inline void usb_dwc_ll_hcchar_set_ep_num(volatile usb_dwc_host_chan_regs_t *chan, uint32_t num)
{
    chan->hcchar_reg.epnum = num;
}

static inline void usb_dwc_ll_hcchar_set_mps(volatile usb_dwc_host_chan_regs_t *chan, uint32_t mps)
{
    chan->hcchar_reg.mps = mps;
}

/**
 * @brief Set the Multi Count / Error Count (MC/EC) field of a host channel
 *
 * For non-periodic transfers in DMA mode, this field specifies the number of packets the internal
 * DMA engine fetches for the channel before it changes arbitration. For periodic transfers (when
 * split is disabled), it is the number of transactions to issue per microframe.
 *
 * The reset value 2'b00 is Reserved and yields undefined results, so this field must always be
 * programmed to a non-zero value (1..3) before enabling the channel.
 *
 * @see USB-DWC databook §5.4.37 (HCCHARi, MC/EC field)
 *
 * @param[in] chan Channel registers
 * @param[in] mc   Multi/Error count (valid range 1..3)
 */
static inline void usb_dwc_ll_hcchar_set_multi_count(volatile usb_dwc_host_chan_regs_t *chan, uint32_t mc)
{
    chan->hcchar_reg.ec = mc;
}

static inline void usb_dwc_ll_hcchar_init(volatile usb_dwc_host_chan_regs_t *chan, int dev_addr, int ep_num, int mps, usb_dwc_xfer_type_t type, bool is_in, bool is_ls)
{
    //Sets all persistent fields of the channel over its lifetimez
    usb_dwc_ll_hcchar_set_dev_addr(chan, dev_addr);
    usb_dwc_ll_hcchar_set_ep_type(chan, type);
    usb_dwc_ll_hcchar_set_lspddev(chan, is_ls);
    usb_dwc_ll_hcchar_set_dir(chan, is_in);
    usb_dwc_ll_hcchar_set_ep_num(chan, ep_num);
    usb_dwc_ll_hcchar_set_mps(chan, mps);
}

// ---------------------------- HCINTi Register --------------------------------

static inline uint32_t usb_dwc_ll_hcint_read_and_clear_intrs(volatile usb_dwc_host_chan_regs_t *chan)
{
    usb_dwc_hcint_reg_t hcint;
    hcint.val = chan->hcint_reg.val;
    chan->hcint_reg.val = hcint.val;
    return hcint.val;
}

// --------------------------- HCINTMSKi Register ------------------------------

static inline void usb_dwc_ll_hcintmsk_set_intr_mask(volatile usb_dwc_host_chan_regs_t *chan, uint32_t mask)
{
    chan->hcintmsk_reg.val = mask;
}

// ---------------------------- HCTSIZi Register -------------------------------

/**
 * @brief Initialize the HCTSIZ register for Scatter-Gather (Descriptor) DMA mode
 *
 * Sets default channel transfer parameters when a host channel is allocated in Scatter-Gather DMA mode.
 * Unlike usb_dwc_ll_hctsiz_init_buffer_dma(), this function configures SCHED_INFO in xfersize[7:0],
 * because in Descriptor DMA mode the transfer byte count is held in the QTD descriptors instead.
 *
 * @param[in] chan Channel registers
 */
static inline void usb_dwc_ll_hctsiz_init_desc_dma(volatile usb_dwc_host_chan_regs_t *chan)
{
    usb_dwc_hctsiz_reg_t hctsiz;
    hctsiz.val = chan->hctsiz_reg.val;
    hctsiz.dopng = 0;         // Don't do ping
    hctsiz.pid = 0;           // Set PID to DATA0
    /*
     * Set SCHED_INFO which occupies xfersize[7:0]
     *
     * Although the hardware documentation suggests that SCHED_INFO is only used for periodic channels,
     * empirical evidence shows that omitting this configuration on non-periodic channels can cause them to freeze.
     * Therefore, we set this field for all channels to ensure reliable operation.
     */
    hctsiz.xfersize |= 0xFF;
    chan->hctsiz_reg.val = hctsiz.val;
}

/**
 * @brief Initialize the HCTSIZ register for Buffer DMA mode
 *
 * Sets default channel transfer parameters when a host channel is allocated in Buffer DMA mode.
 * Unlike usb_dwc_ll_hctsiz_init_desc_dma(), this function does not configure SCHED_INFO in xfersize,
 * because in Buffer DMA mode the xfersize field holds the actual transfer byte count.
 *
 * @param[in] chan Channel registers
 */
static inline void usb_dwc_ll_hctsiz_init_buffer_dma(volatile usb_dwc_host_chan_regs_t *chan)
{
    usb_dwc_hctsiz_reg_t hctsiz;
    hctsiz.val = chan->hctsiz_reg.val;
    hctsiz.dopng = 0;         // Don't do ping
    hctsiz.pid = 0;           // Set PID to DATA0
    chan->hctsiz_reg.val = hctsiz.val;
}

/**
 * @brief Set the HCTSIZ PID field
 *
 * Programs the data PID of the channel's next transaction. The core maintains the field for the rest of the transfer
 * (DWC_otg databook §5.4.41), so reprogramming is only required when a specific starting PID is needed.
 *
 * @note The HCTSIZ PID encoding is non-contiguous (0=DATA0, 1=DATA2, 2=DATA1, 3=MDATA/SETUP),
 * so the logical PID cannot be written directly; a map converts it to the register value.
 * @note Scatter/Gather DMA: Control transfer's SETUP PID is carried by the QTD descriptor, thus only DATA0/DATA1 shall be used
 * @note Buffer DMA: Buffer DMA programs the control stage PIDs in HCTSIZ directly, hence all 3 PIDs DATA0/DATA1/SETUP shall be used.
 * @note DATA2 (reg 1) is reserved for high-bandwidth isochronous transfers, which are not supported
 * yet, so no logical DATA2 value exists. Extend the logical PID numbering and this map when
 * high-bandwidth isochronous support is added.
 *
 * @param[in] chan     Channel registers
 * @param[in] data_pid Logical PID: 0=DATA0, 1=DATA1, 2=SETUP
 */
static inline void usb_dwc_ll_hctsiz_set_pid(volatile usb_dwc_host_chan_regs_t *chan, uint32_t data_pid)
{
    static const uint32_t map[] = { 0, 2, 3 };  // Logical DATA0/DATA1/SETUP to HCTSIZ.pid encoding
    chan->hctsiz_reg.pid = map[data_pid];
}

/**
 * @brief Get the HCTSIZ PID field
 *
 * Inverse of usb_dwc_ll_hctsiz_set_pid(): converts the non-contiguous register encoding
 * (0=DATA0, 2=DATA1, 3=SETUP) back to the logical PID.
 *
 * @note DATA2 (reg 1) is reserved for high-bandwidth isochronous transfers, which are not
 * supported yet: it currently has no logical representation and is mapped to DATA0 as a
 * placeholder. Give DATA2 a logical value and update this map when high-bandwidth
 * isochronous support is added.
 *
 * @param[in] chan Channel registers
 * @return Logical PID: 0=DATA0, 1=DATA1, 2=SETUP
 */
static inline uint32_t usb_dwc_ll_hctsiz_get_pid(volatile usb_dwc_host_chan_regs_t *chan)
{
    static const uint32_t map[] = { 0, 0, 1, 2 };  // HCTSIZ.pid encoding to logical PID (index 1 = DATA2, see note above)
    return map[chan->hctsiz_reg.pid];
}

static inline void usb_dwc_ll_hctsiz_set_qtd_list_len(volatile usb_dwc_host_chan_regs_t *chan, int qtd_list_len)
{
    usb_dwc_hctsiz_reg_t hctsiz;
    hctsiz.val = chan->hctsiz_reg.val;
    //Set the length of the descriptor list. NTD occupies xfersize[15:8]
    hctsiz.xfersize &= ~(0xFF << 8);
    hctsiz.xfersize |= ((qtd_list_len - 1) & 0xFF) << 8;
    chan->hctsiz_reg.val = hctsiz.val;
}

/**
 * @brief Perform PING protocol
 *
 * PING protocol is automatically enabled if High-Speed device responds with NYET in Scatter-Gather DMA mode.
 * The application must disable PING for next transfer.
 * Relevant only for OUT transfers.
 *
 * @param[in] chan   Channel registers
 * @param[in] enable true: Enable PING, false: Disable PING
 */
static inline void usb_dwc_ll_hctsiz_set_dopng(volatile usb_dwc_host_chan_regs_t *chan, bool enable)
{
    chan->hctsiz_reg.dopng = (uint32_t)(enable && !chan->hcchar_reg.epdir);
}

/**
 * @brief Set scheduling info for Periodic channel
 *
 * @attention This function must be called for each periodic channel!
 * @see USB-OTG databook: Table 5-47
 *
 * @param[in] chan             Channel registers
 * @param[in] tokens_per_frame HS: Number of tokens per frame FS: Must be set 8
 * @param[in] offset           Offset of the channel
 */
static inline void usb_dwc_ll_hctsiz_set_sched_info(volatile usb_dwc_host_chan_regs_t *chan, int tokens_per_frame, int offset)
{
    usb_dwc_hctsiz_reg_t hctsiz;
    hctsiz.val = chan->hctsiz_reg.val;
    uint8_t sched_info_val;
    switch (tokens_per_frame) {
    case 1:
        offset %= 8; // If the required offset > 8, we must wrap around to SCHED_INFO size = 8
        sched_info_val = 0b00000001;
        break;
    case 2:
        offset %= 4;
        sched_info_val = 0b00010001;
        break;
    case 4:
        offset %= 2;
        sched_info_val = 0b01010101;
        break;
    case 8:
        offset = 0;
        sched_info_val = 0b11111111;
        break;
    default:
        abort();
        break;
    }
    sched_info_val <<= offset;
    hctsiz.xfersize &= ~(0xFF);
    hctsiz.xfersize |= sched_info_val;
    chan->hctsiz_reg.val = hctsiz.val;
}

/**
 * @brief Configure a Buffer DMA transfer on a host channel
 *
 * Programs the HCTSIZ register with the transfer length, packet count, and PING setting
 * for a single Buffer DMA transfer. Must be called before enabling the channel.
 *
 * @note: The PID field is preserved: the core maintains it for the rest of the transfer after the initial transaction
 * (DWC_otg databook §5.4.41). Use usb_dwc_ll_hctsiz_set_pid() beforehand when a specific starting PID is required.
 *
 * @param[in] chan     Channel registers
 * @param[in] xfer_len Total number of bytes to transfer
 * @param[in] pkt_cnt  Number of packets for this transfer (typically ceil(xfer_len / MPS))
 * @param[in] dopng    true to enable PING protocol for High-Speed OUT transfers, false otherwise
 */
static inline void usb_dwc_ll_hctsiz_set_buffer_xfer(volatile usb_dwc_host_chan_regs_t *chan,
                                                     uint32_t xfer_len, uint32_t pkt_cnt,
                                                     bool dopng)
{
    usb_dwc_hctsiz_reg_t hctsiz;
    hctsiz.val = chan->hctsiz_reg.val;  // Preserve the core-maintained PID field
    hctsiz.xfersize = xfer_len;
    hctsiz.pktcnt   = pkt_cnt;
    hctsiz.dopng    = dopng;
    chan->hctsiz_reg.val = hctsiz.val;
}

/**
 * @brief Get remaining transfer size from HCTSIZ
 *
 * Returns the xfersize field of the HCTSIZ register. During and after a Buffer DMA transfer,
 * the hardware decrements this field; the difference from the initial value is the number of
 * bytes transferred.
 *
 * @param[in] chan Channel registers
 * @return Remaining number of bytes in the current or last transfer
 */
static inline uint32_t usb_dwc_ll_hctsiz_get_rem_xfersize(volatile usb_dwc_host_chan_regs_t *chan)
{
    return chan->hctsiz_reg.xfersize;
}

/**
 * @brief Get the remaining packet count from HCTSIZ
 *
 * Returns the pktcnt field of the HCTSIZ register. The core decrements this field only on the
 * successful transmission/reception of a packet (DWC_otg databook §5.4.41), so the number of packets
 * successfully transferred is (initial pktcnt - this value). Unlike xfersize, it is not affected by
 * OUT data that was prefetched into the TxFIFO and then flushed on a transaction error, which makes it
 * the reliable basis for rewinding to the failed packet on a XactErr retry.
 *
 * @param[in] chan Channel registers
 * @return Remaining number of packets in the current or last transfer
 */
static inline uint32_t usb_dwc_ll_hctsiz_get_pkt_cnt(volatile usb_dwc_host_chan_regs_t *chan)
{
    return chan->hctsiz_reg.pktcnt;
}

// ---------------------------- HCDMAi Register --------------------------------

static inline void usb_dwc_ll_hcdma_set_qtd_list_addr(volatile usb_dwc_host_chan_regs_t *chan, void *dmaaddr, uint32_t qtd_idx)
{
    usb_dwc_hcdma_reg_t hcdma;
    /*
    Set the base address portion of the field which is dmaaddr[31:9]. This is
    the based address of the QTD list and must be 512 bytes aligned
    */
    hcdma.dmaaddr = ((uint32_t)dmaaddr) & 0xFFFFFE00;
    //Set the current QTD index in the QTD list which is dmaaddr[8:3]
    hcdma.dmaaddr |= (qtd_idx & 0x3F) << 3;
    //dmaaddr[2:0] is reserved thus doesn't not need to be set

    chan->hcdma_reg.val = hcdma.val;
}

static inline int usb_dwc_ll_hcdam_get_cur_qtd_idx(usb_dwc_host_chan_regs_t *chan)
{
    //The current QTD index is dmaaddr[8:3]
    return (chan->hcdma_reg.dmaaddr >> 3) & 0x3F;
}

/**
 * @brief Set the DMA buffer address for Buffer DMA mode
 *
 * Writes the buffer address into the HCDMA register. In Buffer DMA mode, the core uses this
 * address as the source (OUT) or destination (IN) for the transfer configured in HCTSIZ.
 *
 * @param[in] chan Channel registers
 * @param[in] buf  DMA-capable buffer address
 */
static inline void usb_dwc_ll_hcdma_set_buff_addr(volatile usb_dwc_host_chan_regs_t *chan, void *buf)
{
    chan->hcdma_reg.dmaaddr = (uint32_t)buf;
}

// ---------------------------- HCDMABi Register -------------------------------

/**
 * @brief Get the current buffer address of a host channel
 *
 * Reads the HCDMAB register, which holds the current DMA buffer pointer for the channel.
 *
 * @note This register is only available in Scatter-Gather (Descriptor) DMA mode.
 *
 * @param[in] chan Channel registers
 * @return Current buffer address of the channel
 */
static inline void *usb_dwc_ll_hcdmab_get_buff_addr(volatile usb_dwc_host_chan_regs_t *chan)
{
    return (void *)chan->hcdmab_reg.hcdmab;
}

/* -----------------------------------------------------------------------------
---------------------------- Scatter/Gather DMA QTDs ---------------------------
----------------------------------------------------------------------------- */

// ---------------------------- Helper Functions -------------------------------

/**
 * @brief Get the base address of a channel's register based on the channel's index
 *
 * @param dev Start address of the DWC_OTG registers
 * @param chan_idx The channel's index
 * @return usb_dwc_host_chan_regs_t* Pointer to channel's registers
 */
static inline usb_dwc_host_chan_regs_t *usb_dwc_ll_chan_get_regs(usb_dwc_dev_t *dev, int chan_idx)
{
    return &dev->host_chans[chan_idx];
}

// ------------------------------ QTD related ----------------------------------

#define USB_DWC_LL_QTD_STATUS_SUCCESS      0x0     //If QTD was processed, it indicates the data was transmitted/received successfully
#define USB_DWC_LL_QTD_STATUS_PKTERR       0x1     //Data transmitted/received with errors (CRC/Timeout/Stuff/False EOP/Excessive NAK).
//Note: 0x2 is reserved
#define USB_DWC_LL_QTD_STATUS_BUFFER       0x3     //AHB error occurred.
#define USB_DWC_LL_QTD_STATUS_NOT_EXECUTED 0x4     //QTD as never processed

// Per the DWC_otg programming guide Section 6 (Scatter/Gather qTD structure), the non-isochronous
// descriptor's "Total bytes to transfer" field is a 17-bit value (0 to 128K-1 bytes).
#define USB_DWC_LL_QTD_NON_ISO_MAX_XFER_SIZE ((1U << 17) - 1)

/**
 * @brief Set a QTD for a non isochronous IN transfer
 *
 * @param qtd Pointer to the QTD
 * @param data_buff Pointer to buffer containing the data to transfer
 * @param xfer_len Number of bytes in transfer. Setting 0 will do a zero length IN transfer.
 *                 Non zero length must be multiple of the endpoint's MPS.
 * @param hoc Halt on complete (will generate an interrupt and halt the channel)
 */
static inline void usb_dwc_ll_qtd_set_in(usb_dwc_ll_dma_qtd_t *qtd, uint8_t *data_buff, int xfer_len, bool hoc)
{
    qtd->buffer = data_buff;        //Set pointer to data buffer
    qtd->buffer_status_val = 0;     //Reset all flags to zero
    qtd->in_non_iso.xfer_size = xfer_len;
    if (hoc) {
        qtd->in_non_iso.intr_cplt = 1;  //We need to set this to distinguish between a halt due to a QTD
        qtd->in_non_iso.eol = 1;        //Used to halt the channel at this qtd
    }
    qtd->in_non_iso.active = 1;
}

/**
 * @brief Set a QTD for a non isochronous OUT transfer
 *
 * @param qtd Pointer to the QTD
 * @param data_buff Pointer to buffer containing the data to transfer
 * @param xfer_len Number of bytes to transfer. Setting 0 will do a zero length transfer.
 *                 For ctrl setup packets, this should be set to 8.
 * @param hoc Halt on complete (will generate an interrupt)
 * @param is_setup Indicates whether this is a control transfer setup packet or a normal OUT Data transfer.
 *                 (As per the USB protocol, setup packets cannot be STALLd or NAKd by the device)
 */
static inline void usb_dwc_ll_qtd_set_out(usb_dwc_ll_dma_qtd_t *qtd, uint8_t *data_buff, int xfer_len, bool hoc, bool is_setup)
{
    qtd->buffer = data_buff;        //Set pointer to data buffer
    qtd->buffer_status_val = 0;     //Reset all flags to zero
    qtd->out_non_iso.xfer_size = xfer_len;
    if (is_setup) {
        qtd->out_non_iso.is_setup = 1;
    }
    if (hoc) {
        qtd->in_non_iso.intr_cplt = 1;  //We need to set this to distinguish between a halt due to a QTD
        qtd->in_non_iso.eol = 1;        //Used to halt the channel at this qtd
    }
    qtd->out_non_iso.active = 1;
}

/**
 * @brief Set a QTD as NULL
 *
 * This sets the QTD to a value of 0. This is only useful when you need to insert
 * blank QTDs into a list of QTDs
 *
 * @param qtd Pointer to the QTD
 */
static inline void usb_dwc_ll_qtd_set_null(usb_dwc_ll_dma_qtd_t *qtd)
{
    qtd->buffer = NULL;
    qtd->buffer_status_val = 0;     //Disable qtd by clearing it to zero. Used by interrupt/isoc as an unscheudled frame
}

/**
 * @brief Get the status of a QTD
 *
 * When a channel gets halted, call this to check whether each QTD was executed successfully
 *
 * @param qtd Pointer to the QTD
 * @param[out] rem_len Number of bytes ramining in the QTD
 * @param[out] status Status of the QTD
 */
static inline void usb_dwc_ll_qtd_get_status(usb_dwc_ll_dma_qtd_t *qtd, int *rem_len, int *status)
{
    //Status is the same regardless of IN or OUT
    if (qtd->in_non_iso.active) {
        //QTD was never processed
        *status = USB_DWC_LL_QTD_STATUS_NOT_EXECUTED;
    } else {
        *status = qtd->in_non_iso.rx_status;
    }
    *rem_len = qtd->in_non_iso.xfer_size;
    //Clear the QTD just for safety
    qtd->buffer_status_val = 0;
}

/**
 * @brief Get the current BVALID override configuration.
 *
 * @param[out] Get the current BVALID override configuration.
 */
FORCE_INLINE_ATTR bool usb_dwc_ll_get_bvalid_override(usb_dwc_dev_t *hw)
{
    return hw->gotgctl_reg.bvalidoven;
}

/**
 * @brief Enable BVALID override in USB OTG controller.
 *
 * When enabled, the controller ignores the hardware-detected VBUS BVALID signal
 * and uses the software-defined override value instead. This is typically used
 * to reduce USB leakage current during sleep by forcing BVALID low.
 */
FORCE_INLINE_ATTR void usb_dwc_ll_enable_bvalid_override(usb_dwc_dev_t *hw, bool override)
{
    hw->gotgctl_reg.bvalidoven = override;
}

/**
 * @brief Software-anchor OTG session comparators for internal UTMI HS host (ESP32-P4).
 *
 * The HS USB-DWC instance does not expose ID / VBUSVALID / AVALID through the GPIO matrix
 * (see `usb_dwc_periph.c`: `otg_signals` is NULL for controller 0). The FS controller uses
 * constant matrix inputs in `usb_phy_otg_set_mode()` instead;
 * When GUSBCFG.HNPCap is set, the OTG session logic still runs; floating or
 * weak internal sense can make the host port unstable. This mirrors the FS host strap values:
 * VBUS valid and A-session valid asserted
 */
FORCE_INLINE_ATTR void usb_dwc_ll_gotgctl_anchor_internal_utmi_a_host(usb_dwc_dev_t *hw, bool set_hst_set_hnp_en)
{
    hw->gotgctl_reg.vbvalidoven = 1;
    hw->gotgctl_reg.vbvalidovval = 1;
    hw->gotgctl_reg.avalidoven = 1;
    hw->gotgctl_reg.avalidovval = 1;
}

// ---------------------------- Power and Clock Gating Register --------------------------------
FORCE_INLINE_ATTR void usb_dwc_ll_set_stoppclk(usb_dwc_dev_t *hw, bool stop)
{
    hw->pcgcctl_reg.stoppclk = stop;
}

FORCE_INLINE_ATTR bool usb_dwc_ll_get_stoppclk_st(usb_dwc_dev_t *hw)
{
    return hw->pcgcctl_reg.stoppclk;
}

FORCE_INLINE_ATTR void usb_dwc_ll_set_gatehclk(usb_dwc_dev_t *hw, bool gate)
{
    hw->pcgcctl_reg.gatehclk = gate;
}

FORCE_INLINE_ATTR bool usb_dwc_ll_get_gatehclk_st(usb_dwc_dev_t *hw)
{
    return hw->pcgcctl_reg.gatehclk;
}

FORCE_INLINE_ATTR bool usb_dwc_ll_get_physleep_st(usb_dwc_dev_t *hw)
{
    return hw->pcgcctl_reg.physleep;
}

#ifdef __cplusplus
}
#endif
