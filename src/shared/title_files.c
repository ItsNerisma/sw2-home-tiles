#include "title_files.h"

#include "title_id.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static char asciiLower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

TitleReadResult titleFileReadLine(FILE* file, char* out, size_t cap,
                                  size_t* out_len) {
    if (!file || !out || cap == 0u) {
        return TITLE_READ_ERROR;
    }
    size_t length = 0;
    bool saw_any = false;
    bool overlong = false;
    for (;;) {
        const int ch = fgetc(file);
        if (ch == EOF) {
            if (ferror(file)) {
                return TITLE_READ_ERROR;
            }
            break;
        }
        saw_any = true;
        if (ch == '\n') {
            break;
        }
        if (overlong) {
            continue;
        }
        if (length + 1u >= cap) {
            overlong = true;
            continue;
        }
        out[length++] = (char)ch;
    }
    if (!saw_any) {
        return TITLE_READ_EOF;
    }
    if (overlong) {
        return TITLE_READ_OVERLONG;
    }
    if (length > 0u && out[length - 1u] == '\r') {
        length--;
    }
    out[length] = '\0';
    if (out_len) {
        *out_len = length;
    }
    return TITLE_READ_OK;
}

static bool hasExtension(const char* path, const char* ext) {
    if (!path) {
        return false;
    }
    const size_t length = strlen(path);
    if (length < 4u) {
        return false;
    }
    const char* suffix = path + length - 4u;
    return suffix[0] == '.' && asciiLower(suffix[1]) == ext[1] &&
           asciiLower(suffix[2]) == ext[2] &&
           asciiLower(suffix[3]) == ext[3];
}

bool titlePathIsNro(const char* path) {
    return hasExtension(path, ".nro");
}

bool titlePathIsNso(const char* path) {
    return hasExtension(path, ".nso");
}

bool titlePathEquals(const char* left, const char* right) {
    if (!left || !right) {
        return false;
    }
    while (*left != '\0' && *right != '\0') {
        if (asciiLower(*left) != asciiLower(*right)) {
            return false;
        }
        left++;
        right++;
    }
    return *left == *right;
}

bool titlePathStem(const char* path, char out[NRO_TITLE_PATH_MAX]) {
    if (!path || !out) {
        return false;
    }
    const char* base = path;
    const char* slash = strrchr(path, '/');
    if (slash) {
        base = slash + 1;
    }
    size_t length = strlen(base);
    if (length >= 4u && (titlePathIsNro(base) || titlePathIsNso(base))) {
        length -= 4u;
    }
    if (length >= NRO_TITLE_PATH_MAX) {
        length = NRO_TITLE_PATH_MAX - 1u;
    }
    memcpy(out, base, length);
    out[length] = '\0';
    return true;
}

bool titlePathToFs(const char* sd_path, char* out, size_t cap) {
    if (!sd_path || !out || cap == 0u) {
        return false;
    }
    const int written = snprintf(out, cap, "%s%s", NRO_MOUNTER_SD_PREFIX,
                                 sd_path);
    return written > 0 && (size_t)written < cap;
}

void titleIdentitySanitize(char* text) {
    if (!text) {
        return;
    }
    for (; *text != '\0'; text++) {
        if (*text == '\t' || *text == '\r' || *text == '\n') {
            *text = ' ';
        }
    }
}

static bool containsForbidden(const char* text, size_t length,
                              char first, char second) {
    for (size_t i = 0; i < length; i++) {
        const char c = text[i];
        if (c == '\0' || c == '\r' || c == '\n' || c == first ||
            c == second) {
            return true;
        }
    }
    return false;
}

static bool pathFieldValid(const char* path, size_t length) {
    if (length < 4u || length >= NRO_TITLE_PATH_MAX || path[0] != '/') {
        return false;
    }
    return !containsForbidden(path, length, '\t', '\0');
}

