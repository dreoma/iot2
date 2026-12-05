-- Existing devices remain unprovisioned until their owner issues a credential.
-- Store only SHA256 digests, never the one-time plaintext bearer token.
BEGIN;
ALTER TABLE devices ADD COLUMN IF NOT EXISTS ingress_token_digest TEXT;
DO $$ BEGIN
    IF NOT EXISTS (SELECT 1 FROM pg_constraint
                   WHERE conrelid='devices'::regclass AND conname='devices_ingress_token_digest_check') THEN
        ALTER TABLE devices ADD CONSTRAINT devices_ingress_token_digest_check
            CHECK (ingress_token_digest IS NULL OR ingress_token_digest ~ '^[0-9a-f]{64}$');
    END IF;
END $$;
COMMIT;
