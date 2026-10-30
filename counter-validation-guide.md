# Offline counter reporting and field validation

`tools/counter_report.py` reads a local canonical JSON export and writes a JSON report to stdout. It does not contact devices or production. All thresholds below are **proposed acceptance policy, not measured performance**. No BLE observations, `countfactor`, sales conversion, visitor corrections or algorithm tuning are used. Counts are raw directional crossings, not unique shoppers.

## Run

From the repository root, after preparing `evidence.json` using the schema below:

```sh
.venv/bin/python tools/counter_report.py evidence.json --as-of 2026-10-17T12:00:00Z
.venv/bin/python tools/counter_report.py evidence.json --as-of 2026-10-17T12:00:00Z --minimum-reference 200 > counter-report.json
.venv/bin/python -m pytest tools/test_counter_report.py -q
```

Exit 0 means valid input and a report, **not** pilot success; exit 2 means invalid evidence. Reports use ratios (0.99 means 99%), seconds and integer counts. `null` means unavailable/undefined, never zero. An empty evidence list is allowed and produces unavailable/unknown status. The tool never certifies field accuracy or recovery success.

## Canonical schema and complete input example

This is an explicitly mapped interchange schema, **not a production CSV adapter**. There is no automatic column guessing. Export raw camera rows, original server receipt timestamps and capture-health evidence through an authorized read-only process; record export provenance separately. Map only confirmed columns with documented units and semantics. If a source lacks a field, leave it absent where permitted; never manufacture receipt time from sample time, export time or latest heartbeat. An hourly heartbeat alone does not prove the preceding hour's camera health. Registration does not prove commissioning. Do not import BLE totals or multiplied display totals as camera counts.

```json
{
  "schema_version": 1,
  "installations": [
    {
      "installation_id": "shop-a/front-door",
      "device_id": "dc-1001",
      "commissioned": true,
      "timezone": "Europe/London",
      "cadence_seconds": 3600,
      "delayed_after_cadences": 1.5,
      "attention_after_cadences": 3,
      "open_windows": [
        {"start": "2026-10-16T09:00:00+01:00", "end": "2026-10-16T11:00:00+01:00"}
      ],
      "camera": [
        {
          "record_id": "dc-1001/2026-10-16T08:00:00Z",
          "start": "2026-10-16T08:00:00Z",
          "end": "2026-10-16T09:00:00Z",
          "received_at": "2026-10-16T09:01:00Z",
          "boundaries_reliable": true,
          "entries": 12,
          "exits": 10
        },
        {
          "record_id": "dc-1001/2026-10-16T09:00:00Z",
          "start": "2026-10-16T09:00:00Z",
          "end": "2026-10-16T10:00:00Z",
          "received_at": "2026-10-16T10:01:00Z",
          "boundaries_reliable": true,
          "entries": 0,
          "exits": 0
        }
      ],
      "health": [
        {
          "start": "2026-10-16T08:00:00Z",
          "end": "2026-10-16T10:00:00Z",
          "received_at": "2026-10-16T10:01:00Z",
          "boundaries_reliable": true,
          "capture_state": "healthy"
        }
      ],
      "manual_sessions": [
        {
          "start": "2026-10-16T08:00:00Z",
          "end": "2026-10-16T09:00:00Z",
          "device_start": "2026-10-16T08:00:00Z",
          "device_end": "2026-10-16T09:00:00Z",
          "device_id": "dc-1001",
          "synchronized": true,
          "observer": "operator-initials/tally-sheet-1",
          "device_evidence": "raw-export/session-1",
          "manual_entries": 13,
          "manual_exits": 10,
          "device_entries": 12,
          "device_exits": 10
        }
      ]
    }
  ]
}
```

Required installation fields: stable unique `installation_id`, nonempty `device_id`, boolean `commissioned`, IANA `timezone`, positive verified `cadence_seconds`, and explicit `open_windows`. Commissioning is an operator assertion backed by the dated installation sheet below, not independently verified by this CLI. Camera/health exports must be mapped to this exact installed device and installation period. Optional camera, health and manual lists default to empty. All intervals use half-open `[start,end)` boundaries. Export the **full intended report period**, including windows with no data; otherwise the denominator is biased. Empty schedules give unavailable coverage, not perfect coverage. Windows must end by `--as-of`; for an in-progress trading day explicitly end the current window at as-of. Overlapping schedules are unioned.

