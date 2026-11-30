# iot-core

Минимальный C++ сервис: Drogon, PostgreSQL и ORM-клиент Drogon.

Схема в `db/init.sql` состоит из `users`, `devices`, `user_devices` и
`device_telemetry`. `user_devices` связывает пользователя с устройствами, а
`device_telemetry` хранит измерения устройств.

## Сборка сервиса

Для ручной сборки понадобятся Drogon с PostgreSQL, OpenSSL, libcurl, Boost, TgBot,
libsodium и pkg-config. Docker установит их автоматически.

Перед запуском примените SQL-миграции из `db/` к соответствующим базам. Для
основной базы порядок такой: `init.sql` для новой базы, затем `telemetry_context.sql`,
`telemetry_replay.sql`, `user_auth.sql`, `telegram_registration.sql`,
`device_configuration.sql`, `device_credentials.sql`, `telemetry_rule_jobs.sql`
и `timescaledb.sql`.
Основной PostgreSQL должен иметь расширение TimescaleDB и
`shared_preload_libraries=timescaledb`. Для базы правил: `rules.sql` для новой базы, затем
`notification_context.sql` и `notification_delivery.sql`. Docker Compose
настроен применять их при запуске. Миграция
[device_credentials.sql](db/device_credentials.sql) сохраняет устройства и историю,
но старые устройства остаются без токена (`credentials_configured=false`).
Владелец должен выпустить credential перед новой отправкой телеметрии.
[telemetry_replay.sql](db/telemetry_replay.sql) создаёт постоянные receipts;
не очищайте их вместе с историей.

Текущая проверка выполнена в нативном окружении: прошли 68 сквозных
API-проверок. Docker-развёртывание и TimescaleDB не проверены; нативные
результаты не подтверждают готовность этих режимов.

```bash
cmake -S . -B build
cmake --build build
./build/iot-core
```

## Вход и доступ к API

Для регистрации задайте `IOT_TELEGRAM_BOT_TOKEN` в `.env`. Ядро получает имя бота
от Telegram. При недоступности бота старт регистрации возвращает `503`.

1. `POST /auth/register/start` принимает `mail` и возвращает `201` с полями
   `registration_token`, `telegram_url` и `expires_in` (600 секунд).
2. Пользователь открывает `telegram_url` и нажимает «Старт» в личном чате.
   Бот связывает Telegram ID отправителя с начатой регистрацией. Клиент
   проверяет `GET /auth/register/status` с `Authorization: Bearer <registration_token>`.
   Ответ содержит `telegram_confirmed`.
3. После подтверждения `POST /users` принимает только `password` и тот же
   регистрационный токен в заголовке. Ответ `201` содержит профиль и ID
   пользователя. Токен регистрации используется один раз. Для входа после
   регистрации вызовите обычный `POST /auth/login`.

Ссылка бота и токен регистрации содержат разные случайные значения. PostgreSQL
временно хранит их SHA-256 в `pending_registrations`. Завершить регистрацию
можно только в течение 10 минут. Ручной ввод Telegram ID отсутствует и
в регистрации, и при изменении профиля.

Пароль должен занимать от 15 до 256 байт. Сервер сначала вычисляет HMAC-SHA-256
от пароля с секретом `IOT_PASSWORD_PEPPER_HEX` из `.env`, затем хеширует результат
с уникальной солью через Argon2id. В PostgreSQL хранится итоговый хеш.
Пароли, сохранённые без перца, обновляются при первом успешном входе.
Сохраните перец при переносе или восстановлении базы.

`POST /auth/login` принимает `mail` и `password` и возвращает
`token`, `user_id`, `expires_in`. Email указывается как при регистрации.
Отправляйте токен в заголовке `Authorization: Bearer <token>` по HTTPS.
Сессия действует 24 часа. Повторный вход заменяет текущую сессию.

| Маршрут | Действие |
| --- | --- |
| `GET /users` | Вернуть массив с собственным профилем |
| `GET /users/{id}`, `PUT /users/{id}`, `DELETE /users/{id}` | Прочитать свой профиль, изменить его email (поле `mail`) или удалить профиль |
| `POST /devices`, `GET /devices` | Создать устройство для себя или получить список своих устройств |
| `GET /devices/{id}`, `PUT /devices/{id}`, `DELETE /devices/{id}` | Прочитать, обновить или удалить своё устройство |
| `POST /auth/logout` | Завершить текущую сессию |
| `PUT /auth/password` | Изменить пароль с полями `current_password` и `new_password`. После смены нужно войти заново |

