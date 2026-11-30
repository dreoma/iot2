-- Run only against an isolated test DB: psql -v ON_ERROR_STOP=1 -f this_file.sql
-- All objects/data are rolled back; an existing schema with this name aborts safely.
BEGIN;
CREATE SCHEMA iot_predecessor_benchmark;
CREATE TABLE iot_predecessor_benchmark.samples (
    id BIGSERIAL,
    device_id BIGINT,
    user_id BIGINT NOT NULL DEFAULT 1,
    data JSONB NOT NULL DEFAULT '{}',
    received_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    PRIMARY KEY (id, received_at)
);
CREATE INDEX ON iot_predecessor_benchmark.samples(device_id, received_at DESC);
INSERT INTO iot_predecessor_benchmark.samples(device_id) SELECT 1 FROM generate_series(1,25000);
INSERT INTO iot_predecessor_benchmark.samples(device_id) SELECT 2 FROM generate_series(1,250000);
ANALYZE iot_predecessor_benchmark.samples;
EXPLAIN (ANALYZE, BUFFERS)
    SELECT data FROM iot_predecessor_benchmark.samples
    WHERE device_id=1 AND user_id=1 ORDER BY id DESC LIMIT 1;
CREATE INDEX telemetry_owner_idx ON iot_predecessor_benchmark.samples(device_id,user_id,id DESC);
EXPLAIN (ANALYZE, BUFFERS)
    SELECT data FROM iot_predecessor_benchmark.samples
    WHERE device_id=1 AND user_id=1 ORDER BY id DESC LIMIT 1;
ROLLBACK;
