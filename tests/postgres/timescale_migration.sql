-- Run against an isolated database with TimescaleDB available.
\set ON_ERROR_STOP on
CREATE EXTENSION IF NOT EXISTS timescaledb;
CREATE SCHEMA iot_timescale_migration_test;
SET search_path = iot_timescale_migration_test, public;

-- Schema before the TimescaleDB and owner-context migrations.
CREATE TABLE users (id BIGSERIAL PRIMARY KEY);
CREATE TABLE devices (id BIGSERIAL PRIMARY KEY);
CREATE TABLE device_telemetry (
    id BIGSERIAL PRIMARY KEY,
    device_id BIGINT NOT NULL REFERENCES devices(id) ON DELETE CASCADE,
    data JSONB NOT NULL,
    received_at TIMESTAMPTZ NOT NULL
);
CREATE INDEX device_telemetry_device_id_idx ON device_telemetry(device_id, received_at DESC);
INSERT INTO users DEFAULT VALUES;
INSERT INTO devices DEFAULT VALUES;
INSERT INTO device_telemetry (device_id, data, received_at) VALUES
    (1, '{"temperature": 10}', '2025-01-01 00:01:00+00'),
    (1, '{"temperature": 20}', '2025-01-15 00:02:00+00');

\ir ../../iot-core/db/telemetry_context.sql
\ir ../../iot-core/db/timescaledb.sql
\ir ../../iot-core/db/telemetry_context.sql
\ir ../../iot-core/db/timescaledb.sql

DO $$
BEGIN
    IF NOT EXISTS (SELECT FROM timescaledb_information.hypertables
                   WHERE hypertable_schema = current_schema()
                     AND hypertable_name = 'device_telemetry' AND num_chunks = 2) THEN
        RAISE EXCEPTION 'expected the legacy rows in two hypertable chunks';
    END IF;
    IF (SELECT count(*) FROM device_telemetry) <> 2 OR NOT EXISTS (
        SELECT FROM device_telemetry WHERE id = 1 AND device_id = 1 AND user_id IS NULL
            AND data = '{"temperature": 10}' AND received_at = '2025-01-01 00:01:00+00'
    ) OR NOT EXISTS (
        SELECT FROM device_telemetry WHERE id = 2 AND device_id = 1 AND user_id IS NULL
            AND data = '{"temperature": 20}' AND received_at = '2025-01-15 00:02:00+00'
    ) THEN
        RAISE EXCEPTION 'legacy rows were altered by migration';
    END IF;
END $$;

INSERT INTO device_telemetry (device_id, user_id, data, received_at) VALUES
    (1, 1, '{"temperature": 22}', '2025-01-15 00:03:00+00'),
    (1, 1, '{"temperature": 26}', '2025-01-15 00:04:00+00'),
    (1, 1, '{"temperature": "hot"}', '2025-01-15 00:05:00+00');

DO $$
BEGIN
    IF (SELECT max(id) FROM device_telemetry) <> 5 THEN
        RAISE EXCEPTION 'legacy sequence did not advance';
    END IF;
    IF NOT EXISTS (
        SELECT FROM telemetry_temperature_10m
        WHERE device_id = 1 AND user_id = 1 AND bucket = '2025-01-15 00:00:00+00'
          AND sample_count = 2 AND temperature_avg = 24
          AND temperature_min = 22 AND temperature_max = 26
    ) OR NOT EXISTS (
        SELECT FROM device_temperature_ts_10m
        WHERE device_id = 1 AND bucket = '2025-01-15 00:00:00+00'
          AND measurements = 3 AND round(avg_temperature::numeric, 2) = 22.67
    ) THEN
        RAISE EXCEPTION 'unexpected temperature buckets';
    END IF;
END $$;

ANALYZE device_telemetry;
EXPLAIN (ANALYZE, BUFFERS)
    SELECT data FROM device_telemetry
    WHERE device_id = 1 AND user_id = 1 ORDER BY id DESC LIMIT 1;
EXPLAIN (ANALYZE, BUFFERS)
    SELECT time_bucket('10 minutes', received_at) AS bucket, count(*)
    FROM device_telemetry
    WHERE device_id = 1 AND user_id = 1
      AND received_at >= '2025-01-15 00:00:00+00'
      AND received_at < '2025-01-15 01:00:00+00'
    GROUP BY bucket;

DELETE FROM users WHERE id = 1;
DO $$
BEGIN
    IF (SELECT count(*) FROM device_telemetry WHERE user_id IS NULL) <> 5 THEN
        RAISE EXCEPTION 'deleting an owner did not clear the nullable owner column';
    END IF;
END $$;

DELETE FROM devices WHERE id = 1;
DO $$
BEGIN
    IF EXISTS (SELECT FROM device_telemetry) THEN
        RAISE EXCEPTION 'deleting a device left telemetry behind';
    END IF;
END $$;

RESET search_path;
DROP SCHEMA iot_timescale_migration_test CASCADE;
