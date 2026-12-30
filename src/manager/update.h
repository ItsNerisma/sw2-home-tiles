#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "manager/http.h"
#include "manager/release.h"

/* Installs a release over the plugin and the companion. The console functions
 * are parameters so that the host tests can replace them. */

typedef struct {
    const char* plugin;    /* The plugin's NSO, which must exist. */
    const char* companion; /* This app's NRO, or NULL to leave it. */
} UpdatePaths;

typedef struct {
    bool (*fetch)(const char* url, uint64_t max_size, HttpSink sink,
                  void* context, char* error, size_t error_cap);
    bool (*restart_plugin)(char* error, size_t error_cap);
    /* Told how many bytes of the files to install have arrived. */
    void (*progress)(void* context, uint64_t done, uint64_t total);
    void* progress_context;
} UpdateConsole;

typedef struct {
    bool plugin_replaced;
    bool companion_replaced;
} UpdateResult;

/* Downloads the files that differ from the release and checks them against
 * their SHA-256. Nothing changes unless they all arrive. Then replaces the
 * plugin and restarts it, and replaces the companion. If the new plugin does
 * not start, puts the previous one back. The replaced plugin is kept as
 * <name>.nso.bak. On failure, error receives a short reason. */
bool updateInstall(const Release* release, const UpdatePaths* paths,
                   const UpdateConsole* console, UpdateResult* result,
                   char* error, size_t error_cap);
