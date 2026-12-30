#include "manager/release.h"

#include <stdio.h>
#include <string.h>

/* Just enough JSON to find values by key. Release notes are free text, so a
 * search for "tag_name" alone could match inside them. */

static const char* skipSpace(const char* p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

/* p is on the opening quote. Returns what follows the closing one, or NULL. */
static const char* skipString(const char* p) {
    for (p++; *p != '\0'; p++) {
        if (*p == '"') {
            return p + 1;
        }
        if (*p == '\\' && *++p == '\0') {
            break;
        }
    }
    return NULL;
}

/* Returns what follows the value at p, or NULL. */
static const char* skipValue(const char* p) {
    p = skipSpace(p);
    if (*p == '"') {
        return skipString(p);
    }
    if (*p != '{' && *p != '[') {
        const char* end = p + strcspn(p, ",}] \t\r\n");
        return end == p ? NULL : end;
    }
    size_t depth = 0;
    while (*p != '\0') {
        if (*p == '"') {
            p = skipString(p);
            if (!p) {
                return NULL;
            }
            continue;
        }
        if (*p == '{' || *p == '[') {
            depth++;
        } else if ((*p == '}' || *p == ']') && --depth == 0) {
            return p + 1;
        }
        p++;
    }
    return NULL;
}

/* Returns the value of key in the object at p, or NULL. */
static const char* member(const char* p, const char* key) {
    p = skipSpace(p);
    if (*p != '{') {
        return NULL;
    }
    const size_t length = strlen(key);
    for (p = skipSpace(p + 1); *p == '"';) {
        const char* end = skipString(p);
        if (!end) {
            return NULL;
        }
        const bool found = (size_t)(end - p) == length + 2 &&
                           memcmp(p + 1, key, length) == 0;
        p = skipSpace(end);
        if (*p != ':') {
            return NULL;
        }
        p = skipSpace(p + 1);
        if (found) {
            return p;
        }
        p = skipValue(p);
        if (!p) {
            return NULL;
        }
        p = skipSpace(p);
        if (*p == ',') {
            p = skipSpace(p + 1);
        }
    }
    return NULL;
}

/* Copies a string without escapes, which names, tags and URLs never need. */
static bool stringValue(const char* p, char* out, size_t cap) {
    if (!p || *p != '"') {
        return false;
    }
    const size_t length = strcspn(p + 1, "\"\\");
    if (p[1 + length] != '"' || length >= cap) {
        return false;
    }
    memcpy(out, p + 1, length);
    out[length] = '\0';
    return true;
}

static bool sizeValue(const char* p, uint64_t* out) {
    if (!p || *p < '0' || *p > '9') {
        return false;
    }
    uint64_t value = 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        if (value > (UINT64_MAX - 9) / 10) {
            return false;
        }
        value = value * 10 + (uint64_t)(*p - '0');
    }
    *out = value;
    return true;
}

static int hexDigit(char c) {
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                  : -1;
}

/* GitHub writes "sha256:" followed by 64 digits. */
static bool digestValue(const char* p, uint8_t out[RELEASE_DIGEST_BYTES]) {
    char text[80];
    if (!stringValue(p, text, sizeof(text)) ||
        strncmp(text, "sha256:", 7) != 0 ||
        strlen(text + 7) != 2 * RELEASE_DIGEST_BYTES) {
        return false;
    }
    for (size_t i = 0; i < RELEASE_DIGEST_BYTES; i++) {
        const int high = hexDigit(text[7 + 2 * i]);
        const int low = hexDigit(text[8 + 2 * i]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[i] = (uint8_t)(high << 4 | low);
    }
    return true;
}

static bool readAsset(const char* object, ReleaseAsset* out) {
    return stringValue(member(object, "browser_download_url"), out->url,
                       sizeof(out->url)) &&
           sizeValue(member(object, "size"), &out->size) && out->size > 0 &&
           digestValue(member(object, "digest"), out->sha256);
}

bool releaseParse(const char* json, Release* out) {
    memset(out, 0, sizeof(*out));
    if (!stringValue(member(json, "tag_name"), out->tag, sizeof(out->tag))) {
        return false;
    }
    const char* p = member(json, "assets");
    if (!p || *p != '[') {
        return false;
    }
    bool plugin = false;
    bool companion = false;
    for (p = skipSpace(p + 1); *p == '{';) {
        char name[64];
        if (stringValue(member(p, "name"), name, sizeof(name))) {
            if (strcmp(name, RELEASE_PLUGIN_ASSET) == 0) {
                plugin = readAsset(p, &out->plugin);
            } else if (strcmp(name, RELEASE_COMPANION_ASSET) == 0) {
                companion = readAsset(p, &out->companion);
            }
        }
        p = skipValue(p);
        if (!p) {
            return false;
        }
        p = skipSpace(p);
        if (*p == ',') {
            p = skipSpace(p + 1);
        }
    }
    return plugin && companion;
}

static bool parseVersion(const char* text, unsigned out[3]) {
    if (*text == 'v') {
        text++;
    }
    char rest;
    return sscanf(text, "%u.%u.%u%c", &out[0], &out[1], &out[2], &rest) == 3;
}

bool releaseIsNewer(const char* tag, const char* version) {
    unsigned theirs[3];
    unsigned ours[3];
    if (!parseVersion(tag, theirs) || !parseVersion(version, ours)) {
        return false;
    }
    for (size_t i = 0; i < 3; i++) {
        if (theirs[i] != ours[i]) {
            return theirs[i] > ours[i];
        }
    }
    return false;
}
