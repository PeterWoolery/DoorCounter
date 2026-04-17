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
  ├── Camera + CV module    — captures frames, runs event-based walker detector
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
| Event state machine | Single global state machine (not per-blob). Per-frame `fg_count` (total foreground pixels) gates event start and end. |
| Event start | `fg_count ≥ CV_EVENT_ENTER_THRESH` (250 px) → event becomes active. Background updates freeze for the event's duration so the walker does not blend into the baseline. |
| Event accumulation | Each frame records `first_c` (centroid_y at start), running `min_c` / `max_c` / `last_c`, vertical extents (`min_y_seen`, `max_y_seen`), and frame count. |
| Event end | Either **quiet exit** (`fg_count < CV_EVENT_EXIT_THRESH` (150 px) for `CV_EVENT_QUIET_FRAMES` (3) consecutive frames) or **timeout** (`event_frame_count > CV_EVENT_MAX_FRAMES` (25)). On end, background snaps to the current frame. |
| Fire gates | Duration ≥ `CV_EVENT_MIN_FRAMES` (5), `min_y_seen ≤ CV_EVENT_EXTENT_TOP` (25) AND `max_y_seen ≥ CV_EVENT_EXTENT_BOT` (50) — event must span a large fraction of the frame — AND `max(up_score, down_score) ≥ CV_EVENT_MIN_TRAJ` (5) |
| Refractory | `CV_EVENT_REFRACTORY_FRAMES` (10 ≈ 2s) after a fire, the machine refuses to start a new event — absorbs lingering motion of the just-counted walker. |

**Direction heuristic (applied after fire gates pass):**
- `up_score   = first_c − min_c` (peak upward centroid excursion)
- `down_score = max_c   − first_c` (peak downward centroid excursion)
- **Quiet-exit fires**: `is_entry = (up_score ≥ down_score)`
- **Timeout fires**: `is_entry = (last_c < first_c)` — walker is still in frame at timeout, so net displacement is a better signal than excursion.

Per-mount convention: centroid moving **up through the frame** (y decreasing) = **entry** into the store.

**Counting surface**: `{entries, exits}` accumulate in RAM and reset each hour on report.

**Directional accuracy is best-effort, not guaranteed.** In bench testing at the intended 7' overhead straight-down mount:

| Metric | Result |
|--------|--------|
| Event detection | 8/8 walks (100%) |
| Aggregate entry/exit split | 4+4 vs ground-truth 4+4 (matches) |
| Per-walk direction labelling | 4/8 (50%) — no better than chance |

At this mount, entries and exits produce nearly identical centroid trajectories: the walker is already large when `fg_count` crosses 250 (so `first_c` is always near mid-frame), their tail is still visible when `fg_count` drops below 150 (so `last_c` is always near mid-frame), and the excursion in between peaks upward for both directions. No statistic computable from (`first_c`, `min_c`, `max_c`, `last_c`, duration) separates them reliably.

**Contract with downstream consumers (API and analytics):**
- **`entries + exits` is the trustworthy number** — it is the count of walkers through the doorway in the hour. Use this as "foot traffic."
- **Individual `entries` and `exits` are reported for API shape compatibility, but should not be relied on for net flow, dwell, or any per-direction analysis.**

Recovering true direction requires either a physical change (tilt or raise the camera so walkers pass fully through the frame edges) or a richer signal (time-resolved centroid trajectory, optical flow, secondary sensor). Both are out of scope for v1.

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
