#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"
#include "files.h"
#include "saves.h"
#include "net.h"

#define FILES_CONFIG_FILENAME "savedata-sync-files.conf"
// key=server timestamp of the last sync, the files' counterpart of a save's .sync_mtime
#define FILES_STATE_FILENAME "savedata-sync-files.state"

#define MAX_FILE_ENTRIES 32

typedef struct {
    char key[GAME_ID_LEN];
    char path[MAX_PATH_LEN];
} FileEntry;

static FileEntry file_entries[MAX_FILE_ENTRIES];
static int file_entries_count = 0;

static void trim(char *str) {
    char *start = str;
    while (*start == ' ' || *start == '\t') start++;
    if (start != str) memmove(str, start, strlen(start) + 1);

    int len = strlen(str);
    while (len > 0 && (str[len-1] == ' ' || str[len-1] == '\t' ||
                       str[len-1] == '\r' || str[len-1] == '\n')) {
        str[--len] = '\0';
    }
}

static const char *find_path(const char *key) {
    for (int i = 0; i < file_entries_count; i++) {
        if (strcmp(file_entries[i].key, key) == 0) return file_entries[i].path;
    }
    return NULL;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

int files_load_config(void) {
    char config_path[MAX_PATH_LEN];
    config_get_path(config_path, sizeof(config_path), FILES_CONFIG_FILENAME);

    file_entries_count = 0;
    FILE *fp = fopen(config_path, "r");
    if (!fp) return 0;

    char line[MAX_PATH_LEN + GAME_ID_LEN];
    while (fgets(line, sizeof(line), fp) && file_entries_count < MAX_FILE_ENTRIES) {
        trim(line);
        if (line[0] == '#' || line[0] == '\0') continue;

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *path = eq + 1;
        trim(key);
        trim(path);
        if (!key[0] || !path[0]) continue;

        FileEntry *fe = &file_entries[file_entries_count];
        strncpy(fe->key, key, GAME_ID_LEN - 1);
        fe->key[GAME_ID_LEN - 1] = '\0';
        config_expand_path(fe->path, sizeof(fe->path), path);
        file_entries_count++;
    }
    fclose(fp);

    return file_entries_count;
}

// ----------------------------------------------------------------------------
// Last-sync timestamps (savedata-sync-files.state)
// ----------------------------------------------------------------------------

static uint64_t state_get(const char *key) {
    char state_path[MAX_PATH_LEN];
    config_get_path(state_path, sizeof(state_path), FILES_STATE_FILENAME);

    FILE *fp = fopen(state_path, "r");
    if (!fp) return 0;

    char line[256];
    uint64_t val = 0;
    size_t key_len = strlen(key);
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, key, key_len) == 0 && line[key_len] == '=') {
            val = strtoull(line + key_len + 1, NULL, 10);
            break;
        }
    }
    fclose(fp);
    return val;
}

static void state_set(const char *key, uint64_t value) {
    char state_path[MAX_PATH_LEN];
    config_get_path(state_path, sizeof(state_path), FILES_STATE_FILENAME);

    // Keep the other keys' lines
    char lines[MAX_FILE_ENTRIES * 2][256];
    int count = 0;
    size_t key_len = strlen(key);
    FILE *fp = fopen(state_path, "r");
    if (fp) {
        while (count < MAX_FILE_ENTRIES * 2 && fgets(lines[count], sizeof(lines[count]), fp)) {
            if (strncmp(lines[count], key, key_len) == 0 && lines[count][key_len] == '=') continue;
            if (lines[count][0] == '\n' || lines[count][0] == '\0') continue;
            count++;
        }
        fclose(fp);
    }

    fp = fopen(state_path, "w");
    if (!fp) return;
    for (int i = 0; i < count; i++) fputs(lines[i], fp);
    fprintf(fp, "%s=%llu\n", key, (unsigned long long)value);
    fclose(fp);
}

// ----------------------------------------------------------------------------

