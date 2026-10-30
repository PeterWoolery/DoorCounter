import copy
import json
from pathlib import Path
import subprocess
import sys

import pytest

from tools.counter_report import main, report, timestamp


def t(hour, minute=0):
    return f"2026-10-16T{hour:02}:{minute:02}:00Z"


def camera(start=t(9), end=t(10), entries=0, **extra):
    return dict(record_id=start, start=start, end=end, received_at=end,
                entries=entries, exits=0, boundaries_reliable=True, **extra)


def health(start=t(9), end=t(11), state="healthy"):
    return dict(start=start, end=end, received_at=end, capture_state=state,
                boundaries_reliable=True)


@pytest.fixture
def evidence():
    return {"schema_version": 1, "installations": [{
        "installation_id": "shop/front", "device_id": "dc-test", "timezone": "Europe/London", "commissioned": True,
        "cadence_seconds": 3600, "open_windows": [{"start": t(9), "end": t(11)}],
        "camera": [camera(), camera(t(10), t(11))], "health": [health()],
        "manual_sessions": [],
    }]}


def result(evidence, as_of=t(12)):
    return report(evidence, timestamp(as_of))["installations"][0]


def test_healthy_zero_is_not_missing(evidence):
    output = result(evidence)
    assert output["retailer_state"] == "healthy"
    assert output["raw_counts"]["entries"] == 0
    assert output["healthy_coverage_ratio"] == 1
    evidence["installations"][0]["camera"] = []
    output = result(evidence)
    assert output["raw_counts"]["entries"] is None
    assert output["reporting_state"] == "unavailable"
    assert output["retailer_state"] == "needs attention"


def test_overlap_drift_union_clips_to_open_hours(evidence):
    item = evidence["installations"][0]
    item["camera"] = [camera(t(8), t(10, 15), 2), camera(t(10), t(12), 3)]
    item["health"] = [health(t(8), t(12)), health(t(9), t(11))]
    output = result(evidence)
    assert output["reported_seconds"] == 7200
    assert output["healthy_reported_seconds"] == 7200
    assert output["raw_counts"]["entries"] is None
    assert output["freshness_at_scheduled_close_seconds"] == 0


def test_unhealthy_and_unknown_health_override_positive_evidence(evidence):
    item = evidence["installations"][0]
    item["health"].append(health(t(9), t(10), "unhealthy"))
    output = result(evidence)
    assert output["reporting_state"] == "healthy"
    assert output["sensing_state"] == "needs attention"
    assert output["healthy_coverage_ratio"] == .5
    item["health"][-1]["capture_state"] = "unknown"
    output = result(evidence)
    assert output["sensing_state"] == "unknown"
    assert output["healthy_coverage_ratio"] == .5
    assert output["health_unknown_seconds"] == 3600


def test_missing_health_never_healthy(evidence):
    evidence["installations"][0]["health"] = []
    output = result(evidence)
    assert output["healthy_coverage_ratio"] == 0
    assert output["health_unknown_seconds"] == 7200
    assert output["retailer_state"] == "needs attention"


def test_missing_health_receipt_is_not_health_evidence(evidence):
    evidence["installations"][0]["health"][0].pop("received_at")
    assert result(evidence)["sensing_state"] == "unknown"


def test_missing_and_future_camera_receipts(evidence):
    item = evidence["installations"][0]
    item["camera"][0].pop("received_at")
    item["camera"][1]["received_at"] = t(13)
    output = result(evidence)
    assert output["missing_receipt_records"] == 2
    assert output["receipt_delay_seconds"]["max"] is None
    assert output["reported_seconds"] == 0
    assert output["raw_counts"]["entries"] is None


def test_duplicate_identity_not_counted_twice_conflict_rejected(evidence):
    item = evidence["installations"][0]
    item["camera"].append(copy.deepcopy(item["camera"][0]))
    assert result(evidence)["duplicate_export_rows"] == 1
    item["camera"][-1]["entries"] = 4
    with pytest.raises(ValueError, match="conflicting"):
        result(evidence)


