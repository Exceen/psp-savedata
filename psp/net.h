#ifndef NET_H
#define NET_H

#include "types.h"

// Let user select WiFi connection, returns connection index or 0 if cancelled
int net_select_connection(void);

// Initialize networking and connect to WiFi
int net_init(void);

// Shutdown networking
void net_shutdown(void);

// Check if connected to WiFi
int net_is_connected(void);

// HTTP operations
// Returns HTTP status code or negative NetError

// GET /saves - fetch list of saves from server
int net_fetch_saves(SaveList *list);

// GET /saves/<game_id> - download save to buffer
// buffer must be freed by caller
int net_download_save(const char *game_id, uint8_t **buffer, uint32_t *size);

// PUT /saves/<game_id> - upload save from buffer
int net_upload_save(const char *game_id, const uint8_t *buffer, uint32_t size, uint64_t modified);

// DELETE /saves/<game_id> - delete save from server
int net_delete_save(const char *game_id);

// File sync operations (raw files, not ZIPs)

// GET /files - fetch list of files from server
int net_fetch_files(SaveList *list);

// GET /files/<name> - download raw file to buffer (caller must free)
int net_download_file(const char *name, uint8_t **buffer, uint32_t *size);

// PUT /files/<name> - upload raw file from buffer
int net_upload_file(const char *name, const uint8_t *data, uint32_t size, uint64_t modified);

// Folder sync operations (one ZIP per folder from savedata-sync-files.conf)

// GET /folders - fetch list of folders from server
int net_fetch_folders(SaveList *list);

// GET /folders/<name> - download folder ZIP to buffer (caller must free)
int net_download_folder(const char *name, uint8_t **buffer, uint32_t *size);

// PUT /folders/<name> - upload folder ZIP
int net_upload_folder(const char *name, const uint8_t *zip, uint32_t size, uint64_t modified);

#endif
