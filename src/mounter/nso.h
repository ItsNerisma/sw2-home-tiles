#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Reads the whole NSO0 file at `path`. On success `*out` owns a malloc'd
 * buffer of `*out_size` bytes and must be freed by the caller. Fails when the
 * file is unreadable, too small, lacks the NSO0 magic, or has a segment range
 * outside the file. */
bool nsoReadFile(const char* path, uint8_t** out, size_t* out_size);
