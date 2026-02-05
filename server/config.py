import os

# Server settings
HOST = os.environ.get("SYNC_HOST", "0.0.0.0")
PORT = int(os.environ.get("SYNC_PORT", 8080))

# Storage path for saves
SAVES_DIR = os.environ.get("SYNC_SAVES_DIR", os.path.expanduser("~/psp-saves"))

# Authentication
API_KEY = os.environ.get("SYNC_API_KEY", "change-me-to-a-secure-key")

# Limits
MAX_SAVE_SIZE = 16 * 1024 * 1024  # 16MB max per save

# Backups
MAX_BACKUPS_PER_GAME = 20
