#include "registry.h"

#include "nca.h"
#include "sw2log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <switch/services/ncm.h>
#include <switch/services/ns.h>

#define PLACEHOLDER_CHUNK_BYTES 0x10000u
#define NS_COMMAND_DELETE_APPLICATION_COMPLETELY 5u
#define NS_COMMAND_PUSH_APPLICATION_RECORD 16u
#define NS_COMMAND_DELETE_APPLICATION_RECORD 27u
/* Clears NS's cached name/icon for a title (SeedSwap calls the same command
 * after pushing a HOME record). */
#define NS_COMMAND_INVALIDATE_APPLICATION_CONTROL_DATA 404u
#define NS_APPLICATION_EVENT_PRESENT 3u
#define REGISTRY_LIST_PAGE_KEYS 16u

typedef struct {
    u8 last_event;
    u8 padding[7];
    u64 application_id;
} NsPushRecordInput;

typedef struct {
    NcmContentMetaKey meta_key;
    u64 storage_id;
} NsContentStorageMetaKey;

static Service g_app_manager;
static bool g_ncm_ready;
static bool g_ns_ready;
static bool g_app_manager_ready;
static bool g_storage_open_failed[8];

/* Static buffers keep the child stack free; the mounter is single-threaded. */
static NcmContentMetaKey g_list_keys[REGISTRY_LIST_PAGE_KEYS];
static uint8_t g_list_meta[NCA_INSTALL_META_BYTES];

static void setError(char* err, size_t err_cap, const char* format, ...) {
    if (!err || err_cap == 0u) {
        return;
    }
    va_list args;
    va_start(args, format);
    vsnprintf(err, err_cap, format, args);
    va_end(args);
}

static u64 elapsedMs(u64 from, u64 to) {
    return armTicksToNs(to - from) / 1000000ull;
}

static void contentIdFromBytes(NcmContentId* out, const uint8_t bytes[16]) {
    memcpy(out->c, bytes, sizeof(out->c));
}

static NcmContentMetaKey applicationMetaKey(uint64_t title_id) {
    NcmContentMetaKey key;
    memset(&key, 0, sizeof(key));
    key.id = title_id;
    key.version = 0u;
    key.type = NcmContentMetaType_Application;
    key.install_type = NcmContentInstallType_Full;
    return key;
}

bool registryInitialize(void) {
    Result rc = ncmInitialize();
    if (R_FAILED(rc)) {
        return false;
    }
    g_ncm_ready = true;

    rc = nsInitialize();
    if (R_FAILED(rc)) {
        ncmExit();
        g_ncm_ready = false;
        return false;
    }
    g_ns_ready = true;

    rc = nsGetApplicationManagerInterface(&g_app_manager);
    if (R_FAILED(rc)) {
        nsExit();
        g_ns_ready = false;
        ncmExit();
        g_ncm_ready = false;
        return false;
    }
    g_app_manager_ready = true;

    return true;
}

void registryExit(void) {
    if (g_app_manager_ready) {
        serviceClose(&g_app_manager);
        g_app_manager_ready = false;
    }
    if (g_ns_ready) {
        nsExit();
        g_ns_ready = false;
    }
    if (g_ncm_ready) {
        ncmExit();
        g_ncm_ready = false;
    }
}

static Result pushApplicationRecord(uint64_t title_id,
                                    const NcmContentMetaKey* meta_key,
                                    NcmStorageId storage_id) {
    if (!g_app_manager_ready) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    NsPushRecordInput input;
    memset(&input, 0, sizeof(input));
    input.last_event = NS_APPLICATION_EVENT_PRESENT;
    input.application_id = title_id;

    NsContentStorageMetaKey record;
    memset(&record, 0, sizeof(record));
    record.meta_key = *meta_key;
    record.storage_id = (u64)storage_id;

    return serviceDispatchIn(&g_app_manager,
                             NS_COMMAND_PUSH_APPLICATION_RECORD, input,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
        .buffers = { { &record, sizeof(record) } },
    );
}

