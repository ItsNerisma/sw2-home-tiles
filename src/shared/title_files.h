#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* SD card paths stored in ids.txt are absolute paths without a
 * device prefix, limited to 255 bytes. MOUNTER_SD_PREFIX turns one into a
 * path the C library can open; host tests override it with their fixture root. */
#ifndef MOUNTER_SD_PREFIX
#define MOUNTER_SD_PREFIX "sdmc:"
#endif
/* Homebrew data lives two folders below /switch, where the scan for titles
 * does not look. */
#define MOUNTER_HOME_PATH "/switch/sw2-home-tiles"
#define MOUNTER_CONFIG_PATH MOUNTER_HOME_PATH "/config"
#ifndef MOUNTER_DIR
#define MOUNTER_DIR MOUNTER_SD_PREFIX MOUNTER_CONFIG_PATH
#endif
#define MOUNTER_HIDDEN_DIR MOUNTER_DIR "/hidden"
#define MOUNTER_HIDDEN_LIST_PATH MOUNTER_DIR "/hidden.txt"
/* While this file exists, tiles do not bypass the user selection of HOME. The
 * companion creates and deletes it, and the plugin reads it at each poll. */
#define MOUNTER_ASK_USER_PATH MOUNTER_DIR "/ask-user"
#define MOUNTER_SCAN_DIR MOUNTER_SD_PREFIX "/switch"
#define MOUNTER_IDS_PATH MOUNTER_DIR "/ids.txt"
#define MOUNTER_IDS_TMP_PATH MOUNTER_DIR "/ids.txt.tmp"

#define NRO_TITLE_PATH_MAX 256u   /* including the trailing NUL */
#define NRO_TITLE_NAME_MAX 0x200u /* NACP name field size */
#define NRO_TITLE_AUTHOR_MAX 0x100u
/* Longest valid ids.txt line is 16 + 1 + 255 + 1 + 511 + 1 + 255 + 1 = 1041
 * bytes including the newline. */
#define NRO_TITLE_LINE_MAX 1152u
#define NRO_TITLE_FS_PATH_MAX 512u

typedef struct {
    uint64_t title_id;
    char path[NRO_TITLE_PATH_MAX];
    char name[NRO_TITLE_NAME_MAX];
    char author[NRO_TITLE_AUTHOR_MAX];
} TitleIdRecord;

typedef enum {
    TITLE_ID_LINE_OK = 0,
    TITLE_ID_LINE_SKIP,
    TITLE_ID_LINE_MALFORMED,
} TitleIdLineResult;

typedef enum {
    TITLE_READ_EOF = 0,
    TITLE_READ_OK,
    TITLE_READ_OVERLONG,
    TITLE_READ_ERROR,
} TitleReadResult;

typedef enum {
    TITLE_ID_LOOKUP_FOUND = 0,
    TITLE_ID_LOOKUP_NOT_FOUND,
    TITLE_ID_LOOKUP_UNREADABLE,
} TitleIdLookupResult;

/* Reads one text line (without the trailing LF/CRLF) into out. A line of up
 * to cap - 1 bytes fits; a longer line is consumed up to the next LF and
 * reported as TITLE_READ_OVERLONG. A read error is TITLE_READ_ERROR and is
 * distinct from TITLE_READ_EOF. */
TitleReadResult titleFileReadLine(FILE* file, char* out, size_t cap,
                                  size_t* out_len);

/* Returns the file name listed on one line of hidden.txt, trimmed in place, or
 * NULL for a blank line or a comment. The first line may start with a BOM. */
char* titleHiddenLineName(char* line, size_t length, bool first_line);

/* Parses `<16 hex>\t<path>\t<name>\t<author>` (three tabs exactly). */
TitleIdLineResult titleIdRecordParseLine(const char* line, size_t length,
                                         TitleIdRecord* out);

/* Formats one ids.txt record with tabs/CR/LF in the identity replaced by
 * spaces. Returns false when the output does not fit in cap bytes. */
bool titleIdRecordFormatLine(const TitleIdRecord* record, char* out,
                             size_t cap);

bool titlePathIsNro(const char* path);
bool titlePathIsNso(const char* path);
bool titlePathEquals(const char* left, const char* right);
bool titlePathStem(const char* path, char out[NRO_TITLE_PATH_MAX]);
/* Display name of an NSO: the filename stem, or the parent folder for the
 * generic devkit names homebrew.nso and main.nso. */
bool titlePathNsoName(const char* path, char out[NRO_TITLE_PATH_MAX]);
bool titlePathToFs(const char* sd_path, char* out, size_t cap);
void titleIdentitySanitize(char* text);

/* Finds the path bound to title_id in ids.txt (ignoring comments and corrupt
 * lines). Shared by the NRO host and tests. */
TitleIdLookupResult titleIdLookupPathInFile(const char* file_path,
                                            uint64_t title_id,
                                            char out_path[NRO_TITLE_PATH_MAX]);

typedef struct {
    TitleIdLookupResult ids_result;
    TitleIdLookupResult tmp_result; /* meaningful only when tmp_read */
    bool tmp_read;
} TitleIdLookupTrace;

/* Looks up title_id in ids_path. When ids_path cannot be read or has no record
 * for title_id, tries tmp_path. out_path is written only when the result is
 * TITLE_ID_LOOKUP_FOUND. trace reports the result of each file that was
 * actually read. */
TitleIdLookupResult titleIdLookupPathWithFallback(
    const char* ids_path, const char* tmp_path, uint64_t title_id,
    char out_path[NRO_TITLE_PATH_MAX], TitleIdLookupTrace* trace);
