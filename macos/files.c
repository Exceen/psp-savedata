#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <zlib.h>

#include "config.h"
#include "files.h"
#include "saves.h"
#include "net.h"

#define FILES_CONFIG_FILENAME "savedata-sync-files.conf"
// key=<server timestamp of the last sync> <hash of the synced content>, the files' counterpart
// of a save's .sync_mtime (the hash is missing in lines written by older versions)
#define FILES_STATE_FILENAME "savedata-sync-files.state"

#define MAX_FILE_ENTRIES 32

typedef struct {
    char key[GAME_ID_LEN];
    char path[MAX_PATH_LEN];
    int is_folder;  // path ended in '/' or is a directory: synced as one ZIP (/folders)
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

static FileEntry *find_file_entry(const char *key) {
    for (int i = 0; i < file_entries_count; i++) {
        if (strcmp(file_entries[i].key, key) == 0) return &file_entries[i];
    }
    return NULL;
}

int files_has_folders(void) {
    for (int i = 0; i < file_entries_count; i++) {
        if (file_entries[i].is_folder) return 1;
    }
    return 0;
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

        // A trailing '/' marks a folder (needed when it doesn't exist yet), an existing directory is one too
        size_t len = strlen(fe->path);
        struct stat st;
        fe->is_folder = 0;
        if (len > 1 && fe->path[len - 1] == '/') {
            fe->path[len - 1] = '\0';
            fe->is_folder = 1;
        } else if (stat(fe->path, &st) == 0 && S_ISDIR(st.st_mode)) {
            fe->is_folder = 1;
        }
        file_entries_count++;
    }
    fclose(fp);

    return file_entries_count;
}

// ----------------------------------------------------------------------------
// Last-sync timestamps (savedata-sync-files.state)
// ----------------------------------------------------------------------------

// Returns the last sync timestamp; hash_out (HASH_LEN, may be NULL) gets the synced hash or ""
static uint64_t state_get(const char *key, char *hash_out) {
    char state_path[MAX_PATH_LEN];
    config_get_path(state_path, sizeof(state_path), FILES_STATE_FILENAME);

    if (hash_out) hash_out[0] = '\0';
    FILE *fp = fopen(state_path, "r");
    if (!fp) return 0;

    char line[256];
    uint64_t val = 0;
    size_t key_len = strlen(key);
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, key, key_len) == 0 && line[key_len] == '=') {
            char *rest = NULL;
            val = strtoull(line + key_len + 1, &rest, 10);
            if (hash_out && rest && *rest == ' ') {
                rest++;
                int n = 0;
                while (n < HASH_LEN - 1 && rest[n] && rest[n] != '\n' && rest[n] != '\r') {
                    hash_out[n] = rest[n];
                    n++;
                }
                hash_out[n] = '\0';
            }
            break;
        }
    }
    fclose(fp);
    return val;
}

static void state_set(const char *key, uint64_t value, const char *hash) {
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
    fprintf(fp, "%s=%llu %s\n", key, (unsigned long long)value, hash);
    fclose(fp);
}

// ----------------------------------------------------------------------------
// Folders: synced as one ZIP (stored, no compression) with relative paths.
// Hash = SHA256 over every file's relative path + content, sorted by path;
// must match psp/files.c and calculate_folder_hash() in server/app.py.
// Files and folders whose name starts with '.' are left out.
// ----------------------------------------------------------------------------

#define FOLDER_MAX_DEPTH 8

typedef struct {
    char **paths;     // relative paths, '/' separated
    int count;
    int cap;
    uint64_t newest;  // newest PSP-style mtime of all files
    uint32_t total;   // total size of all files
} FolderList;

static void folder_list_free(FolderList *fl) {
    for (int i = 0; i < fl->count; i++) free(fl->paths[i]);
    free(fl->paths);
    memset(fl, 0, sizeof(*fl));
}

