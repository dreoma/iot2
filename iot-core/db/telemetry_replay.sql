-- Permanent AES-GCM packet receipts. Ordinary table, independent of telemetry retention.
-- No FK/cascade: deleting telemetry, devices or owners must not enable packet replay.
-- Without an authenticated expiry timestamp, receipts must never be pruned.
CREATE TABLE IF NOT EXISTS telemetry_replay_receipts (
    fingerprint BYTEA PRIMARY KEY CHECK (octet_length(fingerprint) = 32)
);
