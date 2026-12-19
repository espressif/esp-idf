/*
 * Multi-precision integer library
 * ESP-IDF hardware accelerated parts based on mbedTLS implementation
 *
 * SPDX-FileCopyrightText: The Mbed TLS Contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * SPDX-FileContributor: 2016-2026 Espressif Systems (Shanghai) CO LTD
 */
#include <stdio.h>
#include <string.h>
#include <malloc.h>
#include <limits.h>
#include <assert.h>
#include <stdlib.h>
#include <sys/param.h>

#include "esp_system.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_intr_alloc.h"
#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif

#include "esp_private/periph_ctrl.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include "bignum_impl.h"

#include "mbedtls/bignum.h"
/* For mbedtls_platform_zeroize(), used on the small-operand stack copies. */
#include "mbedtls/platform_util.h"
/* For mbedtls_mpi_core_mul(), used by the small-operand software fallback. */
#include "bignum_core.h"

#include "hal/mpi_hal.h"

/* Some implementation notes:
 *
 * - Naming convention x_words, y_words, z_words for number of words (limbs) used in a particular
 *   bignum. This number may be less than the size of the bignum
 *
 * - Naming convention hw_words for the hardware length of the operation. This number maybe be rounded up
 *   for targets that requires this (e.g. ESP32), and may be larger than any of the numbers
 *   involved in the calculation.
 *
 * - Timing behaviour of these functions will depend on the length of the inputs. This is fundamentally
 *   the same constraint as the software mbedTLS implementations, and relies on the same
 *   countermeasures (exponent blinding, etc) which are used in mbedTLS.
 */

static const __attribute__((unused)) char *TAG = "bignum";

#define ciL    (sizeof(mbedtls_mpi_uint))         /* chars in limb  */
#define biL    (ciL << 3)                         /* bits  in limb  */

/* Convert bit count to word count
 */
static inline size_t bits_to_words(size_t bits)
{
    return (bits + 31) / 32;
}

/* Return the number of words actually used to represent an mpi
   number.
*/
#if defined(MBEDTLS_MPI_EXP_MOD_ALT) || defined(MBEDTLS_MPI_EXP_MOD_ALT_FALLBACK)

#if defined(CONFIG_MBEDTLS_MPI_USE_INTERRUPT)
static SemaphoreHandle_t op_complete_sem;
#if defined(CONFIG_PM_ENABLE)
static esp_pm_lock_handle_t s_pm_cpu_lock;
static esp_pm_lock_handle_t s_pm_sleep_lock;
#endif
#endif // CONFIG_MBEDTLS_MPI_USE_INTERRUPT

static size_t mpi_words(const mbedtls_mpi *mpi)
{
    for (size_t i = mpi->MBEDTLS_PRIVATE(n); i > 0; i--) {
        if (mpi->MBEDTLS_PRIVATE(p[i - 1]) != 0) {
            return i;
        }
    }
    return 0;
}

#endif //(MBEDTLS_MPI_EXP_MOD_ALT || MBEDTLS_MPI_EXP_MOD_ALT_FALLBACK)

/**
 *
 * There is a need for the value of integer N' such that B^-1(B-1)-N^-1N'=1,
 * where B^-1(B-1) mod N=1. Actually, only the least significant part of
 * N' is needed, hence the definition N0'=N' mod b. We reproduce below the
 * simple algorithm from an article by Dusse and Kaliski to efficiently
 * find N0' from N0 and b
 */
static mbedtls_mpi_uint modular_inverse(const mbedtls_mpi *M)
{
    int i;
    uint64_t t = 1;
    uint64_t two_2_i_minus_1 = 2;   /* 2^(i-1) */
    uint64_t two_2_i = 4;           /* 2^i */
    uint64_t N = M->MBEDTLS_PRIVATE(p[0]);

    for (i = 2; i <= 32; i++) {
        if ((mbedtls_mpi_uint) N * t % two_2_i >= two_2_i_minus_1) {
            t += two_2_i_minus_1;
        }

        two_2_i_minus_1 <<= 1;
        two_2_i <<= 1;
    }

    return (mbedtls_mpi_uint)(UINT32_MAX - t + 1);
}

/* Calculate Rinv = RR^2 mod M, where:
 *
 *  R = b^n where b = 2^32, n=num_words,
 *  R = 2^N (where N=num_bits)
 *  RR = R^2 = 2^(2*N) (where N=num_bits=num_words*32)
 *
 * This calculation is computationally expensive (mbedtls_mpi_mod_mpi)
 * so caller should cache the result where possible.
 *
 * DO NOT call this function while holding esp_mpi_enable_hardware_hw_op().
 *
 */
static int calculate_rinv(mbedtls_mpi *Rinv, const mbedtls_mpi *M, int num_words)
{
    int ret;
    size_t num_bits = num_words * 32;
    mbedtls_mpi RR;
    mbedtls_mpi_init(&RR);
    MBEDTLS_MPI_CHK(mbedtls_mpi_set_bit(&RR, num_bits * 2, 1));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(Rinv, &RR, M));
    MBEDTLS_MPI_CHK(mbedtls_mpi_shrink(Rinv, num_words));

