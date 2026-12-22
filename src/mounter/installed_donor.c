#include "installed_donor.h"

#include "child_fs.h"
#include "sw2log.h"
#include "npdm.h"
#include "tickets.h"

#include <stdio.h>
#include <string.h>
#include <switch/services/ncm.h>

#define MAX_INSTALLED_CANDIDATES 128u
/* FS reports NcaExternalKeyNotFound while no client has registered the
 * title key; registering it from the ticket save lets a rerun open the NCA. */
#define FS_EXTERNAL_KEY_NOT_FOUND 0x7d802u

typedef struct {
    uint64_t program_id;
    uint8_t storage_id;
} InstalledCandidate;

static NcmApplicationContentMetaKey g_listed[MAX_INSTALLED_CANDIDATES];
static InstalledCandidate g_candidates[MAX_INSTALLED_CANDIDATES];

static bool candidateSeen(const InstalledCandidate* candidates, size_t count,
                          uint64_t program_id, NcmStorageId storage_id) {
    for (size_t i = 0; i < count; i++) {
        if (candidates[i].program_id == program_id &&
            candidates[i].storage_id == (uint8_t)storage_id) {
            return true;
        }
    }
    return false;
}

/* Lists Application records on each user-installable storage. Native Switch 2
 * titles (04...) are tried before other entries, without assuming which
 * storage the user's games live on. */
static size_t collectCandidates(void) {
    static const NcmStorageId storages[] = {
        NcmStorageId_BuiltInUser,
        NcmStorageId_SdCard,
        NcmStorageId_GameCard,
    };
    size_t count = 0;
    for (size_t s = 0;
         s < sizeof(storages) / sizeof(storages[0]) &&
         count < MAX_INSTALLED_CANDIDATES;
         s++) {
        NcmContentMetaDatabase db;
        Result rc = ncmOpenContentMetaDatabase(&db, storages[s]);
        if (R_FAILED(rc)) {
            logLine("mounter: installed donor: storage %u unavailable (0x%x)",
                    (unsigned)storages[s], (unsigned)rc);
            continue;
        }
        s32 total = 0;
        s32 written = 0;
        rc = ncmContentMetaDatabaseListApplication(
            &db, &total, &written, g_listed, MAX_INSTALLED_CANDIDATES,
            NcmContentMetaType_Application);
        if (R_FAILED(rc)) {
            logLine("mounter: installed donor: list on storage %u failed "
                    "(0x%x)", (unsigned)storages[s], (unsigned)rc);
            ncmContentMetaDatabaseClose(&db);
            continue;
        }
        if (written < 0) {
            written = 0;
        }
        if (written > (s32)MAX_INSTALLED_CANDIDATES) {
            written = (s32)MAX_INSTALLED_CANDIDATES;
        }
        if (written < total && written == (s32)MAX_INSTALLED_CANDIDATES) {
            logLine("mounter: installed donor: %d entries on storage %u, "
                    "only the first %u are considered",
                    (int)total, (unsigned)storages[s],
                    (unsigned)MAX_INSTALLED_CANDIDATES);
        }
        logLine("mounter: scanned %d installed application(s) on storage %u",
                (int)written, (unsigned)storages[s]);
        for (s32 i = 0; i < written && count < MAX_INSTALLED_CANDIDATES;
             i++) {
            const uint64_t program_id = g_listed[i].application_id;
            if (program_id == 0u ||
                candidateSeen(g_candidates, count, program_id, storages[s])) {
                continue;
            }
            g_candidates[count].program_id = program_id;
            g_candidates[count].storage_id = (uint8_t)storages[s];
            count++;
        }
        ncmContentMetaDatabaseClose(&db);
    }
    return count;
}

static Result openCodeFs(ChildFs* fs, uint64_t program_id, uint8_t storage_id,
                         uint8_t content_attributes, ChildCodeFs* code,
                         ChildCodeInfo* code_info) {
    /* External keys were registered and spliced into the fsp-ldr list
     * before this scan; registering again here would target the fsp-srv
     * list only and be invisible to fsp-ldr. */
    return childFsOpenCode(fs, program_id, storage_id, content_attributes,
                           code, code_info);
}

