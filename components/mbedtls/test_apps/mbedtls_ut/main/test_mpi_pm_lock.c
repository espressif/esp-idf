/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stddef.h>
#include "unity.h"
#include "sdkconfig.h"

#if CONFIG_PM_ENABLE && CONFIG_MBEDTLS_MPI_USE_INTERRUPT

#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include "mbedtls/bignum.h"
#include "esp_pm.h"

typedef struct {
    size_t cpu_freq_max;
    size_t no_light_sleep;
} pm_counts_t;

static pm_counts_t pm_lock_counts(void)
{
    esp_pm_lock_stats_t stats[ESP_PM_LOCK_MAX];
    TEST_ESP_OK(esp_pm_get_lock_stats_all(stats));
    return (pm_counts_t) {
        .cpu_freq_max = stats[ESP_PM_CPU_FREQ_MAX].acquired,
        .no_light_sleep = stats[ESP_PM_NO_LIGHT_SLEEP].acquired,
    };
}

TEST_CASE("MPI exp_mod releases PM locks", "[mpi][pm]")
{
    mbedtls_mpi X, Y, M, Z;
    mbedtls_mpi_init(&X);
    mbedtls_mpi_init(&Y);
    mbedtls_mpi_init(&M);
    mbedtls_mpi_init(&Z);

    TEST_ASSERT_EQUAL(0, mbedtls_mpi_lset(&X, 3));
    TEST_ASSERT_EQUAL(0, mbedtls_mpi_read_string(&M, 16, "7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF"));
    TEST_ASSERT_EQUAL(0, mbedtls_mpi_sub_int(&Y, &M, 1));

    pm_counts_t before = pm_lock_counts();
    int ret = mbedtls_mpi_exp_mod(&Z, &X, &Y, &M, NULL);
    pm_counts_t after = pm_lock_counts();
    int cmp = mbedtls_mpi_cmp_int(&Z, 1);

    mbedtls_mpi_free(&X);
    mbedtls_mpi_free(&Y);
    mbedtls_mpi_free(&M);
    mbedtls_mpi_free(&Z);

    TEST_ASSERT_EQUAL(0, ret);
    TEST_ASSERT_EQUAL(0, cmp);
    TEST_ASSERT_EQUAL(before.cpu_freq_max, after.cpu_freq_max);
    TEST_ASSERT_EQUAL(before.no_light_sleep, after.no_light_sleep);
}

#endif