cleanup:
    mbedtls_mpi_free(&RR);

    return ret;
}




/* Z = (X * Y) mod M

   Not an mbedTLS function
*/
int esp_mpi_mul_mpi_mod(mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y, const mbedtls_mpi *M)
{
    int ret = 0;

    size_t x_bits = mbedtls_mpi_bitlen(X);
    size_t y_bits = mbedtls_mpi_bitlen(Y);
    size_t m_bits = mbedtls_mpi_bitlen(M);
    size_t z_bits = MIN(m_bits, x_bits + y_bits);
    size_t x_words = bits_to_words(x_bits);
    size_t y_words = bits_to_words(y_bits);
    size_t m_words = bits_to_words(m_bits);
    size_t z_words = bits_to_words(z_bits);
    size_t hw_words = mpi_hal_calc_hardware_words(MAX(x_words, MAX(y_words, m_words))); /* longest operand */
    mbedtls_mpi Rinv;
    mbedtls_mpi_uint Mprime;

    /* Calculate and load the first stage montgomery multiplication */
    mbedtls_mpi_init(&Rinv);
    MBEDTLS_MPI_CHK(calculate_rinv(&Rinv, M, hw_words));
    Mprime = modular_inverse(M);

    esp_mpi_enable_hardware_hw_op();
    /* Load and start a (X * Y) mod M calculation */
    esp_mpi_mul_mpi_mod_hw_op(X, Y, M, &Rinv, Mprime, hw_words);

    MBEDTLS_MPI_CHK(mbedtls_mpi_grow(Z, z_words));

    /* Read back the result */
    mpi_hal_read_result_hw_op(Z->MBEDTLS_PRIVATE(p), Z->MBEDTLS_PRIVATE(n), z_words);
    Z->MBEDTLS_PRIVATE(s) = X->MBEDTLS_PRIVATE(s) * Y->MBEDTLS_PRIVATE(s);

cleanup:
    mbedtls_mpi_free(&Rinv);
    esp_mpi_disable_hardware_hw_op();

    return ret;
}

#if defined(MBEDTLS_MPI_EXP_MOD_ALT) || defined(MBEDTLS_MPI_EXP_MOD_ALT_FALLBACK)

#if defined (CONFIG_MBEDTLS_MPI_USE_INTERRUPT)

static IRAM_ATTR void esp_mpi_complete_isr(void *arg)
{
    BaseType_t higher_woken;
    mpi_hal_clear_interrupt();

    xSemaphoreGiveFromISR(op_complete_sem, &higher_woken);
    if (higher_woken) {
        portYIELD_FROM_ISR();
    }
}

static esp_err_t esp_mpi_isr_initialise(void)
{
    mpi_hal_clear_interrupt();
    mpi_hal_interrupt_enable(true);
    if (op_complete_sem == NULL) {
        static StaticSemaphore_t op_sem_buf;
        op_complete_sem = xSemaphoreCreateBinaryStatic(&op_sem_buf);
        if (op_complete_sem == NULL) {
            ESP_LOGE(TAG, "Failed to create intr semaphore");
            return ESP_FAIL;
        }

        const int isr_flags = esp_intr_level_to_flags(CONFIG_MBEDTLS_MPI_INTERRUPT_LEVEL);

        esp_err_t ret;
        ret = esp_intr_alloc(ETS_RSA_INTR_SOURCE, isr_flags, esp_mpi_complete_isr, NULL, NULL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to allocate RSA interrupt %d", ret);

            // This should be treated as fatal error as this API would mostly
            // be invoked within mbedTLS interface. There is no way for the system
            // to proceed if the MPI interrupt allocation fails here.
            abort();
        }
    }

    /* MPI is clocked proportionally to CPU clock, take power management lock */
#ifdef CONFIG_PM_ENABLE
    if (s_pm_cpu_lock == NULL) {
        if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "mpi_sleep", &s_pm_sleep_lock) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create PM sleep lock");
            return ESP_FAIL;
        }
        if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "mpi_cpu", &s_pm_cpu_lock) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create PM CPU lock");
            return ESP_FAIL;
        }
    }
    esp_pm_lock_acquire(s_pm_cpu_lock);
    esp_pm_lock_acquire(s_pm_sleep_lock);
#endif

    return ESP_OK;
}

static int esp_mpi_wait_intr(void)
{
    if (!xSemaphoreTake(op_complete_sem, 2000 / portTICK_PERIOD_MS)) {
        ESP_LOGE("MPI", "Timed out waiting for completion of MPI Interrupt");
        return -1;
    }

    return 0;
}

static void esp_mpi_isr_deinitialise(void)
{
#ifdef CONFIG_PM_ENABLE
    esp_pm_lock_release(s_pm_cpu_lock);
    esp_pm_lock_release(s_pm_sleep_lock);
#endif  // CONFIG_PM_ENABLE

    mpi_hal_interrupt_enable(false);
}
#endif // CONFIG_MBEDTLS_MPI_USE_INTERRUPT

#ifdef ESP_MPI_USE_MONT_EXP
/*
 * Return the most significant one-bit.
 */
