#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <switch.h>

#define DANSE_CONFIG_MAGIC 0x31474643u /* "CFG1" */
#define DANSE_CONFIG_VERSION 3u
#define DANSE_CONFIG_BYTES 0xb0u

/* Mirrors CivSwitchNativeLoader src/loader/danse.h: the loader sends this
 * blob (handshake command 1) alongside the copied FS-memory endpoint. */
typedef struct {
    u32 magic;
    u32 version;
    u64 storageSize;
    u64 array;
    u64 owner;
    u64 layoutRootVptr;
    u64 layoutDomain;
    u64 layoutManager;
    u64 layoutTable;
    u64 holderVptr;
    u64 waiterBase;
    u64 loaderDomain;
    u64 loaderRootEntry;
    u64 loaderRootObject;
    u64 serverRow;
    u64 serverRequest;
    u64 notifierHandleField;
    u32 loaderRootId;
    u32 serverWait;
    u32 serverReceive;
    u32 eventHandle;
    u32 workerHandles[7];
    u32 reserved;
} DanseConfig;

typedef struct {
    DanseConfig config;
    Handle storage;
    u64 pointer;
    bool have_pointer;
} FsEndpoint;

/* Validates the DanseConfig blob and reads the live IStorage descriptor.
 * Parks the data window on the control array before returning. */
bool fsEndpointInit(FsEndpoint* endpoint, Handle storage,
                    const u8 config_bytes[DANSE_CONFIG_BYTES]);

bool fsEndpointPark(FsEndpoint* endpoint);
bool fsEndpointRead(FsEndpoint* endpoint, u64 address, u32 size, void* out);
bool fsEndpointWrite(FsEndpoint* endpoint, u64 address,
                     const void* bytes, u32 size);
/* Requires the live bytes to equal `expected` before writing `replacement`. */
bool fsEndpointCompareWrite(FsEndpoint* endpoint, u64 address,
                            const void* expected, const void* replacement,
                            u32 size);
