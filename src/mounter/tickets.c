#include "tickets.h"

#include "log.h"
#include "ticket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch/sf/cmif.h>
#include <switch/sf/hipc.h>

#define FSP_CMD_REGISTER_EXTERNAL_KEY 607u

/* ES command 0x1f7 takes an array of 16-byte external key ids and a
 * parallel array of 32-bit selectors. ES looks each id up in its license
 * cache (parsing /saved archives on first use), falls back to the console
 * ticket store, then registers the resolved record with FS through its own
 * fsp-srv session. */
#define ES_CMD_REGISTER_EXTERNAL_KEYS 0x1f7u

/* FS cmd 607 takes a 0x200-byte external-key record. Its type byte sits at
 * 0x1c0; type 0x10 means "ticket title key" and carries the 16-byte ticket
 * title key block at 0x0. */
#define TICKET_RECORD_BYTES 0x200u
#define TICKET_RECORD_TYPE_OFFSET 0x1c0u
#define TICKET_RECORD_TYPE_TITLE_KEY 0x10u
#define TICKET_RECORD_TYPE_LICENSE 0x11u

/* ES mounts its internal data on system saves (FUN_710001afe0):
 * 0x80000000000000e4 = eselicense (license JSON documents),
 * 0x80000000000000e7 = estitlekey (record/valid.bin, record/modifying.bin). */
#define LICENSE_SAVE_ID 0x80000000000000E4ull
#define TITLEKEY_SAVE_ID 0x80000000000000E7ull
#define LICENSE_FILE_MAX 0x8000u
#define TITLEKEY_DUMP_MAX 0x10000u
#define LICENSE_WALK_MAX_DUMP 32u
#define TITLEKEY_WALK_MAX_DUMP 16u
#define LICENSE_BLOB_BYTES 60u
#define LICENSE_MAX_PARSED 64u

/* The console ticket store is system save 0x80000000000000E1 ("escommon").
 * The save can be mounted only once per FS lifetime: closing a reused mount
 * clears its registry flags and removes the entry, and later opens of the
 * same save fail. Read the whole store in one mount and cache the keys. */
#define TICKET_SAVE_ID 0x80000000000000E1ull
#define TICKET_LIST_FILE "/ticket_list.bin"
#define TICKET_DATA_FILE "/ticket.bin"

/* ticket_list.bin is a fixed table of 0x20-byte records (rights id, ticket
 * id, account id, unknown), ending with an all-0xff rights id record.
 * ticket.bin holds the ticket of record i at offset i * 0x400. */
#define TICKET_LIST_BYTES 0x7d000u
#define TICKET_LIST_ENTRY_BYTES 0x20u
#define TICKET_LIST_ENTRIES (TICKET_LIST_BYTES / TICKET_LIST_ENTRY_BYTES)
#define TICKET_SLOT_BYTES 0x400u
#define TICKET_SLOTS_PER_READ 16u
#define TICKET_READ_BYTES (TICKET_SLOT_BYTES * TICKET_SLOTS_PER_READ)
#define TICKET_LIST_READ_BYTES 0x4000u
#define TICKET_LIST_LOG_LIMIT 8u

#define TICKET_DUMP_DIR "/nro-mounter/ticket-dump"
#define TICKET_LIST_DUMP_PATH TICKET_DUMP_DIR "/00e1-ticket_list.bin"

typedef struct {
    u8 rights_id[TICKET_RIGHTS_ID_BYTES];
    u8 title_key[TICKET_TITLE_KEY_BYTES];
    u8 key_generation;
    u8 common;
    u32 slot;
} CachedTicket;

/* License cache entry as ES builds it in FUN_710007f3a0: the 16-byte lookup
 * id (bswap(rid) || bswap(kid) from the JSON document) followed by the
 * 60-byte blob iv (32) || tag (12) || key_id (16).  FS record type 0x11
 * carries exactly id + blob. */
typedef struct {
    u8 id[16];
    u8 blob[LICENSE_BLOB_BYTES];
    bool from_store;
} CachedLicense;

typedef struct {
    FsFileSystem* fsys;
    u64 save_id;
    const char* dump_prefix;
    u32 max_dump;
    u32 max_file;
    u32 dumped;
    u32 entries_logged;
} WalkState;

static _Alignas(0x1000) u8 g_record[TICKET_RECORD_BYTES];
static _Alignas(0x1000) u8 g_slots[TICKET_READ_BYTES];
static _Alignas(0x1000) u8 g_list_chunk[TICKET_LIST_READ_BYTES];
static _Alignas(0x1000) FsSaveDataInfo g_save_info[16];
static u8* g_list;
static CachedTicket* g_cache;
static u32 g_cache_count;
static CachedLicense g_licenses[LICENSE_MAX_PARSED];
static u32 g_license_count;
static bool g_license_store_done;
static bool g_store_loaded;
static bool g_store_failed;
static _Alignas(0x1000) FsDirectoryEntry g_dir_entries[4];
static _Alignas(0x1000) u8 g_file_buf[LICENSE_FILE_MAX + 1u];
static u32 g_save_info_logged;
static bool g_save_info_started;

static Result registerExternalKey(const FsRightsId* rights_id,
                                  const u8* record) {
    FsRightsId in = *rights_id;
    SfDispatchParams params;
    memset(&params, 0, sizeof(params));
    /* ES passes the 0x200 record as a fixed-size pointer buffer
     * (In | HipcPointer | FixedSize); only the input half matters here. */
    params.buffer_attrs.attr0 = SfBufferAttr_In | SfBufferAttr_HipcPointer;
    params.buffers[0].ptr = record;
    params.buffers[0].size = TICKET_RECORD_BYTES;
    return serviceDispatchImpl(fsGetServiceSession(),
                               FSP_CMD_REGISTER_EXTERNAL_KEY, &in,
                               sizeof(in), NULL, 0, params);
}

static bool allBytesEqual(const u8* data, size_t size, u8 value) {
    for (size_t i = 0; i < size; i++) {
        if (data[i] != value) {
            return false;
        }
    }
    return true;
}

static bool rightsMatchesProgram(const u8* rights_id, u64 program_id) {
    u64 rights_title_id = 0;
    for (unsigned i = 0; i < 8u; i++) {
        rights_title_id = (rights_title_id << 8) | rights_id[i];
    }
    // Store tickets carry the sale rights suffix 0x800 on the title id.
    return rights_title_id == program_id ||
           rights_title_id == (program_id | 0x800ull);
}

