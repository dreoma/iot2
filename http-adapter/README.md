# http-adapter

HTTP-прослойка принимает телеметрию по `POST /telemetry` и передаёт её в
`iot-core` через HTTPS с проверкой CA и имени сервера. Для ingress обязателен
`Authorization: Bearer <device_token>` конкретного устройства: ровно 64
lowercase hex-символа (`[0-9a-f]{64}`).

## Получить credential

Владелец входит через HTTPS API с пользовательской сессией. `POST /devices`
возвращает `201`: обычный JSON устройства и `device_token` один раз.
`GET /devices`, `GET /devices/{id}` и `PUT /devices/{id}` возвращают только
boolean `credentials_configured`, без секрета.

С **user bearer** владельца `POST /devices/{id}/credentials` возвращает `200`
с `{device_id, device_token}` один раз и заменяет прежний токен; `DELETE` того
же пути возвращает `204` и отзывает credential. Без user-сессии — `401`, для
чужого или отсутствующего устройства — `404`. Есть те же пути под `/api/v1`.
Миграция [device_credentials.sql](../iot-core/db/device_credentials.sql)
сохраняет старые устройства и историю, но владелец должен выпустить им токен
перед новой отправкой.

User token управляет ресурсами и читает историю. Device token разрешает
телеметрию одного устройства. `TRAFFIC_KEY_HEX` — общий AES-256-GCM ключ
адаптера/Core. Эти три секрета не взаимозаменяемы.

## Локальная отправка

HTTP ingress оставляйте на доверенном локальном хосте. Для LAN/Wi-Fi нужен
HTTPS reverse proxy или зашифрованный VPN с ограничением доступа к ingress.
Просто опубликовать порт 8081 на LAN-IP или `0.0.0.0` недостаточно: HTTP
передаёт bearer открытым текстом. HTTPS между адаптером и Core не защищает
первый участок устройство → адаптер.

В Bash введите токен скрыто, без значения в shell history; `1` замените ID
созданного устройства:

```bash
set +x
read -r -s -p 'Device token: ' IOT_DEVICE_TOKEN
printf '\n'
export IOT_DEVICE_TOKEN
curl -X POST http://127.0.0.1:8081/telemetry \
  -H "Authorization: Bearer $IOT_DEVICE_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"device_id":1,"data":{"temperature":22.5,"humidity":48}}'
```

USB-пример [serial_to_http.py](../examples/serial_to_http.py) требует `pyserial`
и читает экспортированный `IOT_DEVICE_TOKEN`. Он проверяет формат, добавляет
Bearer header и не печатает секрет. Не задавайте секрет литералом в команде
`export IOT_DEVICE_TOKEN=<секрет>`: она останется в history.

```bash
python3 examples/serial_to_http.py --port /dev/ttyUSB0 --device-id 1
unset IOT_DEVICE_TOKEN
```

Команда запускается из корня проекта. Arduino передаёт по одному JSON-объекту
на строку. Пример не буферизует и автоматически не повторяет POST; физическое
USB-устройство не проверялось.

## Прямой GCM и replay

Адаптер берёт токен из заголовка и шифрует `{device_id, data, device_token}`
с `TRAFFIC_KEY_HEX`. В Core отправляется `{"payload":"<Base64-пакет>"}` на
`POST /api/v1/telemetry` (совместимый путь `/telemetry/encrypted`). Прямому
клиенту нужен тот же `device_token` **внутри** зашифрованного JSON.
Отсутствующий, неверный или отозванный device credential даёт `401`,
отсутствующее устройство с владельцем — `404`.

Core атомарно сохраняет измерение и SHA-256 принятого GCM-пакета в
`telemetry_replay_receipts`. Повтор того же пакета при действующем credential
даёт `409` без нового измерения. Receipts не имеют TTL и не удаляются вместе
с историей, устройством или владельцем; без подписанного срока действия их
нельзя безопасно очищать. Повтор одинакового JSON адаптеру получает новый
nonce и считается новым измерением: это не идемпотентность JSON POST.

Общий запуск — в [README.md](../README.md). Текущий результат: прошли 68
сквозных API-проверок в нативном окружении; Docker-развёртывание и TimescaleDB
не проверены. Этот результат не подтверждает полную готовность развёртывания.

## Лимиты и проверка перегрузки

Тело ingress ограничено 1 МиБ, ответ Core — 2 МиБ. Четыре фоновых потока
пересылают максимум 32 принятых запроса (включая очередь); при переполнении
адаптер возвращает `429`, не блокируя HTTP-поток. Соединение ограничено
двумя секундами, весь transfer — пятью. При завершении процесса очередь
дорабатывается до освобождения глобального состояния libcurl.

Локальный регрессионный тест поднимает собственный HTTPS backend и отдельный
адаптер, проверяет TLS штатным CA и не отправляет уведомлений:

```bash
python3 tests/adapter_backpressure_test.py --adapter build/http-adapter/http-adapter \
  --ca certs/ca.crt --cert certs/server.crt --key certs/server.key
```

Выполняйте из корня проекта после сборки и генерации локальных сертификатов.
