#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ui.h"

#define SCREEN_ROWS 34
#define SCREEN_COLS 68

static uint32_t current_color = COLOR_WHITE;

void ui_init(void) {
    pspDebugScreenInit();
    pspDebugScreenSetBackColor(0xFF000000);
    pspDebugScreenSetTextColor(COLOR_WHITE);
}

void ui_clear(void) {
    pspDebugScreenClear();
    current_color = COLOR_WHITE;
}

void ui_print(int x, int y, const char *text) {
    pspDebugScreenSetXY(x, y);
    pspDebugScreenSetTextColor(current_color);
    pspDebugScreenPrintf("%s", text);
}

void ui_printf(int x, int y, const char *fmt, ...) {
    char buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    ui_print(x, y, buf);
}

void ui_set_color(uint32_t color) {
    current_color = color;
    pspDebugScreenSetTextColor(color);
}

void ui_status(const char *msg) {
    ui_set_color(COLOR_GRAY);
    ui_printf(0, SCREEN_ROWS - 1, "%-68s", msg);
    ui_set_color(COLOR_WHITE);
}

void ui_error(const char *msg) {
    ui_clear();
    ui_set_color(COLOR_RED);
    ui_print(0, 0, "ERROR");
    ui_set_color(COLOR_WHITE);
    ui_print(0, 2, msg);
    ui_status("Press any button to continue");
    ui_wait_button();
}

uint32_t ui_read_buttons(void) {
    SceCtrlData pad;
    sceCtrlReadBufferPositive(&pad, 1);
    return pad.Buttons;
}

uint32_t ui_wait_buttons(void) {
    SceCtrlData pad;

    // Wait for release
    do {
        sceCtrlReadBufferPositive(&pad, 1);
        sceKernelDelayThread(10000);
    } while (pad.Buttons);

    // Wait for press
    do {
        sceCtrlReadBufferPositive(&pad, 1);
        sceKernelDelayThread(10000);
    } while (!pad.Buttons);

    return pad.Buttons;
}

void ui_wait_button(void) {
    ui_wait_buttons();
}

int ui_check_cancel(void) {
    SceCtrlData pad;
    sceCtrlReadBufferPositive(&pad, 1);
    return (pad.Buttons & BTN_START) != 0;
}

MenuOption ui_main_menu(void) {
    int selected = 0;
    const int num_options = 4;
    const char *options[] = {
        "Sync Saves",
        "Sync Files",
        "Settings",
        "Exit"
    };

    while (1) {
        ui_clear();
        ui_set_color(COLOR_CYAN);
        ui_print(0, 0, "SaveData Sync");
        ui_set_color(COLOR_WHITE);

        for (int i = 0; i < num_options; i++) {
            if (i == selected) {
                ui_set_color(COLOR_GREEN);
                ui_printf(2, 3 + i, "> %s", options[i]);
            } else {
                ui_set_color(COLOR_WHITE);
                ui_printf(2, 3 + i, "  %s", options[i]);
            }
        }

        ui_set_color(COLOR_GRAY);
        ui_status("UP/DOWN: Select   X: Confirm");

        uint32_t btn = ui_wait_buttons();

        if (btn & BTN_UP) {
            selected = (selected - 1 + num_options) % num_options;
        } else if (btn & BTN_DOWN) {
            selected = (selected + 1) % num_options;
        } else if (btn & BTN_CROSS) {
            return (MenuOption)selected;
        }
    }
}

// Warning for rows changed on this PSP AND on the server; returns 1 to sync anyway
static int ui_confirm_conflicts(int conflicts) {
    ui_clear();
    ui_set_color(COLOR_RED);
    ui_print(0, 0, "WARNING");
    ui_set_color(COLOR_WHITE);
    ui_printf(0, 2, "%d row(s) marked ! differ, and it is not known which side", conflicts);
    ui_print(0, 3, "is newer: changed on this PSP AND on the server since the");
    ui_print(0, 4, "last sync, or not synced by this PSP before.");
    ui_print(0, 6, "UPLOAD overwrites the server's version,");
    ui_print(0, 7, "DOWNLOAD overwrites this PSP's version.");
    ui_print(0, 9, "Check the direction (LEFT/RIGHT flips it) or switch the");
    ui_print(0, 10, "row off ([]) to keep both sides as they are.");
    ui_status("X: Sync anyway   O: Back to list");

    while (1) {
        uint32_t btn = ui_wait_buttons();
        if (btn & BTN_CROSS) return 1;
        if (btn & BTN_CIRCLE) return 0;
    }
}