TitleEntryResult titleEntryParseLine(const char* line, size_t length,
                                     char out_path[NRO_TITLE_PATH_MAX]) {
    if (!line || !out_path) {
        return TITLE_LINE_CONTROL;
    }
    size_t start = 0u;
    size_t end = length;
    while (start < end && (line[start] == ' ' || line[start] == '\t' ||
                           line[start] == '\r')) {
        start++;
    }
    while (end > start && (line[end - 1u] == ' ' ||
                           line[end - 1u] == '\t' ||
                           line[end - 1u] == '\r')) {
        end--;
    }
    const size_t trimmed = end - start;
    if (trimmed == 0u || line[start] == '#') {
        return TITLE_LINE_SKIP;
    }
    for (size_t i = 0; i < trimmed; i++) {
        if (line[start + i] == '\t') {
            return TITLE_LINE_TAB;
        }
        if (line[start + i] == '\0' || line[start + i] == '\r' ||
            line[start + i] == '\n') {
            return TITLE_LINE_CONTROL;
        }
    }
    if (trimmed >= NRO_TITLE_PATH_MAX) {
        return TITLE_LINE_TOO_LONG;
    }
    if (line[start] != '/') {
        return TITLE_LINE_RELATIVE;
    }
    memcpy(out_path, line + start, trimmed);
    out_path[trimmed] = '\0';
    if (!titlePathIsNro(out_path) && !titlePathIsNso(out_path)) {
        return TITLE_LINE_EXTENSION;
    }
    return TITLE_LINE_OK;
}

TitleIdLineResult titleIdRecordParseLine(const char* line, size_t length,
                                         TitleIdRecord* out) {
    if (!line || !out) {
        return TITLE_ID_LINE_MALFORMED;
    }
    while (length > 0u && line[length - 1u] == '\r') {
        length--;
    }
    if (length == 0u || line[0] == '#') {
        return TITLE_ID_LINE_SKIP;
    }
    const char* end = line + length;
    const char* tab1 = memchr(line, '\t', length);
    if (!tab1) {
        return TITLE_ID_LINE_MALFORMED;
    }
    const char* tab2 = memchr(tab1 + 1, '\t', (size_t)(end - (tab1 + 1)));
    if (!tab2) {
        return TITLE_ID_LINE_MALFORMED;
    }
    const char* tab3 = memchr(tab2 + 1, '\t', (size_t)(end - (tab2 + 1)));
    if (!tab3) {
        return TITLE_ID_LINE_MALFORMED;
    }
    if (memchr(tab3 + 1, '\t', (size_t)(end - (tab3 + 1)))) {
        return TITLE_ID_LINE_MALFORMED;
    }

    memset(out, 0, sizeof(*out));
    const size_t id_length = (size_t)(tab1 - line);
    if (!titleIdParse16(line, id_length, &out->title_id)) {
        return TITLE_ID_LINE_MALFORMED;
    }
    const size_t path_length = (size_t)(tab2 - (tab1 + 1));
    if (!pathFieldValid(tab1 + 1, path_length)) {
        return TITLE_ID_LINE_MALFORMED;
    }
    memcpy(out->path, tab1 + 1, path_length);
    out->path[path_length] = '\0';
    if (!titlePathIsNro(out->path) && !titlePathIsNso(out->path)) {
        return TITLE_ID_LINE_MALFORMED;
    }

    const size_t name_length = (size_t)(tab3 - (tab2 + 1));
    if (name_length >= NRO_TITLE_NAME_MAX ||
        containsForbidden(tab2 + 1, name_length, '\t', '\0')) {
        return TITLE_ID_LINE_MALFORMED;
    }
    memcpy(out->name, tab2 + 1, name_length);
    out->name[name_length] = '\0';

    const size_t author_length = (size_t)(end - (tab3 + 1));
    if (author_length >= NRO_TITLE_AUTHOR_MAX ||
        containsForbidden(tab3 + 1, author_length, '\t', '\0')) {
        return TITLE_ID_LINE_MALFORMED;
    }
    memcpy(out->author, tab3 + 1, author_length);
    out->author[author_length] = '\0';
    return TITLE_ID_LINE_OK;
}

static bool appendText(char* out, size_t cap, size_t* at, const char* text,
                       bool sanitize) {
    for (; *text != '\0'; text++) {
        char c = *text;
        if (sanitize && (c == '\t' || c == '\r' || c == '\n')) {
            c = ' ';
        }
        if (*at + 1u >= cap) {
            return false;
        }
        out[(*at)++] = c;
    }
    out[*at] = '\0';
    return true;
}

