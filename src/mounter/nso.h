#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    NSO_KIND_UNREADABLE = 0, /* cannot be read yet; retry */
    NSO_KIND_INVALID,        /* not an NSO0 image */
    NSO_KIND_APPLICATION,    /* launched by the system as the tile's main */
    NSO_KIND_SYS,            /* loader child: sent to the loader */
    NSO_KIND_EXCLUDED,       /* the mounter or the loader itself */
} NsoKind;

/* Classifies an NSO from its code: loader children carry the attach magic of
 * the loader handshake. */
NsoKind nsoClassifyFile(const char* path);

/* Reads the whole NSO0 file at `path`. On success `*out` owns a malloc'd
 * buffer of `*out_size` bytes and must be freed by the caller. Fails when the
 * file is unreadable, too small, lacks the NSO0 magic, or has a segment range
 * outside the file. */
bool nsoReadFile(const char* path, uint8_t** out, size_t* out_size);
