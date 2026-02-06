#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <libgen.h>

#include "config.h"

AppConfig g_config = {0};
char g_app_dir[MAX_PATH_LEN] = "./";
char g_savedata_path[MAX_PATH_LEN] = "";

void config_expand_path(char *out, int out_size, const char *path) {
    if (path[0] == '~') {
        const char *home = getenv("HOME");
        if (!home) {
            struct passwd *pw = getpwuid(getuid());
            if (pw) home = pw->pw_dir;
        }
        if (home) {
            snprintf(out, out_size, "%s%s", home, path + 1);
        } else {
            strncpy(out, path, out_size - 1);
            out[out_size - 1] = '\0';
        }
    } else {
        strncpy(out, path, out_size - 1);
        out[out_size - 1] = '\0';
    }
}

void config_init_app_dir(const char *exe_path) {
    if (!exe_path || !exe_path[0]) {
        strcpy(g_app_dir, "./");
        return;
    }

    // Copy path and get directory part
    char tmp[MAX_PATH_LEN];
    strncpy(tmp, exe_path, MAX_PATH_LEN - 1);
    tmp[MAX_PATH_LEN - 1] = '\0';

    char *dir = dirname(tmp);
    snprintf(g_app_dir, MAX_PATH_LEN, "%s/", dir);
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

    // No default savedata path - must be in config
    g_savedata_path[0] = '\0';

    config_get_path(config_path, sizeof(config_path), "savedata-sync.conf");
    FILE *fp = fopen(config_path, "r");
    if (!fp) {
        return -1;
    }

    size_t bytes = fread(buffer, 1, sizeof(buffer) - 1, fp);
    fclose(fp);

    if (bytes == 0) {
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
        } else if (strcmp(key, "savedata_path") == 0) {
            config_expand_path(g_savedata_path, sizeof(g_savedata_path), value);
        }
    }

    // Validate - all fields required including savedata_path
    if (g_config.host[0] && g_config.api_key[0] && g_config.port > 0 && g_savedata_path[0]) {
        g_config.loaded = 1;
        return 0;
    }

    return -1;
}
