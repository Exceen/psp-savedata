#include <pspkernel.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psphttp.h>
#include <psputility.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "config.h"
#include "net.h"

static int net_initialized = 0;
static int http_template = -1;

// Simple JSON parser helpers (minimal, assumes well-formed JSON from our server)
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

int net_init(void) {
    int ret;

    if (net_initialized) return 0;

    ret = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    if (ret < 0 && ret != 0x80111102) return NET_ERROR_INIT;  // Already loaded is OK

    ret = sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
    if (ret < 0 && ret != 0x80111102) return NET_ERROR_INIT;

    ret = sceUtilityLoadNetModule(PSP_NET_MODULE_PARSEURI);
    if (ret < 0 && ret != 0x80111102) return NET_ERROR_INIT;

    ret = sceUtilityLoadNetModule(PSP_NET_MODULE_PARSEHTTP);
    if (ret < 0 && ret != 0x80111102) return NET_ERROR_INIT;

    ret = sceUtilityLoadNetModule(PSP_NET_MODULE_HTTP);
    if (ret < 0 && ret != 0x80111102) return NET_ERROR_INIT;

    ret = sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024);
    if (ret < 0) return NET_ERROR_INIT;

    ret = sceNetInetInit();
    if (ret < 0) return NET_ERROR_INIT;

    ret = sceNetApctlInit(0x8000, 48);
    if (ret < 0) return NET_ERROR_INIT;

    // Connect to first available access point (connection 1)
    ret = sceNetApctlConnect(1);
    if (ret < 0) return NET_ERROR_CONNECT;

    // Wait for connection
    int state = 0;
    int timeout = 0;
    while (timeout < 30) {
        ret = sceNetApctlGetState(&state);
        if (ret < 0) return NET_ERROR_CONNECT;
        if (state == 4) break;  // Connected
        sceKernelDelayThread(1000 * 1000);  // 1 second
        timeout++;
    }

    if (state != 4) return NET_ERROR_TIMEOUT;

    // Initialize HTTP
    ret = sceHttpInit(256 * 1024);
    if (ret < 0) return NET_ERROR_HTTP;

    http_template = sceHttpCreateTemplate("SaveDataSync/1.0", 1, 1);
    if (http_template < 0) return NET_ERROR_HTTP;

    sceHttpSetResolveTimeOut(http_template, HTTP_TIMEOUT * 1000 * 1000);
    sceHttpSetRecvTimeOut(http_template, HTTP_TIMEOUT * 1000 * 1000);
    sceHttpSetSendTimeOut(http_template, HTTP_TIMEOUT * 1000 * 1000);

    net_initialized = 1;
    return NET_OK;
}

void net_shutdown(void) {
    if (!net_initialized) return;

    if (http_template >= 0) {
        sceHttpDeleteTemplate(http_template);
        http_template = -1;
    }

    sceHttpEnd();
    sceNetApctlDisconnect();
    sceNetApctlTerm();
    sceNetInetTerm();
    sceNetTerm();

    net_initialized = 0;
}

int net_is_connected(void) {
    if (!net_initialized) return 0;
    int state = 0;
    sceNetApctlGetState(&state);
    return state == 4;
}

static int http_request(const char *method, const char *path,
                        const uint8_t *body, uint32_t body_len,
                        uint8_t **response, uint32_t *response_len) {
    char url[512];
    snprintf(url, sizeof(url), "http://%s:%d%s", SERVER_HOST, SERVER_PORT, path);

    int conn = sceHttpCreateConnectionWithURL(http_template, url, 0);
    if (conn < 0) return NET_ERROR_HTTP;

    int req = sceHttpCreateRequestWithURL(conn,
        strcmp(method, "GET") == 0 ? PSP_HTTP_METHOD_GET :
        strcmp(method, "PUT") == 0 ? PSP_HTTP_METHOD_PUT :
        strcmp(method, "DELETE") == 0 ? PSP_HTTP_METHOD_DELETE :
        PSP_HTTP_METHOD_POST,
        url, body_len);
    if (req < 0) {
        sceHttpDeleteConnection(conn);
        return NET_ERROR_HTTP;
    }

    // Add API key header
    sceHttpAddExtraHeader(req, "X-API-Key", API_KEY, 0);

    if (body && body_len > 0) {
        sceHttpAddExtraHeader(req, "Content-Type", "application/octet-stream", 0);
    }

    int ret = sceHttpSendRequest(req, (void*)body, body_len);
    if (ret < 0) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        return NET_ERROR_HTTP;
    }

    unsigned int status_code;
    ret = sceHttpGetStatusCode(req, &status_code);
    if (ret < 0) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        return NET_ERROR_HTTP;
    }

    if (status_code == 401 || status_code == 403) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        return NET_ERROR_AUTH;
    }

    // Read response if requested
    if (response && response_len) {
        uint64_t content_length = 0;
        sceHttpGetContentLength(req, &content_length);

        // Allocate buffer (with reasonable max)
        if (content_length == 0 || content_length > 16 * 1024 * 1024) {
            content_length = HTTP_BUFFER_SIZE;  // Default/max buffer
        }

        *response = malloc((size_t)content_length + 1);
        if (!*response) {
            sceHttpDeleteRequest(req);
            sceHttpDeleteConnection(conn);
            return NET_ERROR_HTTP;
        }

        uint32_t total_read = 0;
        while (1) {
            uint8_t buf[4096];
            int read = sceHttpReadData(req, buf, sizeof(buf));
            if (read < 0) {
                free(*response);
                *response = NULL;
                sceHttpDeleteRequest(req);
                sceHttpDeleteConnection(conn);
                return NET_ERROR_HTTP;
            }
            if (read == 0) break;

            if (total_read + read > content_length) {
                // Reallocate if needed
                content_length = total_read + read + HTTP_BUFFER_SIZE;
                uint8_t *new_buf = realloc(*response, (size_t)content_length + 1);
                if (!new_buf) {
                    free(*response);
                    *response = NULL;
                    sceHttpDeleteRequest(req);
                    sceHttpDeleteConnection(conn);
                    return NET_ERROR_HTTP;
                }
                *response = new_buf;
            }

            memcpy(*response + total_read, buf, read);
            total_read += read;
        }

        (*response)[total_read] = '\0';
        *response_len = total_read;
    }

    sceHttpDeleteRequest(req);
    sceHttpDeleteConnection(conn);

    return (int)status_code;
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

    // Parse JSON response
    memset(list, 0, sizeof(*list));

    char *json = (char*)response;
    char *saves_array = strstr(json, "\"saves\"");
    if (!saves_array) {
        free(response);
        return NET_ERROR_HTTP;
    }

    // Find array start
    char *arr_start = strchr(saves_array, '[');
    if (!arr_start) {
        free(response);
        return NET_ERROR_HTTP;
    }

    // Parse each save entry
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
    if (status != 200 && status != 201) return NET_ERROR_HTTP;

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