int ui_show_sync_list(SaveList *list) {
    int selected = 0;
    int scroll_offset = 0;
    const int visible_rows = 29;  // Rows 4-32, leaving room for header and status
    int display_count = 0;  // Items to display (actions != NONE)
    int sync_count = 0;     // Items to actually sync (UPLOAD/DOWNLOAD)
    int skip_count = 0;     // Items to skip

    // Count items
    for (int i = 0; i < list->count; i++) {
        SyncAction action = list->entries[i].action;
        if (action != SYNC_ACTION_NONE) {
            display_count++;
            if (action == SYNC_ACTION_SKIP) {
                skip_count++;
            } else {
                sync_count++;
            }
        }
    }

    if (display_count == 0) return 0;

    // Build filtered list of only items with actions to show.
    // orig[] keeps each row's action, so a row switched off (action = NONE) can be switched on again.
    // suggested[] keeps the action sync_compare chose, orig[] may be flipped by the user.
    int *indices = malloc(display_count * sizeof(int));
    SyncAction *orig = malloc(display_count * sizeof(SyncAction));
    SyncAction *suggested = malloc(display_count * sizeof(SyncAction));
    if (!indices || !orig || !suggested) {
        free(indices);
        free(orig);
        free(suggested);
        return -1;
    }

    int idx = 0;
    for (int i = 0; i < list->count; i++) {
        if (list->entries[i].action != SYNC_ACTION_NONE) {
            orig[idx] = list->entries[i].action;
            suggested[idx] = orig[idx];
            indices[idx++] = i;
        }
    }

    while (1) {
        // Rows switched on (SKIP rows can't be switched)
        sync_count = 0;
        for (int i = 0; i < display_count; i++) {
            SyncAction a = list->entries[indices[i]].action;
            if (a != SYNC_ACTION_NONE && a != SYNC_ACTION_SKIP) sync_count++;
        }

        ui_clear();
        ui_set_color(COLOR_CYAN);
        if (skip_count > 0) {
            ui_printf(0, 0, "Saves to sync: %d  (skipped: %d)", sync_count, skip_count);
        } else {
            ui_printf(0, 0, "Saves to sync: %d", sync_count);
        }
        ui_set_color(COLOR_WHITE);

        // Header - fixed columns: On(3) | Action(8) | Game ID(14) | Title(remaining)
        ui_set_color(COLOR_GRAY);
        ui_print(0, 2, "  On  Action    Game ID         Title");
        ui_print(0, 3, "  --- --------  --------------  ----------------------------------");
        ui_set_color(COLOR_WHITE);

        // Adjust scroll
        if (selected < scroll_offset) scroll_offset = selected;
        if (selected >= scroll_offset + visible_rows) scroll_offset = selected - visible_rows + 1;

        // Draw items
        for (int i = 0; i < visible_rows && scroll_offset + i < display_count; i++) {
            int list_idx = indices[scroll_offset + i];
            SaveEntry *entry = &list->entries[list_idx];
            int row = 4 + i;

            const char *action_str;
            uint32_t action_color;
            int is_on = entry->action != SYNC_ACTION_NONE;

            switch (orig[scroll_offset + i]) {
                case SYNC_ACTION_UPLOAD:
                    action_str = "UPLOAD  ";
                    action_color = COLOR_GREEN;
                    break;
                case SYNC_ACTION_DOWNLOAD:
                    action_str = "DOWNLOAD";
                    action_color = COLOR_YELLOW;
                    break;
                default:
                    action_str = "SKIP    ";
                    action_color = COLOR_GRAY;
                    break;
            }

            if (scroll_offset + i == selected) {
                ui_set_color(COLOR_WHITE);
                ui_print(0, row, ">");
            }

            // Column 1: On/off checkbox (col 2, 3 chars), none for SKIP rows
            if (orig[scroll_offset + i] != SYNC_ACTION_SKIP) {
                ui_set_color(COLOR_WHITE);
                ui_print(2, row, is_on ? "[x]" : "[ ]");
            }

            // '*' marks a direction the user flipped
            if (orig[scroll_offset + i] != suggested[scroll_offset + i]) {
                ui_set_color(COLOR_WHITE);
                ui_print(14, row, "*");
            }

            // '!' marks a row where it is unknown which side is newer (both changed / first sync)
            if (entry->conflict) {
                ui_set_color(COLOR_RED);
                ui_print(15, row, "!");
            }

            // Switched-off rows are drawn gray
            if (!is_on) action_color = COLOR_GRAY;

            // Column 2: Action (col 6, 8 chars)
            ui_set_color(action_color);
            ui_print(6, row, action_str);

            // Column 3: Game ID (col 16, 14 chars)
            char game_id_col[15];
            snprintf(game_id_col, sizeof(game_id_col), "%-14.14s", entry->game_id);
            ui_set_color(is_on ? COLOR_WHITE : COLOR_GRAY);
            ui_print(16, row, game_id_col);

            // Column 4: Title (col 32, 34 chars, col 66 stays free for the scroll indicator)
            if (entry->title[0] && strcmp(entry->title, entry->game_id) != 0) {
                char title_col[35];
                snprintf(title_col, sizeof(title_col), "%.34s", entry->title);
                ui_set_color(is_on ? COLOR_CYAN : COLOR_GRAY);
                ui_print(32, row, title_col);
            }
        }

        // Scroll indicator
        if (display_count > visible_rows) {
            ui_set_color(COLOR_GRAY);
            if (scroll_offset > 0) ui_print(66, 4, "^");
            if (scroll_offset + visible_rows < display_count) ui_print(66, 4 + visible_rows - 1, "v");
        }

        ui_set_color(COLOR_GRAY);
        ui_status("[]: On/Off  /\\: All  LEFT/RIGHT: Up/Download  X: Sync  O: Cancel");

        uint32_t btn = ui_wait_buttons();

        if (btn & BTN_UP) {
            if (selected > 0) selected--;
        } else if (btn & BTN_DOWN) {
            if (selected < display_count - 1) selected++;
        } else if (btn & BTN_SQUARE) {
            // Switch the selected row on/off
            SaveEntry *entry = &list->entries[indices[selected]];
            if (orig[selected] != SYNC_ACTION_SKIP) {
                entry->action = (entry->action == SYNC_ACTION_NONE) ? orig[selected] : SYNC_ACTION_NONE;
            }
        } else if (btn & (BTN_LEFT | BTN_RIGHT)) {
            // Flip UPLOAD <-> DOWNLOAD, only if the item exists on both sides
            SaveEntry *entry = &list->entries[indices[selected]];
            if ((orig[selected] == SYNC_ACTION_UPLOAD || orig[selected] == SYNC_ACTION_DOWNLOAD) &&
                entry->exists_local && entry->exists_remote) {
                orig[selected] = (orig[selected] == SYNC_ACTION_UPLOAD) ? SYNC_ACTION_DOWNLOAD : SYNC_ACTION_UPLOAD;
                entry->action = orig[selected];  // flipping also switches the row on
            }
        } else if (btn & BTN_TRIANGLE) {
            // All on, or all off if all are already on
            int all_on = 1;
            for (int i = 0; i < display_count; i++) {
                if (list->entries[indices[i]].action == SYNC_ACTION_NONE) all_on = 0;
            }
            for (int i = 0; i < display_count; i++) {
                if (orig[i] == SYNC_ACTION_SKIP) continue;
                list->entries[indices[i]].action = all_on ? SYNC_ACTION_NONE : orig[i];
            }
        } else if (btn & BTN_CROSS) {
            // Nothing switched on: nothing to sync, stay in the list
            if (sync_count == 0) continue;

            // Rows changed on both sides lose one side's changes: ask first
            int conflicts = 0;
            for (int i = 0; i < display_count; i++) {
                SaveEntry *e = &list->entries[indices[i]];
                if (e->conflict && e->action != SYNC_ACTION_NONE && e->action != SYNC_ACTION_SKIP) conflicts++;
            }
            if (conflicts > 0 && !ui_confirm_conflicts(conflicts)) continue;
            free(indices);
            free(orig);
            free(suggested);
            return sync_count;
        } else if (btn & BTN_CIRCLE) {
            // Restore the actions so the list is unchanged after cancel
            for (int i = 0; i < display_count; i++) {
                list->entries[indices[i]].action = suggested[i];
            }
            free(indices);
            free(orig);
            free(suggested);
            return 0;
        }
    }
}

