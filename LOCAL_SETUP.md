# Установка зависимостей и локальный запуск

Инструкция для macOS, включая Apple Silicon. Все команды выполняются из корня
`iot2`, где лежит `docker-compose.yml`.

## 1. Что установить на Mac

- [Docker Desktop](https://docs.docker.com/desktop/setup/install/mac-install/) —
  выберите версию для Apple Silicon или Intel. После установки запустите приложение.
- Git — для получения проекта. На macOS можно установить вместе с Command Line Tools:
  `xcode-select --install` (если инструменты уже установлены, повторять не нужно).
- CMake, компилятор C++20 и nlohmann_json для нативной сборки USB-моста и
  сквозных тестов. На macOS можно установить CMake и JSON-заголовки через
  `brew install cmake nlohmann-json`.
- Postman — необязательно, для ручного тестирования API.

Проверка Docker:

```bash
docker --version
docker compose version
docker info
```

Если `docker info` сообщает, что daemon недоступен, откройте Docker Desktop
и дождитесь завершения запуска.

## 2. Какие зависимости использует проект

При запуске через Docker они устанавливаются автоматически внутри Linux-образов.
На Mac устанавливать Drogon, TgBot и PostgreSQL отдельно не требуется.

| Зависимость | Назначение |
| --- | --- |
| C++20, GCC, CMake >= 3.20 | Сборка обоих сервисов |
| Drogon | HTTP API и клиент PostgreSQL |
| PostgreSQL 16 / TimescaleDB / libpq | Данные пользователей, устройств, телеметрия и правила |
| OpenSSL | AES-256-GCM и TLS |
| libcurl | HTTPS-запросы адаптера и отправка Email по SMTP |
| tgbot-cpp / TgBot | Telegram, команды `/start` и `/help` |
| Boost.System, nlohmann-json | Зависимости TgBot |
| Jsoncpp | JSON в API |
| Nginx | HTTPS-вход перед iot-core |
| Node.js / npm, Vue 3 / Vite | Сборка и разработка интерфейса IoT Studio |
| Mailpit | Локальная проверка Email без настоящего SMTP |

Точный набор пакетов для сборки находится в `iot-core/Dockerfile` и
`http-adapter/Dockerfile`. В Ubuntu системный Drogon также требует dev-пакеты
UUID, Zlib, SQLite, MariaDB, Brotli, Hiredis, yaml-cpp и c-ares. Это зависимости
установленного пакета Drogon; данные приложения хранятся в PostgreSQL.

TgBot собирается из официального репозитория
[tgbot-cpp](https://github.com/reo7sp/tgbot-cpp), версия зафиксирована коммитом
в `iot-core/Dockerfile`. При первой сборке нужен доступ в интернет.
Для Docker-запуска фронтенд также собирается внутри образа. Node.js на Mac
нужен только для режима разработки Vue, описанного в [front/README.md](front/README.md#разработка).

## 3. Подготовить окружение

```bash
cd /Users/dreoma/Documents/iot2
```

Если проект расположен в другой папке, используйте свой путь.

Только если `.env` ещё нет, скопируйте шаблон:

```bash
test -f .env || cp .env.example .env
```

Существующий `.env` не заменяйте: там могут быть рабочий ключ шифрования и токен.

Для нового окружения выполните команду дважды, чтобы получить два независимых ключа:

```bash
openssl rand -hex 32
```

Вставьте первый ключ в `TRAFFIC_KEY_HEX`, второй в `IOT_PASSWORD_PEPPER_HEX`:

```dotenv
TRAFFIC_KEY_HEX=сюда_64_шестнадцатеричных_символа
IOT_PASSWORD_PEPPER_HEX=сюда_другие_64_шестнадцатеричных_символа
IOT_BIND_ADDRESS=127.0.0.1
IOT_CORE_DB_PASSWORD=
IOT_RULES_DB_PASSWORD=
IOT_TELEGRAM_BOT_TOKEN=
IOT_SMTP_URL=smtp://mailpit:1025
IOT_SMTP_USER=
IOT_SMTP_PASSWORD=
IOT_SMTP_FROM=iot@example.com
```

Если ключ телеметрии уже задан, сохраните его и добавьте только перец
`IOT_PASSWORD_PEPPER_HEX`. Compose передаёт перец только ядру.
`.env` исключён из Git. Сохраните перец вместе с резервной копией настроек
отдельно от БД. При потере перца пароли с ним придётся переустановить.
`IOT_BIND_ADDRESS=127.0.0.1` ограничивает HTTPS-вход этим компьютером.
HTTP-адаптер на порту 8081 всегда привязан к loopback.
`TRAFFIC_KEY_HEX` шифрует обмен адаптер/Core; пользовательский token управляет
ресурсами; отдельный `IOT_DEVICE_TOKEN` разрешает телеметрию одного устройства.
Эти секреты не взаимозаменяемы. Device token выдаёт API, его не генерируют
командой `openssl rand` и не заменяют пользовательской сессией.

## 4. Подготовить HTTPS-сертификаты

```bash
sh scripts/generate-certs.sh
openssl verify -x509_strict -purpose sslserver -CAfile certs/ca.crt certs/server.crt
```

Ожидаемый результат проверки: `certs/server.crt: OK`.
Скрипт проверяет также назначение сертификата, ключи и имена. Старый CA без
keyUsage не проходит строгую проверку. Не отключайте TLS-проверку и не заменяйте
его молча: выпустите новый набор в `CERT_DIR=build/new-certs`, сохраните старый,
обновите доверие клиентов и лишь затем переключите монтируемые сертификаты.
`--renew-server` обновляет серверный сертификат, но не исправляет сам CA.
Новый серверный сертификат содержит `core-tls`, `localhost` и `127.0.0.1`.
Браузер должен доверять локальному CA `certs/ca.crt`. Для старого сертификата,
содержащего только `core-tls`, обновите серверный сертификат с тем же CA:

```bash
sh scripts/generate-certs.sh --renew-server
```

Для доступа из одной сети Wi-Fi добавьте IP хоста в SAN. Пример для macOS,
где `en0` — интерфейс Wi-Fi:

```bash
LAN_IP="$(ipconfig getifaddr en0)" sh scripts/generate-certs.sh --renew-server
ipconfig getifaddr en0
```

Задайте этот IP в `IOT_BIND_ADDRESS` и разрешите HTTPS-порт 8443 в
брандмауэре для нужных клиентов. На другом устройстве установите публичный
`certs/ca.crt` как доверенный CA. Интерфейс доступен по
`https://<IP>:8443/app/`, устройства отправляют JSON с device bearer на
`https://<IP>:8443/ingest/telemetry`.
При смене IP повторите выпуск сертификата и обновите адрес публикации.
Приватные ключи CA и сервера не передавайте другим устройствам и не добавляйте в Git.

## 5. Собрать и запустить все сервисы

```bash
docker compose up --build -d
docker compose ps -a
```

Первая сборка может занять несколько минут: скачиваются образы, устанавливаются
библиотеки и собирается TgBot. Последующие сборки используют кэш.

Работать должны `db`, `rules-db`, `iot-core`, `core-tls`, `http-adapter`, `mailpit`.
У баз, ядра и адаптера ожидается `healthy`; для Mailpit healthcheck пока не задан.
Сервис `db-migrate` должен завершиться с
`Exited (0)` — это нормально: он один раз применяет повторяемые миграции перед
запуском ядра. Перед миграцией существующей базы сделайте резервную копию и
проверьте восстановление. Миграция
[device_credentials.sql](iot-core/db/device_credentials.sql) сохраняет устройства
и историю, но оставляет старые устройства без credential. Их владельцы должны
выпустить токен через `POST /devices/{id}/credentials` до новой отправки.
[telemetry_replay.sql](iot-core/db/telemetry_replay.sql) создаёт постоянные receipts;
не очищайте их при обслуживании истории.

| Сервис | Адрес на Mac |
| --- | --- |
| API iot-core через Nginx | `https://localhost:8443` |
| Vue-интерфейс IoT Studio | `https://localhost:8443/app/` |
| HTTP-адаптер устройств | `http://localhost:8081` |
| Просмотр писем Mailpit | `http://localhost:8025` |

PostgreSQL доступен только внутри Docker-сети. Основная база называется
`iot_core`, база правил — `iot_rules`. Данные сохраняются в Docker volumes.
Адреса `localhost` в таблице соответствуют привязке по умолчанию.
Mailpit доступен только на `localhost:8025`.

Для нового рабочего окружения задайте разные пароли `IOT_CORE_DB_PASSWORD`
и `IOT_RULES_DB_PASSWORD` до первого запуска, например с помощью
`openssl rand -hex 32`. Без них Compose использует демонстрационные пароли.
Для существующих томов остановите ядро командой `docker compose stop iot-core`.
Войдите в основную БД через `docker compose exec db psql -U iot_user -d iot_core`
и смените пароль интерактивной командой `\password iot_user`. Для базы правил
используйте `docker compose exec rules-db psql -U rules_user -d iot_rules` и
`\password rules_user`. Обновите оба значения в `.env` и запустите
`docker compose up -d --wait`. Пароли в `.env` задают начальную конфигурацию
нового тома и параметры подключения. Для существующего тома PostgreSQL
меняет пароль только через свою команду.

Для резервной копии основной базы используйте `pg_dump -Fc`. Проверьте копию
в отдельной базе с той же версией TimescaleDB. Перед `pg_restore` вызовите
`timescaledb_pre_restore()`, после восстановления — `timescaledb_post_restore()`.
База правил восстанавливается обычным `pg_restore`.
[Порядок восстановления TimescaleDB](https://www.tigerdata.com/docs/deploy/self-hosted/backup-and-restore/logical-backup).

## 6. Проверить API

Сертификат выдан для `core-tls`, поэтому для проверки curl без отключения TLS
используйте `--resolve` и `--cacert`:

```bash
curl --noproxy '*' --cacert certs/ca.crt \
  --resolve core-tls:8443:127.0.0.1 \
  -i https://core-tls:8443/users
```

Без токена ожидается `401 Unauthorized`. [Регистрация, вход и примеры запросов](iot-core/README.md#вход-и-доступ-к-api).
Для запросов к собственным ресурсам передавайте `Authorization: Bearer <user_token>`.
Версионированные маршруты `/api/v1` используют ту же авторизацию и единый формат
ошибок; списки принимают `page` и `limit` и возвращают `data` и `meta`.
Подробности — в [описании REST API](iot-core/README.md#версионированный-rest-api).
Для удалённого доступа используйте адрес настроенного HTTPS-прокси с
подходящим SAN и доверенным CA; не отключайте проверку TLS.

В Postman импортируйте:

- `postman/iot2.postman_collection.json` — полный сценарий с тестовыми данными;
- `postman/notifications.postman_collection.json` — уведомления на ваши контакты.

Для второй коллекции заполните `notify_mail` и `notify_password` во вкладке
Variables. TLS verification включена в обеих коллекциях; добавьте локальный CA
в Postman. Подробности — в [postman/NOTIFICATIONS.md](postman/NOTIFICATIONS.md).

`POST /devices` возвращает JSON устройства с `device_token` только при создании:
ровно 64 символа `[0-9a-f]`. Сохраните секрет. Чтение устройства, список и
`PUT /devices/{id}` содержат boolean `credentials_configured`, без секрета.
Владелец с user bearer может вызвать `POST /devices/{id}/credentials`: `200`
с `{device_id, device_token}` один раз, старый токен перестаёт действовать.
`DELETE` того же пути отзывает credential и возвращает `204`. Без действующей
user-сессии — `401`, для чужого/отсутствующего устройства — `404`. Пути доступны
и с префиксом `/api/v1`.

Телеметрия отправляется в локальный адаптер как обычный JSON с обязательным
device bearer. В Bash прочитайте токен скрыто, без значения в shell history:

```bash
set +x
read -r -s -p 'Device token: ' IOT_DEVICE_TOKEN
printf '\n'
export IOT_DEVICE_TOKEN
curl --noproxy '*' -X POST http://localhost:8081/telemetry \
  -H "Authorization: Bearer $IOT_DEVICE_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"device_id":1,"data":{"temperature":35}}'
```

Сначала создайте пользователя, его устройство и правило через API. Вместо `1`
используйте реальный ID устройства и его device token. Адаптер включит
`{device_id, data, device_token}` в GCM-пакет для Core. При прямом запросе к
`POST /api/v1/telemetry` шифруйте этот же JSON самостоятельно и отправляйте
`{"payload":"<Base64-пакет>"}`. Токен внутри пакета обязателен.
Отсутствующий, неверный, отозванный или прежний после rotation device token
даёт `401`; отсутствующее устройство с владельцем — `404`.
Схема `telemetry_fields` устройства должна разрешать отправляемые поля;
`api_protocol` задаёт предпочитаемый способ подключения (`http-json` или
`https-encrypted`). [Формат настройки устройства](iot-core/README.md#схема-полей-устройства).

### USB-мост

[USB-мост](examples/serial_to_http.cpp) читает JSON с последовательного порта
на скорости `9600` и отправляет его адаптеру. Используйте ID созданного
устройства и экспортированный выше `IOT_DEVICE_TOKEN`.

```bash
cmake -S examples -B build/serial-bridge
cmake --build build/serial-bridge
build/serial-bridge/serial_to_http --port /dev/ttyUSB0 --device-id 1
unset IOT_DEVICE_TOKEN
```

На macOS укажите `/dev/cu.usbserial-*`. В Windows соберите тот же CMake-проект
с компилятором C++20 и пакетом nlohmann_json (например, через vcpkg), затем
запустите `serial_to_http.exe --port COM7 --device-id 1` в Windows.
Для нестандартного порта адаптера добавьте `--url http://127.0.0.1:8082/telemetry`.
Токен вводится в окружение локально. USB-порт должен быть свободен от монитора
Arduino IDE. Устройство передаёт один JSON-объект на строку, например
`{"temperature":23.5,"humidity":48.2}`. Мост сообщает о сбоях доставки.

Core атомарно сохраняет SHA-256 принятого GCM-пакета в
`telemetry_replay_receipts` вместе с измерением. Повтор того же пакета при
действующем credential даёт `409` без нового измерения. Receipts не имеют TTL
и сохраняются после удаления измерений, устройства или владельца: без
подписанного срока действия их нельзя безопасно удалять. Повтор одинакового
JSON к адаптеру получает новый nonce и считается новым измерением. Это
не идемпотентность JSON-запросов; автоматически повторять POST нельзя.

## 7. Настроить уведомления

Для Telegram укажите `IOT_TELEGRAM_BOT_TOKEN` от BotFather в `.env`. При
регистрации сайт выдаёт ссылку на личный чат с ботом. После нажатия «Старт»
ядро само получает Telegram ID и сохраняет его при создании аккаунта.
С пустым токеном новые регистрации через Telegram недоступны. Уже
зарегистрированные пользователи могут входить по почте и паролю.

По умолчанию Email отправляется в Mailpit, даже если указан настоящий адрес
получателя. Для внешней почты задайте свой SMTP:

```dotenv
IOT_SMTP_URL=smtps://smtp.example.com:465
IOT_SMTP_USER=ваш_логин
IOT_SMTP_PASSWORD=пароль_приложения
IOT_SMTP_FROM=адрес_отправителя
```

После изменения `.env` пересоздайте ядро, чтобы оно прочитало новые переменные:

```bash
docker compose up -d --force-recreate iot-core
docker compose restart core-tls
```

### Отправка через Gmail

Включите двухэтапную аутентификацию для аккаунта отправителя и создайте
[пароль приложения Google](https://myaccount.google.com/apppasswords). Впишите
адрес этого аккаунта в `IOT_SMTP_USER` и `IOT_SMTP_FROM`, а пароль приложения
сохраните в `IOT_SMTP_PASSWORD` без пробелов.

```dotenv
IOT_SMTP_URL=smtps://smtp.gmail.com:465
IOT_SMTP_USER=your-account@gmail.com
IOT_SMTP_PASSWORD=пароль_приложения
IOT_SMTP_FROM=your-account@gmail.com
```

После пересоздания ядра проверьте доставку на новом срабатывании правила.
Gmail отправляет письмо с адреса платформы на почту, указанную владельцем
устройства при регистрации.

Правила, их API и формат события описаны в `iot-core/RULES.md`.

## 8. Проверить тестами без реальных рассылок

Тестовый override направляет Telegram в локальную заглушку, а Email — в Mailpit.
Стенд слушает отдельные локальные порты: `18443`, `18081`, `18025` и `18085`.

```bash
docker compose -p iot2-test -f docker-compose.yml -f tests/compose.local.yml up --build -d --wait
cmake -S tests -B build/local-integration -DIOT_BUILD_TEST_FIXTURES=OFF
cmake --build build/local-integration --target integration
COMPOSE_PROJECT_NAME=iot2-test CHECK_EMAIL=1 build/local-integration/integration
docker compose -p iot2-test -f docker-compose.yml -f tests/compose.local.yml --profile test build api-tests
docker compose -p iot2-test -f docker-compose.yml -f tests/compose.local.yml --profile test run --rm --no-deps api-tests
docker compose -p iot2-test -f docker-compose.yml -f tests/compose.local.yml down
```

Для проверки восстановления добавьте `CHECK_RESTART=1` к запуску `integration`.
Сценарий останавливает базу правил и пересоздаёт контейнеры тестового проекта
с теми же томами. Запускайте его отдельно от других тестов.

C++-набор сохраняет проверки из ветки `postman` и добавляет проверки `/api/v1`,
пагинации, формата ошибок и изоляции пользователей. Зависимости GTest, libcurl,
OpenSSL и nlohmann_json устанавливаются в тестовый образ. Telegram-регистрация
проверяется через локальную заглушку.

Сквозной тест создаёт своих пользователей, устройства и правила, проверяет телеметрию,
связь с владельцем, снимки событий и доставку писем, затем удаляет свои записи
из баз. Тестовые письма остаются в локальном Mailpit. Это проверки локальных
заглушек, а не реальной доставки Telegram/внешнего SMTP. При аварийном завершении
записи могут остаться; используйте отдельное тестовое окружение.

Нативный `unit_tests` запускается с меткой `unit` без сервисов, а `api_tests` —
с меткой `integration` на работающем тестовом стеке. Сборка, адреса тестов и
экспорт `TRAFFIC_KEY_HEX` описаны в [README.md](README.md#тестирование).
Результаты контейнерных и нативных проверок приведены в
[контрольной точке разработки](DEVELOPMENT_STATUS.md).

Чтобы после проверки запустить обычный проект с настройками из `.env`, выполните:

```bash
docker compose up -d --no-build
```

## 9. Остановка, повторный запуск и диагностика

```bash
# Остановить, сохранив контейнеры и данные
docker compose stop

# Запустить снова в фоне
docker compose up -d

# Пересобрать после изменения C++ кода
docker compose up --build -d
docker compose restart core-tls

# Проверить состояние и последние логи
docker compose ps -a
docker compose logs --tail=100 iot-core http-adapter core-tls
```

`docker compose down` удаляет контейнеры и сеть, но сохраняет данные в volumes.
Не добавляйте `-v`, если данные нужны: этот флаг удаляет volumes баз.

Частые причины ошибок:

- `Cannot connect to Docker daemon` — Docker Desktop ещё не запущен.
- `port is already allocated` — порты 8081, 8443 или 8025 заняты другим процессом.
- `TRAFFIC_KEY_HEX ...` — ключ в `.env` отсутствует или вместо 64 hex-символов
  остался текст из шаблона.
- Ошибка сертификата при запросе к `localhost` или LAN-IP — проверьте доверие
  к CA и наличие имени/IP в SAN. Старый сертификат обновите по разделу 4;
  для `core-tls` используйте curl-команду из раздела 6.
- `502` от Nginx — проверьте healthcheck и логи ядра. При пересоздании Core
  Nginx обновляет адрес через Docker DNS (кэш до 10 секунд); обязательный ручной
  перезапуск `core-tls` больше не нужен.
- Нет писем во внешнем ящике — проверьте, не используется ли локальный Mailpit.

При росте очереди правил проверьте доступность `rules-db`, число заданий и
самый ранний срок следующей попытки. В базе правил проверьте состояния доставки
по каналам.

```bash
docker compose exec -T db psql -U iot_user -d iot_core -c \
  "SELECT status, count(*), min(next_attempt_at) FROM telemetry_rule_jobs GROUP BY status"
docker compose exec -T rules-db psql -U rules_user -d iot_rules -c \
  "SELECT channel, status, count(*) FROM notification_deliveries GROUP BY channel, status"
```

## Если нужна сборка C++ непосредственно на Mac

Это отдельный режим разработки, не требующийся для описанного Docker-запуска.
Понадобятся Xcode Command Line Tools, CMake, Drogon **с поддержкой PostgreSQL**,
libpq, OpenSSL, libcurl, Boost.System, Jsoncpp, nlohmann-json и TgBot той же версии,
что в Dockerfile, а также libsodium и pkg-config для авторизации.
Одна установка `brew install drogon` не гарантирует включённый
PostgreSQL-клиент: проверяйте конфигурацию сборки библиотеки.

После установки всех библиотек сборка выполняется из корня проекта:

```bash
cmake -S iot-core -B iot-core/build -DCMAKE_BUILD_TYPE=Debug
cmake --build iot-core/build -j2
cmake -S http-adapter -B http-adapter/build -DCMAKE_BUILD_TYPE=Debug
cmake --build http-adapter/build -j2
```

Требования к окружению нативных процессов:

- `iot-core` читает `config.json` из текущего каталога: его запускают из
  `iot-core` командой `./build/iot-core`. Конфиг ожидает основную БД на
  `127.0.0.1:5432`, базу правил на `127.0.0.1:5433`. Создайте базы, примените
  схемы `db/init.sql`, `db/rules.sql` для новых баз и миграции из
  [инструкции iot-core](iot-core/README.md#сборка-сервиса).
- `http-adapter` запускают из `http-adapter` командой `./build/http-adapter`.
  Укажите `CORE_URL` — адрес HTTPS-входа ядра, `CORE_CA_FILE` — абсолютный путь
  к `certs/ca.crt`. Имя в URL должно совпадать с сертификатом (`core-tls`).
- Обоим процессам задайте одинаковый `TRAFFIC_KEY_HEX`, а ядру также задайте
  `IOT_PASSWORD_PEPPER_HEX`. При нативном запуске
  `.env` автоматически не загружается — переменные нужно экспортировать в shell.
- Nginx, адреса БД и DNS нужно настроить под нативные процессы отдельно:
  готовый Compose использует Docker-имена `db`, `rules-db`, `iot-core`.

Текущая проверка ограничена нативным окружением: прошли 68 сквозных
API-проверок. Docker Desktop, контейнерное развёртывание и TimescaleDB
не проверены; полная готовность развёртывания не подтверждена. Справка по пакетам:
[Drogon](https://formulae.brew.sh/formula/drogon),
[libpq](https://formulae.brew.sh/formula/libpq),
[libcurl](https://formulae.brew.sh/formula/curl),
[nlohmann-json](https://formulae.brew.sh/formula/nlohmann-json).