All timestamps require `Z` or an explicit offset, including manual/device boundaries. A naive local time is rejected even if it appears unambiguous. Convert actual scheduled wall-clock hours to offsets using the installation's confirmed timezone; explicitly resolve DST folds and gaps before export. Offsets are authoritative instants; the tool does not reinterpret them as local wall times or infer recurring schedules. A fall-back window from `01:00+01:00` to `02:00+00:00` lasts two elapsed hours. Timezone is used for manual trading-day labels. Never give synthetic boot times, unsynchronized device boundaries or unverified drift `boundaries_reliable: true`.

Camera rows require stable nonempty `record_id`, start/end and nonnegative integer raw `entries`/`exits`. Only explicit `boundaries_reliable: true` rows contribute. Receipt time may be absent/null; those rows cannot prove reporting as of the cutoff. Receipts later than as-of are treated as unavailable then. Receipt before interval end is rejected for clock reconciliation. Identical repeated export identities are deduplicated; conflicting identities are rejected. This does not establish production idempotency.

Health rows require start/end and `capture_state` of `healthy`, `unhealthy` or `unknown`. Only explicit reliable boundaries with original receipt at/before as-of are usable. A healthy span must be backed by continuous capture evidence (e.g. reconciled frame/failure/last-valid-sample instrumentation and documented assessment), never interpolation between heartbeat points. Split spans at failures, evidence gaps, resets and clock uncertainty. Unhealthy or explicit unknown evidence overrides overlapping healthy evidence. Missing diagnostics, absent receipts and uncovered spans remain unknown. Historical production without continuous health evidence cannot satisfy healthy coverage.

Manual rows require every field shown, including `device_id` matching the installation. Observer and device-evidence provenance must be nonempty strings. `synchronized: true` is an operator assertion backed by recorded clock comparison and a documented timing tolerance; the CLI cannot verify that assertion. Device count deltas must come from exactly the same start/end as the observer's session. Do not prorate hourly counts for a short manual session. Use explicit synchronized session snapshots or count over complete, matched exported intervals. All sessions must be entirely inside open windows, ended by as-of and nonoverlapping; reversed, empty or mismatched boundaries are rejected. Split sessions by trading day for meaningful day counts. Unknown counts must not be entered as zero. Additional collection notes may be retained alongside the evidence; extra JSON fields are ignored.

## Output interpretation