static size_t mbedtls_mpi_msb( const mbedtls_mpi *X )
{
    int i, j;
    if (X != NULL && X->MBEDTLS_PRIVATE(n) != 0) {
        for (i = X->MBEDTLS_PRIVATE(n) - 1; i >= 0; i--) {
            if (X->MBEDTLS_PRIVATE(p[i]) != 0) {
                for (j = biL - 1; j >= 0; j--) {
                    if ((X->MBEDTLS_PRIVATE(p[i]) & (1 << j)) != 0) {
                        return (i * biL) + j;
                    }
                }
            }
        }
    }
    return 0;
}


/*
 * Montgomery exponentiation: Z = X ^ Y mod M  (HAC 14.94)
 */
static int mpi_montgomery_exp_calc( mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y, const mbedtls_mpi *M,
                                    mbedtls_mpi *Rinv,
                                    size_t hw_words,
                                    mbedtls_mpi_uint Mprime )
{
    int ret = 0;
    mbedtls_mpi X_, one;

    mbedtls_mpi_init(&X_);
    mbedtls_mpi_init(&one);
    if ( ( ( ret = mbedtls_mpi_grow(&one, hw_words) ) != 0 ) ||
            ( ( ret = mbedtls_mpi_set_bit(&one, 0, 1) )  != 0 ) ) {
        goto cleanup2;
    }

    // Algorithm from HAC 14.94
    {
        // 0 determine t (highest bit set in y)
        int t = mbedtls_mpi_msb(Y);

        esp_mpi_enable_hardware_hw_op();

        // 1.1 x_ = mont(x, R^2 mod m)
        //        = mont(x, rb)
        MBEDTLS_MPI_CHK( esp_mont_hw_op(&X_, X, Rinv, M, Mprime, hw_words, false) );

        // 1.2 z = R mod m
        // now z = R mod m = Mont (R^2 mod m, 1) mod M (as Mont(x) = X&R^-1 mod M)
        MBEDTLS_MPI_CHK( esp_mont_hw_op(Z, Rinv, &one, M, Mprime, hw_words, true) );

        // 2 for i from t down to 0
        for (int i = t; i >= 0; i--) {
            // 2.1 z = mont(z,z)
            if (i != t) { // skip on the first iteration as is still unity
                MBEDTLS_MPI_CHK( esp_mont_hw_op(Z, Z, Z, M, Mprime, hw_words, true) );
            }

            // 2.2 if y[i] = 1 then z = mont(A, x_)
            if (mbedtls_mpi_get_bit(Y, i)) {
                MBEDTLS_MPI_CHK( esp_mont_hw_op(Z, Z, &X_, M, Mprime, hw_words, true) );
            }
        }

        // 3 z = Mont(z, 1)
        MBEDTLS_MPI_CHK( esp_mont_hw_op(Z, Z, &one, M, Mprime, hw_words, true) );
    }

cleanup:
    esp_mpi_disable_hardware_hw_op();

cleanup2:
    mbedtls_mpi_free(&X_);
    mbedtls_mpi_free(&one);
    return ret;
}

#endif //USE_MONT_EXPONENATIATION


/*
 * Z = X ^ Y mod M
 *
 * _Rinv is optional pre-calculated version of Rinv (via calculate_rinv()).
 *
 * (See RSA Accelerator section in Technical Reference for more about Mprime, Rinv)
 *
 */
static int esp_mpi_exp_mod( mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y, const mbedtls_mpi *M, mbedtls_mpi *_Rinv )
{
    int ret = 0;
    mbedtls_mpi X_temp;
    const mbedtls_mpi *X_ptr = X;

    mbedtls_mpi Rinv_new; /* used if _Rinv == NULL */
    mbedtls_mpi *Rinv;    /* points to _Rinv (if not NULL) otherwise &RR_new */
    mbedtls_mpi_uint Mprime;

    mbedtls_mpi_init(&X_temp);
    mbedtls_mpi_init(&Rinv_new);

    /* Validate modulus M and exponent Y first to avoid passing invalid inputs to reduction */
    if (mbedtls_mpi_cmp_int(M, 0) <= 0 || (M->MBEDTLS_PRIVATE(p[0]) & 1) == 0) {
        ret = MBEDTLS_ERR_MPI_BAD_INPUT_DATA;
        goto cleanup;
    }

    if (mbedtls_mpi_cmp_int(Y, 0) < 0) {
        ret = MBEDTLS_ERR_MPI_BAD_INPUT_DATA;
        goto cleanup;
    }

    if (mbedtls_mpi_cmp_int(Y, 0) == 0) {
        ret = mbedtls_mpi_lset(Z, 1);
        goto cleanup;
    }

    /* Perform base reduction if absolute value of base X is larger than modulus M */
    if (mbedtls_mpi_cmp_abs(X, M) >= 0) {
        MBEDTLS_MPI_CHK(mbedtls_mpi_copy(&X_temp, X));
        X_temp.MBEDTLS_PRIVATE(s) = 1;
        MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&X_temp, &X_temp, M));
        if (mbedtls_mpi_cmp_int(&X_temp, 0) != 0) {
            X_temp.MBEDTLS_PRIVATE(s) = X->MBEDTLS_PRIVATE(s);
        }
        X_ptr = &X_temp;
    }

    size_t x_words = mpi_words(X_ptr);
    size_t y_words = mpi_words(Y);
    size_t m_words = mpi_words(M);

    /* "all numbers must be the same length", so choose longest number
       as cardinal length of operation...
    */
    size_t num_words = mpi_hal_calc_hardware_words(MAX(m_words, MAX(x_words, y_words)));

    if (num_words * 32 > SOC_RSA_MAX_BIT_LEN) {
        ret = MBEDTLS_ERR_MPI_NOT_ACCEPTABLE;
        goto cleanup;
    }

    /* Determine RR pointer, either _RR for cached value
       or local RR_new */
    if (_Rinv == NULL) {
        Rinv = &Rinv_new;
    } else {
        Rinv = _Rinv;
    }
    /* Rinv depends on num_words, which may vary with blinded exponents.
       calculate_rinv() stores Rinv with exactly num_words limbs, so the
       allocation size is used here as the cache tag. */
    if (Rinv->MBEDTLS_PRIVATE(p) == NULL || Rinv->MBEDTLS_PRIVATE(n) != num_words) {
        MBEDTLS_MPI_CHK(calculate_rinv(Rinv, M, num_words));
    }

    Mprime = modular_inverse(M);

    // Montgomery exponentiation: Z = X ^ Y mod M  (HAC 14.94)
