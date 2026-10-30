# server/test_heartbeat_diagnostics_stub.py
# Template tests for the heartbeat diagnostic-fields extension.
# Adapt imports and fixtures to match the actual server's test structure.
#
# To run against the actual server (once integrated):
#   pytest server/test_heartbeat_diagnostics_stub.py -v

import json
import sqlite3
from pathlib import Path

import pytest


def _make_db() -> sqlite3.Connection:
    """In-memory sqlite fixture matching migrations/005_heartbeat_diagnostics.sql
    applied on top of a minimal heartbeats table."""
    db = sqlite3.connect(":memory:")
    db.execute("""
        CREATE TABLE heartbeats (
            device_id            TEXT PRIMARY KEY,
            uptime               INTEGER
        )
    """)
    # Exercise the actual additive migrations, including upgrade of a legacy row.
    db.execute("INSERT INTO heartbeats (device_id, uptime) VALUES ('legacy', 42)")
    for name in ["005_heartbeat_diagnostics.sql", "006_heartbeat_telemetry.sql"]:
        db.executescript((Path(__file__).parent / "migrations" / name).read_text())
    db.commit()
    return db


def _v10_payload() -> dict:
    """Firmware v1.0.0-shape heartbeat: no diagnostic fields."""
    return {"device_id": "dc-test-01", "uptime": 12345}


def _v11_payload() -> dict:
    """Firmware v1.1.0-shape heartbeat: includes all five diagnostic fields."""
    return {
        "device_id": "dc-test-01",
        "uptime": 12345,
        "reset_reason": 1,
        "heap_free": 123456,
        "heap_min_free": 100000,
        "last_disconnect_code": 201,
        "recent_events": [
            {"t": 1, "d0": 1, "d1": 0, "ts": 1712000000, "up": 0},
            {"t": 3, "d0": 255, "d1": 0, "ts": 1712000050, "up": 50},
        ],
    }


def test_v10_shape_parses_with_new_fields_none():
    """A v1.0.0 heartbeat (no diagnostic fields) must parse cleanly; all new
    fields default to None."""
    from server.heartbeat_diagnostics_stub import HeartbeatRequestWithDiagnostics

    hb = HeartbeatRequestWithDiagnostics(**_v10_payload())
    assert hb.device_id == "dc-test-01"
    assert hb.uptime == 12345
    assert hb.reset_reason is None
    assert hb.heap_free is None
    assert hb.heap_min_free is None
    assert hb.last_disconnect_code is None
    assert hb.recent_events is None


def test_v11_shape_populates_new_fields():
    """A v1.1.0 heartbeat populates each diagnostic field and the event list."""
    from server.heartbeat_diagnostics_stub import HeartbeatRequestWithDiagnostics

    hb = HeartbeatRequestWithDiagnostics(**_v11_payload())
    assert hb.reset_reason == 1
    assert hb.heap_free == 123456
    assert hb.heap_min_free == 100000
    assert hb.last_disconnect_code == 201
    assert hb.recent_events is not None
    assert len(hb.recent_events) == 2
    assert hb.recent_events[0].t == 1
    assert hb.recent_events[1].t == 3
    assert hb.recent_events[1].d0 == 255  # 0xFF silent-death marker
    assert hb.recent_events[1].ts == 1712000050


def test_store_heartbeat_diagnostics_writes_fields_and_json():
    """store_heartbeat_diagnostics must JSON-serialize recent_events and write
    each integer field as submitted."""
    from server.heartbeat_diagnostics_stub import (
        HeartbeatRequestWithDiagnostics,
        store_heartbeat_diagnostics,
    )

    db = _make_db()
    # Seed the heartbeats row the base handler would have inserted first.
    db.execute(
        "INSERT INTO heartbeats (device_id, uptime) VALUES (?, ?)",
        ("dc-test-01", 12345),
    )
    db.commit()

    hb = HeartbeatRequestWithDiagnostics(**_v11_payload())
    store_heartbeat_diagnostics(db, "dc-test-01", hb)

    row = db.execute(
        """SELECT reset_reason, heap_free, heap_min_free,
                  last_disconnect_code, recent_events
             FROM heartbeats
            WHERE device_id = ?""",
        ("dc-test-01",),
    ).fetchone()
    assert row[0] == 1
    assert row[1] == 123456
    assert row[2] == 100000
    assert row[3] == 201
    events = json.loads(row[4])
    assert isinstance(events, list)
    assert len(events) == 2
    assert events[0] == {"t": 1, "d0": 1, "d1": 0, "ts": 1712000000, "up": 0}
    assert events[1]["d0"] == 255


