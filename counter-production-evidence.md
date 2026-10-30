# Production door-counter evidence

## Scope and verified access

Observed **2026-10-17 22:09:06–22:11:04 UTC**. PostgreSQL `now()` was `2026-10-17 22:09:06.955448+00`, timezone `Etc/UTC`; final check `22:11:04.470215+00`. SSH `root@nginx` succeeded with `BatchMode=yes`, `ConnectTimeout=10`, normal host-key checking. Database: `engagement-api-postgres-1`, PostgreSQL 16, database/role `engagement`, accessed through container-local socket as OS user `postgres`. Initial attempt with DB role `postgres` failed because that role does not exist; corrected access succeeded. No secrets, customer details, hashes or location identifiers were retrieved/output.

All successful data queries used `BEGIN READ ONLY; SET LOCAL statement_timeout='20s'; … COMMIT;`; `transaction_read_only=on` verified twice. Small tables: 14,398 camera records, 14,163 BLE records, 13,679 heartbeats, 16 devices. Entire-table inventory aggregates were economical at this size; recent comparisons used bounded sample-time/received-time predicates. No installs, remote files, deployments, restarts or production writes. A few SQL batches failed parsing reserved aliases before executing; corrected batches completed, with no timeouts.

Windows: seven complete UTC days **[Oct 10, Oct 17)**; 30 complete UTC days **[Sep 17, Oct 17)**; latest 24h **[Oct 16 22:09:06, Oct 17 22:09:06)**. Daily attribution uses interval **start**, not local business day or interval overlap. Multiple read-only transactions, not one common snapshot. Current partial day excluded from daily/weekly comparisons.

## Meaning, inventory and retention

`/root/engagement-api/app/main.py` CameraRecord/receive_camera_events describe **hourly interval entries/exits**, not cumulative totals; BLE records are hourly unique observed devices, not people. Ingestion stores raw entries/exits without applying `countfactor`. Camera and BLE tables uniquely constrain `(device_id, period_start)` and ingestion ignores conflicting retries: stored duplicate keys are prevented, but retries/lost corrections cannot be quantified from persisted rows.

HeartbeatRequest says “every 15 minutes,” but over the **30 complete days** observed median inter-arrival is about **60 minutes** for six recent devices and **63.46 minutes** for dc-0110. In the latest complete week, dc-1004 deteriorates to a **364.66-minute** median; the other six remain about 60–63.47 minutes. Use measured/configuration-confirmed cadence before SLA calculations. `ble_devices.last_seen` is updated by heartbeat ingestion, not camera/BLE ingestion; it is not a universal last-telemetry timestamp. No heartbeat sample timestamp exists: heartbeat network delay cannot be measured. Camera `created_at` and BLE `received_at` supply server receipt timestamps.

16 registered; **7 heartbeat-active within 24h**, **6 previously-seen but stale >24h**, **3 never heartbeat-seen**. None of the latter nine has camera/BLE data in the last 30 days. This is registration/reporting status, not proof all 16 are commissioned retail installations. All 13 ever-reporting devices' latest heartbeats report firmware **1.1.0**; hardware model is not stored in inspected schema. Every device has a nonnull location mapping; 12 have nonnull retailer mappings (not necessarily validated/nonempty). dc-0001 and dc-0002 share one location; all others have no same-location peer. Recent camera/BLE rows have **0 mapping mismatches, 0 future sample starts, 0 receipt-before-interval-end anomalies**.

`countfactor=20` only for dc-0100, otherwise 1; downstream use not investigated. Configuration rows exist only for dc-0002, dc-0102, dc-0110 (version 2, diff_thresh 45, min_blob_px 600, cooldown_frames 5; other tuning values null). These observations do not establish configuration received/applied on hardware.

