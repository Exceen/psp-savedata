#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <zlib.h>

#include "config.h"
#include "files.h"

#define FILES_CONFIG_FILENAME "savedata-sync-files.conf"

typedef struct {
    char key[MAX_FILE_KEY_LEN];
    char path[MAX_FILE_PATH_LEN];
    int is_folder;  // path ended in '/' or is a directory: synced as one ZIP (/folders)
} FileEntry;

static FileEntry file_entries[MAX_FILE_ENTRIES];
static int file_entries_count = 0;
static int config_loaded = 0;

// SHA256 implementation (duplicated from saves.c for simplicity)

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

static void trim(char *str) {
    char *start = str;
    while (*start == ' ' || *start == '\t') start++;
    if (start != str) memmove(str, start, strlen(start) + 1);

    int len = strlen(str);
    while (len > 0 && ((unsigned char)str[len-1] <= ' ')) {
        str[--len] = '\0';
    }
}

static FileEntry* find_entry_for_key(const char *key) {
    for (int i = 0; i < file_entries_count; i++) {
        if (strcmp(file_entries[i].key, key) == 0) {
            return &file_entries[i];
        }
    }
    return NULL;
}

static const char* find_path_for_key(const char *key) {
    FileEntry *fe = find_entry_for_key(key);
    return fe ? fe->path : NULL;
}

int files_is_configured(const char *key) {
    return find_entry_for_key(key) != NULL;
}

int files_is_folder(const char *key) {
    FileEntry *fe = find_entry_for_key(key);
    return fe ? fe->is_folder : 0;
}

int files_has_folders(void) {
    for (int i = 0; i < file_entries_count; i++) {
        if (file_entries[i].is_folder) return 1;
    }
    return 0;
}

int files_load_config(void) {
    char config_path[MAX_PATH_LEN];
    char buffer[2048];

    config_get_path(config_path, sizeof(config_path), FILES_CONFIG_FILENAME);

    SceUID fd = sceIoOpen(config_path, PSP_O_RDONLY, 0);
    if (fd < 0) return -1;

    int bytes = sceIoRead(fd, buffer, sizeof(buffer) - 1);
    sceIoClose(fd);

    if (bytes <= 0) return -1;
    buffer[bytes] = '\0';

    file_entries_count = 0;

    char *ptr = buffer;
    char line[512];

    while (*ptr && file_entries_count < MAX_FILE_ENTRIES) {
        int i = 0;
        while (*ptr && *ptr != '\n' && i < (int)sizeof(line) - 1) {
            line[i++] = *ptr++;
        }
        line[i] = '\0';
        if (*ptr == '\n') ptr++;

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

        FileEntry *entry = &file_entries[file_entries_count];
        strncpy(entry->key, key, MAX_FILE_KEY_LEN - 1);
        entry->key[MAX_FILE_KEY_LEN - 1] = '\0';
        strncpy(entry->path, path, MAX_FILE_PATH_LEN - 1);
        entry->path[MAX_FILE_PATH_LEN - 1] = '\0';

        // A trailing '/' marks a folder (needed when it doesn't exist yet), an existing directory is one too
        int len = strlen(entry->path);
        entry->is_folder = 0;
        if (len > 1 && entry->path[len - 1] == '/') {
            entry->path[len - 1] = '\0';
            entry->is_folder = 1;
        } else {
            SceIoStat st;
            memset(&st, 0, sizeof(st));
            if (sceIoGetstat(entry->path, &st) >= 0 && FIO_S_ISDIR(st.st_mode)) entry->is_folder = 1;
        }

        file_entries_count++;
    }

    config_loaded = 1;
    return file_entries_count > 0 ? 0 : -1;
}

static uint64_t psp_datetime_to_timestamp(ScePspDateTime *dt) {
    if (dt->year < 1970) return 0;

    uint64_t ts = dt->year - 1970;
    ts = ts * 365 * 24 * 60 * 60;
    ts += dt->month * 30 * 24 * 60 * 60;
    ts += dt->day * 24 * 60 * 60;
    ts += dt->hour * 60 * 60;
    ts += dt->minute * 60;
    ts += dt->second;
    return ts;
}

// ----------------------------------------------------------------------------
// Folders: synced as one ZIP (stored, no compression) with relative paths.
// Hash = SHA256 over every file's relative path + content, sorted by path;
// must match calculate_folder_hash() in server/app.py and macos/files.c.
// Files and folders whose name starts with '.' are left out.
// ----------------------------------------------------------------------------

#define FOLDER_MAX_DEPTH 8

typedef struct {
    char **paths;     // relative paths, '/' separated
    uint32_t *sizes;
    int count;
    int cap;
    uint64_t newest;  // newest mtime of all files
    uint32_t total;   // total size of all files
} FolderList;

