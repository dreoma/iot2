# Persistent notification delivery tests

Requires CMake, C++20, Drogon with PostgreSQL, Google Test and libcurl.

```sh
cmake -S tests/outbox -B build/outbox-tests
cmake --build build/outbox-tests -j2
IOT_TEST_PG_CONN='host=127.0.0.1 dbname=iot_test user=iot_test' \
  ./build/outbox-tests/outbox_tests
```

Use a dedicated test database. Each fixture creates its own schema and drops only
that schema. Without IOT_TEST_PG_CONN the DB tests are skipped, not verified.

Coverage: atomic history/outbox insertion and rollback, deduplication, per-channel
statuses, bounded retries/backoff, permanent failures, expired/exhausted leases,
concurrent workers, cancellation on owner/settings changes, safe legacy migration
and service restart without a producer wakeup. Ordinary PostgreSQL suffices;
these tests do not prove TimescaleDB or container restart behaviour.

SMTP tests use two localhost error servers (421/550) and optional Mailpit:

```sh
IOT_TEST_SMTP_URL=smtp://127.0.0.1:21025 \
IOT_TEST_MAILPIT_URL=http://127.0.0.1:28025 \
  ./build/outbox-tests/notification_transport_tests
```

The Mailpit test requires both localhost URLs and sends only to example.invalid.
It checks the decoded UTF-8 text, HTML and subject via Mailpit's API. Without URLs
that test is skipped. Do not point tests at a real SMTP service or enable Mailpit
relay/forwarding. Error-server tests need permission to bind ephemeral loopback ports.
