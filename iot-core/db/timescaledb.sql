-- Миграция существующей телеметрии без удаления данных и смены таблицы API.
CREATE EXTENSION IF NOT EXISTS timescaledb;

BEGIN;
-- Уникальный ключ hypertable должен включать время партиционирования.
DO $$
BEGIN
    IF EXISTS (
        SELECT 1 FROM pg_constraint
        WHERE conrelid = 'device_telemetry'::regclass
          AND contype = 'p' AND array_length(conkey, 1) = 1
    ) THEN
        ALTER TABLE device_telemetry DROP CONSTRAINT device_telemetry_pkey;
        ALTER TABLE device_telemetry ADD PRIMARY KEY (id, received_at);
    END IF;
END $$;

SELECT create_hypertable('device_telemetry', 'received_at',
    chunk_time_interval => INTERVAL '1 day',
    migrate_data => TRUE, if_not_exists => TRUE);
COMMIT;

-- То же представление из ветки time-serial-data читает рабочую таблицу API.
CREATE OR REPLACE VIEW device_temperature_ts_10m AS
SELECT device_id,
       time_bucket('10 minutes', received_at) AS bucket,
       AVG((data->>'temperature')::double precision) AS avg_temperature,
       COUNT(*) AS measurements
FROM device_telemetry
WHERE jsonb_typeof(data->'temperature') = 'number'
GROUP BY device_id, bucket;