bool registryListVisible(uint64_t base, bool visible[MOUNTER_TITLE_ID_COUNT]) {
    if (!g_ns_ready) {
        return false;
    }
    memset(visible, 0, MOUNTER_TITLE_ID_COUNT * sizeof(*visible));
    static NsApplicationRecord records[64];
    const s32 capacity = (s32)(sizeof(records) / sizeof(records[0]));
    for (s32 offset = 0; offset < 65536;) {
        s32 count = 0;
        const Result rc = nsListApplicationRecord(records, capacity, offset, &count);
        if (R_FAILED(rc) || count < 0 || count > capacity) {
            return false;
        }
        if (!count) {
            return true;
        }
        for (s32 i = 0; i < count; ++i) {
            const int index = titleIdIndexFor(base, records[i].application_id);
            if (index >= 0) {
                visible[index] = true;
            }
        }
        offset += count;
    }
    return false;
}

bool registryPublishExisting(const MounterTitleRecord* record) {
    if (!record || registryCheckTitle(record->title_id, &record->info) !=
                   REGISTRY_TITLE_INSTALLED) {
        return false;
    }
    const NcmContentMetaKey key = applicationMetaKey(record->title_id);
    return R_SUCCEEDED(pushApplicationRecord(record->title_id, &key,
                       (NcmStorageId)record->info.storage_id));
}

static Result deleteApplicationRecord(uint64_t title_id) {
    if (!g_app_manager_ready) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    const u64 input = title_id;
    return serviceDispatchIn(&g_app_manager,
                             NS_COMMAND_DELETE_APPLICATION_RECORD, input);
}

static bool metaKeyExistsOnStorage(NcmStorageId storage_id,
                                   const NcmContentMetaKey* key) {
    NcmContentMetaDatabase db;
    if (R_FAILED(ncmOpenContentMetaDatabase(&db, storage_id))) {
        return false;
    }
    bool present = false;
    const Result rc = ncmContentMetaDatabaseHas(&db, &present, key);
    ncmContentMetaDatabaseClose(&db);
    return R_SUCCEEDED(rc) && present;
}

static Result deleteApplicationCompletely(uint64_t title_id) {
    if (!g_app_manager_ready) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    const u64 input = title_id;
    return serviceDispatchIn(
        &g_app_manager, NS_COMMAND_DELETE_APPLICATION_COMPLETELY, input);
}

static Result invalidateApplicationControlData(uint64_t title_id) {
    if (!g_app_manager_ready) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    const u64 input = title_id;
    return serviceDispatchIn(
        &g_app_manager,
        NS_COMMAND_INVALIDATE_APPLICATION_CONTROL_DATA, input);
}

void registryRefreshMenu(const uint64_t* title_ids, size_t count) {
    if (!g_app_manager_ready || !title_ids) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        const Result rc = invalidateApplicationControlData(title_ids[i]);
        if (R_FAILED(rc)) {
            logLine("registry: menu refresh of 0x%016llx failed: 0x%x",
                    (unsigned long long)title_ids[i], (unsigned)rc);
        }
    }
}

bool registryRetractTile(uint64_t title_id, char* err, size_t err_cap) {
    if (!g_app_manager_ready) {
        setError(err, err_cap, "registry not initialized");
        return false;
    }
    /* Only the NS record is removed: the meta and NCAs stay installed so the
     * next boot adopts them. DeleteApplicationCompletely and the NCM content
     * deletes are deliberately skipped. */
    const Result rc = deleteApplicationRecord(title_id);
    if (R_FAILED(rc)) {
        setError(err, err_cap, "DeleteApplicationRecord failed: 0x%x",
                 (unsigned)rc);
        return false;
    }
    return true;
}

typedef struct {
    NcmContentStorage content_storage;
    NcmContentMetaDatabase meta_database;
    NcmStorageId storage_id;
} NcmSession;

static bool ncmSessionOpen(NcmSession* session, NcmStorageId storage_id,
                           Result* out_rc) {
    memset(session, 0, sizeof(*session));
    session->storage_id = storage_id;
    Result rc = ncmOpenContentStorage(&session->content_storage, storage_id);
    if (R_FAILED(rc)) {
        *out_rc = rc;
        return false;
    }
    rc = ncmOpenContentMetaDatabase(&session->meta_database, storage_id);
    if (R_FAILED(rc)) {
        ncmContentStorageClose(&session->content_storage);
        *out_rc = rc;
        return false;
    }
    return true;
}

static void ncmSessionClose(NcmSession* session) {
    ncmContentMetaDatabaseClose(&session->meta_database);
    ncmContentStorageClose(&session->content_storage);
}

