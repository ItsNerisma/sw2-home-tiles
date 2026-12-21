/* SPDX-License-Identifier: MIT
 * IStorage endpoint access adapted from CivSwitchNativeLoader
 * src/loader/danse.c (MIT). The wire shapes are those measured by that
 * project: IStorage Read/Write cmd 0/1 with one B/A descriptor, SFCI header,
 * two u64 inputs, and the two-bucket data window at offset 0x4000.
 */
#include "fs_endpoint.h"

#include <string.h>

#define CHUNK_BYTES 0x4000u
#define DATA_OFFSET 0x4000u
#define DATA_ENTRY_OFFSET 0x90u
#define DESCRIPTOR_BYTES 0x30u
#define POINTER_MIN 0x100000000ull
#define POINTER_MAX 0x8000000000ull

_Static_assert(sizeof(DanseConfig) == DANSE_CONFIG_BYTES,
               "DanseConfig size drifted from the handshake blob");
_Static_assert(__builtin_offsetof(DanseConfig, array) == 0x10u &&
               __builtin_offsetof(DanseConfig, layoutRootVptr) == 0x20u,
               "DanseConfig field offsets drifted");

static _Alignas(0x1000) u8 g_ipc[0x1000];
static _Alignas(0x1000) u8 g_buffer[CHUNK_BYTES];
/* Off the stack: the RO donor NPDM leaves 0x5000 bytes total for the main
 * thread, and this module is single-threaded (its IPC buffers are static). */
static _Alignas(0x1000) u8 g_compare[CHUNK_BYTES];

static void putU32(u8* at, u32 value) {
    memcpy(at, &value, sizeof(value));
}

static void putU64(u8* at, u64 value) {
    memcpy(at, &value, sizeof(value));
}

