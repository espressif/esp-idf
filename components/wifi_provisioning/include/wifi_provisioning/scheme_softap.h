/*
 * SPDX-FileCopyrightText: 2019-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <protocomm.h>
#include <protocomm_httpd.h>

#include "wifi_provisioning/manager.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief   Scheme that can be used by manager for provisioning
 *          over SoftAP transport with HTTP server
 */
extern const wifi_prov_scheme_t wifi_prov_scheme_softap;

/**
 *
 * @brief Provide HTTPD Server handle externally.
 *
 * Useful in cases wherein applications need the webserver for some
 * different operations, and do not want the wifi provisioning component
 * to start/stop a new instance.
 *
 * @note This API should be called before wifi_prov_mgr_start_provisioning()
 *
 * @note The pointer is kept until this function is called again and is
 *       dereferenced at every provisioning start and stop, so the
 *       httpd_handle_t variable must stay valid as long as it is set here.
 *       When provisioning stops, the scheme removes its URIs from the server,
 *       so the server must still be running or `*handle` must have been set
 *       to NULL after it was stopped.
 *
 * @param[in] handle Pointer to the httpd_handle_t of the running server
 */
void wifi_prov_scheme_softap_set_httpd_handle(void *handle);
#ifdef __cplusplus
}
#endif
