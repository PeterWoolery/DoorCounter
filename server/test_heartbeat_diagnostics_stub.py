# server/test_heartbeat_diagnostics_stub.py
# Template tests for the heartbeat diagnostic-fields extension.
# Adapt imports and fixtures to match the actual server's test structure.
#
# To run against the actual server (once integrated):
#   pytest server/test_heartbeat_diagnostics_stub.py -v

import json
import sqlite3


def _make_db() -> sqlite3.Connection:
    """In-memory sqlite fixture matching migrations/005_heartbeat_diagnostics.sql
    applied on top of a minimal heartbeats table."""
    db = sqlite3.connect(":memory:")
    db.execute("""
        CREATE TABLE heartbeats (
            device_id            TEXT PRIMARY KEY,
            uptime               INTEGER,
            reset_reason         INTEGER,
            heap_free            INTEGER,
            heap_min_free        INTEGER,
            last_disconnect_code INTEGER,
            recent_events        TEXT
        )
    """)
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
