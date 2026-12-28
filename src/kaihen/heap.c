#include "heap.h"

#include <switch.h>

static const size_t g_heap_candidates[] = {
    0x2000000u, /* 32 MiB: the legacy mounter budget */
    0x1800000u, /* 24 MiB */
    0x1000000u, /* 16 MiB */
    0xc00000u,  /* 12 MiB */
    0x800000u,  /* 8 MiB */
    0x600000u,  /* 6 MiB */
    0x400000u,  /* 4 MiB */
    0x200000u,  /* 2 MiB */
};

static size_t g_heap_bytes;

size_t pluginHeapBytes(void) {
    return g_heap_bytes;
}

/* Replaces libnx's default heap setup. A kaiHEN plugin is started with the
 * migration policy and shares the system pool with HEN and the other plugins,
 * so a fixed 32 MiB request can be refused. Try progressively smaller heaps
 * instead of failing the plugin launch; an NSO title set then fails cleanly
 * with an allocation error when the image is too large for the heap we got. */
void __libnx_initheap(void) {
    extern void* fake_heap_start;
    extern void* fake_heap_end;

    for (size_t i = 0; i < sizeof(g_heap_candidates) /
                               sizeof(g_heap_candidates[0]); i++) {
        const size_t size = g_heap_candidates[i];
        void* address = NULL;
        if (R_SUCCEEDED(svcSetHeapSize(&address, size)) && address) {
            fake_heap_start = address;
            fake_heap_end = (u8*)address + size;
            g_heap_bytes = size;
            return;
        }
    }

    /* Keep the service alive even when the pool is exhausted, so the plugin
     * can report the condition and still route the menu. */
    static u8 tiny_heap[0x40000];
    fake_heap_start = tiny_heap;
    fake_heap_end = tiny_heap + sizeof(tiny_heap);
    g_heap_bytes = sizeof(tiny_heap);
}
