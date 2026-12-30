#define _DEFAULT_SOURCE

#include "manager/update.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#include "shared/sha256.h"
#include "shared/title_files.h"

typedef struct {
    const ReleaseAsset* asset;
    const char* path; /* NULL when there is nothing to install. */
    char staged[NRO_TITLE_FS_PATH_MAX];
    char backup[NRO_TITLE_FS_PATH_MAX];
} FileUpdate;

typedef struct {
    const UpdateConsole* console;
    uint64_t done;
    uint64_t total;
    /* The file being downloaded */
    FILE* file;
    Sha256Ctx hash;
    uint64_t size;
} Download;

static bool commitSd(void) {
#if defined(__SWITCH__)
    return R_SUCCEEDED(fsdevCommitDevice("sdmc"));
#else
    return true;
#endif
}

/* True when the file holds exactly the asset. */
static bool matchesAsset(const char* path, const ReleaseAsset* asset) {
    FILE* file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    static uint8_t chunk[16 * 1024];
    Sha256Ctx hash;
    sha256_init(&hash);
    uint64_t size = 0;
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        sha256_update(&hash, chunk, got);
        size += got;
    }
    const bool complete = !ferror(file);
    fclose(file);
    uint8_t digest[RELEASE_DIGEST_BYTES];
    sha256_final(&hash, digest);
    return complete && size == asset->size &&
           memcmp(digest, asset->sha256, sizeof(digest)) == 0;
}

static bool planFile(FileUpdate* update, const char* path,
                     const ReleaseAsset* asset) {
    update->asset = asset;
    update->path = NULL;
    if (!path || matchesAsset(path, asset)) {
        return true;
    }
    update->path = path;
    const int staged = snprintf(update->staged, sizeof(update->staged),
                                "%s.new", path);
    const int backup = snprintf(update->backup, sizeof(update->backup),
                                "%s.bak", path);
    return staged > 0 && staged < (int)sizeof(update->staged) && backup > 0 &&
           backup < (int)sizeof(update->backup);
}

static void discard(const FileUpdate* update) {
    if (update->path) {
        (void)unlink(update->staged);
    }
}

static bool writeDownload(void* context, const void* data, size_t size) {
    Download* download = context;
    if (fwrite(data, 1, size, download->file) != size) {
        return false;
    }
    sha256_update(&download->hash, data, size);
    download->size += size;
    download->done += size;
    if (download->console->progress) {
        download->console->progress(download->console->progress_context,
                                    download->done, download->total);
    }
    return true;
}

static bool downloadFile(Download* download, const FileUpdate* update,
                         char* error, size_t error_cap) {
    if (!update->path) {
        return true;
    }
    download->file = fopen(update->staged, "wb");
    if (!download->file) {
        (void)snprintf(error, error_cap, "the SD card cannot be written");
        return false;
    }
    sha256_init(&download->hash);
    download->size = 0;
    const bool fetched = download->console->fetch(
        update->asset->url, update->asset->size, writeDownload, download,
        error, error_cap);
    if (fclose(download->file) != 0 && fetched) {
        (void)snprintf(error, error_cap, "the SD card cannot be written");
        return false;
    }
    if (!fetched) {
        return false;
    }
    uint8_t digest[RELEASE_DIGEST_BYTES];
    sha256_final(&download->hash, digest);
    if (download->size != update->asset->size ||
        memcmp(digest, update->asset->sha256, sizeof(digest)) != 0) {
        (void)snprintf(error, error_cap, "a downloaded file is damaged");
        return false;
    }
    return true;
}

/* A rename cannot replace a file on the console: move the old one away
 * first. */
static bool replaceFile(const FileUpdate* update) {
    (void)unlink(update->backup);
    if (rename(update->path, update->backup) != 0) {
        return false;
    }
    if (rename(update->staged, update->path) != 0) {
        (void)rename(update->backup, update->path);
        return false;
    }
    return commitSd();
}

static bool restoreFile(const FileUpdate* update) {
    (void)unlink(update->path);
    return rename(update->backup, update->path) == 0 && commitSd();
}

static bool installPlugin(const FileUpdate* plugin,
                          const UpdateConsole* console, char* error,
                          size_t error_cap) {
    if (!replaceFile(plugin)) {
        (void)snprintf(error, error_cap, "the plugin cannot be replaced");
        return false;
    }
    char reason[128] = "";
    if (console->restart_plugin(reason, sizeof(reason))) {
        return true;
    }
    char ignored[128] = "";
    const bool restored =
        restoreFile(plugin) &&
        console->restart_plugin(ignored, sizeof(ignored));
    (void)snprintf(error, error_cap, "%s. %s", reason,
                   restored ? "The previous plugin is running again."
                            : "Restart the console.");
    return false;
}

bool updateInstall(const Release* release, const UpdatePaths* paths,
                   const UpdateConsole* console, UpdateResult* result,
                   char* error, size_t error_cap) {
    *result = (UpdateResult){false, false};
    /* A plugin installed elsewhere must not get a second copy here. */
    if (access(paths->plugin, F_OK) != 0) {
        (void)snprintf(error, error_cap,
                       "the plugin is not in /kaihen/plugins");
        return false;
    }
    static FileUpdate plugin;
    static FileUpdate companion;
    if (!planFile(&plugin, paths->plugin, &release->plugin) ||
        !planFile(&companion, paths->companion, &release->companion)) {
        (void)snprintf(error, error_cap, "a file path is too long");
        return false;
    }
    static Download download;
    download = (Download){.console = console,
                          .total = (plugin.path ? plugin.asset->size : 0) +
                                   (companion.path ? companion.asset->size : 0)};
    bool ok = downloadFile(&download, &plugin, error, error_cap) &&
              downloadFile(&download, &companion, error, error_cap);
    if (ok && !commitSd()) {
        (void)snprintf(error, error_cap, "the SD card cannot be written");
        ok = false;
    }
    if (ok && plugin.path) {
        ok = installPlugin(&plugin, console, error, error_cap);
        result->plugin_replaced = ok;
    }
    if (ok && companion.path) {
        ok = replaceFile(&companion);
        result->companion_replaced = ok;
        if (ok) {
            (void)unlink(companion.backup);
            (void)commitSd();
        } else {
            (void)snprintf(error, error_cap, "Home Tiles cannot be replaced");
        }
    }
    discard(&plugin);
    discard(&companion);
    return ok;
}
