#ifndef FILES_H
#define FILES_H

#include "types.h"
#include "saves.h"

#define MAX_FILE_ENTRIES 32
#define MAX_FILE_KEY_LEN 64
#define MAX_FILE_PATH_LEN 256

// Load file sync config from savedata-sync-files.conf
int files_load_config(void);

// Scan configured files and populate list with hashes/metadata
int files_scan_local(SaveList *list, ScanProgressCallback cb);

// Read raw file into buffer (caller must free)
int files_read(const char *key, uint8_t **buffer, uint32_t *size);

// Write buffer to file path
int files_write(const char *key, const uint8_t *buffer, uint32_t size);

#endif
