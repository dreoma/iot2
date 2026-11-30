-- Настройки подключения и схема полей; существующие устройства принимают любой JSON.
ALTER TABLE devices
    ADD COLUMN IF NOT EXISTS api_protocol TEXT NOT NULL DEFAULT 'http-json'
        CHECK (api_protocol IN ('http-json', 'https-encrypted')),
    ADD COLUMN IF NOT EXISTS telemetry_fields JSONB NOT NULL DEFAULT '[]'::jsonb
        CHECK (jsonb_typeof(telemetry_fields) = 'array');
