# IoT services

Подробная установка зависимостей и локальный запуск на macOS —
[LOCAL_SETUP.md](LOCAL_SETUP.md).

Rule engine и примеры API правил описаны в [iot-core/RULES.md](iot-core/RULES.md).

На macOS нужен запущенный Docker Desktop. Drogon, OpenSSL и остальные C++
библиотеки устанавливаются внутри образов; на Mac отдельно их ставить не нужно.

## Структура проекта

| Папка | Содержимое |
| --- | --- |
| `front/` | Vue-интерфейс IoT Studio и сборка Nginx |
| `iot-core/` | C++ API, авторизация, устройства, телеметрия, правила и уведомления |
| `http-adapter/` | Приём телеметрии и передача в Core по HTTPS с AES-GCM |
| `common/crypto/` | Общие классы шифрования и расшифровки |
| `iot-core/db/` | Схемы и миграции PostgreSQL/TimescaleDB |
| `nginx/`, `scripts/`, `certs/` | HTTPS-вход, выпуск и локальное хранение сертификатов |
| `postman/` | Коллекции запросов API |
| `tests/` | Сквозные и модульные C++-тесты, локальные заглушки и отдельный стенд |

В `main` объединены ветки `front`, `front2`, `postman` и `time-serial-data`.
История всех веток сохранена. REST API `/api/v1` работает с той же авторизацией,
что и интерфейс. Старые пути API остаются совместимыми с интерфейсом и коллекциями.

