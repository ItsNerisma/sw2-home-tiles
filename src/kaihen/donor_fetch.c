#include "donor_fetch.h"

#include "mounter/donor.h"
#include "mounter/npdm.h"
#include "mounter/tickets.h"
#include "shared/nca_mark.h"
#include "shared/title_id.h"
#include "sw2log.h"

#include <kaihen.h>
#include <switch.h>
#include <switch/services/ncm.h>

#include <stdio.h>
#include <string.h>

#define DONOR_MAX_CANDIDATES 128u
#define DONOR_LISTING_MAX 128u
#define DONOR_CONTENT_INFO_MAX 32u
#define DONOR_CONTENT_INFO_LIMIT 256u

typedef struct {
    u64 program_id;
    u8 storage_id;
} DonorCandidate;

/* The output code_info of the latest OpenCodeFileSystem request. One donor
 * search runs at a time on the plugin main thread. */
typedef struct {
    u8 attributes;
    u8 storage_id;
    u8 padding[6];
    u64 program_id;
} CodeOpenRequest;

_Static_assert(sizeof(CodeOpenRequest) == 16u,
               "fsp-ldr OpenCodeFileSystem arguments must be 16 bytes");

static NcmApplicationContentMetaKey g_listed[DONOR_LISTING_MAX];
static DonorCandidate g_candidates[DONOR_MAX_CANDIDATES];
static u64 g_candidate_ids[DONOR_MAX_CANDIDATES];
static NcmContentInfo g_contents[DONOR_CONTENT_INFO_MAX];
static _Alignas(16) u8 g_code_info[NCA_CODE_INFO_BYTES];

static bool candidateSeen(const DonorCandidate* candidates, size_t count,
                          u64 program_id, u8 storage_id) {
    for (size_t i = 0; i < count; i++) {
        if (candidates[i].program_id == program_id &&
            candidates[i].storage_id == storage_id) {
            return true;
        }
    }
    return false;
}

static bool hasSwitch2Id(u64 program_id) {
    return (program_id >> 56u) == 0x04u;
}

static bool hasSwitch1Id(u64 program_id) {
    return (program_id >> 56u) == 0x01u;
}

static void addCandidate(u64 program_id, u8 storage_id, size_t* count) {
    if (*count >= DONOR_MAX_CANDIDATES ||
        candidateSeen(g_candidates, *count, program_id, storage_id)) {
        return;
    }
    g_candidates[*count].program_id = program_id;
    g_candidates[*count].storage_id = storage_id;
    (*count)++;
}

/* A Switch 2 Edition keeps its Switch 1 application id in NCM. Its Switch 2
 * program is a Program content with a non-zero attribute whose id_offset
 * gives the 04... program id. */
static void collectEditionPrograms(NcmContentMetaDatabase* db,
                                   const NcmContentMetaKey* key,
                                   u64 application_id, u8 storage_id,
                                   bool quiet, size_t* count) {
    for (s32 start = 0; start < (s32)DONOR_CONTENT_INFO_LIMIT;
         start += (s32)DONOR_CONTENT_INFO_MAX) {
        s32 written = 0;
        const Result rc = ncmContentMetaDatabaseListContentInfo(
            db, &written, g_contents, (s32)DONOR_CONTENT_INFO_MAX, key,
            start);
        if (R_FAILED(rc)) {
            if (!quiet) {
                logLine("donor: content list of 0x%016llx failed (0x%x)",
                        (unsigned long long)application_id, (unsigned)rc);
            }
            return;
        }
        if (written < 0) {
            written = 0;
        }
        if (written > (s32)DONOR_CONTENT_INFO_MAX) {
            written = (s32)DONOR_CONTENT_INFO_MAX;
        }
        for (s32 i = 0; i < written; i++) {
            const NcmContentInfo* info = &g_contents[i];
            if (info->content_type != NcmContentType_Program ||
                (info->attr & 0x0fu) == 0u) {
                continue;
            }
            const u64 program_id =
                titleIdEditionProgram(application_id, info->id_offset);
            if (program_id == 0u ||
                candidateSeen(g_candidates, *count, program_id, storage_id)) {
                continue;
            }
            if (!quiet) {
                logLine("donor: 0x%016llx (storage %u) holds Switch 2 "
                        "Edition program 0x%016llx",
                        (unsigned long long)application_id,
                        (unsigned)storage_id,
                        (unsigned long long)program_id);
            }
            addCandidate(program_id, storage_id, count);
        }
        if (written < (s32)DONOR_CONTENT_INFO_MAX) {
            return;
        }
    }
}

