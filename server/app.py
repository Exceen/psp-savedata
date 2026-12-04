#!/usr/bin/env python3
"""
SaveData Sync Server
REST API for PSP save data synchronization
"""

import hashlib
import json
import os
import shutil
import zipfile
from datetime import datetime
from functools import wraps
from io import BytesIO
from pathlib import Path

from flask import Flask, request, jsonify, send_file, Response

import config

app = Flask(__name__)


@app.before_request
def handle_method_override():
    """Handle X-HTTP-Method-Override header for clients that don't support PUT/DELETE."""
    if request.method == "POST":
        override = request.headers.get("X-HTTP-Method-Override", "").upper()
        if override in ("PUT", "DELETE"):
            request.environ["REQUEST_METHOD"] = override


def get_saves_dir() -> Path:
    """Get and ensure saves directory exists."""
    path = Path(config.SAVES_DIR)
    path.mkdir(parents=True, exist_ok=True)
    return path


def get_backups_dir(game_id: str) -> Path:
    """Get and ensure backups directory for a game exists."""
    path = get_saves_dir() / "backups" / game_id
    path.mkdir(parents=True, exist_ok=True)
    return path


def create_backup(game_id: str) -> bool:
    """Create a backup of the current save before overwriting.

    Returns True if backup was created, False if no existing save.
    """
    saves_dir = get_saves_dir()
    save_path = saves_dir / f"{game_id}.zip"

    if not save_path.exists():
        return False

    backups_dir = get_backups_dir(game_id)
    timestamp = datetime.now().strftime("%Y-%m-%d_%H%M%S")
    backup_path = backups_dir / f"{timestamp}.zip"

    # Copy current save to backup
    shutil.copy2(save_path, backup_path)

    # Also backup metadata if exists
    meta_path = saves_dir / f"{game_id}.json"
    if meta_path.exists():
        backup_meta_path = backups_dir / f"{timestamp}.json"
        shutil.copy2(meta_path, backup_meta_path)

    # Prune old backups
    prune_backups(game_id)

    return True


def prune_backups(game_id: str) -> int:
    """Remove old backups keeping only the most recent MAX_BACKUPS_PER_GAME.

    Returns number of backups deleted.
    """
    backups_dir = get_backups_dir(game_id)

    # Get all backup zip files sorted by name (which includes timestamp)
    backups = sorted(backups_dir.glob("*.zip"), reverse=True)

    deleted = 0
    for old_backup in backups[config.MAX_BACKUPS_PER_GAME:]:
        old_backup.unlink()
        # Also delete corresponding metadata
        old_meta = old_backup.with_suffix(".json")
        if old_meta.exists():
            old_meta.unlink()
        deleted += 1

    return deleted


def list_backups(game_id: str) -> list[dict]:
    """List all backups for a game."""
    backups_dir = get_backups_dir(game_id)
    backups = []

    for backup_file in sorted(backups_dir.glob("*.zip"), reverse=True):
        timestamp_str = backup_file.stem
        backups.append({
            "timestamp": timestamp_str,
            "size": backup_file.stat().st_size,
            "hash": calculate_hash(backup_file),
        })

    return backups


def require_api_key(f):
    """Decorator to require valid API key."""
    @wraps(f)
    def decorated(*args, **kwargs):
        api_key = request.headers.get("X-API-Key")
        if not api_key or api_key != config.API_KEY:
            return jsonify({"error": "Unauthorized"}), 401
        return f(*args, **kwargs)
    return decorated


def calculate_hash(save_path: Path) -> str:
    """Calculate SHA256 hash of save contents (matching PSP algorithm).

    PSP calculates hash by hashing each filename + file content.
    We must do the same to get matching hashes.
    """
    if not save_path.exists():
        return ""

    try:
        sha256 = hashlib.sha256()
        with zipfile.ZipFile(save_path, "r") as zf:
            # Sort by the raw name bytes like the clients (strcmp); zipfile decodes names
            # without the UTF-8 flag as cp437, so non-ASCII names need the raw bytes
            entries = sorted(((zip_entry_raw_name(info), info) for info in zf.infolist()),
                             key=lambda e: e[0])
            for raw, info in entries:
                if raw.endswith(b"/"):
                    continue  # Skip directories
                # Hash filename (just the basename, not path)
                basename = raw.split(b"/")[-1]
                if basename.startswith(b"."):
                    continue  # Skip hidden files
                sha256.update(basename)
                # Hash file content
                sha256.update(zf.read(info))
        return sha256.hexdigest()
    except (zipfile.BadZipFile, IOError):
        return ""


