#include "manager/updater.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "manager/https.h"

#define LATEST_RELEASE_URL \
    "https://api.github.com/repos/ItsNerisma/sw2-home-tiles/releases/latest"
#define JSON_MAX (256u * 1024u)
#define STACK_BYTES 0x20000u
#define THREAD_PRIORITY 0x2C

static Thread g_thread;
static bool g_running;
static bool g_https;
static atomic_bool g_done;

/* Written by the thread until g_done. */
static char g_json[JSON_MAX];
static size_t g_json_size;
static Release g_release;
static bool g_newer;
static char g_error[160];

static bool keepJson(void* context, const void* data, size_t size) {
    (void)context;
    if (size >= sizeof(g_json) - g_json_size) {
        return false;
    }
    memcpy(g_json + g_json_size, data, size);
    g_json_size += size;
    return true;
}

static void check(void* argument) {
    (void)argument;
    if (httpsGet(LATEST_RELEASE_URL, sizeof(g_json) - 1, keepJson, NULL,
                 g_error, sizeof(g_error))) {
        g_json[g_json_size] = '\0';
        if (releaseParse(g_json, &g_release)) {
            g_newer = releaseIsNewer(g_release.tag, HOME_TILES_VERSION);
        } else {
            (void)snprintf(g_error, sizeof(g_error),
                           "the latest release cannot be read");
        }
    }
    atomic_store(&g_done, true);
}

bool updaterStart(void) {
    g_https = httpsInitialize();
    if (!g_https) {
        return false;
    }
    if (R_FAILED(threadCreate(&g_thread, check, NULL, NULL, STACK_BYTES,
                              THREAD_PRIORITY, -2))) {
        return false;
    }
    g_running = R_SUCCEEDED(threadStart(&g_thread));
    if (!g_running) {
        threadClose(&g_thread);
    }
    return g_running;
}

static void join(void) {
    if (g_running) {
        (void)threadWaitForExit(&g_thread);
        (void)threadClose(&g_thread);
        g_running = false;
    }
}

bool updaterPoll(const Release** newer, const char** error) {
    if (!g_running || !atomic_load(&g_done)) {
        return false;
    }
    join();
    *newer = g_newer ? &g_release : NULL;
    *error = g_error[0] != '\0' ? g_error : NULL;
    return true;
}

void updaterStop(void) {
    join();
    if (g_https) {
        httpsExit();
        g_https = false;
    }
}
