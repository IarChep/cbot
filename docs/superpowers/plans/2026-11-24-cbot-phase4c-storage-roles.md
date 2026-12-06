---
description: "Хранилища по ролям и нативные драйверы; закрыт после задачи 7, продолжен планом 2026-11-25-cbot-storage-plugins."
status: superseded
---

# Этап 4c: хранилища по ролям, нативные драйверы, проверка SQL и конфига — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом. Журнал — раздел «Журнал» в конце файла.

**Goal:** у бота несколько хранилищ по ролям (`default`, `cache`, `persistent`, свои), открываемых по
URL на каждом шарде; Postgres и новый MySQL/MariaDB работают прямо в цикле событий (без пула
потоков), с пулом соединений и pipeline; Redis — с конвейером и pub/sub; KV получает пакетные
операции и сравнение-с-заменой по версии (основа менеджеров 4d); число `?` в SQL проверяется при
компиляции; конфиг проверяется по структуре со всеми ошибками сразу и переопределяется переменными
окружения.

**Architecture:**
- провайдер = `{kv, sql}` по схеме URL из реестра `register_scheme` (встроенные: `memory`, `sqlite`,
  `postgres`, `mysql`, `redis`, `tiered`); фабрика вызывается на каждом шарде;
- `sql_backend::exec` становится асинхронным; `sql_store` держит пул соединений (`?pool=N`);
  SQLite — через `offload`, Postgres и MySQL — нативно через новое `net::wait_fd`;
- роли разрешаются из конфига (`storage_roles`), бот открывает каждый различный URL один раз на шард,
  `services` хранит роли; `c.db("cache")`, модули — `storage::role<"cache">&`;
- проверка конфига — обход рефлексией по `cbot::config` (и наследнику) и по `config` модулей.

**Tech Stack:** C++26, GCC 16.2.1, libpq 18 (pipeline mode), MariaDB Connector/C 3.4.10
(`mariadb-libs`, неблокирующий API `*_start`/`*_cont`), свой RESP-клиент, SQLite.

**Spec:** `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`, части E, I.3, I.8 и строка 4c
«Порядка работ». Перед планом: ревью `docs/superpowers/reviews/2026-11-24-cbot-phase4b-review.md`.

## Для нового исполнителя (читать первым)

**Состояние на момент написания (2026-11-24):** ветка `feat/phase4`, HEAD `fdb3928`; `ctest --preset
openssl` — 82/82, ASan/TSan — 0 отчётов. Опциональные объекты Bot API уже `cbot::boxed<T>`.

**Первое действие:** найти первую задачу с неотмеченными шагами и продолжить с неё; прочитать её
«Files» и код, который она меняет.

**Окружение:** как в плане 4b (раздел «Окружение»): `-j12` для `openssl`, `-j8` для санитайзеров, все
каталоги сборок на `/mnt/pmb/cbot-build`, `lib/tools/build.sh` при сбое ninja, длинные сборки в
фоне, `sudo` делает пользователь. Подводные камни GCC 16 — `CLAUDE.md` («Compiler gotchas») и план
4b (там же; особенно: тела корутин — только в `.cpp`; рефлексия-переменная в корутине — нельзя;
`consteval`-ошибку не видит `requires` — «не компилируется» проверяется отдельной компиляцией,
задача 13).

**Ритм сборки (решение пользователя):** в задаче — только затронутые цели; полный `lib` + `bot` +
`ctest` — на контрольных точках (после задач 6, 9, 12) и в приёмке, в фоне.

**Карта кода (то, что меняется):**
- `lib/src/storage/storage.cppm` — `kv_store`, `sql_database`, `kv_opts`, `sql_value`, `sql_result`;
- `lib/src/storage/sql_store.cppm/.cpp` — KV поверх SQL, транзакции, `lease` (сейчас одно
  соединение, `async_mutex conn_`), `sql_backend` (синхронный `exec`), `run()` = `run_blocking`;
- `lib/src/storage/sqlite.cpp` (кэш выражений, ревью 4b), `postgres.cpp` (блокирующий libpq через
  `run_blocking`, `to_dollar_params`), `redis.cppm/.cpp` (одно соединение, команды по очереди),
  `memory.cpp` (раздел на шард, `on_shard`), `shard_sql.cpp` (`"memory"` при N > 1: SQL шарда 0);
- `lib/src/storage/open.cpp` — `open_storage(url)`, `storage_kinds()`, `parse_redis_url`;
- `lib/src/storage/database.cppm` — фасад `database` (типизированный KV, `query/one/exec/insert`,
  `tx`, `migrate`);
- `lib/src/net/linux/socket_posix.cpp` — анонимный `readiness` (epoll, таймаут, остановка) — основа
  `net::wait_fd`; `lib/src/net/win/socket_win.cpp` — Windows-путь;
