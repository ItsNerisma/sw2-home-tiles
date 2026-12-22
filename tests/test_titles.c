#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "shared/title_files.h"
#include "shared/title_id.h"

static TitleEntryResult parseEntry(const char* line, char* out_path) {
    return titleEntryParseLine(line, strlen(line), out_path);
}

static void testTitleEntryParser(void) {
    char path[NRO_TITLE_PATH_MAX];
    assert(parseEntry("# /switch/apps/commented.nro", path) == TITLE_LINE_SKIP);
    assert(parseEntry("   # indented comment", path) == TITLE_LINE_SKIP);
    assert(parseEntry("", path) == TITLE_LINE_SKIP);
    assert(parseEntry(" \t \r", path) == TITLE_LINE_SKIP);

    assert(parseEntry("/switch/webfile/webfile.nro", path) == TITLE_LINE_OK);
    assert(strcmp(path, "/switch/webfile/webfile.nro") == 0);

    assert(parseEntry("  /switch/apps/App.NRO \t\r", path) == TITLE_LINE_OK);
    assert(strcmp(path, "/switch/apps/App.NRO") == 0);

    assert(parseEntry("/switch/apps/App.nSo", path) == TITLE_LINE_OK);
    assert(strcmp(path, "/switch/apps/App.nSo") == 0);

    assert(parseEntry("/switch/apps/readme.txt", path) ==
           TITLE_LINE_EXTENSION);
    assert(parseEntry("app.nro", path) == TITLE_LINE_RELATIVE);
    assert(parseEntry("/switch/apps/bad\tname.nro", path) == TITLE_LINE_TAB);

    char long_path[NRO_TITLE_PATH_MAX + 32];
    long_path[0] = '/';
    memset(long_path + 1, 'a', NRO_TITLE_PATH_MAX + 16);
    memcpy(long_path + 1 + NRO_TITLE_PATH_MAX + 16, ".nro", 5);
    assert(parseEntry(long_path, path) == TITLE_LINE_TOO_LONG);

    char long_tab[NRO_TITLE_PATH_MAX + 8];
    long_tab[0] = '/';
    memset(long_tab + 1, 'b', sizeof(long_tab) - 6);
    long_tab[2] = '\t';
    memcpy(long_tab + sizeof(long_tab) - 5, ".nro", 5);
    assert(parseEntry(long_tab, path) == TITLE_LINE_TAB);
    printf("[PASS] titles.txt line parser\n");
}

static void testIdsRoundTrip(void) {
    TitleIdRecord record;
    memset(&record, 0, sizeof(record));
    record.title_id = TITLE_ID_FROM_INDEX(2u);
    strcpy(record.path, "/switch/webfile/webfile.nro");
    strcpy(record.name, "Web\tFile\rManager");
    strcpy(record.author, "Author\nName");

    char line[NRO_TITLE_LINE_MAX];
    assert(titleIdRecordFormatLine(&record, line, sizeof(line)));
    assert(strcmp(line,
                  "0400f00000004000\t/switch/webfile/webfile.nro\t"
                  "Web File Manager\tAuthor Name\n") == 0);

    TitleIdRecord parsed;
    const size_t length = strlen(line) - 1u; /* drop LF */
    assert(titleIdRecordParseLine(line, length, &parsed) == TITLE_ID_LINE_OK);
    assert(parsed.title_id == record.title_id);
    assert(strcmp(parsed.path, record.path) == 0);
    assert(strcmp(parsed.name, "Web File Manager") == 0);
    assert(strcmp(parsed.author, "Author Name") == 0);

    /* Empty author is valid for NSO and NRO-without-NACP identities. */
    const char* empty_author =
        "0400f00000006000\t/switch/apps/app.nso\tapp\t";
    assert(titleIdRecordParseLine(empty_author, strlen(empty_author),
                                  &parsed) == TITLE_ID_LINE_OK);
    assert(parsed.title_id == TITLE_ID_FROM_INDEX(3u));
    assert(strcmp(parsed.name, "app") == 0);
    assert(parsed.author[0] == '\0');

    /* Header, comments, blank lines and CRLF are handled. */
    assert(titleIdRecordParseLine("# header", 8u, &parsed) ==
           TITLE_ID_LINE_SKIP);
    assert(titleIdRecordParseLine("", 0u, &parsed) == TITLE_ID_LINE_SKIP);
    const char* crlf =
        "0400f00000006000\t/switch/apps/app.nso\tapp\t\r";
    assert(titleIdRecordParseLine(crlf, strlen(crlf), &parsed) ==
           TITLE_ID_LINE_OK);
    assert(parsed.author[0] == '\0');

    /* Corrupt lines are rejected without touching the output. */
    static const char* const malformed[] = {
        "not a record",
        "0400f0000000400\t/switch/apps/a.nro\tName\tAuthor",
        "zzzzzzzzzzzzzzzz\t/switch/apps/a.nro\tName\tAuthor",
        "0400f00000004000\t/switch/apps/a.nro\tName",
        "0400f00000004000\t/switch/apps/a.nro\tName\tAuthor\textra",
        "0400f00000004000\trelative/a.nro\tName\tAuthor",
        "0400f00000004000\t/switch/apps/a.txt\tName\tAuthor",
    };
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); i++) {
        assert(titleIdRecordParseLine(malformed[i], strlen(malformed[i]),
                                      &parsed) == TITLE_ID_LINE_MALFORMED);
    }
    printf("[PASS] ids.txt round-trip and corrupt lines\n");
}

