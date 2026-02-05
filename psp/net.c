#include <pspkernel.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <pspnet_resolver.h>
#include <psputility.h>
#include <pspctrl.h>
#include <pspdebug.h>
#include <pspsdk.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>

#include "config.h"
#include "net.h"

static int net_initialized = 0;
static int net_modules_loaded = 0;
static int selected_connection = 0;

// Simple JSON parser helpers
static char* json_find_key(const char *json, const char *key) {
    char search[128];
    snprintf(search, sizeof(search), "\"%s\"", key);
    char *pos = strstr(json, search);
    if (!pos) return NULL;
    pos = strchr(pos, ':');
    if (!pos) return NULL;
    pos++;
    while (*pos == ' ' || *pos == '\t') pos++;
    return pos;
}

static int json_get_string(const char *json, const char *key, char *out, int max_len) {
    char *pos = json_find_key(json, key);
    if (!pos || *pos != '"') return -1;
    pos++;
    int i = 0;
    while (*pos && *pos != '"' && i < max_len - 1) {
        out[i++] = *pos++;
    }
    out[i] = '\0';
    return 0;
}

static int64_t json_get_int(const char *json, const char *key) {
    char *pos = json_find_key(json, key);
    if (!pos) return -1;
    return strtoll(pos, NULL, 10);
}

// Resolve hostname to IP address
static int resolve_host(const char *hostname, struct in_addr *addr) {
    // First try as IP address
    if (inet_aton(hostname, addr)) {
        return 0;
    }

    // Try DNS resolution
    struct hostent *host = gethostbyname(hostname);
    if (host && host->h_addr_list[0]) {
        memcpy(addr, host->h_addr_list[0], sizeof(*addr));
        return 0;
    }

    return -1;
}

// Simple HTTP request using raw sockets
static int http_request(const char *method, const char *path,
                        const uint8_t *body, uint32_t body_len,
                        uint8_t **response, uint32_t *response_len) {
    int sock = -1;
    int ret = NET_ERROR_HTTP;
    char *request = NULL;
    uint8_t *resp_buf = NULL;

    // Resolve hostname
    struct in_addr server_addr;
    if (resolve_host(g_config.host, &server_addr) < 0) {
        pspDebugScreenPrintf("DNS resolve failed\n");
        return NET_ERROR_HTTP;
    }

    // Create socket
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        pspDebugScreenPrintf("Socket failed: %d\n", errno);
        return NET_ERROR_HTTP;
    }

    // Set timeout
    struct timeval tv;
    tv.tv_sec = HTTP_TIMEOUT;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    // Connect
    struct sockaddr_in server;
    memset(&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_port = htons(g_config.port);
    server.sin_addr = server_addr;

    if (connect(sock, (struct sockaddr*)&server, sizeof(server)) < 0) {
        pspDebugScreenPrintf("Connect failed: %d\n", errno);
        close(sock);
        return NET_ERROR_CONNECT;
    }

    // Build HTTP request headers (body is sent separately)
    int request_size = 512 + strlen(path) + strlen(g_config.api_key);
    request = malloc(request_size);
    if (!request) {
        close(sock);
        return NET_ERROR_HTTP;
    }

    int header_len;
    if (body && body_len > 0) {
        header_len = snprintf(request, request_size,
            "%s %s HTTP/1.1\r\n"
            "Host: %s:%d\r\n"
            "X-API-Key: %s\r\n"
            "Content-Type: application/octet-stream\r\n"
            "Content-Length: %u\r\n"
            "Connection: close\r\n"
            "\r\n",
            method, path, g_config.host, g_config.port,
            g_config.api_key, body_len);
    } else {
        header_len = snprintf(request, request_size,
            "%s %s HTTP/1.1\r\n"
            "Host: %s:%d\r\n"
            "X-API-Key: %s\r\n"
            "Connection: close\r\n"
            "\r\n",
            method, path, g_config.host, g_config.port, g_config.api_key);
    }

    // Send request headers
    if (send(sock, request, header_len, 0) < 0) {
        pspDebugScreenPrintf("Send failed\n");
        goto cleanup;
    }

    // Send body if present
    if (body && body_len > 0) {
        uint32_t sent = 0;
        while (sent < body_len) {
            int n = send(sock, body + sent, body_len - sent, 0);
            if (n <= 0) {
                pspDebugScreenPrintf("Send body failed\n");
                goto cleanup;
            }
            sent += n;
        }
    }

    // Read response headers first
    char resp_header_buf[2048];
    int resp_header_len = 0;
    int bytes;

    // Read until we find \r\n\r\n (end of headers)
    while (resp_header_len < (int)sizeof(resp_header_buf) - 1) {
        bytes = recv(sock, resp_header_buf + resp_header_len, 1, 0);
        if (bytes <= 0) break;
        resp_header_len++;
        resp_header_buf[resp_header_len] = '\0';
        if (resp_header_len >= 4 && strncmp(resp_header_buf + resp_header_len - 4, "\r\n\r\n", 4) == 0) {
            break;
        }
    }

    if (resp_header_len == 0) {
        pspDebugScreenPrintf("No response\n");
        goto cleanup;
    }

    // Parse HTTP status code
    int status_code = 0;
    if (strncmp(resp_header_buf, "HTTP/", 5) == 0) {
        char *status_str = strchr(resp_header_buf, ' ');
        if (status_str) {
            status_code = atoi(status_str + 1);
        }
    }

    // Get Content-Length if present
    uint32_t content_length = 0;
    char *cl_header = strstr(resp_header_buf, "Content-Length:");
    if (!cl_header) cl_header = strstr(resp_header_buf, "content-length:");
    if (cl_header) {
        content_length = (uint32_t)atoi(cl_header + 15);
    }

    if (status_code == 401 || status_code == 403) {
        ret = NET_ERROR_AUTH;
        goto cleanup;
    }

    // Read body if needed
    if (response && response_len && content_length > 0) {
        resp_buf = malloc(content_length + 1);
        if (!resp_buf) {
            pspDebugScreenPrintf("Body malloc failed (%lu)\n", (unsigned long)content_length);
            goto cleanup;
        }

        uint32_t total_read = 0;
        while (total_read < content_length) {
            bytes = recv(sock, resp_buf + total_read, content_length - total_read, 0);
            if (bytes <= 0) break;
            total_read += bytes;
        }
        resp_buf[total_read] = '\0';

        *response = resp_buf;
        *response_len = total_read;
        resp_buf = NULL;  // Don't free, caller owns it now
    }

    ret = status_code;

cleanup:
    if (request) free(request);
    if (resp_buf) free(resp_buf);
    if (sock >= 0) close(sock);
    return ret;
}