API определяет владельца устройства по сессии. Для правил и истории уведомлений
тоже нужен токен владельца. Без действующей сессии ответ будет `401`, для чужого
ресурса — `404`. Приём телеметрии требует отдельный device token внутри
GCM-пакета, а не пользовательскую сессию. `TRAFFIC_KEY_HEX` — общий ключ
AES-256-GCM для адаптера/Core; он не заменяет device bearer и не используется
как user token.

Пример для локального Docker Compose. Пароль в примере тестовый.

```bash
core() {
  curl --noproxy '*' --cacert certs/ca.crt --resolve core-tls:8443:127.0.0.1 "$@"
}

core https://core-tls:8443/auth/register/start -H 'Content-Type: application/json' \
  -d '{"mail":"user@example.com"}'

# Сохраните registration_token в REG_TOKEN, откройте telegram_url и нажмите «Старт».
core https://core-tls:8443/auth/register/status -H "Authorization: Bearer $REG_TOKEN"
# После telegram_confirmed: true задайте пароль.
core https://core-tls:8443/users -H "Authorization: Bearer $REG_TOKEN" \
  -H 'Content-Type: application/json' -d '{"password":"Example login password"}'

core https://core-tls:8443/auth/login -H 'Content-Type: application/json' \
  -d '{"mail":"user@example.com","password":"Example login password"}'

# В Bash введите token из ответа входа без секрета в history.
set +x
read -r -s -p 'User token: ' IOT_USER_TOKEN
printf '\n'
core https://core-tls:8443/devices -H "Authorization: Bearer $IOT_USER_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"name":"esp32","notifications_enabled":true}'
```

## Токен устройства и приём телеметрии

`POST /devices` возвращает `201`: обычный JSON устройства и `device_token`
один раз. Токен — ровно 64 lowercase hex-символа (`[0-9a-f]{64}`). В БД
хранится только SHA-256 digest; прочитать исходный токен повторно нельзя.
`GET /devices`, `GET /devices/{id}` и `PUT /devices/{id}` возвращают boolean
`credentials_configured` без `device_token` или digest.

| Запрос с пользовательским bearer владельца | Ответ |
| --- | --- |
| `POST /devices/{id}/credentials` | `200`, `{device_id, device_token}` один раз; прежний токен перестаёт действовать |
| `DELETE /devices/{id}/credentials` | `204`, credential отозван, ingress остановлен до выпуска нового токена |

Оба пути доступны и с префиксом `/api/v1`. Без действующей user-сессии ответ
`401`, для чужого или отсутствующего устройства — `404`.
Вызовы используют **user token**, а не device token:

```bash
# IOT_USER_TOKEN прочитан скрыто в примере выше; 1 замените реальным ID.
core https://core-tls:8443/devices/1/credentials -X POST \
  -H "Authorization: Bearer $IOT_USER_TOKEN"
# Сохраните новый device_token; предыдущий больше не действует.
core https://core-tls:8443/devices/1/credentials -X DELETE \
  -H "Authorization: Bearer $IOT_USER_TOKEN"
unset IOT_USER_TOKEN
```

Это два отдельных действия: DELETE после ротации отзывает и только что
выпущенный токен. Для отправки снова выпустите credential.

Адаптер принимает `POST /telemetry` с JSON `{device_id, data}` и заголовком
`Authorization: Bearer $IOT_DEVICE_TOKEN`. Он включает `device_token` внутрь
зашифрованного JSON. Прямой клиент шифрует тот же объект:

```json
{
  "device_id": 1,
  "data": {"temperature": 22.5},
  "device_token": "<64 lowercase hex-символа, полученные от API>"
}
```

Используйте `TRAFFIC_KEY_HEX` и AES-256-GCM; пакет — Base64 от 12 байт nonce,
16 байт tag и шифротекста. Отправьте `{"payload":"<Base64-пакет>"}` по HTTPS
на `POST /api/v1/telemetry` (совместимый путь `/telemetry/encrypted`).
Поле `device_token` снаружи пакета или заголовок user token не заменяют
credential внутри GCM. Для существующего устройства без действующего device
credential ответ `401`, для отсутствующего устройства с владельцем — `404`.
Старый токен после ротации или отзыва отклоняется.