static Result deleteContentIfPresent(NcmContentStorage* storage,
                                     const uint8_t content_bytes[16]) {
    NcmContentId content_id;
    contentIdFromBytes(&content_id, content_bytes);
    bool present = false;
    const Result rc = ncmContentStorageHas(storage, &present, &content_id);
    if (R_FAILED(rc) || !present) {
        return rc;
    }
    return ncmContentStorageDelete(storage, &content_id);
}

static bool writeContent(NcmContentStorage* storage,
                         const uint8_t content_bytes[16],
                         const uint8_t* data, size_t size, bool* out_created,
                         Result* out_rc) {
    *out_created = false;
    NcmContentId content_id;
    contentIdFromBytes(&content_id, content_bytes);

    bool present = false;
    Result rc = ncmContentStorageHas(storage, &present, &content_id);
    if (R_SUCCEEDED(rc) && present) {
        return true;
    }

    NcmPlaceHolderId placeholder;
    memset(&placeholder, 0, sizeof(placeholder));
    rc = ncmContentStorageGeneratePlaceHolderId(storage, &placeholder);
    if (R_FAILED(rc)) {
        *out_rc = rc;
        return false;
    }
    rc = ncmContentStorageCreatePlaceHolder(storage, &content_id, &placeholder,
                                            (s64)size);
    if (R_FAILED(rc)) {
        *out_rc = rc;
        return false;
    }

    size_t offset = 0;
    while (offset < size) {
        const size_t chunk =
            size - offset > PLACEHOLDER_CHUNK_BYTES
                ? PLACEHOLDER_CHUNK_BYTES
                : size - offset;
        rc = ncmContentStorageWritePlaceHolder(
            storage, &placeholder, (u64)offset, data + offset, chunk);
        if (R_FAILED(rc)) {
            (void)ncmContentStorageDeletePlaceHolder(storage, &placeholder);
            *out_rc = rc;
            return false;
        }
        offset += chunk;
    }

    rc = ncmContentStorageRegister(storage, &content_id, &placeholder);
    if (R_FAILED(rc)) {
        (void)ncmContentStorageDeletePlaceHolder(storage, &placeholder);
        *out_rc = rc;
        return false;
    }
    (void)ncmContentStorageDeletePlaceHolder(storage, &placeholder);
    *out_created = true;
    return true;
}

static void rollbackContents(NcmSession* session,
                             const NcaTitleSet* set,
                             const bool created[NCA_COUNT]) {
    for (size_t i = 0; i < NCA_COUNT; i++) {
        if (created[i]) {
            (void)deleteContentIfPresent(&session->content_storage,
                                         set->content_id[i]);
        }
    }
}

static bool registerOnStorage(NcmSession* session, uint64_t title_id,
                              const NcaTitleSet* set,
                              const uint8_t meta_data[NCA_INSTALL_META_BYTES],
                              char* err, size_t err_cap) {
    bool created[NCA_COUNT] = {false, false, false};
    Result rc = 0;
    const u64 t_start = armGetSystemTick();
    for (size_t i = 0; i < NCA_COUNT; i++) {
        if (!writeContent(&session->content_storage, set->content_id[i],
                          set->nca[i], set->nca_size[i], &created[i],
                          &rc)) {
            setError(err, err_cap,
                     "writing NCA %zu failed: 0x%x", i, (unsigned)rc);
            rollbackContents(session, set, created);
            return false;
        }
    }

    const u64 t_contents = armGetSystemTick();

    const NcmContentMetaKey key = applicationMetaKey(title_id);
    rc = ncmContentMetaDatabaseSet(&session->meta_database, &key, meta_data,
                                   NCA_INSTALL_META_BYTES);
    if (R_FAILED(rc)) {
        setError(err, err_cap, "meta Set failed: 0x%x", (unsigned)rc);
        rollbackContents(session, set, created);
        return false;
    }
    rc = ncmContentMetaDatabaseCommit(&session->meta_database);
    if (R_FAILED(rc)) {
        setError(err, err_cap, "meta Commit failed: 0x%x", (unsigned)rc);
        (void)ncmContentMetaDatabaseRemove(&session->meta_database, &key);
        rollbackContents(session, set, created);
        return false;
    }

    const u64 t_meta = armGetSystemTick();

    /* Goldleaf deletes the record before pushing a fresh Present entry;
     * a missing record is normal on a first install. */
    (void)deleteApplicationRecord(title_id);
    rc = pushApplicationRecord(title_id, &key, session->storage_id);
    if (R_FAILED(rc)) {
        setError(err, err_cap, "PushApplicationRecord failed: 0x%x",
                 (unsigned)rc);
        (void)ncmContentMetaDatabaseRemove(&session->meta_database, &key);
        (void)ncmContentMetaDatabaseCommit(&session->meta_database);
        rollbackContents(session, set, created);
        return false;
    }
    logLine("registry: 0x%016llx contents %llums, meta %llums, NS %llums",
            (unsigned long long)title_id,
            (unsigned long long)elapsedMs(t_start, t_contents),
            (unsigned long long)elapsedMs(t_contents, t_meta),
            (unsigned long long)elapsedMs(t_meta, armGetSystemTick()));
    return true;
}

