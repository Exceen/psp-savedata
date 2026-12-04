#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <zlib.h>

#include "config.h"
#include "saves.h"

// ============================================================================
// Sync rules - override default sync/skip behavior per game_id
// File format: Y|GAME_ID|Title or N|GAME_ID|Title (Y=sync, N=skip, Title optional)
// ============================================================================

#define RULES_FILENAME "savedata-sync-rules.txt"
#define MAX_RULES 512

typedef struct {
    char game_id[GAME_ID_LEN];
    char title[TITLE_LEN];
    int sync;  // 1 = sync (Y), 0 = skip (N)
} SyncRule;

static SyncRule rules[MAX_RULES];
static int rules_count = 0;
static int rules_dirty = 0;

static void rules_load(void) {
    char rules_path[MAX_PATH_LEN];
    config_get_path(rules_path, sizeof(rules_path), RULES_FILENAME);

    rules_count = 0;

    FILE *fp = fopen(rules_path, "r");
    if (!fp) return;

    char line[512];
    while (fgets(line, sizeof(line), fp) && rules_count < MAX_RULES) {
        // Remove newline
        int len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) {
            line[--len] = '\0';
        }

        if (len == 0) continue;

        // Skip comment lines
        if (line[0] == '#') continue;

        // Parse: Y|game_id or Y|game_id|title
        if (len >= 3 && line[1] == '|') {
            SyncRule *r = &rules[rules_count];
            r->sync = (line[0] == 'Y' || line[0] == 'y') ? 1 : 0;
            r->title[0] = '\0';

            // Find second | for title
            char *title_start = strchr(&line[2], '|');
            if (title_start) {
                *title_start = '\0';
                title_start++;
                strncpy(r->title, title_start, TITLE_LEN - 1);
                r->title[TITLE_LEN - 1] = '\0';
                // Trim trailing whitespace
                int tlen = strlen(r->title);
                while (tlen > 0 && (unsigned char)r->title[tlen-1] <= ' ') {
                    r->title[--tlen] = '\0';
                }
            }

            strncpy(r->game_id, &line[2], GAME_ID_LEN - 1);
            r->game_id[GAME_ID_LEN - 1] = '\0';
            rules_count++;
        }
    }

    fclose(fp);
}

static void rules_save(void) {
    char rules_path[MAX_PATH_LEN];

    if (!rules_dirty) return;

    config_get_path(rules_path, sizeof(rules_path), RULES_FILENAME);
    FILE *fp = fopen(rules_path, "w");
    if (!fp) return;

    // Write header comment
    fprintf(fp, "# Sync rules: Y=sync, N=skip\n");
    fprintf(fp, "# Format: Y|GAME_ID|Title (title is optional)\n");

    for (int i = 0; i < rules_count; i++) {
        SyncRule *r = &rules[i];
        if (r->title[0]) {
            fprintf(fp, "%c|%s|%s\n", r->sync ? 'Y' : 'N', r->game_id, r->title);
        } else {
            fprintf(fp, "%c|%s|\n", r->sync ? 'Y' : 'N', r->game_id);
        }
    }

    fclose(fp);
    rules_dirty = 0;
}

static SyncRule* rules_find(const char *game_id) {
    for (int i = 0; i < rules_count; i++) {
        if (strcmp(rules[i].game_id, game_id) == 0) {
            return &rules[i];
        }
    }
    return NULL;
}

const char* saves_get_rule_title(const char *game_id) {
    SyncRule *r = rules_find(game_id);
    if (r && r->title[0]) return r->title;
    return NULL;
}

static void rules_add(const char *game_id, int sync) {
    if (rules_count >= MAX_RULES) return;

    SyncRule *r = &rules[rules_count++];
    strncpy(r->game_id, game_id, GAME_ID_LEN - 1);
    r->game_id[GAME_ID_LEN - 1] = '\0';
    r->title[0] = '\0';
    r->sync = sync;
    rules_dirty = 1;
}

// ============================================================================
// SHA256 implementation
// ============================================================================

