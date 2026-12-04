#ifndef NET_H
#define NET_H

#include "types.h"

// Initialize networking (no-op on macOS, kept for API compatibility)
int net_init(void);

// Shutdown networking (no-op on macOS)
void net_shutdown(void);

// Fetch list of saves from server
int net_fetch_saves(SaveList *list);

// Upload a save to the server
int net_upload_save(const char *game_id, const uint8_t *data, uint32_t size, uint64_t modified);

// Download a save from the server
int net_download_save(const char *game_id, uint8_t **data, uint32_t *size);

// Same for single files (server /files endpoints, see savedata-sync-files.conf)
int net_fetch_files(SaveList *list);
int net_upload_file(const char *name, const uint8_t *data, uint32_t size, uint64_t modified);
int net_download_file(const char *name, uint8_t **data, uint32_t *size);

// Same for folders, one ZIP each (server /folders endpoints, entries ending in '/')
int net_fetch_folders(SaveList *list);
int net_upload_folder(const char *name, const uint8_t *zip, uint32_t size, uint64_t modified);
int net_download_folder(const char *name, uint8_t **zip, uint32_t *size);

#endif
