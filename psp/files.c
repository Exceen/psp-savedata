#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "config.h"
#include "files.h"

#define FILES_CONFIG_FILENAME "savedata-sync-files.conf"

typedef struct {
    char key[MAX_FILE_KEY_LEN];
    char path[MAX_FILE_PATH_LEN];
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

static const char* find_path_for_key(const char *key) {
    for (int i = 0; i < file_entries_count; i++) {
        if (strcmp(file_entries[i].key, key) == 0) {
            return file_entries[i].path;
        }
    }
    return NULL;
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
