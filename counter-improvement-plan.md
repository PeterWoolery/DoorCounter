# Door counters: get reporting solid, then prove the counts

**Assessment: 17 October 2026.** Seven complete UTC days, **10–16 October**, observed around 22:09–22:11 UTC on the 17th. Reporting is uneven; true counting accuracy is still unknown. We need synchronized manual counts before quoting an accuracy percentage.

## What needs attention first

There are **16 registrations: seven with a heartbeat in the latest 24 hours, six stale and three never seen**. These are reporting categories, not proof of 16 commissioned shops. A recent heartbeat proves contact, not continuous uptime, successful uploads or a working camera. Records drift and overlap, so records divided by 168 is **not uptime**.

| Priority | Counter | Finding and next check |
|---|---|---|
| 1 | dc-1004 | Only **37 intervals**, down **87 → 66 → 39 → 37** across four weeks; **8 entries/7 exits**. Check power, connectivity, restart reasons and reporting first. |
| 2 | dc-1001 | **301/155**, 146 intervals and weak Wi-Fi (weekly mean about −79 dBm). Recover reporting and test both directions; imbalance alone does not prove counting error. |
| 3 | dc-1009 | 88 intervals; **25/32**, with 22 entries in one interval. Check gaps and actual door activity before calling this a spike or low traffic. |
| 4 | dc-0110, dc-1003 | **31/27** and **32/35**, respectively. Validate live crossings, capture health and mounting. Higher BLE observations do not prove camera undercount: devices are not people. |
| 5 | dc-0100 | **1004/1223 raw**, 168 intervals. Resolve its **countfactor=20** and trace displayed totals before business use; neither raw nor multiplied totals establish real visitors. |
| 6 | dc-1007 | 114 intervals, **360/386**; recovered to 24 records/day on October 15–16. Verify recovery holds. |

Confirm whether each stale/never registration is actually installed; restore commissioned doors or mark unused registrations accordingly.

## Practical next steps

**1. Confirm each installation.** Record store/entrance, commissioning status, opening hours/timezone, other doors, power schedule, orientation, applied configuration and actual firmware build. Production reports `1.1.0`, but local reporting hardcodes that value while a version header says `1.0.1`; deployed algorithm/configuration remain uncertain.

**2. Make reporting dependable.** Plan a durable offline queue and count checkpoints, explicit server acknowledgement and idempotent retries. Local queues are RAM-only, capped at 24 records/stream and lost on reboot. Production already prevents duplicate device/start keys, but ignores conflicting retries: confirm acknowledgement and correction behavior. Expose dropped records, camera capture failures/frame health, oldest queued-record age, last valid sample and receipt delay. Tune alerts to verified cadence—observed heartbeats are roughly hourly, despite a 15-minute API description.

**3. Prove counts at each door.** Run synchronized manual entry/exit tallies over quiet and busy sessions on at least two trading days; extend until both directions and relevant scenarios have enough crossings. Include groups, carts, tailgating, turnarounds and lighting changes. Adjust mounting, supported ROI and direction settings. The local algorithm can merge close traffic into one motion event; trial changes against reference counts. Do not assume its ignored `line_offset` works or invent a correction multiplier. Eight bench walks do not establish field accuracy.

**4. Pilot before rollout.** Proposed targets, **not measured results**:
- **≥99% open-window data coverage:** union of valid, capture-healthy intervals intersecting confirmed opening hours ÷ scheduled open time; remove overlaps and reject synthetic/unreliable boundaries.
- **≤5% aggregate absolute error per direction:** `|device−manual|/manual`, with sample sizes, signed bias and uncertainty; inspect missed/false crossings separately because errors can cancel. Report zero-traffic false counts directly. Gross crossings are a separate metric, not unique shoppers.
- **Zero lost or duplicate accepted batches** in a reconciled outage/reboot/retry test.

Require these gates over two full trading weeks plus representative manual sessions before expanding. Give retailers simple **reporting / delayed / missing** status, separate missing from zero, and show freshness, coverage and uncertainty. Avoid presenting sales conversion as reliable while visitor counts are unvalidated; sales are optional plausibility checks, not ground truth.

**Evidence:** [production observations](counter-production-evidence.md); [local source audit and code citations](counter-project-evidence.md). No implementation or deployment included.
