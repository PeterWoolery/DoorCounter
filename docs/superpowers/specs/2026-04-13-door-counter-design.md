# Door Counter — System Design

**Date:** 2026-04-13  
**Device:** M5Stack TimerCamera-F (ESP32 + OV3660, PSRAM, WiFi/BLE)  
**Target:** Retail door traffic counting, non-tech-savvy end users  
**Framework:** PlatformIO + Arduino  

---

## 1. Architecture Overview

```
[TimerCamera-F Device]
  ├── Provisioning module   — captive portal AP on first boot
  ├── Config store          — NVS: device_id, location_id, HMAC secret, WiFi creds, line_offset
  ├── Camera + CV module    — captures frames, runs line-crossing counter
  ├── BLE scanner           — continuous passive scan (WiFi coexistence mode)
  ├── Report buffer         — accumulates counts in RAM, flushes hourly
  └── HTTP client           — HMAC-signed POSTs to logs.research.bike

[logs.research.bike API]  (additions needed)
  ├── POST /api/v1/camera/events/batch   — new endpoint, mirrors BLE batch shape
  └── camera_records table              — new DB table

[Operator tooling]
  ├── flash_device.py   — serial script to burn NVS config before shipping
  └── ota_push.py       — push firmware update over mDNS/HTTP
```

All firmware modules run as FreeRTOS tasks. Config survives firmware updates (stored in NVS). OTA updates supported via Arduino OTA — no physical access needed after initial flash.

---

## 2. Provisioning & Configuration

### First-boot flow (end user)

1. Device powers on, no WiFi credentials in NVS
2. Starts AP: `DoorCounter-Setup` (open, no password)
3. User connects phone → captive portal opens automatically in browser
4. Single-page form: WiFi network dropdown (scanned) + password field
5. On submit: credentials saved to NVS → device reboots → begins counting
6. On connection failure: automatically returns to AP mode

### Pre-provisioning flow (operator)

```bash
python flash_device.py \
  --port /dev/ttyUSB0 \
  --device-id dc-0042 \
  --location-id retailer-123 \
  --hmac-secret <32-byte-hex> \
  [--wifi-ssid "StoreWiFi"] \
  [--wifi-password "secret"]
```

Writes directly to NVS over serial. WiFi credentials are optional — if omitted, device falls through to captive portal on first boot.

### NVS config keys

| Key           | Set by        | Required to operate |
|---------------|---------------|---------------------|
| `device_id`   | Operator      | Yes                 |
| `location_id` | Operator      | Yes                 |
| `hmac_secret` | Operator      | Yes                 |
| `wifi_ssid`   | User/operator | Yes                 |
| `wifi_pass`   | User/operator | Yes                 |
| `line_offset` | Default 50%   | No                  |

### Factory reset

Hold built-in button 5 seconds → wipes WiFi credentials (preserves device_id, location_id, HMAC secret) → returns to captive portal. Allows redeployment to a new store without operator intervention.

---

## 3. People Counting Algorithm

**Mounting:** Overhead, camera pointing straight down, centered above doorway.

**Frame pipeline** (~5 fps, FreeRTOS task):

```
Capture → Grayscale → Downscale 96×96 → Frame diff → Threshold → Blob detect → Centroid track → Line cross check
```

| Step | Detail |
|------|--------|
| Capture | OV3660 configured QVGA (320×240), grayscale |
| Downscale | Bilinear to 96×96 (~11× compute reduction) |
| Frame diff | Absolute difference against rolling background (updated every ~2s when no motion) |
| Threshold | Pixels > 30 intensity delta = foreground |
| Blob detect | Connected components; blobs < 8×8 px discarded as noise |
| Centroid track | Nearest-centroid matching frame-to-frame (max 15px), tracks persist up to 10 missed frames |
| Line crossing | Virtual horizontal line at configurable vertical position (default: 50% of frame height) |
| Directional traversal | Each track records its **spawn y** and fires **at most once**. An event fires only when the track's spawn position and current position are both ≥ `CV_TRAVERSAL_MARGIN_PX` (14 px) from the line and on opposite sides — i.e. a true traversal, not a wobble. |
| Cooldown | Per-direction cooldown between counted events (default 5 frames ≈ 0.8s @ 5 fps) — safety net on top of directional logic |

**Counting logic:**
- Each track has a `spawn_y` (recorded at creation) and a `counted` flag.
- An event fires only if the track is **not yet counted**, spawned **firm** on one side of the line (|spawn_y − line_y| > `CV_TRAVERSAL_MARGIN_PX`), and is **now firm** on the opposite side. On fire, the track is flagged counted — it will not produce another event for its lifetime.
- Spawn firm above + now firm below = **entry**
- Spawn firm below + now firm above = **exit**
- Cooldown (per-direction, independent entries/exits) is a secondary gate: within `CV_CROSSING_COOLDOWN_FRAMES` of the last counted event in that direction, a new event is suppressed even if a different track's traversal would otherwise qualify.

**Rationale**: a single person traversing the doorway produces one track with a clear origin and destination — that's one count. Shadows that appear near the line and wobble, or tracks that churn at spawn, lack a firm origin and never count.

