#!/usr/bin/env python3
"""Offline evidence reporting. Canonical input and operating procedure: counter-validation-guide.md."""

import argparse
import json
import math
import sys
from datetime import datetime, timezone
from pathlib import Path
from zoneinfo import ZoneInfo


def timestamp(value):
    if not isinstance(value, str):
        raise ValueError("timestamps must be ISO-8601 strings with an explicit UTC offset")
    try:
        result = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError as exc:
        raise ValueError(f"invalid timestamp: {value}") from exc
    if result.tzinfo is None or result.utcoffset() is None:
        raise ValueError(f"ambiguous timestamp; explicit offset required: {value}")
    return result.astimezone(timezone.utc)


def span(row):
    start, end = timestamp(row["start"]), timestamp(row["end"])
    if end <= start:
        raise ValueError("interval/session end must be after start")
    return start, end


def union(spans):
    result = []
    for start, end in sorted(spans):
        if result and start <= result[-1][1]:
            result[-1] = (result[-1][0], max(end, result[-1][1]))
        else:
            result.append((start, end))
    return result


def intersect(left, right):
    return union((max(a, c), min(b, d)) for a, b in left for c, d in right
                 if max(a, c) < min(b, d))


def subtract(left, right):
    for c, d in union(right):
        left = [(x, y) for a, b in left for x, y in
                ((a, min(b, c)), (max(a, d), b)) if x < y]
    return union(left)


def seconds(spans):
    return sum((end - start).total_seconds() for start, end in union(spans))


def count(value):
    if type(value) is not int or value < 0:
        raise ValueError("counts must be nonnegative integers, never null or scaled")
    return value


def manual_report(rows, windows, as_of, zone, minimum, device_id):
    seen, sessions = [], []
    for row in rows:
        bounds = span(row)
        if row.get("device_id") != device_id:
            raise ValueError("manual session device_id must match the installation device")
        if row.get("synchronized") is not True:
            raise ValueError("manual session must explicitly confirm synchronization")
        device = (timestamp(row["device_start"]), timestamp(row["device_end"]))
        if device != bounds or bounds[1] > as_of:
            raise ValueError("manual and device boundaries must match and end by as-of")
        if seconds(intersect([bounds], windows)) != seconds([bounds]):
            raise ValueError("manual session must lie wholly within confirmed open windows")
        if any(intersect([bounds], [other]) for other in seen):
            raise ValueError("manual sessions must not overlap")
        if any(not isinstance(row.get(key), str) or not row[key].strip()
               for key in ("observer", "device_evidence")):
            raise ValueError("manual session needs observer and device_evidence provenance")
        seen.append(bounds)
        sessions.append((row, bounds))
    result = {"sessions": len(sessions),
              "trading_days": len({b[0].astimezone(zone).date() for _, b in sessions}),
              "uncertainty": "No statistical confidence interval: synchronized session totals cannot identify cancelling missed/false events or establish representativeness.",
              "accuracy_validated": False}
    for direction in ("entries", "exits"):
        pairs = [(count(r["manual_" + direction]), count(r["device_" + direction]))
                 for r, _ in sessions]
        reference = sum(m for m, _ in pairs)
        absolute = sum(abs(d - m) for m, d in pairs)
        bias = sum(d - m for m, d in pairs)
        result[direction] = {
            "reference_crossings": reference, "device_crossings": sum(d for _, d in pairs),
            "aggregate_absolute_count_error": absolute,
            "aggregate_absolute_error_ratio": absolute / reference if reference else None,
            "signed_bias": bias, "signed_bias_ratio": bias / reference if reference else None,
            "zero_reference_false_counts": sum(d for m, d in pairs if m == 0),
            "nonzero_reference_sessions": sum(m > 0 for m, _ in pairs),
            "sample_threshold_met": reference >= minimum,
            "suggested_direction_error_gate": (absolute / reference <= .05 and reference >= minimum)
            if reference else None,
        }
    reference = sum(result[d]["reference_crossings"] for d in ("entries", "exits"))
    absolute = sum(result[d]["aggregate_absolute_count_error"] for d in ("entries", "exits"))
    sufficient = all(result[d]["sample_threshold_met"] for d in ("entries", "exits"))
    result["aggregate"] = {
        "reference_crossings": reference, "absolute_count_error": absolute,
        "absolute_error_ratio": absolute / reference if reference else None,
        "sample_threshold_met": sufficient,
        "proposed_error_gate": absolute / reference <= .05 and sufficient if reference else None,
    }
    return result


