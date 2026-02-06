#ifndef CONFIG_H
#define CONFIG_H

// Paths
#define SAVEDATA_PATH "ms0:/PSP/SAVEDATA"

// App base directory (set from argv[0])
#define MAX_PATH_LEN 256
extern char g_app_dir[MAX_PATH_LEN];

// Initialize app directory from executable path
void config_init_app_dir(const char *exe_path);

// Get full path for a file in app directory
void config_get_path(char *out, int out_size, const char *filename);

// Network
#define HTTP_TIMEOUT 30
#define HTTP_BUFFER_SIZE (64 * 1024)

// UI
#define SCREEN_WIDTH 480
#define SCREEN_HEIGHT 272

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

// Load config from file, returns 0 on success
int config_load(void);

#endif