Counts accumulate as `{entries, exits}` in RAM and reset each hour on report.

---

## 4. BLE Scanning

Uses ESP32 built-in WiFi+BLE coexistence mode — BLE scans continuously while WiFi is available. During each hourly upload the BLE stack is fully deinitialized (freeing ~25KB heap for the HTTP client) then reinitialized after the upload completes.

- Passive BLE scan, accumulates unique device hashes, near/mid/far counts per hour
- Reports to existing `/api/v1/events/batch` endpoint (no server changes needed for BLE)
- Data shape identical to existing BLE-only devices — same `ble_records` schema

---

## 5. API & Authentication

### HMAC scheme

Each request includes headers:
```
X-Device-Id: <device_id>
X-Timestamp: <unix_timestamp>
X-Signature: <hex>
```
Signature computed as:
```
HMAC-SHA256(secret, "POST\n" + path + "\n" + timestamp + "\n" + hex(sha256(body)))
```
Timestamp prevents replay attacks. Server validates within ±5 minute window.

### New endpoint: POST /api/v1/camera/events/batch

Request body:
```json
{
  "location_id": "retailer-123",
  "records": [
    {
      "period_start": 1712000000,
      "period_end":   1712003600,
      "entries": 42,
      "exits":   39
    }
  ]
}
```

Note: `device_id` is sent as the `X-Device-Id` header, not in the body.

Success response:
```json
{ "status": "ok", "accepted": 1 }
```

### New DB table: camera_records

```sql
CREATE TABLE camera_records (
  id           INTEGER PRIMARY KEY AUTOINCREMENT,
  device_id    TEXT NOT NULL,
  location_id  TEXT NOT NULL,
  period_start INTEGER NOT NULL,
  period_end   INTEGER NOT NULL,
  entries      INTEGER NOT NULL,
  exits        INTEGER NOT NULL,
  created_at   DATETIME DEFAULT CURRENT_TIMESTAMP,
  UNIQUE(device_id, period_start)
);
```

Idempotent on `(device_id, period_start)` — duplicate submissions are silently ignored.

### Existing endpoints (body shapes)

**POST /api/v1/events/batch** (BLE data):
```json
{
  "device_id": "dc-0042",
  "location_id": "retailer-123",
  "records": [
    {
      "period_start": 1712000000,
      "period_end":   1712003600,
      "unique_devices": 18,
      "max_concurrent": 5,
      "near_count": 3,
      "mid_count": 8,
      "far_count": 7
    }
  ]
}
```

**POST /api/v1/heartbeat**:
```json
{
  "device_id": "dc-0042",
  "firmware_version": "1.0.0",
  "free_storage_pct": 100,
  "wifi_rssi": -65,
  "pending_records": 0,
  "uptime_seconds": 3661
}
```

### Local buffering

If WiFi is unavailable at report time, counts are held in RAM (up to 24 records / 24 hours). Flushed in chronological order on reconnect.

---

## 6. Deployment & OTA

### Physical installation (end user steps)

1. Mount device overhead, centered above doorway, camera pointing straight down
2. Plug into USB power (any phone charger)
3. Connect phone to `DoorCounter-Setup` WiFi network
4. Browser opens automatically → enter store WiFi password → done

**LED indicators:**
- Red — no WiFi connection
- Blue — connected, counting
- Yellow — uploading hourly report

The captive portal page is a single HTML file served from flash (no internet required), written in plain language with a mounting orientation diagram.

### OTA updates (operator)

Devices announce via mDNS as `<device_id>.local`. Push firmware:

```bash
python ota_push.py \
  --host dc-0042.local \
  --firmware build/firmware.bin
```

Future: devices can poll for updates on heartbeat via a `firmware_version` field in the heartbeat response — server signals when a newer version is available.

---

## 7. Firmware Project Structure

```
DoorCounter/
├── firmware/
│   ├── platformio.ini
│   └── src/
│       ├── main.cpp
│       ├── config.h / config.cpp       — NVS read/write
│       ├── provisioning.h / .cpp       — captive portal
│       ├── camera.h / .cpp             — frame capture + CV pipeline
│       ├── ble_scanner.h / .cpp        — BLE passive scan
│       ├── reporter.h / .cpp           — hourly batch POST + local buffer
│       └── hmac.h / .cpp               — HMAC-SHA256 signing
├── tools/
│   ├── flash_device.py                 — NVS provisioning script
│   └── ota_push.py                     — OTA push script
└── docs/
    └── superpowers/specs/
        └── 2026-04-13-door-counter-design.md
```

---

## 8. Reporting Behavior

- **Boot report delay**: First report fires 60 seconds after NTP sync (not at the top of the first full hour). This gives a quick connectivity check after deployment.
- **Hourly thereafter**: Reports fire every 3600 seconds.
- **Debug level**: `CORE_DEBUG_LEVEL=1` (errors only) for production builds.

## 9. Open Questions / Future Work

- Line offset calibration: consider a web UI at `<device_id>.local/config` for adjusting the virtual line position after install
- Multi-zone counting (two lines = zone dwell time) — out of scope for v1
- Dashboard / analytics UI — out of scope for v1