typedef struct {
    uint32_t state[8];
    uint64_t count;
    uint8_t buffer[64];
} SHA256_CTX;

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
#define CH(x, y, z) (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x) (ROTR(x, 2) ^ ROTR(x, 13) ^ ROTR(x, 22))
#define EP1(x) (ROTR(x, 6) ^ ROTR(x, 11) ^ ROTR(x, 25))
#define SIG0(x) (ROTR(x, 7) ^ ROTR(x, 18) ^ ((x) >> 3))
#define SIG1(x) (ROTR(x, 17) ^ ROTR(x, 19) ^ ((x) >> 10))

static void sha256_transform(SHA256_CTX *ctx, const uint8_t *data) {
    uint32_t a, b, c, d, e, f, g, h, t1, t2, m[64];
    int i;

    for (i = 0; i < 16; i++) {
        m[i] = ((uint32_t)data[i * 4] << 24) |
               ((uint32_t)data[i * 4 + 1] << 16) |
               ((uint32_t)data[i * 4 + 2] << 8) |
               ((uint32_t)data[i * 4 + 3]);
    }
    for (; i < 64; i++) {
        m[i] = SIG1(m[i - 2]) + m[i - 7] + SIG0(m[i - 15]) + m[i - 16];
    }

    a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

    for (i = 0; i < 64; i++) {
        t1 = h + EP1(e) + CH(e, f, g) + K256[i] + m[i];
        t2 = EP0(a) + MAJ(a, b, c);
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(SHA256_CTX *ctx) {
    ctx->count = 0;
    ctx->state[0] = 0x6a09e667; ctx->state[1] = 0xbb67ae85;
    ctx->state[2] = 0x3c6ef372; ctx->state[3] = 0xa54ff53a;
    ctx->state[4] = 0x510e527f; ctx->state[5] = 0x9b05688c;
    ctx->state[6] = 0x1f83d9ab; ctx->state[7] = 0x5be0cd19;
}

static void sha256_update(SHA256_CTX *ctx, const uint8_t *data, size_t len) {
    size_t i = 0;
    size_t index = (ctx->count / 8) % 64;
    ctx->count += len * 8;

    size_t partlen = 64 - index;
    if (len >= partlen) {
        memcpy(&ctx->buffer[index], data, partlen);
        sha256_transform(ctx, ctx->buffer);
        for (i = partlen; i + 63 < len; i += 64) {
            sha256_transform(ctx, &data[i]);
        }
        index = 0;
    }
    memcpy(&ctx->buffer[index], &data[i], len - i);
}

static void sha256_final(SHA256_CTX *ctx, uint8_t hash[32]) {
    uint8_t pad[64];
    uint64_t bits = ctx->count;
    size_t index = (ctx->count / 8) % 64;
    size_t padlen = (index < 56) ? (56 - index) : (120 - index);

    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80;
    sha256_update(ctx, pad, padlen);

    uint8_t bits_be[8];
    for (int i = 0; i < 8; i++) {
        bits_be[i] = (bits >> (56 - i * 8)) & 0xff;
    }
    sha256_update(ctx, bits_be, 8);

    for (int i = 0; i < 8; i++) {
        hash[i * 4] = (ctx->state[i] >> 24) & 0xff;
        hash[i * 4 + 1] = (ctx->state[i] >> 16) & 0xff;
        hash[i * 4 + 2] = (ctx->state[i] >> 8) & 0xff;
        hash[i * 4 + 3] = ctx->state[i] & 0xff;
    }
}

// ============================================================================
// Helpers
// ============================================================================

// Check if folder name ends with "DAT" (install data)
static int is_install_data(const char *game_id) {
    int len = strlen(game_id);
    if (len >= 3) {
        return (strcmp(&game_id[len - 3], "DAT") == 0);
    }
    return 0;
}

static int is_directory(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return S_ISDIR(st.st_mode);
}

// String comparison for qsort
static int cmp_strings(const void *a, const void *b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

// ============================================================================
// Public functions
// ============================================================================

int saves_scan_local(SaveList *list, ScanProgressCallback callback) {
    char path[MAX_PATH_LEN];
    DIR *dir;
    struct dirent *entry;
    int total_dirs = 0;

    memset(list, 0, sizeof(*list));

    // Load sync rules
    rules_load();

    // First pass: count directories
    dir = opendir(g_savedata_path);
    if (!dir) {
        return 0;
    }

    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", g_savedata_path, entry->d_name);
        if (is_directory(path)) {
            total_dirs++;
        }
    }
    closedir(dir);

    if (total_dirs == 0) {
        return 0;
    }

    // Second pass: process directories
    dir = opendir(g_savedata_path);
    if (!dir) {
        return 0;
    }

    while ((entry = readdir(dir)) != NULL && list->count < MAX_SAVES) {
        if (entry->d_name[0] == '.') continue;

        snprintf(path, sizeof(path), "%s/%s", g_savedata_path, entry->d_name);
        if (!is_directory(path)) continue;

        SaveEntry *e = &list->entries[list->count];

        strncpy(e->game_id, entry->d_name, GAME_ID_LEN - 1);
        e->game_id[GAME_ID_LEN - 1] = '\0';
        e->exists_local = 1;
        e->exists_remote = 0;

        // Check rules first, then use default based on folder name
        SyncRule *rule = rules_find(entry->d_name);
        int should_sync;

        if (rule) {
            should_sync = rule->sync;
            if (rule->title[0]) {
                strncpy(e->title, rule->title, TITLE_LEN - 1);
                e->title[TITLE_LEN - 1] = '\0';
            } else {
                e->title[0] = '\0';
            }
        } else {
            should_sync = is_install_data(entry->d_name) ? 0 : 1;
            rules_add(entry->d_name, should_sync);
            e->title[0] = '\0';
        }

        // Fallback title
        if (!e->title[0]) {
            strncpy(e->title, e->game_id, TITLE_LEN - 1);
            e->title[TITLE_LEN - 1] = '\0';
        }

        // Report progress
        if (callback) {
            callback(list->count + 1, total_dirs, e->game_id, e->title);
        }

        if (!should_sync) {
            e->action = SYNC_ACTION_SKIP;
            e->hash[0] = '\0';
            e->modified = 0;
            e->size = 0;
            list->count++;
            continue;
        }

        e->action = SYNC_ACTION_NONE;
        saves_calc_hash(e->game_id, e->hash);
        e->modified = saves_get_mtime(e->game_id);

        // Calculate total size
        snprintf(path, sizeof(path), "%s/%s", g_savedata_path, e->game_id);
        DIR *subdir = opendir(path);
        if (subdir) {
            struct dirent *subentry;
            struct stat st;
            e->size = 0;
            while ((subentry = readdir(subdir)) != NULL) {
                if (subentry->d_name[0] == '.') continue;
                char fpath[MAX_PATH_LEN];
                snprintf(fpath, sizeof(fpath), "%s/%s", path, subentry->d_name);
                if (stat(fpath, &st) == 0 && S_ISREG(st.st_mode)) {
                    e->size += st.st_size;
                }
            }
            closedir(subdir);
        }

        list->count++;
    }

    closedir(dir);
    rules_save();

    return 0;
}

SaveEntry* saves_find(SaveList *list, const char *game_id) {
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->entries[i].game_id, game_id) == 0) {
            return &list->entries[i];
        }
    }
    return NULL;
}

