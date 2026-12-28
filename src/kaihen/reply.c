#include "router.h"

#include <string.h>

bool tileAppendReply(const TileReply* reply, uint32_t offset, char* path,
                     size_t capacity, uint32_t* next_offset) {
    if ((reply->action != TILE_LAUNCH_NRO && reply->action != TILE_LAUNCH_MENU) ||
        reply->length >= capacity || offset >= reply->length) {
        return false;
    }
    const size_t remaining = reply->length - offset;
    const size_t count = remaining < sizeof(reply->bytes) ? remaining : sizeof(reply->bytes);
    if (memchr(reply->bytes, '\0', count)) {
        return false;
    }
    memcpy(path + offset, reply->bytes, count);
    *next_offset = offset + (uint32_t)count;
    path[*next_offset] = '\0';
    return true;
}

bool tileRequestLaunch(TileExchange exchange, void* context, TileRequest request,
                       TileLaunch* launch) {
    *launch = (TileLaunch){0};
    uint32_t length = 0;
    request.offset = 0;
    do {
        TileReply reply = {0};
        if (!exchange(context, &request, &reply)) {
            return false;
        }
        if (!request.offset) {
            if (reply.action == TILE_EXIT) {
                return reply.length == 0;
            }
            length = reply.length;
            launch->action = (TileAction)reply.action;
        } else if (reply.action != launch->action || reply.length != length) {
            return false;
        }
        if (!tileAppendReply(&reply, request.offset, launch->path,
                             sizeof(launch->path), &request.offset)) {
            return false;
        }
    } while (request.offset < length);

    const char* path = launch->path;
    if (launch->action == TILE_LAUNCH_MENU) {
        if (strcmp(path, TILE_ORIGINAL_MENU) != 0) {
            return false;
        }
    } else if (strncmp(path, MOUNTER_SCAN_DIR "/", sizeof(MOUNTER_SCAN_DIR)) != 0 ||
               strpbrk(path, "\"\\\r\n\t") || strstr(path, "/../")) {
        return false;
    }
    const int n = snprintf(launch->argv, sizeof(launch->argv), "\"%s\"", path);
    return n > 0 && (size_t)n < sizeof(launch->argv);
}