static bool tryInstalledTitleWithAttr(ChildFs* fs, uint64_t program_id,
                                      NcmStorageId storage_id,
                                      uint8_t content_attributes,
                                      DonorNpdm* out) {
    ChildCodeFs code;
    ChildCodeInfo code_info;
    Result rc = openCodeFs(fs, program_id, (uint8_t)storage_id,
                           content_attributes, &code, &code_info);
    if (R_FAILED(rc)) {
        logLine("mounter: installed 0x%016llx (storage %u, attr %u): "
                "CodeFS open rc=0x%x", (unsigned long long)program_id,
                (unsigned)storage_id, (unsigned)content_attributes,
                (unsigned)rc);
        return false;
    }

    bool accepted = false;
    u32 file_object = 0;
    u64 file_size = 0;
    rc = childFsOpenFile(&code, "/main.npdm", &file_object, &file_size);
    if (R_FAILED(rc)) {
        logLine("mounter: installed 0x%016llx: /main.npdm open failed 0x%x",
                (unsigned long long)program_id, (unsigned)rc);
        goto done;
    }
    if (file_size < 0x80u || file_size > NPDM_MAX_BYTES) {
        logLine("mounter: installed 0x%016llx: /main.npdm size %llu unsupported",
                (unsigned long long)program_id,
                (unsigned long long)file_size);
        goto done;
    }
    u32 read_size = 0;
    rc = childFsReadFile(&code, file_object, 0, out->npdm,
                         (u32)file_size, &read_size);
    if (R_FAILED(rc) || (u64)read_size != file_size) {
        logLine("mounter: installed 0x%016llx: /main.npdm read failed 0x%x "
                "(%u/%llu)", (unsigned long long)program_id, (unsigned)rc,
                (unsigned)read_size, (unsigned long long)file_size);
        goto done;
    }

    NpdmInfo info;
    if (!npdmInspect(out->npdm, (size_t)file_size, &info)) {
        logLine("mounter: installed 0x%016llx: /main.npdm is not a supported "
                "NPDM", (unsigned long long)program_id);
        goto done;
    }
    logLine("mounter: installed 0x%016llx: NPDM %s layout, flags 0x%x, "
            "region %u, range 0x%016llx..0x%016llx, fsp-srv %u",
            (unsigned long long)program_id,
            info.is_switch2_layout ? "Switch 2" : "Switch 1",
            (unsigned)info.acid_flags, (unsigned)info.memory_region,
            (unsigned long long)info.program_id_min,
            (unsigned long long)info.program_id_max,
            info.has_fsp_srv ? 1u : 0u);
    if (!npdmIsDonorApplication(&info)) {
        logLine("mounter: installed 0x%016llx: not an Application donor "
                "(region/layout/fsp-srv/range)",
                (unsigned long long)program_id);
        goto done;
    }
    if (!code_info.hasData ||
        code_info.raw[NCA_CODE_INFO_SIGNED_OFFSET] != 1u) {
        logLine("mounter: installed 0x%016llx: code_info missing or unsigned",
                (unsigned long long)program_id);
        goto done;
    }
    out->npdm_size = (size_t)file_size;
    out->info = info;
    const int written = snprintf(out->path, sizeof(out->path),
                                 "installed:0x%016llx (storage %u)",
                                 (unsigned long long)program_id,
                                 (unsigned)storage_id);
    if (written <= 0 || (size_t)written >= sizeof(out->path) ||
        donorTitleBase(out) == 0u) {
        logLine("mounter: installed 0x%016llx: no usable title id in ACID "
                "range", (unsigned long long)program_id);
        goto done;
    }
    memcpy(out->code_info, code_info.raw, sizeof(out->code_info));
    out->has_code_info = true;
    logLine("mounter: installed 0x%016llx: signed code_info accepted",
            (unsigned long long)program_id);
    accepted = true;

done:
    childFsCloseCode(&code);
    return accepted;
}