static void logSystemSaves(void) {
    FsSaveDataInfoReader reader;
    Result rc = fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_All);
    if (R_FAILED(rc)) {
        logLine("mounter: save info reader unavailable: 0x%x", (unsigned)rc);
        return;
    }
    for (u32 round = 0;
         round < 16u && g_save_info_logged < 96u; round++) {
        s64 count = 0;
        rc = fsSaveDataInfoReaderRead(&reader, g_save_info, 16, &count);
        if (R_FAILED(rc) || count <= 0) {
            break;
        }
        for (s64 i = 0; i < count && g_save_info_logged < 96u; i++) {
            const FsSaveDataInfo* info = &g_save_info[i];
            logLine("mounter: save 0x%016llx id=0x%016llx type=%u space=%u "
                    "size=%llu app=0x%016llx",
                    (unsigned long long)info->system_save_data_id,
                    (unsigned long long)info->save_data_id,
                    (unsigned)info->save_data_type,
                    (unsigned)info->save_data_space_id,
                    (unsigned long long)info->size,
                    (unsigned long long)info->application_id);
            g_save_info_logged++;
        }
    }
    fsSaveDataInfoReaderClose(&reader);
}

static bool readFileAt(FsFile* file, s64 offset, u8* out, size_t size) {
    u64 read = 0;
    const Result rc = fsFileRead(file, offset, out, (u64)size,
                                 FsReadOption_None, &read);
    if (R_FAILED(rc) || read != (u64)size) {
        logLine("mounter: ticket read @0x%llx size 0x%zx failed 0x%x "
                "(%llu)", (unsigned long long)offset, size, (unsigned)rc,
                (unsigned long long)read);
        return false;
    }
    return true;
}

static void dumpTicketList(void) {
    (void)mkdir(TICKET_DUMP_DIR, 0777);
    FILE* file = fopen(TICKET_LIST_DUMP_PATH, "wb");
    if (!file) {
        logLine("mounter: ticket list dump failed");
        return;
    }
    const bool ok = fwrite(g_list, 1u, TICKET_LIST_BYTES, file) ==
                    TICKET_LIST_BYTES;
    fclose(file);
    if (!ok) {
        logLine("mounter: ticket list dump short write");
    }
}

static bool loadTicketStore(FsFileSystem* fsys) {
    FsFile list_file;
    Result rc = fsFsOpenFile(fsys, TICKET_LIST_FILE, FsOpenMode_Read,
                             &list_file);
    if (R_FAILED(rc)) {
        logLine("mounter: ticket_list.bin open failed 0x%x", (unsigned)rc);
        return false;
    }
    s64 list_size = 0;
    rc = fsFileGetSize(&list_file, &list_size);
    if (R_FAILED(rc) || list_size < (s64)TICKET_LIST_BYTES) {
        logLine("mounter: ticket_list.bin size %lld unexpected",
                (long long)list_size);
        fsFileClose(&list_file);
        return false;
    }
    for (u32 off = 0; off < TICKET_LIST_BYTES;
         off += TICKET_LIST_READ_BYTES) {
        const size_t chunk = TICKET_LIST_BYTES - off < TICKET_LIST_READ_BYTES
                                 ? TICKET_LIST_BYTES - off
                                 : TICKET_LIST_READ_BYTES;
        if (!readFileAt(&list_file, off, g_list_chunk, chunk)) {
            fsFileClose(&list_file);
            return false;
        }
        memcpy(g_list + off, g_list_chunk, chunk);
    }
    fsFileClose(&list_file);
    dumpTicketList();

    u32 entries = 0;
    u32 last_slot = 0;
    for (u32 i = 0; i < TICKET_LIST_ENTRIES; i++) {
        const u8* entry = g_list + (size_t)i * TICKET_LIST_ENTRY_BYTES;
        if (allBytesEqual(entry, TICKET_RIGHTS_ID_BYTES, 0xffu)) {
            break;
        }
        if (allBytesEqual(entry, TICKET_RIGHTS_ID_BYTES, 0u)) {
            continue;
        }
        entries++;
        last_slot = i + 1u;
    }
    logLine("mounter: ticket list: %u entries", (unsigned)entries);
    if (entries == 0u) {
        return true;
    }

    FsFile data_file;
    rc = fsFsOpenFile(fsys, TICKET_DATA_FILE, FsOpenMode_Read, &data_file);
    if (R_FAILED(rc)) {
        logLine("mounter: ticket.bin open failed 0x%x", (unsigned)rc);
        return false;
    }
    s64 data_size = 0;
    rc = fsFileGetSize(&data_file, &data_size);
    const s64 expected_size =
        (s64)TICKET_LIST_ENTRIES * (s64)TICKET_SLOT_BYTES;
    if (R_FAILED(rc) || data_size != expected_size) {
        logLine("mounter: ticket.bin size %lld (expected %lld)",
                (long long)data_size, (long long)expected_size);
        fsFileClose(&data_file);
        return false;
    }

    u32 logged_bad = 0;
    for (u32 base = 0; base < last_slot; base += TICKET_SLOTS_PER_READ) {
        const u32 slots = last_slot - base < TICKET_SLOTS_PER_READ
                              ? last_slot - base
                              : TICKET_SLOTS_PER_READ;
        if (!readFileAt(&data_file, (s64)base * TICKET_SLOT_BYTES, g_slots,
                        (size_t)slots * TICKET_SLOT_BYTES)) {
            fsFileClose(&data_file);
            return false;
        }
        for (u32 j = 0; j < slots; j++) {
            const u32 index = base + j;
            const u8* list_entry =
                g_list + (size_t)index * TICKET_LIST_ENTRY_BYTES;
            if (allBytesEqual(list_entry, TICKET_RIGHTS_ID_BYTES, 0xffu) ||
                allBytesEqual(list_entry, TICKET_RIGHTS_ID_BYTES, 0u)) {
                continue;
            }
            TicketInfo info;
            if (!ticketParse(g_slots + (size_t)j * TICKET_SLOT_BYTES,
                             TICKET_SLOT_BYTES, &info) ||
                memcmp(info.rights_id, list_entry,
                       TICKET_RIGHTS_ID_BYTES) != 0) {
                if (logged_bad < TICKET_LIST_LOG_LIMIT) {
                    logged_bad++;
                    logLine("mounter: ticket slot %u does not parse",
                            (unsigned)index);
                }
                continue;
            }
            if (g_cache_count < TICKET_LIST_ENTRIES) {
                CachedTicket* ticket = &g_cache[g_cache_count];
                memcpy(ticket->rights_id, info.rights_id,
                       TICKET_RIGHTS_ID_BYTES);
                memcpy(ticket->title_key, info.title_key,
                       TICKET_TITLE_KEY_BYTES);
                ticket->key_generation = info.key_generation;
                ticket->common = info.common ? 1u : 0u;
                ticket->slot = index;
                char dump_path[128];
                snprintf(dump_path, sizeof(dump_path),
                         TICKET_DUMP_DIR "/00e1-slot-%u.bin",
                         (unsigned)index);
                FILE* slot_file = fopen(dump_path, "wb");
                if (slot_file) {
                    fwrite(g_slots + (size_t)j * TICKET_SLOT_BYTES, 1u,
                           TICKET_SLOT_BYTES, slot_file);
                    fclose(slot_file);
                }
                g_cache_count++;
            }
        }
    }
    fsFileClose(&data_file);
    return true;
}

