# server/heartbeat_diagnostics_stub.py
# Add these models and the persistence helper to the server's main.py alongside
# the existing heartbeat endpoint (POST /api/v1/heartbeat).
# Requires: migrations/005_heartbeat_diagnostics.sql and 006_heartbeat_telemetry.sql.
#
# Firmware extends the heartbeat payload with optional diagnostic/health
# fields. Legacy payloads (without these fields) must continue to parse
# cleanly — every new field is Optional and defaults to None.
#
# EXAMPLE ONLY: local fixtures use "heartbeats"; production evidence names
# "ble_heartbeats". Adapt migrations/helper to the external handler/schema;
# this module does not implement production BLE ingestion or dashboards.

import json
import sqlite3
from typing import List, Optional

from pydantic import AliasChoices, BaseModel, Field


class RecentEvent(BaseModel):
    t: int   # EventLogTag (see EVENT_TAG_DECODER)
    d0: int  # tag-specific datum 0
    d1: int  # tag-specific datum 1
    ts: int  # unix timestamp (seconds)
    up: int  # seconds since boot when event was logged


# Extend the existing HeartbeatRequest model in main.py by adding these
# optional fields. The rest of the heartbeat model (device_id, uptime, etc.)
# stays as-is. Shown here as a standalone model for reference/testing.
class HeartbeatDiagnosticsFields(BaseModel):
    reset_reason: Optional[int] = None
    heap_free: Optional[int] = None
    heap_min_free: Optional[int] = None
    last_disconnect_code: Optional[int] = None
    recent_events: Optional[List[RecentEvent]] = None
    free_storage_pct: Optional[int] = Field(default=None, ge=0, le=100)
    pending_records: Optional[int] = Field(default=None, ge=0)
    capture_successes: Optional[int] = Field(default=None, ge=0)
    capture_failures: Optional[int] = Field(default=None, ge=0)
    samples_processed: Optional[int] = Field(default=None, ge=0)
    skipped_samples: Optional[int] = Field(default=None, ge=0)
    last_sample_uptime_seconds: Optional[int] = Field(default=None, ge=0)
    last_sample_utc: Optional[int] = Field(default=None, ge=0)
    last_checkpoint_utc: Optional[int] = Field(default=None, ge=0)
    counting_enabled: Optional[bool] = None
    sensing_healthy: Optional[bool] = None
    pending_camera_records: Optional[int] = Field(default=None, ge=0)
    pending_ble_records: Optional[int] = Field(default=None, ge=0)
    oldest_pending_age_seconds: Optional[int] = Field(default=None, ge=0)
    storage_ready: Optional[bool] = None
    storage_failures: Optional[int] = Field(default=None, ge=0)
    journal_recoveries: Optional[int] = Field(default=None, ge=0)
    queue_capacity_failures: Optional[int] = Field(default=None, ge=0)
    queue_live_bytes: Optional[int] = Field(default=None, ge=0)
    queue_capacity_bytes: Optional[int] = Field(default=None, ge=0)
    dropped_records: Optional[int] = Field(default=None, ge=0)
    ble_observation_drops: Optional[int] = Field(default=None, ge=0)
    checkpoint_failures: Optional[int] = Field(default=None, ge=0)
    time_discontinuities: Optional[int] = Field(default=None, ge=0)
    report_interval_seconds: Optional[int] = Field(default=None, ge=0)
    heartbeat_interval_seconds: Optional[int] = Field(default=None, ge=0)
    checkpoint_interval_seconds: Optional[int] = Field(default=None, ge=0)
    flush_interval_seconds: Optional[int] = Field(default=None, ge=0)


# Example of the fully-extended heartbeat request model (merge into the
# existing HeartbeatRequest in main.py rather than introducing a second class):
class HeartbeatRequestWithDiagnostics(HeartbeatDiagnosticsFields):
    device_id: str
    uptime: int = Field(validation_alias=AliasChoices("uptime_seconds", "uptime"))
    # ... existing fields from the v1.0.0 heartbeat model go here ...


# Call this inside the existing receive_heartbeat handler after the base
# heartbeat row has been inserted/updated. It persists the diagnostic fields
# on the same row keyed by device_id.
def store_heartbeat_diagnostics(
    db: sqlite3.Connection,
    device_id: str,
    hb: HeartbeatRequestWithDiagnostics,
) -> None:
    """Persist the current heartbeat snapshot; omitted fields become unknown.

    Omitted fields and explicit JSON null clear stale values; zero/false remain known
    values. Counters are since boot, not cumulative. free_storage_pct describes
    SPIFFS, not queue capacity. Sensing health is not count-accuracy evidence.
    device_id must come from the authenticated handler, not an untrusted body.
    Call after inserting the base row. This example commits the connection.
    """
    # Column names come only from this model, never client-provided extra keys.
    # A legacy payload or reporter snapshot timeout must not attach earlier
    # sensing_healthy=True (possibly from before reboot) to this new heartbeat.
    fields = list(HeartbeatDiagnosticsFields.model_fields)
    values = hb.model_dump()
    if values["recent_events"] is not None:
        values["recent_events"] = json.dumps(values["recent_events"])
    with db:
        db.execute(
            "UPDATE heartbeats SET " + ", ".join(f"{name} = ?" for name in fields)
            + " WHERE device_id = ?",
            [values[name] for name in fields] + [device_id],
        )


# ---------------------------------------------------------------------------
# Decoders — use these in dashboards / alerting to label the integer tags the
# firmware emits. Keep in sync with firmware/include/event_log.h.
# ---------------------------------------------------------------------------

# EventLogTag values (RecentEvent.t) -> human name.
# Per-tag interpretation of d0/d1:
#   EVT_BOOT           d0=esp_reset_reason()
#   EVT_WIFI_UP        d0=RSSI (int16 cast to uint16)
#   EVT_WIFI_DOWN      d0=disconnect reason (0xFF = silent-death)
#   EVT_HTTP_OK        d0=path_hash, d1=elapsed_ms
#   EVT_HTTP_FAIL      d0=path_hash, d1=http_status_or_errno
#   EVT_HEARTBEAT_MISS d0=consecutive_count
#   EVT_NTP_SYNC       d0=seconds_since_boot (reserved, not emitted)
#   EVT_REBOOT         d0=RebootReason (see REBOOT_REASON_DECODER)
EVENT_TAG_DECODER = {
    1: "EVT_BOOT",
    2: "EVT_WIFI_UP",
    3: "EVT_WIFI_DOWN",
    4: "EVT_HTTP_OK",
    5: "EVT_HTTP_FAIL",
    6: "EVT_HEARTBEAT_MISS",
    7: "EVT_NTP_SYNC",
    8: "EVT_REBOOT",
}

# EVT_REBOOT.d0 values -> human name. Firmware-initiated reboot reasons.
REBOOT_REASON_DECODER = {
    1: "HEARTBEAT_MISS",
    2: "FACTORY_RESET",
    3: "OTA",
    4: "WIFI_REPROV",
    5: "FATAL_CONFIG",
    6: "FATAL_CAMERA",
}
