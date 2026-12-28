#pragma once

#include "shared/title_files.h"

#define TILE_PLUGIN_NAME "sw2-home-tiles"
#define TILE_PLUGIN_DIR MOUNTER_SD_PREFIX "/kaihen/plugins/" TILE_PLUGIN_NAME
#define TILE_ORIGINAL_MENU TILE_PLUGIN_DIR "/hbmenu-original.nro"
#define TILE_LAUNCHER TILE_PLUGIN_DIR "/sw2-tile-launcher.nro"
#define TILE_ROUTE_COMMAND 1u
#define TILE_PROTOCOL_VERSION 1u

typedef enum {
    TILE_EXIT = 0,
    TILE_LAUNCH_NRO,
    TILE_LAUNCH_MENU,
} TileAction;

typedef struct {
    uint64_t program_id;
    uint64_t pid;
    uint32_t version;
    uint32_t offset;
} TileRequest;

// CMIF scalar replies are limited to 64 bytes. Length excludes the NUL.
typedef struct {
    uint32_t action;
    uint32_t length;
    char bytes[56];
} TileReply;

_Static_assert(sizeof(TileRequest) == 24, "tile request ABI");
_Static_assert(sizeof(TileReply) == 64, "tile reply ABI");

typedef struct {
    uint64_t program_id;
    uint64_t pid;
    TileAction action;
    uint32_t next_offset;
    char path[NRO_TITLE_FS_PATH_MAX];
} TileRouter;

// One application runs at a time. Only the plugin's IPC worker owns this state.
bool tileRoute(TileRouter* router, const TileRequest* request, TileReply* reply);
typedef struct {
    TileAction action;
    char path[NRO_TITLE_FS_PATH_MAX];
    char argv[NRO_TITLE_FS_PATH_MAX + 2];
} TileLaunch;

typedef bool (*TileExchange)(void* context, const TileRequest* request, TileReply* reply);

bool tileRequestLaunch(TileExchange exchange, void* context, TileRequest request,
                       TileLaunch* launch);
bool tileAppendReply(const TileReply* reply, uint32_t offset, char* path,
                     size_t capacity, uint32_t* next_offset);
