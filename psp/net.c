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
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>

#include "config.h"
#include "net.h"
#include "ui.h"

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
        return NET_ERROR_HTTP;
    }

    // Create socket
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        return NET_ERROR_HTTP;
    }

    // Set timeout
    struct timeval tv;
    tv.tv_sec = HTTP_TIMEOUT;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    // Optimize socket for better throughput
    int bufsize = 32 * 1024;  // 32KB buffers
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));
    int nodelay = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    // Connect
    struct sockaddr_in server;
    memset(&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_port = htons(g_config.port);
    server.sin_addr = server_addr;

    if (connect(sock, (struct sockaddr*)&server, sizeof(server)) < 0) {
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
            "Content-Length: %lu\r\n"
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
        goto cleanup;
    }

    // Send body if present (in 8KB chunks for optimal throughput)
    if (body && body_len > 0) {
        uint32_t sent = 0;
        const uint32_t chunk_size = 8 * 1024;
        while (sent < body_len) {
            uint32_t to_send = body_len - sent;
            if (to_send > chunk_size) to_send = chunk_size;
            int n = send(sock, body + sent, to_send, 0);
            if (n <= 0) {
                goto cleanup;
            }
            sent += n;
        }
    }

    // Read response headers first
    char resp_header_buf[2048];
    int resp_header_len = 0;
    int bytes;
    char *header_end = NULL;

    // Read in chunks until we find \r\n\r\n (end of headers)
    while (resp_header_len < (int)sizeof(resp_header_buf) - 1) {
        bytes = recv(sock, resp_header_buf + resp_header_len,
                     sizeof(resp_header_buf) - 1 - resp_header_len, 0);
        if (bytes <= 0) break;
        resp_header_len += bytes;
        resp_header_buf[resp_header_len] = '\0';

        header_end = strstr(resp_header_buf, "\r\n\r\n");
        if (header_end) break;
    }

    if (resp_header_len == 0 || !header_end) {
        goto cleanup;
    }

    // Calculate how much body data we already read (if any)
    int header_size = (header_end + 4) - resp_header_buf;
    int body_already_read = resp_header_len - header_size;

    // Parse HTTP status code
    int status_code = 0;
    if (strncmp(resp_header_buf, "HTTP/", 5) == 0) {
        char *status_str = strchr(resp_header_buf, ' ');
        if (status_str) {
            status_code = atoi(status_str + 1);
        }
    }

    // Get Content-Length if present (header names are case-insensitive)
    uint32_t content_length = 0;
    int has_content_length = 0;
    for (char *line = resp_header_buf; line && line < header_end; ) {
        const char *name = "content-length:";
        int i = 0;
        while (name[i] && (line[i] | 0x20) == name[i]) i++;
        if (!name[i]) {
            content_length = (uint32_t)atoi(line + i);
            has_content_length = 1;
            break;
        }
        line = strstr(line, "\r\n");
        if (line) line += 2;
    }

    if (status_code == 401 || status_code == 403) {
        ret = NET_ERROR_AUTH;
        goto cleanup;
    }

    // A 200 reply whose body we need must say how long it is (no chunked replies)
    // and must not be empty, otherwise a download would look like an empty file
    if (response && response_len && status_code == 200 && (!has_content_length || content_length == 0)) {
        goto cleanup;
    }

    // Read body if needed
    if (response && response_len && content_length > 0) {
        resp_buf = malloc(content_length + 1);
        if (!resp_buf) {
            goto cleanup;
        }

        uint32_t total_read = 0;

        // First, copy any body data already read with headers
        if (body_already_read > 0) {
            int to_copy = body_already_read;
            if ((uint32_t)to_copy > content_length) to_copy = content_length;
            memcpy(resp_buf, header_end + 4, to_copy);
            total_read = to_copy;
        }

        // Read remaining body from socket
        while (total_read < content_length) {
            bytes = recv(sock, resp_buf + total_read, content_length - total_read, 0);
            if (bytes <= 0) break;
            total_read += bytes;
        }

        // Connection dropped or timed out before the whole body arrived
        if (total_read != content_length) {
            goto cleanup;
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
    int row = 3;

    ui_clear();
    ui_set_color(COLOR_CYAN);
    ui_print(0, 0, "Select WiFi Network");
    ui_set_color(COLOR_WHITE);

    for (int i = 1; i <= 10; i++) {
        if (sceUtilityCheckNetParam(i) != 0) continue;

        netData data;
        memset(&data, 0, sizeof(data));
        if (sceUtilityGetNetParam(i, PSP_NETPARAM_NAME, &data) == 0) {
            if (i == selected) {
                ui_set_color(COLOR_GREEN);
                ui_printf(2, row, "> %s", data.asString);
            } else {
                ui_set_color(COLOR_WHITE);
                ui_printf(2, row, "  %s", data.asString);
            }
            row++;
            count++;
        }
    }

    if (count == 0) {
        ui_set_color(COLOR_RED);
        ui_print(0, 3, "No WiFi connections configured!");
        ui_set_color(COLOR_WHITE);
        ui_print(0, 5, "Go to PSP Settings > Network Settings");
    }

    ui_status("UP/DOWN: Select   X: Connect   O: Cancel");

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
        list_connections(0);
        sceKernelDelayThread(3 * 1000 * 1000);
        return 0;
    }

    list_connections(selected);

    while (1) {
        sceCtrlReadBufferPositive(&ctrl, 1);

        if ((ctrl.Buttons & PSP_CTRL_UP) && !(ctrl_old.Buttons & PSP_CTRL_UP)) {
            int next = find_next_connection(selected, -1);
            if (next != selected) {
                selected = next;
                list_connections(selected);
            }
        }

        if ((ctrl.Buttons & PSP_CTRL_DOWN) && !(ctrl_old.Buttons & PSP_CTRL_DOWN)) {
            int next = find_next_connection(selected, 1);
            if (next != selected) {
                selected = next;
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

// Load network modules
static int load_net_modules(void) {
    if (net_modules_loaded) return 0;

    ui_clear();
    ui_set_color(COLOR_CYAN);
    ui_print(0, 0, "Initializing Network");
    ui_set_color(COLOR_WHITE);

    ui_print(0, 2, "Loading modules...");

    if (sceUtilityLoadModule(PSP_MODULE_NET_COMMON) < 0) {
        ui_error("Failed to load network module");
        return NET_ERROR_INIT;
    }

    if (sceUtilityLoadModule(PSP_MODULE_NET_INET) < 0) {
        ui_error("Failed to load network module");
        return NET_ERROR_INIT;
    }

    if (pspSdkInetInit() < 0) {
        ui_error("Failed to initialize network");
        return NET_ERROR_INIT;
    }

    sceKernelDelayThread(300 * 1000);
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

    ui_clear();
    ui_set_color(COLOR_CYAN);
    ui_print(0, 0, "Connecting");
    ui_set_color(COLOR_WHITE);
    ui_printf(0, 2, "Network: %s", profileName);
    ui_status("O: Cancel");

    // Try to connect up to max_attempts times, O cancels while waiting
    const int max_attempts = 5;
    const char *progress = "|/-\\";
    const char *last_error = "Connection failed";
    int result = NET_ERROR_CONNECT;
    int state = 0;
    uint32_t btn_old = ui_read_buttons();
    int cancelled = 0;

    for (int attempt = 1; attempt <= max_attempts && !cancelled; attempt++) {
        ui_printf(0, 4, "Please wait... (attempt %d/%d)   ", attempt, max_attempts);

        state = 0;
        if (sceNetApctlConnect(conn) < 0) {
            last_error = "Connection failed";
            result = NET_ERROR_CONNECT;
        } else {
            // Wait for connection with progress indicator
            int timeout = 0;
            while (timeout < 200) {  // 200 * 50ms = 10 seconds
                uint32_t btn = ui_read_buttons();
                if ((btn & PSP_CTRL_CIRCLE) && !(btn_old & PSP_CTRL_CIRCLE)) {
                    cancelled = 1;
                    break;
                }
                btn_old = btn;

                if (sceNetApctlGetState(&state) < 0) {
                    last_error = "Connection error";
                    result = NET_ERROR_CONNECT;
                    break;
                }

                // Show spinner
                ui_printf(14, 4, "%c", progress[timeout % 4]);

                if (state == 4) break;
                sceKernelDelayThread(50 * 1000);
                timeout++;
            }
            if (state == 4) break;
            if (timeout >= 200) {
                last_error = "Connection timeout";
                result = NET_ERROR_TIMEOUT;
            }
        }

        // Reset the connection before the next attempt
        sceNetApctlDisconnect();
        if (!cancelled && attempt < max_attempts) {
            sceKernelDelayThread(1000 * 1000);
        }
    }

    if (state != 4) {
        if (cancelled) {
            ui_error("Connection cancelled");
            return NET_ERROR_CONNECT;
        }
        ui_error(last_error);
        return result;
    }

    // Show success with IP
    ui_set_color(COLOR_GREEN);
    ui_printf(0, 4, "%-40s", "Connected!");
    ui_set_color(COLOR_WHITE);

    union SceNetApctlInfo info;
    if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) == 0) {
        ui_printf(0, 6, "IP: %s", info.ip);
    }

    sceKernelDelayThread(800 * 1000);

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
    snprintf(path, sizeof(path), "/saves/%s?modified=%llu", game_id, modified);

    int status = http_request("PUT", path, buffer, size, NULL, NULL);
    if (status < 0) return status;
    if (status != 200 && status != 201) return status;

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

// GET <endpoint> (/files or /folders) into list
static int fetch_file_list(const char *endpoint, SaveList *list) {
    uint8_t *response = NULL;
    uint32_t response_len = 0;

    int status = http_request("GET", endpoint, NULL, 0, &response, &response_len);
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

int net_fetch_files(SaveList *list) {
    return fetch_file_list("/files", list);
}

int net_fetch_folders(SaveList *list) {
    return fetch_file_list("/folders", list);
}

// GET <endpoint>/<name> (/files or /folders)
static int download_from(const char *endpoint, const char *name, uint8_t **buffer, uint32_t *size) {
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", endpoint, name);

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

// PUT <endpoint>/<name> (/files or /folders)
static int upload_to(const char *endpoint, const char *name, const uint8_t *data, uint32_t size, uint64_t modified) {
    char path[128];
    snprintf(path, sizeof(path), "%s/%s?modified=%llu", endpoint, name, modified);

    int status = http_request("PUT", path, data, size, NULL, NULL);
    if (status < 0) return status;
    if (status != 200 && status != 201) return status;

    return NET_OK;
}

int net_download_file(const char *name, uint8_t **buffer, uint32_t *size) {
    return download_from("/files", name, buffer, size);
}

int net_upload_file(const char *name, const uint8_t *data, uint32_t size, uint64_t modified) {
    return upload_to("/files", name, data, size, modified);
}

int net_download_folder(const char *name, uint8_t **buffer, uint32_t *size) {
    return download_from("/folders", name, buffer, size);
}

int net_upload_folder(const char *name, const uint8_t *zip, uint32_t size, uint64_t modified) {
    return upload_to("/folders", name, zip, size, modified);
}
