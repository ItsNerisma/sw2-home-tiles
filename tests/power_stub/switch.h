#pragma once

/* The part of libounce that power.c uses, for tests/test_power.c. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef u32 Result;

#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc) ((rc) != 0)
#define KernelError_TimedOut 117
#define KERNELRESULT(name) ((Result)(1 | (KernelError_##name << 9)))

typedef struct {
    int unused;
} Event;

Result eventWait(Event* event, u64 timeout);
void svcSleepThread(s64 nanoseconds);
