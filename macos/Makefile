# SaveData Sync - macOS CLI Tool

TARGET = savedata-sync
SRCS = main.c config.c saves.c sync.c net.c files.c
OBJS = $(SRCS:.c=.o)

CC = cc
CFLAGS = -Wall -Wextra -O2
LDFLAGS = -lcurl -lz

# macOS specific
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
    # Homebrew paths (Intel and Apple Silicon)
    BREW_PREFIX := $(shell brew --prefix 2>/dev/null || echo /usr/local)
    CFLAGS += -I$(BREW_PREFIX)/include
    LDFLAGS += -L$(BREW_PREFIX)/lib
endif

.PHONY: all clean install

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)

install: $(TARGET)
	install -m 755 $(TARGET) /usr/local/bin/

# Dependencies
main.o: main.c types.h config.h saves.h sync.h net.h
config.o: config.c config.h
saves.o: saves.c saves.h config.h types.h
sync.o: sync.c sync.h saves.h net.h types.h files.h
files.o: files.c files.h config.h saves.h net.h sync.h types.h
net.o: net.c net.h config.h types.h