static bool mountSaveId(u64 save_id, FsFileSystem* fsys, bool log_failure) {
    FsSaveDataAttribute attr;
    memset(&attr, 0, sizeof(attr));
    attr.system_save_data_id = save_id;
    attr.save_data_type = FsSaveDataType_System;
    Result rc = fsOpenReadOnlySaveDataFileSystem(
        fsys, FsSaveDataSpaceId_System, &attr);
    if (R_SUCCEEDED(rc)) {
        return true;
    }
    const Result ro_rc = rc;
    rc = fsOpenSaveDataFileSystemBySystemSaveDataId(
        fsys, FsSaveDataSpaceId_System, &attr);
    if (R_FAILED(rc) && log_failure) {
        logLine("mounter: save 0x%016llx open failed: ro=0x%x rw=0x%x",
                (unsigned long long)save_id, (unsigned)ro_rc,
                (unsigned)rc);
    }
    return R_SUCCEEDED(rc);
}

static bool mountStore(FsFileSystem* fsys) {
    if (!mountSaveId(TICKET_SAVE_ID, fsys, true)) {
        return false;
    }
    logLine("mounter: ticket save 0x%016llx mounted",
            (unsigned long long)TICKET_SAVE_ID);
    return true;
}

static bool joinPath(char* dst, size_t cap, const char* dir,
                     const char* name) {
    const size_t dir_len = strlen(dir);
    const size_t name_len = strlen(name);
    const bool root = dir_len == 1u && dir[0] == '/';
    const size_t sep = root ? 0u : 1u;
    if (dir_len + sep + name_len + 1u > cap) {
        return false;
    }
    memcpy(dst, dir, dir_len);
    if (!root) {
        dst[dir_len] = '/';
    }
    memcpy(dst + dir_len + sep, name, name_len);
    dst[dir_len + sep + name_len] = '\0';
    return true;
}

static bool hexNibble(char c) {
    if (c >= '0' && c <= '9') {
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        return true;
    }
    return c >= 'A' && c <= 'F';
}

static u8 hexValue(char c) {
    if (c >= '0' && c <= '9') {
        return (u8)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (u8)(c - 'a' + 10);
    }
    return (u8)(c - 'A' + 10);
}

/* rid/kid are 16-hex-char integers in the JSON document; ES stores them
 * byte-swapped so the 16-byte cache id is the big-endian byte string. */
