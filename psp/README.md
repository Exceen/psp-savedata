# SaveData Sync - PSP Homebrew

PSP homebrew application to sync save data with a remote server.

## Building

### Prerequisites

1. Install PSPSDK (part of [pspdev toolchain](https://github.com/pspdev/pspdev))
2. Set up environment:
   ```bash
   export PSPDEV=/usr/local/pspdev
   export PATH=$PATH:$PSPDEV/bin
   ```

### Configure

Edit `config.h` and set:
- `SERVER_HOST` - Your Raspberry Pi hostname/IP
- `SERVER_PORT` - Server port (default 8080)
- `API_KEY` - Your secret API key

### Build

```bash
make
```

This produces `EBOOT.PBP`.

### Install

1. Copy `EBOOT.PBP` to `ms0:/PSP/GAME/SaveDataSync/EBOOT.PBP`
2. Optionally add `ICON0.PNG` (144x80) for custom icon

## Usage

1. Connect to WiFi (must have connection 1 configured in PSP network settings)
2. Run SaveData Sync from XMB
3. Select "Sync Saves"
4. Review list of changed saves
5. Optionally switch single rows off with SQUARE (or all with TRIANGLE)
   and flip a row between UPLOAD and DOWNLOAD with LEFT/RIGHT (e.g. to restore the server copy
   after testing; a flipped row is marked with `*`)
6. Press X to sync the rows that are switched on

The direction is chosen by what changed since the last sync (remembered in
`savedata-sync-saves.state` / `savedata-sync-files.state` next to the EBOOT). A row marked `!`
changed on the PSP AND on the server, or differs on its first sync (no history yet): syncing it
overwrites one side, so X asks for confirmation. The direction shown is only a suggestion by
timestamp; check it and flip it with LEFT/RIGHT if needed.

### Sync Files

"Sync Files" syncs the entries of `savedata-sync-files.conf` (next to the EBOOT), one per line:

```
key=ms0:/path/to/file
key=ms0:/path/to/folder/
```

An entry ending in `/` (or pointing to an existing folder) is a folder: it is synced as one ZIP
with all files in it, including subfolders. Downloading a folder overwrites the files from the
server and keeps local files that are not on the server. Names starting with `.` are left out.

## Controls

- D-Pad: Navigate
- X: Confirm/Select
- SQUARE: Switch the selected row on/off (sync list)
- TRIANGLE: Switch all rows on/off (sync list)
- LEFT/RIGHT: Flip the selected row between UPLOAD and DOWNLOAD (sync list, only if it exists locally and on the server)
- O: Cancel/Back
- START: Cancel sync in progress

## File Structure

```
psp/
├── main.c      - Entry point, main loop
├── net.c/h     - HTTP networking
├── saves.c/h   - SAVEDATA scanning, hashing, packing
├── sync.c/h    - Sync logic
├── ui.c/h      - User interface
├── config.h    - Configuration
├── types.h     - Common types
└── Makefile
```
