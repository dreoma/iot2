# Контрольная точка разработки

Обновлено: 2026-12-01. Текущий этап: device credentials, постоянная очередь
проверки правил и ограниченная пересылка в HTTP-адаптере.

База интеграции: merge `161be44`, содержащий GitHub main `7bcde33`.
История не переписывалась, push не выполнялся. Проверки ниже относятся к нативному
Linux/WSL-стенду с отдельными тестовыми БД, localhost-портами и тестовыми каналами.

## Реализовано и проверено

- Постоянная очередь: история и два задания каналов сохраняются атомарно;
  статусы pending/sending/sent/failed/skipped, максимум три попытки, backoff,
  восстановление lease, конкурентные claims, отсутствие повторной рассылки старой истории.
  Миграция: [notification_delivery.sql](iot-core/db/notification_delivery.sql).
- Replay-защита: SHA256 аутентифицированного канонического GCM-пакета; receipt и
  измерение записываются атомарно, повтор возвращает 409 без второго измерения.
  [telemetry_replay.sql](iot-core/db/telemetry_replay.sql) не удаляет receipts при retention.
- Удаление пользователя с собственными устройствами выполняется транзакционно;
  чужие устройства и старые orphan-устройства не чистятся самовольно.
  Успех возвращается после COMMIT, ошибки откатывают все связанные изменения.
- SMTP отличает временные 4xx от постоянных 5xx, Telegram — временные/постоянные
  API-ошибки; секретные описания Telegram больше не логируются.
- Сквозная доставка Adapter → HTTPS Core → RuleEngine → PostgreSQL outbox →
  Telegram mock + Mailpit: проверены реальные тестовые сообщения и оба статуса sent.
- В конфигурациях исправлено имя number_of_connections и задан SQL timeout.
- Запись телеметрии сериализована транзакционной advisory-блокировкой одного
  устройства между Core-процессами. После ожидания берётся новый READ COMMITTED
  snapshot; previous_data ссылается на последнее принятое измерение по id.
  Получение успешного ответа и проверка правил происходят только после COMMIT.
- Nginx обновляет DNS-адрес Core без перезапуска; тестовый override использует
  тот же лимит тела 2 МиБ, что production. Выпуск CA исправлен для строгой TLS-проверки.
- Возвращён существовавший в main telemetry_owner_idx для поиска предшественника
  по владельцу/id. Необходимость измерена через EXPLAIN ANALYZE на PostgreSQL;
  [результаты и воспроизведение](tests/postgres/PREDECESSOR_QUERY.md).
- Каждое устройство получает отдельный случайный bearer; в БД хранится только
  SHA256 digest. POST создания и owner-only POST credentials показывают секрет
  один раз, DELETE credentials отзывает его. Списки/GET/PUT секрета не содержат.
  Core повторно проверяет digest под блокировкой в транзакции записи, включая
  гонку с ротацией. Старые устройства и данные сохранены, но для ingress им
  нужно выпустить credential; неаутентифицированного fallback нет.
- Измерение, replay receipt и job проверки правил сохраняются атомарно.
  При недоступной rules-db job остаётся в основной БД; worker восстанавливает
  lease после перезапуска, использует SKIP LOCKED и UUID fencing. Backoff
  ограничен 60 секундами, некорректный context терминально failed. После успеха
  job удаляется; старые измерения не переигрываются. Уведомления dedup по
  (rule_id,telemetry_id), даже после ошибки подтверждения job в основной БД.
- Adapter вынес libcurl из HTTP-потока: 4 workers, максимум 32 принятых запроса
  с очередью, затем 429. Ответ Core ограничен 2 МиБ; завершение дожидается
  очереди до curl_global_cleanup. Новая зависимость не добавлена.
- UI показывает device token только в отдельном одноразовом окне в памяти;
  закрытие/logout очищает его, devices state секрета не хранит. Добавлены
  owner rotate/revoke. USB-пример и обе Postman-коллекции передают device bearer;
  в Postman включена проверка TLS.

## Фактические проверки

- Core, HTTP adapter и все добавленные C++ тестовые компоненты собираются нативно.
- 68 API-тестов прошли через Nginx → HTTP Core с IOT_TEST_DELIVERY=1, локальной
  Telegram-заглушкой, Mailpit и включённой TLS-проверкой. Проверены запрос почти
  на 1 МиБ и ответы 413 для превышения лимита.
- 24 модульных теста, включая crypto, bearer и worker: прошли;
  ASan/UBSan/LeakSanitizer — успешно.
- 9 SQL-тестов телеметрии/replay/конкурентности и 12 тестов удаления пользователя
  прошли, затем выдержали три повтора. Проверена реальная гонка ротации ключа
  с ingestion: старый credential не сохраняет измерение, receipt или job.
  Новые транзакционные пути дополнительно проверены ASan/UBSan/LeakSanitizer.
