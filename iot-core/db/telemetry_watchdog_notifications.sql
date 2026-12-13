BEGIN;
ALTER TABLE notifications
    ALTER COLUMN rule_id DROP NOT NULL,
    ALTER COLUMN telemetry_id DROP NOT NULL,
    ADD COLUMN IF NOT EXISTS offline_since TIMESTAMPTZ;
CREATE UNIQUE INDEX IF NOT EXISTS notifications_offline_period_idx
    ON notifications(device_id, user_id, offline_since) WHERE offline_since IS NOT NULL;
COMMIT;