- `lib/src/app/config.cppm/.cpp` — `config`, `validate`, `parse_config<T>`, `CBOT_*`;
- `lib/src/app/bot.cpp` — `serve_shard`: открытие хранилища (особый случай `"memory"` при N > 1),
  `services{.db = &db}`; `lib/src/bot/context.cppm` — `services`, `context::db()`;
- `lib/src/modules/inject.cppm` — `shard_env{.db}`, `resolve<P>` (DI), `config<M>()`;
- `lib/src/json/json.cppm` — трейты (`is_optional`, `nullable`, `read_variant`, `kind_matches`);
- `lib/tests/kv_checks.cppm/.cpp` — общий контракт KV/`sql_store`; `test_storage`,
  `test_database`, `test_postgres` (временный кластер `initdb`/`pg_ctl`), `test_redis` (поддельный
  сервер `fake_redis`), `test_config`.

**Соглашения тестов:** как в плане 4b (один файл на тему, `expect`, «N checks, M failed», RED →
GREEN, без живых кадров в конце). Временные серверы — как `test_postgres`: при отсутствии бинарника
тест печатает «… not found: skipping» и проходит.

**Когда остановиться и спросить пользователя:**
- решение противоречит «Решениям пользователя» спеки;
- проба задачи 0 не подтверждает неблокирующий MariaDB (тогда MySQL — через `offload`, как SQLite);
- нужен пакет, которого нет (`mariadb`, `valkey` — шаг 1 задачи 0);
- замер задачи 7 показывает, что нативный Postgres медленнее нынешнего блокирующего.

**Что проверено, а что нет:**
- проверено (2026-11-24, `lib/tools/probes/phase4c/pgnb.cpp`, временный кластер PG 18 на 54330):
  неблокирующий libpq поверх ожидания готовности `PQsocket` (`PQconnectStart/Poll`,
  `PQsendQueryParams`, `PQflush`, `PQconsumeInput`, `PQisBusy`) работает; pipeline mode — 29,1 мкс на
  запрос против 65,0 по одному на localhost (×2,2; по сети выигрыш больше);
- проверено: в `libmariadb.so` 3.4.10 есть `mysql_real_connect_start`, `mysql_real_query_start`,
  `mysql_stmt_execute_start`, `mysql_get_socket`, `MYSQL_OPT_NONBLOCK`;
- проверено: `cbot.json` читает `std::variant` по виду значения (`kind_matches`), поэтому
  `std::variant<std::string, std::map<…>>` ляжет без тегов, если добавить `std::map` (задача 2);
- проверено (4b, `probes/phase4b/trform.cpp`): `consteval`-конструктор параметра проверяет строку
  при компиляции и через импорт модуля; `requires` такую ошибку не видит;
- **не** проверено: неблокирующий MariaDB на живом сервере (нет `mariadbd`) — задача 0;
  pub/sub и конвейер на настоящем Redis (нет `valkey-server`) — задача 0 ставит.

## Решения пользователя (не переспрашивать)

Из спеки: провайдеры — виртуальные интерфейсы (E.1); роли и `tiered` (E.2); Postgres/MySQL прямо в
loop, SQLite через `offload`, при TLS у MySQL — `offload` (E.3); память шардирована по ключу с
подсказкой (E.4, уже есть); проверка `?` при компиляции и `dynamic_sql` (I.3); проверка конфига по
структуре, `strict_config`, `range/required/secret`, `@file:`, `CBOT__A__B` (I.8); санитайзеры —
критерий приёмки; Linux — цель, Windows-путь существует, но не собирается.

## Решения исполнителя в этом плане (на проверку пользователю)

1. **`sql_backend::exec` асинхронный, пул — в `sql_store`.** `task<sql_result> exec(...)`; SQLite
   заворачивает синхронный вызов в `offload`, Postgres/MySQL — нативно. `sql_store` держит
   `std::vector<std::unique_ptr<sql_backend>>` (размер `?pool=N`, по умолчанию 1 на шард) и
   `semaphore`; `lease` — индекс соединения; транзакция держит своё. KV поверх SQL и миграции общие
   для всех диалектов.
2. **Версии KV.** У каждой записи — `std::uint64_t version`, растёт при каждой записи (`set`, `incr`,
   `compare_and_set`); `get_versioned(key) -> optional<versioned>`;
   `compare_and_set(key, expected, json, ttl) -> bool`, где `expected == 0` — «ключа нет». В
   базовом классе CAS бросает `storage_error("… does not support compare_and_set")`, флаг
   `capability::cas` в `capabilities()`; реализации: память, SQL (`UPDATE … WHERE version = ?`), Redis
   (скрипт Lua `EVAL`). `get_many`/`set_many` — по умолчанию цикл в базовом классе.
3. **Windows:** `net::wait_fd` там — `offload` с `WSAPoll` (поток пула на время ожидания). Путь
   существует, но не оптимален; Linux — epoll.
4. **MySQL** — через подготовленные выражения (`mysql_stmt_*_start/_cont`: `?` родные, без
   экранирования строк); схемы `mysql://` и `mariadb://`; ключ KV — `VARCHAR(255)`.
