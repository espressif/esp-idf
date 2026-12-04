/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

/*
Test sleeps in a task

Purpose:
    - Test that usleep() and nanosleep() called from a task are never shorter than asked, whatever the position
      within the current tick at which they start, and that sleep() is not shorter than asked
    - Test that nanosleep() is not several times longer than asked
    - Test that nanosleep() rejects invalid arguments
    - Test that a signal delivered to the simulator's tick thread does not shorten ticks

Procedure:
    - Sleep with usleep() and nanosleep() for durations around one tick, each call started at several points
      within a tick, measuring with CLOCK_MONOTONIC; sleep() is built on nanosleep() and is called once
    - For the tick thread, a non-FreeRTOS thread sends a caught signal to every other thread every 2 ms while a
      task sleeps

Expected:
    - Every measured sleep is at least as long as asked
*/

#define TICK_US                 (1000000 / configTICK_RATE_HZ)
#define TEST_SLEEP_PHASES       10      // Start points tried within a tick

typedef int (*sleep_fn_t)(uint32_t us);

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void spin_us(uint64_t us)
{
    uint64_t end = now_us() + us;
    while (now_us() < end) {
    }
}

static int sleep_with_usleep(uint32_t us)
{
    return usleep(us);
}

static int sleep_with_nanosleep(uint32_t us)
{
    struct timespec req = {
        .tv_sec = us / 1000000,
        .tv_nsec = (long)(us % 1000000) * 1000,
    };
    return nanosleep(&req, NULL);
}

static void test_sleeps_at_least(sleep_fn_t sleep_fn, uint32_t us)
{
    for (int phase = 0; phase < TEST_SLEEP_PHASES; phase++) {
        /* Start from a tick boundary, then move into the tick */
        vTaskDelay(1);
        spin_us((uint64_t)TICK_US * phase / TEST_SLEEP_PHASES);

        uint64_t start = now_us();
        TEST_ASSERT_EQUAL(0, sleep_fn(us));
        TEST_ASSERT_GREATER_OR_EQUAL_UINT64(us, now_us() - start);
    }
}

TEST_CASE("Sleeps in a task are never shorter than asked", "[freertos]")
{
    const uint32_t durations_us[] = { 1, TICK_US / 2, TICK_US, TICK_US * 3 / 2, TICK_US * 2 + 1 };
    for (size_t i = 0; i < sizeof(durations_us) / sizeof(durations_us[0]); i++) {
        test_sleeps_at_least(sleep_with_usleep, durations_us[i]);
        test_sleeps_at_least(sleep_with_nanosleep, durations_us[i]);
    }

    uint64_t start = now_us();
    TEST_ASSERT_EQUAL(0, sleep(1));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT64(1000000, now_us() - start);
}

TEST_CASE("nanosleep in a task is not several times longer than asked", "[freertos]")
{
    /* A correct 100 ms sleep ends within two ticks after the 100 ms, plus slack for a loaded host. Counted in the
     * wrong unit, it would take 1000 / configTICK_RATE_HZ times as long. */
    struct timespec req = { .tv_nsec = 100 * 1000000 };
    uint64_t start = now_us();
    TEST_ASSERT_EQUAL(0, nanosleep(&req, NULL));
    TEST_ASSERT_LESS_THAN_UINT64(100000 + 2 * TICK_US + 300000, now_us() - start);
}

TEST_CASE("nanosleep in a task rejects invalid arguments", "[freertos]")
{
    struct timespec req = { .tv_nsec = 1000000000 };
    errno = 0;
    TEST_ASSERT_EQUAL(-1, nanosleep(&req, NULL));
    TEST_ASSERT_EQUAL(EINVAL, errno);

    req = (struct timespec) { .tv_nsec = -1 };
    errno = 0;
    TEST_ASSERT_EQUAL(-1, nanosleep(&req, NULL));
    TEST_ASSERT_EQUAL(EINVAL, errno);

    req = (struct timespec) { .tv_sec = -1 };
    errno = 0;
    TEST_ASSERT_EQUAL(-1, nanosleep(&req, NULL));
    TEST_ASSERT_EQUAL(EINVAL, errno);

    errno = 0;
    TEST_ASSERT_EQUAL(-1, nanosleep(NULL, NULL));
    TEST_ASSERT_EQUAL(EFAULT, errno);

    req = (struct timespec) { 0 };
    TEST_ASSERT_EQUAL(0, nanosleep(&req, NULL));
}

#if defined(__linux__)

#include <dirent.h>
#include <sys/syscall.h>

static atomic_bool s_signaller_run;
static atomic_uint s_signals_sent;

static void ignore_signal(int sig)
{
    (void)sig;
}

/* Sends SIGUSR2 to every thread but this one every 2 ms, the tick thread among them */
static void *signal_all_threads(void *arg)
{
    (void)arg;
    pid_t self = (pid_t)syscall(SYS_gettid);
    while (atomic_load(&s_signaller_run)) {
        DIR *dir = opendir("/proc/self/task");
        if (dir != NULL) {
            struct dirent *ent;
            while ((ent = readdir(dir)) != NULL) {
                pid_t tid = (pid_t)atoi(ent->d_name);
                if (tid > 0 && tid != self && syscall(SYS_tgkill, getpid(), tid, SIGUSR2) == 0) {
                    atomic_fetch_add(&s_signals_sent, 1);
                }
            }
            closedir(dir);
        }
        usleep(2000);
    }
    return NULL;
}

TEST_CASE("Signals to the tick thread do not shorten sleeps in a task", "[freertos]")
{
    struct sigaction sa = { .sa_handler = ignore_signal, .sa_flags = SA_RESTART };
    struct sigaction old_sa;
    sigemptyset(&sa.sa_mask);
    TEST_ASSERT_EQUAL(0, sigaction(SIGUSR2, &sa, &old_sa));

    pthread_t signaller;
    atomic_store(&s_signaller_run, true);
    atomic_store(&s_signals_sent, 0);
    TEST_ASSERT_EQUAL(0, pthread_create(&signaller, NULL, signal_all_threads, NULL));

    uint64_t start = now_us();
    usleep(200000);
    uint64_t usleep_us = now_us() - start;

    start = now_us();
    vTaskDelay(20);
    uint64_t delay_us = now_us() - start;

    atomic_store(&s_signaller_run, false);
    pthread_join(signaller, NULL);
    /* Discard signals still pending on threads that have not run since, so the restored action never sees them */
    signal(SIGUSR2, SIG_IGN);
    sigaction(SIGUSR2, &old_sa, NULL);

    /* Without any signals sent, the checks that follow would test nothing */
    TEST_ASSERT_GREATER_THAN_UINT(0, atomic_load(&s_signals_sent));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT64(200000, usleep_us);
    /* vTaskDelay(20) may end up to a tick early, as the first tick is already under way */
    TEST_ASSERT_GREATER_OR_EQUAL_UINT64(19 * TICK_US, delay_us);
}

#endif /* __linux__ */
