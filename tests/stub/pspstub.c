// Host implementation of the PSP SDK stand-ins (see pspstub.h).
//   MS0_ROOT          host folder that is the memory stick (ms0:/)
//   PSP_CLOCK_OFFSET  seconds added to every file time the "PSP" sees (wrong PSP clock)
//   PSP_TZ_UTC=1      PSP file times in UTC instead of local time
//   PSP_BUTTONS       comma-separated button script for ui_wait_buttons (X,O,SQUARE,TRIANGLE,UP,DOWN,LEFT,RIGHT,START);
//                     without it, one button name per line is read from stdin after each screen
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <sys/stat.h>

#include "pspstub.h"

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

static void host_path(const char *psp, char *out, size_t out_size) {
    const char *root = getenv("MS0_ROOT");
    if (!root) { fprintf(stderr, "MS0_ROOT not set\n"); exit(90); }
    if (strncmp(psp, "ms0:/", 5) == 0) snprintf(out, out_size, "%s/%s", root, psp + 5);
    else if (strncmp(psp, "ms0:", 4) == 0) snprintf(out, out_size, "%s/%s", root, psp + 4);
    else { fprintf(stderr, "non-ms0 path: %s\n", psp); snprintf(out, out_size, "%s/__invalid__/%s", root, psp); }
}

static void to_psp_time(time_t t, ScePspDateTime *dt) {
    const char *off = getenv("PSP_CLOCK_OFFSET");
    if (off) t += atol(off);
    struct tm tmv;
    if (getenv("PSP_TZ_UTC") && atoi(getenv("PSP_TZ_UTC"))) gmtime_r(&t, &tmv);
    else localtime_r(&t, &tmv);
    dt->year = tmv.tm_year + 1900;
    dt->month = tmv.tm_mon + 1;
    dt->day = tmv.tm_mday;
    dt->hour = tmv.tm_hour;
    dt->minute = tmv.tm_min;
    dt->second = tmv.tm_sec;
    dt->microsecond = 0;
}

static void fill_stat(const struct stat *st, SceIoStat *out) {
    memset(out, 0, sizeof(*out));
    out->st_mode = S_ISDIR(st->st_mode) ? FIO_S_IFDIR : FIO_S_IFREG;
    out->st_size = st->st_size;
    to_psp_time(st->st_mtime, &out->sce_st_mtime);
    to_psp_time(st->st_ctime, &out->sce_st_ctime);
    to_psp_time(st->st_atime, &out->sce_st_atime);
}

// ---------------------------------------------------------------------------
// IO
// ---------------------------------------------------------------------------

SceUID sceIoOpen(const char *file, int flags, int mode) {
    char p[1024];
    host_path(file, p, sizeof(p));
    int f = 0;
    if ((flags & PSP_O_RDWR) == PSP_O_RDWR) f = O_RDWR;
    else if (flags & PSP_O_WRONLY) f = O_WRONLY;
    else f = O_RDONLY;
    if (flags & PSP_O_CREAT) f |= O_CREAT;
    if (flags & PSP_O_TRUNC) f |= O_TRUNC;
    if (flags & PSP_O_APPEND) f |= O_APPEND;
    (void)mode;
    int fd = open(p, f, 0644);
    return fd < 0 ? -1 : fd;
}

int sceIoClose(SceUID fd) { return close(fd); }
int sceIoRead(SceUID fd, void *data, SceSize size) { return (int)read(fd, data, size); }
int sceIoWrite(SceUID fd, const void *data, SceSize size) { return (int)write(fd, data, size); }
int sceIoLseek32(SceUID fd, int offset, int whence) {
    int w = whence == PSP_SEEK_END ? SEEK_END : whence == PSP_SEEK_CUR ? SEEK_CUR : SEEK_SET;
    return (int)lseek(fd, offset, w);
}

int sceIoGetstat(const char *file, SceIoStat *out) {
    char p[1024];
    struct stat st;
    host_path(file, p, sizeof(p));
    if (stat(p, &st) != 0) return -1;
    fill_stat(&st, out);
    return 0;
}