Основная база использует TimescaleDB поверх PostgreSQL 16. Миграция переводит
существующую `device_telemetry` в hypertable, сохраняя записи и их ID.
Представление `device_temperature_ts_10m` показывает среднюю температуру за 10 минут.
Локальное представление `telemetry_temperature_10m` также группирует данные по
владельцу и содержит минимум, максимум и число измерений. База правил остаётся
на PostgreSQL 16. Миграции описаны в [iot-core/README.md](iot-core/README.md#сборка-сервиса).
Перед миграцией существующего volume сделайте `pg_dump` и проверьте
восстановление резервной копии.

## Запуск всех контейнеров

Сначала один раз создайте локальные TLS-сертификаты:

```bash
chmod +x scripts/generate-certs.sh
./scripts/generate-certs.sh
# Сохраните существующие настройки, если .env уже есть.
test -f .env || cp .env.example .env
openssl rand -hex 32
# Для нового окружения вставьте результат в TRAFFIC_KEY_HEX файла .env.
openssl rand -hex 32
# Вставьте отдельный результат в IOT_PASSWORD_PEPPER_HEX, если он ещё не задан.
docker compose up --build
```

Для запуска в фоне: `docker compose up --build -d`.
Проверка состояния: `docker compose ps`. Просмотр логов: `docker compose logs -f`.

Веб-интерфейс IoT Studio доступен на https://localhost:8443/app/.
В нём можно подтвердить регистрацию через Telegram-бота, задать пароль,
войти по почте и паролю, добавить устройство и смотреть телеметрию.
Для регистрации задайте `IOT_TELEGRAM_BOT_TOKEN` в `.env`; пароли защищены
Argon2id с уникальной солью и отдельным секретом `IOT_PASSWORD_PEPPER_HEX`.
Для браузера нужен доверенный локальный CA. Настройка сертификата и запуск
Vue в режиме разработки описаны в [front/README.md](front/README.md).
По умолчанию HTTPS опубликован на `127.0.0.1`. Для доступа из LAN укажите IP
хоста в `IOT_BIND_ADDRESS` и добавьте его в сертификат. Устройства отправляют
JSON на `https://<IP>:8443/ingest/telemetry` с device bearer, а порт HTTP 8081
доступен только на loopback. [Настройка TLS для LAN](LOCAL_SETUP.md#4-подготовить-https-сертификаты).
Для рабочего запуска задайте отдельные `IOT_CORE_DB_PASSWORD` и
`IOT_RULES_DB_PASSWORD`. [Настройка и ротация паролей БД](LOCAL_SETUP.md#5-собрать-и-запустить-все-сервисы).

Для интеграционной проверки регистрации, устройств и телеметрии используйте
[локальный стенд с заглушкой Telegram и Mailpit](LOCAL_SETUP.md#8-проверить-тестами-без-реальных-рассылок).

Сначала войдите и создайте устройство через HTTPS API. `POST /devices`
возвращает обычный JSON устройства и `device_token` один раз: ровно 64 символа
`[0-9a-f]`. Сохраните его для этого устройства. `GET /devices`,
`GET /devices/{id}` и `PUT /devices/{id}` возвращают только boolean
`credentials_configured`, без секрета. Владелец с пользовательским bearer token
может вызвать `POST /devices/{id}/credentials` для ротации (`200`,
`{device_id, device_token}` один раз) или `DELETE` того же пути для отзыва (`204`).
Без действующей пользовательской сессии эти операции дают `401`, для чужого
или отсутствующего устройства — `404`. Они также доступны под `/api/v1`.
После миграции [device_credentials.sql](iot-core/db/device_credentials.sql)
старые устройства и история сохраняются, но их `credentials_configured=false`:
владельцу нужно выпустить токен перед новой отправкой.

После запуска устройства отправляют телеметрию в локальный адаптер. В Bash
введите секрет скрыто; команда с его значением не попадёт в shell history:

```bash
set +x
read -r -s -p 'Device token: ' IOT_DEVICE_TOKEN
printf '\n'
export IOT_DEVICE_TOKEN
curl -X POST http://127.0.0.1:8081/telemetry \
  -H "Authorization: Bearer $IOT_DEVICE_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"device_id":1,"data":{"temperature":22.5}}'
```

Перед отправкой [зарегистрируйте пользователя, войдите и создайте устройство через HTTPS API](iot-core/README.md#вход-и-доступ-к-api).
API пользователей, устройств, правил и уведомлений требует
`Authorization: Bearer <user_token>`, включая маршруты `/api/v1`.
User token управляет ресурсами и читает историю; `IOT_DEVICE_TOKEN` разрешает
только ingress конкретного устройства. `TRAFFIC_KEY_HEX` — отдельный общий
ключ AES-256-GCM для адаптера/Core, не bearer token. Пользовательский токен
и traffic key не подставляют в заголовок телеметрии.
При настройке устройства `api_protocol` выбирает `http-json` или `https-encrypted`,
а `telemetry_fields` задаёт имена, типы, единицы и обязательность полей.
Неверная телеметрия отклоняется до сохранения и проверки правил; пустая схема
принимает любой JSON-объект. Подробности — в
[схеме полей устройства](iot-core/README.md#схема-полей-устройства).

Arduino Nano V3.0 может передавать JSON через USB. Программа
[`serial_to_http`](examples/serial_to_http.cpp) читает по одному объекту на
строку и отправляет его адаптеру с `IOT_DEVICE_TOKEN` из окружения.
Для сборки нужны CMake, компилятор C++20 и nlohmann_json. Linux и macOS
используют libcurl, Windows использует WinHTTP.

```bash
cmake -S examples -B build/serial-bridge
cmake --build build/serial-bridge
build/serial-bridge/serial_to_http --port /dev/ttyUSB0 --device-id 1
unset IOT_DEVICE_TOKEN
```

Перед запуском экспортируйте токен через скрытый ввод, как в примере выше.
Формат строки от датчика — `{"temperature":23.5,"humidity":48.2}`. При сбое
доставки программа сообщает об ошибке и продолжает читать порт.
[Настройка USB-порта и Windows](LOCAL_SETUP.md#usb-мост).

## Тестирование

Для нативной сборки тестов нужны CMake, компилятор C++20, Google Test, libcurl,
OpenSSL, nlohmann_json и поддержка потоков.

```bash
cmake -S tests/api -B build/api-tests
cmake --build build/api-tests --target unit_tests -j2
ctest --test-dir build/api-tests -L '^unit$' --output-on-failure
```

`unit_tests` имеет метку `unit` и работает без стека; `api_tests` имеет метку
`integration`. Интеграционные тесты требуют отдельного запущенного стека.
Используйте [tests/compose.local.yml](tests/compose.local.yml) с заглушкой Telegram
и Mailpit по [инструкции стенда](LOCAL_SETUP.md#8-проверить-тестами-без-реальных-рассылок).
Экспортируйте `TRAFFIC_KEY_HEX` с тем же значением, что в тестовом стеке; бинарник
не читает `.env` автоматически.

```bash
cmake --build build/api-tests --target api_tests -j2
IOT_TEST_CORE_URL=https://core-tls:18443 \
IOT_TEST_CORE_RESOLVE=core-tls:18443:127.0.0.1 \
IOT_TEST_ADAPTER_URL=http://127.0.0.1:18081 \
IOT_TEST_TELEGRAM_URL=http://127.0.0.1:18085 \
ctest --test-dir build/api-tests -L '^integration$' --output-on-failure
```

Адреса тестов можно переопределить через `IOT_TEST_CORE_URL`,
`IOT_TEST_ADAPTER_URL`, `IOT_TEST_CA_FILE`, `IOT_TEST_CORE_RESOLVE`,
`IOT_TEST_TELEGRAM_URL`.
Проверка сертификата остаётся включённой. `IOT_TEST_DELIVERY=1` включает
проверку доставки через локальную заглушку Telegram и Mailpit.
Запускайте их только в отдельном тестовом окружении: при аварийном завершении
созданные записи могут остаться.

Дополнительный тест настоящих SQL-запросов: [tests/postgres/](tests/postgres/).
Он требует Drogon и `IOT_TEST_PG_CONN`, создаёт собственную временную схему и
удаляет только её. Без этой переменной тест пропускается. Этот тест не проверяет
TimescaleDB и не заменяет проверку гипертаблицы.
Миграция существующей таблицы, сохранность данных, агрегаты и планы выполнения
проверяются отдельным [SQL-сценарием](tests/postgres/timescale_migration.sql).

## API телеметрии

Чтение истории требует Bearer-токен владельца устройства.

- `GET /devices/{id}/telemetry?limit=100&offset=0&from=2024-01-01T00:00:00Z&to=2024-01-02T00:00:00Z`
- `GET /devices/{id}/telemetry/temperature?limit=100&from=2024-01-01T00:00:00Z&to=2024-01-02T00:00:00Z`

`from` включён, `to` исключён. Обе границы необязательны, формат — UTC RFC3339
(`Z`, допускаются 1–6 дробных цифр секунды). `limit`: 1–500 (по умолчанию 100),
`offset`: 0–100000. Агрегаты не поддерживают `offset`; диапазон применяется к
исходным измерениям до группировки, не к началу bucket. В ответе устройства
совместимое поле `telemetry` ограничено последними 100 измерениями текущего
владельца. Это не заменяет пользовательскую авторизацию.

## Состояние проверки и ограничения

Результаты согласования main приведены в [MERGE_NOTES.md](MERGE_NOTES.md).
Текущая контрольная точка разработки и незакрытые задачи —
[DEVELOPMENT_STATUS.md](DEVELOPMENT_STATUS.md).
Приём телеметрии требует отдельный bearer token конкретного устройства.
Core сохраняет SHA256 принятого GCM-пакета
в `telemetry_replay_receipts` атомарно с измерением; повтор того же пакета даёт `409`.
Таблица receipts не очищается при удалении телеметрии или устройства и не имеет TTL:
без подписанного срока действия старый пакет нельзя безопасно «забыть».
Повторный JSON-запрос к адаптеру шифруется новым nonce и считается новым измерением;
device bearer обязателен и для такого запроса. Replay-защита не обеспечивает
идемпотентность JSON-запросов и не заменяет клиентский idempotency key.
После ротации или отзыва старый токен отклоняется; `409` описывает повтор
принятого пакета при действующем credential. Неверный или отозванный токен
даёт `401`, отсутствующее устройство с владельцем — `404`.
По умолчанию порты API опубликованы только на `127.0.0.1`.
Созданные уведомления являются историей срабатываний, а не подтверждением доставки.
Результат доставки каждого канала виден в `deliveries`; [описание очереди](iot-core/RULES.md).

Дополнительные SQL/SMTP-проверки очереди: [tests/outbox/README.md](tests/outbox/README.md).
Для сквозной проверки доставки в API-наборе задайте `IOT_TEST_DELIVERY=1` и
`IOT_TEST_MAILPIT_URL` локального тестового Mailpit; в тестовом Compose эти переменные
уже заданы. При обычном запуске API-тестов без флага проверяется история, не доставка.

## Как работает защита трафика

`http-adapter` берёт device token из `Authorization: Bearer`, сериализует
`{device_id, data, device_token}` и шифрует этот JSON классом
`Encoder` алгоритмом AES-256-GCM. В запрос передаётся только Base64-пакет из
случайного nonce, authentication tag и шифротекста. В `iot-core` класс `Decoder`
проверяет tag и выдаёт расшифрованные данные только после успешной проверки.
Подмена либо изменение данных не пройдут проверку GCM. Для прямого
`POST /api/v1/telemetry` (совместимый путь `/telemetry/encrypted`) отправляйте
`{"payload":"<Base64-пакет>"}`; `device_token` должен быть внутри шифруемого JSON.
Заголовок пользовательской сессии или внешнее поле `device_token` его не заменяют.
Core проверяет credential до сохранения, а receipt и измерение фиксирует атомарно.

Ключ проверяется при создании `Encoder`/`Decoder`: ровно 64 hex-символа (32 байта).
Декодер отклоняет некорректный и неканонический Base64 и пакеты короче 28 байт
(12 байт nonce и 16 байт tag). Ошибки OpenSSL проверяются, а расшифрованный
текст возвращается вызывающему коду только после успешной проверки tag.

Дополнительно адаптер пересылает данные только по `https://core-tls:8443`.
Контейнер `core-tls` является TLS-входом перед `iot-core`. Скрипт создаёт
локальный CA и сертификат для имени `core-tls`; libcurl проверяет и CA, и имя
сервера. Итого AES-GCM защищает payload, TLS защищает весь канал между
адаптером и HTTPS-входом `iot-core`.

Для production храните `TRAFFIC_KEY_HEX` в менеджере секретов, периодически
меняйте его и замените локальный CA и сертификат на сертификаты вашей PKI или
публичного центра сертификации. Приватные ключи не храните в репозитории.