bool registryRegisterTitle(uint64_t title_id, const NcaTitleSet* set,
                           RegisteredTitleInfo* out_info, char* err,
                           size_t err_cap) {
    if (!g_ncm_ready || !g_app_manager_ready || !set || !out_info) {
        setError(err, err_cap, "registry not initialized");
        return false;
    }
    for (size_t i = 0; i < NCA_COUNT; i++) {
        if (!set->nca[i] || set->nca_size[i] == 0u) {
            setError(err, err_cap, "NCA %zu missing", i);
            return false;
        }
    }
    uint8_t meta_data[NCA_INSTALL_META_BYTES];
    if (!ncaBuildInstallMeta(set, meta_data)) {
        setError(err, err_cap, "install meta build failed");
        return false;
    }

    static const NcmStorageId storages[2] = {
        NcmStorageId_SdCard,
        NcmStorageId_BuiltInUser,
    };
    /* Keep an idempotent re-register on the storage that already holds the
     * title's meta; a new title still prefers SdCard then BuiltInUser. */
    NcmStorageId ordered[2] = {storages[0], storages[1]};
    const NcmContentMetaKey existing_key = applicationMetaKey(title_id);
    if (metaKeyExistsOnStorage(storages[1], &existing_key) &&
        !metaKeyExistsOnStorage(storages[0], &existing_key)) {
        ordered[0] = storages[1];
        ordered[1] = storages[0];
    }
    char last_error[192] = "no NCM storage available";
    for (size_t i = 0; i < sizeof(ordered) / sizeof(ordered[0]); i++) {
        const NcmStorageId storage_id = ordered[i];
        NcmSession session;
        Result open_rc = 0;
        if (!ncmSessionOpen(&session, storage_id, &open_rc)) {
            setError(last_error, sizeof(last_error),
                     "storage %u open failed: 0x%x", (unsigned)storage_id,
                     (unsigned)open_rc);
            continue;
        }
        char attempt_error[192];
        attempt_error[0] = '\0';
        if (registerOnStorage(&session, title_id, set, meta_data,
                              attempt_error, sizeof(attempt_error))) {
            memset(out_info, 0, sizeof(*out_info));
            out_info->valid = true;
            out_info->storage_id = (uint8_t)storage_id;
            for (size_t c = 0; c < NCA_COUNT; c++) {
                memcpy(out_info->content_id[c], set->content_id[c], 16u);
            }
            ncmSessionClose(&session);
            return true;
        }
        ncmSessionClose(&session);
        snprintf(last_error, sizeof(last_error), "storage %u: %s",
                 (unsigned)storage_id, attempt_error);
    }
    setError(err, err_cap, "%s", last_error);
    return false;
}

RegistryPresence registryCheckTitle(uint64_t title_id,
                                    const RegisteredTitleInfo* info) {
    if (!g_ncm_ready || !info || !info->valid) {
        return REGISTRY_TITLE_UNKNOWN;
    }
    NcmSession session;
    Result rc = 0;
    if (!ncmSessionOpen(&session, (NcmStorageId)info->storage_id, &rc)) {
        return REGISTRY_TITLE_UNKNOWN;
    }
    const NcmContentMetaKey key = applicationMetaKey(title_id);
    bool present = false;
    rc = ncmContentMetaDatabaseHas(&session.meta_database, &present, &key);
    for (size_t i = 0; i < NCA_COUNT && R_SUCCEEDED(rc) && present; i++) {
        NcmContentId content_id;
        contentIdFromBytes(&content_id, info->content_id[i]);
        rc = ncmContentStorageHas(&session.content_storage, &present,
                                  &content_id);
    }
    ncmSessionClose(&session);
    if (R_FAILED(rc)) {
        return REGISTRY_TITLE_UNKNOWN;
    }
    return present ? REGISTRY_TITLE_INSTALLED : REGISTRY_TITLE_DELETED;
}

