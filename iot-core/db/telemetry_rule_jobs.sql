-- Main database only. Ingestion inserts context in the measurement transaction.
-- Omit status/attempts/lease columns on INSERT and RETURNING lease_token AS
-- evaluation_lease: the inline evaluator already owns this first lease.
-- Deliberately no INSERT ... SELECT from historical measurements.
BEGIN;
CREATE TABLE IF NOT EXISTS telemetry_rule_jobs (
    telemetry_id BIGINT PRIMARY KEY,
    device_id BIGINT NOT NULL REFERENCES devices(id) ON DELETE CASCADE,
    user_id BIGINT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    context JSONB NOT NULL CHECK (context @> '{"notifications_enabled":true}'::jsonb),
    status TEXT NOT NULL DEFAULT 'processing'
        CHECK (status IN ('processing', 'pending', 'failed')),
    attempts BIGINT NOT NULL DEFAULT 1 CHECK (attempts >= 1),
    next_attempt_at TIMESTAMPTZ NOT NULL DEFAULT clock_timestamp(),
    lease_until TIMESTAMPTZ DEFAULT (clock_timestamp() + interval '30 seconds'),
    lease_token UUID DEFAULT gen_random_uuid(),
    last_error TEXT CHECK (last_error IN ('rules_unavailable', 'invalid_context')),
    CHECK ((status = 'processing' AND lease_until IS NOT NULL AND lease_token IS NOT NULL)
        OR (status <> 'processing' AND lease_until IS NULL AND lease_token IS NULL))
);
CREATE INDEX IF NOT EXISTS telemetry_rule_jobs_pending_idx
    ON telemetry_rule_jobs(next_attempt_at, telemetry_id) WHERE status = 'pending';
CREATE INDEX IF NOT EXISTS telemetry_rule_jobs_expired_idx
    ON telemetry_rule_jobs(lease_until, telemetry_id) WHERE status = 'processing';
COMMIT;