int sceIoMkdir(const char *dir, int mode) {
    char p[1024];
    (void)mode;
    host_path(dir, p, sizeof(p));
    return mkdir(p, 0755) == 0 ? 0 : -1;
}

#define MAX_DIRS 64
static struct { DIR *d; char path[1024]; } dirs[MAX_DIRS];

SceUID sceIoDopen(const char *dirname) {
    char p[1024];
    host_path(dirname, p, sizeof(p));
    DIR *d = opendir(p);
    if (!d) return -1;
    for (int i = 0; i < MAX_DIRS; i++) {
        if (!dirs[i].d) {
            dirs[i].d = d;
            snprintf(dirs[i].path, sizeof(dirs[i].path), "%s", p);
            return 1000 + i;
        }
    }
    closedir(d);
    return -1;
}

int sceIoDread(SceUID fd, SceIoDirent *dir) {
    int i = fd - 1000;
    if (i < 0 || i >= MAX_DIRS || !dirs[i].d) return -1;
    struct dirent *de;
    while ((de = readdir(dirs[i].d)) != NULL) {
        // The PSP lists "." and ".." too; keep them, the code must skip them
        char full[2048];
        struct stat st;
        snprintf(full, sizeof(full), "%s/%s", dirs[i].path, de->d_name);
        if (stat(full, &st) != 0) continue;
        memset(dir, 0, sizeof(*dir));
        fill_stat(&st, &dir->d_stat);
        snprintf(dir->d_name, sizeof(dir->d_name), "%s", de->d_name);
        return 1;
    }
    return 0;
}

int sceIoDclose(SceUID fd) {
    int i = fd - 1000;
    if (i < 0 || i >= MAX_DIRS || !dirs[i].d) return -1;
    closedir(dirs[i].d);
    dirs[i].d = NULL;
    return 0;
}

// ---------------------------------------------------------------------------
// Kernel
// ---------------------------------------------------------------------------

int sceKernelDelayThread(unsigned int delay) { (void)delay; return 0; }
void sceKernelExitGame(void) { printf("EXIT GAME\n"); fflush(stdout); exit(0); }
int sceKernelCreateCallback(const char *name, int (*func)(int, int, void *), void *arg) { (void)name; (void)func; (void)arg; return 1; }
int sceKernelRegisterExitCallback(int cbid) { (void)cbid; return 0; }
int sceKernelSleepThreadCB(void) { return 0; }
SceUID sceKernelCreateThread(const char *name, int (*entry)(SceSize, void *), int prio, int stack, unsigned int attr, void *opt) {
    (void)name; (void)entry; (void)prio; (void)stack; (void)attr; (void)opt;
    return -1;  // no exit-callback thread on the host
}
int sceKernelStartThread(SceUID thid, SceSize arglen, void *argp) { (void)thid; (void)arglen; (void)argp; return 0; }

// ---------------------------------------------------------------------------
// Screen (68x34 text buffer)
// ---------------------------------------------------------------------------

#define COLS 68
#define ROWS 34
static char screen[ROWS][COLS + 1];
static int cur_x, cur_y;

void pspDebugScreenClear(void) {
    for (int r = 0; r < ROWS; r++) {
        memset(screen[r], ' ', COLS);
        screen[r][COLS] = '\0';
    }
    cur_x = cur_y = 0;
}
void pspDebugScreenInit(void) { pspDebugScreenClear(); }
void pspDebugScreenSetXY(int x, int y) { cur_x = x; cur_y = y; }
void pspDebugScreenSetTextColor(uint32_t color) { (void)color; }
void pspDebugScreenSetBackColor(uint32_t color) { (void)color; }