// Get number of available WiFi connections and display them
static int list_connections(int selected) {
    int count = 0;
    pspDebugScreenSetXY(0, 0);
    pspDebugScreenSetTextColor(0xFFFFFF00);  // Cyan
    pspDebugScreenPrintf("Select WiFi Network:\n\n");
    pspDebugScreenSetTextColor(0xFFFFFFFF);  // White

    for (int i = 1; i <= 10; i++) {
        if (sceUtilityCheckNetParam(i) != 0) continue;

        netData data;
        memset(&data, 0, sizeof(data));
        if (sceUtilityGetNetParam(i, PSP_NETPARAM_NAME, &data) == 0) {
            if (i == selected) {
                pspDebugScreenSetTextColor(0xFF00FF00);  // Green
                pspDebugScreenPrintf(" > %d: %s\n", i, data.asString);
                pspDebugScreenSetTextColor(0xFFFFFFFF);
            } else {
                pspDebugScreenPrintf("   %d: %s\n", i, data.asString);
            }
            count++;
        }
    }

    if (count == 0) {
        pspDebugScreenSetTextColor(0xFF0000FF);  // Red
        pspDebugScreenPrintf("No WiFi connections configured!\n");
        pspDebugScreenPrintf("Go to PSP Settings > Network Settings\n");
        pspDebugScreenSetTextColor(0xFFFFFFFF);
    }

    pspDebugScreenPrintf("\n\nUp/Down = Select  |  X = Connect  |  O = Cancel\n");

    return count;
}

// Find next/previous valid connection
static int find_next_connection(int current, int direction) {
    int i = current + direction;
    while (i >= 1 && i <= 10) {
        if (sceUtilityCheckNetParam(i) == 0) return i;
        i += direction;
    }
    return current;
}

// Find first valid connection
static int find_first_connection(void) {
    for (int i = 1; i <= 10; i++) {
        if (sceUtilityCheckNetParam(i) == 0) return i;
    }
    return 0;
}