bool registryRemoveTitle(uint64_t title_id,
                         const RegisteredTitleInfo* info, char* err,
                         size_t err_cap) {
    if (!g_ncm_ready || !g_app_manager_ready) {
        setError(err, err_cap, "registry not initialized");
        return false;
    }
    Result ns_rc = deleteApplicationCompletely(title_id);
    const Result record_rc = deleteApplicationRecord(title_id);
    if (R_FAILED(ns_rc) || R_FAILED(record_rc)) {
        logLine("registry: NS delete 0x%016llx failed: completely=0x%x "
                "record=0x%x",
                (unsigned long long)title_id, (unsigned)ns_rc,
                (unsigned)record_rc);
    }
    bool ncm_ok = !info || !info->valid;
    if (info && info->valid) {
        NcmSession session;
        Result open_rc = 0;
        if (ncmSessionOpen(&session, (NcmStorageId)info->storage_id,
                           &open_rc)) {
            const NcmContentMetaKey key = applicationMetaKey(title_id);
            const Result remove_rc =
                ncmContentMetaDatabaseRemove(&session.meta_database, &key);
            if (R_SUCCEEDED(remove_rc)) {
                (void)ncmContentMetaDatabaseCommit(&session.meta_database);
            }
            bool contents_ok = true;
            for (size_t i = 0; i < NCA_COUNT; i++) {
                const Result rc = deleteContentIfPresent(
                    &session.content_storage, info->content_id[i]);
                if (R_FAILED(rc)) {
                    contents_ok = false;
                }
            }
            ncm_ok = R_SUCCEEDED(remove_rc) || contents_ok;
            ncmSessionClose(&session);
        } else {
            setError(err, err_cap, "storage %u open failed: 0x%x",
                     (unsigned)info->storage_id, (unsigned)open_rc);
        }
    }

    if (R_FAILED(ns_rc) && R_FAILED(record_rc) && !ncm_ok) {
        setError(err, err_cap,
                 "DeleteApplicationCompletely=0x%x DeleteRecord=0x%x",
                 (unsigned)ns_rc, (unsigned)record_rc);
        return false;
    }
    return true;
}

static void recordMounterCandidate(NcmContentMetaDatabase* db,
                                   const NcmContentMetaKey* key,
                                   uint8_t storage_id, uint64_t id_min,
                                   uint64_t id_max, MounterTitleRecord* out,
                                   size_t max, size_t* count,
                                   RegistryListReport* report) {
    if (key->id < id_min || key->id >= id_max) {
        return;
    }
    if (report) {
        const int index = titleIdIndexFor(id_min, key->id);
        if (index >= 0) {
            report->occupied[index] = true;
        }
    }
    if (key->type != NcmContentMetaType_Application ||
        key->install_type != NcmContentInstallType_Full ||
        key->version != 0u) {
        logLine("registry: 0x%016llx on storage %u is not a mounter title; "
                "left untouched",
                (unsigned long long)key->id, (unsigned)storage_id);
        return;
    }
    u64 meta_size = 0;
    memset(g_list_meta, 0, sizeof(g_list_meta));
    const Result rc = ncmContentMetaDatabaseGet(db, key, &meta_size,
                                                g_list_meta,
                                                sizeof(g_list_meta));
    if (R_FAILED(rc)) {
        logLine("registry: 0x%016llx on storage %u: meta read failed "
                "0x%x; left untouched",
                (unsigned long long)key->id, (unsigned)storage_id,
                (unsigned)rc);
        if (report) {
            report->incomplete = true;
            const int index = titleIdIndexFor(id_min, key->id);
            if (index >= 0) {
                report->unreadable[index] = true;
            }
        }
        return;
    }
    uint8_t content_ids[NCA_COUNT][16];
    if (meta_size != (u64)NCA_INSTALL_META_BYTES ||
        !ncaVerifyStoredInstallMeta(key->id, key->version, id_min, id_max,
                                    g_list_meta, (size_t)meta_size,
                                    content_ids)) {
        logLine("registry: 0x%016llx on storage %u is not a mounter title; "
                "left untouched",
                (unsigned long long)key->id, (unsigned)storage_id);
        return;
    }
    if (*count >= max) {
        logLine("registry: title list full; 0x%016llx on storage %u ignored",
                (unsigned long long)key->id, (unsigned)storage_id);
        return;
    }
    MounterTitleRecord* record = &out[*count];
    memset(record, 0, sizeof(*record));
    record->title_id = key->id;
    record->info.valid = true;
    record->info.storage_id = storage_id;
    memcpy(record->info.content_id, content_ids, sizeof(content_ids));
    (*count)++;
}

