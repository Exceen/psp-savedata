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
    const int num_options = 3;
    const char *options[] = {
        "Sync Saves",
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

    // Build filtered list of only items with actions to show
    int *indices = malloc(display_count * sizeof(int));
    if (!indices) return -1;

    int idx = 0;
    for (int i = 0; i < list->count; i++) {
        if (list->entries[i].action != SYNC_ACTION_NONE) {
            indices[idx++] = i;
        }
    }

    while (1) {
        ui_clear();
        ui_set_color(COLOR_CYAN);
        if (skip_count > 0) {
            ui_printf(0, 0, "Saves to sync: %d  (skipped: %d)", sync_count, skip_count);
        } else {
            ui_printf(0, 0, "Saves to sync: %d", sync_count);
        }
        ui_set_color(COLOR_WHITE);

        // Header - fixed columns: Action(8) | Game ID(14) | Title(remaining)
        ui_set_color(COLOR_GRAY);
        ui_print(0, 2, "  Action    Game ID         Title");
        ui_print(0, 3, "  --------  --------------  --------------------------------");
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

            switch (entry->action) {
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

            // Column 1: Action (col 2, 8 chars)
            ui_set_color(action_color);
            ui_print(2, row, action_str);

            // Column 2: Game ID (col 12, 14 chars)
            char game_id_col[15];
            snprintf(game_id_col, sizeof(game_id_col), "%-14.14s", entry->game_id);
            ui_set_color(COLOR_WHITE);
            ui_print(12, row, game_id_col);

            // Column 3: Title (col 28, remaining space ~40 chars)
            if (entry->title[0] && strcmp(entry->title, entry->game_id) != 0) {
                char title_col[41];
                snprintf(title_col, sizeof(title_col), "%.40s", entry->title);
                ui_set_color(COLOR_CYAN);
                ui_print(28, row, title_col);
            }
        }

        // Scroll indicator
        if (display_count > visible_rows) {
            ui_set_color(COLOR_GRAY);
            if (scroll_offset > 0) ui_print(66, 4, "^");
            if (scroll_offset + visible_rows < display_count) ui_print(66, 4 + visible_rows - 1, "v");
        }

        ui_set_color(COLOR_GRAY);
        ui_status("UP/DOWN: Select   X: Sync All   O: Cancel");

        uint32_t btn = ui_wait_buttons();

        if (btn & BTN_UP) {
            if (selected > 0) selected--;
        } else if (btn & BTN_DOWN) {
            if (selected < display_count - 1) selected++;
        } else if (btn & BTN_CROSS) {
            free(indices);
            return display_count;
        } else if (btn & BTN_CIRCLE) {
            free(indices);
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
        ui_set_color(COLOR_CYAN);
        ui_print(0, 2, title);
        ui_set_color(COLOR_WHITE);
    }
}
