# SaveData Sync Server

REST API server for PSP save data synchronization.

## Setup

### Install

```bash
cd server
python3 -m venv venv
source venv/bin/activate
pip install -r requirements.txt
```

### Configure

Set environment variables or edit `config.py`:

```bash
export SYNC_API_KEY="your-secret-key-here"
export SYNC_SAVES_DIR="/home/pi/psp-saves"
export SYNC_PORT=8080
```

### Run

```bash
python app.py
```

### Systemd Service

1. Edit `savedata-sync.service` with your paths and API key
2. Install:
   ```bash
   sudo cp savedata-sync.service /etc/systemd/system/
   sudo systemctl daemon-reload
   sudo systemctl enable savedata-sync
   sudo systemctl start savedata-sync
   ```
3. Check status:
   ```bash
   sudo systemctl status savedata-sync
   ```

## API Endpoints

All endpoints (except `/health`) require `X-API-Key` header.

| Method | Endpoint | Description |
|--------|----------|-------------|
| GET | `/health` | Health check (no auth) |
| GET | `/saves` | List all saves with metadata |
| GET | `/saves/<game_id>` | Download save as ZIP |
| PUT | `/saves/<game_id>` | Upload save (ZIP body) |
| DELETE | `/saves/<game_id>` | Delete save |
| GET | `/saves/<game_id>/backups` | List all backups for a save |
| GET | `/saves/<game_id>/backups/<timestamp>` | Download a specific backup |
| POST | `/saves/<game_id>/backups/<timestamp>/restore` | Restore a backup |
| GET | `/files` | List all synced single files (`savedata-sync-files.conf` entries) |
| GET | `/files/<name>` | Download a raw file |
| PUT | `/files/<name>` | Upload a raw file (raw body) |
| DELETE | `/files/<name>` | Delete a file |
| GET | `/folders` | List all synced folders (`savedata-sync-files.conf` entries ending in `/`) |
| GET | `/folders/<name>` | Download a folder as ZIP |
| PUT | `/folders/<name>` | Upload a folder (ZIP body, relative paths inside) |
| DELETE | `/folders/<name>` | Delete a folder |

File names may only use letters, digits, `-`, `_` and `.`; names ending in `.json` and the name
`backups` are not allowed (they collide with the server's metadata and backups).

### Examples

List saves:
```bash
curl -H "X-API-Key: your-key" http://localhost:8080/saves
```

Download save:
```bash
curl -H "X-API-Key: your-key" http://localhost:8080/saves/ULUS10041 -o save.zip
```

Upload save:
```bash
curl -X PUT -H "X-API-Key: your-key" \
     --data-binary @save.zip \
     "http://localhost:8080/saves/ULUS10041?modified=1704067200"
```

List backups:
```bash
curl -H "X-API-Key: your-key" http://localhost:8080/saves/ULUS10041/backups
```

Download backup:
```bash
curl -H "X-API-Key: your-key" \
     http://localhost:8080/saves/ULUS10041/backups/2024-01-15_143022 \
     -o backup.zip
```

Restore backup:
```bash
curl -X POST -H "X-API-Key: your-key" \
     http://localhost:8080/saves/ULUS10041/backups/2024-01-15_143022/restore
```

## Security

For public internet exposure:

1. **Use a strong API key** (32+ random characters)
2. **Use a reverse proxy** (nginx/caddy) with:
   - Rate limiting
   - HTTPS (Let's Encrypt)
   - Fail2ban integration
3. **Use a non-standard port** (not 80/443/8080)
4. **Firewall** - only allow necessary ports

### Example nginx config

```nginx
server {
    listen 443 ssl;
    server_name psp-sync.example.com;

    ssl_certificate /etc/letsencrypt/live/psp-sync.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/psp-sync.example.com/privkey.pem;

    location / {
        proxy_pass http://127.0.0.1:8080;
        proxy_set_header Host $host;
        proxy_set_header X-Real-IP $remote_addr;

        # Rate limiting
        limit_req zone=api burst=10 nodelay;

        # Max upload size
        client_max_body_size 16M;
    }
}
```

## Storage

Saves are stored as:
```
~/psp-saves/
├── ULUS10041.zip              # Current save
├── ULUS10041.json             # Metadata (optional)
├── UCUS98612.zip
├── backups/
│   ├── ULUS10041/
│   │   ├── 2024-01-15_143022.zip   # Backup with timestamp
│   │   ├── 2024-01-15_143022.json  # Backup metadata
│   │   ├── 2024-01-14_102033.zip
│   │   └── ...                     # Up to 20 backups per game
│   └── UCUS98612/
│       └── ...
```

## Backups

- Every time a save is uploaded, the existing save is automatically backed up
- Up to 20 backups are kept per game (configurable via `MAX_BACKUPS_PER_GAME`)
- Older backups are automatically pruned
- Backups can be listed, downloaded, and restored via the API