// Let user choose a WiFi connection
int net_select_connection(void) {
    SceCtrlData ctrl, ctrl_old;
    memset(&ctrl, 0, sizeof(ctrl));
    memset(&ctrl_old, 0, sizeof(ctrl_old));

    int selected = find_first_connection();
    if (selected == 0) {
        pspDebugScreenClear();
        list_connections(0);
        sceKernelDelayThread(3 * 1000 * 1000);
        return 0;
    }

    pspDebugScreenClear();
    list_connections(selected);

    while (1) {
        sceCtrlReadBufferPositive(&ctrl, 1);

        if ((ctrl.Buttons & PSP_CTRL_UP) && !(ctrl_old.Buttons & PSP_CTRL_UP)) {
            int next = find_next_connection(selected, -1);
            if (next != selected) {
                selected = next;
                pspDebugScreenClear();
                list_connections(selected);
            }
        }

        if ((ctrl.Buttons & PSP_CTRL_DOWN) && !(ctrl_old.Buttons & PSP_CTRL_DOWN)) {
            int next = find_next_connection(selected, 1);
            if (next != selected) {
                selected = next;
                pspDebugScreenClear();
                list_connections(selected);
            }
        }

        if ((ctrl.Buttons & PSP_CTRL_CROSS) && !(ctrl_old.Buttons & PSP_CTRL_CROSS)) {
            selected_connection = selected;
            return selected;
        }

        if ((ctrl.Buttons & PSP_CTRL_CIRCLE) && !(ctrl_old.Buttons & PSP_CTRL_CIRCLE)) {
            return 0;
        }

        ctrl_old = ctrl;
        sceKernelDelayThread(50 * 1000);
    }
}

// Load network modules - same as your working project
static int load_net_modules(void) {
    if (net_modules_loaded) return 0;

    pspDebugScreenClear();
    pspDebugScreenSetXY(0, 0);
    pspDebugScreenPrintf("Loading network modules...\n");

    if (sceUtilityLoadModule(PSP_MODULE_NET_COMMON) < 0) {
        pspDebugScreenPrintf("NET_COMMON failed!\n");
        sceKernelDelayThread(3 * 1000 * 1000);
        return NET_ERROR_INIT;
    }
    pspDebugScreenPrintf("  NET_COMMON loaded\n");

    if (sceUtilityLoadModule(PSP_MODULE_NET_INET) < 0) {
        pspDebugScreenPrintf("NET_INET failed!\n");
        sceKernelDelayThread(3 * 1000 * 1000);
        return NET_ERROR_INIT;
    }
    pspDebugScreenPrintf("  NET_INET loaded\n");

    if (pspSdkInetInit() < 0) {
        pspDebugScreenPrintf("pspSdkInetInit failed!\n");
        sceKernelDelayThread(3 * 1000 * 1000);
        return NET_ERROR_INIT;
    }
    pspDebugScreenPrintf("  Network stack initialized\n");

    sceKernelDelayThread(500 * 1000);
    net_modules_loaded = 1;
    return 0;
}

int net_init(void) {
    int ret;

    if (net_initialized) return 0;

    ret = load_net_modules();
    if (ret < 0) return ret;

    // Let user select WiFi connection
    int conn = net_select_connection();
    if (conn == 0) return NET_ERROR_CONNECT;

    // Get connection name for display
    netData data;
    char profileName[64] = "Unknown";
    memset(&data, 0, sizeof(data));
    if (sceUtilityGetNetParam(conn, PSP_NETPARAM_NAME, &data) == 0) {
        strncpy(profileName, data.asString, sizeof(profileName) - 1);
    }

    pspDebugScreenClear();
    pspDebugScreenSetXY(0, 0);
    pspDebugScreenPrintf("Connecting to %s...\n", profileName);

    ret = sceNetApctlConnect(conn);
    if (ret < 0) {
        pspDebugScreenPrintf("Connection failed: 0x%08X\n", ret);
        sceKernelDelayThread(2 * 1000 * 1000);
        return NET_ERROR_CONNECT;
    }

    // Wait for connection
    int state = 0;
    int stateLast = -1;
    int timeout = 0;
    while (timeout < 200) {  // 200 * 50ms = 10 seconds
        ret = sceNetApctlGetState(&state);
        if (ret < 0) {
            pspDebugScreenPrintf("\nError: 0x%08X\n", ret);
            sceNetApctlDisconnect();
            sceKernelDelayThread(2 * 1000 * 1000);
            return NET_ERROR_CONNECT;
        }
        if (state != stateLast) {
            pspDebugScreenPrintf(".");
            stateLast = state;
        }
        if (state == 4) break;
        sceKernelDelayThread(50 * 1000);
        timeout++;
    }

    if (state != 4) {
        pspDebugScreenPrintf("\nConnection timeout!\n");
        sceNetApctlDisconnect();
        sceKernelDelayThread(2 * 1000 * 1000);
        return NET_ERROR_TIMEOUT;
    }

    // Show IP address
    union SceNetApctlInfo info;
    if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) == 0) {
        pspDebugScreenPrintf(" Connected!\nIP: %s\n", info.ip);
    } else {
        pspDebugScreenPrintf(" Connected!\n");
    }
    sceKernelDelayThread(1 * 1000 * 1000);

    net_initialized = 1;
    return NET_OK;
}

