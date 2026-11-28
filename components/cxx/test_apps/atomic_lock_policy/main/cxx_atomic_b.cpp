/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// GCC + picolibc passes atomic_lock_policy.specs, which injects
// -D_GLIBCXX_HAVE_ATOMIC_LOCK_POLICY=1 from inside the compiler spec, so a
// command-line -U does not clear it. Undefine before <memory> when the
// build-system test asks for a mixed policy.
#ifdef TEST_INVALID_LOCK_POLICIES
#undef _GLIBCXX_HAVE_ATOMIC_LOCK_POLICY
#endif
#include <memory>

// By default compiled with the same project-wide atomic lock policy as
// cxx_atomic_a.cpp. When TEST_INVALID_LOCK_POLICIES is set, this TU instantiates
// a different __gnu_cxx::_Lock_policy.
int cxx_atomic_use_b(void)
{
    auto p = std::make_shared<int>(2);
    return *p;
}
