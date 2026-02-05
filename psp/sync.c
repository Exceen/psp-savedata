#include <string.h>
#include <stdlib.h>
#include <pspdebug.h>

#include "sync.h"
#include "saves.h"
#include "net.h"

int sync_compare(SaveList *local, SaveList *remote, SaveList *result) {
    memset(result, 0, sizeof(*result));

    // First, add all local saves
    for (int i = 0; i < local->count && result->count < MAX_SAVES; i++) {
        SaveEntry *entry = &result->entries[result->count];
        memcpy(entry, &local->entries[i], sizeof(SaveEntry));
        entry->exists_local = 1;
        entry->exists_remote = 0;
        entry->action = SYNC_ACTION_NONE;
        result->count++;
    }

    // Now check against remote saves
    for (int i = 0; i < remote->count; i++) {
        SaveEntry *remote_entry = &remote->entries[i];
        SaveEntry *local_entry = saves_find(result, remote_entry->game_id);

        if (local_entry) {
            // Exists in both - check if different
            local_entry->exists_remote = 1;

            if (strcmp(local_entry->hash, remote_entry->hash) != 0) {
                // Different! Compare timestamps (newest wins)
                if (local_entry->modified > remote_entry->modified) {
                    local_entry->action = SYNC_ACTION_UPLOAD;
                } else if (remote_entry->modified > local_entry->modified) {
                    local_entry->action = SYNC_ACTION_DOWNLOAD;
                    // Update with remote info for display
                    local_entry->modified = remote_entry->modified;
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
                result->count++;
            }
        }
    }

    // Mark local-only saves for upload
    for (int i = 0; i < result->count; i++) {
        SaveEntry *entry = &result->entries[i];
        if (entry->exists_local && !entry->exists_remote) {
            entry->action = SYNC_ACTION_UPLOAD;
        }
    }

    return 0;
}

int sync_execute(SaveEntry *entry) {
    int ret;
    uint8_t *buffer = NULL;
    uint32_t size = 0;

    if (entry->action == SYNC_ACTION_NONE) {
        return 0;
    }

    pspDebugScreenPrintf("Sync: %s\n", entry->game_id);

    if (entry->action == SYNC_ACTION_UPLOAD) {
        pspDebugScreenPrintf("  Packing...\n");
        ret = saves_pack(entry->game_id, &buffer, &size);
        if (ret < 0) {
            pspDebugScreenPrintf("  Pack failed: %d\n", ret);
            return -100;  // Pack error
        }
        pspDebugScreenPrintf("  Packed %lu bytes\n", (unsigned long)size);

        pspDebugScreenPrintf("  Uploading...\n");
        ret = net_upload_save(entry->game_id, buffer, size, entry->modified);
        free(buffer);

        if (ret == 0) {
            pspDebugScreenPrintf("  Upload OK\n");
            entry->exists_remote = 1;
            entry->action = SYNC_ACTION_NONE;
        } else {
            pspDebugScreenPrintf("  Upload ret: %d\n", ret);
        }
        return ret;
    }

    if (entry->action == SYNC_ACTION_DOWNLOAD) {
        pspDebugScreenPrintf("  Downloading...\n");
        ret = net_download_save(entry->game_id, &buffer, &size);
        if (ret < 0) {
            pspDebugScreenPrintf("  Download failed: %d\n", ret);
            return ret;
        }
        pspDebugScreenPrintf("  Downloaded %lu bytes\n", (unsigned long)size);

        pspDebugScreenPrintf("  Unpacking...\n");
        ret = saves_unpack(entry->game_id, buffer, size);
        free(buffer);

        if (ret == 0) {
            pspDebugScreenPrintf("  Unpack OK\n");
            entry->exists_local = 1;
            entry->action = SYNC_ACTION_NONE;
            saves_calc_hash(entry->game_id, entry->hash);
        } else {
            pspDebugScreenPrintf("  Unpack failed: %d\n", ret);
        }
        return ret;
    }

    return -1;
}

// Track failed saves (max 32 failures to display)
#define MAX_FAILURES 32

int sync_execute_all(SaveList *list, SyncProgressCallback callback) {
    int errors = 0;
    int success = 0;
    int current = 0;
    int total = sync_count_pending(list);

    // Track failed game IDs and error codes
    char failed_ids[MAX_FAILURES][GAME_ID_LEN];
    int failed_actions[MAX_FAILURES];
    int failed_codes[MAX_FAILURES];

    pspDebugScreenClear();
    pspDebugScreenSetXY(0, 0);
    pspDebugScreenPrintf("Starting sync of %d saves...\n\n", total);

    for (int i = 0; i < list->count; i++) {
        SaveEntry *entry = &list->entries[i];

        if (entry->action == SYNC_ACTION_NONE) continue;

        current++;

        int action = entry->action;
        int ret = sync_execute(entry);
        if (ret < 0 || (ret >= 400 && ret < 600)) {
            if (errors < MAX_FAILURES) {
                strncpy(failed_ids[errors], entry->game_id, GAME_ID_LEN - 1);
                failed_ids[errors][GAME_ID_LEN - 1] = '\0';
                failed_actions[errors] = action;
                failed_codes[errors] = ret;
            }
            errors++;
        } else {
            success++;
        }
    }

    pspDebugScreenPrintf("\n========================================\n");
    pspDebugScreenPrintf("Sync complete: %d OK, %d failed\n", success, errors);

    if (errors > 0) {
        pspDebugScreenPrintf("\nFailed saves:\n");
        int display_count = errors < MAX_FAILURES ? errors : MAX_FAILURES;
        for (int i = 0; i < display_count; i++) {
            const char *action_str = failed_actions[i] == SYNC_ACTION_UPLOAD ? "UP" : "DL";
            pspDebugScreenPrintf("  [%s] %s (err:%d)\n", action_str, failed_ids[i], failed_codes[i]);
        }
        if (errors > MAX_FAILURES) {
            pspDebugScreenPrintf("  ... and %d more\n", errors - MAX_FAILURES);
        }
    }

    pspDebugScreenPrintf("\nPress any button...\n");

    return errors > 0 ? -errors : 0;
}

int sync_count_pending(SaveList *list) {
    int count = 0;
    for (int i = 0; i < list->count; i++) {
        if (list->entries[i].action != SYNC_ACTION_NONE) {
            count++;
        }
    }
    return count;
}