/* Lists the applications of every user-installable storage: those with a
 * Switch 2 id (04...), or all the others. A Switch 2 Edition under a 01... id
 * is probed in both its Application and Patch content metas. quiet is for
 * listings repeated on every poll. */
static size_t collectCandidates(bool switch2, bool quiet) {
    static const NcmStorageId storages[] = {
        NcmStorageId_BuiltInUser,
        NcmStorageId_SdCard,
        NcmStorageId_GameCard,
    };
    size_t count = 0;
    for (size_t s = 0;
         s < sizeof(storages) / sizeof(storages[0]) &&
         count < DONOR_MAX_CANDIDATES;
         s++) {
        NcmContentMetaDatabase db;
        Result rc = ncmOpenContentMetaDatabase(&db, storages[s]);
        if (R_FAILED(rc)) {
            if (!quiet) {
                logLine("donor: storage %u unavailable (0x%x)",
                        (unsigned)storages[s], (unsigned)rc);
            }
            continue;
        }
        const unsigned passes = switch2 ? 2u : 1u;
        for (unsigned pass = 0;
             pass < passes && count < DONOR_MAX_CANDIDATES; pass++) {
            const NcmContentMetaType meta_type =
                pass == 0u ? NcmContentMetaType_Application
                           : NcmContentMetaType_Patch;
            s32 total = 0;
            s32 written = 0;
            rc = ncmContentMetaDatabaseListApplication(
                &db, &total, &written, g_listed, DONOR_LISTING_MAX,
                meta_type);
            if (R_FAILED(rc)) {
                if (!quiet) {
                    logLine("donor: %s list on storage %u failed (0x%x)",
                            pass == 0u ? "application" : "patch",
                            (unsigned)storages[s], (unsigned)rc);
                }
                continue;
            }
            if (written < 0) {
                written = 0;
            }
            if (written > (s32)DONOR_LISTING_MAX) {
                written = (s32)DONOR_LISTING_MAX;
            }
            if (pass == 0u && !quiet && written < total &&
                written == (s32)DONOR_LISTING_MAX) {
                logLine("donor: %d entries on storage %u, only the first %u "
                        "are considered", (int)total,
                        (unsigned)storages[s], (unsigned)DONOR_LISTING_MAX);
            }
            if (pass == 0u && !quiet) {
                logLine("donor: scanned %d installed application(s) on "
                        "storage %u", (int)written, (unsigned)storages[s]);
            }
            for (s32 i = 0; i < written && count < DONOR_MAX_CANDIDATES;
                 i++) {
                const u64 application_id = g_listed[i].application_id;
                const u8 storage_id = (u8)storages[s];
                if (hasSwitch2Id(application_id)) {
                    if (switch2 && pass == 0u) {
                        addCandidate(application_id, storage_id, &count);
                    }
                    continue;
                }
                if (!hasSwitch1Id(application_id)) {
                    continue;
                }
                if (!switch2) {
                    if (pass == 0u) {
                        addCandidate(application_id, storage_id, &count);
                    }
                    continue;
                }
                collectEditionPrograms(&db, &g_listed[i].key,
                                       application_id, storage_id, quiet,
                                       &count);
            }
        }
        ncmContentMetaDatabaseClose(&db);
    }
    return count;
}

static uint64_t fingerprintCandidates(size_t count) {
    /* FNV-1a, one step per title rather than per byte. */
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < count; i++) {
        hash = (hash ^ g_candidates[i].program_id) * 0x100000001b3ull;
        hash = (hash ^ g_candidates[i].storage_id) * 0x100000001b3ull;
    }
    return count == 0u ? 0u : hash | 1u;
}

static void fingerprintStep(uint64_t* hash, uint64_t value) {
    *hash = (*hash ^ value) * 0x100000001b3ull;
}

