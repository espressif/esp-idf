/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdlib>
#include <new>

/* Exception-free allocation operators for the TEE build: the libstdc++ ones pull in
 * the exception handling and type-info support code. */

void *operator new (size_t size)
{
    void *ptr = malloc(size ? size : 1);
    if (ptr == nullptr) {
        abort();
    }
    return ptr;
}

void *operator new[](size_t size)
{
    return operator new (size);
}

void *operator new (size_t size, const std::nothrow_t &) noexcept
{
    return malloc(size ? size : 1);
}

void *operator new[](size_t size, const std::nothrow_t &tag) noexcept
{
    return operator new (size, tag);
}

void operator delete (void *ptr) noexcept
{
    free(ptr);
}

void operator delete[](void *ptr) noexcept
{
    free(ptr);
}

void operator delete (void *ptr, size_t) noexcept
{
    free(ptr);
}

void operator delete[](void *ptr, size_t) noexcept
{
    free(ptr);
}
