#include <string.h>
#include <stdlib.h>

#include "sync.h"
#include "saves.h"
#include "net.h"
#include "ui.h"

int sync_compare(SaveList *local, SaveList *remote, SaveList *result) {
    memset(result, 0, sizeof(*result));

    // First, add all local saves
    for (int i = 0; i < local->count && result->count < MAX_SAVES; i++) {
        SaveEntry *entry = &result->entries[result->count];
        memcpy(entry, &local->entries[i], sizeof(SaveEntry));
        // exists_local comes from the scan: a configured file can be missing on the memory stick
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
                // Different! Compare timestamps (newest wins)
                if (local_entry->modified > remote_entry->modified) {
                    local_entry->action = SYNC_ACTION_UPLOAD;
                } else if (remote_entry->modified > local_entry->modified) {
                    local_entry->action = SYNC_ACTION_DOWNLOAD;
                    // Keep the local timestamp: if the user flips this to UPLOAD in the list,
                    // the upload must send the local time, not the server's
                } else {
                    // Same timestamp but different hash - conflict
                    // Default to upload (local wins on tie)
                    local_entry->action = SYNC_ACTION_UPLOAD;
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
        }
        return ret;
    }

    return -1;
}

// Track failed saves
#define MAX_FAILURES 20

typedef struct {
    char game_id[GAME_ID_LEN];
    int action;
    int error_code;
} FailedSave;

int sync_execute_all(SaveList *list, SyncProgressCallback callback) {
    int errors = 0;
    int success = 0;
    int current = 0;
    int total = sync_count_pending(list);

    FailedSave failed[MAX_FAILURES];

    for (int i = 0; i < list->count; i++) {
        SaveEntry *entry = &list->entries[i];

        if (entry->action == SYNC_ACTION_NONE || entry->action == SYNC_ACTION_SKIP) continue;

        current++;

        int action = entry->action;
        int ret = sync_execute(entry, current, total, callback);

        if (ret < 0 || (ret >= 400 && ret < 600)) {
            if (errors < MAX_FAILURES) {
                strncpy(failed[errors].game_id, entry->game_id, GAME_ID_LEN - 1);
                failed[errors].game_id[GAME_ID_LEN - 1] = '\0';
                failed[errors].action = action;
                failed[errors].error_code = ret;
            }
            errors++;
        } else {
            success++;
        }
    }

    // Show results screen
    ui_clear();

    if (errors == 0) {
        ui_set_color(COLOR_GREEN);
        ui_print(0, 1, "Sync completed successfully!");
        ui_set_color(COLOR_WHITE);
        ui_printf(0, 3, "Synced %d saves", success);
    } else {
        ui_set_color(COLOR_YELLOW);
        ui_print(0, 1, "Sync completed with errors");
        ui_set_color(COLOR_WHITE);
        ui_printf(0, 3, "Success: %d   Failed: %d", success, errors);

        ui_set_color(COLOR_RED);
        ui_print(0, 5, "Failed:");
        ui_set_color(COLOR_WHITE);

        int display_count = errors < MAX_FAILURES ? errors : MAX_FAILURES;
        for (int i = 0; i < display_count && i < 15; i++) {
            const char *action_str = failed[i].action == SYNC_ACTION_UPLOAD ? "UP" : "DL";
            ui_printf(0, 6 + i, "  [%s] %s (err:%d)", action_str, failed[i].game_id, failed[i].error_code);
        }
        if (errors > 15) {
            ui_printf(0, 21, "  ... and %d more", errors - 15);
        }
    }

    ui_status("Press any button to continue");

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