5. **`tiered:cache+persistent`** — TTL кэша `?ttl=300` (секунд) по умолчанию; только KV.
6. **`storage::role<"name">`** — класс со ссылкой на `database` (`operator->`, `operator*`,
   неявное приведение к `database&`); DI шарда делает по объекту на имя.
7. **`CBOT__A__B`**: сегменты в нижний регистр (`CBOT__STORAGE__CACHE` → `storage.cache`); строковое
   поле получает текст как есть, остальные — разбор JSON. `@file:` — только у `[[=cbot::secret]]`.
8. **Тесты «не компилируется»** — цели `EXCLUDE_FROM_ALL` и тест ctest, собирающий цель с
   `PASS_REGULAR_EXPRESSION` по тексту ошибки (стандартный приём CMake).

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски.
- Анти-цели спеки: нет блокирующих вызовов в потоке шарда (DNS, `connect`, запросы — только через
  `wait_fd` или `offload`); нет `std::function`/виртуальных вызовов в диспетчеризации обновлений
  (провайдеры виртуальные — это E.1, не диспетчер).
- Сообщения об ошибках с URL не содержат пароль (как `parse_redis_url`: «называть часть, а не URL»).
- Внешние данные (ответы серверов, конфиг, переменные окружения) — обычные проверки и
  `storage_error`/`config_error`, не контракты.
- Корутина, остановленная во время запроса (stopped), не оставляет соединение посреди протокола:
  такое соединение закрывается и открывается заново при следующем захвате.
- Приёмка задачи: `openssl` зелёный по затронутым тестам; на контрольных точках — полный прогон;
  в задаче 16 — H.6 (asan, tsan, hardened: 0 отчётов).

## Review Focus

1. Сервер Postgres/MySQL перезапущен посреди работы — ожидаемо: запрос «в полёте» получает
   `storage_error`, следующий — переподключается и проходит → задачи 7, 8 (тест: `pg_ctl restart`).
2. Обработчик остановлен (лимит времени, отмена) во время запроса — ожидаемо: соединение не
   отдаётся следующему запросу в полусостоянии; следующий запрос проходит → задачи 6–8.
3. Пул исчерпан транзакциями, а внутри `db.tx` вызван `c.db()` — ожидаемо: ошибка после
   `busy_timeout` с подсказкой, не вечное ожидание → задача 6.
4. Роли: цикл (`a → b → a`), ссылка на несуществующую роль, `tiered:` на роль без KV, опечатка в
   схеме — ожидаемо: ошибка старта с путём (`storage.cache: …`) → задачи 10, 14.
5. Опечатка в ключе конфига, `CBOT__` на несуществующий путь, секрет в логе — ожидаемо:
   предупреждение / ошибка со списком / маска `***` → задача 14.

---

### Task 0: окружение и пробы

**Files:** Create `lib/tools/probes/phase4c/mariadb_nb.cpp`, `lib/tools/probes/phase4c/README.md`
(команды и результаты обеих проб); `pgnb.cpp` уже есть.

- [x] **Шаг 1.** Попросить пользователя одной командой: `sudo pacman -S mariadb valkey`. Проверить
  `command -v mariadb-install-db mariadbd valkey-server`.
- [x] **Шаг 2.** Временный MariaDB: `mariadb-install-db --no-defaults --datadir=$D --auth-root-
  authentication-method=normal`, затем `mariadbd --no-defaults --datadir=$D --port=33069
  --bind-address=127.0.0.1 --socket=$D/sock --skip-grant-tables &`; подобрать рабочие флаги и
  записать в README.
- [x] **Шаг 3: проба `mariadb_nb.cpp`** (как `pgnb.cpp`, на `poll()`): `MYSQL_OPT_NONBLOCK`,
  `mysql_real_connect_start/_cont` по IP `127.0.0.1`, `mysql_stmt_prepare/execute/store_result
  _start/_cont` с `?`-параметром, чтение строк; 2000 `INSERT … ON DUPLICATE KEY UPDATE` — мкс на
  запрос. Успех: все результаты верны, и `_start` хотя бы раз вернул «ждать» (≠ 0) — значит, вызов не
  блокировался (`strace` здесь не установлен). Провал → «остановиться и спросить».
- [x] **Шаг 4.** `valkey-server --port 63799 --save "" &`: `redis-cli`-подобная проверка не нужна —
  достаточно, что сервер стартует; записать команду в README.
- [x] **Шаг 5.** Коммит `chore(probes): phase 4c probes — libpq non-blocking and pipeline, MariaDB non-blocking`.

### Task 1: `net::wait_fd` — ожидание готовности любого дескриптора

**Files:** Modify `lib/src/net/socket.cppm` (объявление), `lib/src/net/linux/socket_posix.cpp`
(вынести `readiness` в реализацию `wait_fd`), `lib/src/net/win/socket_win.cpp`; Test
`lib/tests/test_socket.cpp`.