def get_save_metadata(game_id: str) -> dict | None:
    """Get metadata for a save."""
    saves_dir = get_saves_dir()
    save_path = saves_dir / f"{game_id}.zip"
    meta_path = saves_dir / f"{game_id}.json"

    if not save_path.exists():
        return None

    metadata = {
        "game_id": game_id,
        "hash": calculate_hash(save_path),
        "size": save_path.stat().st_size,
        "modified": int(save_path.stat().st_mtime),
        "title": game_id,
    }

    # Load additional metadata if exists
    if meta_path.exists():
        try:
            with open(meta_path) as f:
                extra = json.load(f)
                # Use PSP's timestamp as the canonical modified time
                if "modified_psp" in extra:
                    metadata["modified"] = extra["modified_psp"]
        except (json.JSONDecodeError, IOError):
            pass

    # Try to get title from PARAM.SFO in ZIP
    if metadata["title"] == game_id:
        try:
            with zipfile.ZipFile(save_path, "r") as zf:
                if "PARAM.SFO" in zf.namelist():
                    sfo_data = zf.read("PARAM.SFO")
                    title = parse_sfo_title(sfo_data)
                    if title:
                        metadata["title"] = title
        except (zipfile.BadZipFile, IOError):
            pass

    return metadata


def parse_sfo_title(data: bytes) -> str | None:
    """Parse TITLE from PARAM.SFO data."""
    if len(data) < 20:
        return None

    # Check magic
    if data[0:4] != b"\x00PSF":
        return None

    try:
        key_table_start = int.from_bytes(data[8:12], "little")
        data_table_start = int.from_bytes(data[12:16], "little")
        entries_count = int.from_bytes(data[16:20], "little")

        for i in range(entries_count):
            entry_offset = 20 + i * 16
            if entry_offset + 16 > len(data):
                break

            key_offset = int.from_bytes(data[entry_offset:entry_offset + 2], "little")
            data_offset = int.from_bytes(data[entry_offset + 12:entry_offset + 16], "little")

            # Get key name
            key_start = key_table_start + key_offset
            key_end = data.find(b"\x00", key_start)
            if key_end == -1:
                continue
            key = data[key_start:key_end].decode("utf-8", errors="ignore")

            if key == "TITLE":
                # Get value
                value_start = data_table_start + data_offset
                value_end = data.find(b"\x00", value_start)
                if value_end == -1:
                    continue
                return data[value_start:value_end].decode("utf-8", errors="ignore")
    except (ValueError, IndexError):
        pass

    return None


@app.route("/saves", methods=["GET"])
@require_api_key
def list_saves():
    """List all saves with metadata."""
    saves_dir = get_saves_dir()
    saves = []

    for save_file in saves_dir.glob("*.zip"):
        game_id = save_file.stem
        metadata = get_save_metadata(game_id)
        if metadata:
            saves.append(metadata)

    # Sort by title
    saves.sort(key=lambda x: x.get("title", x["game_id"]))

    return jsonify({"saves": saves})


@app.route("/saves/<game_id>", methods=["GET"])
@require_api_key
def download_save(game_id: str):
    """Download a save as ZIP."""
    # Validate game_id (prevent path traversal)
    if not game_id.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid game ID"}), 400

    saves_dir = get_saves_dir()
    save_path = saves_dir / f"{game_id}.zip"

    if not save_path.exists():
        return jsonify({"error": "Save not found"}), 404

    return send_file(
        save_path,
        mimetype="application/octet-stream",
        as_attachment=True,
        download_name=f"{game_id}.zip"
    )


