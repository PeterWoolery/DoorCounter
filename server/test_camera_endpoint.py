# server/test_camera_endpoint.py
# Template tests for the camera batch endpoint.
# Adapt imports and fixtures to match the actual server's test structure.
#
# To run against the actual server (once integrated):
#   pytest server/test_camera_endpoint.py -v

import json
import sqlite3
from pathlib import Path

import pytest

# These imports will need to match the actual server module structure:
# from main import app, get_db, verify_device_hmac
# from fastapi.testclient import TestClient


def make_camera_batch_body(location_id: str, period_start: int,
                            period_end: int, entries: int, exits: int) -> str:
    return json.dumps({
        "location_id": location_id,
        "records": [{
            "period_start": period_start,
            "period_end": period_end,
            "entries": entries,
            "exits": exits,
        }]
    })


def _make_db() -> sqlite3.Connection:
    db = sqlite3.connect(":memory:")
    db.executescript((Path(__file__).parent / "migrations/004_camera_records.sql").read_text())
    db.commit()
    return db


def test_insert_logic_idempotent():
    """Unit test for the insert logic — no FastAPI needed."""
    db = _make_db()

    from server.camera_endpoint import CameraRecord, CameraEventsRequest, receive_camera_events_impl

    batch = CameraEventsRequest(
        location_id="test-loc",
        records=[CameraRecord(period_start=1712000000, period_end=1712003600,
                               entries=5, exits=3)]
    )

    resp1 = receive_camera_events_impl(batch, "dc-test-01", db)
    assert resp1.status == "ok"
    assert resp1.accepted == 1

    # Second identical call — idempotent
    resp2 = receive_camera_events_impl(batch, "dc-test-01", db)
    assert resp2.status == "ok"
    assert resp2.accepted == 0


def test_entries_exits_stored_correctly():
    """Verify entries and exits are stored as submitted."""
    db = _make_db()

    from server.camera_endpoint import CameraRecord, CameraEventsRequest, receive_camera_events_impl

    batch = CameraEventsRequest(
        location_id="retailer-123",
        records=[CameraRecord(period_start=1712007200, period_end=1712010800,
                               entries=42, exits=39)]
    )
    receive_camera_events_impl(batch, "dc-0042", db)

    row = db.execute(
        "SELECT entries, exits, location_id FROM camera_records WHERE device_id=?",
        ("dc-0042",)
    ).fetchone()
    assert row[0] == 42
    assert row[1] == 39
    assert row[2] == "retailer-123"


def test_negative_counts_rejected():
    """Pydantic should reject negative entries/exits."""
    from pydantic import ValidationError
    from server.camera_endpoint import CameraRecord
    with pytest.raises(ValidationError):
        CameraRecord(period_start=1712000000, period_end=1712003600,
                     entries=-1, exits=0)


def test_inverted_period_rejected():
    """Pydantic should reject period_end <= period_start."""
    from pydantic import ValidationError
    from server.camera_endpoint import CameraRecord
    with pytest.raises(ValidationError):
        CameraRecord(period_start=1712003600, period_end=1712003600,
                     entries=0, exits=0)
    with pytest.raises(ValidationError):
        CameraRecord(period_start=1712003600, period_end=1712000000,
                      entries=0, exits=0)


def _batch(**changes):
    from server.camera_endpoint import CameraEventsRequest

    record = dict(period_start=1712000000, period_end=1712003600, entries=5, exits=3)
    location_id = changes.pop("location_id", "test-loc")
    record.update(changes)
    return CameraEventsRequest(location_id=location_id, records=[record])


def test_lost_response_replay_preserves_receipt_and_payload():
    from server.camera_endpoint import receive_camera_events_impl

    db = _make_db()
    batch = _batch()
    # The first request commits, but its response is lost before retirement.
    receive_camera_events_impl(batch, "dc-test-01", db)
    db.execute("UPDATE camera_records SET created_at = '2024-04-01 10:00:00'")
    db.commit()
    original = db.execute("SELECT * FROM camera_records").fetchall()
    # Freshly decoded persisted body, old period key, fresh authenticated request.
    replay = type(batch).model_validate_json(batch.model_dump_json())
    response = receive_camera_events_impl(replay, "dc-test-01", db)
    assert response.model_dump() == {"status": "ok", "accepted": 0}
    assert db.execute("SELECT * FROM camera_records").fetchall() == original


@pytest.mark.parametrize("changes", [
    {"location_id": "other-loc"}, {"period_end": 1712003601},
    {"entries": 6}, {"exits": 4},
])
def test_conflicting_payload_rejected_without_overwrite(changes):
    from fastapi import HTTPException
    from server.camera_endpoint import receive_camera_events_impl

    db = _make_db()
    receive_camera_events_impl(_batch(), "dc-test-01", db)
    original = db.execute("SELECT * FROM camera_records").fetchall()
    with pytest.raises(HTTPException) as exc:
        receive_camera_events_impl(_batch(**changes), "dc-test-01", db)
    assert exc.value.status_code == 409
    assert db.execute("SELECT * FROM camera_records").fetchall() == original


@pytest.mark.parametrize("autocommit", [False, True])
def test_mixed_batch_conflict_rolls_back_all_new_records(autocommit):
    from fastapi import HTTPException
    from server.camera_endpoint import CameraEventsRequest, receive_camera_events_impl

    db = _make_db()
    if autocommit:
        db.isolation_level = None
    receive_camera_events_impl(_batch(), "dc-test-01", db)
    original = db.execute("SELECT * FROM camera_records").fetchall()
    batch = CameraEventsRequest(location_id="test-loc", records=[
        _batch(period_start=1712003600, period_end=1712007200).records[0],
        _batch().records[0],  # identical existing key
        _batch(entries=99).records[0],  # conflict after the successful insert
    ])
    with pytest.raises(HTTPException, match="Conflicting"):
        receive_camera_events_impl(batch, "dc-test-01", db)
    assert db.execute("SELECT * FROM camera_records").fetchall() == original


def test_conflicting_keys_within_new_batch_roll_back():
    from fastapi import HTTPException
    from server.camera_endpoint import CameraEventsRequest, receive_camera_events_impl

    db = _make_db()
    batch = CameraEventsRequest(location_id="test-loc", records=[
        _batch().records[0], _batch(exits=99).records[0],
    ])
    with pytest.raises(HTTPException):
        receive_camera_events_impl(batch, "dc-test-01", db)
    assert db.execute("SELECT COUNT(*) FROM camera_records").fetchone() == (0,)


def test_unrelated_integrity_error_is_not_acknowledged():
    from server.camera_endpoint import receive_camera_events_impl

    db = _make_db()
    db.execute("""CREATE TRIGGER reject_record BEFORE INSERT ON camera_records
                  WHEN NEW.entries = 99 BEGIN
                  SELECT RAISE(ABORT, 'storage constraint'); END""")
    with pytest.raises(sqlite3.IntegrityError, match="storage constraint"):
        receive_camera_events_impl(_batch(entries=99), "dc-test-01", db)
    assert db.execute("SELECT COUNT(*) FROM camera_records").fetchone() == (0,)


def test_identity_scoped_to_authenticated_device():
    from server.camera_endpoint import receive_camera_events_impl

    db = _make_db()
    assert receive_camera_events_impl(_batch(), "dc-first", db).accepted == 1
    assert receive_camera_events_impl(_batch(entries=9), "dc-second", db).accepted == 1
    assert db.execute("SELECT COUNT(*) FROM camera_records").fetchone() == (2,)
