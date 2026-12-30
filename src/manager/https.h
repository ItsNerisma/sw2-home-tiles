#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "manager/http.h"

/* HTTPS through the console's socket and ssl services. One request at a
 * time: they share their buffers. */

bool httpsInitialize(void);
void httpsExit(void);

/* Follows redirects and passes the body of the final "200 OK" to sink. On
 * failure, error receives a short reason. */
bool httpsGet(const char* url, uint64_t max_size, HttpSink sink, void* context,
              char* error, size_t error_cap);
