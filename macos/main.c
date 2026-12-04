#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "types.h"
#include "config.h"
#include "saves.h"
#include "sync.h"
#include "net.h"
#include "files.h"

// ANSI color codes
#define COLOR_RESET   "\033[0m"
#define COLOR_RED     "\033[31m"
#define COLOR_GREEN   "\033[32m"
#define COLOR_YELLOW  "\033[33m"
#define COLOR_CYAN    "\033[36m"
#define COLOR_GRAY    "\033[90m"

static SaveList local_saves;
static SaveList remote_saves;
static SaveList combined_saves;
static SaveList local_files;
static SaveList remote_files;
static SaveList remote_folders;

static void clear_line(void) {
    printf("\r\033[K");
}

static void scan_progress(int current, int total, const char *game_id, const char *title) {
    (void)title;  // Not displayed during scan
    // Calculate width for padding
    int width = 1;
    int tmp = total;
    while (tmp >= 10) { width++; tmp /= 10; }

    clear_line();
    printf("%sScanning local saves...%s [%*d / %d] %s",
           COLOR_CYAN, COLOR_RESET, width, current, total, game_id);
    fflush(stdout);
}

static void sync_progress(int current, int total, const char *game_id, const char *title, const char *phase) {
    int width = 1;
    int tmp = total;
    while (tmp >= 10) { width++; tmp /= 10; }

    clear_line();
    printf("[%*d / %d] %s: %s - %s", width, current, total, phase, game_id,
           (title && strcmp(title, game_id) != 0) ? title : "");
    fflush(stdout);
}

static void print_usage(const char *progname) {
    printf("Usage: %s [options]\n", progname);
    printf("\nOptions:\n");
    printf("  -h, --help     Show this help\n");
    printf("  -y, --yes      Don't ask for confirmation\n");
    printf("  -n, --dry-run  Show what would be synced without doing it\n");
    printf("  -c <file>      Use specified config file\n");
    printf("\nConfig file (savedata-sync.conf) should contain:\n");
    printf("  host=<server hostname or IP>\n");
    printf("  port=<server port>\n");
    printf("  api_key=<your API key>\n");
    printf("  savedata_path=<path to PPSSPP SAVEDATA>\n");
    printf("\nOptional savedata-sync-files.conf syncs single files and folders (same keys as on the PSP):\n");
    printf("  <key>=<path to file>\n");
    printf("  <key>=<path to folder>/   (synced as one ZIP)\n");
}

