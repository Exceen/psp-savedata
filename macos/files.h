#ifndef FILES_H
#define FILES_H

#include "types.h"
#include "sync.h"

// Single-file sync, the macOS side of psp/files.c.
// savedata-sync-files.conf (next to the executable) lists one file per line:
//   key=/path/to/file      (~ is expanded; same keys as on the PSP)
//   key=/path/to/folder/   (trailing '/' or an existing directory: synced as one ZIP via /folders)
// The key is the file's name on the server (/files/<key>).

// Load savedata-sync-files.conf; returns the number of entries (0 if none / no file)
int files_load_config(void);

// 1 if any configured entry is a folder
int files_has_folders(void);

// Scan the configured files (hash, size, PSP-style mtime); missing files are left out
int files_scan_local(SaveList *list);

// Add sync entries for the configured files to result (remote keys not in the config are ignored)
int files_compare(SaveList *local, SaveList *remote, SaveList *result);

// Store the hash of an in-sync entry as its last-sync state
void files_record_state(const SaveEntry *entry);

// Upload or download one file entry (entry->is_file)
int files_sync_entry(SaveEntry *entry, int current, int total, SyncProgressCallback callback);

#endif