#ifdef ESP_MPI_USE_MONT_EXP
    ret = mpi_montgomery_exp_calc(Z, X_ptr, Y, M, Rinv, num_words, Mprime) ;
    MBEDTLS_MPI_CHK(ret);
#else
    esp_mpi_enable_hardware_hw_op();

#if defined (CONFIG_MBEDTLS_MPI_USE_INTERRUPT)
    if (esp_mpi_isr_initialise() != ESP_OK) {
        ret = -1;
        esp_mpi_disable_hardware_hw_op();
        goto cleanup;
    }
#endif

    esp_mpi_exp_mpi_mod_hw_op(X_ptr, Y, M, Rinv, Mprime, num_words);
    ret = mbedtls_mpi_grow(Z, m_words);

#if defined(CONFIG_MBEDTLS_MPI_USE_INTERRUPT)
    if (ret == 0) {
        ret = esp_mpi_wait_intr();
    }
#endif //CONFIG_MBEDTLS_MPI_USE_INTERRUPT

    if (ret == 0) {
        /* Read back the result */
        mpi_hal_read_result_hw_op(Z->MBEDTLS_PRIVATE(p), Z->MBEDTLS_PRIVATE(n), m_words);
    }

#if defined(CONFIG_MBEDTLS_MPI_USE_INTERRUPT)
    esp_mpi_isr_deinitialise();
#endif //CONFIG_MBEDTLS_MPI_USE_INTERRUPT

    esp_mpi_disable_hardware_hw_op();
    if (ret != 0) {
        goto cleanup;
    }
#endif

    // Compensate for negative X
    if (X_ptr->MBEDTLS_PRIVATE(s) == -1 && (Y->MBEDTLS_PRIVATE(p[0]) & 1) != 0) {
        Z->MBEDTLS_PRIVATE(s) = -1;
        MBEDTLS_MPI_CHK(mbedtls_mpi_add_mpi(Z, M, Z));
    } else {
        Z->MBEDTLS_PRIVATE(s) = 1;
    }

cleanup:
    mbedtls_mpi_free(&Rinv_new);
    mbedtls_mpi_free(&X_temp);
    return ret;
}

/*
 * Sliding-window exponentiation: X = A^E mod N  (HAC 14.85)
 */
int mbedtls_mpi_exp_mod( mbedtls_mpi *X, const mbedtls_mpi *A,
                         const mbedtls_mpi *E, const mbedtls_mpi *N,
                         mbedtls_mpi *_RR )
{
    int ret;
#if defined(MBEDTLS_MPI_EXP_MOD_ALT_FALLBACK)
    ret = esp_mpi_exp_mod( X, A, E, N, _RR );
    if( ret == MBEDTLS_ERR_MPI_NOT_ACCEPTABLE ) {
        ret = mbedtls_mpi_exp_mod_soft( X, A, E, N, _RR );
    }
#else
    /* Hardware approach */
    ret = esp_mpi_exp_mod( X, A, E, N, _RR );
#endif
    /* Note: For software only approach, it gets handled in mbedTLS library.
    This file is not part of build objects for that case */

    return ret;
}

#endif /* (MBEDTLS_MPI_EXP_MOD_ALT || MBEDTLS_MPI_EXP_MOD_ALT_FALLBACK) */

#if defined(MBEDTLS_MPI_MUL_MPI_ALT) /* MBEDTLS_MPI_MUL_MPI_ALT */

static int mpi_mult_mpi_failover_mod_mult( mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y, size_t z_words);
static int mpi_mult_mpi_overlong(mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y, size_t y_words, size_t z_words);
static int mpi_mult_mpi_soft(mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y);

