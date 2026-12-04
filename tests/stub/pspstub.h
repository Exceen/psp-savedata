// Host (macOS) stand-ins for the PSP SDK, so the real psp/*.c code can run in tests.
// ms0:/ maps to $MS0_ROOT, the screen is captured as text, buttons come from $PSP_BUTTONS.
#ifndef PSPSTUB_H
#define PSPSTUB_H

#include <stdint.h>
#include <stddef.h>

typedef int SceUID;
typedef unsigned int SceSize;
typedef uint32_t u32;

// Module / thread macros (no-ops on the host)
#define PSP_MODULE_INFO(name, attr, major, minor) extern int psp_stub_module_info_unused
#define PSP_MAIN_THREAD_ATTR(attr) extern int psp_stub_thread_attr_unused
#define PSP_HEAP_SIZE_KB(kb) extern int psp_stub_heap_unused
#define THREAD_ATTR_USER 0x80000000
#define THREAD_ATTR_VFPU 0x00004000

// ---- IO ----
typedef struct ScePspDateTime {
    unsigned short year, month, day, hour, minute, second;
    unsigned int microsecond;
} ScePspDateTime;

typedef struct SceIoStat {
    int st_mode;
    unsigned int st_attr;
    int64_t st_size;
    ScePspDateTime sce_st_ctime;
    ScePspDateTime sce_st_atime;
    ScePspDateTime sce_st_mtime;
    unsigned int st_private[6];
} SceIoStat;

typedef struct SceIoDirent {
    SceIoStat d_stat;
    char d_name[256];
    void *d_private;
    int dummy;
} SceIoDirent;

#define FIO_S_IFDIR 0x1000
#define FIO_S_IFREG 0x2000
#define FIO_S_ISDIR(m) (((m) & 0xF000) == FIO_S_IFDIR)
#define FIO_S_ISREG(m) (((m) & 0xF000) == FIO_S_IFREG)

#define PSP_O_RDONLY 0x0001
#define PSP_O_WRONLY 0x0002
#define PSP_O_RDWR   0x0003
#define PSP_O_APPEND 0x0100
#define PSP_O_CREAT  0x0200
#define PSP_O_TRUNC  0x0400
#define PSP_SEEK_SET 0
#define PSP_SEEK_CUR 1
#define PSP_SEEK_END 2

SceUID sceIoOpen(const char *file, int flags, int mode);
int sceIoClose(SceUID fd);
int sceIoRead(SceUID fd, void *data, SceSize size);
int sceIoWrite(SceUID fd, const void *data, SceSize size);
int sceIoLseek32(SceUID fd, int offset, int whence);
int sceIoGetstat(const char *file, SceIoStat *stat);
int sceIoMkdir(const char *dir, int mode);
SceUID sceIoDopen(const char *dirname);
int sceIoDread(SceUID fd, SceIoDirent *dir);
int sceIoDclose(SceUID fd);

// ---- Kernel ----
int sceKernelDelayThread(unsigned int delay);
void sceKernelExitGame(void);
int sceKernelCreateCallback(const char *name, int (*func)(int, int, void *), void *arg);
int sceKernelRegisterExitCallback(int cbid);
int sceKernelSleepThreadCB(void);
SceUID sceKernelCreateThread(const char *name, int (*entry)(SceSize, void *), int prio, int stack, unsigned int attr, void *opt);
int sceKernelStartThread(SceUID thid, SceSize arglen, void *argp);

// ---- Controller ----
typedef struct SceCtrlData {
    unsigned int TimeStamp;
    unsigned int Buttons;
    unsigned char Lx, Ly;
    unsigned char Rsrv[6];
} SceCtrlData;

#define PSP_CTRL_SELECT   0x000001
#define PSP_CTRL_START    0x000008
#define PSP_CTRL_UP       0x000010
#define PSP_CTRL_RIGHT    0x000020
#define PSP_CTRL_DOWN     0x000040
#define PSP_CTRL_LEFT     0x000080
#define PSP_CTRL_TRIANGLE 0x001000
#define PSP_CTRL_CIRCLE   0x002000
#define PSP_CTRL_CROSS    0x004000
#define PSP_CTRL_SQUARE   0x008000
#define PSP_CTRL_MODE_ANALOG 1

int sceCtrlReadBufferPositive(SceCtrlData *pad, int count);
int sceCtrlSetSamplingCycle(int cycle);
int sceCtrlSetSamplingMode(int mode);

// ---- Debug screen ----
void pspDebugScreenInit(void);
void pspDebugScreenClear(void);
void pspDebugScreenSetXY(int x, int y);
void pspDebugScreenSetTextColor(uint32_t color);
void pspDebugScreenSetBackColor(uint32_t color);
int pspDebugScreenPrintf(const char *fmt, ...);

// ---- Utility / net ----
typedef union {
    u32 asUint;
    char asString[128];
} netData;

#define PSP_NETPARAM_NAME 0
#define PSP_MODULE_NET_COMMON 0x0100
#define PSP_MODULE_NET_INET   0x0101
#define PSP_NET_APCTL_INFO_IP 8

union SceNetApctlInfo {
    char name[64];
    char ip[16];
    char raw[128];
};

int sceUtilityCheckNetParam(int id);
int sceUtilityGetNetParam(int conf, int param, netData *data);
int sceUtilityLoadModule(int module);
int pspSdkInetInit(void);
int sceNetApctlConnect(int conn);
int sceNetApctlGetState(int *state);
int sceNetApctlDisconnect(void);
int sceNetApctlGetInfo(int code, union SceNetApctlInfo *info);

#endif