void net_shutdown(void) {
    if (!net_initialized) return;
    sceNetApctlDisconnect();
    net_initialized = 0;
}

int net_is_connected(void) {
    if (!net_initialized) return 0;
    int state = 0;
    sceNetApctlGetState(&state);
    return state == 4;
}

int net_fetch_saves(SaveList *list) {
    uint8_t *response = NULL;
    uint32_t response_len = 0;

    int status = http_request("GET", "/saves", NULL, 0, &response, &response_len);
    if (status < 0) return status;
    if (status != 200) {
        if (response) free(response);
        return NET_ERROR_HTTP;
    }

    memset(list, 0, sizeof(*list));

    char *json = (char*)response;
    char *saves_array = strstr(json, "\"saves\"");
    if (!saves_array) {
        free(response);
        return NET_ERROR_HTTP;
    }

    char *arr_start = strchr(saves_array, '[');
    if (!arr_start) {
        free(response);
        return NET_ERROR_HTTP;
    }

    char *entry = arr_start;
    while ((entry = strchr(entry, '{')) != NULL && list->count < MAX_SAVES) {
        SaveEntry *save = &list->entries[list->count];

        json_get_string(entry, "game_id", save->game_id, GAME_ID_LEN);
        json_get_string(entry, "title", save->title, TITLE_LEN);
        json_get_string(entry, "hash", save->hash, HASH_LEN);
        save->modified = (uint64_t)json_get_int(entry, "modified");
        save->size = (uint32_t)json_get_int(entry, "size");
        save->exists_remote = 1;
        save->exists_local = 0;
        save->action = SYNC_ACTION_NONE;

        if (save->game_id[0]) {
            list->count++;
        }

        entry++;
    }

    free(response);
    return NET_OK;
}

int net_download_save(const char *game_id, uint8_t **buffer, uint32_t *size) {
    char path[128];
    snprintf(path, sizeof(path), "/saves/%s", game_id);

    int status = http_request("GET", path, NULL, 0, buffer, size);
    if (status < 0) return status;
    if (status != 200) {
        if (*buffer) {
            free(*buffer);
            *buffer = NULL;
        }
        return NET_ERROR_HTTP;
    }

    return NET_OK;
}

int net_upload_save(const char *game_id, const uint8_t *buffer, uint32_t size, uint64_t modified) {
    char path[128];
    uint8_t *response = NULL;
    uint32_t response_len = 0;

    snprintf(path, sizeof(path), "/saves/%s?modified=%llu", game_id, modified);

    int status = http_request("PUT", path, buffer, size, &response, &response_len);

    if (status < 0) {
        pspDebugScreenPrintf("    HTTP error: %d\n", status);
        if (response) free(response);
        return status;
    }

    if (status != 200 && status != 201) {
        pspDebugScreenPrintf("    Server error %d", status);
        if (response && response_len > 0) {
            // Try to show error message (truncate if too long)
            char err_msg[64];
            int len = response_len < 60 ? response_len : 60;
            memcpy(err_msg, response, len);
            err_msg[len] = '\0';
            pspDebugScreenPrintf(": %s", err_msg);
        }
        pspDebugScreenPrintf("\n");
        if (response) free(response);
        return status;  // Return actual HTTP status code
    }

    if (response) free(response);
    return NET_OK;
}

int net_delete_save(const char *game_id) {
    char path[128];
    snprintf(path, sizeof(path), "/saves/%s", game_id);

    int status = http_request("DELETE", path, NULL, 0, NULL, NULL);
    if (status < 0) return status;
    if (status != 200 && status != 204) return NET_ERROR_HTTP;

    return NET_OK;
}
