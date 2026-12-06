---
description: "Провайдеры-концепты, коллекции, схема из типов, роли, `tiered`, `sqlite:cbot.db` по умолчанию, `?` и конфиг проверяются, `check_provider`; сделано 2026-12-04."
status: done
---

# Хранилища: плагины, коллекции, сохранность — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом. Журнал — раздел «Журнал» в конце файла.

**Goal:** провайдер базы — обычная структура, удовлетворяющая концептам граней (`sql`, `records`);
пул, транзакции, KV, версии, повторы, коллекции, схема и роли библиотека делает один раз для всех
баз; всё, что хранит библиотека, — переопределяемые коллекции; подтверждённая запись переживает
падение процесса.

**Architecture:** `lib/src/storage/` — только общие части (концепты, `op<R>`, ошибки, пул, SQL-движок,
синтез records из SQL, коллекции, схема, роли, фасад `database`); `lib/src/storage/providers/` —
все провайдеры (memory, sqlite, postgres, mysql, redis, tiered) и их регистрация. Общий код —
шаблоны над концептами; привязка роли из конфига — адаптер с vtable, который строит библиотека
(выбор один раз на операцию пользователя), статическая привязка и `with_db` — без косвенных вызовов.

**Tech Stack:** C++26, GCC 16.2.1, libpq 18 (pipeline mode), MariaDB Connector/C 3.4.10
(неблокирующий API), свой RESP-клиент, SQLite 3.54, Valkey 9.2 и MariaDB 13 для тестов.

**Spec:** `docs/superpowers/specs/2026-11-25-cbot-storage-plugins-design.md` (читать целиком; разделы
ниже ссылаются на него как «спека 4.3» и т. п.). Она заменяет часть E спеки фазы 4
(`2026-11-19-cbot-phase4-design.md`); части I.3 и I.8 той спеки реализуются здесь (задачи 21–22).
План 4c (`2026-11-24-cbot-phase4c-storage-roles.md`) закрыт после задачи 7; его задачи 8–16
поглощены этим планом.

## Для нового исполнителя (читать первым)

**Состояние на момент написания (2026-11-25):** ветка `feat/phase4`, HEAD `2e32a7e`. Последний
полный прогон — контрольная точка плана 4c после задачи 6 (lib 82/82, бот 2/2); после задачи 7
гонялись только `test_postgres` 55/55, `test_storage` 159/159, `test_database` 42/42.

**Первое действие:** найти первую задачу с неотмеченными шагами; прочитать её «Files» и код,
который она меняет. Перед задачей 1 — полный `lib` + `ctest` (база).

**Окружение:** `-j12` для `openssl`, `-j8` для санитайзеров; все каталоги сборок — на
`/mnt/pmb/cbot-build` (если `/mnt/pmb` не смонтирован — попросить пользователя: `sudo mount -o loop
/mnt/windows/nura/pmbootstrap.ext4 /mnt/pmb`); `lib/tools/build.sh <preset>` при сбое ninja после
правки интерфейса модуля; длинные сборки — в фоне; `sudo` делает пользователь. Временные серверы
Postgres/MariaDB/Valkey — команды в `lib/tools/probes/phase4c/README.md` и в тестах `test_postgres`,
`test_redis`. Бенчи — `openssl-release`, цель `bench_storage`, сравнения только в одном заходе с
чередованием и `uptime` (`CLAUDE.md`).

**Ритм сборки (решение пользователя):** в задаче — только затронутые цели; полный `lib` + `bot` +
`ctest` — на контрольных точках (после задач 8, 12, 19) и в приёмке, в фоне.

**Подводные камни GCC 16** (`CLAUDE.md`): тела корутин — только в `.cpp` (именованные шаблоны
корутин в интерфейсе работают, корутины-лямбды — нет); фигурные временные в циклящихся корутинах —
ICE; `consteval`-ошибку не видит `requires` (тесты «не компилируется» — отдельной целью, задача 21);
член, определённый в классе в интерфейсе модуля, не `inline` — горячие члены помечать `inline`;
`pre()` на шаблоне из модуля не проверяется — `contract_assert` в теле. Файлы с CRLF
(`database.cppm` и др.) — править Edit-инструментом или в двоичном режиме.

**Карта кода сейчас (что меняется):**
- `lib/src/storage/storage.cppm` — `kv_store`, `sql_database`, `kv_opts`, `capability`, `versioned`,
  `next_version`, `sql_value`, `sql_result`, `sql_dialect` (enum), `sql_statement`, `run_statements`;
- `sql_store.cppm/.cpp` — пул (`conn`, `lease`, `acquire`, `semaphore slots_`), транзакции
  (`tx_view`, `tx_guard`, `begin_tx/tx_query/end_tx`), KV поверх SQL (`cbot_kv`), `purge_loop`;
- `sqlite.cpp` (`sqlite_backend`, кэш выражений), `postgres.cpp` (нативный libpq, пул, pipeline,
  `to_dollar_params`), `redis.cppm/.cpp` (`redis` — одно соединение, Lua-версии в `<key>\x1fv`),
  `memory.cpp` (`memory_partition`, разделы по шардам, `on_shard`), `shard_sql.cpp` (`shard_view`,
  SQL шарда 0), `open.cpp` (`url`, `parse_url`, реестр `register_scheme`, `open_provider`,
  `open_storage`, `parse_redis_url`), `database.cppm/.cpp` (фасад: типизированный KV, `query/one/
  exec/insert`, `tx`, `migrate`, `sql_row`, `row_to`);
- потребители: `app/bot.cpp` (`serve_shard`: открытие, особый случай `"memory"` при N > 1,
  `migrate`, `jobs.attach`), `bot/context.cppm/.cpp` (`services::db`, `context::db()`, `fsm` —
  ключ `fsm:<chat>:<user>`, `user_data/chat_data` — `data_key<T>`), `bot/router.cpp:344` (запись
  кнопки `btn:`), `button/codec.cppm:165` (`key_name`), `bot/jobs.cppm/.cpp` (`job:<id>`, `scan`),
  `modules/inject.cppm` (`shard_env::db`, DI `storage::database&`), `testing/fake_bot.cpp`
  (`open_storage("memory")`, `shard_view`), `app/config.cppm/.cpp` (`config::storage` — строка);
- тесты: `lib/tests/kv_checks.cppm/.cpp` (`check_kv`, `check_kv_versions`, `check_store`),
  `test_storage` (память, sqlite, пул на поддельном бэкенде `gate_backend`), `test_database`,
  `test_postgres` (временный кластер, порт 54329), `test_redis` (поддельный сервер + настоящий
  `valkey-server`); `lib/bench/bench_storage.cpp`.
- `lib/src/core/task.cppm`: `promise_base { continuation, stop, parent, … }` — цепочка `parent`
  используется в задаче 20.

**Соглашения тестов:** как в планах 4b/4c: один файл на тему, `expect`, «N checks, M failed»,
RED → GREEN, временные серверы с «… not found: skipping». Новые цели добавлять в
`lib/CMakeLists.txt` через `cbot_test(...)` (флаги `CHAOS`, `SHARDS`, `WHEN`, `LABELS` — как у
соседей).

**Когда остановиться и спросить пользователя:**
- решение противоречит «Решениям пользователя» спеки;
- проба задачи 1 опровергает `op<R>` (ready-путь не быстрее кадра или ломает остановку) или метку
  транзакции в цепочке `parent`;
- провайдер Postgres после переноса медленнее базы задачи 1 более чем на 5 %;
- цель скорости спеки 9 не достигается и причина — в дизайне, а не в реализации.

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски; коммиты с
  `Co-Authored-By`-строками из системной подсказки; не пушить.
- Общий код (`lib/src/storage/*`, кроме `providers/`) не импортирует ни одного провайдера и не
  содержит веток «если это Postgres/Redis/память» (спека, анти-цели); список встроенных знает только
  `providers/builtin.cpp`.
- Автор плагина не пишет `virtual`: грани — концепты; адаптер привязки из конфига строит библиотека.
- Нет блокирующих вызовов в потоке шарда: DNS — `net::resolve` в `offload`, сокеты —
  `net::wait_fd`/`tcp_socket`, блокирующие библиотеки (SQLite, MySQL с `?ssl`) — `offload`.
- Экземпляр провайдера живёт на одном шарде; межшардовое — `on_shard` с `shard_transferable`.
- Успех записи = зафиксировано базой; повтор после обрыва — только по правилу спеки 4.6.
- Остановленный посреди запроса вызов не оставляет соединение посреди протокола (сброс при
  следующем захвате).
- Сообщения об ошибках с URL не содержат пароль.
- Схема: никогда `DROP`, смена типа или переименование без явной миграции (спека 6).
- Внешние данные (ответы серверов, конфиг, окружение) — проверки и `storage_error`/`config_error`,
  не контракты.
- Приёмка задачи: `openssl` зелёный по затронутым тестам; на контрольных точках — полный прогон; в
  задаче 25 — H.6 (asan, tsan с `CBOT_TEST_THREADS=1` и `4`, hardened — 0 отчётов).

## Review Focus

1. Сервер Postgres/MariaDB/Valkey перезапущен посреди работы: запрос «в полёте» без гарантии
   невыполнения — `unknown_outcome`, неидемпотентное (`add`, `create`, `replace`, SQL) **не**
   повторено, следующий вызов переподключается и проходит → задачи 7, 8, 11.
2. Обработчик остановлен (лимит времени, остановка бота) во время запроса или транзакции: соединение
   не отдаётся следующему в полусостоянии, транзакция откатана → задачи 4, 5.
3. `ask()` внутри `db.tx` (в том числе во вложенной вспомогательной корутине) — `std::logic_error`
   сразу, а не откат по таймауту; `ask()` в **другом** обработчике того же шарда, пока открыта
   чужая транзакция, работает (нет ложного срабатывания) → задача 20.
4. Поле структуры сменило тип при `schema: create` — старт падает с готовым SQL, база не тронута;
   лишние колонки пользователя в таблице — не ошибка `validate` → задача 16.
5. Процесс убит посреди диалога: на следующем старте хук `on_dialog_interrupted` вызван ровно один
   раз на диалог, отметка удалена, даже если хук бросил исключение; без хука — молча → задача 20.

---

### Task 1: база замеров и пробы

**Files:** Modify `lib/bench/bench_storage.cpp`; Create `lib/tools/probes/phase4c/opready.cpp`,
`lib/tools/probes/phase4c/txmark.cpp` (или строки в `bench_storage` и тест-проба — на выбор
исполнителя), Modify `lib/tools/probes/phase4c/README.md`.

- [x] **Шаг 1: база.** Полный `lib` + `bot` + `ctest` (`openssl`) в фоне — записать итог в «Журнал».
- [x] **Шаг 2: Postgres-база.** Режим `bench_storage --pg "<conninfo>"`: 2000 `incr` и 2000 `get`
  через нынешний `open_postgres` (временный кластер по README) — мкс на операцию, 3 прогона →
  «Журнал». Это база для «не медленнее» задачи 7 (замер «нативный против прежнего» плана 4c не
  делался; прежнего пути больше нет).
- [x] **Шаг 3: проба `op<R>`.** В `bench_storage` — строки `op_ready` и `op_task`: тот же `get`,
  возвращающий `op<opt_str>` (готовое значение / обёрнутый `task`), вызываемый из `cbot::task`.
  Успех: `op_ready` ≤ 1,5× строки `ready` (9,5 нс), `op_task` ≤ `static` + 3 нс. Плюс проверка:
  остановленный во время `op_task` вызов даёт stopped, исключение в ready-пути и в task-пути доходит
  до ожидающего.
- [x] **Шаг 4: проба метки транзакции.** Корутина A ставит флаг в своём `promise_base` и ждёт
  тело; тело вызывает вспомогательную корутину, которая проходит цепочку `parent` вверх и видит
  флаг; корутина B (другая задача того же цикла) флага не видит. Если в `promise_base` нет места
  без роста кадра — записать размер кадра до/после (`bench_task`) и решение в «Журнал».
- [x] **Шаг 5.** README проб дополнить; коммит `chore(probes): storage plugins — baselines, op<R>, tx mark`.

### Task 2: провайдеры — в `storage/providers/`

**Files:** `git mv` `lib/src/storage/{memory,sqlite,postgres,redis,shard_sql}.{cppm,cpp}` →
`lib/src/storage/providers/`; Modify `lib/CMakeLists.txt` (пути), `open.cpp` (импорты); модули
переименовать в `cbot.storage.providers.<имя>` (импорты в тестах, `fake_bot.cpp`, `bot.cpp`).

- Поведение не меняется; CRLF-файлы переносить `git mv` (содержимое не трогать, кроме строк модуля и
  импортов — Edit-инструментом).
- [x] **Шаг 1.** Перенос, сборка `lib`, `ctest` затронутых (`test_storage`, `test_database`,
  `test_redis`, `test_postgres`, `test_bot`) — зелёные. Коммит
  `refactor(storage): providers move to storage/providers`.

### Task 3: основа — `op<R>`, классы ошибок, концепты граней, диалект-данные

**Files:** Modify `lib/src/storage/storage.cppm`/`.cpp` (`cbot.storage`), `lib/src/core/error.cppm`
(`storage_error::code`); Create Test `lib/tests/test_storage_core.cpp`.