int saves_calc_hash(const char *game_id, char *hash_out) {
    char path[MAX_PATH_LEN];
    char filepath[MAX_PATH_LEN];
    SHA256_CTX ctx;
    uint8_t hash[32];
    uint8_t buffer[4096];

    snprintf(path, sizeof(path), "%s/%s", g_savedata_path, game_id);
    DIR *dir = opendir(path);
    if (!dir) {
        hash_out[0] = '\0';
        return -1;
    }

    // First pass: count files and collect names
    int file_count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char fpath[MAX_PATH_LEN];
        snprintf(fpath, sizeof(fpath), "%s/%s", path, entry->d_name);
        struct stat st;
        if (stat(fpath, &st) == 0 && S_ISREG(st.st_mode)) {
            file_count++;
        }
    }
    closedir(dir);

    if (file_count == 0) {
        hash_out[0] = '\0';
        return -1;
    }

    // Allocate array for filenames
    char *names_buf = malloc(file_count * 256);
    char **names = malloc(file_count * sizeof(char*));
    if (!names_buf || !names) {
        if (names_buf) free(names_buf);
        if (names) free(names);
        hash_out[0] = '\0';
        return -1;
    }

    // Second pass: collect filenames
    dir = opendir(path);
    int idx = 0;
    while ((entry = readdir(dir)) != NULL && idx < file_count) {
        if (entry->d_name[0] == '.') continue;
        char fpath[MAX_PATH_LEN];
        snprintf(fpath, sizeof(fpath), "%s/%s", path, entry->d_name);
        struct stat st;
        if (stat(fpath, &st) == 0 && S_ISREG(st.st_mode)) {
            names[idx] = names_buf + idx * 256;
            strncpy(names[idx], entry->d_name, 255);
            names[idx][255] = '\0';
            idx++;
        }
    }
    closedir(dir);

    // Sort filenames alphabetically for consistent hashing
    qsort(names, idx, sizeof(char*), cmp_strings);

    // Hash in sorted order
    sha256_init(&ctx);
    for (int i = 0; i < idx; i++) {
        sha256_update(&ctx, (uint8_t*)names[i], strlen(names[i]));

        snprintf(filepath, sizeof(filepath), "%s/%s", path, names[i]);
        FILE *fp = fopen(filepath, "rb");
        if (fp) {
            size_t bytes;
            while ((bytes = fread(buffer, 1, sizeof(buffer), fp)) > 0) {
                sha256_update(&ctx, buffer, bytes);
            }
            fclose(fp);
        }
    }

    free(names_buf);
    free(names);

    sha256_final(&ctx, hash);

    // Convert to hex string
    for (int i = 0; i < 32; i++) {
        sprintf(&hash_out[i * 2], "%02x", hash[i]);
    }
    hash_out[64] = '\0';

    return 0;
}

