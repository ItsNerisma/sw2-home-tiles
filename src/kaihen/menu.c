#include "menu.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

static bool commit(void) {
#ifdef __SWITCH__
    return R_SUCCEEDED(fsdevCommitDevice("sdmc"));
#else
    return true;
#endif
}

static bool missing(const char* path) {
    struct stat info;
    return stat(path, &info) != 0 && errno == ENOENT;
}

static bool moveFile(const char* from, const char* to) {
    return missing(to) && rename(from, to) == 0 && commit();
}

static bool hasNroHeader(const char* path) {
    unsigned char header[0x80];
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    const ssize_t n = read(fd, header, sizeof(header));
    struct stat info;
    if (close(fd) != 0 || n != (ssize_t)sizeof(header) ||
        memcmp(header + 0x10, "NRO0", 4) != 0 || stat(path, &info) != 0 ||
        !S_ISREG(info.st_mode)) {
        return false;
    }
    const uint32_t size = header[0x18] | ((uint32_t)header[0x19] << 8) |
                          ((uint32_t)header[0x1a] << 16) | ((uint32_t)header[0x1b] << 24);
    return size >= sizeof(header) && size <= info.st_size;
}

// A user or updater may have replaced hbmenu while we were running. Never
// remove it based on its name, size or the presence of a backup alone.
static bool isLauncher(const char* path) {
    int a = open(TILE_LAUNCHER, O_RDONLY);
    if (a < 0) {
        return false;
    }
    int b = open(path, O_RDONLY);
    if (b < 0) {
        close(a);
        return false;
    }
    static char left[4096], right[4096];
    bool equal = false;
    for (;;) {
        const ssize_t n = read(a, left, sizeof(left));
        if (n < 0 || read(b, right, sizeof(right)) != n || memcmp(left, right, (size_t)n)) {
            break;
        }
        if (n == 0) {
            equal = true;
            break;
        }
    }
    const int first = close(a);
    return close(b) == 0 && first == 0 && equal;
}

static bool stageLauncher(void) {
    if (!missing(TILE_STAGING)) {
        return isLauncher(TILE_STAGING);
    }
    int src = open(TILE_LAUNCHER, O_RDONLY);
    if (src < 0) {
        return false;
    }
    int dst = open(TILE_STAGING, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (dst < 0) {
        close(src);
        return false;
    }
    static char buffer[8192];
    ssize_t n;
    while ((n = read(src, buffer, sizeof(buffer))) > 0) {
        if (write(dst, buffer, (size_t)n) != n) {
            break;
        }
    }
    bool ok = n == 0 && fsync(dst) == 0;
    if (close(dst) != 0) {
        ok = false;
    }
    if (close(src) != 0 || !ok || !commit() || !isLauncher(TILE_STAGING)) {
        unlink(TILE_STAGING);
        return false;
    }
    return true;
}

bool menuRestore(void) {
    if (missing(TILE_ORIGINAL_MENU)) {
        return true;
    }
    if (!hasNroHeader(TILE_ORIGINAL_MENU)) {
        return false;
    }
    if (!missing(TILE_MENU)) {
        if (!hasNroHeader(TILE_LAUNCHER) || !isLauncher(TILE_MENU) ||
            !moveFile(TILE_MENU, TILE_STAGING)) {
            return false;
        }
    }
    if (!moveFile(TILE_ORIGINAL_MENU, TILE_MENU)) {
        if (missing(TILE_MENU) && isLauncher(TILE_STAGING)) {
            (void)moveFile(TILE_STAGING, TILE_MENU);
        }
        return false;
    }
    return missing(TILE_STAGING) || (isLauncher(TILE_STAGING) &&
           unlink(TILE_STAGING) == 0 && commit());
}

bool menuActivate(bool* active) {
    *active = false;
    struct stat flag;
    if (stat(TILE_ENABLE_PROXY, &flag) != 0) {
        if (errno != ENOENT) {
            return false;
        }
        // The user can disable a previously active proxy after a forced stop.
        if (!missing(TILE_ORIGINAL_MENU) && isLauncher(TILE_MENU)) {
            return menuRestore();
        }
        return true;
    }
    if (!S_ISREG(flag.st_mode) || !hasNroHeader(TILE_LAUNCHER)) {
        return false;
    }
    // Recover a completed activation or the gap between the two renames.
    if (!missing(TILE_ORIGINAL_MENU)) {
        if (!missing(TILE_MENU)) {
            *active = hasNroHeader(TILE_ORIGINAL_MENU) && isLauncher(TILE_MENU);
            return *active;
        }
        if (!menuRestore()) {
            return false;
        }
    }
    if (!hasNroHeader(TILE_MENU) || isLauncher(TILE_MENU) || !stageLauncher()) {
        return false;
    }
    if (!moveFile(TILE_MENU, TILE_ORIGINAL_MENU) || !moveFile(TILE_STAGING, TILE_MENU)) {
        (void)menuRestore();
        return false;
    }
    *active = true;
    return true;
}
