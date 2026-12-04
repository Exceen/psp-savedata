#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <curl/curl.h>

#include "net.h"
#include "config.h"

// Decode JSON escape sequences in place
static void json_unescape(char *str) {
    char *src = str;
    char *dst = str;

    while (*src) {
        if (*src == '\\' && *(src + 1)) {
            src++;
            switch (*src) {
                case 'n': *dst++ = ' '; src++; break;  // Replace newline with space
                case 'r': src++; break;                 // Skip carriage return
                case 't': *dst++ = ' '; src++; break;  // Replace tab with space
                case '\\': *dst++ = '\\'; src++; break;
                case '"': *dst++ = '"'; src++; break;
                case 'u':
                    // Unicode escape \uXXXX
                    if (src[1] && src[2] && src[3] && src[4]) {
                        char hex[5] = {src[1], src[2], src[3], src[4], 0};
                        unsigned int codepoint = (unsigned int)strtoul(hex, NULL, 16);
                        src += 5;

                        // Convert to UTF-8
                        if (codepoint < 0x80) {
                            *dst++ = (char)codepoint;
                        } else if (codepoint < 0x800) {
                            *dst++ = (char)(0xC0 | (codepoint >> 6));
                            *dst++ = (char)(0x80 | (codepoint & 0x3F));
                        } else {
                            *dst++ = (char)(0xE0 | (codepoint >> 12));
                            *dst++ = (char)(0x80 | ((codepoint >> 6) & 0x3F));
                            *dst++ = (char)(0x80 | (codepoint & 0x3F));
                        }
                    } else {
                        *dst++ = *src++;
                    }
                    break;
                default:
                    *dst++ = *src++;
                    break;
            }
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
}

// Response buffer for curl
typedef struct {
    uint8_t *data;
    size_t size;
    size_t capacity;
} ResponseBuffer;

static size_t write_callback(void *contents, size_t size, size_t nmemb, void *userp) {
    size_t realsize = size * nmemb;
    ResponseBuffer *buf = (ResponseBuffer *)userp;

    // Grow buffer if needed
    if (buf->size + realsize + 1 > buf->capacity) {
        size_t new_capacity = buf->capacity * 2;
        if (new_capacity < buf->size + realsize + 1) {
            new_capacity = buf->size + realsize + 1;
        }
        uint8_t *new_data = realloc(buf->data, new_capacity);
        if (!new_data) {
            return 0;
        }
        buf->data = new_data;
        buf->capacity = new_capacity;
    }

    memcpy(&buf->data[buf->size], contents, realsize);
    buf->size += realsize;
    buf->data[buf->size] = 0;

    return realsize;
}

int net_init(void) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    return 0;
}

void net_shutdown(void) {
    curl_global_cleanup();
}

static int fetch_list(const char *endpoint, SaveList *list) {
    CURL *curl;
    CURLcode res;
    char url[512];
    struct curl_slist *headers = NULL;
    char auth_header[256];
    ResponseBuffer response = {0};

    memset(list, 0, sizeof(*list));

    response.data = malloc(4096);
    if (!response.data) return NET_ERROR_INIT;
    response.capacity = 4096;
    response.size = 0;

    curl = curl_easy_init();
    if (!curl) {
        free(response.data);
        return NET_ERROR_INIT;
    }

    snprintf(url, sizeof(url), "http://%s:%d/%s", g_config.host, g_config.port, endpoint);
    snprintf(auth_header, sizeof(auth_header), "X-API-Key: %s", g_config.api_key);

    headers = curl_slist_append(headers, auth_header);

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, HTTP_TIMEOUT);

    res = curl_easy_perform(curl);

    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        free(response.data);
        return NET_ERROR_CONNECT;
    }

    if (http_code != 200) {
        free(response.data);
        return http_code;
    }

    // Parse JSON response (simple parser for our format)
    // Format: [{"game_id":"...","hash":"...","modified":123,"size":456}, ...]
    char *ptr = (char *)response.data;

    while (*ptr && list->count < MAX_SAVES) {
        // Find game_id
        char *game_id_start = strstr(ptr, "\"game_id\":\"");
        if (!game_id_start) break;
        game_id_start += 11;
        char *game_id_end = strchr(game_id_start, '"');
        if (!game_id_end) break;

        SaveEntry *entry = &list->entries[list->count];
        int len = game_id_end - game_id_start;
        if (len >= GAME_ID_LEN) len = GAME_ID_LEN - 1;
        strncpy(entry->game_id, game_id_start, len);
        entry->game_id[len] = '\0';

        // Find hash
        char *hash_start = strstr(game_id_end, "\"hash\":\"");
        if (hash_start) {
            hash_start += 8;
            char *hash_end = strchr(hash_start, '"');
            if (hash_end) {
                len = hash_end - hash_start;
                if (len >= HASH_LEN) len = HASH_LEN - 1;
                strncpy(entry->hash, hash_start, len);
                entry->hash[len] = '\0';
            }
        }

        // Find modified
        char *mod_start = strstr(game_id_end, "\"modified\":");
        if (mod_start) {
            mod_start += 11;
            entry->modified = strtoull(mod_start, NULL, 10);
        }

        // Find size
        char *size_start = strstr(game_id_end, "\"size\":");
        if (size_start) {
            size_start += 7;
            entry->size = strtoul(size_start, NULL, 10);
        }

        // Find title (optional)
        char *title_start = strstr(game_id_end, "\"title\":\"");
        if (title_start) {
            title_start += 9;
            // Find end quote (but not escaped quotes)
            char *title_end = title_start;
            while (*title_end && !(*title_end == '"' && *(title_end - 1) != '\\')) {
                title_end++;
            }
            if (*title_end == '"') {
                len = title_end - title_start;
                if (len >= TITLE_LEN) len = TITLE_LEN - 1;
                strncpy(entry->title, title_start, len);
                entry->title[len] = '\0';
                json_unescape(entry->title);
            }
        }

        entry->exists_remote = 1;
        list->count++;

        ptr = game_id_end + 1;
    }

    free(response.data);
    return 0;
}