@app.route("/saves/<game_id>", methods=["PUT"])
@require_api_key
def upload_save(game_id: str):
    """Upload a save (ZIP data in body)."""
    # Validate game_id
    if not game_id.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid game ID"}), 400

    # Check content length
    content_length = request.content_length or 0
    if content_length > config.MAX_SAVE_SIZE:
        return jsonify({"error": "Save too large"}), 413

    data = request.get_data()
    if not data:
        return jsonify({"error": "No data received"}), 400

    # Validate it's a valid ZIP
    try:
        with zipfile.ZipFile(BytesIO(data), "r") as zf:
            # Basic validation - just check it's readable
            zf.testzip()
    except zipfile.BadZipFile:
        return jsonify({"error": "Invalid ZIP data"}), 400

    saves_dir = get_saves_dir()
    save_path = saves_dir / f"{game_id}.zip"
    meta_path = saves_dir / f"{game_id}.json"

    # Backup existing save before overwriting
    create_backup(game_id)

    # Write save
    with open(save_path, "wb") as f:
        f.write(data)

    # Store metadata
    modified = request.args.get("modified", type=int)
    if modified:
        metadata = {"modified_psp": modified}  # Store PSP timestamp
        with open(meta_path, "w") as f:
            json.dump(metadata, f)

    return jsonify({"status": "ok", "hash": calculate_hash(save_path)}), 201


@app.route("/saves/<game_id>", methods=["DELETE"])
@require_api_key
def delete_save(game_id: str):
    """Delete a save."""
    # Validate game_id
    if not game_id.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid game ID"}), 400

    saves_dir = get_saves_dir()
    save_path = saves_dir / f"{game_id}.zip"
    meta_path = saves_dir / f"{game_id}.json"

    if not save_path.exists():
        return jsonify({"error": "Save not found"}), 404

    save_path.unlink()
    if meta_path.exists():
        meta_path.unlink()

    return "", 204


@app.route("/saves/<game_id>/backups", methods=["GET"])
@require_api_key
def get_backups(game_id: str):
    """List all backups for a save."""
    if not game_id.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid game ID"}), 400

    backups = list_backups(game_id)
    return jsonify({"game_id": game_id, "backups": backups})


@app.route("/saves/<game_id>/backups/<timestamp>", methods=["GET"])
@require_api_key
def download_backup(game_id: str, timestamp: str):
    """Download a specific backup."""
    if not game_id.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid game ID"}), 400

    # Validate timestamp format (YYYY-MM-DD_HHMMSS)
    if not timestamp.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid timestamp"}), 400

    backups_dir = get_backups_dir(game_id)
    backup_path = backups_dir / f"{timestamp}.zip"

    if not backup_path.exists():
        return jsonify({"error": "Backup not found"}), 404

    return send_file(
        backup_path,
        mimetype="application/octet-stream",
        as_attachment=True,
        download_name=f"{game_id}_{timestamp}.zip"
    )


@app.route("/saves/<game_id>/backups/<timestamp>/restore", methods=["POST"])
@require_api_key
def restore_backup(game_id: str, timestamp: str):
    """Restore a backup to be the current save."""
    if not game_id.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid game ID"}), 400

    if not timestamp.replace("-", "").replace("_", "").isalnum():
        return jsonify({"error": "Invalid timestamp"}), 400

    backups_dir = get_backups_dir(game_id)
    backup_path = backups_dir / f"{timestamp}.zip"

    if not backup_path.exists():
        return jsonify({"error": "Backup not found"}), 404

    saves_dir = get_saves_dir()
    save_path = saves_dir / f"{game_id}.zip"
    meta_path = saves_dir / f"{game_id}.json"

    # Backup current save first
    create_backup(game_id)

    # Restore the backup
    shutil.copy2(backup_path, save_path)

    # Restore metadata if exists
    backup_meta_path = backups_dir / f"{timestamp}.json"
    if backup_meta_path.exists():
        shutil.copy2(backup_meta_path, meta_path)
    elif meta_path.exists():
        meta_path.unlink()

    return jsonify({"status": "ok", "restored": timestamp})


