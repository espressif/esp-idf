/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdint>
#include <new>
#include <stdexcept>
#include <vector>
#include "esp_compiler.h"
#include "unity.h"

extern "C" void setUp()
{
}

extern "C" void tearDown()
{
}

TEST_CASE("std::out_of_range exception when -fno-exceptions", "[cxx][reset=abort,SW_CPU_RESET]")
{
    std::vector<int> v(10);
// suppress warning because of this test
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
    v.at(20) = 42;
#pragma GCC diagnostic pop
    TEST_FAIL_MESSAGE("Unreachable because we are aborted on the line above");
}

TEST_CASE("std::bad_alloc exception when -fno-exceptions", "[cxx][reset=abort,SW_CPU_RESET]")
{
    std::string s = std::string(2000000000, 'a');
    (void)s;
    TEST_FAIL_MESSAGE("Unreachable because we are aborted on the line above");
}

// No target has this much memory, so these allocations fail
struct Huge {
    char data[0x40000000];
};

struct alignas(256) HugeAligned {
    char data[0x40000000];
};

struct alignas(256) Aligned {
    char data[256];
};

// The compiler may elide an allocation whose result is only null-checked and treat it as
// successful, so every pointer under test escapes through this store first
static void *volatile s_escaped;

static void *escape(void *ptr)
{
    s_escaped = ptr;
    return ptr;
}

TEST_CASE("new (std::nothrow) returns nullptr when -fno-exceptions", "[cxx]")
{
    TEST_ASSERT_NULL(escape(new (std::nothrow) Huge));
    TEST_ASSERT_NULL(escape(new (std::nothrow) Huge[1]));
    TEST_ASSERT_NULL(escape(new (std::nothrow) HugeAligned));
    TEST_ASSERT_NULL(escape(new (std::nothrow) HugeAligned[1]));

    char *buf = static_cast<char *>(escape(new (std::nothrow) char[16]));
    TEST_ASSERT_NOT_NULL(buf);
    delete[] buf;

    // a zero size request must still return a distinct pointer
    ESP_COMPILER_DIAGNOSTIC_PUSH_IGNORE("-Walloc-size")
    char *empty = static_cast<char *>(escape(new (std::nothrow) char[0]));
    ESP_COMPILER_DIAGNOSTIC_POP("-Walloc-size")
    TEST_ASSERT_NOT_NULL(empty);
    delete[] empty;

    Aligned *aligned = static_cast<Aligned *>(escape(new (std::nothrow) Aligned));
    TEST_ASSERT_NOT_NULL(aligned);
    TEST_ASSERT_EQUAL(0, reinterpret_cast<uintptr_t>(aligned) % 256);
    delete aligned;

    Aligned *aligned_array = static_cast<Aligned *>(escape(new (std::nothrow) Aligned[2]));
    TEST_ASSERT_NOT_NULL(aligned_array);
    TEST_ASSERT_EQUAL(0, reinterpret_cast<uintptr_t>(aligned_array) % 256);
    delete[] aligned_array;
}

static int s_new_handler_calls;

static void count_and_uninstall_new_handler()
{
    s_new_handler_calls++;
    std::set_new_handler(nullptr);
}

TEST_CASE("new (std::nothrow) runs the new_handler when -fno-exceptions", "[cxx]")
{
    s_new_handler_calls = 0;
    std::set_new_handler(count_and_uninstall_new_handler);
    TEST_ASSERT_NULL(escape(new (std::nothrow) Huge));
    TEST_ASSERT_EQUAL(1, s_new_handler_calls);
    TEST_ASSERT_NULL(std::get_new_handler());
}

extern "C" void app_main(void)
{
    printf("CXX NO EXCEPTION TEST\n");
    unity_run_menu();
}
