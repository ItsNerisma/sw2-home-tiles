#define _DEFAULT_SOURCE

#include "manager/http.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

bool httpParseUrl(const char* url, HttpUrl* out) {
    static const char scheme[] = "https://";
    if (strncmp(url, scheme, sizeof(scheme) - 1) != 0) {
        return false;
    }
    const char* host = url + sizeof(scheme) - 1;
    const size_t length = strcspn(host, "/:@?# ");
    if (length == 0 || length >= sizeof(out->host) || host[length] != '/') {
        return false;
    }
    /* A line break would add headers to the request. */
    if (strpbrk(host + length, "\r\n ")) {
        return false;
    }
    memcpy(out->host, host, length);
    out->host[length] = '\0';
    out->path = host + length;
    return true;
}

void httpReaderInit(HttpReader* reader, HttpSource source) {
    reader->source = source;
    reader->start = 0;
    reader->end = 0;
}

/* Appends what the source has to the buffer. */
static bool fill(HttpReader* reader) {
    if (reader->start > 0) {
        memmove(reader->buffer, reader->buffer + reader->start,
                reader->end - reader->start);
        reader->end -= reader->start;
        reader->start = 0;
    }
    const size_t room = sizeof(reader->buffer) - reader->end;
    if (room == 0) {
        return false;
    }
    const int got = reader->source.read(reader->source.context,
                                        reader->buffer + reader->end, room);
    if (got <= 0 || (size_t)got > room) {
        return false;
    }
    reader->end += (size_t)got;
    return true;
}

/* Returns the next line without its line break, or NULL. The line is valid
 * until the next read. */
static char* readLine(HttpReader* reader) {
    for (;;) {
        char* line = reader->buffer + reader->start;
        char* end = memchr(line, '\n', reader->end - reader->start);
        if (end) {
            reader->start = (size_t)(end - reader->buffer) + 1;
            if (end > line && end[-1] == '\r') {
                end--;
            }
            *end = '\0';
            return line;
        }
        if (!fill(reader)) {
            return NULL;
        }
    }
}

/* Parses digits of the given base up to the first other character. */
static bool parseNumber(const char* text, unsigned base, uint64_t* out,
                        const char** end) {
    uint64_t value = 0;
    const char* cursor = text;
    for (;; cursor++) {
        const int c = tolower((unsigned char)*cursor);
        unsigned digit;
        if (isdigit(c)) {
            digit = (unsigned)(c - '0');
        } else if (base == 16 && c >= 'a' && c <= 'f') {
            digit = (unsigned)(c - 'a') + 10;
        } else {
            break;
        }
        if (value > (UINT64_MAX - digit) / base) {
            return false;
        }
        value = value * base + digit;
    }
    *out = value;
    *end = cursor;
    return cursor != text;
}

/* Returns the trimmed value if the line is the named header, or NULL. */
static const char* headerValue(char* line, const char* name) {
    const size_t length = strlen(name);
    if (strncasecmp(line, name, length) != 0 || line[length] != ':') {
        return NULL;
    }
    char* value = line + length + 1;
    while (*value == ' ' || *value == '\t') {
        value++;
    }
    size_t end = strlen(value);
    while (end > 0 && (value[end - 1] == ' ' || value[end - 1] == '\t')) {
        value[--end] = '\0';
    }
    return value;
}

bool httpReadHead(HttpReader* reader, HttpResponse* out) {
    memset(out, 0, sizeof(*out));
    const char* line = readLine(reader);
    if (!line || strncmp(line, "HTTP/1.", 7) != 0 || line[7] == '\0' ||
        line[8] != ' ') {
        return false;
    }
    uint64_t status = 0;
    const char* end = NULL;
    if (!parseNumber(line + 9, 10, &status, &end) || status > 999) {
        return false;
    }
    out->status = (int)status;
    for (;;) {
        char* header = readLine(reader);
        if (!header) {
            return false;
        }
        if (header[0] == '\0') {
            return true;
        }
        const char* value;
        if ((value = headerValue(header, "Content-Length"))) {
            if (!parseNumber(value, 10, &out->length, &end) || *end != '\0') {
                return false;
            }
            out->has_length = true;
        } else if ((value = headerValue(header, "Transfer-Encoding"))) {
            if (strcasecmp(value, "chunked") != 0) {
                return false;
            }
            out->chunked = true;
        } else if ((value = headerValue(header, "Location"))) {
            if (strlen(value) >= sizeof(out->location)) {
                return false;
            }
            strcpy(out->location, value);
        }
    }
}

static bool copyBytes(HttpReader* reader, uint64_t count, HttpSink sink,
                      void* context) {
    while (count > 0) {
        if (reader->start == reader->end && !fill(reader)) {
            return false;
        }
        size_t available = reader->end - reader->start;
        if (available > count) {
            available = (size_t)count;
        }
        if (!sink(context, reader->buffer + reader->start, available)) {
            return false;
        }
        reader->start += available;
        count -= available;
    }
    return true;
}

static bool readChunks(HttpReader* reader, uint64_t max_size, HttpSink sink,
                       void* context) {
    uint64_t total = 0;
    for (;;) {
        const char* line = readLine(reader);
        uint64_t size = 0;
        const char* end = NULL;
        if (!line || !parseNumber(line, 16, &size, &end) ||
            (*end != '\0' && *end != ';') || size > max_size - total) {
            return false;
        }
        if (size == 0) {
            break;
        }
        total += size;
        if (!copyBytes(reader, size, sink, context)) {
            return false;
        }
        line = readLine(reader);
        if (!line || line[0] != '\0') {
            return false;
        }
    }
    /* Trailers end with an empty line. */
    const char* line;
    do {
        line = readLine(reader);
    } while (line && line[0] != '\0');
    return line != NULL;
}

bool httpReadBody(HttpReader* reader, const HttpResponse* head,
                  uint64_t max_size, HttpSink sink, void* context) {
    if (head->chunked) {
        return readChunks(reader, max_size, sink, context);
    }
    return head->has_length && head->length <= max_size &&
           copyBytes(reader, head->length, sink, context);
}
