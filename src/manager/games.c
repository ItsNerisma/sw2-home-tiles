#include "manager/games.h"

#include <stdio.h>
#include <string.h>
#include <switch.h>

#include <stb_image.h>

/* Some titles answer 0x5010 to the usual request with the usual buffer, for a
 * reason that is not known. Give every request more room than an icon of
 * 0x20000 bytes needs. */
#define CONTROL_BYTES 0x100000u
#define COMPRESSED_LANGUAGES 32u

static union {
    NsApplicationControlData data;
    uint8_t bytes[CONTROL_BYTES];
} g_control;
static bool g_ready;

bool gamesInitialize(void) {
    g_ready = R_SUCCEEDED(nsInitialize());
    return g_ready;
}

void gamesExit(void) {
    if (g_ready) {
        nsExit();
        g_ready = false;
    }
}

bool gamesListHome(HomeListing* out) {
    out->count = 0;
    if (!g_ready) {
        return false;
    }
    for (;;) {
        static NsApplicationRecord records[64];
        const s32 capacity = (s32)(sizeof(records) / sizeof(records[0]));
        s32 count = 0;
        const Result rc = nsListApplicationRecord(records, capacity,
                                                  (s32)out->count, &count);
        if (R_FAILED(rc) || count < 0 || count > capacity ||
            (size_t)count > CATALOG_MAX_TILES - out->count) {
            out->count = 0;
            return false;
        }
        if (count == 0) {
            return true;
        }
        for (s32 i = 0; i < count; i++) {
            out->ids[out->count++] = records[i].application_id;
        }
    }
}

bool gamesReadLastPlayed(const Catalog* catalog,
                         uint32_t out[CATALOG_MAX_TILES]) {
    if (R_FAILED(pdmqryInitialize())) {
        return false;
    }
    bool any = false;
    for (size_t i = 0; i < catalog->count; i++) {
        PdmPlayStatistics stats = {0};
        out[i] = 0;
        /* The index of a log entry only grows, unlike the clock, which the
         * user can set back. */
        if (R_SUCCEEDED(pdmqryQueryPlayStatisticsByApplicationId(
                catalog->tiles[i].title_id, false, &stats)) &&
            stats.total_launches > 0) {
            out[i] = stats.last_entry_index;
            any = true;
        }
    }
    pdmqryExit();
    return any;
}

static bool readControl(uint64_t title_id, size_t* out_size) {
    u64 size = 0;
    Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage,
                                            title_id, &g_control.data,
                                            sizeof(g_control), &size);
    /* The last argument of the second request selects the data of a Switch 2
     * Edition. */
    for (u8 edition = 0; R_FAILED(rc) && edition < 2; edition++) {
        rc = nsGetApplicationControlData2(NsApplicationControlSource_Storage,
                                          title_id, &g_control.data,
                                          sizeof(g_control), 0, edition, &size,
                                          NULL);
    }
    if (R_FAILED(rc) || size < sizeof(NacpStruct) || size > sizeof(g_control)) {
        return false;
    }
    *out_size = (size_t)size;
    return true;
}

/* Replaces compressed names with the plain layout, whose 16 languages are the
 * first ones of the compressed list. */
static bool expandNames(NacpStruct* nacp) {
    if (nacp->titles_data_format == 0) {
        return true;
    }
    static NacpLanguageEntry names[COMPRESSED_LANGUAGES];
    const size_t size = nacp->lang_data.compressed_data.buffer_size;
    if (nacp->titles_data_format != 1 ||
        size > sizeof(nacp->lang_data.compressed_data.buffer)) {
        return false;
    }
    memset(names, 0, sizeof(names));
    if (stbi_zlib_decode_noheader_buffer(
            (char*)names, (int)sizeof(names),
            (const char*)nacp->lang_data.compressed_data.buffer,
            (int)size) < 0) {
        return false;
    }
    memcpy(nacp->lang_data.lang, names, sizeof(nacp->lang_data.lang));
    nacp->titles_data_format = 0;
    return true;
}

bool gamesReadDetails(uint64_t title_id, GameDetails* out) {
    memset(out, 0, sizeof(*out));
    size_t size = 0;
    if (!g_ready || !readControl(title_id, &size)) {
        return false;
    }
    NacpLanguageEntry* entry = NULL;
    if (expandNames(&g_control.data.nacp) &&
        R_SUCCEEDED(nacpGetLanguageEntry(&g_control.data.nacp, &entry)) &&
        entry) {
        (void)snprintf(out->name, sizeof(out->name), "%.*s",
                       (int)sizeof(entry->name), entry->name);
    }
    out->jpeg = g_control.bytes + sizeof(NacpStruct);
    out->jpeg_size = size - sizeof(NacpStruct);
    return true;
}
