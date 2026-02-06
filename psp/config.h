#ifndef CONFIG_H
#define CONFIG_H

// Config file path
#define CONFIG_FILE_PATH "ms0:/savedata-sync.conf"

// Paths
#define SAVEDATA_PATH "ms0:/PSP/SAVEDATA"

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