int saves_hash_file(const char *path, char *hash_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;

    SHA256_CTX ctx;
    uint8_t hash[32];
    uint8_t buf[8192];
    size_t n;

    sha256_init(&ctx);
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        sha256_update(&ctx, buf, n);
    }
    fclose(fp);
    sha256_final(&ctx, hash);

    for (int i = 0; i < 32; i++) {
        sprintf(&hash_out[i * 2], "%02x", hash[i]);
    }
    hash_out[64] = '\0';
    return 0;
}

int saves_hash_paths(const char *root, char **paths, int count, char *hash_out) {
    SHA256_CTX ctx;
    uint8_t hash[32];
    uint8_t buf[8192];
    char full[MAX_PATH_LEN * 2];
    size_t n;

    sha256_init(&ctx);
    for (int i = 0; i < count; i++) {
        sha256_update(&ctx, (const uint8_t*)paths[i], strlen(paths[i]));
        snprintf(full, sizeof(full), "%s/%s", root, paths[i]);
        FILE *fp = fopen(full, "rb");
        if (!fp) return -1;
        while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
            sha256_update(&ctx, buf, n);
        }
        fclose(fp);
    }
    sha256_final(&ctx, hash);

    for (int i = 0; i < 32; i++) {
        sprintf(&hash_out[i * 2], "%02x", hash[i]);
    }
    hash_out[64] = '\0';
    return 0;
}

// Convert Unix timestamp to PSP-style timestamp (for compatibility)
// PSP uses: (year-1970)*365*86400 + month*30*86400 + day*86400 + hour*3600 + min*60 + sec
uint64_t unix_to_psp_timestamp(time_t unix_time) {
    struct tm *tm = localtime(&unix_time);
    if (!tm) return 0;

    uint64_t ts = (tm->tm_year + 1900 - 1970);  // tm_year is years since 1900
    ts = ts * 365 * 24 * 60 * 60;
    ts += (tm->tm_mon + 1) * 30 * 24 * 60 * 60;  // tm_mon is 0-11
    ts += tm->tm_mday * 24 * 60 * 60;
    ts += tm->tm_hour * 60 * 60;
    ts += tm->tm_min * 60;
    ts += tm->tm_sec;

    return ts;
}

