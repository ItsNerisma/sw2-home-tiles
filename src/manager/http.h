#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The parts of HTTP/1.1 that a GET from GitHub needs. Uses no console API:
 * https.c provides the connection. */

#define HTTP_HOST_MAX 256u
/* GitHub redirects downloads to signed URLs of about a thousand bytes. */
#define HTTP_URL_MAX 4096u
/* Holds the longest header line, a Location with such a URL. */
#define HTTP_BUFFER_BYTES 8192u

typedef struct {
    char host[HTTP_HOST_MAX];
    const char* path; /* Points into the URL. */
} HttpUrl;

/* Splits an https URL that has a path and no port or user name. */
bool httpParseUrl(const char* url, HttpUrl* out);

typedef struct {
    void* context;
    /* Returns the number of bytes read, 0 at the end of the stream, or -1. */
    int (*read)(void* context, void* buffer, size_t size);
} HttpSource;

typedef struct {
    HttpSource source;
    size_t start;
    size_t end;
    char buffer[HTTP_BUFFER_BYTES];
} HttpReader;

typedef struct {
    int status;
    bool chunked;
    bool has_length;
    uint64_t length;
    char location[HTTP_URL_MAX]; /* Empty without a Location header. */
} HttpResponse;

/* Receives a body in order. Returning false stops the transfer. */
typedef bool (*HttpSink)(void* context, const void* data, size_t size);

void httpReaderInit(HttpReader* reader, HttpSource source);

/* Reads the status line and the headers. */
bool httpReadHead(HttpReader* reader, HttpResponse* out);

/* Passes the whole body to sink. Fails on a truncated body, one longer than
 * max_size, and one whose end only the closing of the connection marks. */
bool httpReadBody(HttpReader* reader, const HttpResponse* head,
                  uint64_t max_size, HttpSink sink, void* context);