- `reporting_coverage_ratio`: union of reliable receipted camera intervals intersected with open windows / scheduled elapsed time. Overlaps/drifting starts cannot inflate time coverage.
- `healthy_coverage_ratio`: same union intersected with continuously evidenced healthy capture spans. Missing health never counts healthy. `health_unknown_seconds` shows open time without known capture state.
- `reporting_state`: `unavailable` without usable receipts; `needs attention` for stale intervals beyond attention threshold or <99% reported coverage; `delayed` for freshness/receipt delay above delay threshold; otherwise `healthy`. Delay takes precedence over historical coverage shortfalls; inspect both numeric coverages. Thresholds are configurable multiples of verified cadence; defaults are 1.5 and 3, not production-calibrated alerts.
- `sensing_state`: `unknown` for incomplete health evidence; `needs attention` for explicit unhealthy evidence; `healthy` only when continuous health covers every scheduled second. Explicit unknown overrides healthy but is not itself proof of capture failure.
- `retailer_state`: `healthy` only with healthy reporting, healthy sensing, commissioned installation and nonempty schedule; `delayed` only when reporting is delayed and sensing healthy; otherwise `needs attention`. Reasons distinguish unavailable reporting from unknown capture health. These states do not validate counting accuracy.
- Receipt delays are original receipt minus interval end. Latest receipt and interval end are shown separately. `freshness_at_scheduled_close_seconds` compares latest available interval end with the latest included scheduled close (or current cutoff for an explicitly truncated live window). Closed nights do not add stale age. `as_of` is always echoed.
- `raw_counts` sums only observed, receipted intervals, not unobserved gaps. Explicit zeros remain zero. Totals are unavailable when accepted intervals overlap or cross schedule boundaries, because counts cannot be safely allocated/deduplicated by elapsed-time union. Coverage can still be valid. Raw counts may include unhealthy sensing periods: use health coverage separately.
- Manual metrics are separate for entries and exits: `sum(abs(device_session - manual_session)) / sum(manual_session)`, signed bias `sum(device-manual)` and ratio, crossing sample sizes, nonzero-reference sessions, and zero-reference false counts. Errors are absolute **before** summation. No reference crossings means null ratio, not 0% error; false counts are reported directly. Session totals can still conceal cancelling errors within a session: collect event-level missed/false observations separately.
- `manual_validation.aggregate` sums absolute errors across sessions **and directions before division** by total reference crossings, preventing entry/exit error cancellation. Its `proposed_error_gate` uses the requested ≤5% aggregate reference error. Directional errors remain separate; `suggested_direction_error_gate` is an additional suggested diagnostic, not a requirement that silently strengthens the aggregate target to 5% each.
- `--minimum-reference` defaults to 100 crossings **per direction**, an adjustable proposed screening floor applied to the aggregate gate, not proof of adequate statistical power. Uncertainty is explicitly qualitative; no binomial confidence interval is justified from aggregate paired totals. `accuracy_validated` remains false pending representative field review. One session passing does not certify accuracy.
- `pilot` contains proposed coverage checks and explicit unverified two-week/recovery requirements. It is never a composite rollout approval.

## Field collection and acceptance

1. Confirm commissioned store/entrance, timezone and dated open windows (including closures), all other doors, power schedule, mounting/orientation, supported ROI/direction settings, applied configuration and actual firmware build. Keep a dated commissioning sheet with the export. Resolve dc-0100's `countfactor=20` display path before business use; never apply it here. Prioritize reporting restoration at dc-1004, then dc-1001/dc-1009 according to the original assessment.
2. Compare observer/device clocks and record offset/tolerance at both ends of each session. Record raw device snapshots/export identities and independent manual entry/exit tallies. Check each direction independently with known walks before field sessions; record physical orientation rather than silently swapping counts. Do not rely on a large entry/exit imbalance as proof of error.
3. Collect quiet **and** busy synchronized sessions on at least **two trading days**. Include groups, carts, tailgating, turnarounds, and changing light; record scenarios, crowd density, mounting/config changes, misses and false events. Extend until both directions have sufficient representative crossings. Preserve independent observer counts and disagreement notes. Eight bench walks are not field validation. Correct mounting/supported settings against ground truth; this tool invents no algorithm changes or correction multipliers.
4. Run a **two-full-trading-week proposed pilot** with ≥99% healthy scheduled coverage and ≤5% aggregate manual-reference absolute count error, reporting entries and exits separately, sufficient crossing samples, representative sessions and uncertainty review. This follows the user's clarified aggregate target; the source recommendation's per-direction wording is retained there, but a 5%-each threshold here is only a separately labelled suggested diagnostic. Include full dates/schedules, zero-traffic sessions and missing evidence. Thresholds remain proposed and unmeasured until these field records exist.
5. Reconcile controlled outage/reboot/retry checks independently: enumerate durably produced identities/payloads, original server acceptance identities and receipts, identical retry acknowledgements, conflicting retry outcomes, and post-recovery queue/checkpoint/drop evidence. Compare identity sets and payloads; require **zero reconciled lost records and zero duplicate accepted records**. Repeated export rows alone do not prove duplicate accepts. Document active-interval checkpoint loss windows and health gaps. This CLI does not ingest a recovery ledger and intentionally reports that gate unknown.

Production schema mapping, original receipt exports, continuous capture-health instrumentation, installed configuration/build confirmation, manual field samples and authorized recovery tests remain operational prerequisites. No rollout or production dashboard/alert integration is implied by a local report.