int main(int argc, char *argv[]) {
    int auto_yes = 0;
    int dry_run = 0;

    // Parse arguments
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-y") == 0 || strcmp(argv[i], "--yes") == 0) {
            auto_yes = 1;
        } else if (strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "--dry-run") == 0) {
            dry_run = 1;
        }
    }

    // Initialize app directory
    config_init_app_dir(argv[0]);

    // Load config
    if (config_load() != 0) {
        fprintf(stderr, "%sError:%s Could not load config file.\n", COLOR_RED, COLOR_RESET);
        fprintf(stderr, "Please create savedata-sync.conf with:\n");
        fprintf(stderr, "  host=<server>\n");
        fprintf(stderr, "  port=<port>\n");
        fprintf(stderr, "  api_key=<key>\n");
        return 1;
    }

    printf("%sSaveData Sync%s for PPSSPP\n\n", COLOR_CYAN, COLOR_RESET);
    printf("Save path: %s\n\n", g_savedata_path);

    // Initialize networking
    net_init();

    // Scan local saves
    memset(&local_saves, 0, sizeof(local_saves));
    saves_scan_local(&local_saves, scan_progress);
    clear_line();
    printf("Found %d local saves\n", local_saves.count);

    // Fetch remote saves
    printf("Fetching remote saves...");
    fflush(stdout);
    memset(&remote_saves, 0, sizeof(remote_saves));
    int ret = net_fetch_saves(&remote_saves);
    clear_line();
    if (ret != 0) {
        fprintf(stderr, "%sError:%s Could not fetch remote saves (code: %d)\n", COLOR_RED, COLOR_RESET, ret);
        net_shutdown();
        return 1;
    }
    printf("Found %d remote saves\n", remote_saves.count);

    // Compare
    printf("Comparing...\n");
    memset(&combined_saves, 0, sizeof(combined_saves));
    sync_compare(&local_saves, &remote_saves, &combined_saves);

    // Single files from savedata-sync-files.conf (optional)
    int file_count = files_load_config();
    if (file_count > 0) {
        files_scan_local(&local_files);
        memset(&remote_files, 0, sizeof(remote_files));
        ret = net_fetch_files(&remote_files);
        // Folders (entries ending in '/') come from /folders; only asked for if configured,
        // so a server without /folders still works for single files
        if (ret == 0 && files_has_folders()) {
            ret = net_fetch_folders(&remote_folders);
            for (int i = 0; ret == 0 && i < remote_folders.count && remote_files.count < MAX_SAVES; i++) {
                remote_files.entries[remote_files.count++] = remote_folders.entries[i];
            }
        }
        if (ret != 0) {
            fprintf(stderr, "%sWarning:%s Could not fetch remote files (code: %d), skipping file sync\n",
                    COLOR_YELLOW, COLOR_RESET, ret);
        } else {
            printf("Files: %d configured, %d local\n", file_count, local_files.count);
            files_compare(&local_files, &remote_files, &combined_saves);
        }
    }

    // Items already in sync: store their hash, so later changes can be told apart
    if (!dry_run) sync_record_state(&combined_saves);

    int pending = sync_count_pending(&combined_saves);
    int skip_count = 0;
    for (int i = 0; i < combined_saves.count; i++) {
        if (combined_saves.entries[i].action == SYNC_ACTION_SKIP) {
            skip_count++;
        }
    }

    if (pending == 0) {
        printf("\n%sAll saves are in sync!%s\n", COLOR_GREEN, COLOR_RESET);
        if (skip_count > 0) {
            printf("\n%sSkipped: %d%s\n", COLOR_GRAY, skip_count, COLOR_RESET);
            for (int i = 0; i < combined_saves.count; i++) {
                SaveEntry *e = &combined_saves.entries[i];
                if (e->action == SYNC_ACTION_SKIP) {
                    if (e->title[0] && strcmp(e->title, e->game_id) != 0) {
                        printf("  %s- %s (%s)%s\n", COLOR_GRAY, e->game_id, e->title, COLOR_RESET);
                    } else {
                        printf("  %s- %s%s\n", COLOR_GRAY, e->game_id, COLOR_RESET);
                    }
                }
            }
        }
        net_shutdown();
        return 0;
    }

    // Show sync list
    printf("\n%sSaves to sync: %d%s", COLOR_CYAN, pending, COLOR_RESET);
    if (skip_count > 0) {
        printf("  %s(skipped: %d)%s", COLOR_GRAY, skip_count, COLOR_RESET);
    }
    printf("\n\n");

    printf("  %-10s %-16s %s\n", "Action", "Game ID", "Title");
    printf("  %-10s %-16s %s\n", "--------", "--------------", "--------------------------------");

    for (int i = 0; i < combined_saves.count; i++) {
        SaveEntry *e = &combined_saves.entries[i];
        if (e->action == SYNC_ACTION_NONE) continue;

        const char *action_str;
        const char *action_color;

        switch (e->action) {
            // '!' = changed here AND on the server, syncing overwrites one side's changes
            case SYNC_ACTION_UPLOAD:
                action_str = e->conflict ? "UPLOAD!" : "UPLOAD";
                action_color = e->conflict ? COLOR_RED : COLOR_GREEN;
                break;
            case SYNC_ACTION_DOWNLOAD:
                action_str = e->conflict ? "DOWNLOAD!" : "DOWNLOAD";
                action_color = e->conflict ? COLOR_RED : COLOR_YELLOW;
                break;
            case SYNC_ACTION_SKIP:
                action_str = "SKIP";
                action_color = COLOR_GRAY;
                break;
            default:
                action_str = "???";
                action_color = COLOR_RESET;
                break;
        }

        const char *title = (e->title[0] && strcmp(e->title, e->game_id) != 0) ? e->title : "";
        printf("  %s%-10s%s %-16s %s%s%s\n",
               action_color, action_str, COLOR_RESET,
               e->game_id,
               COLOR_CYAN, title, COLOR_RESET);
    }

    // Changed here AND on the server since the last sync: a download would lose the local changes
    int conflicts = 0;
    for (int i = 0; i < combined_saves.count; i++) {
        SaveEntry *e = &combined_saves.entries[i];
        if ((e->action == SYNC_ACTION_DOWNLOAD || e->action == SYNC_ACTION_UPLOAD) && e->conflict) conflicts++;
    }
    if (conflicts > 0) {
        printf("\n%sWarning:%s %d item(s) marked with ! differ and it is not known which side is newer:\n"
               "changed here AND on the server since the last sync, or not synced from here before.\n"
               "The direction is only suggested by timestamps. DOWNLOAD! overwrites the local version\n"
               "(no copy is kept), UPLOAD! overwrites the server's version (the server keeps a backup).\n",
               COLOR_RED, COLOR_RESET, conflicts);
    }

    if (dry_run) {
        printf("\n%sDry run - no changes made%s\n", COLOR_YELLOW, COLOR_RESET);
        net_shutdown();
        return 0;
    }

    if (conflicts > 0) {
        int overwrite = 0;
        if (auto_yes) {
            printf("%s-y does not sync items marked with !: skipping them, run without -y to decide.%s\n",
                   COLOR_YELLOW, COLOR_RESET);
        } else {
            printf("Sync the items marked with ! anyway? [y/N] ");
            fflush(stdout);
            char answer[16];
            overwrite = fgets(answer, sizeof(answer), stdin) && (answer[0] == 'y' || answer[0] == 'Y');
        }
        if (!overwrite) {
            for (int i = 0; i < combined_saves.count; i++) {
                SaveEntry *e = &combined_saves.entries[i];
                if ((e->action == SYNC_ACTION_DOWNLOAD || e->action == SYNC_ACTION_UPLOAD) && e->conflict) {
                    e->action = SYNC_ACTION_NONE;
                }
            }
            printf("Skipped %d item(s) marked with !.\n", conflicts);
            if (sync_count_pending(&combined_saves) == 0) {
                printf("Nothing left to sync.\n");
                net_shutdown();
                return 0;
            }
        }
    }

    // Ask for confirmation
    if (!auto_yes) {
        printf("\nProceed with sync? [Y/n] ");
        fflush(stdout);
        char response[16];
        if (fgets(response, sizeof(response), stdin)) {
            if (response[0] == 'n' || response[0] == 'N') {
                printf("Cancelled.\n");
                net_shutdown();
                return 0;
            }
        }
    }

    // Execute sync
    printf("\n");
    ret = sync_execute_all(&combined_saves, sync_progress);
    clear_line();

    net_shutdown();

    return ret < 0 ? 1 : 0;
}