- Produces: `enum class io { read = 1, write = 2 }` (побитовое «или»);
  `task<io> wait_fd(std::intptr_t fd, io want, std::chrono::milliseconds timeout = {})` в
  `cbot::net` — возвращает, что готово; таймаут — `net_error(timed_out)`; остановка — stopped (как
  у сокетов). Дескриптор, ожидаемый в `wait_fd`, не должен одновременно ждать в `tcp_socket`.
- [x] **Шаг 1: RED** `test_socket`: `socketpair`: запись в один конец → `wait_fd(other, io::read)`
  возвращает `io::read`; без записи с таймаутом 20 мс → `net_error`; ребёнок области, ждущий
  `wait_fd`, остановлен `request_stop` → область завершается, кадров не остаётся.
- [x] **Шаг 2: GREEN.** Linux — нынешний `readiness` (EPOLLONESHOT); `tcp_socket` пользуется им же.
  Windows — `offload` + `WSAPoll` (решение 3), компилируемость сверить по
  `/mnt/windows/msys64/ucrt64/include`.
- [x] **Шаг 3.** Коммит `feat(net): wait_fd — readiness of any descriptor in the event loop`.

### Task 2: `std::map` в `cbot.json`

**Files:** Modify `lib/src/json/json.cppm`; Test `lib/tests/test_json.cpp`.

- Produces: `std::map<std::string, V>` читается из объекта JSON и пишется в объект; `kind_matches`
  для него — объект, так что `std::variant<std::string, std::map<std::string, std::string>>` читает
  и строку, и объект.
- [x] **Шаг 1: RED → GREEN:** круг `{"a":1,"b":2}` ↔ `map<string,int>`; вариант строки и объекта;
  ошибка пути `x.b: expected integer`. Коммит `feat(json): std::map<std::string, V> as a JSON object`.

### Task 3: контракт провайдера (E.1) — URL, реестр схем, возможности

**Files:** Create `lib/src/storage/provider.cppm` (`cbot.storage.provider`); Modify
`lib/src/storage/storage.cppm` (`capability`, `capabilities()`), `open.cpp` (встроенные схемы через
реестр), `lib/CMakeLists.txt`; Test `lib/tests/test_database.cpp`.

- Produces:
  - `struct url { std::string scheme, user, password, host; std::uint16_t port = 0; std::string path;
    std::map<std::string, std::string> query; std::string text; }` и `url parse_url(std::string_view)`
    (ошибки — `config_error`, текст без пароля); `memory`, `sqlite:<path>`, `tiered:a+b` — без `//`;
  - `struct provider { std::shared_ptr<kv_store> kv; std::shared_ptr<sql_database> sql; }`;
  - `using provider_factory = std::function<task<provider>(const url&)>`;
    `void register_scheme(std::string scheme, provider_factory f)` (до запуска шардов; повтор —
    `std::logic_error`); `std::vector<std::string> storage_schemes()`;
    `task<provider> open_provider(std::string_view url)` — неизвестная схема → `config_error`
    «storage "x" is not available (memory, sqlite, postgres, mysql, redis, tiered)»;
  - `enum class capability : std::uint32_t { ttl = 1, cas = 2, pubsub = 4 }`,
    `virtual std::uint32_t kv_store::capabilities() const { return 0; }`;
  - `open_storage(url)` остаётся и возвращает `database(p.kv, p.sql)`.
- [x] **Шаг 1: RED:** `parse_url("postgres://u:secret@h:5433/db?pool=4")` — поля; ошибка разбора не
  содержит `secret`; своя схема `mydb` регистрируется и открывается; неизвестная — текст со списком.
- [x] **Шаг 2: GREEN.** `parse_redis_url` → поверх `parse_url`. Коммит
  `feat(storage): provider contract — URL, scheme registry, capabilities`.

### Task 4: KV — пакеты и сравнение-с-заменой по версии

**Files:** Modify `storage.cppm`, `memory.cpp`, `sql_store.cpp` (колонка `version` через миграцию
`ALTER TABLE cbot_kv ADD COLUMN version BIGINT NOT NULL DEFAULT 1`, как добавлялась `expires_at`),
`redis.cpp`, `shard_sql.cpp`, `database.cppm` (типизированные обёртки); Test `kv_checks.cppm/.cpp`.

- Produces (в `kv_store`):
  - `struct versioned { std::string json; std::uint64_t version; };`
  - `virtual task<std::vector<std::optional<std::string>>> get_many(std::vector<std::string> keys, kv_opts = {})`
    и `virtual task<void> set_many(std::vector<std::pair<std::string, std::string>> items,
    std::chrono::seconds ttl = {}, kv_opts = {})` — по умолчанию цикл;
  - `virtual task<std::optional<versioned>> get_versioned(std::string key, kv_opts = {})`;
  - `virtual task<bool> compare_and_set(std::string key, std::uint64_t expected, std::string json,
    std::chrono::seconds ttl = {}, kv_opts = {})` (решение 2);
  - `database`: `get_versioned<T>`, `compare_and_set<T>`, `get_many<T>`.