def test_unreliable_boundaries_excluded(evidence):
    evidence["installations"][0]["camera"][0]["boundaries_reliable"] = False
    assert result(evidence)["reported_seconds"] == 3600


@pytest.mark.parametrize("value", ["2026-10-25T01:30:00", "2026-03-29T01:30:00", "not-a-date"])
def test_naive_dst_ambiguous_or_nonexistent_rejected(value):
    with pytest.raises(ValueError):
        timestamp(value)


def test_dst_elapsed_time_uses_explicit_offsets(evidence):
    item = evidence["installations"][0]
    start, end = "2026-10-25T01:00:00+01:00", "2026-10-25T02:00:00+00:00"
    item["open_windows"] = [{"start": start, "end": end}]
    item["camera"] = [camera(start, end)]
    item["health"] = [health(start, end)]
    output = result(evidence, "2026-10-25T03:00:00Z")
    assert output["scheduled_seconds"] == 7200
    assert output["healthy_coverage_ratio"] == 1


def session(start=t(9), end=t(10), manual=10, device=9):
    return dict(start=start, end=end, device_start=start, device_end=end, device_id="dc-test",
                synchronized=True, observer="tally-operator", device_evidence="session-export-1",
                manual_entries=manual, manual_exits=manual,
                device_entries=device, device_exits=device)


def test_manual_aggregate_absolute_not_net_error_and_zero_reference(evidence):
    item = evidence["installations"][0]
    item["manual_sessions"] = [session(manual=10, device=8),
                               session(t(10), t(11), manual=10, device=12)]
    output = result(evidence)["manual_validation"]
    assert output["entries"]["aggregate_absolute_count_error"] == 4
    assert output["entries"]["aggregate_absolute_error_ratio"] == .2
    assert output["entries"]["signed_bias"] == 0
    assert output["entries"]["sample_threshold_met"] is False
    item["manual_sessions"] = [session(manual=0, device=3)]
    output = result(evidence)["manual_validation"]["entries"]
    assert output["aggregate_absolute_error_ratio"] is None
    assert output["signed_bias_ratio"] is None
    assert output["zero_reference_false_counts"] == 3


@pytest.mark.parametrize("change", [
    {"device_end": t(11)}, {"end": t(9)}, {"start": t(8), "device_start": t(8)},
    {"synchronized": False}, {"manual_entries": -1}, {"observer": ""},
])
def test_invalid_manual_boundaries_and_provenance(evidence, change):
    row = session()
    row.update(change)
    evidence["installations"][0]["manual_sessions"] = [row]
    with pytest.raises(ValueError):
        result(evidence)


def test_overlapping_manual_sessions_rejected(evidence):
    evidence["installations"][0]["manual_sessions"] = [session(), session()]
    with pytest.raises(ValueError, match="overlap"):
        result(evidence)


def test_direction_metrics_independent(evidence):
    row = session(manual=100, device=100)
    row["device_exits"] = 50
    evidence["installations"][0]["manual_sessions"] = [row]
    output = result(evidence)["manual_validation"]
    assert output["entries"]["suggested_direction_error_gate"] is True
    assert output["exits"]["suggested_direction_error_gate"] is False
    assert output["accuracy_validated"] is False


def test_receipt_delay_and_closed_hours_freshness(evidence):
    item = evidence["installations"][0]
    item["camera"][1]["received_at"] = t(15)
    output = result(evidence, t(23))
    assert output["retailer_state"] == "delayed"
    assert output["receipt_delay_seconds"]["max"] == 14400
    assert output["freshness_at_scheduled_close_seconds"] == 0


def test_cadence_threshold_validation(evidence):
    evidence["installations"][0]["cadence_seconds"] = 0
    with pytest.raises(ValueError, match="cadence"):
        result(evidence)