## Files endpoints — raw file sync (parallel to /saves/ but for single files)

def get_files_dir() -> Path:
    """Get and ensure files directory exists."""
    path = get_saves_dir() / "files"
    path.mkdir(parents=True, exist_ok=True)
    return path


def is_valid_file_name(name: str) -> bool:
    """Valid /files name: prevents path traversal and collisions with the
    metadata files (<name>.json) and the backups directory in the files dir."""
    if not name.replace("-", "").replace("_", "").replace(".", "").isalnum():
        return False
    return not name.endswith(".json") and name != "backups"


def get_file_backups_dir(name: str) -> Path:
    """Get and ensure backups directory for a file exists."""
    path = get_files_dir() / "backups" / name
    path.mkdir(parents=True, exist_ok=True)
    return path


def create_file_backup(name: str) -> bool:
    """Create a backup of the current file before overwriting."""
    files_dir = get_files_dir()
    file_path = files_dir / name

    if not file_path.exists():
        return False

    backups_dir = get_file_backups_dir(name)
    timestamp = datetime.now().strftime("%Y-%m-%d_%H%M%S")
    backup_path = backups_dir / timestamp
    shutil.copy2(file_path, backup_path)

    backup_meta_path = backups_dir / f"{timestamp}.json"
    meta_path = files_dir / f"{name}.json"
    if meta_path.exists():
        shutil.copy2(meta_path, backup_meta_path)

    # Prune old backups (non-.json files are the data backups)
    backups = sorted(
        [f for f in backups_dir.iterdir() if not f.suffix == ".json"],
        reverse=True
    )
    for old_backup in backups[config.MAX_BACKUPS_PER_GAME:]:
        old_backup.unlink()
        old_meta = old_backup.with_suffix(".json")
        if old_meta.exists():
            old_meta.unlink()

    return True


def calculate_file_hash(file_path: Path) -> str:
    """Calculate SHA256 hash of raw file content."""
    if not file_path.exists():
        return ""
    try:
        sha256 = hashlib.sha256()
        with open(file_path, "rb") as f:
            while True:
                chunk = f.read(8192)
                if not chunk:
                    break
                sha256.update(chunk)
        return sha256.hexdigest()
    except IOError:
        return ""


def get_file_metadata(name: str) -> dict | None:
    """Get metadata for a file."""
    files_dir = get_files_dir()
    file_path = files_dir / name
    meta_path = files_dir / f"{name}.json"

    if not file_path.exists():
        return None

    metadata = {
        "game_id": name,
        "title": name,
        "hash": calculate_file_hash(file_path),
        "size": file_path.stat().st_size,
        "modified": int(file_path.stat().st_mtime),
    }

    if meta_path.exists():
        try:
            with open(meta_path) as f:
                extra = json.load(f)
                if "modified_psp" in extra:
                    metadata["modified"] = extra["modified_psp"]
        except (json.JSONDecodeError, IOError):
            pass

    return metadata


@app.route("/files", methods=["GET"])
@require_api_key
def list_files():
    """List all synced files with metadata."""
    files_dir = get_files_dir()
    files = []

    for file_path in files_dir.iterdir():
        if file_path.is_dir() or file_path.suffix == ".json":
            continue
        name = file_path.name
        metadata = get_file_metadata(name)
        if metadata:
            files.append(metadata)

    files.sort(key=lambda x: x["game_id"])

    return jsonify({"saves": files})


@app.route("/files/<name>", methods=["GET"])
@require_api_key
def download_file(name: str):
    """Download a raw file."""
    if not is_valid_file_name(name):
        return jsonify({"error": "Invalid file name (letters, digits, - _ . only; not *.json or 'backups')"}), 400

    files_dir = get_files_dir()
    file_path = files_dir / name

    if not file_path.exists():
        return jsonify({"error": "File not found"}), 404

    return send_file(
        file_path,
        mimetype="application/octet-stream",
        as_attachment=True,
        download_name=name
    )