static bool parseHexBe8(const char* text, size_t text_len, u8* out) {
    if (text_len == 0u || text_len > 16u) {
        return false;
    }
    memset(out, 0, 8u);
    const size_t pad = 16u - text_len;
    for (size_t i = 0; i < text_len; i++) {
        if (!hexNibble(text[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < text_len; i++) {
        const size_t nibble = pad + i;
        const u8 value = hexValue(text[i]);
        if ((nibble & 1u) == 0u) {
            out[nibble / 2u] |= (u8)(value << 4);
        } else {
            out[nibble / 2u] |= value;
        }
    }
    return true;
}

static int base64Value(char c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

static bool decodeBase64(const char* text, size_t text_len, u8* out,
                         size_t out_len) {
    u32 acc = 0;
    unsigned bits = 0;
    size_t written = 0;
    for (size_t i = 0; i < text_len; i++) {
        const char c = text[i];
        if (c == '=') {
            break;
        }
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            continue;
        }
        const int v = base64Value(c);
        if (v < 0) {
            return false;
        }
        acc = (acc << 6) | (u32)v;
        bits += 6u;
        if (bits >= 8u) {
            bits -= 8u;
            if (written >= out_len) {
                return false;
            }
            out[written++] = (u8)(acc >> bits);
        }
    }
    return written == out_len;
}

static bool jsonFindValue(const char* text, size_t text_len, const char* key,
                          char* out, size_t out_size) {
    char needle[48];
    const size_t key_len = strlen(key);
    if (key_len + 3u > sizeof(needle)) {
        return false;
    }
    needle[0] = '"';
    memcpy(needle + 1, key, key_len);
    needle[key_len + 1u] = '"';
    needle[key_len + 2u] = '\0';
    const size_t needle_len = key_len + 2u;
    for (size_t i = 0; i + needle_len <= text_len; i++) {
        if (memcmp(text + i, needle, needle_len) != 0) {
            continue;
        }
        size_t j = i + needle_len;
        while (j < text_len && (text[j] == ' ' || text[j] == '\t' ||
                                text[j] == '\n' || text[j] == '\r')) {
            j++;
        }
        if (j >= text_len || text[j] != ':') {
            continue;
        }
        j++;
        while (j < text_len && (text[j] == ' ' || text[j] == '\t' ||
                                text[j] == '\n' || text[j] == '\r')) {
            j++;
        }
        if (j >= text_len || text[j] != '"') {
            continue;
        }
        j++;
        const size_t start = j;
        while (j < text_len && text[j] != '"') {
            j++;
        }
        const size_t value_len = j - start;
        if (value_len + 1u > out_size) {
            return false;
        }
        memcpy(out, text + start, value_len);
        out[value_len] = '\0';
        return true;
    }
    return false;
}

static bool jsonFindText(const char* text, size_t text_len,
                         const char* const* names, size_t name_count,
                         char* out, size_t out_size) {
    for (size_t i = 0; i < name_count; i++) {
        if (jsonFindValue(text, text_len, names[i], out, out_size)) {
            return true;
        }
    }
    return false;
}

static void logHex(const char* label, const u8* data, size_t size) {
    char line[256];
    size_t used = 0;
    used += (size_t)snprintf(line + used, sizeof(line) - used, "%s", label);
    for (size_t i = 0; i < size && used + 2u < sizeof(line); i++) {
        used += (size_t)snprintf(line + used, sizeof(line) - used, "%02x",
                                 data[i]);
    }
    logLine("mounter: %s", line);
}

static void parseLicenseDocument(const char* name, const u8* data, size_t size) {
    if (g_license_count >= LICENSE_MAX_PARSED) {
        return;
    }
    const char* text = (const char*)data;
    char rid_text[32];
    char kid_text[32];
    char rights_text[64];
    char iv_text[128];
    char tag_text[64];
    char key_id_text[64];
    static const char* const rid_names[] = {"rid", "key"};
    static const char* const kid_names[] = {"kid", "elicenses"};
    static const char* const rights_names[] = {"rights_id", "lid"};
    CachedLicense lic;
    memset(&lic, 0, sizeof(lic));
    if (!jsonFindText(text, size, rid_names, 2u, rid_text, sizeof(rid_text)) ||
        !jsonFindText(text, size, kid_names, 2u, kid_text, sizeof(kid_text)) ||
        !jsonFindValue(text, size, "iv", iv_text, sizeof(iv_text)) ||
        !jsonFindValue(text, size, "tag", tag_text, sizeof(tag_text)) ||
        !jsonFindValue(text, size, "key_id", key_id_text,
                       sizeof(key_id_text))) {
        if (jsonFindText(text, size, rights_names, 2u, rights_text,
                         sizeof(rights_text))) {
            logLine("mounter: license %s has no rid/kid/iv/tag/key_id", name);
        }
        return;
    }
    if (!parseHexBe8(rid_text, strlen(rid_text), lic.id) ||
        !parseHexBe8(kid_text, strlen(kid_text), lic.id + 8u) ||
        !decodeBase64(iv_text, strlen(iv_text), lic.blob, 32u) ||
        !decodeBase64(tag_text, strlen(tag_text), lic.blob + 32u, 12u) ||
        !decodeBase64(key_id_text, strlen(key_id_text), lic.blob + 44u,
                      16u)) {
        logLine("mounter: license %s failed to decode", name);
        return;
    }
    lic.from_store = true;
    g_licenses[g_license_count++] = lic;
    logLine("mounter: license %s parsed", name);
    logHex("license id: ", lic.id, sizeof(lic.id));
    logHex("license blob: ", lic.blob, sizeof(lic.blob));
    if (jsonFindText(text, size, rights_names, 2u, rights_text,
                     sizeof(rights_text))) {
        logLine("mounter: license %s rights_id=%s", name, rights_text);
    }
}

static void dumpAndParseFile(WalkState* st, const char* path, s64 file_size,
                             bool parse_json) {
    if (file_size < 0 || st->dumped >= st->max_dump) {
        return;
    }
    FsFile file;
    Result rc = fsFsOpenFile(st->fsys, path, FsOpenMode_Read, &file);
    if (R_FAILED(rc)) {
        return;
    }
    s64 actual_size = 0;
    if (R_FAILED(fsFileGetSize(&file, &actual_size))) {
        fsFileClose(&file);
        return;
    }
    const u64 buf_cap = sizeof(g_file_buf) - 1u;
    u64 to_dump = (u64)actual_size;
    if (to_dump > st->max_file) {
        to_dump = st->max_file;
    }
    if (to_dump > buf_cap) {
        to_dump = buf_cap;
    }
    u64 read_total = 0;
    while (read_total < to_dump) {
        u64 chunk = to_dump - read_total;
        if (chunk > buf_cap - read_total) {
            chunk = buf_cap - read_total;
        }
        u64 got = 0;
        rc = fsFileRead(&file, (s64)read_total, g_file_buf + read_total, chunk,
                        FsReadOption_None, &got);
        if (R_FAILED(rc) || got != chunk) {
            break;
        }
        read_total += got;
    }
    fsFileClose(&file);
    char out_path[128];
    snprintf(out_path, sizeof(out_path), TICKET_DUMP_DIR "/%s-%04u.bin",
             st->dump_prefix, (unsigned)st->dumped);
    FILE* out = fopen(out_path, "wb");
    if (out) {
        fwrite(g_file_buf, 1u, (size_t)read_total, out);
        fclose(out);
    }
    st->dumped++;
    logLine("mounter: dump %s (%llu bytes) -> %s", path,
            (unsigned long long)read_total, out_path);
    if (parse_json && read_total > 0u && read_total < sizeof(g_file_buf)) {
        g_file_buf[read_total] = '\0';
        parseLicenseDocument(path, g_file_buf, (size_t)read_total);
    }
}

static void walkSaveTree(WalkState* st, const char* path, unsigned depth) {
    if (depth > 3u || st->entries_logged >= 400u ||
        st->dumped >= st->max_dump) {
        return;
    }
    FsDir dir;
    const Result rc = fsFsOpenDirectory(
        st->fsys, path,
        FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir);
    if (R_FAILED(rc)) {
        logLine("mounter: save %016llx dir %s open failed 0x%x",
                (unsigned long long)st->save_id, path, (unsigned)rc);
        return;
    }
    static char child[4][FS_MAX_PATH];
    if (depth >= 4u) {
        fsDirClose(&dir);
        return;
    }
    for (;;) {
        s64 count = 0;
        const Result read_rc =
            fsDirRead(&dir, &count, 4u, g_dir_entries);
        if (R_FAILED(read_rc) || count <= 0) {
            break;
        }
        for (s64 i = 0; i < count; i++) {
            const FsDirectoryEntry* entry = &g_dir_entries[i];
            if (entry->name[0] == '\0') {
                continue;
            }
            if (!joinPath(child[depth], sizeof(child[depth]), path,
                          entry->name)) {
                continue;
            }
            const bool is_dir = entry->type == FsDirEntryType_Dir;
            if (st->entries_logged < 400u) {
                st->entries_logged++;
                logLine("mounter: save %016llx %s %s size=%lld",
                        (unsigned long long)st->save_id,
                        is_dir ? "dir" : "file", child[depth],
                        (long long)entry->file_size);
            }
            if (is_dir) {
                walkSaveTree(st, child[depth], depth + 1u);
            } else if (st->dumped < st->max_dump) {
                dumpAndParseFile(st, child[depth], entry->file_size,
                                 st->save_id == LICENSE_SAVE_ID);
            }
        }
    }
    fsDirClose(&dir);
}

static const bool g_probe_internal_stores = false;

static void probeInternalStores(void) {
    if (!g_probe_internal_stores || g_license_store_done) {
        return;
    }
    g_license_store_done = true;
    (void)mkdir(TICKET_DUMP_DIR, 0777);
    static const struct {
        u64 save_id;
        const char* prefix;
        u32 max_dump;
        u32 max_file;
    } probes[] = {
        {LICENSE_SAVE_ID, "e4", LICENSE_WALK_MAX_DUMP, LICENSE_FILE_MAX},
        {TITLEKEY_SAVE_ID, "e7", TITLEKEY_WALK_MAX_DUMP,
         TITLEKEY_DUMP_MAX},
    };
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        FsFileSystem fsys;
        if (!mountSaveId(probes[i].save_id, &fsys, true)) {
            continue;
        }
        logLine("mounter: internal save 0x%016llx mounted",
                (unsigned long long)probes[i].save_id);
        WalkState st;
        memset(&st, 0, sizeof(st));
        st.fsys = &fsys;
        st.save_id = probes[i].save_id;
        st.dump_prefix = probes[i].prefix;
        st.max_dump = probes[i].max_dump;
        st.max_file = probes[i].max_file;
        walkSaveTree(&st, "/", 0u);
        logLine("mounter: save 0x%016llx walk dumped %u file(s)",
                (unsigned long long)probes[i].save_id, (unsigned)st.dumped);
        fsFsClose(&fsys);
    }
}

static void ensureStoreLoaded(void);

static void writeBe64(u8* out, u64 value) {
    for (unsigned i = 0; i < 8u; i++) {
        out[i] = (u8)(value >> (56u - 8u * i));
    }
}

static u64 rightsTitleId(const u8* rights_id) {
    u64 value = 0;
    for (unsigned i = 0; i < 8u; i++) {
        value = (value << 8) | rights_id[i];
    }
    return value;
}

/* ES speaks CMIF RequestWithContext (type 6): the official proxy sends
 * SFCI version 1 with eight data words through
 * svcSendSyncRequestWithUserBuffer. Plain svcSendSyncRequest makes ES close
 * the session (0xf601), so every call here uses a page-aligned user buffer. */
#define ES_CMD_CREATE_STORE 0x7d0u
#define ES_STORE_CMD_ADD_IDS 2u
#define ES_STORE_CMD_REFRESH 3u
#define ES_STORE_CMD_GET_ENTRY_IDS 6u
#define ES_STORE_CMD_GET_KEY_IDS 8u
#define ES_STORE_CMD_GET_KEY_INFO 13u
#define ES_STORE_CMD_ADD_KEY_IDS 14u
#define ES_STORE_CMD_ENABLE_RESOLVE 1000u
#define ES_CMD_SET_EXTERNAL_KEY_IDS 0x1fdu

typedef struct {
    bool has_copy;
    bool has_move;
    Handle copy;
    Handle move;
} EsHandles;

static u8 g_es_packet[0x1000] __attribute__((aligned(0x1000)));
static u8 g_es_ids[16] __attribute__((aligned(64)));
static u32 g_es_selectors[1] __attribute__((aligned(64)));
static u64 g_store_ids[128] __attribute__((aligned(64)));
static u64 g_store_query[64] __attribute__((aligned(64)));
static u64 g_store_key_ids[8] __attribute__((aligned(64)));
static u32 g_store_id_count;
/* Kept open after ticketProbeEsLicenses: closing the content store makes ES
 * run its external-key cleanup (412e0 -> bdb20 -> fsp-srv cmd 0x269
 * UnregisterExternalKey), dropping the native key record that
 * OpenCodeFileSystem looks up. ticketReleaseEs closes them once the donor
 * has been extracted, so ES's registry cannot be re-registered later and
 * trip the 0x326802 abort in its fsp-srv client. */
static Handle g_es_session = INVALID_HANDLE;
static Handle g_es_store = INVALID_HANDLE;

static void addStoreId(u64 program_id) {
    if (program_id == 0u ||
        g_store_id_count >= sizeof(g_store_ids) / sizeof(g_store_ids[0])) {
        return;
    }
    for (u32 i = 0; i < g_store_id_count; i++) {
        if (g_store_ids[i] == program_id) {
            return;
        }
    }
    g_store_ids[g_store_id_count++] = program_id;
}

static void logWords(const char* tag, const char* name, const u32* words) {
    logLine("mounter: %s %s: %08x %08x %08x %08x %08x %08x %08x %08x "
            "%08x %08x %08x %08x %08x %08x %08x %08x",
            tag, name, words[0], words[1], words[2], words[3], words[4],
            words[5], words[6], words[7], words[8], words[9], words[10],
            words[11], words[12], words[13], words[14], words[15]);
}

static Result esCall(Handle session, u32 command,
                     const void* first, u32 first_bytes,
                     const void* second, u32 second_bytes,
                     const char* tag, bool log_raw, EsHandles* handles) {
    if (handles) {
        memset(handles, 0, sizeof(*handles));
    }
    u8* base = g_es_packet;
    memset(base, 0, sizeof(g_es_packet));
    const bool use_first = first != NULL && first_bytes != 0u;
    const bool use_second = second != NULL && second_bytes != 0u;
    HipcMetadata meta = {
        .type = CmifCommandType_RequestWithContext,
        .num_send_buffers = (u32)use_first + (u32)use_second,
        .num_data_words = 8u,
    };
    HipcRequest hipc = hipcMakeRequest(base, meta);
    u32 buffer_index = 0;
    if (use_first) {
        hipc.send_buffers[buffer_index++] =
            hipcMakeBuffer(first, first_bytes, HipcBufferMode_Normal);
    }
    if (use_second) {
        hipc.send_buffers[buffer_index++] =
            hipcMakeBuffer(second, second_bytes, HipcBufferMode_Normal);
    }
    CmifInHeader* header =
        (CmifInHeader*)cmifGetAlignedDataStart(hipc.data_words, base);
    *header = (CmifInHeader){
        .magic = CMIF_IN_HEADER_MAGIC,
        .version = 1u,
        .command_id = command,
        .token = 0u,
    };
    if (log_raw) {
        logWords("ES tx", tag, (const u32*)base);
    }
    Result rc =
        svcSendSyncRequestWithUserBuffer(base, sizeof(g_es_packet), session);
    if (R_FAILED(rc)) {
        logLine("mounter: ES svc %s failed rc=0x%x", tag, (unsigned)rc);
        return rc;
    }
    if (log_raw) {
        logWords("ES rx", tag, (const u32*)base);
    }
    if (handles) {
        HipcResponse raw = hipcParseResponse(base);
        if (raw.num_copy_handles > 0u) {
            handles->has_copy = true;
            handles->copy = raw.copy_handles[0];
        }
        if (raw.num_move_handles > 0u) {
            handles->has_move = true;
            handles->move = raw.move_handles[0];
        }
        if (log_raw) {
            logLine("mounter: ES handles %s copy=%u move=%u", tag,
                    (unsigned)raw.num_copy_handles,
                    (unsigned)raw.num_move_handles);
        }
    }
    CmifResponse response = {0};
    rc = cmifParseResponse(&response, base, false, 0u);
    if (R_FAILED(rc) && log_raw) {
        logLine("mounter: ES parse %s rc=0x%x", tag, (unsigned)rc);
    }
    return rc;
}


/* Store cmd 1000 (layout in=0x11: one inline byte, no buffer) sets
 * store+0x152, which makes refresh resolve keys for real and lets 3f260
 * register resolved keys through 40800. Without it entries stay type 2:
 * 3fd00 accepts them but skips 40800 (no FS record). */
static Result esCallInlineByte(Handle session, u32 command, u8 arg,
                               const char* tag, bool log_raw) {
    u8* base = g_es_packet;
    memset(base, 0, sizeof(g_es_packet));
    /* Layout in=0x11: the SF server expects in_size + 0x10 = 33 bytes of
     * data words, so nine words are needed (eight are rejected and the
     * server closes the session). */
    HipcMetadata meta = {
        .type = CmifCommandType_RequestWithContext,
        .num_data_words = 9u,
    };
    HipcRequest hipc = hipcMakeRequest(base, meta);
    CmifInHeader* header =
        (CmifInHeader*)cmifGetAlignedDataStart(hipc.data_words, base);
    *header = (CmifInHeader){
        .magic = CMIF_IN_HEADER_MAGIC,
        .version = 1u,
        .command_id = command,
        .token = 0u,
    };
    *(u8*)(header + 1) = arg;
    if (log_raw) {
        logWords("ES tx", tag, (const u32*)base);
    }
    Result rc =
        svcSendSyncRequestWithUserBuffer(base, sizeof(g_es_packet), session);
    if (R_FAILED(rc)) {
        logLine("mounter: ES svc %s failed rc=0x%x", tag, (unsigned)rc);
        return rc;
    }
    if (log_raw) {
        logWords("ES rx", tag, (const u32*)base);
    }
    CmifResponse response = {0};
    rc = cmifParseResponse(&response, base, false, 0u);
    if (R_FAILED(rc) && log_raw) {
        logLine("mounter: ES parse %s rc=0x%x", tag, (unsigned)rc);
    }
    return rc;
}


/* Store cmd 13 (layout in=0x18, out=0x11, no buffer): eight inline bytes
 * (entry id u64) and one output byte. It reads the key database filled by
 * 3d400 during refresh: rc 0 means the entry has resolved key material,
 * 0x691 means it has none (type 2). */
static Result esCallInlineU64(Handle session, u32 command, u64 arg,
                              const char* tag, bool log_raw) {
    u8* base = g_es_packet;
    memset(base, 0, sizeof(g_es_packet));
    HipcMetadata meta = {
        .type = CmifCommandType_RequestWithContext,
        .num_data_words = 10u,
    };
    HipcRequest hipc = hipcMakeRequest(base, meta);
    CmifInHeader* header =
        (CmifInHeader*)cmifGetAlignedDataStart(hipc.data_words, base);
    *header = (CmifInHeader){
        .magic = CMIF_IN_HEADER_MAGIC,
        .version = 1u,
        .command_id = command,
        .token = 0u,
    };
    *(u64*)(header + 1) = arg;
    if (log_raw) {
        logWords("ES tx", tag, (const u32*)base);
    }
    Result rc =
        svcSendSyncRequestWithUserBuffer(base, sizeof(g_es_packet), session);
    if (R_FAILED(rc)) {
        logLine("mounter: ES svc %s failed rc=0x%x", tag, (unsigned)rc);
        return rc;
    }
    if (log_raw) {
        logWords("ES rx", tag, (const u32*)base);
    }
    CmifResponse response = {0};
    rc = cmifParseResponse(&response, base, false, 0u);
    if (R_FAILED(rc) && log_raw) {
        logLine("mounter: ES parse %s rc=0x%x", tag, (unsigned)rc);
    }
    return rc;
}

/* FS keeps the first record per id. Registering the native raw id now
 * returns 0x326802 when ES already wrote a record for it through 40800,
 * and 0 otherwise. */
static void probeNativeFsDuplicate(u64 program_id) {
    static u8 record[TICKET_RECORD_BYTES] __attribute__((aligned(64)));
    memset(record, 0, sizeof(record));
    record[TICKET_RECORD_TYPE_OFFSET] = TICKET_RECORD_TYPE_TITLE_KEY;
    FsRightsId id;
    memset(&id, 0, sizeof(id));
    for (unsigned i = 0; i < 8u; i++) {
        id.c[i] = (u8)(program_id >> (56u - 8u * i));
    }
    const Result rc = registerExternalKey(&id, record);
    logLine("mounter: FS duplicate probe 0x%016llx rc=0x%x",
            (unsigned long long)program_id, (unsigned)rc);
}

/* Store cmds 6/8 expect one recv buffer: passing a send buffer makes ES
 * reject the request and close the session (0xf601). */
static Result esCallRecv(Handle session, u32 command,
                         void* buffer, u32 buffer_bytes,
                         const u32* inline_arg, const char* tag,
                         bool log_raw) {
    u8* base = g_es_packet;
    memset(base, 0, sizeof(g_es_packet));
    /* Cmd 8 (layout in=0x10) needs eight data words; cmd 6 (in=0x14)
     * needs in_size + 0x10 = 36 bytes, i.e. nine. */
    HipcMetadata meta = {
        .type = CmifCommandType_RequestWithContext,
        .num_recv_buffers = 1u,
        .num_data_words = (inline_arg != NULL) ? 9u : 8u,
    };
    HipcRequest hipc = hipcMakeRequest(base, meta);
    hipc.recv_buffers[0] =
        hipcMakeBuffer(buffer, buffer_bytes, HipcBufferMode_Normal);
    CmifInHeader* header =
        (CmifInHeader*)cmifGetAlignedDataStart(hipc.data_words, base);
    *header = (CmifInHeader){
        .magic = CMIF_IN_HEADER_MAGIC,
        .version = 1u,
        .command_id = command,
        .token = 0u,
    };
    if (inline_arg != NULL) {
        *(u32*)(header + 1) = *inline_arg;
    }
    if (log_raw) {
        logWords("ES tx", tag, (const u32*)base);
    }
    Result rc =
        svcSendSyncRequestWithUserBuffer(base, sizeof(g_es_packet), session);
    if (R_FAILED(rc)) {
        logLine("mounter: ES svc %s failed rc=0x%x", tag, (unsigned)rc);
        return rc;
    }
    if (log_raw) {
        logWords("ES rx", tag, (const u32*)base);
    }
    CmifResponse response = {0};
    rc = cmifParseResponse(&response, base, false, 0u);
    if (R_FAILED(rc) && log_raw) {
        logLine("mounter: ES parse %s rc=0x%x", tag, (unsigned)rc);
    }
    return rc;
}

static Result esRequestExternalKey(Handle session, const u8 id[16],
                                   u32 selector, const char* tag,
                                   bool log_raw) {
    memcpy(g_es_ids, id, sizeof(g_es_ids));
    g_es_selectors[0] = selector;
    return esCall(session, ES_CMD_REGISTER_EXTERNAL_KEYS, g_es_ids, 16u,
                  g_es_selectors, 4u, tag, log_raw, NULL);
}

static void logEsKeyResult(const char* kind, u64 title_id, unsigned keygen,
                           Result rc) {
    logLine("mounter: ES key %s 0x%016llx kg %u rc=0x%x", kind,
            (unsigned long long)title_id, keygen, (unsigned)rc);
}

void ticketProbeEsLicenses(const u64* program_ids, u32 program_count) {
    ensureStoreLoaded();
    g_store_id_count = 0;
    for (u32 i = 0; i < program_count; i++) {
        addStoreId(program_ids[i]);
    }
    for (u32 i = 0; i < g_cache_count; i++) {
        addStoreId(rightsTitleId(g_cache[i].rights_id) & ~0x800ull);
    }
    logLine("mounter: ES store content ids: %u", (unsigned)g_store_id_count);

    Handle session = INVALID_HANDLE;
    Result rc = smGetServiceOriginal(&session, smEncodeName("es"));
    logLine("mounter: ES service open rc=0x%x", (unsigned)rc);
    if (R_FAILED(rc)) {
        return;
    }

    /* The first ES 0x1f7 (and the first Store cmd 2) runs the one-time
     * state initializer 392c0, which clears all four store slots. Prime
     * that initializer before creating our store or it would be detached
     * from the ES state scanned by 3fd00. */
    u8 prime_id[16];
    memset(prime_id, 0, sizeof(prime_id));
    if (g_cache_count > 0u) {
        writeBe64(prime_id, rightsTitleId(g_cache[0].rights_id) & ~0x800ull);
        prime_id[15] = g_cache[0].key_generation;
    } else if (program_count > 0u) {
        writeBe64(prime_id, program_ids[0]);
    }
    rc = esRequestExternalKey(session, prime_id, 0u, "prime", false);
    logLine("mounter: ES prime 0x1f7 rc=0x%x", (unsigned)rc);

    EsHandles created = {0};
    rc = esCall(session, ES_CMD_CREATE_STORE, NULL, 0u, NULL, 0u, "create",
                true, &created);
    logLine("mounter: ES create store rc=0x%x copy=%u(0x%x) move=%u(0x%x)",
            (unsigned)rc, created.has_copy ? 1u : 0u,
            created.has_copy ? (unsigned)created.copy : 0u,
            created.has_move ? 1u : 0u,
            created.has_move ? (unsigned)created.move : 0u);
    Handle store = INVALID_HANDLE;
    if (created.has_copy) {
        store = created.copy;
        if (created.has_move) {
            svcCloseHandle(created.move);
        }
    } else if (created.has_move) {
        store = created.move;
    }
    if (store != INVALID_HANDLE && g_store_id_count > 0u) {
        logLine("mounter: ES store ids[0..2]=0x%016llx 0x%016llx 0x%016llx",
                (unsigned long long)g_store_ids[0],
                (unsigned long long)g_store_ids[1],
                (unsigned long long)g_store_ids[2]);
        rc = esCall(store, ES_STORE_CMD_ADD_IDS, g_store_ids,
                    g_store_id_count * (u32)sizeof(g_store_ids[0]), NULL, 0u,
                    "add", true, NULL);
        logLine("mounter: ES store add %u id(s) rc=0x%x",
                (unsigned)g_store_id_count, (unsigned)rc);
        /* The constructor sets store+0xb0=1 (one implicit key). Refresh
         * then keeps 78780 invalid unless entry+0xb bit 0 is set. Cmd 14
         * adds an explicit key id for every entry, clears +0xb0, sets the
         * entry+0xa mask and runs refresh internally. */
        g_store_key_ids[0] = g_store_ids[0];
        for (u32 i = 0; i < program_count; i++) {
            if ((program_ids[i] >> 56u) == 0x04u) {
                g_store_key_ids[0] = program_ids[i];
                break;
            }
        }
        rc = esCall(store, ES_STORE_CMD_ADD_KEY_IDS, g_store_key_ids,
                    (u32)sizeof(g_store_key_ids[0]), g_store_ids,
                    g_store_id_count * (u32)sizeof(g_store_ids[0]),
                    "keyids", true, NULL);
        logLine("mounter: ES store addkey 0x%016llx rc=0x%x",
                (unsigned long long)g_store_key_ids[0], (unsigned)rc);
        rc = esCallInlineByte(store, ES_STORE_CMD_ENABLE_RESOLVE, 1u,
                              "resolve", true);
        logLine("mounter: ES store resolve rc=0x%x", (unsigned)rc);
        /* cmd 8 recv after cmd 1000: proves the session survived the
         * refresh, that +0xb0 was cleared, and that ES writes our buffer. */
        for (u32 i = 0; i < (u32)(sizeof(g_store_query) / sizeof(g_store_query[0]));
             i++) {
            g_store_query[i] = 0xa5a5a5a5a5a5a5a5ull;
        }
        rc = esCallRecv(store, ES_STORE_CMD_GET_KEY_IDS, g_store_query,
                        (u32)sizeof(g_store_query), NULL, "keys", true);
        logLine("mounter: ES store keys rc=0x%x count=%u q0=0x%016llx",
                (unsigned)rc, ((const u32*)g_es_packet)[12],
                (unsigned long long)g_store_query[0]);
    }

    /* Native Switch 2 titles have no ticket. Probe the native id FIRST:
     * its license lookup succeeds (rc 0) and runs 40800, while a 0x691
     * error with type 1 entries closed the ES main session in run 225. */
    bool es_closed = false;
    for (u32 i = 0; i < program_count; i++) {
        const u64 program_id = program_ids[i];
        if ((program_id >> 56u) != 0x04u) {
            continue;
        }
        for (u32 kg = 0; kg <= 0x20u; kg++) {
            u8 key_id[16];
            memset(key_id, 0, sizeof(key_id));
            writeBe64(key_id, program_id);
            key_id[15] = (u8)kg;
            rc = esRequestExternalKey(session, key_id, 0u, "native",
                                      kg == 0u);
            logEsKeyResult("native", program_id, kg, rc);
            if ((u32)rc == 0xf601u) {
                es_closed = true;
                break;
            }
            if (rc == 0u) {
                logLine("mounter: ES native keygen found %u", (unsigned)kg);
                /* 0x1fd fills the global key-id list read by 3d400 and
                 * runs 3f260: the store refresh then resolves entries to
                 * type 1 valid and 3f260 calls 40800 on cached keys. */
                rc = esCall(session, ES_CMD_SET_EXTERNAL_KEY_IDS,
                            g_store_key_ids,
                            (u32)sizeof(g_store_key_ids[0]), NULL, 0u,
                            "setkeys", true, NULL);
                logLine("mounter: ES setkeys 0x%016llx rc=0x%x",
                        (unsigned long long)g_store_key_ids[0],
                        (unsigned)rc);
                if ((u32)rc == 0xf601u) {
                    es_closed = true;
                    break;
                }
                /* Type 1 valid + cached key: 3fd00 now calls 40800. */
                rc = esRequestExternalKey(session, key_id, 0u, "native2",
                                          true);
                logEsKeyResult("native2", program_id, kg, rc);
                if ((u32)rc == 0xf601u) {
                    es_closed = true;
                    break;
                }
                if (store != INVALID_HANDLE) {
                    rc = esCallInlineU64(store, ES_STORE_CMD_GET_KEY_INFO,
                                         g_store_key_ids[0], "keyinfo", true);
                    logLine("mounter: ES store keyinfo 0x%016llx rc=0x%x "
                            "byte=0x%x",
                            (unsigned long long)g_store_key_ids[0],
                            (unsigned)rc,
                            (unsigned)(((const u32*)g_es_packet)[12] &
                                       0xffu));
                    if ((u32)rc == 0xf601u) {
                        es_closed = true;
                    }
                }
                probeNativeFsDuplicate(program_id);
                break;
            }
        }
        break;
    }

    for (u32 i = 0; i < g_cache_count && !es_closed; i++) {
        const CachedTicket* ticket = &g_cache[i];
        const u64 rights_id = rightsTitleId(ticket->rights_id);
        const u64 program_id = rights_id & ~0x800ull;
        u8 key_id[16];
        memset(key_id, 0, sizeof(key_id));
        writeBe64(key_id, program_id);
        key_id[15] = ticket->key_generation;
        rc = esRequestExternalKey(session, ticket->rights_id, 0u, "rights",
                                  false);
        logEsKeyResult("rights", rights_id, ticket->key_generation, rc);
        if ((u32)rc == 0xf601u) {
            es_closed = true;
            break;
        }
        rc = esRequestExternalKey(session, key_id, 0u, "raw", false);
        logEsKeyResult("raw", program_id, ticket->key_generation, rc);
        if ((u32)rc == 0xf601u) {
            es_closed = true;
            break;
        }
        if (ticket->key_generation > 0u) {
            key_id[15] = (u8)(ticket->key_generation - 1u);
            rc = esRequestExternalKey(session, key_id, 0u, "raw", false);
            logEsKeyResult("raw", program_id,
                           (unsigned)(ticket->key_generation - 1u), rc);
            if ((u32)rc == 0xf601u) {
                es_closed = true;
                break;
            }
        }
    }
    if (es_closed) {
        logLine("mounter: ES main session closed (0xf601)");
    }

    g_es_store = store;
    g_es_session = session;
}

void ticketReleaseEs(void) {
    if (g_es_store != INVALID_HANDLE) {
        svcCloseHandle(g_es_store);
        g_es_store = INVALID_HANDLE;
    }
    if (g_es_session != INVALID_HANDLE) {
        svcCloseHandle(g_es_session);
        g_es_session = INVALID_HANDLE;
    }
}

static void ensureStoreLoaded(void) {
    if (g_store_loaded || g_store_failed) {
        return;
    }
    g_store_failed = true;
    FsFileSystem fsys;
    if (!mountStore(&fsys)) {
        return;
    }
    g_list = malloc(TICKET_LIST_BYTES);
    g_cache = malloc(sizeof(CachedTicket) * TICKET_LIST_ENTRIES);
    if (!g_list || !g_cache) {
        logLine("mounter: ticket store allocation failed");
        fsFsClose(&fsys);
        return;
    }
    if (loadTicketStore(&fsys)) {
        g_store_loaded = true;
        g_store_failed = false;
        logLine("mounter: ticket store loaded: %u tickets",
                (unsigned)g_cache_count);
    }
    fsFsClose(&fsys);
    probeInternalStores();
}

bool ticketRegisterForProgram(u64 program_id) {
    if (!g_save_info_started) {
        g_save_info_started = true;
        logSystemSaves();
    }
    ensureStoreLoaded();
    if (!g_store_loaded) {
        logLine("mounter: ticket store unavailable for 0x%016llx",
                (unsigned long long)program_id);
        return false;
    }
    const CachedTicket* match = NULL;
    for (u32 i = 0; i < g_cache_count; i++) {
        if (rightsMatchesProgram(g_cache[i].rights_id, program_id)) {
            match = &g_cache[i];
            break;
        }
    }
    if (!match) {
        logLine("mounter: no ticket found for 0x%016llx",
                (unsigned long long)program_id);
        return false;
    }
    logLine("mounter: ticket for 0x%016llx: keygen %u common %u",
            (unsigned long long)program_id, (unsigned)match->key_generation,
            (unsigned)match->common);
    logLine("mounter: ticket title_key "
            "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
            match->title_key[0], match->title_key[1], match->title_key[2],
            match->title_key[3], match->title_key[4], match->title_key[5],
            match->title_key[6], match->title_key[7], match->title_key[8],
            match->title_key[9], match->title_key[10], match->title_key[11],
            match->title_key[12], match->title_key[13], match->title_key[14],
            match->title_key[15]);
    bool license_ok = false;
    for (u32 i = 0; i < g_license_count; i++) {
        const CachedLicense* lic = &g_licenses[i];
        u64 lic_title = 0;
        for (unsigned b = 0; b < 8u; b++) {
            lic_title = (lic_title << 8) | lic->id[b];
        }
        if (lic_title != program_id && lic_title != (program_id | 0x800ull)) {
            continue;
        }
        memset(g_record, 0, sizeof(g_record));
        memcpy(g_record, lic->id, sizeof(lic->id));
        memcpy(g_record + 0x10u, lic->blob, sizeof(lic->blob));
        g_record[TICKET_RECORD_TYPE_OFFSET] = TICKET_RECORD_TYPE_LICENSE;
        FsRightsId lic_id;
        memcpy(lic_id.c, lic->id, sizeof(lic_id.c));
        const Result lic_rc = registerExternalKey(&lic_id, g_record);
        logLine("mounter: RegisterExternalKey 0x%016llx (license 0x11) "
                "rc=0x%x", (unsigned long long)program_id, (unsigned)lic_rc);
        if (R_SUCCEEDED(lic_rc)) {
            license_ok = true;
        }
    }
    memset(g_record, 0, sizeof(g_record));
    memcpy(g_record, match->title_key, TICKET_TITLE_KEY_BYTES);
    g_record[TICKET_RECORD_TYPE_OFFSET] = TICKET_RECORD_TYPE_TITLE_KEY;
    FsRightsId rights;
    memcpy(rights.c, match->rights_id, sizeof(rights.c));
    const Result rc = registerExternalKey(&rights, g_record);
    logLine("mounter: RegisterExternalKey 0x%016llx (ticket rights) "
            "rc=0x%x", (unsigned long long)program_id, (unsigned)rc);
    /* FS looks up external keys with the raw program id: 8 bytes of the
     * program id (big endian), 7 zero bytes, then the NCA key generation
     * at byte 15 (confirmed by runtime leak of FUN_000e9180's search key
     * on installed titles).  The key generation in the NCA header can be
     * one below the ticket's, so register both values. */
    FsRightsId key_id;
    memset(&key_id, 0, sizeof(key_id));
    for (unsigned i = 0; i < 8u; i++) {
        key_id.c[i] = (u8)(program_id >> (56u - 8u * i));
    }
    key_id.c[15] = (u8)match->key_generation;
    logLine("mounter: key id: "
            "%02x%02x%02x%02x %02x%02x%02x%02x "
            "%02x%02x%02x%02x %02x%02x%02x%02x",
            key_id.c[0], key_id.c[1], key_id.c[2], key_id.c[3],
            key_id.c[4], key_id.c[5], key_id.c[6], key_id.c[7],
            key_id.c[8], key_id.c[9], key_id.c[10], key_id.c[11],
            key_id.c[12], key_id.c[13], key_id.c[14], key_id.c[15]);
    const Result key_rc = registerExternalKey(&key_id, g_record);
    logLine("mounter: RegisterExternalKey 0x%016llx (keygen %u) "
            "rc=0x%x", (unsigned long long)program_id,
            (unsigned)match->key_generation, (unsigned)key_rc);
    Result key_prev_rc = 0;
    if (match->key_generation > 0u) {
        key_id.c[15] = (u8)(match->key_generation - 1u);
        key_prev_rc = registerExternalKey(&key_id, g_record);
        logLine("mounter: RegisterExternalKey 0x%016llx (keygen %u) "
                "rc=0x%x", (unsigned long long)program_id,
                (unsigned)(match->key_generation - 1u),
                (unsigned)key_prev_rc);
    }
    return license_ok || R_SUCCEEDED(rc) || R_SUCCEEDED(key_rc) ||
           R_SUCCEEDED(key_prev_rc);
}