- [x] **Шаг 1: RED** в `check_kv` (общий для всех): версия растёт на каждой записи; `CAS(k, 0, …)` на
  отсутствующий → `true`, повтор → `false`; `CAS` со старой версией → `false`, с текущей → `true`;
  истёкший ключ — как отсутствующий; `get_many` с пропусками сохраняет порядок; 100 параллельных
  «прочитать версию → CAS → повторить при `false`» на одном ключе дают ровно +100 (N = 1 и N = 4 для
  памяти).
- [x] **Шаг 2: GREEN** для памяти, SQL, Redis (`EVAL` с `GET`/версией в хэше `HSET k v json ver n`;
  формат хранения Redis меняется — значения прежнего формата читаются как версия 1). Коммит
  `feat(storage): versioned KV with compare_and_set; get_many/set_many`.

### Task 5: SQL — диалект и пачка запросов

**Files:** Modify `storage.cppm`, `sql_store.cppm/.cpp`, `shard_sql.cpp`; Test `kv_checks`
(`check_store`).

- Produces: `enum class sql_dialect { sqlite, postgres, mysql }`, `virtual sql_dialect
  sql_database::dialect() const = 0`; `struct sql_statement { std::string sql; std::vector<sql_value>
  params; }`; `virtual task<std::vector<sql_result>> pipeline(std::vector<sql_statement>)` — по
  умолчанию по одному; ошибка одного — `storage_error` с индексом, остальные после него не
  выполняются. `sql_backend::is_postgres()` заменяется на `dialect()`.
- [x] **Шаг 1: RED → GREEN:** `pipeline` из 3 запросов возвращает 3 результата по порядку; ошибка во
  втором — `storage_error` с «statement 2»; `dialect()` SQLite. Коммит
  `feat(storage): SQL dialect and pipelined statements`.

### Task 6: асинхронный `sql_backend` и пул соединений

**Files:** Modify `sql_store.cppm/.cpp`, `sqlite.cpp`, `postgres.cpp` (пока прежний блокирующий
вызов внутри `offload`); Test `kv_checks` (`check_store`), `test_database`.

- Produces: `virtual task<sql_result> sql_backend::exec(std::string sql, std::vector<sql_value>)`;
  `virtual task<void> sql_backend::reset()` (переподключение); `sql_store(std::vector<std::unique_ptr
  <sql_backend>> pool)`; `lease` захватывает свободное соединение (`semaphore` + список свободных);
  остановленный во время `exec` захват помечает соединение «сломанным», и следующий захват делает
  `reset()` (Global Constraints).
- [x] **Шаг 1: RED:** пул 3 с поддельным `sql_backend` (тестовый, ждёт `event`): три запроса идут
  параллельно, четвёртый ждёт; транзакция держит одно соединение до конца; остановка запроса посреди
  `exec` → следующий захват этого соединения вызывает `reset()`; вложенный `c.db()` при пуле из 1 и
  открытой транзакции — ошибка после `busy_timeout` (Review Focus 3).
- [x] **Шаг 2: GREEN.** Коммит `refactor(storage): async SQL backends and a connection pool`.
- [x] **Шаг 3: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне.

### Task 7: нативный Postgres в цикле событий

**Files:** Modify `lib/src/storage/postgres.cpp/.cppm`; Test `lib/tests/test_postgres.cpp`.

- Produces: `open_postgres(url)`: `?pool=N` соединений; подключение — `PQconnectStart/Poll` +
  `wait_fd`; запрос — `PQsendQueryParams` + `PQflush`/`PQconsumeInput`/`PQisBusy` + `wait_fd`
  (по образцу `probes/phase4c/pgnb.cpp`); `pipeline()` — pipeline mode (`PQenterPipelineMode`,
  `PQpipelineSync`, `PGRES_PIPELINE_ABORTED` → `storage_error` с индексом); оборванное соединение —
  `storage_error`, затем `reset()` через `PQresetStart/Poll`. Windows — прежний блокирующий путь в
  `offload` (решение 3).
- [x] **Шаг 1: RED** в `test_postgres`: весь `check_kv`/`check_store`; `pool=4` — 4 запроса `SELECT
  pg_sleep(0.2)` параллельно < 0,5 с; `pipeline` из 100 — один результат на запрос; `pg_ctl restart`
  посреди работы → один `storage_error`, потом успех (Review Focus 1); остановка запроса → следующий
  проходит (Review Focus 2).
- [x] **Шаг 2: GREEN.** Замер: 2000 `incr` — нативный против прежнего (`run_blocking`); медленнее →
  «остановиться и спросить». Коммит `feat(storage): native non-blocking PostgreSQL with a pool and pipeline mode`.

### Task 8: MySQL/MariaDB (новый)