def test_store_heartbeat_diagnostics_v10_leaves_fields_null():
    """v1.0.0 payload: all diagnostic columns should remain NULL after store."""
    from server.heartbeat_diagnostics_stub import (
        HeartbeatRequestWithDiagnostics,
        store_heartbeat_diagnostics,
    )

    db = _make_db()
    db.execute(
        "INSERT INTO heartbeats (device_id, uptime) VALUES (?, ?)",
        ("dc-test-01", 12345),
    )
    db.commit()

    hb = HeartbeatRequestWithDiagnostics(**_v10_payload())
    store_heartbeat_diagnostics(db, "dc-test-01", hb)

    row = db.execute(
        """SELECT reset_reason, heap_free, heap_min_free,
                  last_disconnect_code, recent_events
             FROM heartbeats
            WHERE device_id = ?""",
        ("dc-test-01",),
    ).fetchone()
    assert row == (None, None, None, None, None)


def test_event_tag_decoder_labels():
    """Sanity check: decoder maps firmware tag values to the expected names."""
    from server.heartbeat_diagnostics_stub import EVENT_TAG_DECODER, REBOOT_REASON_DECODER

    assert EVENT_TAG_DECODER[1] == "EVT_BOOT"
    assert EVENT_TAG_DECODER[3] == "EVT_WIFI_DOWN"
    assert EVENT_TAG_DECODER[8] == "EVT_REBOOT"
    assert REBOOT_REASON_DECODER[1] == "HEARTBEAT_MISS"
    assert REBOOT_REASON_DECODER[4] == "WIFI_REPROV"


def _telemetry_payload():
    """Exact additive keys emitted by reporter_heartbeat, with known zeros/nulls."""
    return dict(
        device_id="dc-test-01", uptime_seconds=0, firmware_version="1.0.1",
        wifi_rssi=-62, free_storage_pct=None, pending_records=0,
        capture_successes=0, capture_failures=2, samples_processed=0,
        skipped_samples=2, last_sample_uptime_seconds=None, last_sample_utc=None,
        last_checkpoint_utc=None, counting_enabled=False, sensing_healthy=False,
        pending_camera_records=0, pending_ble_records=0,
        oldest_pending_age_seconds=None, storage_ready=False, storage_failures=1,
        journal_recoveries=0, queue_capacity_failures=0, queue_live_bytes=0,
        queue_capacity_bytes=131072, dropped_records=0, ble_observation_drops=3,
        checkpoint_failures=0, time_discontinuities=0, report_interval_seconds=3600,
        heartbeat_interval_seconds=3600, checkpoint_interval_seconds=60,
        flush_interval_seconds=60,
    )


