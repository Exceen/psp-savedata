#ifndef SAVES_H
#define SAVES_H

#include <time.h>

#include "types.h"

// Callback for scan progress: current index, total count, game_id, title (may be empty)
typedef void (*ScanProgressCallback)(int current, int total, const char *game_id, const char *title);

// Scan local SAVEDATA directory and populate list
int saves_scan_local(SaveList *list, ScanProgressCallback callback);

// Get save entry by game_id, returns NULL if not found
SaveEntry* saves_find(SaveList *list, const char *game_id);

// Calculate hash for a local save directory
int saves_calc_hash(const char *game_id, char *hash_out);

// Pack save directory into ZIP buffer (caller must free)
int saves_pack(const char *game_id, uint8_t **buffer, uint32_t *size);

// Unpack ZIP buffer to save directory
int saves_unpack(const char *game_id, const uint8_t *buffer, uint32_t size);

// Get modification time of save (newest file in directory)
uint64_t saves_get_mtime(const char *game_id);

// Store the remote's PSP timestamp after a successful download
void saves_write_sync_mtime(const char *game_id, uint64_t psp_mtime, const char *hash);

// Hash of the content at the last sync ("" if unknown, e.g. markers of older versions)
void saves_get_sync_hash(const char *game_id, char *hash_out);

// Look up title from sync rules, returns NULL if not found
const char* saves_get_rule_title(const char *game_id);

// Get the stored server timestamp from last sync (0 if none)
uint64_t saves_get_sync_mtime(const char *game_id);

// SHA256 (hex) of a single file's raw content
int saves_hash_file(const char *path, char *hash_out);

// SHA256 (hex) over each path + its content (root/path), in the given order (folder sync)
int saves_hash_paths(const char *root, char **paths, int count, char *hash_out);

// Convert Unix timestamp to the PSP-style timestamp used by the server
uint64_t unix_to_psp_timestamp(time_t unix_time);

#endif