void saves_write_sync_mtime(const char *game_id, uint64_t psp_mtime, const char *hash) {
    char mtime_path[MAX_PATH_LEN];
    snprintf(mtime_path, sizeof(mtime_path), "%s/%s/.sync_mtime", g_savedata_path, game_id);
    FILE *fp = fopen(mtime_path, "w");
    if (fp) {
        // Line 1: server timestamp, line 2: hash of the synced content (missing in old markers)
        fprintf(fp, "%llu\n%s\n", (unsigned long long)psp_mtime, hash ? hash : "");
        fclose(fp);
    }
}

void saves_get_sync_hash(const char *game_id, char *hash_out) {
    char mtime_path[MAX_PATH_LEN];
    snprintf(mtime_path, sizeof(mtime_path), "%s/%s/.sync_mtime", g_savedata_path, game_id);
    hash_out[0] = '\0';
    FILE *fp = fopen(mtime_path, "r");
    if (!fp) return;
    char buf[32];
    char line[HASH_LEN + 8];
    if (fgets(buf, sizeof(buf), fp) && fgets(line, sizeof(line), fp)) {
        int len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == HASH_LEN - 1) strcpy(hash_out, line);
    }
    fclose(fp);
}

uint64_t saves_get_sync_mtime(const char *game_id) {
    char mtime_path[MAX_PATH_LEN];
    snprintf(mtime_path, sizeof(mtime_path), "%s/%s/.sync_mtime", g_savedata_path, game_id);
    FILE *fp = fopen(mtime_path, "r");
    if (!fp) return 0;
    char buf[32];
    uint64_t val = 0;
    if (fgets(buf, sizeof(buf), fp)) {
        val = strtoull(buf, NULL, 10);
    }
    fclose(fp);
    return val;
}

uint64_t saves_get_mtime(const char *game_id) {
    char path[MAX_PATH_LEN];
    uint64_t newest = 0;

    // Check for stored sync timestamp (written after download)
    char mtime_path[MAX_PATH_LEN];
    snprintf(mtime_path, sizeof(mtime_path), "%s/%s/.sync_mtime", g_savedata_path, game_id);
    struct stat sync_st;
    uint64_t stored_mtime = 0;
    time_t sync_file_time = 0;
    if (stat(mtime_path, &sync_st) == 0) {
        sync_file_time = sync_st.st_mtime;
        FILE *fp = fopen(mtime_path, "r");
        if (fp) {
            char buf[32];
            if (fgets(buf, sizeof(buf), fp)) {
                stored_mtime = strtoull(buf, NULL, 10);
            }
            fclose(fp);
        }
    }

    snprintf(path, sizeof(path), "%s/%s", g_savedata_path, game_id);
    DIR *dir = opendir(path);
    if (!dir) return stored_mtime;

    int locally_modified = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;

        char fpath[MAX_PATH_LEN];
        snprintf(fpath, sizeof(fpath), "%s/%s", path, entry->d_name);

        struct stat st;
        if (stat(fpath, &st) == 0 && S_ISREG(st.st_mode)) {
            uint64_t mtime = unix_to_psp_timestamp(st.st_mtime);
            if (mtime > newest) newest = mtime;
            // Check if any file was modified after the sync marker
            if (sync_file_time > 0 && st.st_mtime > sync_file_time + 2) {
                locally_modified = 1;
            }
        }
    }

    closedir(dir);

    // Use stored timestamp if save hasn't been locally modified since download
    if (stored_mtime > 0 && !locally_modified) {
        return stored_mtime;
    }

    return newest;
}

// ============================================================================
// ZIP pack/unpack
// ============================================================================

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