static int upload(const char *endpoint, const char *content_type, const char *game_id,
                  const uint8_t *data, uint32_t size, uint64_t modified) {
    CURL *curl;
    CURLcode res;
    char url[512];
    struct curl_slist *headers = NULL;
    char auth_header[256];
    ResponseBuffer response = {0};

    response.data = malloc(1024);
    if (!response.data) return NET_ERROR_INIT;
    response.capacity = 1024;
    response.size = 0;

    curl = curl_easy_init();
    if (!curl) {
        free(response.data);
        return NET_ERROR_INIT;
    }

    // Send timestamp as query parameter (like PSP does)
    snprintf(url, sizeof(url), "http://%s:%d/%s/%s?modified=%llu",
             g_config.host, g_config.port, endpoint, game_id, (unsigned long long)modified);
    snprintf(auth_header, sizeof(auth_header), "X-API-Key: %s", g_config.api_key);

    headers = curl_slist_append(headers, auth_header);
    char type_header[128];
    snprintf(type_header, sizeof(type_header), "Content-Type: %s", content_type);
    headers = curl_slist_append(headers, type_header);

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, data);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, size);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, HTTP_TIMEOUT);

    res = curl_easy_perform(curl);

    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    free(response.data);

    if (res != CURLE_OK) {
        return NET_ERROR_CONNECT;
    }

    if (http_code >= 200 && http_code < 300) {
        return 0;
    }

    return http_code;
}

static int download(const char *endpoint, const char *game_id, uint8_t **data, uint32_t *size) {
    CURL *curl;
    CURLcode res;
    char url[512];
    struct curl_slist *headers = NULL;
    char auth_header[256];
    ResponseBuffer response = {0};

    response.data = malloc(65536);
    if (!response.data) return NET_ERROR_INIT;
    response.capacity = 65536;
    response.size = 0;

    curl = curl_easy_init();
    if (!curl) {
        free(response.data);
        return NET_ERROR_INIT;
    }

    snprintf(url, sizeof(url), "http://%s:%d/%s/%s", g_config.host, g_config.port, endpoint, game_id);
    snprintf(auth_header, sizeof(auth_header), "X-API-Key: %s", g_config.api_key);

    headers = curl_slist_append(headers, auth_header);

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, HTTP_TIMEOUT);

    res = curl_easy_perform(curl);

    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        free(response.data);
        return NET_ERROR_CONNECT;
    }

    if (http_code != 200) {
        free(response.data);
        return http_code;
    }

    *data = response.data;
    *size = response.size;

    return 0;
}

int net_fetch_saves(SaveList *list) {
    return fetch_list("saves", list);
}

int net_upload_save(const char *game_id, const uint8_t *data, uint32_t size, uint64_t modified) {
    return upload("saves", "application/zip", game_id, data, size, modified);
}

int net_download_save(const char *game_id, uint8_t **data, uint32_t *size) {
    return download("saves", game_id, data, size);
}

int net_fetch_files(SaveList *list) {
    return fetch_list("files", list);
}

int net_upload_file(const char *name, const uint8_t *data, uint32_t size, uint64_t modified) {
    return upload("files", "application/octet-stream", name, data, size, modified);
}

int net_download_file(const char *name, uint8_t **data, uint32_t *size) {
    return download("files", name, data, size);
}

int net_fetch_folders(SaveList *list) {
    return fetch_list("folders", list);
}

int net_upload_folder(const char *name, const uint8_t *zip, uint32_t size, uint64_t modified) {
    return upload("folders", "application/zip", name, zip, size, modified);
}

int net_download_folder(const char *name, uint8_t **zip, uint32_t *size) {
    return download("folders", name, zip, size);
}