@app.route("/files/<name>", methods=["PUT"])
@require_api_key
def upload_file(name: str):
    """Upload a raw file."""
    if not is_valid_file_name(name):
        return jsonify({"error": "Invalid file name (letters, digits, - _ . only; not *.json or 'backups')"}), 400

    content_length = request.content_length or 0
    if content_length > config.MAX_SAVE_SIZE:
        return jsonify({"error": "File too large"}), 413

    data = request.get_data()
    if not data:
        return jsonify({"error": "No data received"}), 400

    files_dir = get_files_dir()
    file_path = files_dir / name
    meta_path = files_dir / f"{name}.json"

    create_file_backup(name)

    with open(file_path, "wb") as f:
        f.write(data)

    modified = request.args.get("modified", type=int)
    if modified:
        metadata = {"modified_psp": modified}
        with open(meta_path, "w") as f:
            json.dump(metadata, f)

    return jsonify({"status": "ok", "hash": calculate_file_hash(file_path)}), 201


@app.route("/files/<name>", methods=["DELETE"])
@require_api_key
def delete_file(name: str):
    """Delete a file."""
    if not is_valid_file_name(name):
        return jsonify({"error": "Invalid file name (letters, digits, - _ . only; not *.json or 'backups')"}), 400

    files_dir = get_files_dir()
    file_path = files_dir / name
    meta_path = files_dir / f"{name}.json"

    if not file_path.exists():
        return jsonify({"error": "File not found"}), 404

    file_path.unlink()
    if meta_path.exists():
        meta_path.unlink()

    return "", 204


## Folder endpoints — a folder from savedata-sync-files.conf, stored as one ZIP

def get_folders_dir() -> Path:
    """Get and ensure folders directory exists."""
    path = get_saves_dir() / "folders"
    path.mkdir(parents=True, exist_ok=True)
    return path


def is_valid_folder_name(name: str) -> bool:
    """Same rule as for /files names (prevents path traversal)."""
    return name.replace("-", "").replace("_", "").replace(".", "").isalnum()


def zip_entry_raw_name(info: zipfile.ZipInfo) -> bytes:
    """The entry name as the client wrote it (zipfile decodes names without the UTF-8 flag as cp437)."""
    if info.flag_bits & 0x800:
        return info.filename.encode("utf-8")
    return info.filename.encode("cp437")


def calculate_folder_hash(zip_path: Path) -> str:
    """SHA256 over every file's relative path + content, sorted by path.

    Must match folder_hash() in psp/files.c and macos/files.c: directories and
    anything with a path part starting with '.' are left out.
    """
    if not zip_path.exists():
        return ""
    try:
        sha256 = hashlib.sha256()
        with zipfile.ZipFile(zip_path, "r") as zf:
            entries = []
            for info in zf.infolist():
                raw = zip_entry_raw_name(info)
                if raw.endswith(b"/"):
                    continue
                if any(part.startswith(b".") for part in raw.split(b"/")):
                    continue
                entries.append((raw, info))
            for raw, info in sorted(entries, key=lambda e: e[0]):
                sha256.update(raw)
                sha256.update(zf.read(info))
        return sha256.hexdigest()
    except (zipfile.BadZipFile, IOError):
        return ""


def create_folder_backup(name: str) -> bool:
    """Create a backup of the current folder ZIP before overwriting."""
    folders_dir = get_folders_dir()
    zip_path = folders_dir / f"{name}.zip"
    if not zip_path.exists():
        return False

    backups_dir = folders_dir / "backups" / name
    backups_dir.mkdir(parents=True, exist_ok=True)
    timestamp = datetime.now().strftime("%Y-%m-%d_%H%M%S")
    shutil.copy2(zip_path, backups_dir / f"{timestamp}.zip")

    meta_path = folders_dir / f"{name}.json"
    if meta_path.exists():
        shutil.copy2(meta_path, backups_dir / f"{timestamp}.json")

    # Prune old backups
    for old_backup in sorted(backups_dir.glob("*.zip"), reverse=True)[config.MAX_BACKUPS_PER_GAME:]:
        old_backup.unlink()
        old_meta = old_backup.with_suffix(".json")
        if old_meta.exists():
            old_meta.unlink()

    return True


