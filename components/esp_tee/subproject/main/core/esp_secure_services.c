/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdarg.h>

#include "esp_err.h"
#include "soc/soc_caps.h"

#if SOC_SHA_SUPPORTED
#include "sha/sha_core.h"
#endif
#if SOC_HMAC_SUPPORTED
#include "esp_hmac.h"
#include "hal/hmac_hal.h"
#endif
#if SOC_DIG_SIGN_SUPPORTED
#include "esp_ds.h"
#endif
#include "esp_crypto_periph_clk.h"

#include "esp_tee.h"
#include "esp_tee_aes_intr.h"

#include "esp_tee_ota_ops.h"

#include "sdkconfig.h"

static __attribute__((unused)) const char *TAG = "esp_tee_sec_srv";

void _ss_invalid_secure_service(void)
{
    assert(0);
}

/* ---------------------------------------------- AES ------------------------------------------------- */

#if SOC_AES_SUPPORTED
void _ss_esp_aes_intr_alloc(void)
{
    esp_tee_aes_intr_alloc();
}

#endif

/* ---------------------------------------------- SHA ------------------------------------------------- */

#if SOC_SHA_SUPPORTED
void _ss_esp_sha_set_mode(esp_sha_type sha_type)
{
    esp_sha_set_mode(sha_type);
}

void _ss_esp_crypto_sha_enable_periph_clk(bool enable)
{
    esp_crypto_sha_enable_periph_clk(enable);
}

#if SOC_SHA_SUPPORT_SHA512_T
int _ss_esp_sha_512_t_init_hash(uint16_t t)
{
    return esp_sha_512_t_init_hash(t);
}
#endif
#endif

/* ---------------------------------------------- HMAC ------------------------------------------------- */

#if SOC_HMAC_SUPPORTED
void _ss_esp_crypto_hmac_enable_periph_clk(bool enable)
{
    esp_crypto_hmac_enable_periph_clk(enable);
}

esp_err_t _ss_esp_hmac_jtag_disable(void)
{
    return esp_hmac_jtag_disable();
}
#endif

/* ---------------------------------------------- DS ------------------------------------------------- */

#if SOC_DIG_SIGN_SUPPORTED
void _ss_esp_crypto_ds_enable_periph_clk(bool enable)
{
    esp_crypto_ds_enable_periph_clk(enable);
}

void _ss_hmac_hal_clean(void)
{
    hmac_hal_clean();
}
#endif

/* ---------------------------------------------- MPI ------------------------------------------------- */

#if SOC_MPI_SUPPORTED
void _ss_esp_crypto_mpi_enable_periph_clk(bool enable)
{
    esp_crypto_mpi_enable_periph_clk(enable);
}
#endif

/* ---------------------------------------------- ECC/ECDSA ------------------------------------------------- */

#if SOC_ECC_SUPPORTED && SOC_ECDSA_SUPPORTED
void _ss_esp_crypto_ecc_enable_periph_clk(bool enable)
{
    esp_crypto_ecc_enable_periph_clk(enable);
}

void _ss_esp_crypto_ecdsa_enable_periph_clk(bool enable)
{
    esp_crypto_ecdsa_enable_periph_clk(enable);
}
#endif

/* ---------------------------------------------- OTA ------------------------------------------------- */

int _ss_esp_tee_ota_begin(void)
{
    return esp_tee_ota_begin();
}

int _ss_esp_tee_ota_end(void)
{
    return esp_tee_ota_end();
}
