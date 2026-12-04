#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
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

// Parse one line of the rules file: Y|game_id or Y|game_id|title
static void rules_parse_line(char *line, int line_pos) {
    line[line_pos] = '\0';

    // Skip comment lines
    if (line[0] == '#') return;

    if (line_pos >= 3 && line[1] == '|') {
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
            // Trim trailing whitespace/control chars from title
            int len = strlen(r->title);
            while (len > 0 && (unsigned char)r->title[len-1] <= ' ') {
                r->title[--len] = '\0';
            }
        }

        strncpy(r->game_id, &line[2], GAME_ID_LEN - 1);
        r->game_id[GAME_ID_LEN - 1] = '\0';
        rules_count++;
    }
}

static void rules_load(void) {
    char rules_path[MAX_PATH_LEN];
    config_get_path(rules_path, sizeof(rules_path), RULES_FILENAME);

    rules_count = 0;

    SceUID fd = sceIoOpen(rules_path, PSP_O_RDONLY, 0);
    if (fd < 0) return;

    char line[512];
    int line_pos = 0;
    char ch;

    while (sceIoRead(fd, &ch, 1) == 1 && rules_count < MAX_RULES) {
        if (ch == '\n' || ch == '\r') {
            if (line_pos > 0) rules_parse_line(line, line_pos);
            line_pos = 0;
        } else if (line_pos < 511) {
            line[line_pos++] = ch;
        }
    }

    // Last line without a trailing newline
    if (line_pos > 0 && rules_count < MAX_RULES) rules_parse_line(line, line_pos);

    sceIoClose(fd);
}

static void rules_save(void) {
    char rules_path[MAX_PATH_LEN];

    if (!rules_dirty) return;

    config_get_path(rules_path, sizeof(rules_path), RULES_FILENAME);
    SceUID fd = sceIoOpen(rules_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return;

    // Write header comment
    const char *header = "# Sync rules: Y=sync, N=skip\n# Format: Y|GAME_ID|Title (title is optional)\n";
    sceIoWrite(fd, header, strlen(header));

    char line[512];
    for (int i = 0; i < rules_count; i++) {
        SyncRule *r = &rules[i];
        int len;
        if (r->title[0]) {
            len = snprintf(line, sizeof(line), "%c|%s|%s\n", r->sync ? 'Y' : 'N', r->game_id, r->title);
        } else {
            len = snprintf(line, sizeof(line), "%c|%s|\n", r->sync ? 'Y' : 'N', r->game_id);
        }
        sceIoWrite(fd, line, len);
    }

    sceIoClose(fd);
    rules_dirty = 0;
}

// Returns pointer to rule if found, NULL otherwise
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
    r->title[0] = '\0';  // No title by default
    r->sync = sync;
    rules_dirty = 1;
}

// ============================================================================

// Simple SHA256 implementation (minimal for embedded use)
// In production, consider using a proper crypto library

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

// Check if folder name ends with "DAT" (install data)
static int is_install_data(const char *game_id) {
    int len = strlen(game_id);
    if (len >= 3) {
        return (strcmp(&game_id[len - 3], "DAT") == 0);
    }
    return 0;
}