- 15 тестов очереди правил: прошли, затем 5 полных повторов без ошибок;
  ASan/UBSan/LeakSanitizer — успешно. Покрыты recovery, fencing, rollback,
  повреждённый context, недоступная rules-db и dedup после cross-DB mark error.
  Исправлена тестовая изоляция: при искусственной потере таблицы search_path
  больше не позволяет обращаться к одноимённым public-таблицам.
- 11 тестов outbox: прошли, включая перезапуск сервиса; также выполнено 10 полных повторов.
- 5 SMTP-тестов: прошли, включая локальные ошибки 421/550 и настоящее UTF-8 MIME-письмо в Mailpit.
- Нагрузочный тест адаптера: 64 запроса → 32 ответа 201 и 32 ответа 429,
  максимум 4 одновременных transfer в Core. Во время нагрузки ответ 401 —
  около 1 мс. HTTPS/CA проверка включена; тестовый процесс завершился с кодом 0.
- Vue frontend production build: успешно, без загрузки новых зависимостей.
- Nginx DNS/TLS-тест обеих реальных конфигураций: успешно, включая смену IP backend
  без перезапуска, сохранение URI и строгую проверку CA/имени.
- git diff --check: без ошибок. CI дополнен тестами очереди правил;
  GitLab pipeline не запускался.

## Не выдавать за завершённое

- Docker CLI/daemon отсутствуют. Образы, Compose, чистое развёртывание, container restart
  и сохранность volumes после него пока не проверены.
- TimescaleDB отсутствует. Единственный API-тест с time_bucket исключён;
  гипертаблица, миграция реальных данных, агрегаты и EXPLAIN ANALYZE не доказаны.
- Прямой TLS Drogon имеет upstream-диагностику ENOTCONN при закрытии сокета.
  В штатном контуре Nginx → HTTP Core она не воспроизвелась; ошибки не фильтровались.
  Подробности и воспроизводимый тест: [TLS_DIAGNOSTICS.md](tests/TLS_DIAGNOSTICS.md).
- HTTP ingress адаптера не шифрует участок устройство → адаптер. Оставляйте его
  на доверенном localhost; для LAN нужен HTTPS reverse proxy или защищённый VPN.
  Общий IOT_BIND_ADDRESS публикует и этот порт: не открывайте его самовольно.
- Повтор одного JSON с новым GCM nonce остаётся новым измерением.
  Device credential не является клиентским idempotency key.
- Повторная проверка использует правила на момент восстановления, а не
  недоступный во время сбоя исторический снимок правил. Очередь может расти
  при длительной недоступности rules-db; нужны эксплуатационный контроль и capacity planning.
- В Compose/примерных DB-конфигурациях остаются фиксированные демонстрационные
  пароли PostgreSQL. Параметризация/ротация рабочих DB credentials требует
  отдельной проверки существующих volumes; текущий этап не выдаёт production-hardening за завершённое.
- Отправка может дублироваться при падении после приёма провайдером до фиксации sent;
  exactly-once и гарантированная доставка человеку не обещаются.
- Физическая Arduino Nano/SHT30 недоступна. USB-пример не заменяет аппаратную проверку.

Перед миграцией рабочих БД обязательны резервная копия и проверка восстановления.
Не публикуйте обычный HTTP ingress в недоверенную сеть даже с device bearer.
Для будущего merge сохраняйте добавочные миграции и новые тестовые файлы; изменения
auth/frontend main оставлены совместимыми. При обновлении main нужна новая проверка merge.

## Статусы функций

| Функция | Статус |
| --- | --- |
| CRUD пользователей/устройств, разграничение владельцев | ИСПРАВЛЕНО И ПРОВЕРЕНО |
| Телеметрия, диапазоны/пагинация, схемы JSON, AES-GCM и replay | ИСПРАВЛЕНО И ПРОВЕРЕНО |
| Device credentials: выдача/ротация/отзыв/отказ чужому владельцу | ИСПРАВЛЕНО И ПРОВЕРЕНО |
| Проверка правил после отказа БД и перезапуска сервиса | ИСПРАВЛЕНО И ПРОВЕРЕНО |
| Outbox, ограниченные retries, Telegram mock и Mailpit | ИСПРАВЛЕНО И ПРОВЕРЕНО |
| Adapter backpressure и неблокирующий HTTP | ИСПРАВЛЕНО И ПРОВЕРЕНО |
| Vue build и одноразовый UI токена | ИСПРАВЛЕНО И ПРОВЕРЕНО (build и чистые проверки; браузерный E2E не запускался) |
| TimescaleDB/hypertable/агрегаты на реальном расширении | РЕАЛИЗОВАНО, НО НЕ ПРОТЕСТИРОВАНО |
| Docker clean deployment/restart/volumes | ТРЕБУЕТ ВНЕШНЕГО ОБОРУДОВАНИЯ ИЛИ ДОСТУПА |
| GitLab pipeline | РЕАЛИЗОВАНО, НО НЕ ПРОТЕСТИРОВАНО |
| Физическая Arduino Nano/GY-SHT30-D | ТРЕБУЕТ ВНЕШНЕГО ОБОРУДОВАНИЯ ИЛИ ДОСТУПА |

