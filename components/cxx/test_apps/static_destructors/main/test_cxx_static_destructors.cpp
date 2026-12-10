/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <cstdio>

/*
 * Objects with static storage duration and a non-trivial destructor register
 * that destructor with __cxa_atexit() when they are constructed. Nothing else
 * in this app calls atexit() or on_exit(): no thread_local objects with a
 * destructor, no std::thread, std::mutex or iostream. So whether the libc exit
 * handler table is linked depends only on CONFIG_COMPILER_CXX_STATIC_DESTRUCTORS.
 */
struct Counted {
    explicit Counted(int value) : value(value) {}
    ~Counted()
    {
        value = 0;
    }
    int value;
};

static Counted global_object(1);

static int function_local_value()
{
    static Counted local_object(2);
    return local_object.value;
}

extern "C" void app_main(void)
{
    printf("Static objects constructed: %d %d\n", global_object.value, function_local_value());
}