History remains back to camera receipt Apr 15 and heartbeat/BLE receipt Apr 16. No telemetry purge/retention statement found in app/main.py or scripts/*.sql; README/CUTOVER excerpts did not establish retention. **No guaranteed retention policy established**; external maintenance jobs were not inspected. Earliest available record is not necessarily deployment date or continuous service history.

## Recent per-counter evidence

Latest heartbeat times below are Oct 17 UTC. All seven latest pending-record values are 0; a healthy current backlog does not recover evidence of missing historical intervals. Camera interval totals are diagnostic raw counts, **not counting accuracy**. Nominal 168 hourly intervals/week is a reference, not validated scheduled-hours completeness: intervals drift, overlap and can number 25/day.

| Device | Last heartbeat | Camera intervals 7d | Entries/exits 7d | Both-zero intervals | Peak interval entries | BLE intervals / sum hourly unique 7d | Heartbeats 7d / 24h | Camera intervals / entries / exits 24h |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| dc-0100 | 21:08:27 | 168 | 1004 / 1223 | 81 | 54 | 168 / 1750 | 162 / 15 | 22 / 92 / 115 |
| dc-0110 | 21:19:35 | 163 | 31 / 27 | 130 | 4 | 163 / 8325 | 163 / 23 | 22 / 7 / 5 |
| dc-1001 | 21:06:04 | 146 | 301 / 155 | 95 | 35 | 131 / 2398 | 122 / 13 | 13 / 33 / 29 |
| dc-1003 | 21:45:07 | 160 | 32 / 35 | 129 | 3 | 157 / 6381 | 157 / 24 | 23 / 3 / 4 |
| dc-1004 | 19:45:52 | 37 | 8 / 7 | 30 | 3 | 35 / 3496 | 33 / 5 | 4 / 0 / 0 |
| dc-1007 | 21:09:59 | 114 | 360 / 386 | 66 | 29 | 108 / 3789 | 106 / 24 | 24 / 128 / 129 |
| dc-1009 | 16:35:26 | 88 | 25 / 32 | 78 | 22 | 88 / 3364 | 88 / 14 | 14 / 1 / 2 |

Last camera interval starts, respectively: Oct 17 20:08:27, 20:19:28, 20:05:54, 20:45:04, 18:45:48, 20:09:58, 15:35:24. Latest BLE sample starts match these. Latest firmware RSSI respectively -55, -51, -83, -61, -72, -52, -76 dBm.

| Stale/never device | Last heartbeat UTC | Last camera sample start UTC | All-history camera / BLE records |
|---|---|---|---:|
| dc-0001 | Apr 23 21:22:52 | Apr 16 23:32:01 | 16 / 11 |
| dc-0002 | May 14 19:29:49 | May 14 18:29:48 | 548 / 562 |
| dc-0102 | May 21 22:40:48 | May 21 21:40:48 | 133 / 132 |
| dc-0184 | May 4 23:47:57 | May 4 22:47:56 | 54 / 54 |
| dc-1002 | May 25 20:22:10 | May 25 19:22:09 | 1 / 1 |
| dc-1008 | Sep 12 21:06:42 | Sep 13 02:11:20 | 171 / 172 |
| dc-1005 | Never | None | 0 / 0 |
| dc-1006 | Never | None | 0 / 0 |
| dc-1010 | Never | None | 0 / 0 |

### Timing/restart indicators (30 complete days unless marked)

Camera gap = next start minus preceding end; gaps >5 minutes exclude small drift. Heartbeat gaps >90 minutes use actual ~hourly behavior, **not** documented 15-minute schedule. Neither is an uptime percentage; gaps can reflect scheduled power-off, missing uploads, device or network failure. First boundary gap is unobserved.

| Device | Camera records 30d | Camera gaps >5m / largest hours | Overlapping camera intervals | Camera receipt delay p50 / p95 / max seconds | HB gaps >90m 7d | HB largest gap hours 30d | HB uptime <120s 7d | Mean RSSI 7d |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| dc-0100 | 677 | 9 / 5.08 | 2 | 0.8 / 3652.0 / 7209.8 | 4 | 6.08 | 3 | -56.7 |
| dc-0110 | 695 | 43 / 0.26 | 3 | 7.6 / 8.2 / 10.0 | 0 | 1.26 | 95 | -57.4 |
| dc-1001 | 607 | 23 / 13.43 | 7 | 1.6 / 2459.7 / 5052.4 | 12 | 58.05 | 9 | -79.3 |
| dc-1003 | 678 | 13 / 5.08 | 16 | 1.3 / 3.7 / 4798.3 | 3 | 6.08 | 8 | -60.3 |
| dc-1004 | 277 | 99 / 10.16 | 0 | 1.0 / 1491.0 / 16275.7 | 32 | 11.16 | 31 | -72.5 |
| dc-1007 | 390 | 32 / 5.08 | 3 | 0.9 / 23.2 / 109.4 | 15 | 6.17 | 16 | -48.3 |
| dc-1009 | 415 | 65 / 5.08 | 6 | 0.9 / 2.4 / 21.8 | 19 | 6.08 | 20 | -70.9 |

All inspected camera periods are positive, 3600–3662 seconds, with no negative counts or negative receipt delays. Exact 3600-second assumption is false. Overlap is an interval anomaly, not duplicate-key evidence; no overlap duration/overcount percentage established. Over the Sep 17–observation window, uptime decreases between successive heartbeats: dc-0100 47, dc-0110 204, dc-1001 22, dc-1003 28, dc-1004 43, dc-1007 22, dc-1009 40. These are restart indicators, not proven crashes: uptime semantics, planned resets, repeated/out-of-order telemetry need firmware confirmation. Latest reset reasons are 6,3,3,6,6,3,3 respectively; not decoded here.

### Daily/hourly and historical comparisons

Camera records by UTC start day Oct 10→16:

| Device | Daily interval counts | Weekly entries, oldest→newest (Sep 19–26, Sep 26–Oct 3, Oct 3–10, Oct 10–17) | Same weeks interval counts |
|---|---|---|---|
| dc-0100 | 24,24,24,24,24,24,24 | 1500,725,781,1004 | 150,153,162,168 |
| dc-0110 | 23,23,25,23,23,23,23 | 27,31,35,31 | 163,161,162,163 |
| dc-1001 | 24,24,24,19,21,18,16 | 413,275,272,301 | 170,94,149,146 |
| dc-1003 | 24,25,24,21,18,24,24 | 52,46,30,32 | 157,157,154,160 |
| dc-1004 | 4,5,8,6,5,4,5 | 186,180,39,8 | 87,66,39,37 |
| dc-1007 | 12,7,13,13,21,24,24 | 7,494,532,360 | 11,133,132,114 |
| dc-1009 | 10,13,11,15,15,9,15 | 67,13,32,25 | 110,93,99,88 |

Specific count-balance signals:
- dc-0100: entries/exits Oct 10 143/198, Oct 11 173/246, Oct 12 193/288, Oct 13 117/102, Oct 14 128/112, Oct 15 117/121, Oct 16 133/156. Weekly exits exceed entries by 219; direction/coverage/other entrances need checking.
- dc-1001: Oct 11 **115/31**, Oct 16 **78/42**; weekly entries exceed exits by 146. Largest individual-interval absolute imbalance 28. Weak RSSI and reporting gaps add independent operational concerns.
- dc-1007: Oct 14 **73/114**, Oct 16 **112/110**; latest 24h **128/129**. Reporting improved to 24 records on each Oct 15/16; latest 24h alone would hide preceding gaps.
- dc-0110 and dc-1003 remain low-count across all four weeks while BLE observes many devices. BLE may include passers-by, staff and multiple devices/person; this discrepancy is a **site-validation priority**, not proof camera undercount.
- dc-1004 reporting and counts both deteriorate across weeks. dc-1009 has 22 of its 25 weekly entries in a single Oct 11 interval; confirm actual activity before labeling a spike.

Longest consecutive both-zero *record* runs in the seven-day window: dc-0100 12, dc-0110 18, dc-1001 15, dc-1003 18, dc-1004 9, dc-1007 15, dc-1009 15. These are not uninterrupted zero-hours because missing intervals can intervene. Nonzero observations exist on all seven; no entirely stuck-at-zero device demonstrated. Closed hours, local time, opening schedules, multiple doors and staff traffic are unknown. Daily entry/exit equality is not guaranteed even for an accurate counter.

## Evidence-based retailer validation plan

1. Confirm commissioning status for the nine stale/never devices, device→door mapping, retailer timezone/open hours, other entrances, direction convention, camera placement, power schedule and actual heartbeat configuration. Do not count unused registrations as outages.
2. Prioritize dc-1004 (37 intervals/week and deterioration), dc-1001 (direction imbalance, weak Wi-Fi, gaps), dc-1009 (88 intervals/week), then near-zero dc-0110/dc-1003. Use dc-0100 and recently improved dc-1007 as additional reference installations, not presumed accurate controls. Resolve dc-0100 countfactor meaning before business comparisons.
3. Collect synchronized **manual entry and exit ground truth** for each commissioned door, including quiet and peak periods, groups/side-by-side traffic, staff, children/carts, reversals, occlusion and changing light. Practical pilot: several 30–60 minute sessions across at least two trading days, then extend until each important scenario/direction has enough crossings for the retailer's chosen error tolerance. Retain interval-aligned aggregate tallies and commissioning/configuration notes. A second observer or permitted reviewed recording can adjudicate disagreements.
4. Report directional false/missed crossings and absolute count error against ground truth, separately from data availability. For positive ground-truth totals use signed bias `(device-manual)/manual` and absolute error `abs(device-manual)/manual`; for zero-traffic sessions report false counts directly. Publish sample sizes and uncertainty; do not calculate an accuracy percentage from directional balance or BLE ratios.
5. Assess reliability over confirmed scheduled operation: union of valid interval coverage (handle overlaps/boundaries), heartbeat gap distribution relative to verified cadence, receipt delay p95/max, restart indicators, recovery/backfill and missing-hours tracking. Suggested initial alert candidates: >90 minutes heartbeat silence during expected operation and >2-hour completed-interval receipt delay; tune against schedule and observed hour-long delays rather than claiming validated SLAs. Recheck weekly across at least two full trading weeks after any separately approved remediation; compare matched days/hours and coverage before interpreting count changes.

Sales host was **not accessed**. Sales totals would help sanity-check conversion, trading-day activity and zero-count periods after retailer/timezone alignment; transactions are not visitor ground truth (nonbuyers, groups, staff, repeat visits, online sales). Sales access is unnecessary to establish the operational findings or design manual validation.

## Reproduction (sanitized, read-only)

Connection: `ssh -o BatchMode=yes -o ConnectTimeout=10 root@nginx 'docker exec -i -u postgres engagement-api-postgres-1 psql -X -v ON_ERROR_STOP=1 -U engagement -d engagement -A -F "|"'`, supplying the following SQL on stdin. Keep normal host-key checks. Device IDs below are operational labels; do not select location values, credentials or hashes.

```sql
BEGIN READ ONLY;
SET LOCAL statement_timeout='20s';
SELECT now(),current_setting('TimeZone'),current_setting('transaction_read_only');
SELECT device_id,created_at,last_seen,countfactor,
       location_id IS NOT NULL AS location_mapped,
       ibdlocationid IS NOT NULL AS retailer_mapped
FROM ble_devices ORDER BY 1;
SELECT 'camera' AS source,count(*),min(created_at),max(created_at) FROM camera_records
UNION ALL SELECT 'ble',count(*),min(received_at),max(received_at) FROM ble_records
UNION ALL SELECT 'heartbeat',count(*),min(received_at),max(received_at) FROM ble_heartbeats;
-- Daily output also reproduces weekly totals, zeros and interval peaks.
SELECT device_id,to_char(to_timestamp(period_start),'YYYY-MM-DD') AS sample_day,
 count(*) AS n,sum(entries) AS ent,sum(exits) AS ext,
 count(*) FILTER(WHERE entries=0 AND exits=0) AS zero_n,max(entries) AS peak_ent
FROM camera_records
WHERE period_start>=extract(epoch FROM timestamptz '2026-09-19')
 AND period_start<extract(epoch FROM timestamptz '2026-10-17')
GROUP BY 1,2 ORDER BY 1,2;
WITH c AS (
 SELECT *,period_start-lag(period_end) OVER(PARTITION BY device_id ORDER BY period_start) AS gap,
 extract(epoch FROM created_at)-period_end AS delay
 FROM camera_records
 WHERE period_start>=extract(epoch FROM timestamptz '2026-09-17')
 AND period_start<extract(epoch FROM timestamptz '2026-10-17')
)
SELECT device_id,count(*) AS n30,min(period_end-period_start) AS min_s,
 max(period_end-period_start) AS max_s,count(*) FILTER(WHERE gap>300) AS gaps5m,
 round(max(gap)/3600.0,2) AS maxgap_h,count(*) FILTER(WHERE gap<0) AS overlap_n,
 percentile_cont(.5) WITHIN GROUP(ORDER BY delay) AS p50_delay_s,
 percentile_cont(.95) WITHIN GROUP(ORDER BY delay) AS p95_delay_s,max(delay) AS maxdelay_s
FROM c GROUP BY 1 ORDER BY 1;
WITH h AS (
 SELECT *,extract(epoch FROM received_at-lag(received_at)
 OVER(PARTITION BY device_id ORDER BY received_at)) AS gap,
 uptime_seconds-lag(uptime_seconds) OVER(PARTITION BY device_id ORDER BY received_at) AS du
 FROM ble_heartbeats WHERE received_at>='2026-09-17' AND received_at<'2026-10-17'
)
SELECT device_id,count(*) AS n30,
 percentile_cont(.5) WITHIN GROUP(ORDER BY gap)/60 AS median_gap_min,
 max(gap)/3600 AS maxgap_h,
 count(*) FILTER(WHERE received_at>='2026-10-10' AND gap>5400) AS gaps7_90m,
 count(*) FILTER(WHERE received_at>='2026-10-10' AND uptime_seconds<120) AS bootlike7,
 avg(wifi_rssi) FILTER(WHERE received_at>='2026-10-10') AS rssi7
FROM h GROUP BY 1 ORDER BY 1;
SELECT device_id,count(*) AS n24 FROM ble_heartbeats
WHERE received_at>='2026-10-16 22:09:06+00' AND received_at<'2026-10-17 22:09:06+00'
GROUP BY 1 ORDER BY 1;
COMMIT;
```

Additional executed aggregates used the same boundaries for BLE `count(*)/sum(unique_devices)`, camera latest-24h `count(*)/sum(entries)/sum(exits)`, location mismatch counts and period validity. Historical weekly grouping used `floor((extract(epoch FROM timestamptz '2026-10-17')-period_start-1)/604800)` over Sep 19–Oct 17. Zero runs grouped ordered rows by `row_number() OVER(PARTITION BY device_id ORDER BY period_start) - row_number() OVER(PARTITION BY device_id,(entries=0 AND exits=0) ORDER BY period_start)` and counted zero records per group. Latest firmware/RSSI used a device-correlated heartbeat query ordered by received_at descending, limit 1. Source semantics checked at app/main.py lines 719–733, 779–829, 1365–1399, 1433–1497; schema/index metadata checked through information_schema.columns and pg_indexes.

**Bottom line:** the database supports strong evidence of uneven reporting, direction/count plausibility concerns and restart indicators. It cannot establish physical counting accuracy or prove the cause of gaps. No fixes implemented.

## Independent final verification — 2026-10-17

Fresh SSH/container-local `psql -X -v ON_ERROR_STOP=1` queries at **22:15:12.189851** and **22:15:40.046854 UTC** completed with **exit 0 / COMMIT**, `transaction_read_only=on`, UTC and a 20-second statement timeout. Used the connection above, the fixed **22:09:06 UTC** as-of for registration/last-heartbeat classification, and indexed time predicates for Oct 10–17; expanded only for the four dc-1004 weeks and 30-day cadence check. Registration classification used devices created by the as-of and latest heartbeat received before it, rather than today's mutable `last_seen`. Results:

| Counter | 7d intervals / entries / exits | 7d overlaps | 7d heartbeat uptime decreases |
|---|---:|---:|---:|
| dc-0100 | 168 / 1004 / 1223 | 0 | 3 |
| dc-0110 | 163 / 31 / 27 | 1 | 44 |
| dc-1001 | 146 / 301 / 155 | 2 | 8 |
| dc-1003 | 160 / 32 / 35 | 5 | 8 |
| dc-1004 | 37 / 8 / 7 | 0 | 11 |
| dc-1007 | 114 / 360 / 386 | 2 | 7 |
| dc-1009 | 88 / 25 / 32 | 1 | 9 |

Reproduced **16 / 7 active / 6 stale / 3 never**, dc-1004 weekly intervals **87/66/39/37** and entries **186/180/39/8**, dc-1007 **24/24** records on Oct 15/16, dc-1009 peak **22**, dc-1001 mean RSSI **−79.3 dBm**, and dc-0100 as the sole nonunit countfactor (**20**). Seven-day camera periods span **3600–3609 seconds**; overlaps and uptime decreases support timing/restart concerns, not uptime or crash percentages. Latest pre-as-of heartbeat version is **1.1.0** for all 13 ever-seen devices.

Fresh local source reads confirmed hourly reporting/count resets, synthetic boot boundaries, RAM-only 24-record buffers/drop paths, one-count-per-event/refractory behavior, ignored line offset and README's eight-walk directional limitation. Remote `app/main.py` ingestion/model excerpts (SSH **exit 0**) confirm raw camera fields, conflicting-retry `DO NOTHING`, accepted-row acknowledgements and the 15-minute heartbeat description; reading that host file does not independently prove the running process uses that exact file. Reported firmware strings do not identify deployed firmware code.

Two earlier read-only verification batches exited **3** on reserved aliases (`overlaps`, `day`); successful preceding SELECT outputs were reproduced in corrected committed batches. No timeout or production mutation. Local `git status`, diff inventory and all three untracked artifact contents inspected; unrelated changes preserved. Sales deliberately not accessed, and no tests/build were needed for this research-only review. All improvement targets remain recommendations. Clarified cadence window and softened an unconditional traffic-merging claim; removed unsupported wording implying hard-coded sales conversion was confirmed.