int saves_scan_local(SaveList *list, ScanProgressCallback callback) {
    char path[256];
    SceIoDirent dir;
    int total_dirs = 0;

    memset(list, 0, sizeof(*list));
    memset(&dir, 0, sizeof(dir));

    // Load sync rules
    rules_load();

    // First pass: count directories
    SceUID dfd = sceIoDopen(SAVEDATA_PATH);
    if (dfd < 0) {
        // Directory doesn't exist - return empty list (not an error)
        return 0;
    }

    while (sceIoDread(dfd, &dir) > 0) {
        if (FIO_S_ISDIR(dir.d_stat.st_mode) && dir.d_name[0] != '.') {
            total_dirs++;
        }
        memset(&dir, 0, sizeof(dir));
    }
    sceIoDclose(dfd);

    if (total_dirs == 0) {
        return 0;
    }

    // Second pass: process directories
    memset(&dir, 0, sizeof(dir));
    dfd = sceIoDopen(SAVEDATA_PATH);
    if (dfd < 0) {
        return 0;
    }

    while (sceIoDread(dfd, &dir) > 0 && list->count < MAX_SAVES) {
        // Check if it's a directory
        if (!FIO_S_ISDIR(dir.d_stat.st_mode)) continue;
        if (dir.d_name[0] == '.') continue;

        SaveEntry *entry = &list->entries[list->count];

        strncpy(entry->game_id, dir.d_name, GAME_ID_LEN - 1);
        entry->game_id[GAME_ID_LEN - 1] = '\0';
        entry->exists_local = 1;
        entry->exists_remote = 0;

        // Check rules first, then use default based on folder name
        SyncRule *rule = rules_find(dir.d_name);
        int should_sync;

        if (rule) {
            // Rule exists - use it
            should_sync = rule->sync;
            // Get title from rule if available
            if (rule->title[0]) {
                strncpy(entry->title, rule->title, TITLE_LEN - 1);
                entry->title[TITLE_LEN - 1] = '\0';
            } else {
                entry->title[0] = '\0';
            }
        } else {
            // No rule - use default (DAT folders = skip, otherwise = sync)
            should_sync = is_install_data(dir.d_name) ? 0 : 1;
            // Add rule for this game_id
            rules_add(dir.d_name, should_sync);
            entry->title[0] = '\0';
        }

        // If no title from rules, use game_id as fallback
        if (!entry->title[0]) {
            strncpy(entry->title, entry->game_id, TITLE_LEN - 1);
            entry->title[TITLE_LEN - 1] = '\0';
        }

        // Report progress
        if (callback) {
            callback(list->count + 1, total_dirs, entry->game_id, entry->title);
        }

        if (!should_sync) {
            // Skip this save
            entry->action = SYNC_ACTION_SKIP;
            entry->hash[0] = '\0';
            entry->modified = 0;
            entry->size = 0;
            list->count++;
            memset(&dir, 0, sizeof(dir));
            continue;
        }

        // Sync this save
        entry->action = SYNC_ACTION_NONE;

        // Calculate hash
        saves_calc_hash(entry->game_id, entry->hash);

        // Get modification time
        entry->modified = saves_get_mtime(entry->game_id);

        // Calculate total size
        snprintf(path, sizeof(path), "%s/%s", SAVEDATA_PATH, entry->game_id);
        SceUID sfd = sceIoDopen(path);
        if (sfd >= 0) {
            SceIoDirent sdir;
            memset(&sdir, 0, sizeof(sdir));
            entry->size = 0;
            while (sceIoDread(sfd, &sdir) > 0) {
                if (!FIO_S_ISDIR(sdir.d_stat.st_mode) && sdir.d_name[0] != '.') {
                    entry->size += sdir.d_stat.st_size;
                }
                memset(&sdir, 0, sizeof(sdir));
            }
            sceIoDclose(sfd);
        }

        list->count++;
        memset(&dir, 0, sizeof(dir));
    }

    sceIoDclose(dfd);

    // Save rules (if any new ones were added)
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

// Simple string comparison for qsort
static int cmp_strings(const void *a, const void *b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

int saves_calc_hash(const char *game_id, char *hash_out) {
    char path[256];
    char filepath[512];
    SceIoDirent dir;
    SHA256_CTX ctx;
    uint8_t hash[32];
    uint8_t buffer[4096];

    memset(&dir, 0, sizeof(dir));

    snprintf(path, sizeof(path), "%s/%s", SAVEDATA_PATH, game_id);
    SceUID dfd = sceIoDopen(path);
    if (dfd < 0) {
        hash_out[0] = '\0';
        return -1;
    }

    // First pass: count files and collect names
    int file_count = 0;
    while (sceIoDread(dfd, &dir) > 0) {
        if (!FIO_S_ISDIR(dir.d_stat.st_mode) && dir.d_name[0] != '.') {
            file_count++;
        }
        memset(&dir, 0, sizeof(dir));
    }
    sceIoDclose(dfd);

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
    memset(&dir, 0, sizeof(dir));
    dfd = sceIoDopen(path);
    int idx = 0;
    while (sceIoDread(dfd, &dir) > 0 && idx < file_count) {
        if (!FIO_S_ISDIR(dir.d_stat.st_mode) && dir.d_name[0] != '.') {
            names[idx] = names_buf + idx * 256;
            strncpy(names[idx], dir.d_name, 255);
            names[idx][255] = '\0';
            idx++;
        }
        memset(&dir, 0, sizeof(dir));
    }
    sceIoDclose(dfd);

    // Sort filenames alphabetically for consistent hashing
    qsort(names, idx, sizeof(char*), cmp_strings);

    // Now hash in sorted order
    sha256_init(&ctx);
    for (int i = 0; i < idx; i++) {
        // Include filename in hash
        sha256_update(&ctx, (uint8_t*)names[i], strlen(names[i]));

        snprintf(filepath, sizeof(filepath), "%s/%s", path, names[i]);
        SceUID fd = sceIoOpen(filepath, PSP_O_RDONLY, 0);
        if (fd >= 0) {
            int bytes;
            while ((bytes = sceIoRead(fd, buffer, sizeof(buffer))) > 0) {
                sha256_update(&ctx, buffer, bytes);
            }
            sceIoClose(fd);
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

uint64_t saves_get_mtime(const char *game_id) {
    char path[256];
    SceIoDirent dir;
    uint64_t newest = 0;

    memset(&dir, 0, sizeof(dir));
    snprintf(path, sizeof(path), "%s/%s", SAVEDATA_PATH, game_id);
    SceUID dfd = sceIoDopen(path);
    if (dfd < 0) return 0;

    while (sceIoDread(dfd, &dir) > 0) {
        if (FIO_S_ISDIR(dir.d_stat.st_mode) || dir.d_name[0] == '.') {
            memset(&dir, 0, sizeof(dir));
            continue;
        }

        // Convert ScePspDateTime to unix timestamp (approximate)
        ScePspDateTime *mtime = &dir.d_stat.sce_st_mtime;
        uint64_t ts = 0;
        if (mtime->year >= 1970) {
            ts = mtime->year - 1970;
            ts = ts * 365 * 24 * 60 * 60;  // Rough approximation
            ts += mtime->month * 30 * 24 * 60 * 60;
            ts += mtime->day * 24 * 60 * 60;
            ts += mtime->hour * 60 * 60;
            ts += mtime->minute * 60;
            ts += mtime->second;
        }

        if (ts > newest) newest = ts;
        memset(&dir, 0, sizeof(dir));
    }

    sceIoDclose(dfd);
    return newest;
}

// Simple ZIP format for packing saves
// Uses store method (no compression) for simplicity and compatibility

#define ZIP_LOCAL_HEADER_SIG 0x04034b50
#define ZIP_CENTRAL_HEADER_SIG 0x02014b50
#define ZIP_END_CENTRAL_SIG 0x06054b50

typedef struct __attribute__((packed)) {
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

typedef struct __attribute__((packed)) {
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

typedef struct __attribute__((packed)) {
    uint32_t signature;
    uint16_t disk_num;
    uint16_t disk_start;
    uint16_t entries_on_disk;
    uint16_t total_entries;
    uint32_t central_size;
    uint32_t central_offset;
    uint16_t comment_len;
} ZipEndCentral;

int saves_pack(const char *game_id, uint8_t **buffer, uint32_t *size) {
    char dirpath[256];
    char filepath[512];
    SceIoDirent dir;

    snprintf(dirpath, sizeof(dirpath), "%s/%s", SAVEDATA_PATH, game_id);

    // First pass: calculate total size needed and count files
    uint32_t total_size = 0;
    int file_count = 0;

    memset(&dir, 0, sizeof(dir));
    SceUID dfd = sceIoDopen(dirpath);
    if (dfd < 0) {
        return -1;
    }

    while (sceIoDread(dfd, &dir) > 0) {
        if (FIO_S_ISDIR(dir.d_stat.st_mode) || dir.d_name[0] == '.') {
            memset(&dir, 0, sizeof(dir));
            continue;
        }
        total_size += sizeof(ZipLocalHeader) + strlen(dir.d_name) + dir.d_stat.st_size;
        total_size += sizeof(ZipCentralHeader) + strlen(dir.d_name);
        file_count++;
        memset(&dir, 0, sizeof(dir));
    }
    sceIoDclose(dfd);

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
    memset(&dir, 0, sizeof(dir));
    dfd = sceIoDopen(dirpath);

    while (sceIoDread(dfd, &dir) > 0 && idx < file_count) {
        if (FIO_S_ISDIR(dir.d_stat.st_mode) || dir.d_name[0] == '.') {
            memset(&dir, 0, sizeof(dir));
            continue;
        }

        offsets[idx] = ptr - *buffer;
        strncpy(names_buf + idx * 256, dir.d_name, 255);
        names_buf[idx * 256 + 255] = '\0';
        file_sizes[idx] = dir.d_stat.st_size;

        // Read file
        snprintf(filepath, sizeof(filepath), "%s/%s", dirpath, dir.d_name);

        SceUID fd = sceIoOpen(filepath, PSP_O_RDONLY, 0);
        if (fd < 0) {
            memset(&dir, 0, sizeof(dir));
            continue;
        }

        uint8_t *file_data = NULL;
        if (file_sizes[idx] > 0) {
            file_data = malloc(file_sizes[idx]);
            if (!file_data) {
                sceIoClose(fd);
                memset(&dir, 0, sizeof(dir));
                continue;
            }
            int bytes_read = sceIoRead(fd, file_data, file_sizes[idx]);
            if (bytes_read < 0) {
                free(file_data);
                sceIoClose(fd);
                memset(&dir, 0, sizeof(dir));
                continue;
            }
        }
        sceIoClose(fd);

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
        lh->filename_len = strlen(dir.d_name);
        lh->extra_len = 0;
        ptr += sizeof(ZipLocalHeader);

        memcpy(ptr, dir.d_name, strlen(dir.d_name));
        ptr += strlen(dir.d_name);

        if (file_data && file_sizes[idx] > 0) {
            memcpy(ptr, file_data, file_sizes[idx]);
            ptr += file_sizes[idx];
            free(file_data);
        }
        idx++;
        memset(&dir, 0, sizeof(dir));
    }
    sceIoDclose(dfd);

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
    if (!name[0] || strchr(name, '/') || strchr(name, '\\') || strchr(name, ':')) return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    return 1;
}

// Walk the local headers; with write_dir == NULL only check the ZIP.
// Only stored entries with sizes in the header are accepted (what the clients write).
// Returns the number of files, or -1 if the ZIP is broken or unsafe.
static int save_zip_walk(const uint8_t *buffer, uint32_t size, const char *write_dir) {
    char filename[256];
    char filepath[512];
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
                SceUID fd = sceIoOpen(filepath, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
                if (fd < 0) return -1;
                int w = lh.uncompressed_size ? sceIoWrite(fd, ptr, lh.uncompressed_size) : 0;
                sceIoClose(fd);
                if (w != (int)lh.uncompressed_size) return -1;
            }
            files++;
        }

        ptr += lh.compressed_size;
    }

    return files;
}

int saves_unpack(const char *game_id, const uint8_t *buffer, uint32_t size) {
    char dirpath[256];

    // Check the whole ZIP before writing anything
    if (save_zip_walk(buffer, size, NULL) <= 0) return -1;

    snprintf(dirpath, sizeof(dirpath), "%s/%s", SAVEDATA_PATH, game_id);

    // Create directory if it doesn't exist
    sceIoMkdir(dirpath, 0777);

    return save_zip_walk(buffer, size, dirpath) > 0 ? 0 : -1;
}