/* The service's range/type filters are not trusted: every key is checked in
 * code. Pagination narrows the lower bound because the IPC has no offset. */
static void listMounterTitlesRange(NcmContentMetaDatabase* db,
                                   uint8_t storage_id, uint64_t id_min,
                                   uint64_t id_max, MounterTitleRecord* out,
                                   size_t max, size_t* count,
                                   RegistryListReport* report) {
    uint64_t cursor = id_min;
    while (cursor < id_max) {
        s32 total = 0;
        s32 written = 0;
        const Result rc = ncmContentMetaDatabaseList(
            db, &total, &written, g_list_keys,
            (s32)REGISTRY_LIST_PAGE_KEYS, NcmContentMetaType_Application, 0u,
            cursor, id_max, NcmContentInstallType_Full);
        if (R_FAILED(rc)) {
            logLine("registry: list on storage %u failed: 0x%x; titles left "
                    "untouched",
                    (unsigned)storage_id, (unsigned)rc);
            if (report) {
                report->incomplete = true;
            }
            return;
        }
        if (written <= 0) {
            break;
        }
        if (written > (s32)REGISTRY_LIST_PAGE_KEYS) {
            logLine("registry: list on storage %u returned %d keys, more "
                    "than requested; treating the listing as incomplete",
                    (unsigned)storage_id, (int)written);
            if (report) {
                report->incomplete = true;
            }
            written = (s32)REGISTRY_LIST_PAGE_KEYS;
        }
        uint64_t next_cursor = cursor;
        for (s32 i = 0; i < written; i++) {
            const NcmContentMetaKey* key = &g_list_keys[i];
            if (key->id >= cursor && key->id < id_max) {
                recordMounterCandidate(db, key, storage_id, id_min, id_max,
                                       out, max, count, report);
            }
            if (key->id >= cursor && key->id + 1u > next_cursor) {
                next_cursor = key->id + 1u;
            }
        }
        if (next_cursor <= cursor) {
            logLine("registry: list pagination on storage %u made no "
                    "progress; treating the listing as incomplete",
                    (unsigned)storage_id);
            if (report) {
                report->incomplete = true;
            }
            break;
        }
        cursor = next_cursor;
        if (written < (s32)REGISTRY_LIST_PAGE_KEYS) {
            break;
        }
    }
}

size_t registryListMounterTitles(uint64_t id_min, uint64_t id_max,
                                 MounterTitleRecord* out, size_t max,
                                 RegistryListReport* report) {
    if (!out || max == 0u || id_min >= id_max) {
        return 0;
    }
    if (!g_ncm_ready) {
        logLine("registry: cannot list titles: NCM not initialized");
        return 0;
    }
    static const NcmStorageId storages[2] = {
        NcmStorageId_SdCard,
        NcmStorageId_BuiltInUser,
    };
    size_t count = 0;
    for (size_t s = 0; s < sizeof(storages) / sizeof(storages[0]); s++) {
        const NcmStorageId storage_id = storages[s];
        if (count >= max) {
            break;
        }
        NcmContentMetaDatabase db;
        const Result rc = ncmOpenContentMetaDatabase(&db, storage_id);
        if (R_FAILED(rc)) {
            /* An unavailable storage (0x21005 on a non-Express SD card) is
             * skipped; log it once instead of every poll. */
            if (!g_storage_open_failed[storage_id]) {
                g_storage_open_failed[storage_id] = true;
                logLine("registry: list: storage %u unavailable: 0x%x",
                        (unsigned)storage_id, (unsigned)rc);
            }
            continue;
        }
        g_storage_open_failed[storage_id] = false;
        if (report) {
            report->opened_mask |= (uint8_t)(1u << storage_id);
        }
        listMounterTitlesRange(&db, (uint8_t)storage_id, id_min, id_max, out,
                               max, &count, report);
        ncmContentMetaDatabaseClose(&db);
    }
    return count;
}