static void folder_list_free(FolderList *fl) {
    for (int i = 0; i < fl->count; i++) free(fl->paths[i]);
    free(fl->paths);
    free(fl->sizes);
    memset(fl, 0, sizeof(*fl));
}

static int folder_list_add(FolderList *fl, const char *rel, uint32_t size) {
    if (fl->count == fl->cap) {
        int cap = fl->cap ? fl->cap * 2 : 32;
        char **paths = realloc(fl->paths, cap * sizeof(char*));
        if (!paths) return -1;
        fl->paths = paths;
        uint32_t *sizes = realloc(fl->sizes, cap * sizeof(uint32_t));
        if (!sizes) return -1;
        fl->sizes = sizes;
        fl->cap = cap;
    }
    fl->paths[fl->count] = strdup(rel);
    if (!fl->paths[fl->count]) return -1;
    fl->sizes[fl->count] = size;
    fl->count++;
    return 0;
}

static uint64_t psp_datetime_to_timestamp(ScePspDateTime *dt);

// Collect all files below root/rel (rel = "" for the folder itself)
static int folder_collect(const char *root, const char *rel, FolderList *fl, int depth) {
    char dirpath[MAX_FILE_PATH_LEN * 2];
    char child[MAX_FILE_PATH_LEN];
    SceIoDirent dir;

    if (depth > FOLDER_MAX_DEPTH) return 0;

    if (rel[0]) snprintf(dirpath, sizeof(dirpath), "%s/%s", root, rel);
    else snprintf(dirpath, sizeof(dirpath), "%s", root);

    SceUID dfd = sceIoDopen(dirpath);
    if (dfd < 0) return -1;

    int ret = 0;
    memset(&dir, 0, sizeof(dir));
    while (ret == 0 && sceIoDread(dfd, &dir) > 0) {
        if (dir.d_name[0] != '.') {
            int n = rel[0] ? snprintf(child, sizeof(child), "%s/%s", rel, dir.d_name)
                           : snprintf(child, sizeof(child), "%s", dir.d_name);

            if (n < 0 || n >= (int)sizeof(child)) {
                ret = -1;  // path too long: fail instead of syncing a cut-off name
            } else if (FIO_S_ISDIR(dir.d_stat.st_mode)) {
                if (folder_collect(root, child, fl, depth + 1) < 0) ret = -1;
            } else {
                uint64_t ts = psp_datetime_to_timestamp(&dir.d_stat.sce_st_mtime);
                if (ts > fl->newest) fl->newest = ts;
                fl->total += (uint32_t)dir.d_stat.st_size;
                if (folder_list_add(fl, child, (uint32_t)dir.d_stat.st_size) < 0) ret = -1;
            }
        }
        memset(&dir, 0, sizeof(dir));
    }
    sceIoDclose(dfd);
    return ret;
}

