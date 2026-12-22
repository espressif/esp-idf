/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/******************************************************************************
 *
 *  Utility functions to help build and parse vendor-specific (NON-A2DP) Codec
 *  Information Elements per Bluetooth A2DP specification (Media Codec Capabilities).
 *
 *  Layout of Media Codec Capability (starting at LOSC octet):
 *    Octet 0: LOSC = 8 + n (number of octets following LOSC)
 *    Octet 1: Media type (Audio = 0x00)
 *    Octet 2: Media codec type (NON-A2DP = 0xFF)
 *    Octets 3-6: Vendor ID, little endian
 *    Octets 7-8: Codec ID, little endian
 *    Octets 9-(8+n): Codec-specific value octets
 *
 ******************************************************************************/

#include <string.h>
#include "common/bt_defs.h"
#include "common/bt_target.h"
#include "stack/a2d_api.h"
#include "stack/a2d_vendor.h"

#if (defined(A2D_AV_CODEC_VENDOR_INCLUDED) && A2D_AV_CODEC_VENDOR_INCLUDED == TRUE)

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
tA2D_STATUS A2D_BldVendorInfo(UINT8 media_type, const tA2D_VENDOR_CIE *p_ie, UINT8 *p_result)
{
    if (p_ie == NULL || p_result == NULL || p_ie->value_len > A2D_VENDOR_VALUE_LEN_MAX) {
        return A2D_INVALID_PARAMS;
    }

    *p_result++ = (UINT8)(A2D_VENDOR_VALUE_IDX - 1 + p_ie->value_len);
    *p_result++ = media_type;
    *p_result++ = A2D_MEDIA_CT_NON_A2DP;
    UINT32_TO_STREAM(p_result, p_ie->vendor_id);
    UINT16_TO_STREAM(p_result, p_ie->codec_id);
    memcpy(p_result, p_ie->value, p_ie->value_len);

    return A2D_SUCCESS;
}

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
tA2D_STATUS A2D_ParsVendorInfo(tA2D_VENDOR_CIE *p_ie, const UINT8 *p_info)
{
    UINT8 losc;
    UINT8 media_type;

    if (p_ie == NULL || p_info == NULL) {
        return A2D_INVALID_PARAMS;
    }

    memset(p_ie, 0, sizeof(tA2D_VENDOR_CIE));

    losc = *p_info++;
    media_type = *p_info++;

    /* shorter than the IDs, or longer than a stored element */
    if (losc < A2D_VENDOR_VALUE_IDX - 1 || losc + 1 > AVDT_CODEC_SIZE || (media_type & 0xF0) != A2D_MEDIA_TYPE_AUDIO ||
            *p_info != A2D_MEDIA_CT_NON_A2DP) {
        return A2D_WRONG_CODEC;
    }

    p_info++; /* skip media codec type */

    STREAM_TO_UINT32(p_ie->vendor_id, p_info);
    STREAM_TO_UINT16(p_ie->codec_id, p_info);
    p_ie->value_len = (UINT8)(losc + 1 - A2D_VENDOR_VALUE_IDX);
    memcpy(p_ie->value, p_info, p_ie->value_len);

    return A2D_SUCCESS;
}

#endif /* #if (defined(A2D_AV_CODEC_VENDOR_INCLUDED) && A2D_AV_CODEC_VENDOR_INCLUDED == TRUE) */
