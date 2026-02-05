#ifndef CONFIG_H
#define CONFIG_H

// Server configuration - CHANGE THESE
#define SERVER_HOST "your-raspberry-pi.example.com"
#define SERVER_PORT 42425
#define API_KEY "your-secret-api-key-here"

// Paths
#define SAVEDATA_PATH "ms0:/PSP/SAVEDATA"

// Network
#define HTTP_TIMEOUT 30
#define HTTP_BUFFER_SIZE (64 * 1024)

// UI
#define SCREEN_WIDTH 480
#define SCREEN_HEIGHT 272

#endif
