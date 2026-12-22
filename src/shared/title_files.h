#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* SD card paths stored in titles.txt and ids.txt are absolute paths without a
 * device prefix, limited to 255 bytes. NRO_MOUNTER_SD_PREFIX turns one into a
 * path the C library can open; host tests override it with their fixture root. */
#ifndef NRO_MOUNTER_DIR
#define NRO_MOUNTER_DIR "sdmc:/nro-mounter"
#endif
#ifndef NRO_MOUNTER_SD_PREFIX
#define NRO_MOUNTER_SD_PREFIX "sdmc:"
#endif
#define NRO_MOUNTER_TITLES_PATH NRO_MOUNTER_DIR "/titles.txt"
#define NRO_MOUNTER_IDS_PATH NRO_MOUNTER_DIR "/ids.txt"
#define NRO_MOUNTER_IDS_TMP_PATH NRO_MOUNTER_DIR "/ids.txt.tmp"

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
    TITLE_LINE_OK = 0,
    TITLE_LINE_SKIP,
    TITLE_LINE_RELATIVE,
    TITLE_LINE_TAB,
    TITLE_LINE_TOO_LONG,
    TITLE_LINE_EXTENSION,
    TITLE_LINE_CONTROL,
} TitleEntryResult;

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

/* Parses one titles.txt line: trims spaces, tabs and CR, skips blank and '#'
 * lines, and validates an absolute .nro/.nso path without a tab. */
TitleEntryResult titleEntryParseLine(const char* line, size_t length,
                                     char out_path[NRO_TITLE_PATH_MAX]);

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
bool titlePathToFs(const char* sd_path, char* out, size_t cap);
void titleIdentitySanitize(char* text);

/* Finds the path bound to title_id in ids.txt (ignoring comments and corrupt
 * lines). Shared by the stub and tests. */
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