uint64_t donorInstalledFingerprint(void) {
    static const NcmStorageId storages[] = {
        NcmStorageId_BuiltInUser,
        NcmStorageId_SdCard,
        NcmStorageId_GameCard,
    };
    if (R_FAILED(ncmInitialize())) {
        return 0;
    }
    uint64_t hash = 0xcbf29ce484222325ull;
    size_t entries = 0;
    for (size_t s = 0; s < sizeof(storages) / sizeof(storages[0]); s++) {
        NcmContentMetaDatabase db;
        if (R_FAILED(ncmOpenContentMetaDatabase(&db, storages[s]))) {
            continue;
        }
        for (unsigned pass = 0; pass < 2u; pass++) {
            const NcmContentMetaType meta_type =
                pass == 0u ? NcmContentMetaType_Application
                           : NcmContentMetaType_Patch;
            s32 total = 0;
            s32 written = 0;
            const Result rc = ncmContentMetaDatabaseListApplication(
                &db, &total, &written, g_listed, DONOR_LISTING_MAX,
                meta_type);
            if (R_FAILED(rc)) {
                continue;
            }
            if (written < 0) {
                written = 0;
            }
            if (written > (s32)DONOR_LISTING_MAX) {
                written = (s32)DONOR_LISTING_MAX;
            }
            for (s32 i = 0; i < written; i++) {
                const NcmApplicationContentMetaKey* listed =
                    &g_listed[i];
                fingerprintStep(&hash, listed->application_id);
                fingerprintStep(&hash, listed->key.id);
                fingerprintStep(
                    &hash, ((uint64_t)listed->key.version << 8u) |
                               listed->key.type);
                fingerprintStep(&hash,
                                ((uint64_t)storages[s] << 8u) | pass);
                entries++;
            }
        }
        ncmContentMetaDatabaseClose(&db);
    }
    ncmExit();
    return entries == 0u ? 0u : hash | 1u;
}

static Result openLoaderRoot(Handle* out) {
    *out = INVALID_HANDLE;
    Service ro;
    Result rc = smGetService(&ro, "ldr:ro");
    if (R_FAILED(rc)) {
        return rc;
    }
    rc = kaihenAttachProcess(&ro);
    if (R_SUCCEEDED(rc)) {
        Service hen;
        rc = kaihenOpenHomebrewSession(&ro, &hen);
        if (R_SUCCEEDED(rc)) {
            Handle root = INVALID_HANDLE;
            rc = henGetLoaderRoot(&hen, &root);
            if (R_SUCCEEDED(rc)) {
                if (root == INVALID_HANDLE) {
                    rc = MAKERESULT(Module_Libnx, LibnxError_NotFound);
                } else {
                    *out = root;
                }
            }
            serviceClose(&hen);
        }
    }
    serviceClose(&ro);
    return rc;
}

/* Opens a title's CodeFS through the borrowed fsp-ldr root, matching HEN's
 * readSignedPolicy request: command 0 takes the 16-byte argument block and
 * returns a 0x1a4-byte FsCodeInfo through a mapped output buffer. */
static Result openCodeFileSystem(Handle loader_root, u64 program_id,
                                 u8 storage_id, u8 attributes,
                                 FsFileSystem* out) {
    Service loader;
    serviceCreate(&loader, loader_root);
    loader.own_handle = false;

    CodeOpenRequest request;
    memset(&request, 0, sizeof(request));
    request.attributes = attributes;
    request.storage_id = storage_id;
    request.program_id = program_id;

    FsCodeInfo info;
    memset(&info, 0, sizeof(info));
    memset(out, 0, sizeof(*out));
    const Result rc = serviceDispatchIn(&loader, 0u, request,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { &info, sizeof(info) } },
        .out_num_objects = 1,
        .out_objects = &out->s);
    if (R_SUCCEEDED(rc)) {
        memcpy(g_code_info, &info, sizeof(info));
    }
    return rc;
}