/* Diagnostic only: reads back the stored NCM content meta and asks NS for
 * the application control data (NACP + icon), the same view qlaunch uses.
 * Static: the child stack is 0x5000 bytes and NsApplicationControlData alone
 * is 0x24000. */
static NsApplicationControlData g_probe_control;
static uint8_t g_probe_meta[0x200];
static uint8_t g_probe_nca[0x400];
static NsApplicationRecord g_probe_records[64];

static void logProbeHex(const char* label, const uint8_t* data, size_t size) {
    char line[96];
    for (size_t at = 0u; at < size; at += 24u) {
        const size_t chunk = size - at > 24u ? 24u : size - at;
        size_t used = (size_t)snprintf(line, sizeof(line), "%s +0x%02zx:",
                                       label, at);
        for (size_t i = 0; i < chunk && used + 3u < sizeof(line); i++) {
            used += (size_t)snprintf(line + used, sizeof(line) - used, "%02x",
                                     data[at + i]);
        }
        logLine("%s", line);
    }
}

void registryProbeTitle(uint64_t title_id, uint8_t storage_id) {
    logLine("probe: title 0x%016llx storage %u",
            (unsigned long long)title_id, (unsigned)storage_id);
    NcmSession session;
    Result open_rc = 0;
    if (!ncmSessionOpen(&session, (NcmStorageId)storage_id, &open_rc)) {
        logLine("probe: ncm open rc=0x%x", (unsigned)open_rc);
    } else {
        NcmContentMetaKey key;
        memset(&key, 0, sizeof(key));
        Result rc = ncmContentMetaDatabaseGetLatestContentMetaKey(
            &session.meta_database, &key, title_id);
        logLine("probe: latest key rc=0x%x id=0x%016llx ver=%u type=0x%x "
                "install=%u",
                (unsigned)rc, (unsigned long long)key.id, key.version,
                (unsigned)key.type, (unsigned)key.install_type);
        if (R_SUCCEEDED(rc)) {
            u8 platform = 0xffu;
            const Result prc = ncmContentMetaDatabaseGetPlatform(
                &session.meta_database, &platform, &key);
            logLine("probe: platform rc=0x%x value=%u", (unsigned)prc,
                    (unsigned)platform);
            u64 size = 0;
            memset(g_probe_meta, 0, sizeof(g_probe_meta));
            rc = ncmContentMetaDatabaseGet(&session.meta_database, &key,
                                           &size, g_probe_meta,
                                           sizeof(g_probe_meta));
            logLine("probe: meta get rc=0x%x size=%llu", (unsigned)rc,
                    (unsigned long long)size);
            if (R_SUCCEEDED(rc)) {
                const size_t show = size < 0x20u ? (size_t)size : 0x20u;
                logProbeHex("probe: meta", g_probe_meta, show);
            }
            NcmContentInfo infos[8];
            memset(infos, 0, sizeof(infos));
            s32 written = 0;
            rc = ncmContentMetaDatabaseListContentInfo(
                &session.meta_database, &written, infos, 8, &key, 0);
            logLine("probe: content infos rc=0x%x count=%d", (unsigned)rc,
                    (int)written);
            for (s32 i = 0; i < written && i < 8; i++) {
                u64 info_size = 0;
                ncmContentInfoSizeToU64(&infos[i], &info_size);
                logLine("probe: info[%d] type=%u size=%llu "
                        "id=%02x%02x..%02x%02x",
                        (int)i, (unsigned)infos[i].content_type,
                        (unsigned long long)info_size,
                        infos[i].content_id.c[0],
                        infos[i].content_id.c[1],
                        infos[i].content_id.c[14],
                        infos[i].content_id.c[15]);
                {
                    memset(g_probe_nca, 0, sizeof(g_probe_nca));
                    const Result nrc = ncmContentStorageReadContentIdFile(
                        &session.content_storage, g_probe_nca, 0x240u,
                        &infos[i].content_id, 0);
                    logLine("probe: content nca read type=%u rc=0x%x",
                            (unsigned)infos[i].content_type,
                            (unsigned)nrc);
                    if (R_SUCCEEDED(nrc)) {
                        logLine("probe: content magic=%c%c%c%c "
                                "b204=%02x b221=%02x",
                                g_probe_nca[0x200], g_probe_nca[0x201],
                                g_probe_nca[0x202], g_probe_nca[0x203],
                                (unsigned)g_probe_nca[0x204],
                                (unsigned)g_probe_nca[0x221]);
                    }
                }
            }
        }
        ncmSessionClose(&session);
    }

    bool found = false;
    for (s32 offset = 0; offset < 4096 && !found;) {
        s32 got = 0;
        const Result rc = nsListApplicationRecord(g_probe_records, 64, offset,
                                                  &got);
        if (R_FAILED(rc) || got <= 0) {
            logLine("probe: ns list rc=0x%x got=%d", (unsigned)rc, (int)got);
            break;
        }
        for (s32 i = 0; i < got; i++) {
            if (g_probe_records[i].application_id == title_id) {
                logLine("probe: ns record event=%u attr=%u updated=%llu",
                        (unsigned)g_probe_records[i].last_event,
                        (unsigned)g_probe_records[i].attributes,
                        (unsigned long long)
                            g_probe_records[i].last_updated);
                found = true;
            }
        }
        offset += got;
        if (got < 64) {
            break;
        }
    }
    if (!found) {
        logLine("probe: no ns record found");
    }

    memset(&g_probe_control, 0, sizeof(g_probe_control.nacp));
    u64 actual = 0;
    const Result crc = nsGetApplicationControlData(
        NsApplicationControlSource_Storage, title_id, &g_probe_control,
        sizeof(g_probe_control), &actual);
    logLine("probe: control data rc=0x%x actual=%llu", (unsigned)crc,
            (unsigned long long)actual);
    if (R_SUCCEEDED(crc)) {
        NacpLanguageEntry* lang = NULL;
        const Result lrc = nacpGetLanguageEntry(&g_probe_control.nacp, &lang);
        if (R_SUCCEEDED(lrc) && lang) {
            logLine("probe: nacp name='%s' author='%s'", lang->name,
                    lang->author);
        } else {
            logLine("probe: nacp lang rc=0x%x", (unsigned)lrc);
        }
        logLine("probe: dversion='%s'",
                g_probe_control.nacp.display_version);
        const size_t icon_len =
            actual > sizeof(NacpStruct)
                ? (size_t)(actual - sizeof(NacpStruct))
                : 0u;
        logLine("probe: icon bytes=%zu head=%02x%02x", icon_len,
                g_probe_control.icon[0], g_probe_control.icon[1]);
    }
    for (unsigned acd_idx = 0u; acd_idx < 2u; acd_idx++) {
        memset(&g_probe_control, 0, sizeof(g_probe_control));
        u64 actual2 = 0;
        u32 unk = 0;
        const Result rc2 = nsGetApplicationControlData2(
            NsApplicationControlSource_Storage, title_id, &g_probe_control,
            sizeof(g_probe_control), 0u, (u8)acd_idx, &actual2, &unk);
        logLine("probe: control data2 acd=%u rc=0x%x actual=%llu unk=%u",
                acd_idx, (unsigned)rc2, (unsigned long long)actual2,
                (unsigned)unk);
        if (R_SUCCEEDED(rc2)) {
            NacpLanguageEntry* lang = NULL;
            const Result lrc =
                nacpGetLanguageEntry(&g_probe_control.nacp, &lang);
            if (R_SUCCEEDED(lrc) && lang) {
                logLine("probe: data2 nacp name='%s' author='%s'",
                        lang->name, lang->author);
            }
            const size_t icon_len =
                actual2 > sizeof(NacpStruct)
                    ? (size_t)(actual2 - sizeof(NacpStruct))
                    : 0u;
            logLine("probe: data2 icon bytes=%zu head=%02x%02x", icon_len,
                    g_probe_control.icon[0], g_probe_control.icon[1]);
        }
    }
}
