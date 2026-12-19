/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <bit>
#include <cstdlib>
#include <new>
#include <sdkconfig.h>

#ifndef CONFIG_COMPILER_CXX_EXCEPTIONS

/*
 * libstdc++ implements the nothrow forms of operator new by calling the throwing form and catching
 * std::bad_alloc. With exceptions disabled the throw ends in the abort stub in cxx_exception_stubs.cpp
 * before the catch, so new (std::nothrow) aborts instead of returning nullptr. The definitions below
 * replace the four nothrow forms with the same allocation loop libstdc++ uses, returning nullptr where
 * it would throw. The throwing forms and operator delete stay libstdc++'s.
 *
 * libstdc++ keeps each nothrow form in its own archive member, so defining them here keeps those members
 * out of the link. All four forms share this object, so they are weak: an application that defines some
 * of them itself still links, and its definitions are used. Unlike libstdc++'s, these forms do not go
 * through a replaced throwing operator new; an application that replaces the throwing forms has to
 * replace the nothrow forms as well if that matters.
 */

namespace {

// Standard new_handler loop: retry after each handler call, give up once no handler is installed
template<typename Alloc>
void *alloc_or_null(std::size_t size, Alloc alloc) noexcept
{
    // malloc(0) may return NULL, but operator new must return a distinct pointer
    if (size == 0) {
        size = 1;
    }
    for (;;) {
        void *ptr = alloc(size);
        if (ptr != nullptr) {
            return ptr;
        }
        std::new_handler handler = std::get_new_handler();
        if (handler == nullptr) {
            return nullptr;
        }
        handler();
    }
}

} // namespace

__attribute__((weak)) void *operator new (std::size_t size, const std::nothrow_t &) noexcept
{
    return alloc_or_null(size, std::malloc);
}

// libstdc++'s aligned operator new allocates with memalign and its aligned operator delete frees with
// free(); aligned_alloc goes to the same heap_caps_aligned_alloc_default in ESP-IDF, so the pairing holds
__attribute__((weak)) void *operator new (std::size_t size, std::align_val_t align, const std::nothrow_t &) noexcept
{
    std::size_t alignment = static_cast<std::size_t>(align);
    if (!std::has_single_bit(alignment)) {
        return nullptr;
    }
    return alloc_or_null(size, [alignment](std::size_t n) {
        return ::aligned_alloc(alignment, n);
    });
}

// The array forms go through the scalar forms, as in libstdc++, so replacing a scalar form covers both
__attribute__((weak)) void *operator new[](std::size_t size, const std::nothrow_t &tag) noexcept
{
    return ::operator new (size, tag);
}

__attribute__((weak)) void *operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t &tag) noexcept
{
    return ::operator new (size, align, tag);
}

#endif // CONFIG_COMPILER_CXX_EXCEPTIONS