/* Below this operand size the hardware unit is slower than a software
   multiply. The peripheral's per-call cost is fixed -- crypto lock, clock
   enable, the hardware passes, clock disable, unlock -- and does not shrink
   with the operands, while a software multiply is O(n^2). Measured on an
   ESP32-D0WD-V3 at 240 MHz, microseconds per mbedtls_mpi_mul_mpi():

        operand bits    software    hardware
             256           9.78       19.49
             384          21.8        23.4
             512          29.22       22.15
            1024         100.80       36.04
            4096        1467.20      457.92

   so the crossover sits between 384 and 512 bits. That matters because an
   ECDHE-ECDSA handshake is thousands of 256-bit multiplies: with the
   peripheral taking all of them, a P-256 ECDSA verify costs 416.99 ms
   against 327.75 ms in software on the same build.

   Expressed in bits of one operand as presented to the hardware, matching
   the SOC_RSA_MAX_BIT_LEN test below it. */
/* The value is chosen to route the operand sizes that actually occur, not to
   match the measured crossover to the bit. Near the threshold those sizes are
   few -- 256 and 384 for P-256 and P-384, 1024 and above for RSA -- so the
   constant only has to decide which side of 256 and 384 it falls on, and every
   value between two of those sizes behaves identically. Smaller operands reach
   the test as well, but sit below every candidate and route the same way
   whichever one is chosen.

   The per-target values, the measurements behind them, and how the choice was
   made for the parts whose crossover sits near 384 are in the commit message.
   That choice is not uniform: it is made on the size of the loss on each side,
   which is one-sided at 240 MHz but close to even at 80 MHz.

   Not named SOC_: this depends on the CPU frequency the build runs at and not
   on the silicon alone, so it does not belong in soc_caps.h. The #ifndef still
   lets a header set it first if that ever changes.

   Under CONFIG_PM_ENABLE the CPU frequency varies at run time and this follows
   the configured maximum, so a build sitting at a lower frequency uses a
   constant slightly too high. Near the crossover the two costs are equal by
   definition, so that error is small. */
#ifndef ESP_MPI_HW_MIN_BIT_LEN

/* The per-target chain below tests CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ. In #if an
   undefined identifier is 0, which would read as the slowest clock and pick the
   smaller constant with no diagnostic -- the wrong side of 384 on the parts
   where that matters. This file gets the symbol transitively; nothing
   force-includes sdkconfig.h. Require it rather than assume it. */
#if !defined(CONFIG_MBEDTLS_MPI_HW_MIN_BIT_LEN) || CONFIG_MBEDTLS_MPI_HW_MIN_BIT_LEN <= 0
#if !defined(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ)
#error "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ is not visible here; include sdkconfig.h"
#endif
#endif

#if defined(CONFIG_MBEDTLS_MPI_HW_MIN_BIT_LEN) && CONFIG_MBEDTLS_MPI_HW_MIN_BIT_LEN > 0
/* Measured by the user and set in Kconfig; it wins over everything below. */
#define ESP_MPI_HW_MIN_BIT_LEN CONFIG_MBEDTLS_MPI_HW_MIN_BIT_LEN

#elif defined(CONFIG_IDF_TARGET_ESP32)          /* Xtensa LX6 */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ <= 80
#define ESP_MPI_HW_MIN_BIT_LEN 384
#else
#define ESP_MPI_HW_MIN_BIT_LEN 512
#endif

#elif defined(CONFIG_IDF_TARGET_ESP32S2)        /* Xtensa LX7 */
/* No frequency split, deliberately: the crossover is 325 bits at 240 MHz and a
   lower clock only moves it down, so it stays inside the 256..384 band at every
   frequency and the whole band maps to one constant. */
#define ESP_MPI_HW_MIN_BIT_LEN 384

#elif defined(CONFIG_IDF_TARGET_ESP32S3)        /* Xtensa LX7 */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ <= 80
#define ESP_MPI_HW_MIN_BIT_LEN 384
#else
#define ESP_MPI_HW_MIN_BIT_LEN 512
#endif

#elif defined(CONFIG_IDF_TARGET_ESP32C3)        /* RISC-V */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ <= 80
#define ESP_MPI_HW_MIN_BIT_LEN 256
#else
#define ESP_MPI_HW_MIN_BIT_LEN 384
#endif

#elif defined(CONFIG_IDF_TARGET_ESP32C5)        /* RISC-V */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ <= 160
#define ESP_MPI_HW_MIN_BIT_LEN 384
#else
#define ESP_MPI_HW_MIN_BIT_LEN 512
#endif

#elif defined(CONFIG_IDF_TARGET_ESP32C6)        /* RISC-V */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ <= 120
#define ESP_MPI_HW_MIN_BIT_LEN 384
#else
#define ESP_MPI_HW_MIN_BIT_LEN 512
#endif

#elif defined(CONFIG_IDF_TARGET_ESP32H2)        /* RISC-V */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ <= 64
#define ESP_MPI_HW_MIN_BIT_LEN 384
#else
#define ESP_MPI_HW_MIN_BIT_LEN 512
#endif

