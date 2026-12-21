#pragma once

#include <stdbool.h>

/* Registers a PSC power-management module so shutdown requests reach the
 * mounter while NCM, NS and FS still serve IPC. */
bool powerInitialize(void);

/* Handles pending PSC requests without blocking. A ReadyShutdown request calls
 * on_shutdown before it is acknowledged; sleep and wake requests are only
 * acknowledged. Returns true when at least one request was handled. */
bool powerPoll(void (*on_shutdown)(void));
