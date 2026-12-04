#ifndef SYNC_H
#define SYNC_H

#include "types.h"

// Last-sync state: key=<hash of the content at the last sync>, one file per list
// (saves / files) in the app directory. Tells which side changed since then.
#define SYNC_STATE_SAVES "savedata-sync-saves.state"
#define SYNC_STATE_FILES "savedata-sync-files.state"

// Load the state file (call before sync_compare)
void sync_state_load(const char *filename);

// Remember the hash a key was synced with (in memory, written by sync_state_save)
void sync_state_set(const char *key, const char *hash);

// Write the loaded state file back
void sync_state_save(void);

// Compare local and remote saves, determine sync actions
// Populates combined list with action field set
int sync_compare(SaveList *local, SaveList *remote, SaveList *result);

// Execute all pending sync actions in list
// Calls progress_callback at each phase if not NULL
// Phase: "Packing", "Uploading", "Downloading", "Unpacking"
typedef void (*SyncProgressCallback)(int current, int total, const char *game_id, const char *title, const char *phase);
int sync_execute_all(SaveList *list, SyncProgressCallback callback);

// Count entries with pending actions
int sync_count_pending(SaveList *list);

#endif