#elif defined(CONFIG_IDF_TARGET_ESP32P4)        /* RISC-V */
#define ESP_MPI_HW_MIN_BIT_LEN 512

#elif defined(CONFIG_IDF_TARGET_ESP32S31)       /* RISC-V, despite the S prefix */
#define ESP_MPI_HW_MIN_BIT_LEN 512

#else
/* Not measured on this target. 512 keeps P-256 and P-384 in software, which is
   the case the accelerator is known to lose, and leaves RSA on the unit. */
#define ESP_MPI_HW_MIN_BIT_LEN 512
#endif

#endif /* ESP_MPI_HW_MIN_BIT_LEN */

/* Z = X * Y */
int mbedtls_mpi_mul_mpi( mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y )
{
    int ret = 0;
    size_t x_bits = mbedtls_mpi_bitlen(X);
    size_t y_bits = mbedtls_mpi_bitlen(Y);
    size_t x_words, y_words, z_words, hw_words;
    /* Short-circuit eval if either argument is 0 or 1.

       This is needed as the mpi modular division
       argument will sometimes call in here when one
       argument is too large for the hardware unit, but the other
       argument is zero or one.
    */
    if (x_bits == 0 || y_bits == 0) {
        ret = mbedtls_mpi_lset(Z, 0);
        return ret;
    }
    if (x_bits == 1) {
        ret = mbedtls_mpi_copy(Z, Y);
        Z->MBEDTLS_PRIVATE(s) *= X->MBEDTLS_PRIVATE(s);
        return ret;
    }
    if (y_bits == 1) {
        ret = mbedtls_mpi_copy(Z, X);
        Z->MBEDTLS_PRIVATE(s) *= Y->MBEDTLS_PRIVATE(s);
        return ret;
    }

    /* Too small for the hardware unit to be worth its per-call cost. Tested on
       the real operand size, not on hw_words: mpi_ll_calculate_hardware_words()
       rounds up to a multiple of 16 words, so a 256-bit operand is already
       presented to the peripheral as 512 bits and hw_words would never be below
       the threshold. That rounding is also why the hardware cost is flat from
       256 to 512 bits while the software cost is not.

       Done before the grow below, because the software path handles Z aliasing
       X or Y itself. */
    if (MAX(x_bits, y_bits) < ESP_MPI_HW_MIN_BIT_LEN) {
        return mpi_mult_mpi_soft(Z, X, Y);
    }

    /* Only the hardware path below needs these, and this function is on the hot
       path for the small multiplies the test above diverts, so they are computed
       after it rather than before. */
    x_words  = bits_to_words(x_bits);
    y_words  = bits_to_words(y_bits);
    z_words  = bits_to_words(x_bits + y_bits);
    hw_words = mpi_hal_calc_hardware_words(MAX(x_words, y_words)); // length of one operand in hardware

    /* Grow Z to result size early, avoid interim allocations */
    MBEDTLS_MPI_CHK( mbedtls_mpi_grow(Z, z_words) );

    /* If either factor is over 2048 bits, we can't use the standard hardware multiplier
       (it assumes result is double longest factor, and result is max 4096 bits.)

       However, we can fail over to mod_mult for up to 4096 bits of result (modulo
       multiplication doesn't have the same restriction, so result is simply the
       number of bits in X plus number of bits in in Y.)
    */
    if (hw_words * 32 > SOC_RSA_MAX_BIT_LEN/2) {
        if (z_words * 32 <= SOC_RSA_MAX_BIT_LEN) {
            /* Note: it's possible to use mpi_mult_mpi_overlong
               for this case as well, but it's very slightly
               slower and requires a memory allocation.
            */
            return mpi_mult_mpi_failover_mod_mult(Z, X, Y, z_words);
        } else {
            /* Still too long for the hardware unit... */
            if (y_words > x_words) {
                return mpi_mult_mpi_overlong(Z, X, Y, y_words, z_words);
            } else {
                return mpi_mult_mpi_overlong(Z, Y, X, x_words, z_words);
            }
        }
    }

    /* Otherwise, we can use the (faster) multiply hardware unit */
    esp_mpi_enable_hardware_hw_op();

    esp_mpi_mul_mpi_hw_op(X, Y, hw_words);

    /* Read back the result */
    mpi_hal_read_result_hw_op(Z->MBEDTLS_PRIVATE(p), Z->MBEDTLS_PRIVATE(n), z_words);

    esp_mpi_disable_hardware_hw_op();

    Z->MBEDTLS_PRIVATE(s) = X->MBEDTLS_PRIVATE(s) * Y->MBEDTLS_PRIVATE(s);

cleanup:
    return ret;
}

/* Largest operand this path can see. The caller only routes here below
   ESP_MPI_HW_MIN_BIT_LEN bits, which bounds the stack copies below.
   BITS_TO_LIMBS() comes from bignum_core.h, included above, and is the
   library's own rounding-up in units of mbedtls_mpi_uint. */
#define MPI_SOFT_MAX_WORDS  BITS_TO_LIMBS(ESP_MPI_HW_MIN_BIT_LEN)