static void writeText(const char* path, const char* text) {
    FILE* file = fopen(path, "wb");
    assert(file != NULL);
    assert(fwrite(text, 1u, strlen(text), file) == strlen(text));
    fclose(file);
}

static void testIdLookup(const char* dir) {
    char ids_path[512];
    snprintf(ids_path, sizeof(ids_path), "%s/ids.txt", dir);
    writeText(ids_path,
              "# header\n"
              "garbage line\n"
              "0400f00000001000\t/switch/bad-stride.nro\tBad\t\n"
              "0400f00000000000\t/switch/apps/moved.nro\tMoved\tAuthor\r\n"
              "0400f00000004000\t/switch/apps/app.nso\tapp\t\n"
              "0400f00000002000\t/switch/apps/last.nro\tLast\t"
              "Author");

    char path[NRO_TITLE_PATH_MAX];
    assert(titleIdLookupPathInFile(ids_path, TITLE_ID_FROM_INDEX(0u),
                                   path) == TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(path, "/switch/apps/moved.nro") == 0);
    assert(titleIdLookupPathInFile(ids_path, TITLE_ID_FROM_INDEX(2u),
                                   path) == TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(path, "/switch/apps/app.nso") == 0);
    assert(titleIdLookupPathInFile(ids_path, TITLE_ID_FROM_INDEX(1u),
                                   path) == TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(path, "/switch/apps/last.nro") == 0);
    assert(titleIdLookupPathInFile(ids_path, TITLE_ID_FROM_INDEX(5u),
                                   path) == TITLE_ID_LOOKUP_NOT_FOUND);

    char missing[512];
    snprintf(missing, sizeof(missing), "%s/absent.txt", dir);
    assert(titleIdLookupPathInFile(missing, TITLE_ID_FROM_INDEX(0u),
                                   path) == TITLE_ID_LOOKUP_UNREADABLE);
    printf("[PASS] shared stub path lookup\n");
}


static void testReadLineErrors(const char* dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/lines.txt", dir);
    writeText(path, "abcd\nabcde\n");
    FILE* file = fopen(path, "rb");
    assert(file != NULL);
    char line[5];
    size_t length = 0u;
    assert(titleFileReadLine(file, line, sizeof(line), &length) ==
           TITLE_READ_OK);
    assert(length == 4u);
    assert(strcmp(line, "abcd") == 0);
    /* cap - 1 bytes fits; cap bytes is overlong. */
    assert(titleFileReadLine(file, line, sizeof(line), &length) ==
           TITLE_READ_OVERLONG);
    assert(titleFileReadLine(file, line, sizeof(line), &length) ==
           TITLE_READ_EOF);
    fclose(file);

    writeText(path, "");
    file = fopen(path, "rb");
    assert(file != NULL);
    assert(titleFileReadLine(file, line, sizeof(line), &length) ==
           TITLE_READ_EOF);
    fclose(file);

    char directory[512];
    snprintf(directory, sizeof(directory), "%s/read-error-dir", dir);
    assert(mkdir(directory, 0700) == 0);
    file = fopen(directory, "rb");
    assert(file != NULL);
    assert(titleFileReadLine(file, line, sizeof(line), &length) ==
           TITLE_READ_ERROR);
    fclose(file);
    printf("[PASS] line reader cap-1, EOF and read error\n");
}

