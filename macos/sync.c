#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "sync.h"
#include "saves.h"
#include "net.h"
#include "files.h"

int sync_compare(SaveList *local, SaveList *remote, SaveList *result) {
    memset(result, 0, sizeof(*result));

    // First, add all local saves
    for (int i = 0; i < local->count && result->count < MAX_SAVES; i++) {
        SaveEntry *entry = &result->entries[result->count];
        memcpy(entry, &local->entries[i], sizeof(SaveEntry));
        entry->exists_local = 1;
        entry->exists_remote = 0;
        // Preserve SKIP action, otherwise set to NONE
        if (entry->action != SYNC_ACTION_SKIP) {
            entry->action = SYNC_ACTION_NONE;
        }
        result->count++;
    }

    // Now check against remote saves
    for (int i = 0; i < remote->count; i++) {
        SaveEntry *remote_entry = &remote->entries[i];
        SaveEntry *local_entry = saves_find(result, remote_entry->game_id);

        if (local_entry) {
            // Exists in both - check if different
            local_entry->exists_remote = 1;

            // Don't modify entries marked as SKIP
            if (local_entry->action == SYNC_ACTION_SKIP) {
                continue;
            }

            if (strcmp(local_entry->hash, remote_entry->hash) != 0) {
                // Different! Check if server changed since our last sync
                uint64_t last_synced = saves_get_sync_mtime(local_entry->game_id);
                if (last_synced > 0 && remote_entry->modified > last_synced) {
                    // Server got a newer save from another device → download.
                    // saves_get_mtime returns the stored sync time unless files changed
                    // after the last sync, so a different value means local changes too.
                    local_entry->conflict = (local_entry->modified != last_synced);
                    local_entry->action = SYNC_ACTION_DOWNLOAD;
                    local_entry->modified = remote_entry->modified;
                } else if (last_synced > 0) {
                    // Server unchanged or older → upload our local changes
                    local_entry->action = SYNC_ACTION_UPLOAD;
                } else {
                    // No sync history, fall back to timestamp comparison
                    if (local_entry->modified > remote_entry->modified) {
                        local_entry->action = SYNC_ACTION_UPLOAD;
                    } else if (remote_entry->modified > local_entry->modified) {
                        local_entry->action = SYNC_ACTION_DOWNLOAD;
                        local_entry->modified = remote_entry->modified;
                    } else {
                        local_entry->action = SYNC_ACTION_UPLOAD;
                    }
                }
            }
            // If hashes match, action stays NONE
        } else {
            // Only on remote - need to download
            if (result->count < MAX_SAVES) {
                SaveEntry *entry = &result->entries[result->count];
                memcpy(entry, remote_entry, sizeof(SaveEntry));
                entry->exists_local = 0;
                entry->exists_remote = 1;
                entry->action = SYNC_ACTION_DOWNLOAD;
                // Prefer local rules title over server's PARAM.SFO title
                const char *rule_title = saves_get_rule_title(remote_entry->game_id);
                if (rule_title) {
                    strncpy(entry->title, rule_title, TITLE_LEN - 1);
                    entry->title[TITLE_LEN - 1] = '\0';
                }
                result->count++;
            }
        }
    }

    // Mark local-only saves for upload (but not SKIP entries)
    for (int i = 0; i < result->count; i++) {
        SaveEntry *entry = &result->entries[i];
        if (entry->exists_local && !entry->exists_remote && entry->action != SYNC_ACTION_SKIP) {
            entry->action = SYNC_ACTION_UPLOAD;
        }
    }

    return 0;
}

static int sync_execute(SaveEntry *entry, int current, int total, SyncProgressCallback callback) {
    int ret;
    uint8_t *buffer = NULL;
    uint32_t size = 0;

    if (entry->action == SYNC_ACTION_NONE || entry->action == SYNC_ACTION_SKIP) {
        return 0;
    }

    if (entry->is_file) {
        return files_sync_entry(entry, current, total, callback);
    }

    if (entry->action == SYNC_ACTION_UPLOAD) {
        // Phase 1: Packing
        if (callback) {
            callback(current, total, entry->game_id, entry->title, "Packing");
        }
        ret = saves_pack(entry->game_id, &buffer, &size);
        if (ret < 0) {
            return -100;  // Pack error
        }

        // Phase 2: Uploading
        if (callback) {
            callback(current, total, entry->game_id, entry->title, "Uploading");
        }
        ret = net_upload_save(entry->game_id, buffer, size, entry->modified);
        free(buffer);

        if (ret == 0) {
            entry->exists_remote = 1;
            entry->action = SYNC_ACTION_NONE;
            saves_write_sync_mtime(entry->game_id, entry->modified);
        }
        return ret;
    }

    if (entry->action == SYNC_ACTION_DOWNLOAD) {
        // Phase 1: Downloading
        if (callback) {
            callback(current, total, entry->game_id, entry->title, "Downloading");
        }
        ret = net_download_save(entry->game_id, &buffer, &size);
        if (ret < 0) {
            return ret;
        }

        // Phase 2: Unpacking
        if (callback) {
            callback(current, total, entry->game_id, entry->title, "Unpacking");
        }
        ret = saves_unpack(entry->game_id, buffer, size);
        free(buffer);

        if (ret == 0) {
            entry->exists_local = 1;
            entry->action = SYNC_ACTION_NONE;
            saves_calc_hash(entry->game_id, entry->hash);

            // Store remote's timestamp so next sync doesn't think local is newer
            saves_write_sync_mtime(entry->game_id, entry->modified);
        }
        return ret;
    }

    return -1;
}

int sync_execute_all(SaveList *list, SyncProgressCallback callback) {
    int errors = 0;
    int success = 0;
    int current = 0;
    int total = sync_count_pending(list);

    for (int i = 0; i < list->count; i++) {
        SaveEntry *entry = &list->entries[i];

        if (entry->action == SYNC_ACTION_NONE || entry->action == SYNC_ACTION_SKIP) continue;

        current++;

        int ret = sync_execute(entry, current, total, callback);

        if (ret < 0 || (ret >= 400 && ret < 600)) {
            fprintf(stderr, "  Error syncing %s: %d\n", entry->game_id, ret);
            errors++;
        } else {
            success++;
        }
    }

    printf("\nSync complete: %d succeeded, %d failed\n", success, errors);

    return errors > 0 ? -errors : 0;
}

int sync_count_pending(SaveList *list) {
    int count = 0;
    for (int i = 0; i < list->count; i++) {
        SyncAction action = list->entries[i].action;
        if (action != SYNC_ACTION_NONE && action != SYNC_ACTION_SKIP) {
            count++;
        }
    }
    return count;
}