## Запуск и проверка следующего этапа

Следуйте [LOCAL_SETUP.md](LOCAL_SETUP.md): подготовьте .env и локальные TLS-сертификаты,
после установки Docker выполните `docker compose config -q`,
`docker compose up --build -d`, `docker compose ps -a`, `docker compose logs --tail=100`.
В текущей WSL команда config завершилась кодом 127: `docker: command not found`.
Остальные container-команды здесь не запускались; состояния контейнеров нет.
Рабочие БД/volumes не менялись, тесты удаляли только собственные временные схемы.

Следующая обязательная проверка — отдельный Compose project без удаления рабочих
volumes: pg_extension, timescaledb_information.hypertables, insert/read/delete,
time_bucket и EXPLAIN ANALYZE, затем restart и проверка сохранённых измерений/jobs.
Единственный API-тест time_bucket пока исключён из нативного прогона.

## Файлы текущего этапа

Новые файлы:

- [bearer_token.h](common/crypto/bearer_token.h) — строгий формат device bearer.
- [device_credentials.sql](iot-core/db/device_credentials.sql), [telemetry_rule_jobs.sql](iot-core/db/telemetry_rule_jobs.sql) — добавочные миграции.
- [rule_evaluation_repository.h](iot-core/src/repositories/rule_evaluation_repository.h), [rule_evaluation_repository.cpp](iot-core/src/repositories/rule_evaluation_repository.cpp) — claim/mark/fencing.
- [RuleEvaluationService.h](iot-core/src/services/RuleEvaluationService.h), [RuleEvaluationService.cpp](iot-core/src/services/RuleEvaluationService.cpp) — inline и фоновое восстановление.
- [DeviceToken.vue](front/src/components/DeviceToken.vue) — одноразовый UI токена.
- [device_token_tests.cpp](tests/api/device_token_tests.cpp), [adapter_backpressure_test.py](tests/adapter_backpressure_test.py) — parser и перегрузка.
- [CMakeLists.txt](tests/rule_evaluation/CMakeLists.txt), [rule_evaluation_tests.cpp](tests/rule_evaluation/rule_evaluation_tests.cpp) — 15 DB-тестов очереди.

Изменённые файлы:

- [.gitlab-ci.yml](.gitlab-ci.yml), [docker-compose.yml](docker-compose.yml) — подключение тестов и миграций.
- Core: [CMakeLists.txt](iot-core/CMakeLists.txt), [main.cpp](iot-core/src/main.cpp), [device.h](iot-core/src/models/device.h).
- Репозитории: [device_repository.h](iot-core/src/repositories/device_repository.h), [device_repository.cpp](iot-core/src/repositories/device_repository.cpp), [telemetry_repository.h](iot-core/src/repositories/telemetry_repository.h), [telemetry_repository.cpp](iot-core/src/repositories/telemetry_repository.cpp).
- Маршруты: [device_routes.h](iot-core/src/routes/device_routes.h), [device_routes.cpp](iot-core/src/routes/device_routes.cpp).
- Правила: [rule_engine.h](iot-core/src/services/rule_engine.h), [rule_engine.cpp](iot-core/src/services/rule_engine.cpp).
- Adapter: [main.cpp](http-adapter/src/main.cpp) — authentication, bounded workers и drain.
- UI: [App.vue](front/src/App.vue), [DeviceEditor.vue](front/src/components/DeviceEditor.vue), [device-config.js](front/src/device-config.js), [style.css](front/src/style.css).
- Клиенты: [serial_to_http.py](examples/serial_to_http.py), [iot2.postman_collection.json](postman/iot2.postman_collection.json), [notifications.postman_collection.json](postman/notifications.postman_collection.json).
- Тесты: [CMakeLists.txt](tests/api/CMakeLists.txt), [api_tests.cpp](tests/api/api_tests.cpp), [repository_tests.cpp](tests/postgres/repository_tests.cpp).
- Документация: [README.md](README.md), [LOCAL_SETUP.md](LOCAL_SETUP.md), [MERGE_NOTES.md](MERGE_NOTES.md), [DEVELOPMENT_STATUS.md](DEVELOPMENT_STATUS.md), [Core README](iot-core/README.md), [RULES.md](iot-core/RULES.md), [Adapter README](http-adapter/README.md), [Frontend README](front/README.md), [NOTIFICATIONS.md](postman/NOTIFICATIONS.md).
