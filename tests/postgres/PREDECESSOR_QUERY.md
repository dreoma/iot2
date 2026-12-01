# Why retain telemetry_owner_idx

Rule transitions need the last accepted measurement, not the transaction's start
timestamp. TelemetryRepository now uses a per-device transaction advisory lock,
READ COMMITTED and a new statement snapshot after waiting. Predecessors are ordered
by sequence id; received_at is assigned with clock_timestamp() when inserted.
The success callback runs only after a successful COMMIT.

The existing time index `(device_id, received_at DESC)` and TimescaleDB's default
time index do not satisfy `(device_id, user_id, id DESC)`. The original main already
had telemetry_owner_idx; the integration had incorrectly removed its creation.
The same original name/definition is now restored idempotently, not duplicated.

A real PostgreSQL 18 run used 25,000 records of one device followed by 250,000
records of another. EXPLAIN (ANALYZE, BUFFERS) for the exact predecessor query showed:

| Plan | Rows rejected | Buffers | Execution time |
| --- | ---: | ---: | ---: |
| Backward primary-key scan | 250,000 | 3,045 hits | 17.791 ms |
| telemetry_owner_idx scan | 0 | 4 hits + 3 reads | 0.066 ms |

The [TimescaleDB migration fixture](timescale_migration.sql) also checks the
query on a two-chunk hypertable. On TimescaleDB 2.32.1 the predecessor query
used a merge append over per-chunk owner indexes. The time-bounded aggregate
scanned only the chunk in range. The migration may block while building the
index, so verify backup recovery and run it in staging before upgrading a
production volume.

Reproduce on an isolated test database with
[predecessor_benchmark.sql](predecessor_benchmark.sql). It creates 275,000 temporary
test rows in a private transactional schema, prints both plans and rolls everything
back. It does not modify existing application tables or indexes.