/* mpi_mult_mpi_overlong() slices its longer operand in place: Yp and Ypp are
   mbedtls_mpi values whose p borrows Y's limb array, and it then calls back in
   with the caller's Z, which may alias Y. This function's aliasing guard
   compares mbedtls_mpi POINTERS, so it cannot see that overlap -- a slice is a
   different object sharing the same limbs -- and mbedtls_mpi_lset(Z, 0) below
   would destroy the operand before it is read. The hardware path is immune,
   because it loads both operands into the peripheral first.

   The threshold keeps that unreachable: overlong is only entered when the two
   operands together exceed SOC_RSA_MAX_BIT_LEN, and it halves the longer one,
   so the recursive call stays on the hardware path as long as the threshold is
   below about a third of SOC_RSA_MAX_BIT_LEN. Kconfig caps the value at 1024,
   which satisfies this on every target; the assert catches a header or a table
   entry that sets it some other way. */
_Static_assert(3 * MPI_SOFT_MAX_WORDS <= SOC_RSA_MAX_BIT_LEN / 32,
               "ESP_MPI_HW_MIN_BIT_LEN too large: the software multiply becomes "
               "reachable from mpi_mult_mpi_overlong() with Z aliasing Y");

/* Software multiply, for operands below ESP_MPI_HW_MIN_BIT_LEN.

   MBEDTLS_MPI_MUL_MPI_ALT compiles the library's own mbedtls_mpi_mul_mpi()
   out entirely, and unlike exp_mod -- which has MBEDTLS_MPI_EXP_MOD_ALT_FALLBACK
   and mbedtls_mpi_exp_mod_soft() for exactly this purpose -- there is no
   upstream mul_mpi equivalent to fall back to. So this mirrors the library
   implementation, over the same mbedtls_mpi_core_mul() it would have used.

   Z may alias X or Y, which is why the operands are copied first and why this
   is called before the caller grows Z. */
static int mpi_mult_mpi_soft(mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y)
{
    /* Z may alias X or Y, and Z is cleared before the operands are read, so an
       aliased operand has to be copied first. The library copies into a heap
       MPI. Here the operands are bounded by the routing threshold, so the copy
       fits on the stack. That matters: inside an RSA-2048 public operation every
       small multiply aliases Z with an operand, and the allocation costs about
       4.4 us, more than the multiply itself. */
    mbedtls_mpi_uint tx[MPI_SOFT_MAX_WORDS];
    mbedtls_mpi_uint ty[MPI_SOFT_MAX_WORDS];
    const mbedtls_mpi_uint *xp = X->MBEDTLS_PRIVATE(p);
    const mbedtls_mpi_uint *yp = Y->MBEDTLS_PRIVATE(p);
    /* Read both signs before Z is written, because Z may be X or Y. */
    const int z_sign = X->MBEDTLS_PRIVATE(s) * Y->MBEDTLS_PRIVATE(s);
    size_t i, j;
    int ret;

    for (i = X->MBEDTLS_PRIVATE(n); i > 0; i--) {
        if (X->MBEDTLS_PRIVATE(p)[i - 1] != 0) {
            break;
        }
    }
    for (j = Y->MBEDTLS_PRIVATE(n); j > 0; j--) {
        if (Y->MBEDTLS_PRIVATE(p)[j - 1] != 0) {
            break;
        }
    }

    if (Z == X) {
        memcpy(tx, xp, i * sizeof(mbedtls_mpi_uint));
        xp = tx;
    }
    if (Z == Y) {
        memcpy(ty, yp, j * sizeof(mbedtls_mpi_uint));
        yp = ty;
    }

    ret = mbedtls_mpi_grow(Z, i + j);
    if (ret == 0) {
        ret = mbedtls_mpi_lset(Z, 0);
    }

    /* i and j are both >= 1 on the only path that reaches this function: the
       caller returns early for operands of 0 or 1 bits before the routing test
       that leads here. This test and the sign fallback below therefore mirror
       the library implementation so the function stays correct on its own
       terms, rather than guarding a case that can occur today. */
    if (ret == 0 && i > 0 && j > 0) {
        mbedtls_mpi_core_mul(Z->MBEDTLS_PRIVATE(p), xp, i, yp, j);
    }

    /* The stack copies can hold secret-dependent limbs: with the routing
       threshold in place, P-256 field multiplies reach this path, and their
       operands are intermediates of a scalar multiplication. The heap MPIs
       these copies replaced were wiped by mbedtls_mpi_free(), so wipe here too
       rather than quietly dropping that property. The multiply is folded into
       the branch above so that this runs on the error path as well. */
    if (xp == tx) {
        mbedtls_platform_zeroize(tx, i * sizeof(mbedtls_mpi_uint));
    }
    if (yp == ty) {
        mbedtls_platform_zeroize(ty, j * sizeof(mbedtls_mpi_uint));
    }

    if (ret != 0) {
        return ret;
    }

    /* A zero magnitude must carry a positive sign; see the note above on why
       that case is not reachable from the current caller. */
    Z->MBEDTLS_PRIVATE(s) = (i == 0 || j == 0) ? 1 : z_sign;
    return 0;
}

