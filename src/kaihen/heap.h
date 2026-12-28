#pragma once

#include <stddef.h>

// Returns the heap size the plugin obtained at startup. A kaiHEN plugin runs
// with the migration policy in the shared system pool, so the requested size
// may not be available; __libnx_initheap falls back to a smaller heap.
size_t pluginHeapBytes(void);
