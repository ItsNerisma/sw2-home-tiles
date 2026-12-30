#pragma once

#include <stdbool.h>
#include <stddef.h>

#define PLUGIN_NAME "sw2-home-tiles"

/* Asks kaiHEN to stop the plugin and start the file now on the SD card, then
 * waits for it to be ready. On failure, error receives a short reason. */
bool pluginRestart(char* error, size_t error_cap);