int saves_pack(const char *game_id, uint8_t **buffer, uint32_t *size) {
    char dirpath[MAX_PATH_LEN];
    char filepath[MAX_PATH_LEN];

    snprintf(dirpath, sizeof(dirpath), "%s/%s", g_savedata_path, game_id);

    // First pass: calculate total size needed and count files
    uint32_t total_size = 0;
    int file_count = 0;

    DIR *dir = opendir(dirpath);
    if (!dir) {
        return -1;
    }

    struct dirent *entry;
    struct stat st;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        snprintf(filepath, sizeof(filepath), "%s/%s", dirpath, entry->d_name);
        if (stat(filepath, &st) == 0 && S_ISREG(st.st_mode)) {
            total_size += sizeof(ZipLocalHeader) + strlen(entry->d_name) + st.st_size;
            total_size += sizeof(ZipCentralHeader) + strlen(entry->d_name);
            file_count++;
        }
    }
    closedir(dir);

    if (file_count == 0) {
        return -1;
    }

    total_size += sizeof(ZipEndCentral);

    // Allocate buffer
    *buffer = malloc(total_size);
    if (!*buffer) {
        return -1;
    }

    // Allocate tracking arrays
    uint32_t *offsets = malloc(file_count * sizeof(uint32_t));
    uint32_t *crcs = malloc(file_count * sizeof(uint32_t));
    uint32_t *file_sizes = malloc(file_count * sizeof(uint32_t));
    char *names_buf = malloc(file_count * 256);

    if (!offsets || !crcs || !file_sizes || !names_buf) {
        free(*buffer);
        *buffer = NULL;
        if (offsets) free(offsets);
        if (crcs) free(crcs);
        if (file_sizes) free(file_sizes);
        if (names_buf) free(names_buf);
        return -1;
    }

    uint8_t *ptr = *buffer;
    int idx = 0;

    // Second pass: write local headers and file data
    dir = opendir(dirpath);

    while ((entry = readdir(dir)) != NULL && idx < file_count) {
        if (entry->d_name[0] == '.') continue;

        snprintf(filepath, sizeof(filepath), "%s/%s", dirpath, entry->d_name);
        if (stat(filepath, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        offsets[idx] = ptr - *buffer;
        strncpy(names_buf + idx * 256, entry->d_name, 255);
        names_buf[idx * 256 + 255] = '\0';
        file_sizes[idx] = st.st_size;

        // Read file
        FILE *fp = fopen(filepath, "rb");
        if (!fp) continue;

        uint8_t *file_data = NULL;
        if (file_sizes[idx] > 0) {
            file_data = malloc(file_sizes[idx]);
            if (!file_data) {
                fclose(fp);
                continue;
            }
            size_t bytes_read = fread(file_data, 1, file_sizes[idx], fp);
            if (bytes_read != file_sizes[idx]) {
                free(file_data);
                fclose(fp);
                continue;
            }
        }
        fclose(fp);

        // Calculate CRC32
        crcs[idx] = crc32(0, file_data, file_sizes[idx]);

        // Write local header
        ZipLocalHeader *lh = (ZipLocalHeader*)ptr;
        lh->signature = ZIP_LOCAL_HEADER_SIG;
        lh->version_needed = 10;
        lh->flags = 0;
        lh->compression = 0;  // Store
        lh->mod_time = 0;
        lh->mod_date = 0;
        lh->crc32 = crcs[idx];
        lh->compressed_size = file_sizes[idx];
        lh->uncompressed_size = file_sizes[idx];
        lh->filename_len = strlen(entry->d_name);
        lh->extra_len = 0;
        ptr += sizeof(ZipLocalHeader);

        memcpy(ptr, entry->d_name, strlen(entry->d_name));
        ptr += strlen(entry->d_name);

        if (file_data && file_sizes[idx] > 0) {
            memcpy(ptr, file_data, file_sizes[idx]);
            ptr += file_sizes[idx];
            free(file_data);
        }
        idx++;
    }
    closedir(dir);

    // Write central directory
    uint32_t central_start = ptr - *buffer;
    for (int i = 0; i < idx; i++) {
        char *name = names_buf + i * 256;
        int name_len = strlen(name);

        ZipCentralHeader *ch = (ZipCentralHeader*)ptr;
        ch->signature = ZIP_CENTRAL_HEADER_SIG;
        ch->version_made = 10;
        ch->version_needed = 10;
        ch->flags = 0;
        ch->compression = 0;
        ch->mod_time = 0;
        ch->mod_date = 0;
        ch->crc32 = crcs[i];
        ch->compressed_size = file_sizes[i];
        ch->uncompressed_size = file_sizes[i];
        ch->filename_len = name_len;
        ch->extra_len = 0;
        ch->comment_len = 0;
        ch->disk_start = 0;
        ch->internal_attr = 0;
        ch->external_attr = 0;
        ch->local_header_offset = offsets[i];
        ptr += sizeof(ZipCentralHeader);

        memcpy(ptr, name, name_len);
        ptr += name_len;
    }

    // Write end of central directory
    ZipEndCentral *ec = (ZipEndCentral*)ptr;
    ec->signature = ZIP_END_CENTRAL_SIG;
    ec->disk_num = 0;
    ec->disk_start = 0;
    ec->entries_on_disk = idx;
    ec->total_entries = idx;
    ec->central_size = (ptr - *buffer) - central_start;
    ec->central_offset = central_start;
    ec->comment_len = 0;
    ptr += sizeof(ZipEndCentral);

    *size = ptr - *buffer;

    free(offsets);
    free(crcs);
    free(file_sizes);
    free(names_buf);

    return 0;
}

// A save ZIP only holds plain file names (saves have no subfolders); anything
// else could write outside the save folder
static int is_safe_save_name(const char *name) {
    if (!name[0] || strchr(name, '/') || strchr(name, '\\')) return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    return 1;
}

// Walk the local headers; with write_dir == NULL only check the ZIP.
// Only stored entries with sizes in the header are accepted (what the clients write).
// Returns the number of files, or -1 if the ZIP is broken or unsafe.
static int save_zip_walk(const uint8_t *buffer, uint32_t size, const char *write_dir) {
    char filename[256];
    char filepath[MAX_PATH_LEN];
    const uint8_t *ptr = buffer;
    const uint8_t *end = buffer + size;
    int files = 0;

    while (ptr + sizeof(ZipLocalHeader) <= end) {
        ZipLocalHeader lh;
        memcpy(&lh, ptr, sizeof(lh));

        if (lh.signature != ZIP_LOCAL_HEADER_SIG) {
            // Local entries end where the central directory starts
            if (lh.signature != ZIP_CENTRAL_HEADER_SIG && lh.signature != ZIP_END_CENTRAL_SIG) return -1;
            break;
        }
        ptr += sizeof(lh);

        if (ptr + lh.filename_len + lh.extra_len + lh.compressed_size > end) return -1;
        if (lh.compression != 0 || (lh.flags & 0x08) || lh.compressed_size != lh.uncompressed_size) return -1;
        if (lh.filename_len == 0 || lh.filename_len >= sizeof(filename)) return -1;

        memcpy(filename, ptr, lh.filename_len);
        filename[lh.filename_len] = '\0';
        ptr += lh.filename_len + lh.extra_len;

        // Skip directory entries
        if (filename[lh.filename_len - 1] != '/') {
            if (!is_safe_save_name(filename)) return -1;

            if (write_dir) {
                snprintf(filepath, sizeof(filepath), "%s/%s", write_dir, filename);
                FILE *fp = fopen(filepath, "wb");
                if (!fp) return -1;
                size_t w = fwrite(ptr, 1, lh.uncompressed_size, fp);
                if (fclose(fp) != 0 || w != lh.uncompressed_size) return -1;
            }
            files++;
        }

        ptr += lh.compressed_size;
    }

    return files;
}

int saves_unpack(const char *game_id, const uint8_t *buffer, uint32_t size) {
    char dirpath[MAX_PATH_LEN];
    char filepath[MAX_PATH_LEN];

    // Check the whole ZIP before deleting anything: a broken download must not wipe the save
    if (save_zip_walk(buffer, size, NULL) <= 0) return -1;

    snprintf(dirpath, sizeof(dirpath), "%s/%s", g_savedata_path, game_id);

    // Clean existing directory contents before extracting
    DIR *dir = opendir(dirpath);
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            if (entry->d_name[0] == '.') continue;
            snprintf(filepath, sizeof(filepath), "%s/%s", dirpath, entry->d_name);
            unlink(filepath);
        }
        closedir(dir);
    }

    // Create directory if it doesn't exist
    mkdir(dirpath, 0755);

    return save_zip_walk(buffer, size, dirpath) > 0 ? 0 : -1;
}