def installation_report(item, as_of, minimum):
    zone = ZoneInfo(item["timezone"])
    if not isinstance(item["device_id"], str) or not item["device_id"].strip():
        raise ValueError("installation device_id must be a nonempty string")
    if type(item["commissioned"]) is not bool:
        raise ValueError("commissioned must be explicitly true or false")
    windows = union(span(row) for row in item["open_windows"])
    if any(end > as_of for _, end in windows):
        raise ValueError("report open windows must end by explicit as-of")
    scheduled = seconds(windows)
    cadence = item["cadence_seconds"]
    delayed = item.get("delayed_after_cadences", 1.5)
    missing = item.get("attention_after_cadences", 3)
    if any(type(v) not in (int, float) or not math.isfinite(v) or v <= 0
           for v in (cadence, delayed, missing)) or missing <= delayed:
        raise ValueError("cadence/thresholds must be positive finite numbers; attention > delay")
    records, identities = [], {}
    unreliable_records = 0
    duplicate_exports = 0
    for row in item.get("camera", []):
        bounds = span(row)
        count(row["entries"])
        count(row["exits"])
        if bounds[1] > as_of:
            raise ValueError("camera interval ends after as-of")
        key = row["record_id"]
        if not isinstance(key, str) or not key:
            raise ValueError("record_id must be a nonempty stable export identity")
        if key in identities:
            if identities[key] != row:
                raise ValueError("conflicting camera export identity")
            duplicate_exports += 1
            continue
        identities[key] = row
        receipt = timestamp(row["received_at"]) if row.get("received_at") else None
        if receipt and receipt < bounds[1]:
            raise ValueError("receipt precedes interval end; reconcile clock/boundaries")
        # Exports may contain later receipts: they were unavailable at the requested as-of.
        if receipt and receipt > as_of:
            receipt = None
        if row.get("boundaries_reliable") is not True:
            unreliable_records += 1
            continue
        records.append((row, bounds, receipt))

    health_good, health_bad, health_unknown = [], [], []
    for row in item.get("health", []):
        bounds = span(row)
        if bounds[1] > as_of:
            raise ValueError("health interval ends after as-of")
        state = row["capture_state"]
        if state not in ("healthy", "unhealthy", "unknown"):
            raise ValueError("capture_state must be healthy, unhealthy or unknown")
        if row.get("boundaries_reliable") is not True:
            continue
        receipt = timestamp(row["received_at"]) if row.get("received_at") else None
        if receipt and receipt < bounds[1]:
            raise ValueError("health receipt precedes evidence end")
        if receipt is None or receipt > as_of:
            continue
        {"healthy": health_good, "unhealthy": health_bad, "unknown": health_unknown}[state].append(bounds)
    good = intersect(subtract(union(health_good), health_bad + health_unknown), windows)
    known = union(good + intersect(health_bad, windows))
    reported = intersect([b for _, b, receipt in records if receipt], windows)
    healthy = intersect(reported, good)
    relevant = [(r, b, receipt) for r, b, receipt in records if intersect([b], windows)]
    accepted = [(r, b, receipt) for r, b, receipt in relevant if receipt]
    overlaps = any(intersect([b], [c]) for i, (_, b, _) in enumerate(accepted)
                   for _, c, _ in accepted[i + 1:])
    clipped = any(seconds(intersect([b], windows)) != seconds([b]) for _, b, _ in accepted)
    totals_available = bool(accepted) and not overlaps and not clipped
    latest_end = max((b[1] for _, b, _ in accepted), default=None)
    latest_receipt = max((receipt for _, _, receipt in accepted), default=None)
    # Evaluate freshness relative to latest scheduled close, avoiding overnight false alarms.
    evaluation_time = max((end for _, end in windows), default=as_of)
    latest_covered_end = max((end for _, end in reported), default=None)
    age = (evaluation_time - latest_covered_end).total_seconds() if latest_covered_end else None
    delays = [(receipt - b[1]).total_seconds() for _, b, receipt in accepted]
    reporting_ratio = seconds(reported) / scheduled if scheduled else None
    healthy_ratio = seconds(healthy) / scheduled if scheduled else None
    reasons = []
    reporting_state = "healthy"
    if age is None:
        reporting_state = "unavailable"
    elif age > cadence * missing:
        reporting_state = "needs attention"
    elif age > cadence * delayed or (delays and max(delays) > cadence * delayed):
        reporting_state = "delayed"
    elif reporting_ratio < .99:
        reporting_state = "needs attention"
    sensing_state = "unknown"
    if intersect(health_bad, windows):
        sensing_state = "needs attention"
    elif scheduled and seconds(good) == scheduled:
        sensing_state = "healthy"
    if reporting_state != "healthy":
        reasons.append("reporting " + reporting_state)
    if sensing_state != "healthy":
        reasons.append("capture health " + sensing_state)
    if not item["commissioned"]:
        reasons.append("installation not commissioned")
    if not scheduled:
        reasons.append("no scheduled open time")
    state = "needs attention" if reasons else "healthy"
    if reporting_state == "delayed" and sensing_state == "healthy" and item["commissioned"] and scheduled:
        state = "delayed"
    return {
        "installation_id": item["installation_id"], "device_id": item["device_id"],
        "commissioned": item["commissioned"],
        "timezone": item["timezone"], "retailer_state": state, "reasons": reasons,
        "reporting_state": reporting_state, "sensing_state": sensing_state,
        "scheduled_seconds": scheduled, "reported_seconds": seconds(reported),
        "healthy_reported_seconds": seconds(healthy), "reporting_coverage_ratio": reporting_ratio,
        "healthy_coverage_ratio": healthy_ratio,
        "health_unknown_seconds": seconds(subtract(windows, known)),
        "latest_interval_end": latest_end.isoformat() if latest_end else None,
        "latest_receipt_at": latest_receipt.isoformat() if latest_receipt else None,
        "freshness_at_scheduled_close_seconds": age,
        "receipt_delay_seconds": {"max": max(delays) if delays else None,
                                  "mean": sum(delays) / len(delays) if delays else None},
        "missing_receipt_records": sum(receipt is None for _, _, receipt in relevant),
        "duplicate_export_rows": duplicate_exports,
        "unreliable_boundary_records_excluded": unreliable_records,
        "raw_counts": {"entries": sum(r["entries"] for r, _, _ in accepted) if totals_available else None,
                       "exits": sum(r["exits"] for r, _, _ in accepted) if totals_available else None,
                       "scope": "observed intervals only; gaps are not zeros",
                       "unavailable_reason": None if totals_available else
                       "no receipted evidence, overlapping intervals or partial open-window intervals"},
        "manual_validation": manual_report(item.get("manual_sessions", []), windows, as_of, zone, minimum,
                                           item["device_id"]),
        "pilot": {"thresholds": "proposed, unmeasured acceptance policy; not a field accuracy claim",
                  "coverage_gate": healthy_ratio >= .99 if healthy_ratio is not None else None,
                  "two_full_trading_weeks": "requires field schedule and representative evidence review",
                  "reconciled_recovery_gate": "unknown: external accepted-record reconciliation required"},
    }