**Files:** Create `lib/src/storage/mysql.cppm/.cpp` (`cbot.storage.mysql`); Modify `open.cpp`,
`lib/CMakeLists.txt` (`CBOT_WITH_MYSQL`, `find_library(mariadb)` и `/usr/include/mysql`), `sql_store.cpp`
(диалект `mysql` в KV: `VARCHAR(255)` ключ, `ON DUPLICATE KEY UPDATE`, `incr` и `CAS` в транзакции);
Create Test `lib/tests/test_mysql.cpp` (временный сервер по README задачи 0, порт 33069).

- Produces: `task<std::shared_ptr<sql_store>> open_mysql(const url&)`: имя хоста — нашим
  `net::resolve`, подключение по IP; без `?ssl` — неблокирующий API + `wait_fd`; с `?ssl=1` —
  блокирующий API в `offload` (E.3: CONC-594); `?pool=N`.
- [ ] **Шаг 1: RED:** весь `check_kv`/`check_store` на MariaDB; `?` в строковом литерале не
  считается параметром; перезапуск сервера → один `storage_error`, затем успех.
- [ ] **Шаг 2: GREEN.** Коммит `feat(storage): MySQL/MariaDB on the non-blocking Connector/C API`.

### Task 9: Redis — конвейер и pub/sub

**Files:** Modify `lib/src/storage/redis.cppm/.cpp`; Test `test_redis` (поддельный сервер +
настоящий `valkey-server`, если установлен).

- Produces: команды без ожидания ответа предыдущей (очередь ожидающих, ответы по порядку);
  `get_many` — `MGET`, `set_many` — конвейер `SET`; `task<subscription> subscribe(std::string channel,
  std::move_only_function<void(std::string)> on_message)` на отдельном соединении,
  `task<void> publish(channel, text)`; `capabilities()` = `ttl | cas | pubsub`.
- [ ] **Шаг 1: RED:** 1000 `incr` из 50 задач одновременно — итог 1000, порядок ответов верный;
  `publish` → подписчик получает; разрыв соединения при 10 командах в полёте — все 10 получают
  `storage_error`.
- [ ] **Шаг 2: GREEN.** Коммит `feat(storage): Redis pipelining and pub/sub`.
- [ ] **Шаг 3: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне.

### Task 10: роли в конфиге (E.2)

**Files:** Modify `lib/src/app/config.cppm/.cpp`; Test `lib/tests/test_config.cpp`.

- Produces: `config::storage` — `std::variant<std::string, std::map<std::string, std::string>>`
  (строка = роль `default`); `std::map<std::string, std::string> storage_roles(const config&)` —
  итоговые URL: ссылка на роль разрешается, `cache` по умолчанию `"memory"`, `persistent` —
  `default`; `CBOT_STORAGE` задаёт `default`. Ошибки (`config_error`): цикл с цепочкой
  (`storage: a -> b -> a`), ссылка на неизвестную роль, нет `default`, неизвестная схема
  (`storage.cache: unknown scheme "redls" (expected: …)`).
- [ ] **Шаг 1: RED → GREEN:** строковая форма; объект с `persistent: "default"`; цикл; опечатка в
  схеме; `"memory"` + `sqlite::memory:` при `threads > 1` — прежняя ошибка, теперь для любой роли.
  Коммит `feat(config): storage roles`.

### Task 11: роли во время работы

**Files:** Modify `lib/src/app/bot.cpp` (`serve_shard`, `shard_parts`), `lib/src/bot/context.cppm/.cpp`
(`services::roles`, `context::db(std::string_view)`), `lib/src/modules/inject.cppm` (DI `role<N>`),
Create `lib/src/storage/role.cppm` (`storage::role<N>`); `lib/src/testing/fake_bot.cpp` (роль
`default` = память); Test `test_bot`, `test_modules`.

- Produces:
  - каждый различный URL открывается один раз на шард; роль с URL `"memory"` при N > 1 — общий
    шардированный KV (как сейчас `p.memory` + `shard_view`);
  - `services`: `std::span<const std::pair<std::string_view, storage::database*>> roles`;
    `storage::database& context::db(std::string_view role)` — неизвестная роль →
    `storage_error("no storage role 'x' (configured: default, cache, persistent)")`;
  - `template <fixed_name N> class role` (`fixed_name` — структурный тип со строкой, NTTP) в
    `cbot::storage`; DI в `shard_set::resolve`: `role<N>&` → объект на шард (как `provided_`);
    неизвестное имя — `config_error` при старте с именем модуля.
- [ ] **Шаг 1: RED → GREEN:** `c.db("cache")` и `c.db()` — разные хранилища при двух ролях; модуль с
  `storage::role<"cache">&` получает кэш своего шарда (N = 4, адреса по шардам); модуль с
  `role<"nope">&` — ошибка старта. Коммит `feat(bot): storage roles at run time — c.db("cache"), role<"x">&`.

### Task 12: `tiered:cache+persistent`

**Files:** Create `lib/src/storage/tiered.cppm/.cpp`; Modify `open.cpp`; Test `test_database`.