Примеры скрытого чтения `IOT_DEVICE_TOKEN` и USB-передачи — в
[общей инструкции](../README.md#запуск-всех-контейнеров) и
[инструкции адаптера](../http-adapter/README.md). HTTP-порт адаптера предназначен
для локального доверенного хоста. Для LAN используйте HTTPS reverse proxy
или зашифрованный VPN с ограниченным доступом к ingress; публикация HTTP на
`0.0.0.0` или LAN-IP раскрывает bearer в обычной сети.

## Защита от replay

Core вычисляет SHA-256 проверенного GCM-пакета и сохраняет fingerprint в
`telemetry_replay_receipts` атомарно с измерением. Повтор принятого пакета при
действующем credential возвращает `409`; новое измерение и повторная оценка
правил не создаются. При откате записи измерения receipt также откатывается.
Receipts постоянные: без TTL и каскадного удаления при удалении истории,
устройства или владельца. Без подписанного срока действия пакета их нельзя
безопасно очищать.

Одинаковый JSON, снова отправленный адаптеру, шифруется с новым nonce и
считается новым измерением. Device bearer и replay-защита не обеспечивают
идемпотентность JSON POST; автоматический повтор после неопределённого
результата может создать второе измерение.

## Версионированный REST API

Маршруты выше, а также правила и уведомления доступны с префиксом `/api/v1`.
Например: `POST /api/v1/auth/login`, `GET /api/v1/devices`,
`GET /api/v1/devices/{id}/rules`, `GET /api/v1/users/{id}/notifications`.
Шифрованная телеметрия принимается по `POST /api/v1/telemetry`.
Адаптер использует этот маршрут с полной проверкой TLS-сертификата и имени сервера.

Списки `/api/v1` принимают `page` (от 1) и `limit` (1–100, по умолчанию 10).
Ответ: `{"data": [...], "meta": {"page": 1, "limit": 10}}`.
Неверные или слишком большие параметры возвращают `400`.
Старые пути без параметров пагинации возвращают прежний массив;
с `page` или `limit` — тот же объект с `data` и `meta`.

Ошибки приложения имеют единый формат:
`{"error":{"code":"VALIDATION_ERROR","message":"...","status":400}}`.
Доступ к пользователям, устройствам, правилам и уведомлениям определяется
Bearer-сессией; переданный клиентом `user_id` не даёт доступ к чужим данным.

## Пароли для существующих пользователей

Миграция `user_auth.sql` сохраняет пользователей, устройства и историю. Старые
учётные записи получают доступ после установки пароля оператором. Для каждой
такой записи получите Argon2id-хеш пароля через стандартный ввод в Bash:

```bash
read -r -s -p 'Password: ' IOT_EXISTING_PASSWORD
printf '\n'
printf '%s\n' "$IOT_EXISTING_PASSWORD" | docker compose exec -T iot-core ./iot-core --hash-password
unset IOT_EXISTING_PASSWORD
```

Выполните в `docker compose exec db psql -U iot_user -d iot_core`. Укажите
ID и сохраните полученный хеш одним запросом:

```sql
\prompt 'User ID: ' target_user_id
\prompt 'Argon2id hash: ' target_hash
UPDATE users SET password_hash = :'target_hash'
WHERE id = :'target_user_id'::bigint AND password_hash IS NULL;
```

`UPDATE 1` означает, что пароль установлен. Передайте пароль пользователю через
приватный канал. После первого входа пользователь может сменить его.

## Схема полей устройства

`POST /devices` и `PUT /devices/{id}` (включая `/api/v1`) принимают:

```json
{
  "name": "Server sensor",
  "notifications_enabled": true,
  "api_protocol": "http-json",
  "telemetry_fields": [
    {"name": "temperature", "type": "number", "unit": "C", "required": true},
    {"name": "active", "type": "boolean", "required": false}
  ]
}
```

`api_protocol`: `http-json` или `https-encrypted` — предпочитаемый способ
подключения, показанный в инструкции устройства. Оба канала используют
существующий защищённый маршрут Core. Максимум 32 поля; ключ — латинские
буквы, цифры и `_`, до 64 символов, начинается с буквы или `_`.
Типы: `number`, `string`, `boolean`, `object`. `required` по умолчанию `true`.
Неверный тип, отсутствующее обязательное или неизвестное поле дают `400`
до сохранения телеметрии и оценки правил. Пустая схема принимает любой объект.
При обновлении без `api_protocol` или `telemetry_fields` существующие
настройки сохраняются. Контракт приёма телеметрии изменился: старому клиенту
требуется добавить обязательный device credential.
