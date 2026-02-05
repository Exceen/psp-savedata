TARGET = SaveDataSync
OBJS = main.o net.o saves.o sync.o ui.o

INCDIR =
CFLAGS = -O2 -G0 -Wall -DPSP
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS = $(CFLAGS)

LIBDIR =
LDFLAGS =
LIBS = -lpsphttp -lpspssl -lpspwlan \
       -lpspnet_apctl -lpspnet_inet -lpspnet \
       -lpsputility -lpspgu -lz -lm

BUILD_PRX = 1
PSP_FW_VERSION = 660
PSP_LARGE_MEMORY = 1

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = SaveData Sync
PSP_EBOOT_ICON = ICON0.PNG

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
