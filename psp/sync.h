#ifndef SYNC_H
#define SYNC_H

#include "types.h"

// Compare local and remote saves, determine sync actions
// Populates combined list with action field set
int sync_compare(SaveList *local, SaveList *remote, SaveList *result);

// Execute a single sync action (upload or download)
int sync_execute(SaveEntry *entry);

// Execute all pending sync actions in list
// Calls progress_callback after each item if not NULL
typedef void (*SyncProgressCallback)(int current, int total, const char *game_id);
int sync_execute_all(SaveList *list, SyncProgressCallback callback);

// Count entries with pending actions
int sync_count_pending(SaveList *list);

#endif