int mbedtls_mpi_mul_int( mbedtls_mpi *X, const mbedtls_mpi *A, mbedtls_mpi_uint b )
{
    mbedtls_mpi _B;
    mbedtls_mpi_uint p[1];

    _B.MBEDTLS_PRIVATE(s) = 1;
    _B.MBEDTLS_PRIVATE(n) = 1;
    _B.MBEDTLS_PRIVATE(p) = p;
    p[0] = b;

    return( mbedtls_mpi_mul_mpi( X, A, &_B ) );
}

/* Deal with the case when X & Y are too long for the hardware unit, by splitting one operand
   into two halves.

   Y must be the longer operand

   Slice Y into Yp, Ypp such that:
   Yp = lower 'b' bits of Y
   Ypp = upper 'b' bits of Y (right shifted)

   Such that
   Z = X * Y
   Z = X * (Yp + Ypp<<b)
   Z = (X * Yp) + (X * Ypp<<b)

   Note that this function may recurse multiple times, if both X & Y
   are too long for the hardware multiplication unit.
*/
static int mpi_mult_mpi_overlong(mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y, size_t y_words, size_t z_words)
{
    int ret = 0;
    mbedtls_mpi Ztemp;
    /* Rather than slicing in two on bits we slice on limbs (32 bit words) */
    const size_t words_slice = y_words / 2;
    /* Yp holds lower bits of Y (declared to reuse Y's array contents to save on copying) */
    const mbedtls_mpi Yp = {
        .MBEDTLS_PRIVATE(p) = Y->MBEDTLS_PRIVATE(p),
        .MBEDTLS_PRIVATE(n) = words_slice,
        .MBEDTLS_PRIVATE(s) = Y->MBEDTLS_PRIVATE(s)
    };
    /* Ypp holds upper bits of Y, right shifted (also reuses Y's array contents) */
    const mbedtls_mpi Ypp = {
        .MBEDTLS_PRIVATE(p) = Y->MBEDTLS_PRIVATE(p) + words_slice,
        .MBEDTLS_PRIVATE(n) = y_words - words_slice,
        .MBEDTLS_PRIVATE(s) = Y->MBEDTLS_PRIVATE(s)
    };
    mbedtls_mpi_init(&Ztemp);

    /* Get result Ztemp = Yp * X (need temporary variable Ztemp) */
    MBEDTLS_MPI_CHK( mbedtls_mpi_mul_mpi(&Ztemp, X, &Yp) );

    /* Z = Ypp * Y */
    MBEDTLS_MPI_CHK( mbedtls_mpi_mul_mpi(Z, X, &Ypp) );

    /* Z = Z << b */
    MBEDTLS_MPI_CHK( mbedtls_mpi_shift_l(Z, words_slice * 32) );

    /* Z += Ztemp */
    MBEDTLS_MPI_CHK( mbedtls_mpi_add_mpi(Z, Z, &Ztemp) );

cleanup:
    mbedtls_mpi_free(&Ztemp);

    return ret;
}


static int mpi_mult_mpi_failover_mod_mult( mbedtls_mpi *Z, const mbedtls_mpi *X, const mbedtls_mpi *Y, size_t z_words)
{
    int ret;
    size_t hw_words = mpi_hal_calc_hardware_words(z_words);

    esp_mpi_enable_hardware_hw_op();

    esp_mpi_mult_mpi_failover_mod_mult_hw_op(X, Y, hw_words );
    MBEDTLS_MPI_CHK( mbedtls_mpi_grow(Z, hw_words) );

    /* Read back the result */
    mpi_hal_read_result_hw_op(Z->MBEDTLS_PRIVATE(p), Z->MBEDTLS_PRIVATE(n), hw_words);

    Z->MBEDTLS_PRIVATE(s) = X->MBEDTLS_PRIVATE(s) * Y->MBEDTLS_PRIVATE(s);

    /*
     * Relevant: https://github.com/espressif/esp-idf/issues/11850
     *
     * If z_words < mpi_words(Z) (the actual words taken by the MPI result),
     * the assert fails due to unsigned arithmetic - most likely hardware
     * peripheral has produced an incorrect result for MPI operation.
     * This can happen if data fed to the peripheral register was incorrect.
     *
     * z_words is calculated as the worst-case possible size of the result
     * MPI Z. The difference between z_words and the actual words taken by
     * the MPI result (mpi_words(Z)) can be a maximum of 1 word.
     * The value z_bits (actual bits taken by the MPI result) is calculated
     * as x_bits + y_bits bits, however, in some cases, z_bits can be
     * x_bits + y_bits - 1 bits (see example below).
     * 0b1111 * 0b1111 = 0b11100001 -> 8 bits
     * 0b1000 * 0b1000 = 0b01000000 -> 7 bits.
     * The code rounds up to the nearest word size, so the maximum difference
     * could be of only 1 word. The assert handles this.
     *
     */
    assert(z_words - mpi_words(Z) <= (size_t)1);
cleanup:
    esp_mpi_disable_hardware_hw_op();
    return ret;
}

#endif /* MBEDTLS_MPI_MUL_MPI_ALT */