- Produces: схема `tiered:<роль кэша>+<роль хранилища>` (`?ttl=300`): `get` — кэш, промах →
  хранилище → запись в кэш с TTL; `set/remove/incr/CAS` — в хранилище, затем обновление (или
  удаление) в кэше; `scan` — из хранилища; `capabilities()` — как у хранилища. Роли разрешаются до
  открытия (задача 10); роль без KV — ошибка старта.
- [ ] **Шаг 1: RED → GREEN:** `check_kv` на `tiered:memory+sqlite`; запись мимо кэша (прямо в
  хранилище) не видна до истечения TTL — документированное поведение. Коммит
  `feat(storage): tiered KV (cache over persistent)`.
- [ ] **Шаг 2: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне.

### Task 13: проверка `?` при компиляции (I.3)

**Files:** Modify `lib/src/storage/database.cppm`; Create `lib/tests/compile_fail/sql_count.cpp`,
`lib/tests/compile_fail/text_args.cpp` (тексты модулей 4b); Modify `lib/CMakeLists.txt` (цели
`EXCLUDE_FROM_ALL` + тесты с `PASS_REGULAR_EXPRESSION`, решение 8); Test `test_database`.

- Produces: `template <class... A> struct sql_text` с `consteval sql_text(const char (&)[N])` —
  считает `?` вне `'…'`, `"…"`, `--…\n`, `/*…*/`; несовпадение → ошибка компиляции с обоими числами
  (`"SQL has 2 placeholders, 1 argument given"` — через вызов не-`constexpr` функции с таким именем,
  как в `std::format`); `database::query/one/exec(sql_text<std::type_identity_t<A>...>, const A&...)`;
  `struct dynamic_sql { std::string text; }` — перегрузки с проверкой при выполнении
  (`storage_error`). Места библиотеки, собирающие SQL в рантайме, переходят на `dynamic_sql`.
- [ ] **Шаг 1: RED → GREEN:** счёт для `'a?b'`, `"c?"`, `-- ?\n`, `/* ? */`; `dynamic_sql` с неверным
  числом — `storage_error`; тесты «не компилируется»: `sql_count.cpp` (`db.one<int>("SELECT ?")` без
  аргумента) и `text_args.cpp` (`c.tr(&texts::title)` без аргумента). Коммит
  `feat(storage): SQL placeholders checked at compile time; dynamic_sql`.

### Task 14: проверка конфига по структуре (I.8)

**Files:** Create `lib/src/app/config_check.cppm` (`cbot.config.check`); Modify
`lib/src/app/config.cppm/.cpp` (`parse_config` через проверку), `lib/src/button/annotations.cppm`
или `config.cppm` (`required`, `secret`; `range` — уже есть), `lib/src/modules/inject.cppm`
(`config<M>()` через ту же проверку, путь `modules.<name>`); Test `test_config`.

- Produces: `template <class T> config_report<T> check_config(std::string_view json, const
  std::function<std::optional<std::string>(std::string_view)>& env, std::string_view prefix = "")`
  (тот же тип `env`, что у `parse_config`) — `template <class T> struct config_report { T value; std::vector<std::string>
  errors, warnings; }`: обход рефлексией (база — через `bases_of`, вложенные агрегаты, `map`, `vector`,
  `optional`): каждое поле разбирается отдельно, все ошибки с путём; неизвестный ключ —
  предупреждение (`strict_config: true` — ошибка); `[[=cbot::range(lo, hi)]]`, `[[=cbot::required]]`;
  `[[=cbot::secret]]` — значение `"@file:<path>"` читается из файла (без хвостового `\n`), в логах
  `***`; `CBOT__A__B` (решение 7) — несуществующий путь → ошибка; старые `CBOT_TOKEN`,
  `CBOT_STORAGE`, `CBOT_BUTTON_SECRET` остаются. `parse_config` бросает `config_error` со всеми
  ошибками (по строке на ошибку), предупреждения — в лог. `token`, `button_secret` — `secret`.
- [ ] **Шаг 1: RED → GREEN:** две ошибки сразу (`threads: …`, `storage.cache: …`); опечатка
  `"log_levle"` — предупреждение, со `strict_config` — ошибка; `@file:` для токена; `CBOT__STORAGE__
  CACHE=redis://h` → роль `cache`; `CBOT__NOPE=1` — ошибка; секции модулей проверяются с путём
  `modules.zeta.size`. Коммит `feat(config): schema check by reflection, all errors at once, env overrides`.

### Task 15: демо-бот и документы

**Files:** Modify `bot/config.example.json` (роли), `bot/src/handlers/stats.cpp` (счётчик — в
`c.db("cache")`: пример роли), `CLAUDE.md`, спека («Порядок работ» 4c — сделано, ссылка на план).

- [ ] **Шаг 1.** Бот собран, `ctest` бота зелёный; офлайн-проверка конфига `unshare -rn
  bot/build/openssl/cbot <config>`. Локальный `bot/config.json` пользователя (строка `storage`) не
  трогать — строковая форма совместима. Коммит `feat(bot): demo bot on storage roles`.