static int folder_collect(const char *root, const char *rel, FolderList *fl, int depth) {
    char dirpath[MAX_PATH_LEN * 2];
    char child[MAX_PATH_LEN];
    char full[MAX_PATH_LEN * 2];

    if (depth > FOLDER_MAX_DEPTH) return 0;

    if (rel[0]) snprintf(dirpath, sizeof(dirpath), "%s/%s", root, rel);
    else snprintf(dirpath, sizeof(dirpath), "%s", root);

    DIR *dir = opendir(dirpath);
    if (!dir) return -1;

    int ret = 0;
    struct dirent *de;
    while (ret == 0 && (de = readdir(dir)) != NULL) {
        if (de->d_name[0] == '.') continue;

        int n = rel[0] ? snprintf(child, sizeof(child), "%s/%s", rel, de->d_name)
                       : snprintf(child, sizeof(child), "%s", de->d_name);
        if (n < 0 || n >= (int)sizeof(child)) {
            ret = -1;  // path too long: fail instead of syncing a cut-off name
            break;
        }

        struct stat st;
        snprintf(full, sizeof(full), "%s/%s", root, child);
        if (stat(full, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            if (folder_collect(root, child, fl, depth + 1) < 0) ret = -1;
        } else if (S_ISREG(st.st_mode)) {
            if (fl->count == fl->cap) {
                int cap = fl->cap ? fl->cap * 2 : 32;
                char **paths = realloc(fl->paths, cap * sizeof(char *));
                if (!paths) { ret = -1; break; }
                fl->paths = paths;
                fl->cap = cap;
            }
            fl->paths[fl->count] = strdup(child);
            if (!fl->paths[fl->count]) { ret = -1; break; }
            fl->count++;

            uint64_t ts = unix_to_psp_timestamp(st.st_mtime);
            if (ts > fl->newest) fl->newest = ts;
            fl->total += (uint32_t)st.st_size;
        }
    }
    closedir(dir);
    return ret;
}

static int cmp_paths(const void *a, const void *b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

static int folder_scan(const char *root, FolderList *fl) {
    memset(fl, 0, sizeof(*fl));
    if (folder_collect(root, "", fl, 0) < 0) {
        folder_list_free(fl);
        return -1;
    }
    qsort(fl->paths, fl->count, sizeof(char *), cmp_paths);
    return 0;
}

#define ZIP_LOCAL_HEADER_SIG 0x04034b50
#define ZIP_CENTRAL_HEADER_SIG 0x02014b50
#define ZIP_END_CENTRAL_SIG 0x06054b50

#pragma pack(push, 1)
typedef struct {
    uint32_t signature;
    uint16_t version_needed;
    uint16_t flags;
    uint16_t compression;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t crc32;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint16_t filename_len;
    uint16_t extra_len;
} ZipLocalHeader;

typedef struct {
    uint32_t signature;
    uint16_t version_made;
    uint16_t version_needed;
    uint16_t flags;
    uint16_t compression;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t crc32;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint16_t filename_len;
    uint16_t extra_len;
    uint16_t comment_len;
    uint16_t disk_start;
    uint16_t internal_attr;
    uint32_t external_attr;
    uint32_t local_header_offset;
} ZipCentralHeader;

typedef struct {
    uint32_t signature;
    uint16_t disk_num;
    uint16_t disk_start;
    uint16_t entries_on_disk;
    uint16_t total_entries;
    uint32_t central_size;
    uint32_t central_offset;
    uint16_t comment_len;
} ZipEndCentral;
#pragma pack(pop)

static int read_file(const char *path, uint8_t **buffer, uint32_t *size);

static int folder_pack(const char *root, uint8_t **buffer, uint32_t *size) {
    FolderList fl;
    if (folder_scan(root, &fl) < 0 || fl.count == 0) {
        folder_list_free(&fl);
        return -1;
    }

    uint32_t cap = 0;
    uint32_t used = 0;
    uint8_t *out = NULL;
    uint32_t *offsets = calloc(fl.count, sizeof(uint32_t));
    uint32_t *crcs = calloc(fl.count, sizeof(uint32_t));
    uint32_t *sizes = calloc(fl.count, sizeof(uint32_t));
    char full[MAX_PATH_LEN * 2];
    int ok = offsets && crcs && sizes;

    // Local headers + data (each file read whole; empty files are allowed)
    for (int i = 0; ok && i < fl.count; i++) {
        uint8_t *data = NULL;
        uint32_t len = 0;
        struct stat st;
        snprintf(full, sizeof(full), "%s/%s", root, fl.paths[i]);
        if (stat(full, &st) != 0) { ok = 0; break; }
        if (st.st_size > 0 && read_file(full, &data, &len) != 0) { ok = 0; break; }

        uint16_t name_len = strlen(fl.paths[i]);
        uint32_t need = used + sizeof(ZipLocalHeader) + name_len + len;
        if (need > cap) {
            uint32_t new_cap = cap ? cap * 2 : 65536;
            while (new_cap < need) new_cap *= 2;
            uint8_t *grown = realloc(out, new_cap);
            if (!grown) { free(data); ok = 0; break; }
            out = grown;
            cap = new_cap;
        }

        offsets[i] = used;
        sizes[i] = len;
        crcs[i] = crc32(0, data, len);

        ZipLocalHeader lh;
        memset(&lh, 0, sizeof(lh));
        lh.signature = ZIP_LOCAL_HEADER_SIG;
        lh.version_needed = 10;
        lh.crc32 = crcs[i];
        lh.compressed_size = len;
        lh.uncompressed_size = len;
        lh.filename_len = name_len;
        memcpy(out + used, &lh, sizeof(lh));
        used += sizeof(lh);
        memcpy(out + used, fl.paths[i], name_len);
        used += name_len;
        if (len) memcpy(out + used, data, len);
        used += len;
        free(data);
    }

    // Central directory + end record
    if (ok) {
        uint32_t need = used + sizeof(ZipEndCentral);
        for (int i = 0; i < fl.count; i++) need += sizeof(ZipCentralHeader) + strlen(fl.paths[i]);
        uint8_t *grown = realloc(out, need);
        if (!grown) ok = 0;
        else out = grown;
    }
    if (ok) {
        uint32_t central_start = used;
        for (int i = 0; i < fl.count; i++) {
            uint16_t name_len = strlen(fl.paths[i]);
            ZipCentralHeader ch;
            memset(&ch, 0, sizeof(ch));
            ch.signature = ZIP_CENTRAL_HEADER_SIG;
            ch.version_made = 10;
            ch.version_needed = 10;
            ch.crc32 = crcs[i];
            ch.compressed_size = sizes[i];
            ch.uncompressed_size = sizes[i];
            ch.filename_len = name_len;
            ch.local_header_offset = offsets[i];
            memcpy(out + used, &ch, sizeof(ch));
            used += sizeof(ch);
            memcpy(out + used, fl.paths[i], name_len);
            used += name_len;
        }

        ZipEndCentral ec;
        memset(&ec, 0, sizeof(ec));
        ec.signature = ZIP_END_CENTRAL_SIG;
        ec.entries_on_disk = fl.count;
        ec.total_entries = fl.count;
        ec.central_size = used - central_start;
        ec.central_offset = central_start;
        memcpy(out + used, &ec, sizeof(ec));
        used += sizeof(ec);
    }

    free(offsets);
    free(crcs);
    free(sizes);
    folder_list_free(&fl);

    if (!ok) {
        free(out);
        return -1;
    }
    *buffer = out;
    *size = used;
    return 0;
}

// Reject names that could write outside the folder
static int is_safe_rel_path(const char *name) {
    if (!name[0] || name[0] == '/' || strchr(name, '\\')) return 0;
    const char *p = name;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0) return 0;
        if (len == 2 && p[0] == '.' && p[1] == '.') return 0;
        if (len == 1 && p[0] == '.') return 0;
        if (!slash) break;
        p = slash + 1;
    }
    return 1;
}