- Produces (в `cbot::storage`):
  - `template <class R> class op` — awaitable: `op(R)` готово (`await_ready() == true`), `op(task<R>)`
    ждёт; `op<void>` — готово по умолчанию; работает в `cbot::task` с остановкой и исключениями
    (по пробе задачи 1). `template <class A, class R> concept awaitable_of`.
  - `enum class storage_errc { unavailable, unknown_outcome, conflict, not_found, already_exists,
    constraint, invalid, timeout, unsupported, other }`; `storage_error(storage_errc, std::string)`,
    `storage_errc storage_error::code() const noexcept` (старый конструктор — `other`).
  - `struct capabilities { bool ttl, cas, atomic_batch, pubsub, pipeline; }` (constexpr-агрегат).
  - `struct sql_dialect` — `constexpr`-данные: `std::string_view name`; `enum class placeholders
    { question, dollar }`; `enum class upsert { on_conflict, on_duplicate_key }`; `bool returning`;
    `char quote`; имена типов `int_type`, `real_type`, `text_type`, `key_text_type` (MySQL:
    `VARCHAR(255)`); `prefix_match` (формат с `{col}`, `{arg}`: `starts_with({col}, {arg})` /
    `substr({col}, 1, length({arg})) = {arg}` / `{col} LIKE CONCAT({arg}, '%')` с экранированием —
    исполнителю); `begin`, `commit`, `rollback`; `bool supports_pipeline`. Старый `enum sql_dialect`
    удаляется.
  - `struct statement_ref { std::string_view text; std::uint32_t id = 0; }` (0 — разовый).
  - `template <class C> concept sql_connection` — `c.exec(statement_ref, std::span<const sql_value>)
    -> op<sql_result>`, `c.reset() -> op<void>`; необязательное `c.pipeline(std::span<const
    statement_ref>, std::span<const std::vector<sql_value>>) -> op<std::vector<sql_result>>`.
  - `template <class P> concept sql_provider` — `typename P::connection` (`sql_connection`),
    `P::dialect` (`const sql_dialect&`), `p.connect() -> op<typename P::connection>`.
  - `struct record { std::string value; std::uint64_t version; }`;
    `struct record_opts { std::optional<std::int64_t> shard_hint; }`;
    `struct space_spec { std::string name; bool ttl = false; }` (таблица или префикс коллекции);
  - `template <class S> concept records_space` — `get(std::string, record_opts) ->
    op<std::optional<record>>`; `put(std::string key, std::string value, std::chrono::milliseconds
    ttl, record_opts) -> op<std::uint64_t>` (новая версия); `create(...) -> op<bool>`;
    `replace(key, value, std::uint64_t expected, ttl, record_opts) -> op<bool>`; `remove(key,
    std::optional<std::uint64_t> expected, record_opts) -> op<bool>`; `add(key, std::int64_t,
    record_opts) -> op<std::int64_t>`; `scan(std::string prefix, record_opts) ->
    op<std::vector<std::pair<std::string, record>>>`; необязательное `run(std::span<action>,
    batch_mode)`.
  - `template <class P> concept records_provider` — `typename P::space` (`records_space`),
    `p.open_space(space_spec) -> op<typename P::space>`, `P::caps` (`capabilities`).
  - `template <class P> concept storage_provider_type` — `static task<P> open(const url&)` и
    (`sql_provider<P> || records_provider<P>`). `url`/`parse_url` переезжают из `open.cppm` сюда.
  - `next_version` — без изменений.
- [x] **Шаг 1: RED** `test_storage_core`: `op` готовый и из `task` (значение, исключение, stopped);
  `storage_error` с кодом; поддельные `fake_conn`/`fake_sql`/`fake_space`/`fake_records`
  удовлетворяют концептам, а структура без `reset()` — нет (через `static_assert(!concept<…>)`);
  `parse_url` — прежние проверки из `test_database` переезжают сюда.
- [x] **Шаг 2: GREEN.** Старые `kv_store`/`sql_database`/`sql_store` пока остаются рядом (удаляются в
  задаче 17). Коммит `feat(storage): op<R>, error classes, facet concepts, dialect as data`.

### Task 4: общий пул `pool<C>` и правило повторов

**Files:** Create `lib/src/storage/pool.cppm` (`cbot.storage.pool`; шаблон, тела корутин —
именованные шаблоны), при необходимости `pool.cpp`; Test `lib/tests/test_storage_core.cpp`
(перенести сюда пул-тесты `gate_backend` из `test_storage`).

- Consumes: `sql_connection` или любой `C` с `reset() -> op<void>` (задача 3); `semaphore::acquire_for`.
- Produces: `template <class C> class pool` — `pool(std::size_t size, std::move_only_function<op<C>()>
  connect)` (подключение лениво, при первом захвате); `task<lease> acquire()` (FIFO,
  `busy_timeout` — `storage_error(timeout, "database busy for …: every connection is leased (…)")`
  с прежней подсказкой); `lease` — RAII, `C& operator*`, `mark_running()/done()`; остановленный
  при `running` — соединение «сломано», следующий захват делает `reset()` (перенос из `sql_store`);
  ошибка `unavailable`/`unknown_outcome` из соединения — соединение закрывается и подключается
  заново при следующем захвате. `template <class F> auto with_retry(pool<C>&, bool idempotent, F
  op)`: повтор один раз на новом соединении — при `unavailable` всегда, при `unknown_outcome` только
  если `idempotent` (спека 4.6).
- [x] **Шаг 1: RED:** прежние пул-тесты (3 параллельно, 4-й ждёт; остановка посреди → `reset()`
  перед следующим; `busy_timeout`); новые: `unavailable` → повтор, итог успешен; `unknown_outcome` +
  `idempotent=false` → ошибка без повтора (счётчик вызовов = 1); `unknown_outcome` + `true` → повтор.
- [x] **Шаг 2: GREEN.** Коммит `feat(storage): generic connection pool and the retry rule`.

### Task 5: SQL-движок — транзакции, пачки двух режимов, адаптер `any_sql`

**Files:** Create `lib/src/storage/sql.cppm` (`cbot.storage.sql`), `sql.cpp`; Test
`lib/tests/test_storage_core.cpp` (на поддельном `sql_provider` в памяти — записывает выполненные
выражения).

- Consumes: `pool<C>` (4), концепты и `sql_dialect` (3).
- Produces:
  - `template <sql_provider P> class sql_engine` (на шард, владеет `P` и `pool<typename
    P::connection>`): `op<sql_result> query(statement_ref, std::vector<sql_value>)`;
    `task<void> transaction(std::move_only_function<task<void>(sql_tx&)> body)` — короткая
    атомарная, откат остановленной — как `tx_guard` (`detail::unstoppable`), `slow_tx_warning`;
    `task<std::vector<sql_result>> pipeline(batch_mode, std::vector<sql_statement>)` —
    `enum class batch_mode { atomic, independent }`; `atomic` — «всё или ничего» (pipeline mode у
    соединения с `pipeline`, иначе BEGIN…COMMIT), `independent` — каждая сама, результат
    `std::vector<std::expected<sql_result, storage_error>>` (сигнатура для `independent` —
    отдельная функция `pipeline_independent`, имя на усмотрение); выражения в текст для диалекта
    `$n` переписываются один раз на `statement_ref::id` (кэш), разовые — каждый раз
    (`to_dollar_params` переезжает сюда из postgres).
  - `class sql_tx` — вид транзакции (запросы на её соединении; вложенная транзакция —
    `storage_error(invalid, "nested transactions are not supported")`).
  - `class any_sql` — адаптер привязки из конфига: внутренний vtable-интерфейс + `template <sql_provider
    P> any_sql make_any_sql(sql_engine<P>&)`; выбор — один раз на операцию (запрос, транзакция,
    пачка).
- [x] **Шаг 1: RED:** транзакция фиксируется / откатывается при исключении / при остановке
  (ROLLBACK дошёл, соединение свободно); вложенная — ошибка; `atomic` с ошибкой во 2-м — ни одно не
  применено, текст «statement 2: …»; `independent` с ошибкой во 2-м — 1-й и 3-й применены,
  2-й — ошибка в своей ячейке; `$n`-переписывание не трогает `?` в `'…'`/`"…"`.
- [x] **Шаг 2: GREEN.** Коммит `feat(storage): SQL engine — short transactions, atomic and independent batches`.

### Task 6: провайдер `sqlite`

**Files:** Modify `lib/src/storage/providers/sqlite.cppm/.cpp`; Test `lib/tests/test_storage.cpp`.

- Produces: `struct [[=cbot::storage_provider("sqlite")]] sqlite_provider` (аннотация появится в
  задаче 13 — до неё без неё) — `sql_provider`: `dialect` (`?`, `ON CONFLICT`, `RETURNING`, `"`,
  `INTEGER/REAL/TEXT`), `connection` — нынешний `sqlite_backend` (кэш выражений по тексту и id,
  `offload`), `reset()` — ROLLBACK открытой; `open(url)`: путь, `?pool=N`, `?sync=normal|full`
  (по умолчанию `normal`, спека 4.6); WAL, `busy_timeout`. Классы ошибок: `SQLITE_BUSY` после
  таймаута — `timeout`, `SQLITE_CONSTRAINT*` — `constraint`, прочее — `other`.
- [x] **Шаг 1: RED → GREEN:** новый общий `check_sql(any_sql&, name)` (в `kv_checks` — растёт в
  набор задачи 23: запрос, транзакции, обе пачки, остановка посреди, параллельность на пуле 3) на
  файле и `:memory:`; `?sync=full` → `PRAGMA synchronous` возвращает 2. Коммит
  `feat(storage): sqlite provider on the SQL engine`.

### Task 7: провайдер `postgres`

**Files:** Modify `lib/src/storage/providers/postgres.cppm/.cpp`; Test `lib/tests/test_postgres.cpp`.

- Produces: `postgres_provider` — `connection` из нынешнего нативного кода (`PQconnectStart/Poll`,
  `PQsendQueryParams`/`PQsendQueryPrepared` по `statement_ref::id`, `wait_fd`, pipeline mode);
  `dialect` (`$n`, `ON CONFLICT`, `RETURNING`, `BIGINT/DOUBLE PRECISION/TEXT`, `starts_with`);
  хост резолвится нами (`hostaddr`), `?pool=N`. Ошибки: обрыв **до** отправки — `unavailable`,
  после — `unknown_outcome`; SQLSTATE `23*` — `constraint`, `40001`/`40P01` — `conflict`.
  Windows — прежний блокирующий путь в `offload`.
- [x] **Шаг 1: RED → GREEN:** `check_sql`; пул 4 — 4×`pg_sleep(0.2)` < 0,5 с; `atomic` из 100;
  `pg_ctl restart` посреди: запрос в полёте — `unknown_outcome`, не повторён, следующий проходит
  (Review Focus 1); остановка запроса → следующий проходит.
- [x] **Шаг 2: замер** — режим `bench_storage --pg` против базы задачи 1 (один заход, чередование);
  медленнее > 5 % — «остановиться и спросить». Коммит `feat(storage): postgres provider on the SQL engine`.

### Task 8: провайдер `mysql` (новый)

**Files:** Create `lib/src/storage/providers/mysql.cppm/.cpp` (`cbot.storage.providers.mysql`);
Modify `lib/CMakeLists.txt` (`CBOT_WITH_MYSQL`: `find_library(mariadb)`, `/usr/include/mysql`;
`cbot_test(test_mysql WHEN mysql LABELS mysql)`); Create Test `lib/tests/test_mysql.cpp`
(временный сервер по README, порт 33069, «not found: skipping»).

