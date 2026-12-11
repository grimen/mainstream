/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Replacement global operator new for the processor-probe test (the standard
 * replacement point, [new.delete]). When armed, the Nth allocation in the
 * process throws std::bad_alloc, once; every other allocation is malloc.
 */
#include "alloc_fault.h"

#include <stdlib.h>

#include <new>

namespace {

unsigned g_countdown;
int g_fired;

}  // namespace

void *operator new(size_t size)
{
    if (g_countdown && --g_countdown == 0) {
        g_fired = 1;
        throw std::bad_alloc();
    }
    void *p = malloc(size ? size : 1);
    if (!p)
        throw std::bad_alloc();
    return p;
}

void *operator new[](size_t size)
{
    return operator new(size);
}

void operator delete(void *p) noexcept
{
    free(p);
}

void operator delete[](void *p) noexcept
{
    free(p);
}

void operator delete(void *p, size_t) noexcept
{
    free(p);
}

void operator delete[](void *p, size_t) noexcept
{
    free(p);
}

extern "C" void alloc_fault_arm(unsigned nth)
{
    g_fired = 0;
    g_countdown = nth;
}

extern "C" int alloc_fault_disarm(void)
{
    g_countdown = 0;
    return g_fired;
}
