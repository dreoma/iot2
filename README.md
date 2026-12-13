# iot-platform

Платформа принимает показания IoT-устройств, хранит их в TimescaleDB и показывает историю в веб-интерфейсе. При срабатывании правил она отправляет уведомления в Telegram и на почту владельца устройства.

- [Быстрый запуск](#быстрый-запуск)
- [Первое измерение](#первое-измерение)
- [Уведомления и Gmail](#уведомления-и-gmail)
- [Структура проекта](#структура-проекта)
- [API](#api)
- [Разработка и тесты](#разработка-и-тесты)
- [Эксплуатация](#эксплуатация)

## Быстрый запуск

Нужны Docker с Compose v2, поддерживающим `!override` для тестового стенда, OpenSSL и POSIX shell. На macOS и Windows для контейнеров можно использовать Docker Desktop. Node.js и зависимости C++ для обычного запуска устанавливаются внутри образов.

Из корня репозитория подготовьте настройки и сертификаты.

```bash
test -f .env || cp .env.example .env
sh scripts/generate-certs.sh
```

Заполните `.env` по [шаблону](.env.example). Для каждого нового секрета используйте отдельный результат `openssl rand -hex 32`. При переносе существующей базы сохраните прежний перец паролей.

| Переменная | Назначение |
| --- | --- |
| `TRAFFIC_KEY_HEX` | Общий ключ AES-256-GCM для ядра и адаптера, 64 hex-символа |
| `IOT_PASSWORD_PEPPER_HEX` | Отдельный секрет для хеширования паролей, 64 hex-символа |
| `IOT_CORE_DB_PASSWORD`, `IOT_RULES_DB_PASSWORD` | Разные пароли для двух баз. Задайте их до первого запуска рабочего окружения |
| `IOT_TELEGRAM_BOT_TOKEN` | Токен бота от BotFather для новых регистраций и уведомлений |
| `IOT_SMTP_*` | Почтовый сервер и данные отправителя. По умолчанию используется Mailpit |
| `IOT_BIND_ADDRESS` | Адрес публикации HTTPS. По умолчанию `127.0.0.1` |

```bash
docker compose up --build -d
docker compose ps -a
curl --noproxy '*' --cacert certs/ca.crt https://localhost:8443/health
```

`db-migrate` должен завершиться с кодом 0. Он применяет SQL-миграции перед стартом ядра. Запрос к `/health` должен вернуть `{"status":"ok"}`.

| Сервис | Адрес по умолчанию |
| --- | --- |
| Веб-интерфейс | [https://localhost:8443/app/](https://localhost:8443/app/) |
| REST API через Nginx | `https://localhost:8443/api/v1` |
| Локальный HTTP-адаптер | `http://127.0.0.1:8081/telemetry` |
| Просмотр тестовой почты | [http://localhost:8025/](http://localhost:8025/) |

Чтобы браузер доверял HTTPS, добавьте публичный `certs/ca.crt` в доверенные центры сертификации. Файлы `.env` и приватные ключи `certs/*.key` хранятся локально.

### Доступ из локальной сети

Подставьте IPv4-адрес компьютера с Docker, например `192.168.1.10`. При первом выпуске задайте `LAN_IP` перед командой генерации, а для уже созданного CA обновите серверный сертификат.

```bash
LAN_IP=192.168.1.10 sh scripts/generate-certs.sh --renew-server
```

Укажите этот же IP в `IOT_BIND_ADDRESS`, разрешите доступ к порту 8443 для нужных клиентов и пересоздайте `core-tls` командой `docker compose up -d --force-recreate core-tls`. На клиенте установите публичный `ca.crt`. Открывайте `https://192.168.1.10:8443/app/`, а устройства направляйте на `https://192.168.1.10:8443/ingest/telemetry`. Порт 8081 предназначен для локального подключения и остаётся привязан к loopback.

## Первое измерение

1. Откройте веб-интерфейс. Зарегистрируйтесь по email, нажмите «Старт» в личном чате с ботом и задайте пароль от 15 символов. Затем войдите по email и паролю.
2. Добавьте устройство с протоколом **HTTP / JSON**. В схеме полей можно задать числовое поле `temperature` с единицей `°C`. Схема поддерживает до 32 полей типов `number`, `string`, `boolean` и `object`. Пустая схема принимает произвольный JSON-объект.
3. Сохраните ID устройства и токен. Токен показывается один раз. Вкладка «Подключение и поля» содержит пример запроса и позволяет выпустить новый токен или отозвать действующий.
4. Отправьте показание в локальный адаптер. Замените `1` на ID своего устройства, а токен введите по запросу Bash.

```bash
read -r -s -p 'Токен устройства: ' IOT_DEVICE_TOKEN
printf '\n'
curl -fsS http://127.0.0.1:8081/telemetry \
  -H "Authorization: Bearer $IOT_DEVICE_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"device_id":1,"data":{"temperature":22.5}}'
unset IOT_DEVICE_TOKEN
```

Ответ `201` означает, что измерение сохранено. Откройте «Устройства → ваше устройство → Мониторинг». График доступен после первого числового показания, а при нескольких полях можно выбрать показатель. Таблица измерений раскрывается по нажатию. Сайт обновляет данные каждые 15 секунд.

### Датчик через USB

[Мост serial_to_http](examples/serial_to_http.cpp) читает с последовательного порта по одному JSON-объекту на строку, например `{"temperature":23.5,"humidity":48.2}`. Для сборки нужны CMake, компилятор C++17 и nlohmann_json. Если у вас только заголовки nlohmann_json, добавьте к команде настройки `-DNLOHMANN_JSON_INCLUDE_DIR=<папка с nlohmann/json.hpp>`. Linux и macOS используют libcurl, Windows использует WinHTTP. Перед запуском закройте монитор порта Arduino IDE.

```bash
cmake -S examples -B build/serial-bridge
cmake --build build/serial-bridge
read -r -s -p 'Токен устройства: ' IOT_DEVICE_TOKEN
printf '\n'
export IOT_DEVICE_TOKEN
build/serial-bridge/serial_to_http --port /dev/ttyUSB0 --device-id 1
unset IOT_DEVICE_TOKEN
```

На macOS укажите порт вида `/dev/cu.usbserial-*`, на Windows — `COM7` и собранный `serial_to_http.exe`. По умолчанию мост использует 9600 бод и локальный адаптер на порту 8081. Другие значения задаются аргументами `--baud` и `--url`.

## Уведомления и Gmail

Если устройство с включёнными уведомлениями не отправляет телеметрию 10 минут, платформа автоматически предупреждает владельца через настроенные каналы. Для нового устройства отсчёт начинается с момента создания. За один период простоя отправляется одно предупреждение в каждый канал. После следующего измерения начинается новый отсчёт.

На вкладке «Правила» создайте для устройства условие `temperature > 30` и оставьте уведомления устройства включёнными. Отправьте сначала `22.5`, затем `35`. По умолчанию уведомление создаётся при входе в условие. Если задать интервал, например 5 минут, новое показание выше порога создаст повторное предупреждение после истечения интервала.

Telegram использует аккаунт, подтверждённый при регистрации. Email отправляется на адрес владельца устройства. В стандартной конфигурации письма видны в локальном Mailpit. Для отключения почтового канала задайте `IOT_SMTP_URL=`.

Для Gmail включите двухэтапную аутентификацию для аккаунта отправителя и создайте [пароль приложения Google](https://myaccount.google.com/apppasswords). Впишите пароль приложения в `.env` без пробелов. Оба адреса в примере замените адресом Gmail отправителя.

```dotenv
IOT_SMTP_URL=smtps://smtp.gmail.com:465
IOT_SMTP_USER=sender@gmail.com
IOT_SMTP_PASSWORD=пароль_приложения
IOT_SMTP_FROM=sender@gmail.com
```

```bash
docker compose up -d --force-recreate iot-core
```

Проверьте новое срабатывание правила. Запись в истории подтверждает срабатывание, а результат отправки по каждому каналу доступен в поле `deliveries` API. Состояния доставки и повторные попытки описаны в [справке по правилам](iot-core/RULES.md).

## Структура проекта

```mermaid
flowchart LR
    Browser["Браузер"] -->|HTTPS| Nginx
    Sensor["Датчик"] -->|"HTTP / JSON, локально"| Adapter["HTTP-адаптер"]
    Sensor -->|"HTTPS / ingest из LAN"| Nginx
    Nginx -->|ingest| Adapter
    Adapter -->|HTTPS / AES-GCM| Nginx
    Nginx --> Vue["Vue"]
    Nginx --> Core["iot-core"]
    Core --> TimescaleDB["TimescaleDB: пользователи, устройства, показания"]
    Core --> PostgreSQL["PostgreSQL: правила и доставка"]
    Core --> Channels["Telegram и SMTP"]
```

| Путь | Назначение |
| --- | --- |
| [`front/`](front/) | Vue и Vite. Вход и регистрация, устройство, график и правила. Docker-образ собирает статику для Nginx |
| [`iot-core/src/`](iot-core/src/) | C++20 и Drogon. `routes/` содержит HTTP API, `services/` — авторизацию и фоновые задачи, `repositories/` — SQL, `notifications/` — Telegram и SMTP |
| [`iot-core/db/`](iot-core/db/) | Схемы и миграции. Основная БД `iot_core` использует TimescaleDB на PostgreSQL 16, БД `iot_rules` работает на PostgreSQL 16 |
| [`http-adapter/`](http-adapter/) и [`common/crypto/`](common/crypto/) | Приём JSON, шифрование AES-256-GCM и проверка пакетов |
| [`nginx/`](nginx/), [`scripts/`](scripts/), [`certs/`](certs/) | TLS-прокси, генерация и локальное хранение сертификатов |
| [`examples/`](examples/) | Мост для передачи показаний с USB-порта |
| [`postman/`](postman/) и [`tests/`](tests/) | Коллекции API, модульные и интеграционные тесты, тестовый Compose |

Core сохраняет показание и задание проверки правил в одной транзакции. История событий и очередь доставки хранятся в базе правил. Фоновая отправка может продолжиться после перезапуска, а состояние SMTP и Telegram учитывается отдельно.

## API

Основной префикс — `/api/v1`. Совместимые пути без префикса продолжают работать, ими пользуется веб-интерфейс. Основные списки в версионированном API используют `page` и `limit` и возвращают `data` и `meta`. Ошибки имеют вид `{"error":{"code":"...","message":"...","status":400}}`.

| Действие | Маршрут относительно `/api/v1` | Авторизация |
| --- | --- | --- |
| Начать регистрацию, проверить Telegram, сохранить пароль | `POST /auth/register/start`, `GET /auth/register/status`, `POST /users` | После первого шага нужен регистрационный токен. Ссылка действует 10 минут |
| Вход, выход, смена пароля | `POST /auth/login`, `POST /auth/logout`, `PUT /auth/password` | Вход принимает `mail` и `password`. Для выхода и смены пароля нужна сессия |
| Профиль пользователя | `GET /users`, `GET /users/{id}`, `PUT /users/{id}`, `DELETE /users/{id}` | Пользовательский Bearer-токен |
| Устройства и их настройки | `GET /devices`, `POST /devices`, `GET /devices/{id}`, `PUT /devices/{id}`, `DELETE /devices/{id}` | Пользовательский Bearer-токен |
| Выпуск или отзыв токена устройства | `POST /devices/{id}/credentials`, `DELETE /devices/{id}/credentials` | Пользовательский Bearer-токен владельца |
| История и средняя температура за 10 минут | `GET /devices/{id}/telemetry`, `GET /devices/{id}/telemetry/temperature` | Пользовательский Bearer-токен владельца |
| Правила и история уведомлений | `GET /devices/{id}/rules`, `POST /rules`, `PUT /rules/{id}`, `DELETE /rules/{id}`, `GET /users/{id}/notifications` | Пользовательский Bearer-токен |
| Прямой приём шифрованных измерений | `POST /telemetry` | Токен устройства внутри шифрованного пакета |

При регистрации передайте `mail` в запросе на старт, откройте полученную ссылку `telegram_url` и нажмите «Старт». Проверяйте статус с `Authorization: Bearer <registration_token>`. Как только `telegram_confirmed` станет `true`, отправьте `{"password":"..."}` на `POST /users` с тем же токеном.

Пользовательская сессия действует 24 часа. Токен сессии управляет ресурсами пользователя, а токен устройства разрешает отправку показаний одного устройства. Устройство получает токен при создании или ротации. Ротация или отзыв сразу прекращает действие прежнего токена.

Для истории укажите `limit` от 1 до 500, `offset` от 0 до 100000 и при необходимости границы времени в UTC RFC3339 с `Z`. `from` включается, `to` исключается. Маршрут агрегатов поддерживает те же временные границы и `limit`, без `offset`. Встроенное поле `telemetry` в ответе устройства содержит до 100 последних измерений.

При прямой отправке зашифруйте JSON `{device_id, data, device_token}` ключом `TRAFFIC_KEY_HEX`. Пакет состоит из 12 байт nonce, 16 байт authentication tag и шифротекста. Передайте его в Base64 как `{"payload":"..."}`. Совместимый путь — `POST /telemetry/encrypted`. Повтор принятого GCM-пакета с действующим токеном даёт `409`. Адаптер создаёт новый nonce для каждого запроса, поэтому повтор того же JSON может записать ещё одно измерение. Если ответ содержит `rule_evaluation_pending:true`, ядро уже сохранило измерение и продолжит проверку правил в фоне.

Для ручных проверок импортируйте [общую коллекцию Postman](postman/iot2.postman_collection.json) или [коллекцию уведомлений](postman/notifications.postman_collection.json). Во второй задайте локальные значения `notify_mail` и `notify_password`, затем выполняйте запросы по порядку. Коллекции сохраняют токены из ответов. Добавьте `certs/ca.crt` в клиентские доверенные CA и используйте имя или IP из сертификата.

## Разработка и тесты

### Фронтенд

С запущенным API и установленным Node.js 22.12+ в ветке 22 или Node.js 24+ выполните:

```bash
npm ci --prefix front
npm run dev --prefix front
```

Vite по умолчанию доступен на `http://127.0.0.1:5173/app/` и проксирует API через HTTPS с проверкой `certs/ca.crt`. Адрес API меняется через `IOT_DEV_CORE_URL`. Для проверки production-сборки используйте `npm run build --prefix front`.

### Нативная сборка C++

Для ядра и адаптера нужны CMake, компилятор C++20, Drogon, libcurl и OpenSSL. Для ядра также нужны PostgreSQL-поддержка в Drogon, TgBot, Boost, libsodium и pkg-config. При необходимости передайте путь к зависимостям через `CMAKE_PREFIX_PATH`.

```bash
cmake -S iot-core -B build/core
cmake --build build/core
cmake -S http-adapter -B build/adapter
cmake --build build/adapter
```

При нативном запуске укажите ядру `IOT_CONFIG_FILE` с настройками двух БД и передайте переменные окружения из `.env`. Новую базу подготовьте через [`init.sql`](iot-core/db/init.sql) для `iot_core` и [`rules.sql`](iot-core/db/rules.sql) для `iot_rules`. Затем выполните миграции в порядке сервиса `db-migrate` из [Compose](docker-compose.yml). Для основной БД требуется TimescaleDB с `shared_preload_libraries=timescaledb`. В штатном Docker-развёртывании эти шаги выполняются автоматически.

Для нативного адаптера задайте `ADAPTER_CONFIG_FILE` с локальным адресом прослушивания, `CORE_URL` с адресом HTTPS-прокси ядра, `CORE_CA_FILE` с путём к доверенному CA и тот же `TRAFFIC_KEY_HEX`, что у ядра.

### Тестирование

Модульные тесты запускаются без сервисов. Для сборки тестов API нужны CMake, C++20, Google Test, libcurl, OpenSSL и nlohmann_json.

```bash
cmake -S tests/api -B build/api-tests
cmake --build build/api-tests --target unit_tests
ctest --test-dir build/api-tests -L '^unit$' --output-on-failure
```

Для сквозной проверки используйте [тестовый Compose](tests/compose.local.yml) в отдельном окружении с тестовым `.env`. Он направляет Telegram в заглушку, почту — в Mailpit. Оставьте `IOT_SMTP_USER` и `IOT_SMTP_PASSWORD` пустыми в тестовом `.env`.

```bash
docker compose -p iot2-test -f docker-compose.yml -f tests/compose.local.yml up --build -d --wait
docker compose -p iot2-test -f docker-compose.yml -f tests/compose.local.yml --profile test run --build --rm --no-deps api-tests
docker compose -p iot2-test -f docker-compose.yml -f tests/compose.local.yml down
```

Тестовый HTTPS доступен на 18443, адаптер на 18081, Mailpit на 18025, заглушка Telegram на 18085. Проверки доставки включены в тестовой конфигурации. Для отдельной проверки восстановления после перезапуска соберите `integration` из [`tests/`](tests/) с `-DIOT_BUILD_TEST_FIXTURES=OFF` и запустите в работающем тестовом стеке с `COMPOSE_PROJECT_NAME=iot2-test CHECK_EMAIL=1 CHECK_RESTART=1`. Этот сценарий перезапускает сервисы тестового проекта.

Наборы [`tests/postgres`](tests/postgres/), [`tests/rule_evaluation`](tests/rule_evaluation/) и [`tests/outbox`](tests/outbox/) собираются как отдельные CMake-проекты. Проверкам БД нужен `IOT_TEST_PG_CONN` отдельной базы, иначе они пропускаются. Пример для очереди доставки:

```bash
cmake -S tests/outbox -B build/outbox-tests
cmake --build build/outbox-tests
IOT_TEST_PG_CONN='host=127.0.0.1 dbname=iot_test user=iot_test' \
  ctest --test-dir build/outbox-tests -R '^outbox_tests$' --output-on-failure
```

Для SMTP-проверки запустите `notification_transport_tests` из той же сборки, указав `IOT_TEST_SMTP_URL` и `IOT_TEST_MAILPIT_URL` изолированного локального Mailpit. Отдельно доступны [проверка миграции TimescaleDB](tests/postgres/timescale_migration.sql), [обоснование индекса предшествующего измерения](tests/postgres/PREDECESSOR_QUERY.md) и [регрессионный тест Nginx и TLS](tests/TLS_DIAGNOSTICS.md).

## Эксплуатация

```bash
docker compose ps -a
docker compose logs --tail=100 iot-core http-adapter core-tls
docker compose up --build -d
```

`docker compose stop` останавливает сервисы, а `docker compose down` удаляет контейнеры и сеть, сохраняя тома. Флаг `-v` удаляет и тома баз. Перед миграцией или обновлением существующего окружения сделайте резервные копии обеих БД и проверьте восстановление. Сохраните перец паролей отдельно от дампов. Смена паролей БД в уже инициализированных томах требует сначала изменить пароли ролей в PostgreSQL, затем обновить `.env` и пересоздать сервисы.

| Симптом | Что проверить |
| --- | --- |
| Ядро не запускается | `db-migrate` завершился с кодом 0, параметры БД совпадают с паролями ролей, ключи имеют по 64 hex-символа |
| Браузер или адаптер отклоняет сертификат | Клиент доверяет `ca.crt`, а имя или IP находится в SAN. Старые CA проверяйте по [инструкции TLS](tests/TLS_DIAGNOSTICS.md#certificate-correction) |
| Нельзя начать регистрацию | У бота задан корректный `IOT_TELEGRAM_BOT_TOKEN`, ядро может связаться с Telegram |
| Телеметрия возвращает `400` или `401` | Для `400` проверьте JSON и схему полей. Для `401` проверьте токен именно этого устройства. Старым устройствам после миграции нужно выпустить токен |
| Правило сработало, письма нет | Проверьте Mailpit или настройки внешнего SMTP, затем `deliveries` в истории уведомлений и логи ядра |
| Nginx отвечает `502` | Проверьте состояние и логи ядра. После смены IP контейнера Nginx обновляет адрес через Docker DNS |

### Пароли для существующих пользователей

Для пользователей, созданных до внедрения паролей, оператор может установить пароль в записи с `password_hash IS NULL`. Введите пароль от 15 символов и получите хеш через ядро, чтобы использовался перец текущего окружения.

```bash
read -r -s -p 'Новый пароль: ' IOT_EXISTING_PASSWORD
printf '\n'
printf '%s\n' "$IOT_EXISTING_PASSWORD" | docker compose exec -T iot-core ./iot-core --hash-password
unset IOT_EXISTING_PASSWORD
```

В сеансе `docker compose exec db psql -U iot_user -d iot_core` укажите ID и полученный хеш.

```sql
\prompt 'User ID: ' target_user_id
\prompt 'Password hash: ' target_hash
UPDATE users SET password_hash = :'target_hash'
WHERE id = :'target_user_id'::bigint AND password_hash IS NULL;
```

`UPDATE 1` подтверждает установку. Пароль передайте пользователю по приватному каналу. После входа его можно сменить через `PUT /api/v1/auth/password`.
