/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "l2_packet/l2_packet.h"

#if CONFIG_ETH_MACSEC_MKA_ENABLE

void l2_packet_set_esp_mka_ctx(struct l2_packet_data *l2, void *mka_ctx);
void l2_packet_notify_rx(struct l2_packet_data *l2, const u8 *src_addr,
                         const u8 *buf, size_t len);

#endif /* CONFIG_ETH_MACSEC_MKA_ENABLE */