static void testIdLookupFallback(const char* dir) {
    char ids_path[512];
    char tmp_path[512];
    char missing_path[512];
    snprintf(ids_path, sizeof(ids_path), "%s/fallback-ids.txt", dir);
    snprintf(tmp_path, sizeof(tmp_path), "%s/fallback-ids.txt.tmp", dir);
    snprintf(missing_path, sizeof(missing_path), "%s/absent-fallback.txt",
             dir);
    writeText(ids_path,
              "# header\n"
              "0400f00000000000\t/switch/apps/moved.nro\tMoved\tAuthor\n"
              "0400f00000004000\t/switch/apps/app.nso\tapp\t\n");
    writeText(tmp_path,
              "# header\n"
              "0400f00000000000\t/switch/apps/wrong.nro\tWrong\tAuthor\n"
              "0400f00000002000\t/switch/apps/last.nro\tLast\tAuthor\n");

    char path[NRO_TITLE_PATH_MAX];
    TitleIdLookupTrace trace;
    assert(titleIdLookupPathWithFallback(
               ids_path, tmp_path, TITLE_ID_FROM_INDEX(0u), path, &trace) ==
           TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(path, "/switch/apps/moved.nro") == 0);
    assert(trace.ids_result == TITLE_ID_LOOKUP_FOUND);
    assert(!trace.tmp_read);

    assert(titleIdLookupPathWithFallback(
               ids_path, tmp_path, TITLE_ID_FROM_INDEX(1u), path, &trace) ==
           TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(path, "/switch/apps/last.nro") == 0);
    assert(trace.ids_result == TITLE_ID_LOOKUP_NOT_FOUND);
    assert(trace.tmp_read);
    assert(trace.tmp_result == TITLE_ID_LOOKUP_FOUND);

    assert(titleIdLookupPathWithFallback(
               missing_path, tmp_path, TITLE_ID_FROM_INDEX(1u), path,
               &trace) == TITLE_ID_LOOKUP_FOUND);
    assert(trace.ids_result == TITLE_ID_LOOKUP_UNREADABLE);
    assert(trace.tmp_read);
    assert(trace.tmp_result == TITLE_ID_LOOKUP_FOUND);

    assert(titleIdLookupPathWithFallback(
               ids_path, missing_path, TITLE_ID_FROM_INDEX(5u), path,
               &trace) == TITLE_ID_LOOKUP_NOT_FOUND);
    assert(trace.ids_result == TITLE_ID_LOOKUP_NOT_FOUND);
    assert(trace.tmp_read);
    assert(trace.tmp_result == TITLE_ID_LOOKUP_UNREADABLE);

    assert(titleIdLookupPathWithFallback(
               missing_path, missing_path, TITLE_ID_FROM_INDEX(0u), path,
               &trace) == TITLE_ID_LOOKUP_UNREADABLE);
    assert(trace.ids_result == TITLE_ID_LOOKUP_UNREADABLE);
    assert(trace.tmp_read);
    assert(trace.tmp_result == TITLE_ID_LOOKUP_UNREADABLE);
    printf("[PASS] lookup fallback to ids.txt.tmp on NOT_FOUND\n");
}

int main(void) {
    char directory[] = "/tmp/nro-mounter-titles-XXXXXX";
    assert(mkdtemp(directory) != NULL);
    testTitleEntryParser();
    testIdsRoundTrip();
    testIdLookup(directory);
    testReadLineErrors(directory);
    testIdLookupFallback(directory);
    char command[512];
    snprintf(command, sizeof(command), "rm -rf '%s'", directory);
    assert(system(command) == 0);
    printf("All title file tests passed.\n");
    return 0;
}