def test_cli_json_and_invalid_input(evidence, tmp_path, capsys):
    path = tmp_path / "evidence.json"
    path.write_text(json.dumps(evidence))
    assert main([str(path), "--as-of", t(12)]) == 0
    assert json.loads(capsys.readouterr().out)["as_of"].endswith("+00:00")
    assert main([str(path), "--as-of", "2026-10-16T12:00:00"]) == 2
    assert "explicit offset" in capsys.readouterr().err


def test_aggregate_gate_does_not_silently_require_five_percent_each(evidence):
    row = session(manual=100, device=100)
    row["device_exits"] = 90
    evidence["installations"][0]["manual_sessions"] = [row]
    output = result(evidence)["manual_validation"]
    assert output["aggregate"]["absolute_error_ratio"] == .05
    assert output["aggregate"]["proposed_error_gate"] is True
    assert output["exits"]["suggested_direction_error_gate"] is False


def test_aggregate_errors_do_not_cancel_between_directions(evidence):
    row = session(manual=100, device=110)
    row["device_exits"] = 90
    evidence["installations"][0]["manual_sessions"] = [row]
    output = result(evidence)["manual_validation"]["aggregate"]
    assert output["absolute_count_error"] == 20
    assert output["absolute_error_ratio"] == .1
    assert output["proposed_error_gate"] is False


def test_manual_device_must_match_installation(evidence):
    row = session()
    row["device_id"] = "other-device"
    evidence["installations"][0]["manual_sessions"] = [row]
    with pytest.raises(ValueError, match="device"):
        result(evidence)


def test_later_health_receipt_cannot_make_historical_state_healthy(evidence):
    evidence["installations"][0]["health"][0]["received_at"] = t(13)
    output = result(evidence)
    assert output["sensing_state"] == "unknown"
    assert output["healthy_coverage_ratio"] == 0


def test_recent_partial_reporting_does_not_hide_earlier_gap(evidence):
    evidence["installations"][0]["camera"].pop(0)
    output = result(evidence)
    assert output["freshness_at_scheduled_close_seconds"] == 0
    assert output["retailer_state"] == "needs attention"


def test_aggregate_needs_sufficient_reference_in_both_directions(evidence):
    row = session(manual=200, device=200)
    row.update(manual_exits=0, device_exits=0)
    evidence["installations"][0]["manual_sessions"] = [row]
    output = result(evidence)["manual_validation"]["aggregate"]
    assert output["absolute_error_ratio"] == 0
    assert output["sample_threshold_met"] is False
    assert output["proposed_error_gate"] is False


@pytest.mark.parametrize("value", ["true", 1, None])
def test_commissioning_requires_explicit_boolean(evidence, value):
    evidence["installations"][0]["commissioned"] = value
    with pytest.raises(ValueError, match="commissioned"):
        result(evidence)


def test_equivalent_offset_device_boundaries_are_normalized(evidence):
    row = session()
    row.update(device_start="2026-10-16T10:00:00+01:00",
               device_end="2026-10-16T11:00:00+01:00")
    evidence["installations"][0]["manual_sessions"] = [row]
    assert result(evidence)["manual_validation"]["sessions"] == 1


def test_documented_cli_example(tmp_path):
    guide = (Path(__file__).parents[1] / "counter-validation-guide.md").read_text()
    example = guide.split("```json\n", 1)[1].split("```", 1)[0]
    path = tmp_path / "evidence.json"
    path.write_text(example)
    process = subprocess.run(
        [sys.executable, str(Path(__file__).with_name("counter_report.py")),
         str(path), "--as-of", "2026-10-17T12:00:00Z"],
        capture_output=True, text=True,
    )
    assert process.returncode == 0, process.stderr
    output = json.loads(process.stdout)["installations"][0]
    assert output["raw_counts"]["entries"] == 12
    assert output["manual_validation"]["aggregate"]["absolute_error_ratio"] == 1 / 23
    assert output["manual_validation"]["aggregate"]["proposed_error_gate"] is False