### Task 16: приёмка 4c (H.6)

- [ ] `openssl`, `openssl-asan`, `openssl-tsan` (`CBOT_TEST_THREADS=1` и `4`), `openssl-hardened`: все
  тесты зелёные, 0 отчётов; `test_postgres`, `test_mysql`, `test_redis` прошли с настоящими серверами
  (не «skipping»); бот собран, его `ctest` зелёный.
- [ ] Спека, `CLAUDE.md`, память — «4c done, next 4d». Коммит `chore(phase4c): acceptance`.

## Журнал

- 2026-11-24. План написан от кода на `fdb3928`. Пробы: `probes/phase4c/pgnb.cpp` (libpq
  неблокирующий и pipeline: 65,0 → 29,1 мкс на запрос, localhost). MariaDB и Valkey не установлены —
  задача 0.
- 2026-11-24, задача 0: пользователь поставил `mariadb` (13.0.2) и `valkey` (9.2.0). Проба
  `mariadb_nb.cpp`: неблокирующий API работает (каждый запрос хотя бы раз «ждал» сокет), 45,6–49,7 мкс
  на подготовленный upsert по одному. Команды временных серверов — `probes/phase4c/README.md`.
- Задача 3. Ruling: `url`, `provider`, `register_scheme`, `storage_schemes`, `open_provider` — в
  существующем модуле `cbot.storage.open`, а не в новом `cbot.storage.provider`: реестр обязан знать
  встроенные бэкенды, а импортирует их только этот модуль — цена ошибки: перенос объявлений в другой
  модуль. `storage_kinds()` удалён (заменён `storage_schemes()`, других пользователей не было).
  `open_provider` требует от провайдера KV (`database`, FSM и `c.db()` без него не работают).
- Задача 4. Ruling: версия = `max(старая + 1, сейчас в мкс)` (`storage::next_version`) во всех
  хранилищах; в памяти ещё и выше «отметки» раздела (много записей за одну мкс) — иначе ключ,
  удалённый и созданный заново, мог бы получить прежнюю версию (ABA, CAS прошёл бы по старому
  чтению) — цена ошибки: при переводе системных часов назад на время, большее чем шаг записи,
  версия пересозданного ключа может совпасть со старой. Ruling: в Redis значение осталось строкой
  (GET/SCAN без изменений), версия — в парном ключе `<ключ>\x1fv` с тем же TTL, все записи — Lua
  `EVAL`; поддельный сервер `test_redis` Lua не умеет, контракт KV для Redis гоняется на настоящем
  `valkey-server` (свободный порт, пропуск без бинарника) — цена: без Valkey контракт Redis не
  проверяется. Найдено (с фазы 2): `redis::command` повторяет команду после обрыва, считая все
  идемпотентными, а `INCRBY`/`EVAL` нет — повтор может прибавить дважды; исправить в задаче 9
  (переписывается слой команд).
- Автоматическое ревью безопасности после задачи 4 нашло в Redis две проблемы, обе исправлены
  (`fix(storage): Redis versions out of reach of user keys`): ключ с байтом 0x1F мог назвать
  ключ версии другого ключа (теперь такие ключи отвергаются), удаление значения и версии шло двумя
  командами (теперь один скрипт). Задача 5: `sql_backend::is_postgres()` заменён на `dialect()`.
- Задача 6. `semaphore::acquire_for(timeout)` добавлен (как `async_mutex::lock_for`). Ruling:
  `reset()` — чисто виртуальный и означает «вернуть соединение в чистое состояние без открытой
  транзакции»: у SQLite это `ROLLBACK`, если транзакция осталась открытой (иначе соединение после
  остановленной транзакции жило бы внутри `BEGIN`), у Postgres — переподключение. Откат остановленной
  транзакции (`tx_guard`) не шлёт `ROLLBACK` на соединение, прерванное посреди запроса: его закроет
  `reset()` при следующем захвате.
- Контрольная точка после задачи 6: `lib` 82/82 (после исправления теста: под CHAOS остановка
  приходила раньше, чем запрос начинался), бот 2/2.
- Задача 7. Ruling: `pipeline` — «всё или ничего» во всех хранилищах (в pipeline mode Postgres
  операторы до точки синхронизации — одна неявная транзакция; по умолчанию пачка идёт внутри
  `transaction()`, во вложенных представлениях транзакции — по очереди) — цена: кто ждал «предыдущие
  остаются применёнными», получит откат всей пачки. Имя хоста Postgres резолвится нами (`offload`) и
  передаётся libpq как `hostaddr`. Замер «нативный против прежнего» (шаг 2) не сделан — сделать в
  начале следующей сессии. Тесты: `test_postgres` 55/55 (пул 4, пачка 100, перезапуск сервера,
  остановка запроса), `test_storage` 159/159, `test_database` 42/42.
