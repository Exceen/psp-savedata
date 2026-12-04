#ifndef SYNC_H
#define SYNC_H

#include "types.h"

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

// Store the last-sync hash of entries that are in sync but have none stored yet
void sync_record_state(SaveList *list);

#endif