void ui_show_progress(int current, int total, const char *game_id, const char *title, const char *phase) {
    ui_clear();
    ui_set_color(COLOR_CYAN);
    ui_print(0, 0, "Syncing...");
    ui_set_color(COLOR_WHITE);

    ui_printf(0, 2, "Progress: %d / %d", current, total);

    // Progress bar
    int bar_width = 50;
    int filled = (current * bar_width) / total;

    ui_print(0, 4, "[");
    ui_set_color(COLOR_GREEN);
    for (int i = 0; i < filled; i++) {
        ui_print(1 + i, 4, "=");
    }
    ui_set_color(COLOR_WHITE);
    for (int i = filled; i < bar_width; i++) {
        ui_print(1 + i, 4, " ");
    }
    ui_print(1 + bar_width, 4, "]");

    ui_printf(0, 6, "Current: %s", game_id);

    // Show title if available and different from game_id
    int title_row = 7;
    if (title && title[0] && strcmp(title, game_id) != 0) {
        ui_set_color(COLOR_CYAN);
        ui_printf(0, 7, "         %s", title);
        ui_set_color(COLOR_WHITE);
        title_row = 8;
    }

    // Show current phase
    if (phase && phase[0]) {
        ui_set_color(COLOR_YELLOW);
        ui_printf(0, title_row + 1, "Status:  %s...", phase);
        ui_set_color(COLOR_WHITE);
    }

    ui_status("Press START to cancel");
}

void ui_show_scan_progress(int current, int total, const char *game_id, const char *title) {
    ui_clear();

    // Calculate width needed for total number
    int width = 1;
    int tmp = total;
    while (tmp >= 10) { width++; tmp /= 10; }

    // Header line with progress
    ui_set_color(COLOR_CYAN);
    ui_printf(0, 0, "Scanning local saves... [%*d / %d]", width, current, total);
    ui_set_color(COLOR_WHITE);

    // Game ID on line 1
    ui_print(0, 1, game_id);

    // Title on line 2 if available and different from game_id
    if (title && title[0] && strcmp(title, game_id) != 0) {
        ui_print(0, 2, title);
    }
}
