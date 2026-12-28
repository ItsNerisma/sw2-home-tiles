#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Registers a PSC power-management module so shutdown requests reach the
 * mounter while NCM, NS and FS still serve IPC. */
bool powerInitialize(void);
void powerExit(void);

/* Handles pending PSC requests. Returns at once unless the console goes to
 * sleep: it then returns after the wake, so the calling thread cannot use NS or
 * FS while they sleep. Other threads must not rely on this. A ReadyShutdown
 * request calls on_shutdown before it is acknowledged. Returns true when at
 * least one request was handled. */
bool powerPoll(void (*on_shutdown)(void));

/* Same as powerPoll, but waits up to timeout_ns for a first request. Without
 * a PSC module it only waits. */
bool powerWait(void (*on_shutdown)(void), uint64_t timeout_ns);
