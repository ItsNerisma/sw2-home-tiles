#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "title_id.h"

/* The stub derives its target NRO from its own program id, so every mounted
 * NRO must exist under this directory with the title id as its filename. NSOs
 * are copied into the Program NCA at mount time; they keep the same naming
 * convention so their title ids stay stable across rescans. */
#ifndef NRO_MOUNTER_DIR
#define NRO_MOUNTER_DIR "sdmc:/nro-mounter"
#endif
#define NRO_MOUNTER_DIR_FS "/nro-mounter"
#ifndef NRO_MOUNTER_PATH_CAP
#define NRO_MOUNTER_PATH_CAP 128
#endif

static inline bool nroPathForTitleId(uint64_t title_id, char* out,
                                     size_t cap) {
    char hex[17];
    titleIdFormat(title_id, hex);
    const int written =
        snprintf(out, cap, NRO_MOUNTER_DIR "/%s.nro", hex);
    return written > 0 && (size_t)written < cap;
}

static inline bool nroFileNameEndsWithNro(const char* name) {
    if (!name) {
        return false;
    }
    const size_t len = strlen(name);
    if (len < 4u) {
        return false;
    }
    const char* suffix = name + len - 4u;
    return suffix[0] == '.' &&
           (suffix[1] == 'n' || suffix[1] == 'N') &&
           (suffix[2] == 'r' || suffix[2] == 'R') &&
           (suffix[3] == 'o' || suffix[3] == 'O');
}

/* True when the filename is exactly "<16 hex digits>.nro" (either case). */
static inline bool nroFileNameToTitleId(const char* name, uint64_t* out) {
    if (!name || !out || strlen(name) != 20u ||
        !nroFileNameEndsWithNro(name)) {
        return false;
    }
    return titleIdParse16(name, 16u, out);
}

static inline bool nroFileNameEndsWithNso(const char* name) {
    if (!name) {
        return false;
    }
    const size_t len = strlen(name);
    if (len < 4u) {
        return false;
    }
    const char* suffix = name + len - 4u;
    return suffix[0] == '.' &&
           (suffix[1] == 'n' || suffix[1] == 'N') &&
           (suffix[2] == 's' || suffix[2] == 'S') &&
           (suffix[3] == 'o' || suffix[3] == 'O');
}

/* True when the filename is exactly "<16 hex digits>.nso" (either case). */
static inline bool nsoFileNameToTitleId(const char* name, uint64_t* out) {
    if (!name || !out || strlen(name) != 20u ||
        !nroFileNameEndsWithNso(name)) {
        return false;
    }
    return titleIdParse16(name, 16u, out);
}
