# IoT services

Подробная установка зависимостей и локальный запуск на macOS —
[LOCAL_SETUP.md](LOCAL_SETUP.md).

Rule engine и примеры API правил описаны в [iot-core/RULES.md](iot-core/RULES.md).

На macOS нужен запущенный Docker Desktop. Drogon, OpenSSL и остальные C++
библиотеки устанавливаются внутри образов; на Mac отдельно их ставить не нужно.

## Запуск всех контейнеров

Сначала один раз создайте локальные TLS-сертификаты:

```bash
chmod +x scripts/generate-certs.sh
./scripts/generate-certs.sh
test -f .env || cp .env.example .env
openssl rand -hex 32
# Вставьте результат в TRAFFIC_KEY_HEX файла .env.
docker compose up --build
```

Для запуска в фоне: `docker compose up --build -d`.
Проверка состояния: `docker compose ps`. Просмотр логов: `docker compose logs -f`.

Compose настроен на TimescaleDB. При чистом запуске таблица
`device_telemetry` создаётся как hypertable по `received_at`, а представление
`telemetry_temperature_10m` агрегирует температуру по 10 минутам. Миграция
`iot-core/db/telemetry_context.sql` переводит существующую таблицу без удаления
данных в транзакции. Она ещё не проверена на настоящем TimescaleDB;
перед запуском на существующем volume сделайте `pg_dump` и проверьте восстановление.
`latest-pg16` не повышает major-версию PostgreSQL, но обновляет версию TimescaleDB.

После запуска можно проверить CRUD пользователей/устройств и шифрованную
передачу телеметрии командой `./build/api-tests/api_tests`. Сборка тестов описана
в разделе тестирования ниже; интеграционные тесты создают свои записи и удаляют
их в успешных сценариях. При аварийном завершении старых тестов данные могут
остаться; запускайте их только в отдельном тестовом окружении.

После запуска устройства отправляют телеметрию в адаптер:

```bash
curl -X POST http://127.0.0.1:8081/telemetry \
  -H 'Content-Type: application/json' \
  -d '{"device_id":1,"data":{"temperature":22.5}}'
```

Перед отправкой создайте пользователя и устройство через HTTPS API `iot-core`.
Сертификат выдан для имени `core-tls`, поэтому при локальном запросе укажите
это имя через `--resolve`:

```bash
curl --cacert certs/ca.crt --resolve core-tls:8443:127.0.0.1 \
  -X POST https://core-tls:8443/users \
  -H 'Content-Type: application/json' \
  -d '{"mail":"user@example.com","telegram_id":123456789}'

curl --cacert certs/ca.crt --resolve core-tls:8443:127.0.0.1 \
  -X POST https://core-tls:8443/devices \
  -H 'Content-Type: application/json' \
  -d '{"name":"esp32","user_id":1,"notifications_enabled":true}'
```

Arduino Nano V3.0 не имеет Wi-Fi. Промежуточный компьютер может читать
newline-delimited JSON через USB и отправлять его адаптеру. Пример находится в
[`examples/serial_to_http.py`](examples/serial_to_http.py); для него нужен только
`pyserial` (`python3 -m pip install pyserial`). Строка от
Arduino должна иметь вид `{"temperature":23.5,"humidity":48.2}`.

```bash
python3 examples/serial_to_http.py --port /dev/ttyUSB0 --device-id 1
```

Пример не хранит измерения при недоступности сервера. Физическое устройство
не тестировалось.

## Тестирование

Для нативной сборки тестов нужны CMake, компилятор C++20, Google Test, libcurl и OpenSSL.

```bash
cmake -S tests/api -B build/api-tests
cmake --build build/api-tests -j2
ctest --test-dir build/api-tests -L unit --output-on-failure
```

Интеграционные тесты требуют отдельного запущенного стека. Обязательно отключите
реальные рассылки через [tests/compose.local.yml](tests/compose.local.yml) до запуска.
Экспортируйте `TRAFFIC_KEY_HEX` с тем же значением, что в тестовом стеке; бинарник
не читает `.env` автоматически.

```bash
ctest --test-dir build/api-tests -L integration --output-on-failure
```

Адреса тестов можно переопределить через `IOT_TEST_CORE_URL`,
`IOT_TEST_ADAPTER_URL`, `IOT_TEST_CA_FILE`, `IOT_TEST_CORE_RESOLVE`.
Проверка сертификата остаётся включённой. API-тесты проверяют создание истории
уведомлений, но не подтверждают фактическую SMTP/Telegram-доставку.

Дополнительный тест настоящих SQL-запросов: [tests/postgres/](tests/postgres/).
Он требует Drogon и `IOT_TEST_PG_CONN`, создаёт собственную временную схему и
удаляет только её. Без этой переменной тест пропускается. Этот тест не проверяет
TimescaleDB и не заменяет проверку гипертаблицы.

## API телеметрии

- `GET /devices/{id}/telemetry?limit=100&offset=0&from=2024-01-01T00:00:00Z&to=2024-01-02T00:00:00Z`
- `GET /devices/{id}/telemetry/temperature?limit=100&from=2024-01-01T00:00:00Z&to=2024-01-02T00:00:00Z`

`from` включён, `to` исключён. Обе границы необязательны, формат — UTC RFC3339
(`Z`, допускаются 1–6 дробных цифр секунды). `limit`: 1–500 (по умолчанию 100),
`offset`: 0–100000. Агрегаты не поддерживают `offset`; диапазон применяется к
исходным измерениям до группировки, не к началу bucket. В ответе устройства
совместимое поле `telemetry` ограничено последними 100 измерениями текущего
владельца. Это не заменяет пользовательскую авторизацию.

## Текущее состояние аудита

Нативная сборка C++ проверена; Docker/TimescaleDB пока не проверены. Полный
список выполненных проверок и незакрытых требований — в [AUDIT_STATUS.md](AUDIT_STATUS.md).
По умолчанию порты опубликованы только на `127.0.0.1`: полноценная аутентификация
пользователей/устройств и защита от replay пока отсутствуют. Не публикуйте API
в недоверенную сеть. Созданные уведомления пока не являются подтверждением доставки.

## Как работает защита трафика

`http-adapter` сначала сериализует `device_id` и `data` и шифрует их классом
`Encoder` алгоритмом AES-256-GCM. В запрос передаётся только Base64-пакет из
случайного nonce, authentication tag и шифротекста. В `iot-core` класс `Decoder`
проверяет tag и только после этого расшифровывает данные. Подмена либо изменение
данных не пройдут проверку GCM.

Дополнительно адаптер пересылает данные только по `https://core-tls:8443`.
Контейнер `core-tls` является TLS-входом перед `iot-core`. Скрипт создаёт
локальный CA и сертификат для имени `core-tls`; libcurl проверяет и CA, и имя
сервера. Итого AES-GCM защищает payload, TLS защищает весь канал между
адаптером и HTTPS-входом `iot-core`.

Для production храните `TRAFFIC_KEY_HEX` в менеджере секретов, периодически
меняйте его и замените локальный CA и сертификат на сертификаты вашей PKI или
публичного центра сертификации. Приватные ключи не храните в репозитории.