/* SeedSwap tries attribute 1 then 0 for native 04 titles; Switch 1 titles use
 * attribute 0 only. Some installed titles open under one attribute and not
 * the other depending on how their content was installed. */
static bool tryInstalledTitle(ChildFs* fs, uint64_t program_id,
                              NcmStorageId storage_id, DonorNpdm* out) {
    const int first_attr = (program_id >> 56u) == 0x04u ? 1 : 0;
    for (int attr = first_attr; attr >= 0; attr--) {
        if (tryInstalledTitleWithAttr(fs, program_id, storage_id,
                                      (uint8_t)attr, out)) {
            return true;
        }
    }
    return false;
}

bool donorFindInstalled(Handle fs_memory, Handle fs_process,
                        const u8 fs_config[CHILD_SM_FS_CONFIG_BYTES],
                        DonorNpdm* out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (fs_memory == INVALID_HANDLE || !fs_config) {
        logLine("mounter: no FS-memory endpoint; installed donor "
                "extraction unavailable");
        return false;
    }

    DanseConfig config;
    memcpy(&config, fs_config, sizeof(config));
    ChildFs fs;
    Result rc = childFsInit(&fs, fs_memory, &config);
    if (R_FAILED(rc)) {
        logLine("mounter: FS-memory endpoint rejected for donor extraction: "
                "0x%x", (unsigned)rc);
        return false;
    }

    rc = ncmInitialize();
    if (R_FAILED(rc)) {
        logLine("mounter: ncm unavailable for installed donor scan: 0x%x",
                (unsigned)rc);
        return false;
    }
    const size_t count = collectCandidates();

    /* Let ES resolve the license store first: its 16-byte key ids are the
     * same ones FS looks up, and FS keeps the first record registered for a
     * duplicate id, so license records must land before our ticket records. */
    static u64 installed_ids[MAX_INSTALLED_CANDIDATES];
    for (size_t i = 0; i < count; i++) {
        installed_ids[i] = g_candidates[i].program_id;
    }
    ticketProbeEsLicenses(installed_ids, (u32)count);

    /* Pre-register external keys for every candidate with a ticket.
     * fsp-srv cmd 607 inserts into the caller's IFileSystemProxy object,
     * but OpenCodeFileSystem looks them up via IFileSystemProxyForLoader—
     * a different FS core object.  After all registrations, splice the
     * nodes from fsp-srv's linked list into fsp-ldr's list. */
    for (size_t i = 0; i < count; i++) {
        ticketRegisterForProgram(g_candidates[i].program_id);
    }
    rc = childFsSpliceExternalKeys(&fs, fs_process);
    if (R_FAILED(rc)) {
        logLine("mounter: splice external keys failed: 0x%x", (unsigned)rc);
    }

    bool found = false;
    for (unsigned pass = 0; pass < 2u && !found; pass++) {
        for (size_t i = 0; i < count && !found; i++) {
            const bool native_switch2 =
                (g_candidates[i].program_id >> 56u) == 0x04u;
            if ((pass == 0u) != native_switch2) {
                continue;
            }
            if (tryInstalledTitle(&fs, g_candidates[i].program_id,
                                  (NcmStorageId)g_candidates[i].storage_id,
                                  out)) {
                found = true;
            }
        }
    }
    /* Release ES now that the donor is read: closing the store makes ES
     * unregister its external keys (cmd 0x269), so no later system-triggered
     * ES refresh can re-register a mismatched record and abort ES. */
    ticketReleaseEs();
    /* Diagnostic: re-dump the external key list after the open attempts. */
    (void)childFsSpliceExternalKeys(&fs, fs_process);
    ncmExit();
    if (!found) {
        memset(out, 0, sizeof(*out));
        logLine("mounter: no usable donor among %zu installed application(s)",
                count);
    }
    return found;
}
