-- Additive reporter telemetry; apply once after 005_heartbeat_diagnostics.sql.
-- EXAMPLE ONLY: local heartbeats != production ble_heartbeats. Adapt to the
-- external schema/handler before rollout; this is not a production migration.
-- No defaults: absent/unknown measurements must not become measured zeros.
-- Counters are since boot; booleans are nullable SQLite INTEGER (0/1).
ALTER TABLE heartbeats ADD COLUMN free_storage_pct INTEGER;
ALTER TABLE heartbeats ADD COLUMN pending_records INTEGER;
ALTER TABLE heartbeats ADD COLUMN capture_successes INTEGER;
ALTER TABLE heartbeats ADD COLUMN capture_failures INTEGER;
ALTER TABLE heartbeats ADD COLUMN samples_processed INTEGER;
ALTER TABLE heartbeats ADD COLUMN skipped_samples INTEGER;
ALTER TABLE heartbeats ADD COLUMN last_sample_uptime_seconds INTEGER;
ALTER TABLE heartbeats ADD COLUMN last_sample_utc INTEGER;
ALTER TABLE heartbeats ADD COLUMN last_checkpoint_utc INTEGER;
ALTER TABLE heartbeats ADD COLUMN counting_enabled INTEGER;
ALTER TABLE heartbeats ADD COLUMN sensing_healthy INTEGER;
ALTER TABLE heartbeats ADD COLUMN pending_camera_records INTEGER;
ALTER TABLE heartbeats ADD COLUMN pending_ble_records INTEGER;
ALTER TABLE heartbeats ADD COLUMN oldest_pending_age_seconds INTEGER;
ALTER TABLE heartbeats ADD COLUMN storage_ready INTEGER;
ALTER TABLE heartbeats ADD COLUMN storage_failures INTEGER;
ALTER TABLE heartbeats ADD COLUMN journal_recoveries INTEGER;
ALTER TABLE heartbeats ADD COLUMN queue_capacity_failures INTEGER;
ALTER TABLE heartbeats ADD COLUMN queue_live_bytes INTEGER;
ALTER TABLE heartbeats ADD COLUMN queue_capacity_bytes INTEGER;
ALTER TABLE heartbeats ADD COLUMN dropped_records INTEGER;
ALTER TABLE heartbeats ADD COLUMN ble_observation_drops INTEGER;
ALTER TABLE heartbeats ADD COLUMN checkpoint_failures INTEGER;
ALTER TABLE heartbeats ADD COLUMN time_discontinuities INTEGER;
ALTER TABLE heartbeats ADD COLUMN report_interval_seconds INTEGER;
ALTER TABLE heartbeats ADD COLUMN heartbeat_interval_seconds INTEGER;
ALTER TABLE heartbeats ADD COLUMN checkpoint_interval_seconds INTEGER;
ALTER TABLE heartbeats ADD COLUMN flush_interval_seconds INTEGER;
