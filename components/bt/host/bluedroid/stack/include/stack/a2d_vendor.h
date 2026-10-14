/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/******************************************************************************
 *
 *  interface to vendor-specific (NON-A2DP) codecs
 *
 ******************************************************************************/
#ifndef A2D_VENDOR_H
#define A2D_VENDOR_H
#include "stack/a2d_api.h"
#if (A2D_INCLUDED == TRUE) && (A2D_AV_CODEC_VENDOR_INCLUDED == TRUE)
/*****************************************************************************
**  Constants
*****************************************************************************/
/* the most value octets a stored codec information element holds */
#define A2D_VENDOR_VALUE_LEN_MAX    (AVDT_CODEC_SIZE - A2D_VENDOR_VALUE_IDX)

/*****************************************************************************
**  Type Definitions
*****************************************************************************/

/* data type for the vendor-specific Codec Information Element */
typedef struct {
    UINT32  vendor_id;                          /* vendor ID assigned by the Bluetooth SIG */
    UINT16  codec_id;                           /* vendor-defined codec ID */
    UINT8   value_len;                          /* number of value octets */
    UINT8   value[A2D_VENDOR_VALUE_LEN_MAX];    /* codec-specific value octets */
} tA2D_VENDOR_CIE;

/*****************************************************************************
**  External Function Declarations
*****************************************************************************/
#ifdef __cplusplus
extern "C"
{
#endif
/******************************************************************************
**
** Function         A2D_BldVendorInfo
**
** Description      This function is called by an application to build
**                  the vendor-specific Media Codec Capabilities byte sequence
**                  beginning from the LOSC octet.
**                  Input Parameters:
**                      media_type:  Indicates Audio, or Multimedia.
**
**                      p_ie:  The vendor Codec Information Element information.
**
**                  Output Parameters:
**                      p_result:  the resulting codec info byte sequence.
**
** Returns          A2D_SUCCESS if function execution succeeded.
**                  Error status code, otherwise.
******************************************************************************/
extern tA2D_STATUS A2D_BldVendorInfo(UINT8 media_type, const tA2D_VENDOR_CIE *p_ie,
                                     UINT8 *p_result);

/******************************************************************************
**
** Function         A2D_ParsVendorInfo
**
** Description      This function is called by an application to parse
**                  the vendor-specific Media Codec Capabilities byte sequence
**                  beginning from the LOSC octet.
**                  Input Parameters:
**                      p_info:  the byte sequence to parse.
**
**                  Output Parameters:
**                      p_ie:  The vendor Codec Information Element information.
**
** Returns          A2D_SUCCESS if function execution succeeded.
**                  Error status code, otherwise.
******************************************************************************/
extern tA2D_STATUS A2D_ParsVendorInfo(tA2D_VENDOR_CIE *p_ie, const UINT8 *p_info);

#ifdef __cplusplus
}
#endif

#endif  ///A2D_INCLUDED == TRUE && A2D_AV_CODEC_VENDOR_INCLUDED == TRUE

#endif /* A2D_VENDOR_H */
