#ifndef UI_H
#define UI_H

#include "types.h"

// Initialize display
void ui_init(void);

// Clear screen
void ui_clear(void);

// Print text at position
void ui_print(int x, int y, const char *text);
void ui_printf(int x, int y, const char *fmt, ...);

// Set text color
void ui_set_color(uint32_t color);

// Colors (ABGR format)
#define COLOR_WHITE   0xFFFFFFFF
#define COLOR_GREEN   0xFF00FF00
#define COLOR_RED     0xFF0000FF
#define COLOR_YELLOW  0xFF00FFFF
#define COLOR_CYAN    0xFFFFFF00
#define COLOR_GRAY    0xFF808080

// Show status message at bottom
void ui_status(const char *msg);

// Show error message and wait for button
void ui_error(const char *msg);

// Show main menu, returns selected option
typedef enum {
    MENU_SYNC = 0,
    MENU_SYNC_FILES,
    MENU_SETTINGS,
    MENU_EXIT
} MenuOption;
MenuOption ui_main_menu(void);

// Show save list with actions, allow selection
// Returns number of selected items, selected flags in list entries
int ui_show_sync_list(SaveList *list);

// Show sync progress
void ui_show_progress(int current, int total, const char *game_id, const char *title, const char *phase);

// Show scan progress
void ui_show_scan_progress(int current, int total, const char *game_id, const char *title);

// Wait for any button press
void ui_wait_button(void);

// Check for cancel (START button)
int ui_check_cancel(void);

// Read controller input
#define BTN_UP       0x0010
#define BTN_DOWN     0x0040
#define BTN_LEFT     0x0080
#define BTN_RIGHT    0x0020
#define BTN_CROSS    0x4000
#define BTN_CIRCLE   0x2000
#define BTN_SQUARE   0x8000
#define BTN_TRIANGLE 0x1000
#define BTN_START    0x0008
#define BTN_SELECT   0x0001

uint32_t ui_read_buttons(void);
uint32_t ui_wait_buttons(void);

#endif
