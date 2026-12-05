ALTER TABLE rules
    ADD COLUMN IF NOT EXISTS notification_interval_seconds INTEGER NOT NULL DEFAULT 0
        CHECK (notification_interval_seconds BETWEEN 0 AND 604800),
    ADD COLUMN IF NOT EXISTS last_interval_notification_at TIMESTAMPTZ;
