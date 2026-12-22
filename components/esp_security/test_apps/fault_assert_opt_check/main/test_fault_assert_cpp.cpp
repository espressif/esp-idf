/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * C++ cases for the ESP_FAULT_ASSERT() regression guard. In C++ the macro evaluates its condition
 * in a lambda; see test_fault_assert.c for how the checks work.
 */

#include <cstdint>
#include "esp_fault.h"
#include "esp_attr.h"

extern "C" {
    extern volatile bool fa_test_flag;
    extern volatile uint8_t fa_test_cmd;

    bool test_fa_cpp_guarded_flag(void);
    int test_fa_cpp_inline_helper(void);
    int test_fa_cpp_member(void);
}

namespace {

inline bool cmd_allowed(uint8_t cmd)
{
    switch (cmd) {
    case 0x05:
    case 0x35:
    case 0x9F:
        return true;
    default:
        return false;
    }
}

struct gate_t {
    bool armed;

    /* The condition reads a member through "this" */
    __attribute__((always_inline)) inline int check() const
    {
        if (!armed) {
            return -1;
        }
        ESP_FAULT_ASSERT(armed);
        return 0;
    }
};

} // namespace

/* Cached bool guarded by an early return */
extern "C" bool NOINLINE_ATTR test_fa_cpp_guarded_flag(void)
{
    bool valid = fa_test_flag;
    if (!valid) {
        return false;
    }
    ESP_FAULT_ASSERT(valid);
    return true;
}

/* Inline helper that only uses its argument, called again inside the assert */
extern "C" int NOINLINE_ATTR test_fa_cpp_inline_helper(void)
{
    uint8_t cmd = fa_test_cmd;
    if (!cmd_allowed(cmd)) {
        return -1;
    }
    ESP_FAULT_ASSERT(cmd_allowed(cmd));
    return 0;
}

/* Member variable read through "this" */
extern "C" int NOINLINE_ATTR test_fa_cpp_member(void)
{
    gate_t gate = { .armed = fa_test_flag };
    return gate.check();
}
