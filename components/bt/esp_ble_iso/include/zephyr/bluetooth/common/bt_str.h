/*
 * SPDX-FileCopyrightText: 2022 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>

/* NOTE: These helper functions always encodes into the same buffer storage.
 * It is the responsibility of the user of this function to copy the information
 * in this string if needed.
 *
 * NOTE: These functions are not thread-safe!
 */
/* The lib build redirects this name to idf_ext_funcs with a macro, which would rewrite
 * the prototype; the same applies to the guards below.
 */
#ifndef BLE_AUDIO_LIB_BUILD
/* iso_ link name, as for net_buf in zephyr/net_buf.h */
#define bt_hex iso_bt_hex

const char *bt_hex(const void *buf, size_t len);
const char *bt_addr_str(const bt_addr_t *addr);
const char *bt_addr_le_str(const bt_addr_le_t *addr);
const char *bt_uuid_str(const struct bt_uuid *uuid);
#endif /* BLE_AUDIO_LIB_BUILD */
