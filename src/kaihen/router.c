#include "router.h"
#include "shared/title_id.h"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>

static bool regularFile(const char* path) {
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0;
}

static bool visible(uint64_t program_id) {
    char id[17];
    char marker[sizeof(MOUNTER_HIDDEN_DIR) + sizeof(id)];
    titleIdFormat(program_id, id);
    const int n = snprintf(marker, sizeof(marker), "%s/%s", MOUNTER_HIDDEN_DIR, id);
    struct stat info;
    return n > 0 && (size_t)n < sizeof(marker) && stat(marker, &info) != 0 &&
           errno == ENOENT;
}

// Only the two directory levels scanned by Home Tiles can be launch targets.
static bool isTarget(const char* path) {
    const char prefix[] = "/switch/";
    if (strncmp(path, prefix, sizeof(prefix) - 1) != 0 || !titlePathIsNro(path) ||
        strpbrk(path, "\\:\"")) {
        return false;
    }
    const char* name = path + sizeof(prefix) - 1;
    if (*name == '.' || *name == '/') {
        return false;
    }
    const char* slash = strchr(name, '/');
    return !slash || (slash[1] != '.' && !strchr(slash + 1, '/'));
}

static TileAction resolve(uint64_t program_id, char path[NRO_TITLE_FS_PATH_MAX]) {
    char sd_path[NRO_TITLE_PATH_MAX];
    const TitleIdLookupResult found = titleIdLookupPathWithFallback(
        MOUNTER_IDS_PATH, MOUNTER_IDS_TMP_PATH, program_id, sd_path, NULL);
    if (found != TITLE_ID_LOOKUP_FOUND) {
        if (!regularFile(TILE_ORIGINAL_MENU)) {
            return TILE_EXIT;
        }
        memcpy(path, TILE_ORIGINAL_MENU, sizeof(TILE_ORIGINAL_MENU));
        return TILE_LAUNCH_MENU;
    }
    if (!isTarget(sd_path) || !visible(program_id) ||
        !titlePathToFs(sd_path, path, NRO_TITLE_FS_PATH_MAX) || !regularFile(path)) {
        return TILE_EXIT;
    }
    return TILE_LAUNCH_NRO;
}

bool tileRoute(TileRouter* router, const TileRequest* request, TileReply* reply) {
    if (!request->pid || !request->program_id || request->version != TILE_PROTOCOL_VERSION) {
        return false;
    }
    *reply = (TileReply){0};
    if (request->offset == 0) {
        // hbloader loads its default menu again after the target returns or
        // fails to load. A second selection here would loop indefinitely.
        if (router->pid == request->pid) {
            if (router->program_id != request->program_id) {
                return false;
            }
            router->next_offset = 0;
            return true;
        }
        router->pid = request->pid;
        router->program_id = request->program_id;
        router->next_offset = 0;
        router->action = resolve(request->program_id, router->path);
        if (router->action == TILE_EXIT) {
            return true;
        }
    } else if (request->pid != router->pid || request->program_id != router->program_id ||
               request->offset != router->next_offset) {
        return false;
    }

    reply->action = router->action;
    reply->length = (uint32_t)strlen(router->path);
    const size_t remaining = reply->length - request->offset;
    const size_t count = remaining < sizeof(reply->bytes) ? remaining : sizeof(reply->bytes);
    memcpy(reply->bytes, router->path + request->offset, count);
    router->next_offset = remaining > count ? request->offset + (uint32_t)count : 0;
    return true;
}
