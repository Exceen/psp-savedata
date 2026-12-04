#ifndef TYPES_H
#define TYPES_H

#include <stdint.h>

#define MAX_SAVES 256
#define GAME_ID_LEN 64
#define TITLE_LEN 128
#define HASH_LEN 65  // SHA256 hex string + null

typedef enum {
    SYNC_ACTION_NONE = 0,
    SYNC_ACTION_UPLOAD,
    SYNC_ACTION_DOWNLOAD,
    SYNC_ACTION_CONFLICT,
    SYNC_ACTION_SKIP
} SyncAction;

typedef struct {
    char game_id[GAME_ID_LEN];
    char title[TITLE_LEN];
    char hash[HASH_LEN];
    uint64_t modified;      // Unix timestamp
    uint32_t size;          // Total size in bytes
    int exists_local;
    int exists_remote;
    SyncAction action;
    int is_file;            // 1 = single file from savedata-sync-files.conf
    int conflict;           // 1 = changed locally AND on the server since the last sync (syncing overwrites one side)
    int record_state;       // 1 = in sync, but the last-sync hash is not stored yet
} SaveEntry;

typedef struct {
    SaveEntry entries[MAX_SAVES];
    int count;
} SaveList;

typedef enum {
    NET_OK = 0,
    NET_ERROR_INIT = -1,
    NET_ERROR_CONNECT = -2,
    NET_ERROR_HTTP = -3,
    NET_ERROR_TIMEOUT = -4,
    NET_ERROR_AUTH = -5
} NetError;

#endif
