#ifndef FILES_H
#define FILES_H

#include "types.h"
#include "saves.h"

#define MAX_FILE_ENTRIES 32
#define MAX_FILE_KEY_LEN 64
#define MAX_FILE_PATH_LEN 256

// Load file sync config from savedata-sync-files.conf
// key=ms0:/path/to/file  or  key=ms0:/path/to/folder/  (a folder is synced as one ZIP)
int files_load_config(void);

// Scan configured files and populate list with hashes/metadata
int files_scan_local(SaveList *list, ScanProgressCallback cb);

// 1 if the key is in savedata-sync-files.conf
int files_is_configured(const char *key);

// 1 if the key is a folder (synced via /folders as one ZIP)
int files_is_folder(const char *key);

// 1 if any configured entry is a folder
int files_has_folders(void);

// Read raw file into buffer, or pack a folder into a ZIP (caller must free)
int files_read(const char *key, uint8_t **buffer, uint32_t *size);

// Write buffer to file path, or unpack a folder ZIP (files not in the ZIP are kept)
int files_write(const char *key, const uint8_t *buffer, uint32_t size);

#endif
