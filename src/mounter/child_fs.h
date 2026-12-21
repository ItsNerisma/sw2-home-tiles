/*
 * Child-side FS-memory and fsp-ldr access.
 *
 * The extended child handshake (child_sm.h, command 1) gives a child the same
 * assets the JS chain uses after promotion: a copy of the retained FS-memory
 * IStorage endpoint, the optional FS process handle and the DanseConfig map
 * (Loader root entry, domain manager, table). This module performs the same
 * domain borrow as
 * src/native-launch/objects.mjs and codefs.mjs:
 *
 *   - open a fresh fsp-srv session through the child's proxied sm:, bind it to
 *     this PID (cmd 1, pid header) and convert it to a domain;
 *   - borrow the copy domain's entry pair, pointing it at the Loader's root
 *     object pair, send fsp-ldr cmd 0 as a type 6 WithContext request, then
 *     restore the pair;
 *   - route IFileSystem OpenFile, IFile GetSize and IFile Read through the
 *     same copy domain by the object ids the replies add.
 *
 * The endpoint pointer is parked back on the control array before every
 * public call returns. One endpoint is shared by the loader and its children:
 * only one process may use it at a time (the loader is idle after a child is
 * attached; do not launch another child while a child is reading).
 *
 * Adapted from CivSwitchNativeLoader research/probes/child_fs.h (MIT).
 */
#pragma once

#include <switch.h>

#include "fs_endpoint.h"
#include "../shared/nca_mark.h"

typedef struct {
    bool hasData;
    u8 raw[NCA_CODE_INFO_BYTES];
} ChildCodeInfo;

typedef struct {
    Handle storage;
    DanseConfig config;
    u64 pointer;
    bool pointerSet;
    bool ready;
} ChildFs;

typedef struct {
    ChildFs* fs;
    Handle copySession;
    u32 copyRootId;
    u32 codeObject;
    bool open;
} ChildCodeFs;

/* One title's RomFS opened as a domain IStorage through fsp-srv command 205
 * (OpenDataStorageWithProgramIndex, index 0) or 200
 * (OpenDataStorageByCurrentProcess). The session's process identity is
 * swapped to the target PID only for the open, then restored. */
typedef struct {
    ChildFs* fs;
    Handle copySession;
    u32 copyRootId;
    u32 storageObject;
    u32 route;
    u64 size;
    bool open;
} ChildRomfs;

#define CHILD_FS_ROMFS_ROUTE_PROGRAM_INDEX 205u
#define CHILD_FS_ROMFS_ROUTE_CURRENT_PROCESS 200u

/* Validate the endpoint/config pair and verify the Loader root entry. The
 * endpoint pointer starts on the control array and is parked before return. */
Result childFsInit(ChildFs* fs, Handle storage, const DanseConfig* config);

/* Park the endpoint pointer on the control array if it is not already. */
Result childFsPark(ChildFs* fs);

/* Open fsp-ldr command 0 for one program id on a storage via the Loader root
 * borrow. storageId is an NcmStorageId value (BuiltInSystem 3, BuiltInUser 4,
 * SdCard 5, GameCard 2, ...). contentAttributes selects the code format: 1
 * for Switch 2 content, 0 for Switch 1 games. */
Result childFsOpenCode(ChildFs* fs, u64 programId, u8 storageId,
                       u8 contentAttributes, ChildCodeFs* out,
                       ChildCodeInfo* info);

/* Close the copy-domain session: releases the code and file domain objects. */
void childFsCloseCode(ChildCodeFs* code);

/* Resolve a running process's PID from its program id by scanning the FS
 * policy registry in the retained heap (read-only, no registration). */
Result childFsFindProcessId(ChildFs* fs, u64 programId, u64* pidOut);

/* Open processId's RomFS as a domain IStorage through fsp-srv cmd route
 * (205 or 200). The root and NCA-resolver PID fields are swapped to
 * processId for the dispatch and restored before return. */
Result childFsOpenRomfs(ChildFs* fs, u64 processId, u32 route,
                        ChildRomfs* out);

/* Read one bounded chunk from the opened RomFS IStorage object. */
Result childFsRomfsRead(ChildRomfs* romfs, u64 offset, void* out, u32 length);

/* Close the copy-domain session that owns the RomFS storage object. */
void childFsCloseRomfs(ChildRomfs* romfs);

/* Move external-key nodes from the fsp-srv FS object's linked list to the
 * fsp-ldr FS object's list.  fsp-srv cmd 607 RegisterExternalKey inserts
 * into the caller's IFileSystemProxy object, but OpenCodeFileSystem looks
 * up keys in the Loader's IFileSystemProxyForLoader object — a different
 * instance.  Call this once after all registerExternalKey calls, before
 * the first childFsOpenCode. */
Result childFsSpliceExternalKeys(ChildFs* fs, Handle fsProcess);

/* Open a directory on a code filesystem (IFileSystem cmd 9, mode 3). */
Result childFsOpenDir(ChildCodeFs* code, const char* path, u32 mode,
                      u32* dirObject);

/* Directory entry ABI returned by IDirectory Read (see FsDirectoryEntry). */
#define CHILD_FS_DIR_ENTRY_BYTES 0x310u
#define CHILD_FS_MAX_DIR_ENTRIES 32u

/* Read up to maxEntries entries from a code directory; totalOut may be 0. */
Result childFsReadDir(ChildCodeFs* code, u32 dirObject,
                      FsDirectoryEntry* entries, u32 maxEntries,
                      s64* totalOut);

/* Open a file on a code filesystem and read its size. */
Result childFsOpenFile(ChildCodeFs* code, const char* path, u32* fileObject,
                       u64* size);

/* Read one bounded chunk from a code file opened on the same copy domain. */
Result childFsReadFile(ChildCodeFs* code, u32 fileObject, u64 offset,
                       void* out, u32 length, u32* readOut);
