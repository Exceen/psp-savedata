#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <psputility.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "types.h"
#include "net.h"
#include "saves.h"
#include "files.h"
#include "sync.h"
#include "ui.h"

PSP_MODULE_INFO("SaveDataSync", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

static int running = 1;

// Static allocation to avoid stack overflow (SaveList is ~60KB each)
static SaveList local_saves;
static SaveList remote_saves;
static SaveList combined_saves;

// Reuse for file sync (never runs simultaneously with save sync)
static SaveList local_files;
static SaveList remote_files;
static SaveList combined_files;
static SaveList remote_folders;

int exit_callback(int arg1, int arg2, void *common) {
    (void)arg1; (void)arg2; (void)common;
    running = 0;
    return 0;
}

int callback_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

int setup_callbacks(void) {
    int thid = sceKernelCreateThread("callback_thread", callback_thread,
                                      0x11, 0xFA0, 0, NULL);
    if (thid >= 0) {
        sceKernelStartThread(thid, 0, NULL);
    }
    return thid;
}

static void progress_callback(int current, int total, const char *game_id, const char *title, const char *phase) {
    ui_show_progress(current, total, game_id, title, phase);
}

static void scan_callback(int current, int total, const char *game_id, const char *title) {
    ui_show_scan_progress(current, total, game_id, title);
}

static int do_sync(void) {
    int ret;

    // Clear static lists
    memset(&local_saves, 0, sizeof(local_saves));
    memset(&remote_saves, 0, sizeof(remote_saves));
    memset(&combined_saves, 0, sizeof(combined_saves));

    ret = saves_scan_local(&local_saves, scan_callback);
    if (ret < 0) {
        ui_error("Failed to scan local saves");
        return ret;
    }

    ui_status("Connecting to server...");

    ret = net_init();
    if (ret < 0) {
        ui_error("Failed to connect to WiFi");
        return ret;
    }

    ui_status("Fetching remote saves...");

    ret = net_fetch_saves(&remote_saves);
    if (ret < 0) {
        ui_error("Failed to fetch saves from server");
        net_shutdown();
        return ret;
    }

    ui_status("Comparing saves...");

    sync_state_load(SYNC_STATE_SAVES);

    ret = sync_compare(&local_saves, &remote_saves, &combined_saves);
    if (ret < 0) {
        ui_error("Failed to compare saves");
        net_shutdown();
        return ret;
    }

    int pending = sync_count_pending(&combined_saves);
    if (pending == 0) {
        ui_clear();
        ui_set_color(COLOR_GREEN);
        ui_print(0, 2, "All saves are in sync!");
        ui_set_color(COLOR_WHITE);
        ui_printf(0, 4, "Local: %d saves", local_saves.count);
        ui_printf(0, 5, "Remote: %d saves", remote_saves.count);

        // Count and list skipped saves
        int skip_count = 0;
        for (int i = 0; i < combined_saves.count; i++) {
            if (combined_saves.entries[i].action == SYNC_ACTION_SKIP) {
                skip_count++;
            }
        }

        if (skip_count > 0) {
            ui_set_color(COLOR_GRAY);
            ui_printf(0, 7, "Skipped: %d", skip_count);
            int row = 8;
            for (int i = 0; i < combined_saves.count && row < 30; i++) {
                SaveEntry *entry = &combined_saves.entries[i];
                if (entry->action == SYNC_ACTION_SKIP) {
                    if (entry->title[0] && strcmp(entry->title, entry->game_id) != 0) {
                        ui_printf(2, row++, "- %s (%s)", entry->game_id, entry->title);
                    } else {
                        ui_printf(2, row++, "- %s", entry->game_id);
                    }
                }
            }
            if (skip_count > 22) {
                ui_printf(2, row, "... and %d more", skip_count - 22);
            }
        }

        ui_set_color(COLOR_WHITE);
        ui_status("Press any button to continue");
        ui_wait_button();
        net_shutdown();
        return 0;
    }

    // Show list and let user confirm
    ret = ui_show_sync_list(&combined_saves);
    if (ret == 0) {
        // User cancelled
        net_shutdown();
        return 0;
    }

    // Execute sync
    ret = sync_execute_all(&combined_saves, progress_callback);

    // sync_execute_all already shows detailed results and "Press any button..."
    // Just wait for input - don't clear the screen!
    ui_wait_button();

    net_shutdown();

    return ret;
}

static int do_file_sync(void) {
    int ret;

    memset(&local_files, 0, sizeof(local_files));
    memset(&remote_files, 0, sizeof(remote_files));
    memset(&combined_files, 0, sizeof(combined_files));

    ret = files_load_config();
    if (ret < 0) {
        ui_error("No file sync config found!\n\nCreate savedata-sync-files.conf with:\n  key=ms0:/path/to/file\n  key=ms0:/path/to/folder/");
        return ret;
    }

    ret = files_scan_local(&local_files, scan_callback);
    if (ret < 0) {
        ui_error("Failed to scan local files");
        return ret;
    }

    ui_status("Connecting to server...");

    ret = net_init();
    if (ret < 0) {
        ui_error("Failed to connect to WiFi");
        return ret;
    }

    ui_status("Fetching remote files...");

    ret = net_fetch_files(&remote_files);
    if (ret < 0) {
        ui_error("Failed to fetch files from server");
        net_shutdown();
        return ret;
    }

    // Folders (entries ending in '/') come from /folders; only asked for if configured,
    // so a server without /folders still works for single files
    if (files_has_folders()) {
        memset(&remote_folders, 0, sizeof(remote_folders));
        ret = net_fetch_folders(&remote_folders);
        if (ret < 0) {
            ui_error("Failed to fetch folders from server");
            net_shutdown();
            return ret;
        }
        for (int i = 0; i < remote_folders.count && remote_files.count < MAX_SAVES; i++) {
            remote_files.entries[remote_files.count++] = remote_folders.entries[i];
        }
    }

    // Keep only keys this PSP has configured; other devices may sync more files,
    // which we have no path for (they would show up as a failing DOWNLOAD)
    int kept = 0;
    for (int i = 0; i < remote_files.count; i++) {
        if (files_is_configured(remote_files.entries[i].game_id)) {
            remote_files.entries[kept++] = remote_files.entries[i];
        }
    }
    remote_files.count = kept;

    ui_status("Comparing files...");

    sync_state_load(SYNC_STATE_FILES);

    ret = sync_compare(&local_files, &remote_files, &combined_files);
    if (ret < 0) {
        ui_error("Failed to compare files");
        net_shutdown();
        return ret;
    }

    int pending = sync_count_pending(&combined_files);
    if (pending == 0) {
        ui_clear();
        ui_set_color(COLOR_GREEN);
        ui_print(0, 2, "All files are in sync!");
        ui_set_color(COLOR_WHITE);
        ui_printf(0, 4, "Local: %d files", local_files.count);
        ui_printf(0, 5, "Remote: %d files", remote_files.count);
        ui_status("Press any button to continue");
        ui_wait_button();
        net_shutdown();
        return 0;
    }

    ret = ui_show_sync_list(&combined_files);
    if (ret == 0) {
        net_shutdown();
        return 0;
    }

    // Execute file sync
    int errors = 0;
    int success = 0;
    int current = 0;
    int total = sync_count_pending(&combined_files);  // rows switched off in the list are not counted

    for (int i = 0; i < combined_files.count; i++) {
        SaveEntry *entry = &combined_files.entries[i];

        if (entry->action == SYNC_ACTION_NONE || entry->action == SYNC_ACTION_SKIP)
            continue;

        current++;

        int is_folder = files_is_folder(entry->game_id);

        if (entry->action == SYNC_ACTION_UPLOAD) {
            uint8_t *buffer = NULL;
            uint32_t size = 0;

            progress_callback(current, total, entry->game_id, entry->title, is_folder ? "Packing" : "Reading");
            ret = files_read(entry->game_id, &buffer, &size);
            if (ret < 0) {
                errors++;
                continue;
            }

            progress_callback(current, total, entry->game_id, entry->title, "Uploading");
            if (is_folder) {
                ret = net_upload_folder(entry->game_id, buffer, size, entry->modified);
            } else {
                ret = net_upload_file(entry->game_id, buffer, size, entry->modified);
            }
            free(buffer);

            if (ret == 0) {
                entry->action = SYNC_ACTION_NONE;
                sync_state_set(entry->game_id, entry->hash);  // server now has our content
                success++;
            } else {
                errors++;
            }
        } else if (entry->action == SYNC_ACTION_DOWNLOAD) {
            uint8_t *buffer = NULL;
            uint32_t size = 0;

            progress_callback(current, total, entry->game_id, entry->title, "Downloading");
            if (is_folder) {
                ret = net_download_folder(entry->game_id, &buffer, &size);
            } else {
                ret = net_download_file(entry->game_id, &buffer, &size);
            }
            if (ret < 0) {
                errors++;
                continue;
            }

            progress_callback(current, total, entry->game_id, entry->title, is_folder ? "Unpacking" : "Writing");
            ret = files_write(entry->game_id, buffer, size);
            free(buffer);

            if (ret == 0) {
                entry->action = SYNC_ACTION_NONE;
                sync_state_set(entry->game_id, entry->remote_hash);  // server's content (see sync.c)
                success++;
            } else {
                errors++;
            }
        }
    }

    sync_state_save();

    // Show results
    ui_clear();
    if (errors == 0) {
        ui_set_color(COLOR_GREEN);
        ui_print(0, 1, "File sync completed successfully!");
        ui_set_color(COLOR_WHITE);
        ui_printf(0, 3, "Synced %d files", success);
    } else {
        ui_set_color(COLOR_YELLOW);
        ui_print(0, 1, "File sync completed with errors");
        ui_set_color(COLOR_WHITE);
        ui_printf(0, 3, "Success: %d   Failed: %d", success, errors);
    }

    ui_status("Press any button to continue");
    ui_wait_button();
    net_shutdown();

    return errors > 0 ? -errors : 0;
}

int main(int argc, char *argv[]) {
    setup_callbacks();

    // Initialize app directory from executable path
    if (argc > 0 && argv[0]) {
        config_init_app_dir(argv[0]);
    }

    ui_init();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    ui_clear();
    ui_print(0, 0, "SaveData Sync v1.0");

    // Load config from memory stick
    if (config_load() < 0) {
        ui_set_color(COLOR_RED);
        ui_print(0, 2, "Config file not found or invalid!");
        ui_set_color(COLOR_WHITE);
        ui_print(0, 4, "Create ms0:/savedata-sync.conf with:");
        ui_print(0, 6, "  host=your-server.com");
        ui_print(0, 7, "  port=42425");
        ui_print(0, 8, "  api_key=your-api-key");
        ui_status("Press any button to exit");
        ui_wait_button();
        sceKernelExitGame();
        return 1;
    }

    ui_printf(0, 2, "Server: %s:%d", g_config.host, g_config.port);

    while (running) {
        MenuOption opt = ui_main_menu();

        switch (opt) {
            case MENU_SYNC:
                do_sync();
                break;

            case MENU_SYNC_FILES:
                do_file_sync();
                break;

            case MENU_SETTINGS:
                ui_clear();
                ui_print(0, 0, "Settings");
                ui_printf(0, 2, "Server: %s", g_config.host);
                ui_printf(0, 3, "Port: %d", g_config.port);
                ui_printf(0, 4, "API Key: %.8s...", g_config.api_key);
                ui_print(0, 6, "Config: ms0:/savedata-sync.conf");
                ui_status("Press any button to go back");
                ui_wait_button();
                break;

            case MENU_EXIT:
                running = 0;
                break;
        }
    }

    sceKernelExitGame();
    return 0;
}
