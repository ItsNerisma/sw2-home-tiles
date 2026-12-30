#pragma once

#include <stdbool.h>
#include <stdint.h>

/* A GitHub release that holds a plugin and a companion. */

#define RELEASE_TAG_MAX 32u
#define RELEASE_URL_MAX 512u
#define RELEASE_DIGEST_BYTES 32u
#define RELEASE_PLUGIN_ASSET "sw2-home-tiles.nso"
#define RELEASE_COMPANION_ASSET "sw2-tile-manager.nro"

typedef struct {
    char url[RELEASE_URL_MAX];
    uint64_t size;
    uint8_t sha256[RELEASE_DIGEST_BYTES];
} ReleaseAsset;

typedef struct {
    char tag[RELEASE_TAG_MAX];
    ReleaseAsset plugin;
    ReleaseAsset companion;
} Release;

/* Reads the answer of GitHub's releases/latest. Fails without both files, or
 * without the size and SHA-256 of each. */
bool releaseParse(const char* json, Release* out);

/* True when tag is a higher MAJOR.MINOR.PATCH than version. Both may start
 * with a "v". Anything else is not newer. */
bool releaseIsNewer(const char* tag, const char* version);
