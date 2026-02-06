#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "config.h"

AppConfig g_config = {0};
char g_app_dir[MAX_PATH_LEN] = "ms0:/";

void config_init_app_dir(const char *exe_path) {
    if (!exe_path || !exe_path[0]) {
        strcpy(g_app_dir, "ms0:/");
        return;
    }

    // Copy the path
    strncpy(g_app_dir, exe_path, MAX_PATH_LEN - 1);
    g_app_dir[MAX_PATH_LEN - 1] = '\0';

    // Find last slash and terminate after it
    char *last_slash = strrchr(g_app_dir, '/');
    if (last_slash) {
        *(last_slash + 1) = '\0';
    } else {
        strcpy(g_app_dir, "ms0:/");
    }
}

void config_get_path(char *out, int out_size, const char *filename) {
    snprintf(out, out_size, "%s%s", g_app_dir, filename);
}

static void trim(char *str) {
    // Trim leading whitespace
    char *start = str;
    while (*start == ' ' || *start == '\t') start++;
    if (start != str) memmove(str, start, strlen(start) + 1);

    // Trim trailing whitespace and newlines
    int len = strlen(str);
    while (len > 0 && (str[len-1] == ' ' || str[len-1] == '\t' ||
                       str[len-1] == '\r' || str[len-1] == '\n')) {
        str[--len] = '\0';
    }
}

int config_load(void) {
    char buffer[512];
    char line[256];
    char config_path[MAX_PATH_LEN];

    // Set defaults
    memset(&g_config, 0, sizeof(g_config));
    g_config.port = 8080;

    config_get_path(config_path, sizeof(config_path), "savedata-sync.conf");
    SceUID fd = sceIoOpen(config_path, PSP_O_RDONLY, 0);
    if (fd < 0) {
        return -1;
    }

    int bytes = sceIoRead(fd, buffer, sizeof(buffer) - 1);
    sceIoClose(fd);

    if (bytes <= 0) {
        return -1;
    }
    buffer[bytes] = '\0';

    // Parse line by line
    char *ptr = buffer;
    while (*ptr) {
        // Extract line
        int i = 0;
        while (*ptr && *ptr != '\n' && i < (int)sizeof(line) - 1) {
            line[i++] = *ptr++;
        }
        line[i] = '\0';
        if (*ptr == '\n') ptr++;

        // Skip comments and empty lines
        trim(line);
        if (line[0] == '#' || line[0] == '\0') continue;

        // Parse key=value
        char *eq = strchr(line, '=');
        if (!eq) continue;

        *eq = '\0';
        char *key = line;
        char *value = eq + 1;
        trim(key);
        trim(value);

        if (strcmp(key, "host") == 0) {
            strncpy(g_config.host, value, MAX_HOST_LEN - 1);
        } else if (strcmp(key, "port") == 0) {
            g_config.port = atoi(value);
        } else if (strcmp(key, "api_key") == 0) {
            strncpy(g_config.api_key, value, MAX_KEY_LEN - 1);
        }
    }

    // Validate
    if (g_config.host[0] && g_config.api_key[0] && g_config.port > 0) {
        g_config.loaded = 1;
        return 0;
    }

    return -1;
}