@pytest.mark.parametrize("observed", [False, True])
def test_reporter_telemetry_parses_and_persists_every_field(observed):
    from server.heartbeat_diagnostics_stub import (
        HeartbeatDiagnosticsFields, HeartbeatRequestWithDiagnostics,
        store_heartbeat_diagnostics,
    )

    db = _make_db()
    db.execute("INSERT INTO heartbeats (device_id, uptime) VALUES ('dc-test-01', 0)")
    db.commit()
    payload = _telemetry_payload()
    if observed:
        payload.update(last_sample_uptime_seconds=12, last_sample_utc=1712000012,
                       last_checkpoint_utc=1712000000, oldest_pending_age_seconds=60,
                       free_storage_pct=70, counting_enabled=True,
                       sensing_healthy=True, storage_ready=True, pending_records=3,
                       pending_camera_records=1, pending_ble_records=2)
    hb = HeartbeatRequestWithDiagnostics(**payload)
    assert hb.uptime == 0  # firmware uptime_seconds and legacy uptime both parse
    store_heartbeat_diagnostics(db, "dc-test-01", hb)
    fields = list(HeartbeatDiagnosticsFields.model_fields)
    row = db.execute("SELECT " + ", ".join(fields)
                     + " FROM heartbeats WHERE device_id='dc-test-01'").fetchone()
    assert dict(zip(fields, row)) == {name: payload.get(name) for name in fields}
    legacy = db.execute("SELECT " + ", ".join(fields)
                        + " FROM heartbeats WHERE device_id='legacy'").fetchone()
    assert legacy == (None,) * len(fields)
    assert db.execute("SELECT uptime FROM heartbeats WHERE device_id='legacy'").fetchone() == (42,)


def test_omitted_and_explicit_unknown_clear_stale_health_and_zero_is_known():
    from server.heartbeat_diagnostics_stub import (
        HeartbeatRequestWithDiagnostics, store_heartbeat_diagnostics,
    )

    db = _make_db()
    db.execute("INSERT INTO heartbeats (device_id, uptime) VALUES ('dc-test-01', 1)")
    db.commit()
    def store(**values):
        hb = HeartbeatRequestWithDiagnostics(**dict(_v10_payload(), **values))
        store_heartbeat_diagnostics(db, "dc-test-01", hb)

    def row():
        return db.execute("""SELECT last_sample_utc, free_storage_pct,
                             oldest_pending_age_seconds, sensing_healthy, recent_events
                             FROM heartbeats WHERE device_id='dc-test-01'""").fetchone()

    store(last_sample_utc=1712000000, free_storage_pct=70,
          oldest_pending_age_seconds=3600, sensing_healthy=True, recent_events=[])
    store()  # legacy/partial snapshots cannot carry old health into a new receipt
    assert row() == (None, None, None, None, None)
    store(last_sample_utc=None, free_storage_pct=None,
          oldest_pending_age_seconds=None, sensing_healthy=None, recent_events=None)
    assert row() == (None, None, None, None, None)
    store(last_sample_utc=0, free_storage_pct=0,
          oldest_pending_age_seconds=0, sensing_healthy=False, recent_events=[])
    assert row() == (0, 0, 0, 0, "[]")


@pytest.mark.parametrize("values", [
    {"pending_records": -1}, {"capture_failures": -1},
    {"free_storage_pct": 101}, {"queue_live_bytes": -1},
])
def test_invalid_telemetry_rejected(values):
    from pydantic import ValidationError
    from server.heartbeat_diagnostics_stub import HeartbeatRequestWithDiagnostics

    with pytest.raises(ValidationError):
        HeartbeatRequestWithDiagnostics(**dict(_v10_payload(), **values))


def test_unknown_extra_fields_do_not_become_columns_or_override_authenticated_device():
    from server.heartbeat_diagnostics_stub import (
        HeartbeatRequestWithDiagnostics, store_heartbeat_diagnostics,
    )

    db = _make_db()
    db.executemany("INSERT INTO heartbeats (device_id, uptime) VALUES (?, 1)",
                   [("dc-authenticated",), ("dc-untrusted",)])
    db.commit()
    hb = HeartbeatRequestWithDiagnostics(
        device_id="dc-untrusted", uptime_seconds=1, capture_successes=4,
        future_diagnostic={"unknown": True}, **{"x = NULL; DROP TABLE heartbeats; --": 9},
    )
    store_heartbeat_diagnostics(db, "dc-authenticated", hb)
    assert db.execute("SELECT device_id, capture_successes FROM heartbeats "
                      "ORDER BY device_id").fetchall() == [
        ("dc-authenticated", 4), ("dc-untrusted", None), ("legacy", None),
    ]