static bool readDonorNpdm(FsFileSystem* code, u64 program_id, u8 storage_id,
                          DonorNpdm* out) {
    FsFile file;
    Result rc = fsFsOpenFile(code, "/main.npdm", FsOpenMode_Read, &file);
    if (R_FAILED(rc)) {
        logLine("donor: installed 0x%016llx: /main.npdm open failed 0x%x",
                (unsigned long long)program_id, (unsigned)rc);
        return false;
    }
    s64 file_size = 0;
    rc = fsFileGetSize(&file, &file_size);
    if (R_FAILED(rc) || file_size < 0x80 || file_size > NPDM_MAX_BYTES) {
        logLine("donor: installed 0x%016llx: /main.npdm size %lld "
                "unsupported", (unsigned long long)program_id,
                (long long)file_size);
        fsFileClose(&file);
        return false;
    }
    u64 read_size = 0;
    rc = fsFileRead(&file, 0, out->npdm, (u64)file_size, FsReadOption_None,
                    &read_size);
    fsFileClose(&file);
    if (R_FAILED(rc) || read_size != (u64)file_size) {
        logLine("donor: installed 0x%016llx: /main.npdm read failed 0x%x "
                "(%llu/%lld)", (unsigned long long)program_id,
                (unsigned)rc, (unsigned long long)read_size,
                (long long)file_size);
        return false;
    }
    out->npdm_size = (size_t)file_size;

    NpdmInfo info;
    if (!npdmInspect(out->npdm, out->npdm_size, &info)) {
        logLine("donor: installed 0x%016llx: /main.npdm is not a supported "
                "NPDM", (unsigned long long)program_id);
        return false;
    }
    logLine("donor: installed 0x%016llx: NPDM %s layout, flags 0x%x, "
            "region %u, host 0x%016llx, range 0x%016llx..0x%016llx, "
            "fsp-srv %u",
            (unsigned long long)program_id,
            info.is_switch2_layout ? "Switch 2" : "Switch 1",
            (unsigned)info.acid_flags, (unsigned)info.memory_region,
            (unsigned long long)info.host_program_id,
            (unsigned long long)info.program_id_min,
            (unsigned long long)info.program_id_max,
            info.has_fsp_srv ? 1u : 0u);
    if (!npdmIsDonorApplication(&info)) {
        logLine("donor: installed 0x%016llx: not a Switch 2 Application "
                "donor (layout/region/fsp-srv/range)",
                (unsigned long long)program_id);
        return false;
    }
    if (g_code_info[NCA_CODE_INFO_SIGNED_OFFSET] != 1u) {
        logLine("donor: installed 0x%016llx: code_info missing or unsigned",
                (unsigned long long)program_id);
        return false;
    }
    out->info = info;
    const int written = snprintf(out->path, sizeof(out->path),
                                 "installed:0x%016llx (storage %u)",
                                 (unsigned long long)program_id,
                                 (unsigned)storage_id);
    if (written <= 0 || (size_t)written >= sizeof(out->path) ||
        donorTitleBase(out) == 0u) {
        logLine("donor: installed 0x%016llx: no usable title id in ACID "
                "range", (unsigned long long)program_id);
        return false;
    }
    memcpy(out->code_info, g_code_info, sizeof(out->code_info));
    out->has_code_info = true;
    logLine("donor: installed 0x%016llx: signed code_info accepted",
            (unsigned long long)program_id);
    return true;
}

static bool tryInstalledTitleWithAttr(Handle loader_root, u64 program_id,
                                      u8 storage_id, u8 content_attributes,
                                      DonorNpdm* out) {
    FsFileSystem code;
    Result rc = openCodeFileSystem(loader_root, program_id, storage_id,
                                   content_attributes, &code);
    if (R_FAILED(rc)) {
        logLine("donor: installed 0x%016llx (storage %u, attr %u): "
                "CodeFS open rc=0x%x", (unsigned long long)program_id,
                (unsigned)storage_id, (unsigned)content_attributes,
                (unsigned)rc);
        return false;
    }
    const bool accepted =
        readDonorNpdm(&code, program_id, storage_id, out);
    fsFsClose(&code);
    return accepted;
}

/* SeedSwap tries attribute 1 then 0 for native 04 titles. Some installed
 * titles open under one attribute and not the other depending on how their
 * content was installed. */
