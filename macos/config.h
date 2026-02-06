#ifndef CONFIG_H
#define CONFIG_H

// No default savedata path - must be configured

// Network
#define HTTP_TIMEOUT 30

// Paths
#define MAX_PATH_LEN 512

// App directory (where executable is, or current dir)
extern char g_app_dir[MAX_PATH_LEN];
extern char g_savedata_path[MAX_PATH_LEN];

// Runtime config (loaded from file)
#define MAX_HOST_LEN 128
#define MAX_KEY_LEN 128

typedef struct {
    char host[MAX_HOST_LEN];
    int port;
    char api_key[MAX_KEY_LEN];
    int loaded;
} AppConfig;

extern AppConfig g_config;

// Initialize app directory from executable path
void config_init_app_dir(const char *exe_path);

// Get full path for a file in app directory
void config_get_path(char *out, int out_size, const char *filename);

// Expand ~ in path to home directory
void config_expand_path(char *out, int out_size, const char *path);

// Load config from file, returns 0 on success
int config_load(void);

#endif
