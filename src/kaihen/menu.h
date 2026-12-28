#pragma once

#include "router.h"

#define TILE_MENU MOUNTER_SD_PREFIX "/hbmenu.nro"
#define TILE_ENABLE_PROXY TILE_PLUGIN_DIR "/enable-proxy.flag"
#define TILE_STAGING TILE_PLUGIN_DIR "/launcher.new"

// Only the plugin main thread changes menu files. Call with the SD mounted.
bool menuActivate(bool* active);
bool menuRestore(void);
