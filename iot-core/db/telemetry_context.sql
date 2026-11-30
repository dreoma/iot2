BEGIN;
SELECT pg_advisory_xact_lock(2048123401);
CREATE EXTENSION IF NOT EXISTS timescaledb;

-- Lock referenced tables first, as recommended for migrate_data with FKs.
LOCK TABLE users, devices IN SHARE ROW EXCLUSIVE MODE;
LOCK TABLE device_telemetry IN ACCESS EXCLUSIVE MODE;

-- Старым измерениям не приписываем текущего владельца: он мог измениться.
ALTER TABLE device_telemetry ADD COLUMN IF NOT EXISTS user_id BIGINT
    REFERENCES users(id) ON DELETE SET NULL;

-- TimescaleDB требует, чтобы уникальные ограничения гипертаблицы включали time-column.
DO $$
DECLARE
    current_key RECORD;
BEGIN
    SELECT c.conname, c.conkey INTO current_key
    FROM pg_constraint c
    WHERE c.conrelid = 'device_telemetry'::regclass AND c.contype = 'p';

    IF current_key.conname IS NOT NULL AND NOT (
        (SELECT attnum FROM pg_attribute
         WHERE attrelid = 'device_telemetry'::regclass AND attname = 'received_at')
        = ANY(current_key.conkey)
    ) THEN
        -- No CASCADE: unexpected dependent objects must abort, not disappear.
        EXECUTE format('ALTER TABLE device_telemetry DROP CONSTRAINT %I', current_key.conname);
        ALTER TABLE device_telemetry ADD PRIMARY KEY (id, received_at);
    ELSIF current_key.conname IS NULL THEN
        ALTER TABLE device_telemetry ADD PRIMARY KEY (id, received_at);
    END IF;
END $$;

SELECT create_hypertable('device_telemetry', 'received_at', if_not_exists => TRUE, migrate_data => TRUE);
-- device_telemetry_device_id_idx supports per-device time-range reads.
-- TimescaleDB also creates its default received_at index. Do not duplicate it.
-- This existing-main index supports causal predecessor reads, not time ranges.
-- Reuse its original name so upgrades do not create an equivalent second index.
CREATE INDEX IF NOT EXISTS telemetry_owner_idx ON device_telemetry(device_id, user_id, id DESC);

CREATE OR REPLACE VIEW telemetry_temperature_10m AS
SELECT device_id,
       time_bucket('10 minutes', received_at) AS bucket,
       AVG((data->>'temperature')::double precision) AS temperature_avg,
       MIN((data->>'temperature')::double precision) AS temperature_min,
       MAX((data->>'temperature')::double precision) AS temperature_max,
       COUNT(*) AS sample_count,
       user_id
FROM device_telemetry
WHERE data ? 'temperature'
  AND jsonb_typeof(data->'temperature') = 'number'
GROUP BY device_id, user_id, time_bucket('10 minutes', received_at);
COMMIT;
