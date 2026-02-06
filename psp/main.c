#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <psputility.h>
#include <string.h>

#include "config.h"
#include "types.h"
#include "net.h"
#include "saves.h"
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
