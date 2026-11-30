BEGIN;
SELECT pg_advisory_xact_lock(2048123402);
CREATE TABLE IF NOT EXISTS notification_deliveries (
    notification_id BIGINT NOT NULL REFERENCES notifications(id) ON DELETE CASCADE,
    channel TEXT NOT NULL CHECK (channel IN ('telegram', 'email')),
    status TEXT NOT NULL DEFAULT 'pending'
        CHECK (status IN ('pending', 'sending', 'sent', 'failed', 'skipped')),
    attempts INTEGER NOT NULL DEFAULT 0 CHECK (attempts BETWEEN 0 AND 3),
    next_attempt_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    lease_until TIMESTAMPTZ,
    sent_at TIMESTAMPTZ,
    last_error TEXT,
    PRIMARY KEY (notification_id, channel)
);
-- Required by the worker's bounded ready/expired-lease lookups, not telemetry.
CREATE INDEX IF NOT EXISTS notification_deliveries_ready_idx
    ON notification_deliveries(channel, next_attempt_at, notification_id)
    WHERE status IN ('pending', 'sending');

-- Legacy history does not tell us which messages reached external recipients.
-- Never resend it during an upgrade. New rows/outbox are inserted atomically.
INSERT INTO notification_deliveries(notification_id, channel, status, last_error)
SELECT n.id, c.channel, 'skipped', 'legacy_delivery_unknown'
FROM notifications n CROSS JOIN (VALUES ('telegram'), ('email')) AS c(channel)
ON CONFLICT (notification_id, channel) DO NOTHING;
COMMIT;