static int cmp_paths(const void *a, const void *b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

// Scan a folder: sorted file list (sizes stay with their paths)
static int folder_scan(const char *root, FolderList *fl) {
    memset(fl, 0, sizeof(*fl));
    if (folder_collect(root, "", fl, 0) < 0) {
        folder_list_free(fl);
        return -1;
    }
    // Sort paths, then look the sizes up again (stat) to keep the code simple
    qsort(fl->paths, fl->count, sizeof(char*), cmp_paths);
    char full[MAX_FILE_PATH_LEN * 2];
    for (int i = 0; i < fl->count; i++) {
        SceIoStat st;
        memset(&st, 0, sizeof(st));
        snprintf(full, sizeof(full), "%s/%s", root, fl->paths[i]);
        fl->sizes[i] = (sceIoGetstat(full, &st) >= 0) ? (uint32_t)st.st_size : 0;
    }
    return 0;
}

static int folder_hash(const char *root, const FolderList *fl, char *hash_out) {
    SHA256_CTX ctx;
    uint8_t hash[32];
    uint8_t buf[4096];
    char full[MAX_FILE_PATH_LEN * 2];

    sha256_init(&ctx);
    for (int i = 0; i < fl->count; i++) {
        sha256_update(&ctx, (const uint8_t*)fl->paths[i], strlen(fl->paths[i]));
        snprintf(full, sizeof(full), "%s/%s", root, fl->paths[i]);
        SceUID fd = sceIoOpen(full, PSP_O_RDONLY, 0);
        if (fd < 0) return -1;
        int bytes;
        while ((bytes = sceIoRead(fd, buf, sizeof(buf))) > 0) {
            sha256_update(&ctx, buf, bytes);
        }
        sceIoClose(fd);
    }
    sha256_final(&ctx, hash);

    for (int j = 0; j < 32; j++) {
        sprintf(&hash_out[j * 2], "%02x", hash[j]);
    }
    hash_out[64] = '\0';
    return 0;
}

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

static int folder_pack(const char *root, uint8_t **buffer, uint32_t *size) {
    FolderList fl;
    if (folder_scan(root, &fl) < 0 || fl.count == 0) {
        folder_list_free(&fl);
        return -1;
    }

    uint32_t total_size = sizeof(ZipEndCentral);
    for (int i = 0; i < fl.count; i++) {
        uint32_t name_len = strlen(fl.paths[i]);
        total_size += sizeof(ZipLocalHeader) + name_len + fl.sizes[i];
        total_size += sizeof(ZipCentralHeader) + name_len;
    }

    uint8_t *out = malloc(total_size);
    uint32_t *offsets = malloc(fl.count * sizeof(uint32_t));
    uint32_t *crcs = malloc(fl.count * sizeof(uint32_t));
    if (!out || !offsets || !crcs) {
        free(out);
        free(offsets);
        free(crcs);
        folder_list_free(&fl);
        return -1;
    }

    uint8_t *ptr = out;
    char full[MAX_FILE_PATH_LEN * 2];
    int ok = 1;

    for (int i = 0; i < fl.count && ok; i++) {
        uint16_t name_len = strlen(fl.paths[i]);
        uint8_t *data = ptr + sizeof(ZipLocalHeader) + name_len;

        // Read the file straight into the buffer behind its header
        snprintf(full, sizeof(full), "%s/%s", root, fl.paths[i]);
        SceUID fd = sceIoOpen(full, PSP_O_RDONLY, 0);
        if (fd < 0) { ok = 0; break; }
        int bytes = fl.sizes[i] ? sceIoRead(fd, data, fl.sizes[i]) : 0;
        sceIoClose(fd);
        if (bytes != (int)fl.sizes[i]) { ok = 0; break; }

        offsets[i] = ptr - out;
        crcs[i] = crc32(0, data, fl.sizes[i]);

        ZipLocalHeader lh;
        memset(&lh, 0, sizeof(lh));
        lh.signature = ZIP_LOCAL_HEADER_SIG;
        lh.version_needed = 10;
        lh.crc32 = crcs[i];
        lh.compressed_size = fl.sizes[i];
        lh.uncompressed_size = fl.sizes[i];
        lh.filename_len = name_len;
        memcpy(ptr, &lh, sizeof(lh));
        memcpy(ptr + sizeof(lh), fl.paths[i], name_len);
        ptr = data + fl.sizes[i];
    }

    if (ok) {
        uint32_t central_start = ptr - out;
        for (int i = 0; i < fl.count; i++) {
            uint16_t name_len = strlen(fl.paths[i]);
            ZipCentralHeader ch;
            memset(&ch, 0, sizeof(ch));
            ch.signature = ZIP_CENTRAL_HEADER_SIG;
            ch.version_made = 10;
            ch.version_needed = 10;
            ch.crc32 = crcs[i];
            ch.compressed_size = fl.sizes[i];
            ch.uncompressed_size = fl.sizes[i];
            ch.filename_len = name_len;
            ch.local_header_offset = offsets[i];
            memcpy(ptr, &ch, sizeof(ch));
            memcpy(ptr + sizeof(ch), fl.paths[i], name_len);
            ptr += sizeof(ch) + name_len;
        }

        ZipEndCentral ec;
        memset(&ec, 0, sizeof(ec));
        ec.signature = ZIP_END_CENTRAL_SIG;
        ec.entries_on_disk = fl.count;
        ec.total_entries = fl.count;
        ec.central_size = (ptr - out) - central_start;
        ec.central_offset = central_start;
        memcpy(ptr, &ec, sizeof(ec));
        ptr += sizeof(ec);
    }

    free(offsets);
    free(crcs);
    folder_list_free(&fl);

    if (!ok) {
        free(out);
        return -1;
    }
    *buffer = out;
    *size = ptr - out;
    return 0;
}

// Reject names that could write outside the folder
static int is_safe_rel_path(const char *name) {
    if (!name[0] || name[0] == '/' || strchr(name, '\\') || strchr(name, ':')) return 0;
    const char *p = name;
    while (*p) {
        const char *slash = strchr(p, '/');
        int len = slash ? (int)(slash - p) : (int)strlen(p);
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
    char tmp[MAX_FILE_PATH_LEN * 2];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    // Start after "ms0:/" so the device root itself is not created
    char *p = strchr(tmp, ':');
    p = p ? p + 2 : tmp + 1;
    for (; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            sceIoMkdir(tmp, 0777);
            *p = '/';
        }
    }
}

// Write the ZIP's files into the folder; local files that are not in the ZIP are kept
static int folder_unpack(const char *root, const uint8_t *buffer, uint32_t size) {
    char full[MAX_FILE_PATH_LEN * 2];
    char name[MAX_FILE_PATH_LEN];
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
        SceUID fd = sceIoOpen(full, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
        if (fd < 0) return -1;
        int w = lh.uncompressed_size ? sceIoWrite(fd, ptr, lh.uncompressed_size) : 0;
        sceIoClose(fd);
        if (w != (int)lh.uncompressed_size) return -1;

        ptr += lh.compressed_size;
        written++;
    }

    return written > 0 ? 0 : -1;
}

int files_scan_local(SaveList *list, ScanProgressCallback cb) {
    memset(list, 0, sizeof(*list));

    if (!config_loaded) {
        if (files_load_config() < 0) return 0;
    }

    for (int i = 0; i < file_entries_count && list->count < MAX_SAVES; i++) {
        FileEntry *fe = &file_entries[i];
        SaveEntry *entry = &list->entries[list->count];

        strncpy(entry->game_id, fe->key, GAME_ID_LEN - 1);
        entry->game_id[GAME_ID_LEN - 1] = '\0';
        strncpy(entry->title, fe->key, TITLE_LEN - 1);
        entry->title[TITLE_LEN - 1] = '\0';
        entry->action = SYNC_ACTION_NONE;
        entry->exists_remote = 0;

        if (cb) {
            cb(i + 1, file_entries_count, fe->key, fe->key);
        }

        if (fe->is_folder) {
            // Folder: hash/mtime/size over all files in it; empty or missing = not local
            FolderList fl;
            entry->exists_local = 0;
            entry->hash[0] = '\0';
            entry->modified = 0;
            entry->size = 0;
            if (folder_scan(fe->path, &fl) == 0 && fl.count > 0 &&
                folder_hash(fe->path, &fl, entry->hash) == 0) {
                entry->exists_local = 1;
                entry->modified = fl.newest;
                entry->size = fl.total;
            } else {
                entry->hash[0] = '\0';
            }
            folder_list_free(&fl);
            list->count++;
            continue;
        }

        // Stat the file
        SceIoStat stat;
        memset(&stat, 0, sizeof(stat));
        if (sceIoGetstat(fe->path, &stat) < 0) {
            // File doesn't exist locally
            entry->exists_local = 0;
            entry->hash[0] = '\0';
            entry->modified = 0;
            entry->size = 0;
            list->count++;
            continue;
        }

        entry->exists_local = 1;
        entry->size = (uint32_t)stat.st_size;
        entry->modified = psp_datetime_to_timestamp(&stat.sce_st_mtime);

        // Calculate SHA256 of raw file content
        SHA256_CTX ctx;
        uint8_t hash[32];
        uint8_t buf[4096];

        sha256_init(&ctx);

        SceUID fd = sceIoOpen(fe->path, PSP_O_RDONLY, 0);
        if (fd >= 0) {
            int bytes;
            while ((bytes = sceIoRead(fd, buf, sizeof(buf))) > 0) {
                sha256_update(&ctx, buf, bytes);
            }
            sceIoClose(fd);
        }

        sha256_final(&ctx, hash);

        for (int j = 0; j < 32; j++) {
            sprintf(&entry->hash[j * 2], "%02x", hash[j]);
        }
        entry->hash[64] = '\0';

        list->count++;
    }

    return 0;
}

int files_read(const char *key, uint8_t **buffer, uint32_t *size) {
    const char *path = find_path_for_key(key);
    if (!path) return -1;
    if (files_is_folder(key)) return folder_pack(path, buffer, size);

    SceIoStat stat;
    memset(&stat, 0, sizeof(stat));
    if (sceIoGetstat(path, &stat) < 0) return -1;

    uint32_t file_size = (uint32_t)stat.st_size;
    if (file_size == 0) return -1;

    *buffer = malloc(file_size);
    if (!*buffer) return -1;

    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0) {
        free(*buffer);
        *buffer = NULL;
        return -1;
    }

    int bytes_read = sceIoRead(fd, *buffer, file_size);
    sceIoClose(fd);

    if (bytes_read <= 0) {
        free(*buffer);
        *buffer = NULL;
        return -1;
    }

    *size = (uint32_t)bytes_read;
    return 0;
}

int files_write(const char *key, const uint8_t *buffer, uint32_t size) {
    const char *path = find_path_for_key(key);
    if (!path) return -1;
    if (files_is_folder(key)) return folder_unpack(path, buffer, size);

    // Create parent directories if needed
    char dir[MAX_FILE_PATH_LEN];
    strncpy(dir, path, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = '\0';
    char *last_slash = strrchr(dir, '/');
    if (last_slash) {
        *last_slash = '\0';
        sceIoMkdir(dir, 0777);
    }

    SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return -1;

    int written = sceIoWrite(fd, buffer, size);
    sceIoClose(fd);

    return (written == (int)size) ? 0 : -1;
}