int pspDebugScreenPrintf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    for (char *c = buf; *c; c++) {
        if (*c == '\n') { cur_x = 0; cur_y++; continue; }
        if (cur_x >= COLS) { cur_x = 0; cur_y++; }
        if (cur_y >= 0 && cur_y < ROWS) screen[cur_y][cur_x] = *c;
        cur_x++;
    }
    return n;
}

static void dump_screen(void) {
    printf("=== SCREEN ===\n");
    for (int r = 0; r < ROWS; r++) {
        int len = COLS;
        while (len > 0 && screen[r][len - 1] == ' ') len--;
        if (len > 0) printf("|%.*s\n", len, screen[r]);
    }
    printf("=== END ===\n");
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------

// Raw reads (WiFi selection, cancel checks): CROSS held, picks the first connection
int sceCtrlReadBufferPositive(SceCtrlData *pad, int count) {
    (void)count;
    memset(pad, 0, sizeof(*pad));
    pad->Buttons = PSP_CTRL_CROSS;
    return 1;
}
int sceCtrlSetSamplingCycle(int cycle) { (void)cycle; return 0; }
int sceCtrlSetSamplingMode(int mode) { (void)mode; return 0; }

static uint32_t button_code(const char *name) {
    if (!strcmp(name, "X")) return PSP_CTRL_CROSS;
    if (!strcmp(name, "O")) return PSP_CTRL_CIRCLE;
    if (!strcmp(name, "SQUARE")) return PSP_CTRL_SQUARE;
    if (!strcmp(name, "TRIANGLE")) return PSP_CTRL_TRIANGLE;
    if (!strcmp(name, "UP")) return PSP_CTRL_UP;
    if (!strcmp(name, "DOWN")) return PSP_CTRL_DOWN;
    if (!strcmp(name, "LEFT")) return PSP_CTRL_LEFT;
    if (!strcmp(name, "RIGHT")) return PSP_CTRL_RIGHT;
    if (!strcmp(name, "START")) return PSP_CTRL_START;
    fprintf(stderr, "unknown button %s\n", name);
    exit(91);
}

// Replaces ui_wait_buttons() from ui.c (renamed in the test copy): every wait shows
// the screen and takes the next scripted button
uint32_t ui_wait_buttons(void) {
    static char *script = NULL;
    static char *pos = NULL;
    dump_screen();
    if (!getenv("PSP_BUTTONS")) {
        // Interactive: the test runner answers each screen with one button name per line
        char line[64];
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) { printf("STDIN EOF\n"); fflush(stdout); exit(92); }
        line[strcspn(line, "\r\n")] = '\0';
        printf("PRESS %s\n", line);
        fflush(stdout);
        return button_code(line);
    }
    if (!script) {
        script = strdup(getenv("PSP_BUTTONS"));
        pos = script;
    }
    while (*pos == ',') pos++;
    if (!*pos) {
        printf("SCRIPT END (no more buttons)\n");
        fflush(stdout);
        exit(92);
    }
    char name[32];
    int n = 0;
    while (*pos && *pos != ',' && n < 31) name[n++] = *pos++;
    name[n] = '\0';
    printf("PRESS %s\n", name);
    fflush(stdout);
    return button_code(name);
}

// ---------------------------------------------------------------------------
// Utility / net
// ---------------------------------------------------------------------------

int sceUtilityCheckNetParam(int id) { return id == 1 ? 0 : -1; }
int sceUtilityGetNetParam(int conf, int param, netData *data) {
    (void)conf; (void)param;
    snprintf(data->asString, sizeof(data->asString), "TestWifi");
    return 0;
}
int sceUtilityLoadModule(int module) { (void)module; return 0; }
int pspSdkInetInit(void) { return 0; }
int sceNetApctlConnect(int conn) { (void)conn; return 0; }
int sceNetApctlGetState(int *state) { *state = 4; return 0; }
int sceNetApctlDisconnect(void) { return 0; }
int sceNetApctlGetInfo(int code, union SceNetApctlInfo *info) {
    (void)code;
    snprintf(info->ip, sizeof(info->ip), "127.0.0.1");
    return 0;
}
