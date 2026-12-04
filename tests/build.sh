#!/bin/sh
# Builds the PSP client (../psp) for the Mac with the SDK stand-ins in stub/.
# Output: build/psp-host
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="${PSP_SRC:-$HERE/../psp}"
B="${BUILD_DIR:-$HERE/build}"
mkdir -p "$B/src"
cp "$SRC"/*.c "$SRC"/*.h "$B/src/"
# The scripted ui_wait_buttons() lives in pspstub.c: rename the real one in the copy
/usr/bin/sed -i '' 's/^uint32_t ui_wait_buttons(void) {/static uint32_t ui_wait_buttons_real_unused(void) {/' "$B/src/ui.c"
grep -q "ui_wait_buttons_real_unused" "$B/src/ui.c"
cc -std=gnu99 -O1 -g -w -I"$HERE/stub" -I"$B/src" -Dmain=psp_main -c "$B/src/main.c" -o "$B/main.o"
cc -std=gnu99 -O1 -g -w -I"$HERE/stub" -I"$B/src" -o "$B/psp-host" "$B/main.o" \
  "$B/src/config.c" "$B/src/net.c" "$B/src/saves.c" "$B/src/files.c" "$B/src/sync.c" "$B/src/ui.c" \
  "$HERE/stub/pspstub.c" "$HERE/stub/driver.c" -lz
echo "built $B/psp-host"