static u32 getU32(const u8* at) {
    u32 value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static u64 getU64(const u8* at) {
    u64 value;
    memcpy(&value, at, sizeof(value));
    return value;
}

/* HIPC buffer descriptor word 2: mode 1 NonSecureIpc, address bits 38:36
 * and 39:32, size bits above 32. */
static u32 bufferFlags(u64 address, u64 size) {
    return 1u |
        (u32)(((address >> 36) & 7u) << 2) |
        (u32)(((size >> 32) & 0xFu) << 24) |
        (u32)(((address >> 32) & 0xFu) << 28);
}

static bool canonicalPointer(u64 pointer) {
    return pointer >= POINTER_MIN && pointer < POINTER_MAX;
}

static void canonicalDescriptor(u8 out[DESCRIPTOR_BYTES], u64 pointer) {
    memset(out, 0, DESCRIPTOR_BYTES);
    putU64(out + 0x00u, DATA_OFFSET);
    putU64(out + 0x08u, CHUNK_BYTES);
    out[0x10] = 1u;
    out[0x11] = 1u;
    out[0x12] = 1u;
    putU64(out + 0x20u, pointer);
    putU64(out + 0x28u, CHUNK_BYTES);
}

static bool descriptorMatches(const u8* descriptor, u64 pointer) {
    if (!canonicalPointer(pointer)) {
        return false;
    }
    u8 expected[DESCRIPTOR_BYTES];
    canonicalDescriptor(expected, pointer);
    return memcmp(descriptor, expected, DESCRIPTOR_BYTES) == 0;
}

/* IStorage::Read (cmd 0): one B descriptor into g_buffer. */
static bool storageRead(Handle storage, u64 offset, u32 size, void* out) {
    if (size == 0u || size > CHUNK_BYTES) {
        return false;
    }
    const u64 address = (u64)(uintptr_t)g_buffer;
    memset(g_ipc, 0, 0x200u);

    putU32(g_ipc + 0x00u, 4u | (1u << 24));
    putU32(g_ipc + 0x04u, 0x0Cu);
    putU32(g_ipc + 0x08u, size);
    putU32(g_ipc + 0x0Cu, (u32)(address & 0xFFFFFFFFu));
    putU32(g_ipc + 0x10u, bufferFlags(address, size));
    putU32(g_ipc + 0x20u, 0x49434653u); /* "SFCI" */
    putU32(g_ipc + 0x28u, 0u);          /* cmd 0 = Read */
    putU64(g_ipc + 0x30u, offset);
    putU64(g_ipc + 0x38u, (u64)size);

    Result rc = svcSendSyncRequestWithUserBuffer(g_ipc, 0x1000, storage);
    if (R_FAILED(rc)) {
        return false;
    }
    const u32 first = getU32(g_ipc);
    const u32 second = getU32(g_ipc + 4u);
    u32 at = 8u;
    if ((second >> 31u) != 0u) {
        const u32 special = getU32(g_ipc + 8u);
        at = 12u;
        if ((special & 1u) != 0u) {
            at += 8u;
        }
        at += ((special >> 1) & 15u) * 4u;
        at += ((special >> 5) & 15u) * 4u;
    }
    at += ((first >> 16) & 15u) * 8u;
    at += (((first >> 20) & 15u) + ((first >> 24) & 15u) +
           ((first >> 28) & 15u)) * 12u;
    at = (at + 15u) & ~15u;
    rc = (Result)getU32(g_ipc + at + 8u);
    if (R_FAILED(rc)) {
        return false;
    }
    memcpy(out, g_buffer, size);
    return true;
}

/* IStorage::Write (cmd 1): one A descriptor from g_buffer. */
static bool storageWrite(Handle storage, u64 offset, const u8* in, u32 size) {
    if (size == 0u || size > CHUNK_BYTES) {
        return false;
    }
    memcpy(g_buffer, in, size);
    const u64 address = (u64)(uintptr_t)g_buffer;
    memset(g_ipc, 0, 0x200u);

    putU32(g_ipc + 0x00u, 4u | (1u << 20));
    putU32(g_ipc + 0x04u, 0x0Cu);
    putU32(g_ipc + 0x08u, size);
    putU32(g_ipc + 0x0Cu, (u32)(address & 0xFFFFFFFFu));
    putU32(g_ipc + 0x10u, bufferFlags(address, size));
    putU32(g_ipc + 0x20u, 0x49434653u); /* "SFCI" */
    putU32(g_ipc + 0x28u, 1u);          /* cmd 1 = Write */
    putU64(g_ipc + 0x30u, offset);
    putU64(g_ipc + 0x38u, (u64)size);

    Result rc = svcSendSyncRequestWithUserBuffer(g_ipc, 0x1000, storage);
    if (R_FAILED(rc)) {
        return false;
    }
    const u32 first = getU32(g_ipc);
    const u32 second = getU32(g_ipc + 4u);
    u32 at = 8u;
    if ((second >> 31u) != 0u) {
        const u32 special = getU32(g_ipc + 8u);
        at = 12u;
        if ((special & 1u) != 0u) {
            at += 8u;
        }
        at += ((special >> 1) & 15u) * 4u;
        at += ((special >> 5) & 15u) * 4u;
    }
    at += ((first >> 16) & 15u) * 8u;
    at += (((first >> 20) & 15u) + ((first >> 24) & 15u) +
           ((first >> 28) & 15u)) * 12u;
    at = (at + 15u) & ~15u;
    rc = (Result)getU32(g_ipc + at + 8u);
    return R_SUCCEEDED(rc);
}

static bool readDescriptor(FsEndpoint* endpoint,
                           u8 descriptor[DESCRIPTOR_BYTES]) {
    return storageRead(endpoint->storage, DATA_ENTRY_OFFSET,
                       DESCRIPTOR_BYTES, descriptor);
}

static bool pointEndpoint(FsEndpoint* endpoint, u64 address) {
    if (!canonicalPointer(address) || !endpoint->have_pointer) {
        return false;
    }
    u8 descriptor[DESCRIPTOR_BYTES];
    if (!readDescriptor(endpoint, descriptor) ||
        !descriptorMatches(descriptor, endpoint->pointer)) {
        return false;
    }
    if (address == endpoint->pointer) {
        return true;
    }
    u8 bytes[8];
    putU64(bytes, address);
    if (!storageWrite(endpoint->storage, DATA_ENTRY_OFFSET + 0x20u,
                      bytes, sizeof(bytes))) {
        return false;
    }
    endpoint->pointer = address;
    return true;
}

bool fsEndpointInit(FsEndpoint* endpoint, Handle storage,
                    const u8 config_bytes[DANSE_CONFIG_BYTES]) {
    if (!endpoint || !config_bytes || storage == INVALID_HANDLE) {
        return false;
    }
    memset(endpoint, 0, sizeof(*endpoint));
    memcpy(&endpoint->config, config_bytes, sizeof(endpoint->config));
    if (endpoint->config.magic != DANSE_CONFIG_MAGIC ||
        endpoint->config.version != DANSE_CONFIG_VERSION ||
        !canonicalPointer(endpoint->config.array)) {
        return false;
    }
    endpoint->storage = storage;

    u8 descriptor[DESCRIPTOR_BYTES];
    if (!readDescriptor(endpoint, descriptor)) {
        return false;
    }
    const u64 pointer = getU64(descriptor + 0x20u);
    if (!canonicalPointer(pointer) || !descriptorMatches(descriptor, pointer)) {
        return false;
    }
    endpoint->pointer = pointer;
    endpoint->have_pointer = true;
    return fsEndpointPark(endpoint);
}

bool fsEndpointPark(FsEndpoint* endpoint) {
    if (!endpoint || !pointEndpoint(endpoint, endpoint->config.array)) {
        return false;
    }
    u8 descriptor[DESCRIPTOR_BYTES];
    return readDescriptor(endpoint, descriptor) &&
           descriptorMatches(descriptor, endpoint->pointer);
}

bool fsEndpointRead(FsEndpoint* endpoint, u64 address, u32 size, void* out) {
    if (!endpoint || !out || size == 0u || size > CHUNK_BYTES ||
        !pointEndpoint(endpoint, address)) {
        return false;
    }
    return storageRead(endpoint->storage, DATA_OFFSET, size, out);
}

bool fsEndpointWrite(FsEndpoint* endpoint, u64 address, const void* bytes,
                     u32 size) {
    if (!endpoint || !bytes || size == 0u || size > CHUNK_BYTES ||
        !pointEndpoint(endpoint, address)) {
        return false;
    }
    return storageWrite(endpoint->storage, DATA_OFFSET, (const u8*)bytes,
                        size);
}

bool fsEndpointCompareWrite(FsEndpoint* endpoint, u64 address,
                            const void* expected, const void* replacement,
                            u32 size) {
    if (!endpoint || !expected || !replacement || size == 0u ||
        size > CHUNK_BYTES) {
        return false;
    }
    if (!fsEndpointRead(endpoint, address, size, g_compare) ||
        memcmp(g_compare, expected, size) != 0) {
        return false;
    }
    return fsEndpointWrite(endpoint, address, replacement, size);
}
