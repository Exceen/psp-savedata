// Entry point of the host build: runs the PSP app's main() as if started from
// ms0:/PSP/GAME/SaveDataSync/EBOOT.PBP
#include <signal.h>
int psp_main(int argc, char *argv[]);
int main(void) {
    char exe[] = "ms0:/PSP/GAME/SaveDataSync/EBOOT.PBP";
    char *argv[] = { exe, 0 };
    signal(SIGPIPE, SIG_IGN);
    return psp_main(1, argv);
}
