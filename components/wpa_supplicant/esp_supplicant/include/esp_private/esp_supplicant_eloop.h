/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef ESP_PRIVATE_ESP_SUPPLICANT_ELOOP_H
#define ESP_PRIVATE_ESP_SUPPLICANT_ELOOP_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Acquire the shared supplicant eloop for an Ethernet-side client.
 *
 * Calls are reference counted and must be balanced with
 * eloop_destroy_ethernet(). When no Wi-Fi owner is active, callbacks execute
 * on the dedicated fallback task.
 *
 * Call from normal task context, outside an eloop callback.
 */
int eloop_init_ethernet(void);

/**
 * Release one Ethernet-side eloop reference.
 *
 * Before releasing a reference whose client state is being destroyed, cancel
 * every timeout that can reference that state and call
 * eloop_wait_for_callbacks() to join any callback already dispatched.
 *
 * Must be called from task context, outside an eloop callback and without
 * holding the dispatch gate.
 */
void eloop_destroy_ethernet(void);

/**
 * Wait until callbacks already dispatched by eloop have completed.
 *
 * Call from task context outside an eloop callback, after cancelling callbacks
 * that reference state being destroyed.
 */
void eloop_wait_for_callbacks(void);

/**
 * Serialize teardown/state mutation against eloop callback dispatch.
 *
 * Call only from task context outside an eloop callback. Pair every successful
 * acquire with eloop_dispatch_release(); never call eloop_destroy*() while
 * holding this gate.
 */
void eloop_dispatch_acquire(void);

/** Return true when the current task owns eloop callback dispatch. */
bool eloop_dispatch_is_current(void);

/** Release the dispatch gate acquired by eloop_dispatch_acquire(). */
void eloop_dispatch_release(void);

#ifdef __cplusplus
}
#endif

#endif /* ESP_PRIVATE_ESP_SUPPLICANT_ELOOP_H */
