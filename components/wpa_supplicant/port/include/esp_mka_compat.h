/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/*
 * ESP-IDF compatibility types needed by the imported MKA/KaY sources.
 * Keep these out of upstream headers so future hostap syncs stay mechanical.
 */
struct macsec_init_params {
    bool use_es;
    bool use_scb;
    bool always_include_sci;
};

#ifndef ETH_P_PAE
#define ETH_P_PAE 0x888E
#endif

#ifndef IEEE802_1X_TYPE_EAPOL_MKA
#define IEEE802_1X_TYPE_EAPOL_MKA 5
#endif

#ifndef IFNAMSIZ
#define IFNAMSIZ 16
#endif

struct ieee8023_hdr {
    u8 dest[ETH_ALEN];
    u8 src[ETH_ALEN];
    be16 ethertype;
} STRUCT_PACKED;