// Create every directory in path up to (not including) the last '/'
static void mkdir_parents(const char *path) {
    char tmp[MAX_PATH_LEN * 2];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

static int write_file(const char *path, const uint8_t *buffer, uint32_t size);

// Write the ZIP's files into the folder; local files that are not in the ZIP are kept
static int folder_unpack(const char *root, const uint8_t *buffer, uint32_t size) {
    char full[MAX_PATH_LEN * 2];
    char name[MAX_PATH_LEN];
    const uint8_t *ptr = buffer;
    const uint8_t *end = buffer + size;
    int written = 0;

    snprintf(full, sizeof(full), "%s/", root);
    mkdir_parents(full);

    while (ptr + sizeof(ZipLocalHeader) <= end) {
        ZipLocalHeader lh;
        memcpy(&lh, ptr, sizeof(lh));
        if (lh.signature != ZIP_LOCAL_HEADER_SIG) break;
        ptr += sizeof(lh);

        if (ptr + lh.filename_len + lh.extra_len + lh.compressed_size > end) return -1;
        // Only stored entries with sizes in the header (what the clients write)
        if (lh.compression != 0 || (lh.flags & 0x08) || lh.compressed_size != lh.uncompressed_size) return -1;
        if (lh.filename_len == 0 || lh.filename_len >= sizeof(name)) return -1;

        memcpy(name, ptr, lh.filename_len);
        name[lh.filename_len] = '\0';
        ptr += lh.filename_len + lh.extra_len;

        if (name[lh.filename_len - 1] == '/') continue;  // directory entry
        if (!is_safe_rel_path(name)) return -1;

        snprintf(full, sizeof(full), "%s/%s", root, name);
        mkdir_parents(full);
        if (write_file(full, ptr, lh.uncompressed_size) != 0) return -1;

        ptr += lh.compressed_size;
        written++;
    }

    return written > 0 ? 0 : -1;
}

// ----------------------------------------------------------------------------

int files_scan_local(SaveList *list) {
    memset(list, 0, sizeof(*list));

    for (int i = 0; i < file_entries_count && list->count < MAX_SAVES; i++) {
        FileEntry *fe = &file_entries[i];

        if (fe->is_folder) {
            // Folder: hash/mtime/size over all files in it; empty or missing = not local
            FolderList fl;
            if (folder_scan(fe->path, &fl) != 0) continue;
            SaveEntry *e = &list->entries[list->count];
            if (fl.count > 0 && saves_hash_paths(fe->path, fl.paths, fl.count, e->hash) == 0) {
                strncpy(e->game_id, fe->key, GAME_ID_LEN - 1);
                strncpy(e->title, base_name(fe->path), TITLE_LEN - 1);
                e->size = fl.total;
                e->modified = fl.newest;
                e->exists_local = 1;
                e->is_file = 1;
                list->count++;
            } else {
                memset(e, 0, sizeof(*e));
            }
            folder_list_free(&fl);
            continue;
        }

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
        } else if (strcmp(l->hash, r->hash) == 0) {
            // In sync; remember the hash if the state file doesn't have it yet (main.c, not in dry runs)
            char synced_hash[HASH_LEN];
            state_get(key, synced_hash);
            e->record_state = strcmp(synced_hash, l->hash) != 0;
            e->modified = r->modified;
        } else {
            // Same rules as for saves (sync.c), with the last sync stored in the state file
            char synced_hash[HASH_LEN];
            uint64_t last_synced = state_get(key, synced_hash);
            if (synced_hash[0] && strcmp(l->hash, synced_hash) == 0) {
                // Only the server changed
                e->action = SYNC_ACTION_DOWNLOAD;
                e->modified = r->modified;
            } else if (synced_hash[0] && strcmp(r->hash, synced_hash) == 0) {
                // Only the local file changed
                e->action = SYNC_ACTION_UPLOAD;
            } else if (synced_hash[0]) {
                // Both changed: newer timestamp suggests the direction, the user must confirm
                e->conflict = 1;
                if (r->modified > l->modified) {
                    e->action = SYNC_ACTION_DOWNLOAD;
                    e->modified = r->modified;
                } else {
                    e->action = SYNC_ACTION_UPLOAD;
                }
            } else {
                // No hash from the last sync (state line of an older version or none): timestamps
                // suggest the direction, but they come from different clocks, so the user must confirm
                e->conflict = 1;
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
        }

        // After a download the local content is the server's: store that hash in the state file
        if (e->action == SYNC_ACTION_DOWNLOAD && r) strcpy(e->hash, r->hash);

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

void files_record_state(const SaveEntry *entry) {
    state_set(entry->game_id, entry->modified, entry->hash);
}

int files_sync_entry(SaveEntry *entry, int current, int total, SyncProgressCallback callback) {
    FileEntry *fe = find_file_entry(entry->game_id);
    if (!fe) return -1;
    const char *path = fe->path;

    uint8_t *buffer = NULL;
    uint32_t size = 0;
    int ret;

    if (fe->is_folder) {
        if (entry->action == SYNC_ACTION_UPLOAD) {
            if (callback) callback(current, total, entry->game_id, entry->title, "Packing");
            if (folder_pack(path, &buffer, &size) != 0) return -100;
            if (callback) callback(current, total, entry->game_id, entry->title, "Uploading");
            ret = net_upload_folder(entry->game_id, buffer, size, entry->modified);
            free(buffer);
        } else if (entry->action == SYNC_ACTION_DOWNLOAD) {
            if (callback) callback(current, total, entry->game_id, entry->title, "Downloading");
            ret = net_download_folder(entry->game_id, &buffer, &size);
            if (ret != 0) return ret;
            if (callback) callback(current, total, entry->game_id, entry->title, "Unpacking");
            ret = folder_unpack(path, buffer, size);
            free(buffer);
        } else {
            return -1;
        }
        if (ret == 0) {
            if (entry->action == SYNC_ACTION_UPLOAD) entry->exists_remote = 1;
            else entry->exists_local = 1;
            entry->action = SYNC_ACTION_NONE;
            state_set(entry->game_id, entry->modified, entry->hash);
        }
        return ret;
    }

    if (entry->action == SYNC_ACTION_UPLOAD) {
        if (callback) callback(current, total, entry->game_id, entry->title, "Uploading");
        if (read_file(path, &buffer, &size) != 0) return -100;
        ret = net_upload_file(entry->game_id, buffer, size, entry->modified);
        free(buffer);
        if (ret == 0) {
            entry->exists_remote = 1;
            entry->action = SYNC_ACTION_NONE;
            state_set(entry->game_id, entry->modified, entry->hash);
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
            state_set(entry->game_id, entry->modified, entry->hash);
        }
        return ret;
    }

    return -1;
}
