ALTER TABLE devices
    ADD COLUMN IF NOT EXISTS created_at TIMESTAMPTZ NOT NULL DEFAULT statement_timestamp();