static bool tryInstalledTitle(Handle loader_root, u64 program_id,
                              u8 storage_id, DonorNpdm* out) {
    for (int attr = 1; attr >= 0; attr--) {
        if (tryInstalledTitleWithAttr(loader_root, program_id, storage_id,
                                      (u8)attr, out)) {
            return true;
        }
    }
    return false;
}

bool donorFetchInstalled(DonorNpdm* out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    Result rc = ncmInitialize();
    if (R_FAILED(rc)) {
        logLine("donor: ncm unavailable: 0x%x", (unsigned)rc);
        return false;
    }
    const size_t count = collectCandidates(true, false);
    if (count == 0u) {
        logLine("donor: no installed Switch 2 application found");
        ncmExit();
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        g_candidate_ids[i] = g_candidates[i].program_id;
    }

    Handle loader_root = INVALID_HANDLE;
    rc = openLoaderRoot(&loader_root);
    if (R_FAILED(rc) || loader_root == INVALID_HANDLE) {
        logLine("donor: Loader root unavailable: 0x%x", (unsigned)rc);
        if (loader_root != INVALID_HANDLE) {
            svcCloseHandle(loader_root);
        }
        ncmExit();
        return false;
    }

    /* ES registers license records (type 0x11) that OpenCodeFileSystem
     * accepts; the ticket fallback registers title-key records (0x10).
     * Keep ES's store open until all CodeFS opens finish. On firmware 23.0.1
     * the fsp-srv and fsp-ldr objects resolve to the same FS core context B
     * (verified across boots), so cmd 607 records
     * inserted here are visible to the loader root without a list splice. */
    ticketProbeEsLicenses(g_candidate_ids, (u32)count);
    for (size_t i = 0; i < count; i++) {
        (void)ticketRegisterForProgram(g_candidates[i].program_id);
    }

    bool found = false;
    for (size_t i = 0; i < count && !found; i++) {
        if (tryInstalledTitle(loader_root, g_candidates[i].program_id,
                              g_candidates[i].storage_id, out)) {
            found = true;
        }
    }

    /* Closing the ES store makes ES unregister its external keys (cmd
     * 0x269), so no later system-triggered ES refresh can re-register a
     * divergent record and abort ES with FS 0x326802. */
    ticketReleaseEs();
    ticketStoreRelease();
    svcCloseHandle(loader_root);
    ncmExit();

    if (!found) {
        memset(out, 0, sizeof(*out));
        logLine("donor: no usable donor among %zu installed Switch 2 application(s)",
                count);
    }
    return found;
}

void donorLogSkipped(void) {
    static uint64_t logged;
    static DonorNpdm ignored;
    if (R_FAILED(ncmInitialize())) {
        return;
    }
    const size_t count = collectCandidates(false, true);
    ncmExit();
    const uint64_t titles = fingerprintCandidates(count);
    if (titles == logged) {
        return;
    }
    logged = titles;

    Handle loader_root = INVALID_HANDLE;
    for (size_t i = 0; i < count; i++) {
        const u64 program_id = g_candidates[i].program_id;
        const u8 storage_id = g_candidates[i].storage_id;
        logLine("donor: skipped 0x%016llx (storage %u): not a Switch 2 "
                "title id", (unsigned long long)program_id,
                (unsigned)storage_id);
        /* Downloaded titles need their ticket to open. A game card does not,
         * and a Switch 2 Edition card may hold a Switch 2 program under the
         * id of the Switch 1 game. */
        if (storage_id != (u8)NcmStorageId_GameCard) {
            continue;
        }
        if (loader_root == INVALID_HANDLE) {
            const Result rc = openLoaderRoot(&loader_root);
            if (R_FAILED(rc)) {
                logLine("donor: Loader root unavailable: 0x%x", (unsigned)rc);
                continue;
            }
        }
        const bool usable = tryInstalledTitle(loader_root, program_id,
                                              storage_id, &ignored);
        logLine("donor: game card 0x%016llx: %s (diagnostic only, not used)",
                (unsigned long long)program_id,
                usable ? "holds a usable Switch 2 program"
                       : "no usable Switch 2 program");
    }
    if (loader_root != INVALID_HANDLE) {
        svcCloseHandle(loader_root);
    }
}