def get_folder_metadata(name: str) -> dict | None:
    """Get metadata for a folder."""
    folders_dir = get_folders_dir()
    zip_path = folders_dir / f"{name}.zip"
    meta_path = folders_dir / f"{name}.json"

    if not zip_path.exists():
        return None

    metadata = {
        "game_id": name,
        "title": name,
        "hash": calculate_folder_hash(zip_path),
        "size": zip_path.stat().st_size,
        "modified": int(zip_path.stat().st_mtime),
    }

    if meta_path.exists():
        try:
            with open(meta_path) as f:
                extra = json.load(f)
                if "modified_psp" in extra:
                    metadata["modified"] = extra["modified_psp"]
        except (json.JSONDecodeError, IOError):
            pass

    return metadata


@app.route("/folders", methods=["GET"])
@require_api_key
def list_folders():
    """List all synced folders with metadata."""
    folders = []
    for zip_path in get_folders_dir().glob("*.zip"):
        metadata = get_folder_metadata(zip_path.stem)
        if metadata:
            folders.append(metadata)

    folders.sort(key=lambda x: x["game_id"])

    return jsonify({"saves": folders})


@app.route("/folders/<name>", methods=["GET"])
@require_api_key
def download_folder(name: str):
    """Download a folder as ZIP."""
    if not is_valid_folder_name(name):
        return jsonify({"error": "Invalid folder name"}), 400

    zip_path = get_folders_dir() / f"{name}.zip"
    if not zip_path.exists():
        return jsonify({"error": "Folder not found"}), 404

    return send_file(
        zip_path,
        mimetype="application/octet-stream",
        as_attachment=True,
        download_name=f"{name}.zip"
    )


@app.route("/folders/<name>", methods=["PUT"])
@require_api_key
def upload_folder(name: str):
    """Upload a folder (ZIP data in body)."""
    if not is_valid_folder_name(name):
        return jsonify({"error": "Invalid folder name"}), 400

    content_length = request.content_length or 0
    if content_length > config.MAX_SAVE_SIZE:
        return jsonify({"error": "Folder too large"}), 413

    data = request.get_data()
    if not data:
        return jsonify({"error": "No data received"}), 400

    try:
        with zipfile.ZipFile(BytesIO(data), "r") as zf:
            if zf.testzip() is not None:
                return jsonify({"error": "Invalid ZIP data"}), 400
    except zipfile.BadZipFile:
        return jsonify({"error": "Invalid ZIP data"}), 400

    folders_dir = get_folders_dir()
    zip_path = folders_dir / f"{name}.zip"
    meta_path = folders_dir / f"{name}.json"

    create_folder_backup(name)

    with open(zip_path, "wb") as f:
        f.write(data)

    modified = request.args.get("modified", type=int)
    if modified:
        with open(meta_path, "w") as f:
            json.dump({"modified_psp": modified}, f)

    return jsonify({"status": "ok", "hash": calculate_folder_hash(zip_path)}), 201


@app.route("/folders/<name>", methods=["DELETE"])
@require_api_key
def delete_folder(name: str):
    """Delete a folder."""
    if not is_valid_folder_name(name):
        return jsonify({"error": "Invalid folder name"}), 400

    folders_dir = get_folders_dir()
    zip_path = folders_dir / f"{name}.zip"
    meta_path = folders_dir / f"{name}.json"

    if not zip_path.exists():
        return jsonify({"error": "Folder not found"}), 404

    zip_path.unlink()
    if meta_path.exists():
        meta_path.unlink()

    return "", 204


@app.route("/health", methods=["GET"])
def health():
    """Health check endpoint (no auth required)."""
    return jsonify({"status": "ok"})


if __name__ == "__main__":
    print(f"SaveData Sync Server")
    print(f"Saves directory: {config.SAVES_DIR}")
    print(f"Listening on {config.HOST}:{config.PORT}")

    app.run(host=config.HOST, port=config.PORT, threaded=True)