- Produces: `mysql_provider` — схемы `mysql`, `mariadb`; подготовленные выражения
  (`mysql_stmt_*_start/_cont`, `?` родные), без `?ssl` — неблокирующий API + `wait_fd`, с `?ssl=1` —
  блокирующий в `offload` (CONC-594); имя хоста — `net::resolve`, подключение по IP; `dialect`
  (`?`, `ON DUPLICATE KEY`, без `RETURNING`, `` ` ``, `BIGINT/DOUBLE/LONGTEXT`, ключ `VARCHAR(255)`,
  `LIKE` с экранированием); ошибки: `ER_DUP_ENTRY` — `already_exists`/`constraint`,
  `ER_LOCK_DEADLOCK` — `conflict`, обрыв — как у postgres.
- [x] **Шаг 1: RED → GREEN:** `check_sql`; `?` в строковом литерале — не параметр; перезапуск
  сервера → `unknown_outcome`, затем успех. Коммит `feat(storage): MySQL/MariaDB provider (non-blocking Connector/C)`.
- [x] **Шаг 2: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне → «Журнал».

### Task 9: грань records — провайдер `memory`

**Files:** Modify `lib/src/storage/providers/memory.cppm/.cpp`; Create `lib/src/storage/records.cppm`
(`cbot.storage.records`: `any_records` — адаптер, `batch_mode`, `action`); Test `lib/tests/test_storage.cpp`,
`kv_checks` (`check_records`).

- Produces: `memory_provider` — `records_provider`, `caps{ttl, cas, atomic_batch=false}`; `space` —
  раздел на шард с префиксом пространства; `get` на своём шарде отвечает **готовым** `op` (без
  кадра); ключ чужого шарда (по `shard_hint` или хэшу) — через `on_shard`; версии — нынешние
  (`bump`, отметка раздела); при N > 1 все шарды видят общие разделы (это делает `open` провайдера,
  а не `bot.cpp`). `memory` как роль даёт и `sql` — SQLite `:memory:` на шарде 0 с видом для
  остальных шардов (перенос `shard_sql.cpp` внутрь провайдера; `shard_view` из общего кода уходит в
  задаче 17). `any_records` — vtable-адаптер, `make_any_records(P&, typename P::space)`.
- [x] **Шаг 1: RED:** `check_records(any_records&, name)` — из `check_kv`/`check_kv_versions`:
  версия растёт, `create` на занятом — `false`, `replace` со старой — `false`, с текущей — `true`,
  истёкший = отсутствующий, `scan` по порядку без истёкших, `add` на нечисле — `storage_error`
  (`invalid`), 100 параллельных «прочитать → replace → повторить» дают ровно +100 (N = 1 и 4).
- [x] **Шаг 2: GREEN** + строка `bench_storage` «memory space get (any_records)». Коммит
  `feat(storage): records facet; memory provider answers hits without a frame`.

### Task 10: records из SQL (`sql_records`)

**Files:** Create `lib/src/storage/sql_records.cppm/.cpp` (`cbot.storage.sql_records`); Test
`kv_checks` (`check_records` на sqlite, postgres, mysql — в их тестах).

- Consumes: `sql_engine<P>` (5), `sql_dialect` (3).
- Produces: `template <sql_provider P> class sql_records` — `records_provider` поверх движка:
  `open_space({name})` создаёт таблицу `name(key <key_text_type> PRIMARY KEY, value <text>, expires_at
  <int> NULL, version <int> NOT NULL)` (режим схемы применяется в задаче 16; до неё — `CREATE IF NOT
  EXISTS`); все выражения пространства собираются **один раз** при открытии из диалекта (с
  `statement_ref::id`), никакого `std::format` на вызов; `add` на нечисле — `invalid`; TTL — чистка
  истёкших раз в 60 с на шарде 0 (как `purge_loop`) по всем открытым пространствам; `caps{ttl, cas,
  atomic_batch = true}`.
- [x] **Шаг 1: RED → GREEN:** `check_records` на sqlite, postgres, mysql; в тексте выражений нет
  `if dialect` (ревью кода: только поля `sql_dialect`). Коммит `feat(storage): records over any SQL provider`.

### Task 11: провайдер `redis`

**Files:** Modify `lib/src/storage/providers/redis.cppm/.cpp`; Test `lib/tests/test_redis.cpp`.

- Produces: `redis_provider` — `records_provider`, `caps{ttl, cas, atomic_batch (MULTI/EXEC или
  скрипт), pubsub}`; `space` = префикс (`<url prefix><space>:`); конвейер: несколько команд в полёте
  на одном соединении, ответы по порядку (очередь ожидающих); версии — нынешний Lua (`<key>\x1fv`,
  ключи с 0x1F отвергаются); повторов внутри провайдера нет — обрыв до отправки `unavailable`, после
  — `unknown_outcome` (закрывает найденную в плане 4c ошибку: повтор `INCRBY`); `publish(channel,
  text)`, `subscribe(channel, std::move_only_function<void(std::string)>) -> task<subscription>` на
  отдельном соединении (доступ через `as<redis_provider>()`, задача 13).
- [x] **Шаг 1: RED:** поддельный сервер: 1000 `add` из 50 задач — итог 1000, порядок ответов верный;
  разрыв при 10 командах в полёте — все 10 получают `unknown_outcome`, ни одна не повторена;
  настоящий `valkey-server` — `check_records`; `publish` → подписчик получил.
- [x] **Шаг 2: GREEN.** Коммит `feat(storage): redis provider — pipelining, pub/sub, no retry of non-idempotent commands`.

### Task 12: ошибки на границах и контрольная точка

**Files:** Modify `kv_checks` (`check_errors(any_sql*, any_records*, name)`), тесты провайдеров.

- [x] **Шаг 1: RED → GREEN:** у каждого провайдера: нарушение уникальности — `constraint` или
  `already_exists`; синтаксическая ошибка SQL — `invalid`; занятый пул — `timeout`. Коммит
  `test(storage): error classes across providers`.
- [x] **Шаг 2: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне → «Журнал».

### Task 13: регистрация провайдеров, роль, `as<P>()`

**Files:** Create `lib/src/storage/roles.cppm/.cpp` (`cbot.storage.roles`), `lib/src/storage/
providers/builtin.cpp` (единственное место со списком встроенных); Modify `lib/src/modules/
annotations.cppm` (аннотация), `lib/src/modules/scan.cppm` (сбор провайдеров), `open.cppm/.cpp`
(удаляется: реестр переезжает в `roles`); Test `lib/tests/test_storage_core.cpp`.

- Produces:
  - `struct storage_provider_t { const char* scheme; }`; `consteval storage_provider_t
    storage_provider(std::string_view)` в `cbot` (строка — через `std::define_static_string`,
    `CLAUDE.md`).
  - `template <storage_provider_type P> void register_provider(std::string scheme)` (до старта
    шардов; повтор схемы — `std::logic_error`); `cbot::app<^^ns>` регистрирует найденные
    сканированием; `std::vector<std::string> storage_schemes()`.
  - `class role_handle` — объекты одной роли на шарде: `any_sql* sql()`, `any_records* records(const
    space_spec&)` (пространства кэшируются по имени; для провайдера только с `sql` — через
    `sql_records<P>`), `template <class P> P* as()` (nullptr для другого провайдера),
    `std::string_view scheme()`. `task<role_handle> open_role(std::string_view url)` — неизвестная схема →
    `config_error` со списком; провайдер без `sql` и `records` — `config_error`.
- [x] **Шаг 1: RED → GREEN:** свой провайдер `mydb` (records в памяти) регистрируется и открывается;
  `as<mydb>()` — не nullptr, `as<redis_provider>()` — nullptr; провайдер только с `sql` даёт
  `records()` через синтез; неизвестная схема — список; повтор — `logic_error`; аннотированный
  провайдер в тестовом namespace находится `cbot::app<^^ns>`. Коммит
  `feat(storage): provider registration by annotation, roles, as<P>()`.

### Task 14: роли и коллекции в конфиге

**Files:** Modify `lib/src/app/config.cppm/.cpp`; Test `lib/tests/test_config.cpp`.

- Produces: `config::storage` — `std::variant<std::string, std::map<std::string, std::string>>`
  (строка = роль `default`); `config::collections` — `std::map<std::string, collection_config>`,
  `struct collection_config { std::optional<std::string> role, table, prefix; std::optional<
  std::int64_t> ttl_s; std::optional<std::string> schema; }`; `std::map<std::string, std::string>
  storage_roles(const config&)` — итоговые URL (ссылка на роль разрешается; `cache` по умолчанию
  `"memory"`, `persistent` — `default`, `CBOT_STORAGE` задаёт `default`). Ошибки (`config_error` с
  путём): цикл (`storage: a -> b -> a`), неизвестная роль (в `storage` и в `collections.x.role`),
  нет `default`, неизвестная схема (`storage.cache: unknown scheme "redls" (expected: …)`),
  `schema` не из `create|validate|off`, `memory`/`sqlite::memory:` при `threads > 1` — прежняя
  ошибка для любой роли.
- [x] **Шаг 1: RED → GREEN:** перечисленное + строковая форма. Коммит `feat(config): storage roles and collections`.

### Task 15: коллекции

**Files:** Create `lib/src/storage/collection.cppm/.cpp` (`cbot.storage.collection`); Modify
`lib/src/modules/annotations.cppm` (`table`, `column`, `key`, `version`, `collection_impl`); Test
Create `lib/tests/test_collection.cpp` (`cbot_test(test_collection WHEN sqlite)`).

- Consumes: `role_handle` (13), `collection_config` (14), `sql_row`/`row_to` из `database.cppm`.
- Produces:
  - `template <class K, class T> class collection` — `op<std::optional<T>> get(const K&)`,
    `get_versioned`, `op<void> put(const K&, const T&)`, `op<bool> create/replace/remove`,
    `op<std::int64_t> add(const K&, std::int64_t)` (только `T` = целое), `task<std::vector<std::pair<K,
    T>>> scan(prefix)` (только строковый `K`); подсказка шарда из ключа (`shard_hint_of(K)`: целое —
    само, пара (чат, пользователь) — чат).
  - Раскладка (спека 5.2): роль даёт `sql` и `T` — агрегат скаляров (`sql_row`) → таблица по
    колонкам (`[[=cbot::table]]`, `[[=cbot::column]]`, `[[=cbot::key]]`, `[[=cbot::version]]`;
    поле-не-скаляр — JSON-колонка); иначе — `records` с JSON-значением. Таблица по умолчанию
    `cbot_<имя>`, префикс `<имя>:`; конфиг (14) переопределяет роль, таблицу, префикс, TTL.
  - Кодирование ключа: целое — десятичное; строка — как есть; пара/кортеж — части через `0x1F`,
    часть с `0x1F` — `storage_error(invalid)`.
  - Своя реализация: тип с `[[=cbot::collection_impl("fsm")]]`, удовлетворяющий концепту
    `collection_impl<K, T>` (те же операции), найденный сканированием, заменяет встроенную; получает
    `role_handle&`.
  - `struct collections` — реестр коллекций шарда: `template <class K, class T> collection<K,T>&
    get(std::string_view name)`; роль коллекции без нужной грани — `config_error`
    `collections.users: role "docs" (mongo) provides neither records nor sql`.
- [x] **Шаг 1: RED → GREEN:** коллекция по колонкам на sqlite (типы, NULL, `optional`, версия);
  JSON-коллекция на memory и sqlite; переопределение таблицы конфигом; составной ключ и отказ на
  `0x1F`; своя реализация `fsm` в тесте вызывается вместо встроенной; ошибка роли без граней. Коммит
  `feat(storage): typed collections over records or SQL columns, overridable`.

### Task 16: схема из типов

**Files:** Create `lib/src/storage/schema.cppm/.cpp` (`cbot.storage.schema`); Modify
`collection.cpp` (применение режима при открытии), `sql_records.cpp` (то же для своих таблиц); Test
`lib/tests/test_collection.cpp`, `test_postgres`, `test_mysql`.

- Produces: `template <class T> std::string schema_sql(const sql_dialect&, std::string_view table)`
  (DDL); `enum class schema_mode { create, validate, off }`; на открытии коллекции: чтение
  фактической схемы (sqlite `pragma_table_info`, postgres/mysql `information_schema.columns` —
  запрос даёт провайдер через поле диалекта `columns_query`); `create` — `CREATE TABLE`/`ALTER TABLE
  … ADD COLUMN` для недостающих; несовместимое (тип, NULL → NOT NULL, ключ) — `config_error` со
  списком и готовым SQL; `validate` — `config_error` со **всеми** расхождениями
  (`users.points: expected BIGINT NOT NULL, found INTEGER NULL`); лишние колонки базы — не ошибка;
  `off` — ничего. Не-SQL роли — без проверки.
- [x] **Шаг 1: RED → GREEN:** новая таблица создана; добавлено поле → колонка добавлена, данные
  целы; сменён тип при `create` → старт падает, в тексте `ALTER`, база не изменилась (Review Focus
  4); `validate` с двумя расхождениями — оба в тексте; лишняя колонка пользователя — успех;
  `schema_sql<T>` для sqlite и postgres. Коммит `feat(storage): schema from types — create, validate, off`.

### Task 17: данные библиотеки — на коллекции; старое удаляется

**Files:** Modify `lib/src/storage/database.cppm/.cpp` (фасад над `role` + коллекция `kv`),
`lib/src/bot/context.cppm/.cpp` (`services`: роли и коллекции; `fsm`, `user_data`, `chat_data`),
`lib/src/bot/router.cpp`, `lib/src/button/codec.cppm` (кнопки — коллекция `buttons`),
`lib/src/bot/jobs.cppm/.cpp` (коллекция `jobs`), `lib/src/app/bot.cpp` (`serve_shard`: роли по
URL один раз на шард, без особого случая `"memory"`), `lib/src/testing/fake_bot.cpp`,
`lib/src/modules/inject.cppm` (`storage::database&` — роль `default`); Delete
`storage.cppm` (старые `kv_store`/`sql_database`), `sql_store.*`, `providers/shard_sql.*` (влит в
memory, задача 9), `open.*`; Modify тесты (`test_database`, `test_storage`, `test_bot`,
`test_dialog`, `test_router`, `test_modules`, `test_example`).

- Produces: коллекции спеки 5.1 — `kv` (своя в каждой роли; в конфиге `collections."kv@cache"`),
  `fsm` ((чат, пользователь) → запись FSM, TTL `dialog_timeout`), `user_data`/`chat_data` ((имя
  типа, id) → JSON), `buttons`, `jobs`, `schema` (версия `migrate`); `database` (фасад `c.db()`,
  `c.db("role")`): типизированный KV через `kv` роли, `query/one/exec/insert` через `any_sql`, `tx`,
  `pipeline(batch_mode, …)`, `migrate`, `role_handle& role()`; `context::db(std::string_view role)` —
  неизвестная роль → `storage_error(invalid, "no storage role 'x' (configured: …)")`.
- [x] **Шаг 1:** перевести потребителей; удалить старое; все тесты `lib` зелёные при N = 1 и 4
  (`CBOT_TEST_THREADS`). Коммит `refactor(storage)!: library data as collections; kv_store, sql_store, shard_sql removed`.

### Task 18: статическая привязка, `with_db`, DI ролей

**Files:** Modify `lib/src/storage/roles.cppm`, `lib/src/bot/context.cppm`, `lib/src/modules/
inject.cppm`; Test `test_modules`, `test_bot`, `bench_storage`.

- Produces: `template <fixed_name N, class P = void> class role` (имя из спеки 4.5; `P = void` — из конфига; иначе
  статическая: `P&` напрямую, другая схема в URL роли — `config_error` при старте); DI в
  конструкторах модулей и сервисов: `storage::role<"cache">&`, `storage::role<"cache",
  redis_provider>&` (объект на шард, как `provided_`); `c.db<"cache", P>()` — статический фасад;
  `template <class F> task<void> context::with_db(std::string_view role, F f)` — `f(auto& db)`
  инстанцируется для каждого провайдера из закрытого набора (встроенные + найденные сканированием),
  выбор один раз; провайдер вне набора (зарегистрирован только во время работы) — через адаптер.
  `template <std::size_t N> struct fixed_name` — новый структурный строковый тип для NTTP в
  `cbot.core` (в проекте такого нет, проверено 2026-11-25), с `consteval`-конструктором из литерала.
- [x] **Шаг 1: RED → GREEN:** модуль с `role<"cache">&` и с `role<"cache",
  memory_provider>&` получают объекты своего шарда (N = 4, адреса по шардам); `role<"nope">&` —
  ошибка старта с именем модуля; статическая привязка к `redis_provider` при URL `memory` — ошибка
  старта; `with_db` выполняет блок с правильным типом.
- [x] **Шаг 2: замер** (спека 9, один заход, чередование): строки `collection get static`,
  `collection get any`, `database get<T>` в `bench_storage`; цели: static ≤ 2× `ready`, any ≤ static
  + 10 нс, `database get<T>` ≤ 90 нс; на сетевом пути ≤ 3 кадров от вызова пользователя до
  соединения (счёт по коду или `perf record --call-graph dwarf --user-callchains`) → «Журнал» (не достигнуто — причина в журнал, Остановиться-
  спросить при причине в дизайне). Коммит `feat(storage): static role binding, with_db, role DI`.

### Task 19: `tiered:<a>+<b>`

**Files:** Create `lib/src/storage/providers/tiered.cppm/.cpp`; Modify `builtin.cpp`; Test
`test_storage`.

- Produces: `tiered_provider` — `records_provider` поверх двух ролей (разрешаются до открытия,
  задача 14); `get`: кэш (готовый `op` при попадании в память), промах → постоянное → запись в кэш с
  `?ttl=300`; записи — в постоянное, затем обновление/удаление в кэше; `scan` — из постоянного;
  `caps` — как у постоянного; роль без records (и без sql для синтеза) — ошибка старта.
- [x] **Шаг 1: RED → GREEN:** `check_records` на `tiered:memory+sqlite`; запись мимо кэша не видна
  до истечения TTL (документированное поведение); предупреждение при старте с окном TTL (спека
  7.5). Коммит `feat(storage): tiered records (cache over persistent)`.
- [x] **Шаг 2: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне → «Журнал».

### Task 20: сохранность

**Files:** Modify `lib/src/app/config.cppm` (по умолчанию `"sqlite:cbot.db"`), `lib/src/app/bot.cpp`
(предупреждения), `lib/src/core/task.cppm` (метка транзакции в `promise_base` — по пробе задачи 1),
`lib/src/storage/sql.cpp` (ставит метку), `lib/src/bot/context.cppm` (`ask()` проверяет цепочку
`parent`), `lib/src/bot/dispatcher.cpp` (отметки диалогов), `lib/src/bot/router.cppm`/`app/bot.cppm`
(`on_dialog_interrupted`), `lib/src/modules/annotations.cppm` (`cbot::on_dialog_interrupted`);
Test `test_bot`, `test_dialog`, `test_config`.

- Produces:
  - `config::storage` по умолчанию `"sqlite:cbot.db"`; сборка без SQLite — `"memory"`; роль
    `memory` — `log::warn("storage role '{}' is memory: nothing survives a restart")`; `tiered` —
    предупреждение с TTL. `fake_bot`/`harness` задают `memory` явно.
  - `ask()` внутри `db.tx` (на любой глубине цепочки `parent`) → `std::logic_error("ask() inside a
    transaction: collect the answers first, then write")`; в другой задаче того же шарда — без
    ошибки.
  - Коллекция `dialogs` ((чат, пользователь) → `struct dialog_mark { std::string handler; std::int64_t
    started_unix_ms; }`): запись при первом `next_update()` обработчика, удаление при завершении
    сессии (любом, `detail::unstoppable`); имя обработчика — имя команды/метода модуля или
    `"<lambda>"`.
  - `struct interrupted_dialog { std::int64_t chat, user; std::string handler; std::chrono::sys_time<
    std::chrono::milliseconds> started; }`; `b.on_dialog_interrupted(std::function<task<void>(
    interrupted_dialog, context&)>)` (простой API) и метод модуля с аннотацией
    `[[=cbot::on_dialog_interrupted]]` (сигнатура `task<void>(context&, interrupted_dialog)`); на
    старте шард 0 после ролей: `scan` отметок → хук для каждой (контекст без входящего обновления,
    с чатом и пользователем — как у `jobs`), исключение хука — в лог, отметка удаляется в любом
    случае; хука нет — удаление молча.
- [x] **Шаг 1: RED:** конфиг без `storage` → `sqlite:cbot.db`; `ask()` в `db.tx` через вложенную
  корутину — `logic_error`, транзакция откатана, сессия завершилась; параллельный `ask()` в другом
  чате при открытой транзакции — работает (Review Focus 3); «убитый» процесс в тесте: отметка
  записана, бот разрушен без завершения сессии (остановка шардов с `drain_timeout = 0`), новый бот
  на той же базе вызывает хук ровно раз, отметки нет; хук бросает — отметки всё равно нет (Review
  Focus 5); без хука — отметки нет, лог молчит.
- [x] **Шаг 2: GREEN.** Коммит `feat(bot): durability defaults, no ask() inside transactions, interrupted-dialog hook`.

### Task 21: проверка `?` при компиляции (I.3 спеки фазы 4)

**Files, Produces, шаги** — как задача 13 плана 4c (`docs/superpowers/plans/2026-11-24-cbot-phase4c-
storage-roles.md`) без изменений, с поправкой: фасад — `database` задачи 17; места библиотеки,
собирающие SQL во время работы (схема, `sql_records`), — `dynamic_sql` или `statement_ref` без
проверки. Коммит `feat(storage): SQL placeholders checked at compile time; dynamic_sql`.

- [x] **Шаг 1: RED → GREEN** по задаче 13 плана 4c.

### Task 22: проверка конфига по структуре (I.8)

**Files, Produces, шаги** — как задача 14 плана 4c, плюс: `collections.<имя>` проверяются с путём
(`collections.users.schema: expected one of create, validate, off`); `CBOT__COLLECTIONS__FSM__ROLE=
cache` работает. Коммит `feat(config): schema check by reflection, all errors at once, env overrides`.

- [x] **Шаг 1: RED → GREEN** по задаче 14 плана 4c и дополнению выше.

### Task 23: набор проверок для авторов плагинов

**Files:** Create `lib/src/testing/storage_checks.cppm/.cpp` (`cbot.testing.storage`) из
`lib/tests/kv_checks.*` (удалить их); Modify тесты провайдеров; Create `docs/storage-providers.md`
(как написать провайдер: концепты, `op<R>`, классы ошибок, правило повторов, `as<P>()`, пример
провайдера на 60–100 строк — records в `std::map`).

- Produces: `task<void> cbot::storage::testing::check_provider(std::string url, check_options = {})`
  — `check_sql` (если есть sql), `check_records` (если есть records, иначе синтез), `check_errors`,
  остановка посреди запроса, параллельность, N = 1 и 4 (опция); печать «N checks, M failed».
- [x] **Шаг 1:** все встроенные провайдеры проверяются через `check_provider`; пример провайдера из
  документа компилируется и проходит набор (тест `test_storage_example`). Коммит
  `feat(testing): check_provider — the storage plugin conformance suite`.

### Task 24: демо-бот, документы, перенос данных

**Files:** Modify `bot/config.example.json` (роли, `collections`), `bot/src/handlers/stats.cpp`
(счётчик — коллекция в `c.db("cache")` или `collection<std::int64_t, std::int64_t>` — пример);
Create `lib/tools/migrate_cbot_kv.sql` (SQLite: строки старой `cbot_kv` по префиксам `fsm:`, `btn:`,
`job:`, `user:`, `chat:` → таблицы новых коллекций с их кодированием ключей, остальное → `cbot_kv`
новой раскладки); Modify `CLAUDE.md`, спека (`2026-11-25-…`: «сделано», ссылка на план), спека
фазы 4 («Порядок работ» 4c → эта работа).

- [x] **Шаг 1.** Бот собран, его `ctest` зелёный; офлайн-проверка конфига `unshare -rn
  bot/build/openssl/cbot <config>`; скрипт переноса проверен на копии базы из старой раскладки
  (тест создаёт её старым форматом `INSERT`ами). Локальный `bot/config.json` пользователя не
  трогать; базу пользователя не переносить без его слова — сказать ему команду. Коммит
  `feat(bot): demo bot on roles and collections; legacy cbot_kv migration script`.

### Task 25: приёмка (H.6)

- [x] `openssl`, `openssl-asan`, `openssl-tsan` (`CBOT_TEST_THREADS=1` и `4`), `openssl-hardened`:
  все тесты зелёные, 0 отчётов; `test_postgres`, `test_mysql`, `test_redis` — с настоящими
  серверами (не «skipping»); бот собран, его `ctest` зелёный; `bench_storage` — итоговая таблица
  против целей спеки 9 в «Журнал».
- [x] Спека, `CLAUDE.md`, память — «storage plugins done, next 4d (менеджеры по спеке F с правкой
  7.2)». Коммит `chore(storage): acceptance`.

## Журнал

- 2026-11-25. План написан от кода на `2e32a7e`. База замеров из спеки: `bench_storage` (ready 9,5;
  static 33; virtual 39–44; fntable 43–46; variant 40–42; chain7 257–262; `database::get` 174–178
  нс/оп). `/mnt/pmb` смонтирован.
- Задача 1. База: `lib` 82/82, бот 2/2 (`openssl`, f32d57f). Пробы (`bench_storage --probe`): `op<R>`
  со значением, исключениями и остановкой — PASS; метка транзакции по цепочке `parent` видна
  вложенной корутине и не видна другой задаче шарда — PASS; `bool` в `promise_base` — 40 → 40 байт.
  `op_ready` 14,5 нс (×1,44 к `ready` 10,1), `op_task` 34,0–34,8 (static 32,3–34,6). Postgres
  (нынешний нативный, 2000 оп., load ~3): `incr` 110–116 мкс, `get` 68–82 мкс. Ruling: `op<R>` —
  `bool` + `union { R }` + `task<R>`, а не `std::optional<R>` (14,9 нс) — цена ошибки: ручной
  конструктор перемещения и деструктор.
- Задача 3. Ruling: старый `enum sql_dialect` переименован в `legacy_sql_kind` (уходит в задаче 17), а
  не удалён — его используют `sql_store` и провайдеры до переноса — цена: временное имя. Ruling: в
  `sql_dialect` вложенные типы — `placeholder_style`/`upsert_style` (поле `placeholders` и тип не
  могут называться одинаково) — цена: имена. `storage_errc` — в `cbot` рядом с `storage_error`
  (`cbot.error`), а не в `cbot::storage`. `url`/`parse_url` — в `cbot.storage`; `bad_url` в
  `open.cpp` осталась копией для `parse_redis_url` до задачи 13.
- Задача 4. Ruling: `default_busy_timeout` переехал из `cbot.storage.sql_store` в `cbot.storage` (два
  модуля не могут экспортировать одно имя) — цена: нет. Ruling: обмен с соединением — `lease::run(f)`
  (ставит `running`, при `unavailable`/`unknown_outcome` закрывает соединение), а не ручные
  `mark_running()/done()` из плана — цена: `f` обязан вернуть awaitable (не `task`; `op<R>`). Тесты
  транзакции на пуле — в задаче 5 (движок). `test_storage_core` 24/24.
- Задача 5. Ruling: `batch_mode` — в `cbot.storage` (общий для SQL и records, задача 9), а не в
  `cbot.storage.sql` — цена: нет. Ruling: `sql_engine::query` возвращает `task`, не `op` (захват
  соединения из пула — всегда корутина); `op` — только у граней провайдера — цена: кадр на запрос,
  как и сейчас. Ruling: `$n` переписывается на каждый вызов (`rewrite_placeholders`), кэш по `id` —
  когда появятся выражения с id (задача 10) — цена: проход по строке на запрос к Postgres. Ruling:
  атомарная пачка пока всегда BEGIN…COMMIT; pipeline mode соединения подключается в задаче 7
  (у Postgres) — цена: нет до задачи 7. `sql_tx::transaction` (вложенная) — `invalid`. Пул: при
  `unavailable`/`unknown_outcome` внутри транзакции соединение закрыто, следующий запрос транзакции —
  `unavailable`, COMMIT — `unknown_outcome`. `test_storage_core` 33/33.
- Задача 6. Найдено и исправлено (дефект задачи 3): `parse_url` в короткой форме не отделял `?query`
  (`sqlite:path?pool=3` давал путь с `?pool=3`) — проверка в `test_storage_core`. Ruling: общее ядро
  соединения `detail::sqlite_db` — у нового `sqlite_connection` и старого `sqlite_backend`
  (`sql_store` до задачи 17); классы ошибок SQLite: BUSY/LOCKED — `timeout`, CONSTRAINT —
  `constraint`, ERROR/MISMATCH/RANGE — `invalid`, открытие — `unavailable` — цена: `SQLITE_ERROR`
  бывает не только синтаксисом. `sqlite::memory:?pool>1` — `config_error`; неизвестный ключ URL —
  `config_error`; `?pool` читает не провайдер, а тот, кто строит движок (задача 13). Урок: лямбда
  `-> task<void>` без `co_await`/`co_return` — не корутина, GCC молча ставит trap (SIGILL).
  `test_storage` 178/178, затронутые ctest 28/28.
- Задача 7. Ruling: перед отправкой соединение проверяется (`PQconsumeInput` + статус): закрытое
  сервером во время простоя даёт `unavailable` (повтор безопасен), как проверка соединения перед
  повторным использованием в Go `database/sql` — без неё после перезапуска сервера каждое простаивавшее
  соединение пула роняло бы один запрос (`unknown_outcome`, не повторяется) — цена: один `recv` на
  запрос (замер: без заметной разницы). Ruling: SQLSTATE `22*` (ошибка данных) — тоже `invalid`;
  `57P*`/`08*` — `unknown_outcome`; `57014` — `timeout`. Ruling: общее ядро `detail::pg_core` у
  `postgres_connection` и старого `postgres_backend` (`sql_store` до задачи 17). Движок шлёт
  атомарную пачку через pipeline mode, если соединение его умеет и `dialect.supports_pipeline`.
  `test_postgres` 68/68 (перезапуск: запрос в полёте — `unknown_outcome`, затем 0 ошибок). Замер
  (один заход, чередование, load 2,7–3,2; база — бинарник задачи 1): `incr` 110,0–114,7 → 110,1–111,7
  мкс; `get` 67,7–79,7 → 67,4–69,5; `SELECT ?` sql_store 35,2–42,4 / движок 34,4–43,2 — не медленнее.
- Задача 8. Ruling: структура настроек — `mysql_settings` (имя `mysql_options` скрывает функцию
  Connector/C) — цена: нет. Ruling: ключ KV в MySQL — `VARCHAR(255) … COLLATE utf8mb4_bin`, префикс —
  `LEFT(col, CHAR_LENGTH(?)) = ?` (сравнение по байтам; collation по умолчанию не различает регистр) —
  цена: ключи длиннее 255 символов не помещаются. Ruling: начало транзакции — `START TRANSACTION`
  (подготовленный протокол). Ruling: все столбцы читаются текстом и переводятся по типу поля (целые →
  `int64`, FLOAT/DOUBLE/DECIMAL → `double`, прочее — строка). Перед отправкой — проверка `poll()`
  простаивающего сокета (как у Postgres). Опция `CBOT_WITH_MYSQL`, тег `mysql`, в пресетах включена.
  `test_mysql` 15/15 (настоящий MariaDB 13: контракт, литерал `?`, пул 4, перезапуск сервера).
- Задача 8, после ревью безопасности (автоматическое, после коммита 3911b64): при `?ssl=1` хост
  подменялся на IP и сертификат не проверялся (MITM). Исправлено: с TLS имя хоста идёт в Connector/C
  как есть (вызов и так в `offload`), `MYSQL_OPT_SSL_VERIFY_SERVER_CERT`, опция `?ssl_ca=`, отказ
  при невозможности включить проверки; тест — `ssl=1` к серверу без TLS не подключается. Линтер
  владения (`check_ownership`) потребовал `MYSQL*` в `unique_ptr`. Контрольная точка: `lib` 87/87,
  бот 2/2 (первый прогон — 86/87: `check_ownership`, исправлено).
- Задача 9. Ruling: SQL роли `memory` — временный файл SQLite (`cbot-memory-<id>.db` во временном
  каталоге), общий для всех шардов и удаляемый вместе с хранилищем, а не SQLite `:memory:` на шарде 0
  с пересылкой (`shard_sql`): соединения работают на каждом шарде без `on_shard`, ничего не переживает
  перезапуск — цена: запись на диск (обычно tmpfs) вместо памяти. Ruling: общий для шардов `memory` —
  реестр «среда шардов + URL» (вне шардов каждый `open` — своё хранилище); пространства —
  `(номер, ключ)` в одной карте раздела, номер по имени выдаёт хранилище — цена: нет. Ruling: часы
  читаются только у записей с TTL. Замер (`openssl-release`, load 2,7–3,0): `mem_space` 33–36 нс,
  `mem_any` 45–50 (было 67/73 до пары-ключа и пропуска часов), старый `kv_store` 57–60 (было 68),
  `database` 173–178; до цели задачи 18 (≤ 2× `ready` ≈ 20 нс) — map по паре, счётчик `ops`, копия
  значения; разбор — в задаче 18. Старый `memory_kv` — адаптер над тем же разделом. `test_storage`
  229/229 (контракт records на 1 и 4 шардах, SQL через файл с шардов 1 и 3, файл удалён).
- Задача 9, после ревью безопасности: временный файл SQL роли `memory` лежал прямо в общем
  временном каталоге с правами по умолчанию (0644) — другие локальные пользователи могли читать данные
  бота. Теперь — каталог `mkdtemp` (0700), удаляется вместе с хранилищем (67887f4); тест RED → GREEN.
- Задача 10. Ruling: выражения пространства строятся по двум «семействам» upsert — `ON CONFLICT`
  (SQLite, Postgres) и `ON DUPLICATE KEY` (MySQL) — по полю `sql_dialect::upsert`, плюс поля
  `returning`, `order_bytes` (Postgres `COLLATE "C"`), `lock_suffix` (`FOR UPDATE`); ветвления по
  имени базы нет — цена: третий синтаксис upsert потребует третьего шаблона. Ruling: без `RETURNING`
  `put` и `add` идут транзакцией (запись + чтение; у `add` сначала `SELECT … FOR UPDATE` и проверка
  целого) — цена: 3–4 выражения у MySQL на `put`/`add`. Колонки `key/value/expires_at/version` в
  кавычках диалекта (`key` зарезервирован в MySQL). Таблица — `CREATE TABLE IF NOT EXISTS` (режимы
  схемы — задача 16). `check_records`: sqlite 252/252 (весь `test_storage`), postgres 90/90, mysql
  39/39.
- Задача 11. Ruling: конвейер — автоматический (как autopipelining ioredis): команды копятся, пока
  пачка в полёте, следующая уходит одной записью; один «водитель» пишет и читает, сокет не делят
  чтение и запись — цена: задержка пачки = время ответа предыдущей. Ruling: скрипты — `EVALSHA` с
  `SCRIPT LOAD` при первом использовании и повтором после `NOSCRIPT` (не выполнялся — безопасно) —
  цена: один лишний обмен на скрипт на соединение. Ruling: `atomic_batch` у redis — нет (пачек
  действий в провайдере нет; MULTI/EXEC — когда понадобится) — цена: `caps.atomic_batch = false`.
  Проверка `idle_alive()` перед пачкой: сервер, перезапущенный во время простоя, — переподключение
  без ошибки. Старый класс `redis` (повтор `INCRBY` после обрыва) остаётся до задачи 17, где
  удаляется. Поддельный сервер: 1000 `INCRBY` из 50 задач — итог 1000, порядок верный, обменов меньше
  1000; обрыв при 10 в полёте — 10 × `unknown_outcome`, ничего не применено; нет сервера —
  `unavailable`. Valkey: `check_records`, pub/sub. `test_redis` 73/73.
- Задача 11, после ревью безопасности: пространство и ключ склеивались через `:` — пространство «a»
  с ключом «b:c» совпадало с «a:b» + «c». Теперь имя пространства кончается байтом 0x1F (его не
  бывает ни в ключах, ни в именах); `scan` отбирает ключи значений по остатку после пространства, а не
  по суффиксу версии — иначе ключ «v» принимался бы за версию (9516321, тест RED → GREEN).
- Задача 12. `check_errors(any_sql&, pool, name)`: дубликат ключа — `constraint`, неизвестная таблица —
  `invalid`, все соединения заняты транзакциями — `timeout`. Ruling: `any_sql::set_busy_timeout` —
  в адаптере (нужен тесту и пригодится конфигу) — цена: метод в интерфейсе. sqlite 255/255,
  postgres 93/93, mysql 42/42.
- Контрольная точка после задачи 12: `lib` 87/87, бот 2/2.
- Задача 13. Ruling: старый реестр (`open.*`: `register_scheme`, `storage_schemes`, `open_provider`,
  `open_storage`) остаётся до задачи 17 — бот и `fake_bot` ещё открывают хранилище через него; новый —
  `cbot.storage.roles` (`register_provider<P>`, `provider_schemes`, `open_role`, `role_handle`) — цена:
  два реестра до задачи 17. Ruling: встроенные провайдеры регистрирует `providers/builtin.cpp` —
  единица реализации модуля `cbot.storage.roles` (общий код их не импортирует); загружаются при
  первом поиске схемы. Повтор того же типа под той же схемой — ничего, другой тип — `logic_error`.
  Аннотация `cbot::storage_provider` — в `cbot.storage`; сборщик `scan_providers<Roots...>()` и
  `register_providers<Roots...>()` — в `cbot.modules.scan`, `cbot::app` вызывает его в конструкторе.
  SQL-часть роли (`sql_engine<P>`, `any_sql`, records поверх SQL) — частичная специализация, есть
  только у `sql_provider`. Найдено и исправлено до коммита: рекурсивный `std::call_once` (регистрация
  встроенных шла через ту же функцию, что их загружает) — самоблокировка теста; теперь регистрация
  пишет в таблицу напрямую. `test_storage_core` 44/44, `lib` 87/87.
- Задача 14. Ruling: неизвестная схема URL проверяется не при разборе конфига, а при старте
  (`check_role_schemes(roles, provider_schemes())`, текст `storage.cache: unknown scheme "redls"
  (expected: …)`): схемы пользовательских провайдеров регистрирует конструктор `cbot::app`, а
  `load_config` вызывается раньше — проверка при разборе отвергла бы законную схему — цена: опечатка
  в схеме видна при старте, а не при чтении файла (до открытия хранилищ). Ruling: значение роли —
  URL, если в нём есть `:` или это `memory`; иначе это имя другой роли. Цикл разрешается начиная с
  `default` (текст: `storage: a cycle: default -> a -> b -> a`). `sqlite::memory:` при `threads > 1` —
  ошибка для любой роли; `memory` — нет (общее хранилище, задача 9). `bot.cpp` берёт роль `default`
  через `storage_roles` (все роли — задача 17). `test_config` 37/37, `lib` 87/87, бот собран.
- Задача 8: шаг 1 был сделан (3911b64, 0c4d690), галочка не была поставлена — поставлена 2026-12-03.
- Задача 15 (сессия 2026-11-25 оборвалась на лимите посреди задачи; закончена 2026-12-03).
  Ruling: аннотации `cbot::table/column/key/version/collection_impl` — в `cbot.storage` (рядом с
  `storage_provider`), а не в `modules/annotations.cppm`: коллекции и фасад их читают, а хранилище не
  импортирует модули — цена: нет. Ruling: помощники раскладки строк (`column_of`, `to_sql`,
  `from_sql`, `row_to`, `row_fields_ok`) переехали из `database.cppm` в `cbot.storage`
  (`cbot::storage::rows`): отдельный модуль `cbot.storage.rows`, импортированный в `database.cppm`,
  ломал его BMI в GCC 16 («Bad file data»), пробовалось и с `export import`, и без — цена: базовый
  модуль крупнее. Ruling: `sql_records` обобщён до `sql_table<E>` (records — одна текстовая колонка,
  коллекция — колонка на поле; одни выражения из данных диалекта). Ruling: реестр — `task<collection<K,
  T>*> collections::open<K, T>(name)` вместо `get(name)`: открытие таблицы — запрос к базе; открывается
  один раз на имя, другой `K`/`T` под тем же именем — `config_error`. Ruling: концепт своей реализации
  `collection_impl_type` требует `key_type`, `value_type`, конструктор от `role_handle&` и
  `get/put/create/replace/remove`; `get_versioned`, `scan`, `add` у своей реализации — `storage_error
  (unsupported)` — цена: своя FSM без версий (FSM они не нужны). Адаптер своей реализации — виртуальный
  (строит библиотека, автор не пишет `virtual`; спека 4.5). Ruling: ошибки «role provides neither
  records nor sql» при старте нет — такой провайдер не проходит концепт `storage_provider_type` уже
  при `register_provider<P>` (задача 13), то есть ошибка компиляции — цена: нет. Ruling: ключ — целое
  десятичным текстом (в SQL по колонкам — целочисленный столбец), строка как есть, пара/кортеж — части
  через 0x1F, часть с 0x1F — `invalid`; порядок целых в `scan` не сохраняется («10» < «9»), поэтому
  `scan` — только у строкового ключа (переход на кодирование кортежей FoundationDB — если понадобится
  диапазон по составному ключу). Подсказка шарда — целый ключ или первая целая часть составного.
  Найдено: GCC 16 вычисляет операнд каждого `co_await` в `&&`/`||`/`?:` заранее, если выражение —
  аргумент вызова или операнд `co_return` (PR 101027): `expect(co_await remove(1) && !(co_await
  get(1)))` выполнял `get` раньше `remove`. Проба `lib/tools/probes/phase4c/await_shortcircuit`,
  правило в `CLAUDE.md`; код библиотеки чист (4 места с `co_await` в операнде — инициализация
  переменной или `if`, это верно); 13 мест в тестах переписаны через именованные переменные
  (`kv_checks`, `test_storage`, `test_transfer`, `test_contracts`, `test_collection`). `test_collection` 19/19, `lib` 88/88, бот 2/2.
- Задача 16 (начата 2026-12-03, сессия оборвалась на лимите; закончена в тот же день). Ruling: сверка
  схемы — в `cbot.storage.sql_records` (`plan_schema` — чистая функция, `apply_schema` — корутина над
  любым движком), `schema_sql<T>` — в `cbot.storage.collection`, а не новый модуль
  `cbot.storage.schema`: сверке нужны `table_statements` и шаблон движка, а отдельный модуль,
  импортированный рядом, в задаче 15 ломал BMI («Bad file data») — цена: `sql_records` крупнее.
  Ruling: диалект даёт `columns_query` (имя, тип, NULL 0/1, ключ 0/1 по имени таблицы: sqlite
  `pragma_table_info(?)`, postgres/mysql `information_schema`), `alter_column` (postgres `TYPE … USING`,
  mysql `MODIFY`; у SQLite пусто). Типы сравниваются без регистра, длины, `CHARACTER SET`, `COLLATE`
  (`VARCHAR(255) … utf8mb4_bin` = mysql `varchar`) — цена: collation ключа в чужой таблице не
  проверяется. Ruling: при `create` любое расхождение — `config_error`, и не выполняется **ничего**
  (ни одной добавленной колонки) — база не тронута (Review Focus 4); в тексте — SQL миграции:
  `ALTER … TYPE/MODIFY` там, где диалект умеет, иначе (SQLite или сменился ключ) — перестройка в
  безопасном порядке документации SQLite (`CREATE x_new` → `INSERT … SELECT` → `DROP x` → `RENAME
  x_new TO x`, в `BEGIN/COMMIT`): переименование старой таблицы первым с 3.25/3.26 переносит на неё
  ссылки триггеров, представлений и внешних ключей (https://www.sqlite.org/lang_altertable.html;
  прошлая сессия писала обратный порядок — исправлено). Тест выполняет предложенный SQL на sqlite,
  postgres и mysql: после него `validate` проходит, строки целы. Ruling: недостающая NOT NULL колонка
  добавляется с `DEFAULT (0)` / `DEFAULT ('')` — константа в скобках: MySQL 8 принимает умолчание у
  TEXT только выражением (8.0.13+, Percona, Django #32503); SQLite 3.54.1 его принимает (замерено,
  хотя документация перечисляет «expression in parentheses» среди запретов `ADD COLUMN`); MySQL 8 у нас
  не тестируется — только MariaDB. Ruling: `INTEGER PRIMARY KEY` SQLite отдаёт с `notnull = 0` —
  у ключа NULL не сравнивается. Ruling: шарды открывают одну таблицу одновременно: неудавшееся
  изменение (`storage_error`) пересчитывается один раз. Замерено: без повтора четыре одновременных
  открытия падают на postgres («столбец level уже существует») и mysql (`Duplicate column name`) в 5
  из 5 прогонов; с повтором — 0 (известная гонка `CREATE TABLE IF NOT EXISTS` в Postgres — BUG #9956).
  Ruling: `validate` на отсутствующей таблице — ошибка с `CREATE TABLE`; лишние колонки базы — не
  ошибка. Ruling: режим — только на коллекцию (`collections.<имя>.schema`, задача 14); режима на роль
  (спека 6: «на коллекцию или роль») нет: значение роли в конфиге — строка-URL, места для режима нет
  без смены формата — цена: прод с `validate` пишет режим у каждой коллекции; таблицы библиотеки станут
  коллекциями в задаче 17 и получат тот же ключ. Опора сверена: Ent — только добавление, удаление
  опцией `WithDropColumn` (https://entgo.io/docs/migrate/); GORM `AutoMigrate` сам меняет размер типа и
  снимает NOT NULL (https://gorm.io/docs/migration.html) — мы нет (решение 8); Hibernate `validate`
  называет одно расхождение за раз — мы все. Тесты не пустые: подмена сравнения типов на «всегда
  равно» роняет `check_schema`. Ruling: SQL-диалект без `columns_query` (чужой плагин): `create` —
  только `CREATE TABLE IF NOT EXISTS`, `validate` — `config_error` (сверить нечем; молчаливый успех
  выдавал бы непроверенную базу за проверенную). `test_collection` 35/35, `test_postgres` 108/108,
  `test_mysql` 55/55, `test_storage` зелёный, `lib` 88/88.
- Задача 17 (2026-12-03). Ruling: фасад `database` — над ролью: KV — пространство записей `kv`
  (SQL — таблица `cbot_kv`, KV-базы — префикс `kv`; конфиг — `collections."kv@<роль>"`, у роли
  `default` и `"kv"`), TTL — на вызов, как было; `get/set/remove/incr/compare_and_set` отдают `op<R>`
  (попадание в память — без кадра, спека 9), остальное — `task`. `shard_storage` (один на шард):
  каждый различный URL открывается один раз, у каждой роли свой фасад, общие `collections`;
  неизвестная роль — `storage_error(invalid, "no storage role 'x' (configured: …)")`. Ruling: `db.tx`
  — транзакция SQL роли; KV в ней — та же таблица `cbot_kv` через `sql_space<tx_engine>` (records
  поверх открытой транзакции, `tx_engine` — движок над `sql_tx`); у роли со своими записями
  (memory, redis) KV внутри `db.tx` — `storage_error(unsupported)` — раньше такой KV молча шёл мимо
  транзакции (`dynamic_cast` в старом `database::tx`) — цена: на `memory` KV и SQL не атомарны вместе
  (и не были). Ruling: `pipeline(batch_mode, …)` всегда отдаёт `independent_results`; `independent`
  внутри `db.tx` — `invalid` (упавшее выражение кончает транзакцию). Ruling: `migrate` остаётся SQL-
  таблицей `cbot_schema`, а не коллекцией (спека 5.1): миграциям нужен SQL, у версии нет ключа —
  цена: имя таблицы версий не переопределяется. Ruling: данные библиотеки — `cbot::bot_data`
  (`fsm`: (чат, пользователь) → `detail::fsm_record`, TTL — `dialog_timeout` при открытии;
  `user_data`/`chat_data`: (имя типа, id) → `json::raw_json`; `buttons`: hex-ключ → запись, 30 дней;
  `jobs`: id → `cbot::job_record`, `jobs_t::attach(job_store&)`); ключи без префиксов `fsm:`, `btn:`,
  `job:` (пространство даёт коллекция); `store_buttons(bot_data&, kb)`, `b.data()`, `c.db("role")`.
  `services::dialog_timeout` теперь — только `ask()`: TTL FSM — свойство коллекции, задаётся при
  открытии (`dialog_timeout_s` или `collections.fsm.ttl_s`); у `fake_bot` — `fake_bot_options::dialog_timeout`
  (тест TTL переписан: отдельный бот с 1 с и контроль «в пределах — состояние есть»). Ruling: строка-
  тип раскладывается по колонкам, только когда записи роли — таблицы её SQL (`records_over_sql()`);
  у `memory` (свои записи + SQLite) — JSON в разделах памяти (без кадра), иначе `user_data`
  (`raw_json` — строка-тип) уходил в общий файл SQLite; имя пространства — по тому же признаку.
  Ruling: `bot.cpp` открывает все роли конфига на каждом шарде (шарды j > 0 — после сигнала шарда 0,
  как раньше), особого случая `memory` нет (провайдер сам делит хранилище); `check_role_schemes`
  вызывается в `bot::run()` до шардов — найдено: с задачи 14 она не вызывалась нигде. Удалено:
  `kv_store`, `sql_database`, `capability`, `versioned`, `legacy_sql_kind`, `sql_store.*`, `open.*`,
  `providers/shard_sql.*`, `make_memory_kv`, старый клиент Redis (`open_redis`), бэкенды sqlite/postgres
  для `sql_store`. Найдено и исправлено: (1) SQLite — несколько соединений переключают новый файл в WAL
  одновременно: всем, кроме одного, `SQLITE_BUSY` сразу, без обработчика занятости (повышение
  блокировки, грозящее взаимной блокировкой) — повтор до `busy_timeout` (WAL — свойство файла);
  раньше маскировалось тем, что `fake_bot` открывал шард 0 первым; на 4 шардах `test_example_n4`
  висел в 5 из 10 запусков, после — 0 из 10; (2) `fake_bot`: шард, не открывший состояние, вешал
  конструктор навсегда (0 % CPU) — теперь отметка старта — RAII, упавший шард останавливает остальные,
  конструктор бросает ошибку (проверено без повтора WAL: падение за ~0,3 с с «database is locked»).
  Тесты: `test_database` переписан на роли (85), `test_storage` (161: фасад над `memory` на 4 шардах,
  транзакции освобождают файл — проверка записью), `kv_checks` — `check_kv`, `check_kv_versions`,
  `check_tx` над фасадом (sqlite, memory, postgres, valkey); старые наборы `test_postgres`/`test_redis`
  перенесены на фасад и провайдер; `bench_storage` — строка `database` над ролью `memory`, `--pg`
  берёт URL. Для задачи 24: старая `cbot_kv` (без `version`, `expires_at BIGINT`) при `create` роняет
  старт с SQL; сверка задачи 16 считает SQLite `BIGINT` ≠ `INTEGER`, хотя сродство одно — сравнивать
  типы SQLite по сродству. Замер (`openssl-release`, `uptime` load 2,6, два прогона): `database`
  152–153 нс/оп (строка бенча — корутина-лямбда + разбор JSON строки), `mem_any` 49–50, `mem_space`
  35–36 — цель спеки 9 (≤ 90 нс) не достигнута; разбор — в приёмке (задача 25), без подгонки бенча.
  `lib` 88/88 (с `_n4`), бот 2/2, postgres/mysql/valkey — на настоящих серверах.
- Задача 18 (2026-12-03). Ruling: общие KV- и SQL-вызовы фасада — CRTP-основа `db_api<D>` (над
  `D::kv()` — пространство записей, и `D::run(sql, params)`); `database` — привязка из конфига
  (`any_records`, `any_sql`), `static_database<P>` — статическая: KV прямо в `P::space` (или
  `sql_space<sql_engine<P>>` у провайдера только с SQL), SQL — `sql_engine<P>`, без косвенных вызовов;
  `tx`, `pipeline`, `migrate` статического фасада — фасада роли из конфига (операторы транзакции и так
  идут через `sql_tx`) — цена: внутри `db.tx` вызовы виртуальные. Ruling: `storage::role<N, P = void>`
  (`fixed_name` — в `cbot.core`): `P = void` — `database&`, иначе — `static_database<P>&`; объект на
  шард из `shard_storage::bound<P>(роль)` (кэш по (роль, P)), DI — как `provided_` (один на шард на
  тип); ошибки старта: неизвестная роль — `config_error` «module 'lost': no storage role 'nope'
  (configured: …)», чужая схема в URL — «storage role "cache" (memory:) is bound to …redis_provider in
  code». Ruling: пространство KV статического фасада открывается синхронно (конструкторы модулей
  синхронны): у провайдера записей — `open_space`, который должен ответить готовым `op` (memory, redis
  — да), иначе `config_error` «bind it from the config»; у SQL — `sql_space` из уже созданной таблицы
  `cbot_kv`. Ruling: закрытый набор `with_db` — встроенные провайдеры (`storage::builtin_providers`,
  новый модуль `cbot.storage.providers.builtin` — единственный список типов; регистрация схем осталась
  в `builtin.cpp` вместе с псевдонимами `postgresql`/`mariadb`); провайдер пользователя (найденный
  сканированием) — через адаптер (`database&`), а не инстанцированием: `context` не видит пространство
  имён приложения — цена: блок `with_db` над пользовательским провайдером — с косвенными вызовами.
  `c.db<"cache", P>()` — статический фасад. Тест: `test_modules` 63/63 (роли на 4 шардах — объект на
  шард, второй модуль получает тот же; `c.db<"cache", memory_provider>()`; `with_db` выбрал
  `static_database<memory_provider>`; обе ошибки старта). Замер (`openssl-release`, load 3,3, три
  прогона подряд, строки в одном заходе): `ready` 10,2–10,5; `mem_space` 35,6–36,9; `mem_any`
  48,0–49,8; `db_static` (`static_database<memory_provider>::get<std::string>`) 102,6–104,2; `db_any`
  (`database::get<std::string>`) 114,6–120,3; `coll_any` (`collection<std::string, std::string>`)
  118,0–130,4 нс/оп. Цели спеки 9 не достигнуты: static ≤ 2× `ready` (~21) — 103; `database get<T>`
  ≤ 90 — 115; any ≤ static + 10 — +12. Причина (`perf record -e cycles:u`): разбор JSON значения
  (`yyjson_read_opts`, `read_root_single`, `expected<string>`) с `malloc`/`free` документа yyjson на
  каждый разбор и копии строк ключа и значения — реализация, не дизайн; разница any − static ≈ 12 нс —
  цена адаптера (vtable), принятая в спеке 4.5 (оценка была +6). Строки «collection get static» нет:
  коллекции всегда через адаптер (спека 4.5, решение моё). Сетевой путь по коду — 6–7 кадров
  (`get_slow` → `sql_space::do_get` → `sql_table::get` → `sql_engine::query` → `with_retry` →
  `lease::run` → корутина соединения) при цели ≤ 3 — реализация (слои сливаются). Оба пункта — в
  приёмку (задача 25): аллокатор yyjson на поток и путь строки без разбора, слияние слоёв SQL.
- Задача 19 (2026-12-03). Ruling: части `tiered:<a>+<b>` — имена ролей или URL; `storage_roles`
  подставляет вместо имени URL роли (провайдер открывает URL: имён ролей он не видит), в части
  экранируются только `%`, `+`, `?` (`tiered_part`/`tiered_unpart` — в ядре `cbot.storage`, рядом с
  `parse_url`: конфиг не импортирует провайдер); `tiered` поверх `tiered`, часть без роли — ошибки
  конфига; `check_role_schemes` проверяет и схемы частей. Ruling: провайдер открывает свои части как
  отдельные роли (`open_role`) — у роли `default` и у постоянной части `tiered` по своему движку и
  пулу к одной базе — цена: лишние соединения (по одному на шард). Ruling: чтение — кэш (готовый `op`
  при попадании в память), промах — постоянная роль и запись в кэш на `?ttl` (по умолчанию 300 с);
  в значении кэша — версия постоянной записи (`<версия>\n<значение>`), иначе CAS по версии кэша
  ломался бы; `put` обновляет кэш (TTL — меньший из `?ttl` и TTL записи), `create`/`replace`/`remove`/
  `add` удаляют запись кэша — и при отказе CAS: иначе петля «прочитать → CAS» крутилась бы на
  устаревшей версии до истечения `?ttl`; `scan` — из постоянной. `caps` — `ttl` и `cas`
  (статические: концепт требует `constexpr`), постоянная роль без них — `config_error` при открытии
  пространства. Ограничение (документировано в интерфейсе): запись мимо кэша и истечение записи,
  которую промах положил в кэш, видны через `tiered` с опозданием до `?ttl` (у записи нет срока в
  `record`). Ruling: `tiered` не входит в `builtin_providers`: пространства он открывает асинхронно,
  статической привязки у него нет — `with_db` даёт ему фасад из конфига. Предупреждение при открытии
  (на шарде 0): `tiered_notice` — «storage tiered (memory: over sqlite:): a write that bypasses this
  role is seen through it after up to 1s (the cache's ttl)». `test_storage` 192 (`check_records` на
  `tiered:memory+sqlite::memory:?ttl=1`, запись мимо кэша не видна до TTL и видна после, попадание —
  без кадра, версия постоянной записи, отказ CAS), `test_config` 42.
- Контрольная точка после задачи 19 (2026-12-03, load 3,7): полный `lib` — 88/88 (с вариантами
  `_n4`, postgres/mysql/valkey — настоящие серверы), бот 2/2.
- Скорость (по просьбе пользователя — до задачи 20, 2026-12-03). Замеры — `openssl-release`
  (`-O3 -fhardened`), `bench_storage` с новым фильтром строк `CBOT_BENCH_ROWS`, время и
  `perf stat -e instructions:u` (разность прогонов 1 и 3 млн); профили — `perf record -e
  instructions:u`. (1) JSON: строка без экранирования и не-ASCII, целое в строгой форме, `bool` —
  без yyjson (остальное и все ошибки — yyjson: смысл и тексты прежние); документ yyjson — в пул потока
  (64 КБ, `yyjson_alc_pool_init`; не влез — обычный аллокатор); `json::parse_into(json, T&)` — разбор в
  готовый объект, `parse<T>` выражен через него. (2) Фасад и коллекции читают значение прямо в
  `optional`, который держит `op` (`op(std::in_place, …)`): было пять перемещений значения, стало одно.
  (3) `any_records::get` и `memory_space::get` — по `std::string_view`; раздел памяти ищет прозрачным
  компаратором `(id, string_view)`, ключ копирует только для чужого шарда, запись строит прямо в
  `op`. Проверено и отвергнуто: хеш-таблица вместо `std::map` в разделе — хуже (584 против 551 инстр.).
  (4) Удалён мёртвый атомарный счётчик операций раздела (`lock xadd` на вызов; читатель удалён в
  задаче 17). (5) Сетевой путь: `pool::acquire` — `op<lease>` (свободное готовое соединение — без
  кадра), обмен — в кадре `with_retry` (`lease::begin/end/failed`, ими же пользуется `lease::run`),
  `sql_engine::query` отдаёт задачу `with_retry` (оператор и параметры — во владеющем функторе),
  `sql_table::get_as<Out>(key, conv)` вместо `sql_space::do_get`: от вызова пользователя до соединения
  3 кадра (`get_slow` → `get_as` → `with_retry`), было 7. Итог (нс/оп, load 2–3, три прогона): `ready`
  10; `mem_space` 36 → 22; `mem_any` 49 → 21; `db_static` 103 → 51–53; `db_any` 115 → 48–50;
  `coll_any` 118 → 50–52; `db_sqlite` (фасад над `sqlite::memory:`) 16 091 → 14 532 инстр./оп, время
  ~11 мкс — в шуме (переход в `offload` и SQLite). Цели спеки 9: `database get<T>` ≤ 90 — да; any ≤
  static + 10 — да (≈ 0); ≤ 3 кадров — да; статическое чтение записи ≤ 2× `ready` — 22 нс ≈ 2,1×
  (на границе); типизированное (`collection`/`static_database` `get<T>`) — ~50 нс: сверху разбор JSON
  и копия значения из раздела в `record`; убрать её можно только чтением по ссылке в грани records
  (обратный вызов над записью в разделе) — изменение интерфейса провайдеров, оценка −10 нс — на
  решение пользователя. `lib` 88/88.
- Решения пользователя (2026-12-04, перед задачей 20). (1) Типизированное чтение из памяти ~50 нс
  принято как есть (цель спеки 9 «≤ 2× `ready`» для `get<T>` не достигнута — сверху разбор JSON);
  чтения по ссылке в грани records не будет. (2) Спека 7.4 правится: отметка диалога удаляется, когда
  диалог закончился сам (ответ, команда, таймаут ожидания, ошибка, лимит времени обработчика); диалог,
  оборванный остановкой бота (`dialog_cancelled{shutdown}`, остановка шардов), отметку **сохраняет** —
  хук вызывается на следующем старте. Причина: иначе обычный рестарт (деплой) молча теряет диалоги, и
  хук срабатывал бы только после падения процесса.
- Задача 20 (2026-12-04). Метка транзакции — `bool in_transaction` в `promise_base` (размер 40 → 40,
  проба задачи 1); ставит её кадр `sql_engine::transaction` (`co_await detail::mark_transaction()`,
  без приостановки), через него идут все пути `db.tx`, `pipeline(atomic)` и `migrate`. `ask()`
  проверяет цепочку `parent` (`detail::inside_transaction()`) **до** отправки вопроса. Ruling:
  задача, запущенная через `scope::spawn` изнутри `db.tx`, — уже другая задача (у неё нет `parent`
  к транзакции), её `ask()` не запрещён — как и `ask()` другого обработчика; цена, если неверно:
  такой `ask()` держит соединение до таймаута (как до задачи 20). Ruling: хранилище по умолчанию
  выбирается `#ifdef CBOT_WITH_SQLITE` в `config.cppm` (дефайн уже публичный у `cbot_lib`, им
  пользуются `memory.cppm`, `builtin.cppm`). Ruling: предупреждение «nothing survives a restart»
  — для каждой роли `memory`, кроме `cache` (её смысл — терять; иначе его печатал бы любой бот:
  `cache` по умолчанию — `memory`); на шарде 0 после открытия ролей; предупреждение `tiered` —
  из задачи 19. Отметки диалогов (решение пользователя выше): коллекция `dialogs` ((чат,
  пользователь) → `dialog_mark{handler, started_unix_ms}`) в `bot_data`; пишется при первом
  `next_update()` сессии; удаляется в `run_session` через `detail::unstoppable`, если диалог
  закончился сам; при `dialog_cancelled{shutdown}` или остановке сессии вместе с ботом (не по
  лимиту времени) — остаётся. Ruling: не записалась отметка — `log::warn`, диалог идёт дальше
  (теряется только отчёт после рестарта). Ruling: имя обработчика ставит `router::route` в
  `context::handler_name()` — `string_view` на ключ `commands_` или `entry.what` модуля, без
  аллокаций на горячем пути; правила простого API кроме команд — `"<lambda>"` (по плану).
  Хук: `router::on_dialog_interrupted(h)` — Ruling: хуков может быть несколько (каждая регистрация
  добавляет, `include` переносит хуки вложенного роутера), каждый вызывается, исключение — в лог;
  модули — `[[=cbot::on_dialog_interrupted]]` (тип в `cbot`, не в `cbot::on`: это не правило
  выбора обработчика), сигнатура проверяется `rules_error` («on_dialog_interrupted takes (context&,
  interrupted_dialog) and returns task<>»), таблица `module_rules::interrupted` строится
  сканированием (`tables::interrupted`), выключенный модуль пропускается. Ruling: хук вызывается
  не на шарде 0, а на шарде чата (`dispatcher::report_interrupted_dialogs()` на шарде 0 делает
  `scan` и рассылает отметки по `shard_of(chat)`, как `route_update`), в очереди этого чата — до
  его обновлений (`cbot::bot` вызывает его после `jobs.resume_stored()`, до опроса); отметка
  удаляется после хуков (`unstoppable`); иначе `c.state()`/`c.db()` хука ходили бы в чужой шард.
  Ruling: контекст хука — новый конструктор `context(services&, chat, user)` (пустое обновление,
  `chat()`/`user()` — из владеемой пары; `reply`, `state`, `user_data` работают, `msg()` бросает).
  Ruling: `collection::scan()` без префикса — для любого типа ключа (составной ключ разбирается
  `keys::decode`); `scan(prefix)` по-прежнему только для текстовых ключей. Ruling: тест «убитого
  процесса» — два `fake_bot` подряд на одном файле `sqlite:` (новая опция
  `fake_bot_options::storage`, по умолчанию `"memory"`) и `fake_bot::interrupted_dialogs()` (то же,
  что `cbot::bot` на старте); первый бот разрушается с диалогом в `ask()` — это путь
  `dialog_cancelled{shutdown}`, а не `drain_timeout = 0` из плана (при решении пользователя оба
  сохраняют отметку); путь «сессия остановлена вместе с ботом посреди работы» отдельным тестом не
  покрыт. «Лог молчит» без хука не проверяется (в тестах нет перехвата лога) — проверено «ничего не
  отправлено, отметки нет». Найдено вариантом `_n4`: копирующий конструктор `router` (свой, из-за
  дерева областей) не копировал новые хуки — исправлено. Итог: `test_dialog` 52, `test_modules` 65,
  `test_config` 42; `openssl` — `lib` 88/88, бот 2/2; ASan и TSan (`CBOT_TEST_THREADS=1` и `4`) —
  `test_dialog`, `test_modules`, `test_storage`, `test_router`, `test_bot`: 0 падений, 0 отчётов
  (load 5–7).
- Задача 20, доработка (2026-12-04, предложение принято пользователем): хук — у конкретного
  диалога. Имя диалога (`dialog_mark::name`, `interrupted_dialog::name`; было `handler`) — команда,
  обработчик модуля (`"shop::quiz"`) или имя из `c.dialog_id("order")` (до первого `ask()`).
  Простой API: `b.on_dialog_interrupted("signup", h)` — диалог команды;
  `b.on_dialog_interrupted(cbot::dialog_name("order"), h)` — диалог другого правила; модули —
  `[[=cbot::on_interrupted<&shop::quiz_lost>{}]]` на обработчике (метод объявлен раньше
  обработчика, как у `guard<&f>`; сигнатура — `rules_error`). Отметка идёт только в свой хук;
  общие (`b.on_dialog_interrupted(h)`, `[[=cbot::on_dialog_interrupted]]` модулей) получают
  диалоги без своего. Ruling: имя проверяется с обеих сторон — на старте (`check_dialog_hooks`:
  хук команды, которой нет у бота, → `std::logic_error` с подсказкой; команда модуля → подсказка про
  `on_interrupted`; `dialog_name`, совпадающее с командой, → ошибка) и при вызове
  (`c.dialog_id` с именем, которое не объявлено `dialog_name`, или после первого `ask()` →
  `std::logic_error`); цена — `c.dialog_id` без своего хука невозможен (он и не нужен: без хука имя
  ни на что не влияет). Ruling: одно имя — один свой хук (повтор — ошибка при регистрации); хук
  выключенного модуля пропускается, отметка уходит в общие. Ruling: отметку, которую не взял ни один
  хук, хотя хуки у бота есть, — `log::info` с именем (вероятно, переименованный обработчик); у бота
  без хуков — молча (спека 7.4). `test_dialog` 61, `test_modules` 67 (N = 1 и 4).
  Прогон: `openssl` — `lib` 88/88, бот 2/2; ASan и TSan (N = 1 и 4) — `test_dialog`, `test_modules`,
  `test_router`, `test_bot`: 0 падений, 0 отчётов.
- Задача 21 (2026-12-04). `cbot::storage::sql_text<A...>` — `consteval` из литерала, считает `?`
  (`count_placeholders`, `constexpr`: вне `'…'` — `''` внутри даёт две строки подряд, счёт тот же —,
  `"…"`, `--…\n`, `/*…*/`); несовпадение — `throw` строки из `std::define_static_string` в
  `consteval`: GCC 16 печатает её в ошибке («uncaught exception '(const char*)(&"SQL has 1
  placeholder(s), 0 argument(s) given")'», проба `/tmp`, `std::format` в `consteval` недоступен —
  число собирается вручную). Ruling: вместо «вызова не-`constexpr` функции с именем-сообщением» из
  плана 4c — `throw` текста: в ошибке видны оба числа, а имя функции чисел не несёт. `db_api::query/
  one/exec` принимают `sql_text<std::type_identity_t<A>...>` или `dynamic_sql{text}`; для
  `dynamic_sql` счёт — в корутине-помощнике (`query_rows/first_row/affected`, флаг `count`), то есть
  `storage_error(invalid)` приходит при `co_await`, а не при вызове; путь литерала платит один
  `bool`. `std::string` без `dynamic_sql` больше не принимается (ошибка компиляции «no matching
  function»). Ruling: нижний слой (`any_sql::query`, `sql_engine`, `database::run`) не проверяется —
  это не API запросов пользователя, SQL там собирает библиотека (схема, `sql_records`, `insert`);
  вызовов фасада с текстом, собранным во время работы, в библиотеке, тестах и боте не нашлось.
  Тесты «не компилируется» — `cbot_compile_fail(<имя> EXPECT <regex>)` (`cmake/CbotTargets.cmake`):
  цель `EXCLUDE_FROM_ALL`, тест ctest собирает её (`LABELS compile_fail`, `RESOURCE_LOCK` — две
  ninja в одном каталоге сборки не запускаются, `LC_ALL=C`); `sql_count` (RED: компилировалось) и
  `text_args` (проверка текстов модулей из 4b уже была — тест её закрепляет; ловит
  `__invalid_arg_id_in_format_string`). `test_database` 89; `lib` 90/90 (с двумя compile_fail), бот 2/2; ASan и
  TSan `test_database` — 0 отчётов.
- Задача 22 (2026-12-04). Модуль `cbot.config.check` (`src/app/config_check.cppm`):
  `check_config<T>(json, env_source, path) -> config_report<T>{value, errors, unknown}` — обход
  рефлексией: база (`bases_of`), вложенные агрегаты, `map<string, struct>`, `optional<struct>` —
  поле за полем, остальное (скаляры, `variant`, `vector`, `raw_json`) — `json::parse_into` целиком с
  путём (новый параметр `at` у `parse_into`; новая `json::members` — ключи с сырым JSON). Ошибки — все
  сразу, «путь: что»; неизвестные ключи — список путей. Затем `CBOT__A__B` (сегменты в нижний
  регистр; строковое поле — текст как есть, остальные — JSON; `variant` со строкой — JSON, иначе
  строка; `map` создаёт запись; несуществующий путь — ошибка с именем переменной), затем аннотации:
  `[[=cbot::range]]` (целое и `optional<целое>`), `[[=cbot::required]]` (нет ключа или `null`),
  `[[=cbot::secret]]` (`@file:<путь>`, без хвостового перевода строки; значение не попадает ни в одну
  ошибку). `required`/`secret` — в `cbot.button.annotations` рядом с `range`. Ruling: имена
  переменных перечисляются — `env_source{get, names}` (`process_env()` — по `environ`/`_environ`);
  `parse_config` с прежним `std::function`-поиском остаётся (без `CBOT__`, для тестов и фаззинга).
  Ruling: `CBOT_TOKEN`, `CBOT_STORAGE`, `CBOT_BUTTON_SECRET` — псевдонимы `CBOT__TOKEN`,
  `CBOT__STORAGE__DEFAULT`, `CBOT__BUTTON_SECRET` (если новых нет) — `@file:` работает и для них;
  `storage`, заданное строкой (или отсутствующее), при любой `CBOT__STORAGE__<РОЛЬ>` становится
  `{"default": <URL>}` (`prepare_config`, до разбора) — смысл прежнего `CBOT_STORAGE` сохранён.
  `validate` собирает все проблемы (`config_problems`), каждая — «путь: что» («threads: 0 (expected
  "auto" or a number 1..256)», «collections.users.schema: expected one of create, validate, off (got
  "drop")»); `config_error` — одна строка или «config: N problems:» со списком; ошибки
  `storage_roles` входят в список. `strict_config: true` — неизвестный ключ — ошибка, иначе
  `log::warn` со списком. Модули: `config<M>()` — тот же `check_config` с путём `modules.<имя>` и
  `CBOT__MODULES__<ИМЯ>__…`; ключ `enabled` — не неизвестный; предупреждение — только на шарде 0.
  Ruling: в конфиге бота поля с диапазоном проверяет `config_problems` (там же для конфига, собранного
  в коде, `bot(config{...})`), аннотация `range` на них не ставится — иначе одна ошибка печаталась бы
  дважды. Ruling: `tg::webhook_config::url` и `secret` получили `= {}`: без этого секция `webhook`
  без них не читалась («webhook.secret: missing»), хотя `secret` по смыслу необязателен (было и до
  задачи 22). Ruling: опечатка в имени модуля в `modules` (`modules.typo`) не проверяется — `raw_json`
  разбирают модули, а секцию без модуля никто не читает (добавить, если понадобится).
  Итог: `test_config` 56, `test_modules` 69; `lib` 90/90, бот 2/2; ASan и TSan (N = 1 и 4) —
  `test_config`, `test_modules`, `test_router`, `test_bot`: 0 отчётов. Настоящий `bot/config.json`
  пользователя проверкой проходит (офлайн, `unshare -rn`, из временного каталога: ошибок и
  неизвестных ключей нет).
- Задача 23 (2026-12-04). `cbot.testing.storage` (`lib/src/testing/storage_checks.cppm/.cpp`,
  в `cbot_lib`, как `fake_bot`): `check_report check_provider(std::string url, check_options{threads,
  name})`; `tests/kv_checks.*` удалены (`git mv` в `storage_checks.cpp`, отчёт — свой счётчик вместо
  тестового `expect`). Ruling: функция синхронная и возвращает отчёт (`checks`, `failed`, `failures`,
  `ok()`), а не `task<void>` из плана: она поднимает свои шарды (`shards` в своём `std::jthread` —
  на потоке вызывающего может быть `event_loop`, а их по одному на поток), и тест проверяет
  `report.ok()`. Состав: KV фасада (`check_kv`), SQL (`check_sql`, `check_errors` с размером пула из
  `?pool=`), транзакция над KV и SQL (`check_tx`, только при `?pool=1`) и схема (`check_schema`) —
  только если записи роли — таблицы её SQL (у `memory` SQL свой, коллекции не в нём); записи
  (`check_records`, пространство `cbot_check` с TTL; у SQL-провайдера — синтез). С `threads > 1`:
  шард 0 гоняет набор, затем все шарды разом — 25 циклов «прочитать версию → CAS → повторить» по
  одному ключу (`shard_hint = 0`), итог должен быть точным. Перед набором — очистка KV фасада и
  `cbot_check`; `pipe_t`/`tx_t` — `DROP IF EXISTS` перед `CREATE` (повторный прогон на той же базе).
  Найдено при первом прогоне (тест завис): исключение набора на шарде 0 оставляло шарды 1..N ждать
  вечно — теперь шард, упавший с исключением, останавливает остальные (`shards::current()->stop()`,
  как `cbot::bot`), а флаг `suite_failed` снимает их ожидание. Ruling: обрыв соединения (классы
  `unavailable`/`unknown_outcome`, повтор только идемпотентного) в общий набор не входит — для него
  нужен перезапуск сервера, это остаётся в `test_postgres`/`test_mysql`/`test_redis`. Тесты: sqlite
  (файл `?pool=1`, `?pool=3` на 4 шардах, `:memory:`), memory (1 и 4), tiered, postgres и mysql
  (`?pool=1` и `?pool=4` на 4 шардах), valkey (1 и 4) — через `check_provider`; `test_database` и
  `test_collection` больше не повторяют эти проверки. Документ — `docs/storage-providers.md`
  (Ruling: по-английски — документация библиотеки для авторов плагинов, как комментарии к коду):
  грани, правила (`op<R>`, экземпляр на шард, без блокировок, классы ошибок и правило повторов, сброс
  остановленного соединения, пароль, `as<P>()`), регистрация, `check_provider`, пример — провайдер
  records на `std::map` (~95 строк кода). Пример компилируется **из самого документа**: CMake
  вырезает блок после `<!-- example: test_storage_example -->` в `build/<preset>/generated/` (документ
  — `CMAKE_CONFIGURE_DEPENDS`), тест `test_storage_example` (1 и 4 шарда: 47 и 48 проверок).
  Мутация: пример с постоянной версией — 11 и 12 провалов (версии, CAS, ABA) — набор ловит.
  Найдено под санитайзерами (sqlite `?pool=3` на 4 шардах, mysql `?pool=4`): параллельные открытия
  таблицы, которой не хватает двух колонок, падали «duplicate column» — `apply_schema` перепланировал
  изменение только один раз, а два открывателя могут выиграть по колонке каждый. Теперь перепланирует,
  пока новый план короче прошлого (кто-то продвинул таблицу), без прогресса — ошибка (настоящая).
  Раньше `check_schema` шёл только с пулом 1, гонку не видел. Итог: `lib` 91/91 (+`test_storage_example`),
  бот 2/2; ASan и TSan — `test_storage`, `test_database`, `test_collection`, `test_storage_example`,
  `test_redis`, `test_postgres`, `test_mysql`: 0 падений, 0 отчётов.
- Задача 24 (2026-12-04). База демо-бота пользователя (`bot/cbot.db`, только чтение): `cbot_kv(key,
  value, expires_at BIGINT)` без `version`, одна строка `stats:messages`; новый бот на её копии не
  стартует («cbot_kv.expires_at: expected INTEGER NULL, found BIGINT NULL», с готовым SQL перестройки).
  Найдено: SQL, который библиотека предлагала для перестройки, и `ADD COLUMN "version" … DEFAULT (0)`
  давали старым строкам версию 0 — а 0 для CAS значит «ключа нет»: цикл «прочитать → CAS» на такой
  строке крутился бы вечно (`create` отказывает: ключ есть). Исправлено: колонка `version` получает 1
  (`plan_schema`), тест в `test_collection` (RED: `DEFAULT (0)` / `…, 0 FROM`). Скрипт
  `lib/tools/migrate_cbot_kv.sql` (SQLite, одна транзакция): `cbot_kv` → `cbot_kv_legacy`, таблицы
  коллекций — DDL ровно как у библиотеки (снят со свежей базы), `fsm:<chat>:<user>` → `cbot_fsm`
  (`<chat>\x1f<user>`), `btn:<hex>` → `cbot_buttons`, `job:<id>` → `cbot_jobs`, `user:<id>:<type>` /
  `chat:<id>:<type>` → `cbot_user_data` / `cbot_chat_data` (`<type>\x1f<id>`, тип может содержать
  `::`), остальное → новая `cbot_kv`; версии 1; `expires_at` < 10^11 считается секундами и умножается
  на 1000; `INSERT OR IGNORE` — уже лежащее в новых таблицах не затирается. Тест `test_migrate_kv`
  (WHEN sqlite): старая база `INSERT`-ами, скрипт по операторам, затем `fake_bot` на этом файле
  (схема всех коллекций должна подойти) читает каждую строку через библиотеку; CAS и `incr` на
  перенесённой строке работают. Мутации (переставленный ключ `user_data`, без перевода секунд) — 2
  провала. На копии базы пользователя: `sqlite3 cbot.db < lib/tools/migrate_cbot_kv.sql` — строка
  `stats:messages` с версией 1, бот офлайн доходит до сети. Сама база пользователя не тронута (его
  слово — отдельно). Демо-бот: `config.example.json` — роли (`default`: `sqlite:cbot.db`, `cache`:
  `memory`) и `collections.fsm.ttl_s`; `/stats` — общий счётчик в роли по умолчанию и счётчик чата
  «с запуска» в `c.db("cache")` (Ruling: пример ролей вместо типизированной коллекции — у обработчика
  нет API открыть свою коллекцию, а добавлять его ради демо — вне задачи; план допускал оба).
  `CLAUDE.md`, спека хранилищ («Статус»), спека фазы 4 («Порядок работ», 4c) обновлены.
- Перед приёмкой (по просьбе пользователя «удалить старое неиспользуемое API», `a8349cd`): убраны
  имена фазы 3 `cbot::all` (= `when_all`) и `cbot::run_blocking` (= `offload`) — их держали только для
  совместимости; вызовы библиотеки (`tg/api.cpp`, сокеты Linux и Windows) и тесты — на новые имена.
  Поиск по интерфейсам `lib/src` (имена без ссылок вне объявления) другого устаревшего не нашёл.
  Ruling: оставлены — `parse_config(json, std::function)` (поиск по имени без `CBOT__`; им пользуются
  тесты и фаззинг), псевдонимы `CBOT_TOKEN`/`CBOT_STORAGE`/`CBOT_BUTTON_SECRET` (спека I.8 требует
  их сохранить), `static_database::dynamic()` (не старое: выход из статической привязки к фасаду из
  конфига, задача 18).
- Задача 25, приёмка (2026-12-04, `a8349cd`, load 2–7): `openssl`, `openssl-asan` (ASan+UBSan+LSan),
  `openssl-tsan`, `openssl-hardened` — по 92 теста (с вариантами `_n4` и `_chaos`; `check_provider`
  сам гоняет 1 и 4 шарда), 0 отчётов санитайзеров, ни одного «skipping»: Postgres, MariaDB и Valkey —
  настоящие серверы. Единственный провал — `test_tls` под TSan: «api.telegram.org: connection closed
  during handshake» (сетевой тест, удалённая сторона закрыла соединение; отчётов нет), повтор 3/3
  зелёный. Бот собран, `ctest` 2/2. Скорость (`openssl-release`, `bench_storage 3000000`, три прогона
  подряд, load 3,4–4,3; нс/оп): `ready` 10,1–10,7; `mem_space` 21,8–22,2; `mem_any` 21,5–21,8;
  `db_static` 50,1–51,3; `db_any` 48,3–49,8; `coll_any` 48,3–50,6; `static` 33,9–34,5 (база задачи
  1: 32,3–34,6); `db_sqlite` 10,8–11,2 мкс. Postgres (временный кластер, 2000 оп., три прогона):
  `incr` 108,7–116,7 мкс, `get` 65,9–69,1 мкс (база задачи 1: 110–116 и 68–82) — не медленнее;
  `SELECT ?` — фасад 29–37, движок 29–33 мкс. Цели спеки 9: попадание в память со статической
  привязкой ≤ 2× `ready` — сырое чтение пространства 22 нс ≈ 2,1× (на границе), типизированное
  `get<T>` ~50 нс — не достигнуто, принято пользователем 2026-12-04 (сверху разбор JSON); привязка
  из конфига ≤ статическая + 10 — да (≈ 0); `database get<T>` ≤ 90 — да (48–51); ≤ 3 кадров до
  соединения — да (`b60c2f2`); Postgres не медленнее — да. Самопроверка по Review Focus (субагентов не
  запускаем — правило пользователя): 1 — перезапуск сервера посреди запроса: `test_postgres`,
  `test_mysql`, `test_redis`; 2 — остановленная транзакция откатана, соединение не в полусостоянии:
  `check_sql` (в `check_provider`), `test_storage` (память, шард 1); 3 — `ask()` в `db.tx` и в
  другом обработчике: `test_dialog`; 4 — смена типа поля при `create`, лишние колонки при `validate`:
  `check_schema`; 5 — оборванный диалог, хук ровно раз, отметка удалена и при исключении:
  `test_dialog`, `test_modules`. План выполнен; дальше — 4d (менеджеры по спеке F с правкой 7.2).