int files_scan_local(SaveList *list) {
    memset(list, 0, sizeof(*list));

    for (int i = 0; i < file_entries_count && list->count < MAX_SAVES; i++) {
        FileEntry *fe = &file_entries[i];
        struct stat st;
        if (stat(fe->path, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        SaveEntry *e = &list->entries[list->count];
        strncpy(e->game_id, fe->key, GAME_ID_LEN - 1);
        strncpy(e->title, base_name(fe->path), TITLE_LEN - 1);
        if (saves_hash_file(fe->path, e->hash) != 0) continue;
        e->size = (uint32_t)st.st_size;
        e->modified = unix_to_psp_timestamp(st.st_mtime);
        e->exists_local = 1;
        e->is_file = 1;
        list->count++;
    }

    return 0;
}

static SaveEntry *find_entry(SaveList *list, const char *key) {
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->entries[i].game_id, key) == 0) return &list->entries[i];
    }
    return NULL;
}

int files_compare(SaveList *local, SaveList *remote, SaveList *result) {
    for (int i = 0; i < file_entries_count && result->count < MAX_SAVES; i++) {
        const char *key = file_entries[i].key;
        SaveEntry *l = find_entry(local, key);
        SaveEntry *r = find_entry(remote, key);
        if (!l && !r) continue;

        SaveEntry *e = &result->entries[result->count];
        memset(e, 0, sizeof(*e));
        memcpy(e, l ? l : r, sizeof(SaveEntry));
        strncpy(e->title, base_name(file_entries[i].path), TITLE_LEN - 1);
        e->exists_local = l != NULL;
        e->exists_remote = r != NULL;
        e->is_file = 1;
        e->action = SYNC_ACTION_NONE;

        if (l && !r) {
            e->action = SYNC_ACTION_UPLOAD;
        } else if (!l && r) {
            e->action = SYNC_ACTION_DOWNLOAD;
        } else if (strcmp(l->hash, r->hash) != 0) {
            // Same rules as for saves (sync.c), with the last sync stored in the state file
            uint64_t last_synced = state_get(key);
            if (last_synced > 0 && r->modified > last_synced) {
                e->action = SYNC_ACTION_DOWNLOAD;
                e->modified = r->modified;
            } else if (last_synced > 0) {
                e->action = SYNC_ACTION_UPLOAD;
            } else if (r->modified > l->modified) {
                e->action = SYNC_ACTION_DOWNLOAD;
                e->modified = r->modified;
            } else {
                e->action = SYNC_ACTION_UPLOAD;
            }
        }

        result->count++;
    }

    return 0;
}

static int read_file(const char *path, uint8_t **buffer, uint32_t *size) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (len <= 0) {
        fclose(fp);
        return -1;
    }

    *buffer = malloc(len);
    if (!*buffer) {
        fclose(fp);
        return -1;
    }
    size_t got = fread(*buffer, 1, len, fp);
    fclose(fp);
    if (got != (size_t)len) {
        free(*buffer);
        *buffer = NULL;
        return -1;
    }
    *size = (uint32_t)len;
    return 0;
}

static int write_file(const char *path, const uint8_t *buffer, uint32_t size) {
    // Write to a temp file first so a failed write never leaves a half file behind
    char tmp_path[MAX_PATH_LEN + 8];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return -1;
    size_t written = fwrite(buffer, 1, size, fp);
    if (fclose(fp) != 0 || written != size) {
        remove(tmp_path);
        return -1;
    }
    return rename(tmp_path, path) == 0 ? 0 : -1;
}

int files_sync_entry(SaveEntry *entry, int current, int total, SyncProgressCallback callback) {
    const char *path = find_path(entry->game_id);
    if (!path) return -1;

    uint8_t *buffer = NULL;
    uint32_t size = 0;
    int ret;

    if (entry->action == SYNC_ACTION_UPLOAD) {
        if (callback) callback(current, total, entry->game_id, entry->title, "Uploading");
        if (read_file(path, &buffer, &size) != 0) return -100;
        ret = net_upload_file(entry->game_id, buffer, size, entry->modified);
        free(buffer);
        if (ret == 0) {
            entry->exists_remote = 1;
            entry->action = SYNC_ACTION_NONE;
            state_set(entry->game_id, entry->modified);
        }
        return ret;
    }

    if (entry->action == SYNC_ACTION_DOWNLOAD) {
        if (callback) callback(current, total, entry->game_id, entry->title, "Downloading");
        ret = net_download_file(entry->game_id, &buffer, &size);
        if (ret != 0) return ret;
        ret = write_file(path, buffer, size);
        free(buffer);
        if (ret == 0) {
            entry->exists_local = 1;
            entry->action = SYNC_ACTION_NONE;
            state_set(entry->game_id, entry->modified);
        }
        return ret;
    }

    return -1;
}