bool titleIdRecordFormatLine(const TitleIdRecord* record, char* out,
                             size_t cap) {
    if (!record || !out || cap == 0u) {
        return false;
    }
    char hex[17];
    titleIdFormat(record->title_id, hex);
    size_t at = 0u;
    out[0] = '\0';
    if (!appendText(out, cap, &at, hex, false) ||
        !appendText(out, cap, &at, "\t", false) ||
        !appendText(out, cap, &at, record->path, false) ||
        !appendText(out, cap, &at, "\t", false) ||
        !appendText(out, cap, &at, record->name, true) ||
        !appendText(out, cap, &at, "\t", false) ||
        !appendText(out, cap, &at, record->author, true) ||
        !appendText(out, cap, &at, "\n", false)) {
        return false;
    }
    return true;
}

typedef struct {
    char line[NRO_TITLE_LINE_MAX];
    size_t length;
    bool overlong;
} LookupLine;

static void lookupFeedByte(LookupLine* state, char byte, uint64_t title_id,
                           char* out_path, bool* found) {
    if (*found) {
        return;
    }
    if (byte == '\n') {
        if (!state->overlong) {
            TitleIdRecord record;
            if (titleIdRecordParseLine(state->line, state->length, &record) ==
                    TITLE_ID_LINE_OK &&
                record.title_id == title_id) {
                memcpy(out_path, record.path, sizeof(record.path));
                *found = true;
            }
        }
        state->length = 0u;
        state->overlong = false;
        return;
    }
    if (state->overlong) {
        return;
    }
    if (state->length + 1u >= sizeof(state->line)) {
        state->overlong = true;
        return;
    }
    state->line[state->length++] = byte;
}

TitleIdLookupResult titleIdLookupPathInFile(const char* file_path,
                                            uint64_t title_id,
                                            char out_path[NRO_TITLE_PATH_MAX]) {
    if (!file_path || !out_path) {
        return TITLE_ID_LOOKUP_UNREADABLE;
    }
    const int fd = open(file_path, O_RDONLY);
    if (fd < 0) {
        return TITLE_ID_LOOKUP_UNREADABLE;
    }
    LookupLine state;
    state.length = 0u;
    state.overlong = false;
    bool found = false;
    char chunk[256];
    for (;;) {
        const ssize_t got = read(fd, chunk, sizeof(chunk));
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return TITLE_ID_LOOKUP_UNREADABLE;
        }
        if (got == 0) {
            break;
        }
        for (ssize_t i = 0; i < got && !found; i++) {
            lookupFeedByte(&state, chunk[i], title_id, out_path, &found);
        }
        if (found) {
            break;
        }
    }
    if (!found && !state.overlong && state.length > 0u) {
        TitleIdRecord record;
        if (titleIdRecordParseLine(state.line, state.length, &record) ==
                TITLE_ID_LINE_OK &&
            record.title_id == title_id) {
            memcpy(out_path, record.path, sizeof(record.path));
            found = true;
        }
    }
    close(fd);
    return found ? TITLE_ID_LOOKUP_FOUND : TITLE_ID_LOOKUP_NOT_FOUND;
}

TitleIdLookupResult titleIdLookupPathWithFallback(
    const char* ids_path, const char* tmp_path, uint64_t title_id,
    char out_path[NRO_TITLE_PATH_MAX], TitleIdLookupTrace* trace) {
    if (trace) {
        memset(trace, 0, sizeof(*trace));
        trace->ids_result = TITLE_ID_LOOKUP_UNREADABLE;
        trace->tmp_result = TITLE_ID_LOOKUP_UNREADABLE;
    }
    const TitleIdLookupResult ids_result =
        titleIdLookupPathInFile(ids_path, title_id, out_path);
    if (trace) {
        trace->ids_result = ids_result;
    }
    if (ids_result == TITLE_ID_LOOKUP_FOUND) {
        return TITLE_ID_LOOKUP_FOUND;
    }
    const TitleIdLookupResult tmp_result =
        titleIdLookupPathInFile(tmp_path, title_id, out_path);
    if (trace) {
        trace->tmp_read = true;
        trace->tmp_result = tmp_result;
    }
    if (tmp_result == TITLE_ID_LOOKUP_FOUND) {
        return TITLE_ID_LOOKUP_FOUND;
    }
    if (ids_result == TITLE_ID_LOOKUP_UNREADABLE &&
        tmp_result == TITLE_ID_LOOKUP_UNREADABLE) {
        return TITLE_ID_LOOKUP_UNREADABLE;
    }
    return TITLE_ID_LOOKUP_NOT_FOUND;
}