def report(document, as_of, minimum=100):
    if not isinstance(document, dict) or document.get("schema_version") != 1:
        raise ValueError("schema_version must be 1")
    if type(minimum) is not int or minimum <= 0:
        raise ValueError("minimum reference crossings must be a positive integer")
    installations = document["installations"]
    if not isinstance(installations, list) or not all(isinstance(item, dict) for item in installations):
        raise ValueError("installations must be a list of objects")
    for item in installations:
        for key in ("open_windows", "camera", "health", "manual_sessions"):
            rows = item.get(key, [])
            if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
                raise ValueError(f"{key} must be a list of objects")
    ids = [item["installation_id"] for item in installations]
    if any(not isinstance(identity, str) or not identity for identity in ids):
        raise ValueError("installation IDs must be nonempty strings")
    if len(ids) != len(set(ids)):
        raise ValueError("installation IDs must be unique")
    return {"as_of": as_of.isoformat(), "minimum_reference_per_direction": minimum,
            "installations": [installation_report(item, as_of, minimum) for item in installations]}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="canonical evidence JSON")
    parser.add_argument("--as-of", required=True, help="explicit ISO-8601 offset timestamp")
    parser.add_argument("--minimum-reference", type=int, default=100,
                        help="proposed sample floor per direction (default 100; not statistical assurance)")
    args = parser.parse_args(argv)
    try:
        output = report(json.loads(args.input.read_text()), timestamp(args.as_of), args.minimum_reference)
    except (ValueError, KeyError, TypeError, OSError) as exc:
        print(f"Invalid evidence: {exc}", file=sys.stderr)
        return 2
    print(json.dumps(output, indent=2, allow_nan=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
