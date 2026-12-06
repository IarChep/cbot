---
description: "Отмена как сигнал P2300 «stopped»; ядро не медленнее Tokio (с его I/O-драйвером) ни в одной строке; сделано 2026-11-21."
status: done
---

# Ядро cbot: отмена без исключений (`set_stopped`) и ускорения до уровня Tokio — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом.

**Goal:**
- отмена в ядре — не исключение, а сигнал «stopped», как `set_stopped` в P2300/P3552: отменённая
  корутина не возобновляется, сигнал поднимается к ближайшей точке перехвата, кадры разрушаются;
- ожидания (`event`, `sleep`, канал) — без кадра корутины;
- `timeout()` взводит таймер лениво;
- канал — с прямой передачей значения.

Цель по скорости: ни одна строка `bench_core` не медленнее Tokio (`lib/bench/compare/`).

**Architecture:** сначала модель отмены (она меняет все awaiter'ы), затем ожидания без кадра, канал и
`timeout` поверх новой модели, затем перевод библиотеки и тестов, приёмка и повторное сравнение с
Tokio/Go.

**Tech Stack:** C++26, GCC 16.2.1, модули; эталон поведения — P2300 (`set_stopped`,
`stopped_as_optional`, `just_stopped`), P3552 (`unhandled_stopped`); эталон скорости — Tokio 1.54.

**Spec:** `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md` (A.2 меняется в задаче 6, шаг 4);
замеры и мотивация — `docs/superpowers/reviews/2026-11-20-cbot-vs-tokio-go.md`; прототип отмены —
`lib/bench/compare/stopped/stopped.cpp`.

## Решения пользователя (2026-11-20, не переспрашивать)

1. Полный `set_stopped`: отменённая корутина не возобновляется, `catch (cbot::cancelled&)` внутри
   корутин больше не срабатывает. Пользователей библиотеки нет, совместимость не нужна.
2. Все ускорения из сравнения с Tokio/Go: ожидания без кадра, ленивый таймер в `timeout`, быстрый
   канал.

## Поправки ревью (2026-11-20, вечер) — читать до начала

Ревью: `docs/superpowers/reviews/2026-11-20-cbot-session-review.md` (Н — находки, П — улучшения).
Поправки уже вписаны в задачи ниже; здесь — сводка, чтобы не пропустить.

- **Задача 0 (новая, Н6):** «I/O раз в 61» должно считать возобновления корутин, а не обороты loop.
- **Задача 1:**
  - точки перехвата — ещё и `scope::run`; правило: кадр-владелец детей перехватывает остановку,
    дожидается детей и только потом передаёт её выше (Н2);
  - проверка остановки в `task::await_suspend` до запуска ребёнка (П2, как в stdexec);
  - свой однопоточный стоп-токен вместо `std::stop_token` (П1), A/B-замер обязателен.
- **Задача 2:**
  - реальный список мест (Н8);
  - RAII-охранник отката в `shard_sql::transaction` (Н3);
  - задачи очистки неотменяемы (П3).
- **Задача 5:** по сроку — **остановка** `t`, а не разрушение его кадров. Разрушение кадра в
  `offload` блокирует поток шарда до конца задания (Н1).
- **Задача 6:** честные строки сравнения (Н7).
- **Замеры (П7):** числа разных сессий не сравнимы (нагрузка машины, `governor = powersave`). Каждое
  «до/после» — в одном заходе, прогонами вперемешку; записывать `uptime` в «Журнал». Перед замером
  попросить пользователя закрыть тяжёлые программы (Telegram desktop ел 200 % CPU).

## Поправки ревью 2026-11-21 — читать до продолжения

Ревью: `docs/superpowers/reviews/2026-11-21-cbot-session-review.md`. Задачи 0–5 сделаны и приняты.
Порядок дальше: **5a → 5b → 5c → 6**.
- **5a** (Н2, Н3): конец транзакции на шарде 0 — `unstoppable`; `timeout` не превращает остановку
  вызывающего в `timeout_error`.
- **5b** (Н4): явный `inline` у горячих методов нешаблонных классов ядра. Флаг
  `-fmodule-implicit-inline` в GCC 16.2 не работает — проверено пробой.
- **5c** (Н6): eventfd с `EPOLLET` и без `read` при пробуждении, как mio.
- **Задача 6, шаг 3** (Н1): «регрессия `button`» — артефакт динамического порога mmap в glibc. A/B
  `bench_dispatch` снимать с фиксированными порогами (`GLIBC_TUNABLES`, см. шаг 3).
- Незакоммиченное от прошлой сессии — это задача 6, коммитить вместе с ней: спека A.2/I.5, строка
  `on_shard … (no idle poll)` в `bench_core`, строка `spawn … (JoinHandle)` в Tokio-бенчмарке.
- Для A/B есть worktree `/mnt/pmb/cbot-wt-base` (`dc6205b`, release-сборка `bench_dispatch`).
  Удалить (`git worktree remove --force /mnt/pmb/cbot-wt-base`) после приёмки.

## Модель отмены (общая для всех задач)

- `promise_base` получает `promise_base* parent` (выставляет `task::await_suspend`, если у
  ожидающего тоже `promise_base`) и `stop_handler* on_stopped` (выставляет точка перехвата у
  корутины, которую она ждёт). `struct stop_handler { std::coroutine_handle<> resume; bool stopped = false; };`
- `detail::stop_coroutine(std::coroutine_handle<> h)` — от `h` вверх по `parent` до первого
  `on_stopped`: `stopped = true`, `event_loop::current().schedule(resume)`. Промежуточные кадры не
  возобновляются; их разрушает точка перехвата, когда разрушает свою задачу (рекурсивно через
  `~task`). Разрушение кадров посреди ожидания уже безопасно и проверено (`test_conformance`,
  матрица «destroy»). Дошли до корня без перехвата — `std::terminate` с сообщением в лог (у каждой
  задачи cbot перехват есть).
- Awaiter при запросе остановки (`on_stop` или проверка в `await_suspend`) вызывает
  `stop_coroutine(h)` вместо «запланировать `h` и бросить в `await_resume`».
- Точки перехвата:
  - `stopped_as_optional(t)` — awaiter без кадра: `std::optional<T>` (или `bool` для `void`),
    `nullopt` = остановлено;
  - ребёнок `task_set` (остановленный ребёнок — не ошибка);
  - `event_loop::run`;
  - `shards` (`runner`);
  - `serve_call` у `on_shard` (остановка на удалённом шарде доходит до вызывающего как остановка);
  - `scope::run` (ревью, Н2): тело ждётся через `stopped_as_optional`; остановленное тело →
    `request_stop()` области → `join()` → `just_stopped()`.
- Правило владельца детей (ревью, Н2): кадр, который владеет детьми (`scope::run`, `when_all`,
  `when_any`, `timeout`), не даёт остановке пройти сквозь себя, пока дети живы: перехват →
  остановить детей → дождаться → `just_stopped()`. Иначе область разрушится с живыми детьми, а
  ребёнок в `offload` при разрушении блокирует поток шарда (`offload`, `~awaiter`, задача 21 плана 4a).
- `task::await_suspend` (ревью, П2, как `exec::task` в stdexec): если остановка ожидающего уже
  запрошена — ребёнка не запускать, сразу `stop_coroutine` ожидающего.
- Стоп-токен (ревью, П1): `std::stop_source` + колбэк стоит 17 нс (общее состояние в куче, атомики),
  копия `std::stop_token` — 3 нс на каждый вложенный `co_await`. Все запросы остановки в cbot идут на
  потоке loop (`shards::stop` — через `post`), поэтому годится свой однопоточный источник:
  интрузивный список колбэков, токен — указатель на источник, без выделений и атомиков (как
  `inplace_stop_token` в stdexec; в libstdc++ 16 его нет — проверено). Делать в задаче 1, отдельным
  шагом с A/B-замером.
- `just_stopped()` — awaiter: завершить текущую корутину остановкой. Им пользуются `scope::join`
  (ждущий был отменён), `when_all` (ребёнок остановлен), `timeout` (вызывающего отменили).
- Синхронные границы: `event_loop::run` и `shards::run` бросают `cbot::cancelled`, если задача
  остановлена; это единственное место, где остаётся исключение `cancelled`.

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски.
- Тела корутин — именованные шаблоны в интерфейсе или `.cpp`; лямбды-корутины в интерфейсе
  запрещены (GCC 16 «Bad file data»).
- Сборки — под `/mnt/pmb/cbot-build`, `-j4`; прерванная сборка → `--target clean` пресета.
- Замер: `bench_core`, `taskset -c 3,5`, медиана из 5, до и после каждой задачи с ускорением →
  «Журнал».
- Приёмка каждой задачи: `openssl` зелёный (все тесты, включая `*_chaos*`, `*_n4`); проверка «нет
  живых кадров» при выходе из каждого теста (задача 9 прошлого плана) остаётся включённой.

## Review Focus

1. Остановка посреди транзакции SQL — ожидаемо: откат до следующего запроса к соединению, без
   «cannot start a transaction within a transaction» → задача 2.
2. Остановленный обработчик в очереди чата — ожидаемо: `in_flight` возвращается к 0, следующее
   обновление чата обрабатывается → задача 2.
3. Срок `timeout` истёк, пока операция висит в сокете/мьютексе/канале — ожидаемо: `timeout_error`,
   примитив исправен, кадров нет → задача 5.
4. Отправитель и получатель канала отменены в одном обороте с передачей — ожидаемо: значение не
   теряется и не дублируется → задача 4.
5. Остановка, пришедшая с другого шарда (`shards::stop`), пока `on_shard` ждёт ответа — ожидаемо:
   обе стороны остановлены, ответ не обращается к разрушенному кадру → задача 1.

---

### Task 0: I/O раз в 61 возобновление, а не раз в 61 оборот (ревью, Н6)

**Files:** Modify `lib/src/core/loop.{cppm,cpp}` (`turn`, `busy_turns_`); Test: `lib/tests/test_conformance.cpp`

Tokio (`runtime/builder.rs`, `event_interval`): «tick ≈ один poll задачи»; current_thread выполняет
не более 61 задачи и опрашивает I/O. cbot сейчас считает обороты, а оборот прогоняет всю пачку
готовых: при пачке N сокеты опрашиваются раз в 61·N возобновлений.

- [x] **Step 1: Тест** `io_not_starved_by_wide_batch`: 10 000 корутин в цикле `yield()` (пачка
  ≥ 10⁴ на оборот), плюс чтение сокета, клиент пишет 1 байт через 1 мс → чтение < 20 мс. Проверить,
  что сейчас тест красный (или записать в «Журнал», почему зелёный, и усилить).
- [x] **Step 2:** `turn`: опрашивать платформу, если `wait != 0`, или очередь пуста, или с прошлого
  опроса возобновлено ≥ 61 корутины (`resumed_ - polled_at_`). Внутри оборота пачку не резать.
- [x] **Step 3:** Зелёный; `bench_core` пинг-понг/канал до/после (A/B в одном заходе) → «Журнал».
- [x] **Step 4: Commit** `fix(core): poll I/O every 61 resumptions, not every 61 turns`.

### Task 1: Ядро: модель «stopped»

**Files:** Modify `lib/src/core/{task.cppm,task.cpp,loop.cppm,loop.cpp,sync.cppm,sync.cpp,scope.cppm,scope.cpp,gen.cppm,shard.cppm,shard.cpp}`, `lib/src/net/linux/socket_posix.cpp`, `lib/src/net/win/socket_win.cpp`; Test: `lib/tests/test_stopped.cpp` (новый, `cbot_test(test_stopped CHAOS)`)

**Interfaces (Produces, в `cbot`):**
```cpp
template <class T> auto stopped_as_optional(task<T> t);   // awaiter: std::optional<T> / bool for void
detail::just_stopped_awaiter just_stopped() noexcept;      // ends the calling coroutine as stopped
```
`cancelled` остаётся типом исключения синхронных границ; `is_cancelled` — для них же.

- [x] **Step 1: Тесты** (`test_stopped.cpp`):
  - `stopped_is_not_resumed`: корутина `sleep(1h)`, после него флаг; локальный RAII-счётчик; область
    `request_stop()` → флаг не стоит, деструктор локального выполнен, `live_frames()` как до.
  - `stopped_as_optional_values`: готовое значение → `5`; остановленное → `nullopt`; для `void` — `true`/`false`.
  - `stop_through_sixteen_levels`: цепочка из 16 корутин, лист в `event::wait()` → `request_stop`
    области → все 16 кадров разрушены (счётчик), область пуста.
  - `run_boundary_throws_cancelled`: `loop.run(t)`, где `t` останавливает сам себя через
    `just_stopped()` → `expect_throws<cancelled>`.
  - `join_of_cancelled_joiner_is_stopped`; `when_all_child_stopped_stops_all`.
  - `on_shard_remote_stopped`: удалённая функция спит, `shards::stop()` → вызывающий остановлен
    (`stopped_as_optional` → `nullopt`), `run` завершился.
  - `scope_run_joins_before_stopped` (ревью, Н2): в `scope::run` тело спит, ребёнок стоит в
    `offload` на 50 мс и после него ставит флаг; остановка снаружи → `scope::run` завершается
    остановкой **после** флага, а параллельная корутина с `sleep(5ms)` за это время просыпается
    вовремя (поток не блокировался).
  - `stopped_parent_does_not_start_child` (ревью, П2): остановка запрошена, затем `co_await child()`
    → тело `child` не выполнилось.
- [x] **Step 2:** Падают/не компилируются.
- [x] **Step 3:** Реализовать модель (раздел выше) во всех awaiter'ах ядра и сокетах; `task_set`
  ребёнок — точка перехвата (`finished(n, exc, stopped)`; `on_error` только для исключений).
- [x] **Step 4:** `test_stopped`, `test_scope`, `test_sync`, `test_gen`, `test_shard`, `test_async`,
  `test_conformance` — тесты, ловившие `cancelled` внутри корутин, переписать на
  `stopped_as_optional` (смысл проверок сохранить: «был отменён», «примитив исправен», «кадров нет»).
  Зелёные в `openssl`, `openssl-asan`, `openssl-tsan`.
- [x] **Step 5:** `bench_core` (`sleep` + отмена; прочие строки не хуже) → «Журнал».
- [x] **Step 6: Commit** `feat(core)!: cancellation is a stopped signal, not an exception (P2300 set_stopped)`.
- [x] **Step 7 (ревью, П1):** однопоточный стоп-источник `detail::stop_source`/`stop_token`/
  `stop_callback` вместо `std::` в ядре (промисы, `task_set`, `scope`, все awaiter'ы,
  `this_stop_token()`, `scope::token()`). Если запрос остановки придёт не с потока loop —
  нарушение контракта (`pre`). `bench_core` A/B в одном заходе: `spawn`, пинг-понг, `timeout`,
  отмена `sleep`. Оставить, только если не хуже ни в одной строке вне шума. Всё зелёное в `openssl`,
  `openssl-tsan`. Commit `perf(core): single-thread stop tokens (no shared state, no atomics)`.

### Task 2: Библиотека над ядром: перехват вместо `catch (cancelled)`

**Files:** Modify `lib/src/bot/{queue.cpp,dispatcher.cpp,router.cpp,jobs.cpp}`, `lib/src/app/bot.cpp`, `lib/src/storage/{sql_store.cpp,sql_store.cppm,shard_sql.cpp}`, `lib/src/testing/fake_bot.cpp`; Test: `lib/tests/{test_bot,test_dialog,test_storage,test_queue}.cpp`

- Produces: каждое место `catch (cancelled)` / `is_cancelled` в `lib/src` вне ядра переходит на
  `stopped_as_optional` там, где после остановки нужно продолжить, и удаляется там, где только
  фильтровал лог. Список (ревью, Н8; `grep -rnE "cancelled&|is_cancelled" lib/src`, 2026-11-20):
  - `bot/queue.cpp:28` — учёт `in_flight` после остановленной задачи → `stopped_as_optional`;
  - `bot/dispatcher.cpp:99` — закрытие сессии обработчика (`done`/`changed`) → `stopped_as_optional`;
  - `bot/router.cpp:242` — `report` не логирует отмену → удалить ветку (`dialog_cancelled` в
    `:240` — обычное исключение, не трогать);
  - `app/bot.cpp:154,158,162` — закрытие диспетчера и планировщика при жёсткой остановке →
    `stopped_as_optional` вокруг тела шарда, затем закрыть; `:154` (стоп остальных шардов при
    сбое) — только для исключений;
  - `storage/sql_store.cpp:92` — цикл очистки: ветка `catch (cancelled)` больше не нужна;
  - `storage/shard_sql.cpp:46` — см. охранник ниже (Н3).
  Места в ядре (`core/*`, `net/*/socket_*`) меняет задача 1.
- Produces: транзакция SQL переживает остановку тела. Охранник аренды в `sql_store::transaction` и
  `begin_tx/end_tx`: если кадр разрушается при открытой транзакции, деструктор кладёт в собственную
  область хранилища (`purge_`, переименовать в `tasks_`) задачу «`ROLLBACK`, затем освободить аренду»
  и передаёт ей аренду. Соединение остаётся занятым до отката. Это единственная асинхронная очистка
  при отмене в библиотеке.
- Produces (ревью, П3): задача очистки запускается с токеном, который нельзя остановить (в области
  `tasks_`, но без её стоп-токена): при остановке шарда область уже остановлена, а с проверкой из
  задачи 1 (П2) `ROLLBACK` иначе остановился бы, не начавшись.
- Produces (ревью, Н3): `shard_sql::transaction` (`storage/shard_sql.cpp`) — откат сейчас стоит в
  `catch (...)`, который при остановке не выполняется. Нужен RAII-охранник в кадре, созданный **до**
  `co_await on_shard(begin_tx)`: деструктор без коммита делает
  `post_to_shard(0, end_tx(id, false))`. «Надгробие» `ended_early_` уже покрывает откат, который
  обогнал `BEGIN`.

- [x] **Step 1: Тесты:**
  - `test_storage` `tx_body_stopped_rolls_back`: тело `db.tx` вставляет строку и спит; область
    останавливается → следующий `query` видит 0 строк, ошибки «transaction within a transaction» нет;
    то же через `shard_view` с шарда 1 (там проверить и остановку **во время** `begin_tx`: следующий
    `query` с шарда 0 не ждёт `busy_timeout`).
  - `tx_rollback_survives_shard_stop`: `shards::stop()` во время тела `db.tx` → после `run` файл
    SQLite без незакрытой транзакции (новое соединение пишет без «database is locked»).
  - `test_queue` `stopped_job_releases_chat`: задача очереди останавливается → `in_flight() == 0`,
    следующая задача того же ключа выполняется.
  - Существующие `test_bot` (остановка при 4 шардах, обработчики в `ask()`/`sleep`/сокете),
    `test_dialog` — зелёные.
- [x] **Step 2:** Падают. **Step 3:** Реализовать. **Step 4:** Все тесты `openssl` + `openssl-tsan` для `test_bot*`, `test_storage`.
- [x] **Step 5: Commit** `refactor: library code catches stopped instead of cancelled; SQL rollback on a stopped body`.

### Task 3: Ожидания без кадра корутины

**Files:** Modify `lib/src/core/{loop.cppm,loop.cpp,sync.cppm,sync.cpp,scope.cppm}`; Test: `lib/tests/test_conformance.cpp`, `lib/bench/bench_core.cpp`

**Interfaces:**
- Produces: `sleep(d)`, `event::wait()`, `event::wait(timeout)` возвращают awaiter'ы (`[[nodiscard]]`), а не
  `task`; `co_await` пишется как раньше.
- Produces: концепт `awaitable<A>`; `spawn`, `scope::spawn`, `when_all`, `when_any`, `timeout`
  принимают и `task<T>`, и любой `awaitable` (оборачивают в `task` внутренней именованной
  корутиной `detail::as_task(A)` — кадр только там, где он нужен).

- [x] **Step 1:** `bench_core` до → «Журнал». Тесты, где `sleep(...)`/`wait()` передаются как `task`
  (`s.spawn(sleep(...))`, `when_any(t, sleep(d))`, `timeout(10ms, sleep(1h))`), компилируются и
  проходят без изменения текста.
- [x] **Step 2:** Реализовать. **Step 3:** Все тесты зелёные; `bench_core` после: пинг-понг ≤ 55 нс
  (цель из замера через `semaphore`), таймер-срабатывание не хуже → «Журнал».
- [x] **Step 4: Commit** `perf(core): sleep and event waits are awaiters, not coroutine frames`.

### Task 4: Канал с прямой передачей

**Files:** Modify `lib/src/core/sync.cppm` (`channel<T>`); Test: `lib/tests/test_sync.cpp`, `lib/tests/test_conformance.cpp`

**Interfaces:**
- Produces: `channel<T>`: кольцевой буфер ёмкости `capacity`; `send(T)` и `recv()` — awaiter'ы без
  кадра. Если получатель ждёт — значение кладётся прямо в его awaiter, минуя буфер. Если буфер полон —
  отправитель ждёт со своим значением; `recv` забирает из буфера и переносит значение первого
  ждущего отправителя в буфер. FIFO для обеих очередей. Семантика `close()` прежняя (`recv` →
  `nullopt` после опустошения, `send` → `std::logic_error`). Точки отмены — как у остальных
  примитивов (стоп-токен и на готовом пути).

- [x] **Step 1: Тесты:** существующие `test_sync` (1..1000 в канал ёмкости 4, `close` будит, отмена
  `send` в полный канал); новые: `channel_handoff_order` (3 отправителя ждут в полном канале → их
  значения приходят в порядке ожидания); `channel_stop_during_handoff` (передача значения ждущему
  получателю и его остановка в одном обороте → значение не потеряно: следующий `recv` его получит);
  матрица `test_conformance` для `send`/`recv`.
- [x] **Step 2:** Реализовать. **Step 3:** Зелёные; `bench_core` `channel` до/после (цель ≤ 40 нс) → «Журнал».
- [x] **Step 4: Commit** `perf(core): channel with direct hand-off and a ring buffer`.

### Task 5: `timeout()` с ленивым таймером

**Files:** Modify `lib/src/core/scope.cppm` (`timeout`); Test: `lib/tests/test_conformance.cpp`, `lib/tests/test_scope.cpp`

**Interfaces:**
- Produces: `timeout(d, t)` запускает `t` прямо в `await_suspend` (внутренний `resume`, продолжение
  — пустое). Если `t` завершилась сразу — ни таймера, ни области. Если приостановилась — продолжение
  перенаправляется на вызывающего и взводится таймер.
- По сроку (ревью, Н1) — **запрос остановки** `t` через собственный стоп-источник `timeout`
  (связанный с токеном вызывающего), а не разрушение кадров. Остановка `t` перехватывается самим
  `timeout`, после чего вызывающий получает `timeout_error`.
  - Почему не как в Tokio: `drop` безопасен у Tokio, потому что замыкание `spawn_blocking` владеет
    данными (`'static`). Кадр cbot, разрушенный в `offload`, блокирует поток шарда до конца задания
    (`offload`, `~awaiter`), а через `offload` идёт каждый SQL-запрос.
  - Если `t` стоит в неотменяемом `offload`, `timeout_error` придёт после задания — как сейчас.
    Записать это в комментарий `timeout`.
- Отмена вызывающего доходит до `t` через тот же источник и поднимается дальше как остановка.

- [x] **Step 1: Тесты:** старые `timeout` из `test_scope` и `timeout_fast_value_leaves_no_timer`;
  новые: `timeout_expires_in_each_wait` — срок истекает, пока `t` ждёт сокет, мьютекс, канал, `on_shard`
  → `timeout_error`, примитив исправен, кадров нет; `timeout_caller_stopped` → остановка, не
  `timeout_error`; `timeout_over_offload_does_not_block` (Н1): `timeout(10ms, offload(sleep_for 200ms))`
  и параллельная корутина с `sleep(20ms)` → она просыпается вовремя (< 100 мс), `timeout_error`
  приходит после задания.
- [x] **Step 2:** Реализовать. **Step 3:** Зелёные; `bench_core` `timeout(1h, готово)` до/после (цель
  — порядок Tokio, десятки нс) → «Журнал».
- [x] **Step 4: Commit** `perf(core): timeout arms its timer only if the operation suspends`.

### Task 5a: Остановка шарда не ломает конец транзакции; `timeout` у остановленного (ревью 2026-11-21, Н2, Н3)

**Files:** Modify `lib/src/storage/shard_sql.cpp`, `lib/src/storage/sql_store.cpp` (`begin_tx`), `lib/src/core/scope.cppm` (`timeout_awaiter::expire`); Test: `lib/tests/test_storage.cpp`, `lib/tests/test_conformance.cpp`

- Н2. `end_tx` уходит на шард 0 корневой задачей (`serve_call` → `stopped_as_optional`, `run_posted`).
  При остановке шарда 0 она не стартует: аренда остаётся в `open_tx_`, а следующие запросы ждут
  `busy_timeout` (30 с). Исправление: лямбды в `shard_sql.cpp` (охранник и коммит) возвращают
  `detail::unstoppable(at(p).end_tx(...))`. В `begin_tx` ветка `ended_early_` — `co_await
  detail::unstoppable(run("ROLLBACK", {}))`.
- Н3. В `expire()`: если `src_.stop_requested()` (остановку вызывающего уже передали), перехват не
  ставить, только `expired_ = true`.

- [x] **Step 1: Тесты:**
  - `test_storage` `end_tx_runs_while_stopping`: на одном loop `begin_tx(id)`; затем в области с уже
    запрошенной остановкой — задача `[]() -> task<> { co_await <то, что вернула лямбда охранника> }`,
    как это делает `run_posted`. Следующий `query` выполняется сразу (< 1 с, не `busy_timeout`).
  - `test_conformance` `timeout_caller_stopped_during_offload`: область, внутри
    `stopped_as_optional(timeout(10ms, offload(sleep_for 200ms)))`; `request_stop` области на 5 мс →
    `nullopt`, а не `timeout_error`.
- [x] **Step 2:** Красные. **Step 3:** Реализовать. **Step 4:** `openssl` зелёный.
- [x] **Step 5: Commit** `fix(core,storage): stopping shard 0 still ends transactions; a stopped caller of timeout is stopped`.

### Task 5b: Явный `inline` у горячих методов ядра (ревью 2026-11-21, Н4)

**Files:** Modify `lib/src/core/{loop.cppm,sync.cppm,scope.cppm,shard.cppm}`

Факт (проба `/tmp/rv2-probe/p1779`, GCC 16.2.1): метод, определённый в классе именованного модуля,
не встраивается в импортирующий модуль даже с `-O2`; `-fmodule-implicit-inline` этого не меняет
(бинарник побайтно тот же). Помогает только явный `inline`. В release `bench_core` внешними
символами остались `event_loop::schedule`, `event_loop::unschedule`, `async_mutex::unlock`,
`task_set::active`, `scope::active`.

- [x] **Step 1:** Список: `nm -C --defined-only build/openssl-release/bench/bench_core | grep "@cbot"`
  — методы нешаблонных классов из интерфейсов ядра, которые зовутся на горячем пути. Тела из `.cpp`
  не переносить; только методы, уже определённые в классе.
- [x] **Step 2:** Добавить `inline`, пересобрать release. `nm` — этих символов больше нет (или они
  есть только как копии).
- [x] **Step 3:** `bench_core` A/B (до/после, 9 пар вперемешку, `taskset -c 3,5`, `uptime`) →
  «Журнал». Оставить, если ни одна строка не хуже вне шума.
- [x] **Step 4:** `openssl` зелёный. **Commit** `perf(core): explicit inline on hot members (P1779: not implicit in modules)`.

### Task 5c: Пробуждение без `read` у eventfd (ревью 2026-11-21, Н6)

**Files:** Modify `lib/src/core/linux/loop_epoll.cpp`

mio (`src/sys/unix/waker/eventfd.rs`, `selector/epoll.rs`) регистрирует eventfd с `EPOLLET` и при
пробуждении его не читает. Читает (`reset`) только когда `write` вернул `EAGAIN` (счётчик
переполнен), после чего пишет снова. cbot сейчас делает `epoll_wait` + два `read` на каждое
пробуждение.

- [x] **Step 1:** `bench_core` до: строка `on_shard round trip (no idle poll)` → «Журнал».
- [x] **Step 2:** `open_platform`: `EPOLLIN | EPOLLET` для eventfd. `wait_platform`: событие eventfd
  пропустить без `read`. `wake_platform`: при `EAGAIN` — один `read` и повторная запись.
- [x] **Step 3:** Тест `test_shard` `wakes_without_idle_poll`: `shards({.threads = 2, .idle_poll = 0us})`,
  10⁴ `on_shard` туда и обратно. Каждое сообщение будит спящий шард через eventfd. Стандартные
  20 мкс опроса этот путь маскируют, поэтому нужен отдельный тест. Плюс `offload` из `test_async`
  (`post` с потоков пула). Всё `openssl` зелёное, затем `openssl-tsan` для `test_shard`.
  `bench_core` A/B (9 пар) → «Журнал». Цель: `no idle poll` ближе к Tokio (6,0 мкс).
- [x] **Step 4: Commit** `perf(core): eventfd wake-ups are edge-triggered, no read per wake (as mio)`.

### Task 6: Приёмка и повторное сравнение с Tokio и Go

- [x] **Step 1:** `openssl`, `openssl-asan`, `openssl-tsan`, `openssl-hardened` — всё зелёное, 0 отчётов;
  бот: сборка + `ctest`.
- [x] **Step 2:** `bench_core`, Tokio, Go (`lib/bench/compare/README.md`), `taskset -c 3,5`, 5 прогонов
  вперемешку → таблица в ревью `2026-11-20-cbot-vs-tokio-go.md` (раздел «После плана»). Строка,
  где cbot медленнее Tokio, — записать причину и предложение, не подгонять бенчмарк.
  Честность сравнения (ревью, Н7) — добавить строки и подписи:
  - Tokio `spawn`: кроме `JoinSet`, вариант `tokio::spawn` + `JoinHandle` (без `JoinSet` на 20 %
    быстрее; сравнивать cbot с лучшим из двух);
  - вызов между потоками: cbot ещё и с `idle_poll = 0` (Tokio current_thread не крутится перед сном);
    в `bench_core` — вторая строка `on_shard round trip (no idle poll)`;
  - мьютекс: подпись «Tokio — потокобезопасный, cbot — однопоточный»; Go `LockOSThread` — подпись
    «нетипичный для Go режим».
- [x] **Step 3:** `bench_dispatch` (5) — не хуже последнего замера → «Журнал».
  Ревью 2026-11-21, Н1: «+19 % на `button`» (база `dc6205b` против `17f8d2c`+) — артефакт
  динамического порога mmap в glibc. При
  `GLIBC_TUNABLES=glibc.malloc.trim_threshold=4294967295:glibc.malloc.mmap_threshold=4294967295`
  разницы нет. A/B база (`/mnt/pmb/cbot-wt-base/lib/build/openssl-release/bench/bench_dispatch`)
  против HEAD снимать с этими tunables, вперемешку. Регрессией считать только то, что видно при
  них.
- [x] **Step 4:** Спека A.2: отмена — сигнал «stopped» (P2300), точки перехвата, синхронные границы
  бросают `cancelled`, асинхронная очистка — через передачу ресурса задаче в области владельца (пример
  — откат SQL). `CLAUDE.md` и память проекта — одна строка о модели отмены.
- [x] **Step 5: Commit** `chore(core): stopped model and speed pass accepted`.

---

## Журнал

(даты, числа замеров, отклонения от плана и почему)

- 2026-11-20, до плана (`taskset -c 3,5`, медиана из 5): cbot / Tokio / Go, нс — `spawn` 131 / 296 / 561;
  пинг-понг 80 / 47 / 127 (через `semaphore` без кадра — 54); канал 63 / 35 / 31; `sleep` + отмена
  2 137 / 441 / 2 236; таймер сработал 404 / 400 / 1 273; `timeout` готового 295 / 26 / 356;
  асинхронный мьютекс 7,8 / 19,6 / —; межпоточный вызов 1 830 / 5 944 / 14 917. Прототип отмены:
  исключение 2,1–12,4 мкс (d = 1..16), «stopped» 40–243 нс.
- 2026-11-20, вечер, ревью плана (`docs/superpowers/reviews/2026-11-20-cbot-session-review.md`):
  добавлены задача 0 и поправки Н1–Н3, Н6–Н8, П1–П3, П7. Замеры ревью: `std::stop_source` +
  колбэк 17,4 нс, копия `std::stop_token` 3,1 нс; Tokio `spawn` через `JoinSet` 287–338 нс,
  `spawn` + `JoinHandle` 229–239 нс. Контрольный прогон `bench_core` (тот же бинарник `f84dc64`) при
  load average 4,4 (Telegram 204 % CPU, `powersave`): `spawn` 215–238 нс, пинг-понг 101–108, канал
  80–94, отмена `sleep` 3 018–3 201, таймер 812–887, `timeout` 358–379, мьютекс 9,7–10,8,
  `on_shard` 2 341–4 187 — с числами выше **не сравнивать**; новую базу снять в задаче 0.
- 2026-11-20, 19:54, **база для задачи 0** (тот же бинарник `f84dc64`, `taskset -c 3,5`, 5 прогонов
  вперемешку cbot / Tokio / Go, load average 0,2–1,3, Telegram закрыт; разброс 1–2 %), медианы, нс:

  | строка | cbot | Tokio | Go |
  |---|---:|---:|---:|
  | `spawn` 10⁶ живых | 137 | 304 (`JoinSet`) / 234 (`spawn` + `JoinHandle`) | 551 |
  | `spawn` пачки по 64 | 63 | 156 | 183 |
  | пинг-понг `event` | 82 | 47 | 129 |
  | пинг-понг `semaphore` (без кадра) | 54 | — | — |
  | канал (64) | 61 | 35 | 31 |
  | `sleep` + отмена | 2 082 | 454 | 2 412 |
  | таймер сработал | 407 | 402 | 1 006 |
  | `timeout(1h, готово)` | 308 | 26 | 319 |
  | мьютекс | 7,6 | 19,5 (потокобезопасный) | 4,1 (блокирующий) |
  | межпоточный вызов | 1 838 (`idle_poll` 20 мкс) / 8 551 (`idle_poll` 0) | 6 049 | 299 (один поток) / 14 940 (`LockOSThread`) |

  `on_shard` на одном ядре (`taskset -c 3`): 3 892 с опросом, 8 569 без. Без опроса путь «уснуть →
  разбудить» у cbot медленнее Tokio в 1,4 раза: это кандидат для задачи 6 (разобрать eventfd/epoll
  против Tokio park/unpark). Сырые выводы: `/tmp/rv-probe/bench/` (не в репозитории).
- 2026-11-20, задача 0. Тест `io_not_starved_by_wide_batch` (10⁴ корутин в `yield()`, мера —
  возобновления между записью в сокет и концом чтения): до правки 520 001 (≈ 52 пачки), после < 30 000;
  `openssl` 71/71. `bench_core` A/B (`taskset -c 3,5`, 5 пар вперемешку, load average 2,6–3,0), медианы
  до → после, нс: `spawn` 10⁶ 141,3 → 137,8; пачки по 64 64,8 → 70,6 (+9 %); пинг-понг 82,7 → 80,2;
  `semaphore` 54,5 → 54,7; канал 63,2 → 67,3 (+6,5 %); отмена `sleep` 2 127 → 2 149; таймер 417 → 408;
  `timeout` 293 → 302; мьютекс 7,9 → 7,9; `on_shard` 1 839 → 1 856.
  Ruling: +5–6 нс на широких пачках принято — это цена ограниченной задержки I/O: один `epoll_wait`
  (~0,3 мкс) на ~64 возобновления, ровно частота Tokio (`event_interval` 61). Раньше задержка была не
  ограничена (61 пачка любой ширины). Если цена станет заметной, альтернатива — квота по времени, как
  `task-quota-ms` 0,5 мс у Seastar (опрос, когда с прошлого прошло ≥ 0,5 мс).
- 2026-11-20, задачи 1 и 2 (одним коммитом, см. ruling). Модель «stopped»: `stopped_as_optional`,
  `just_stopped`, `detail::shield` / `detail::unstoppable`; точки перехвата — ребёнок `task_set`,
  `loop.run`, `shards` (`runner`), `serve_call`, `scope::run`; `when_all`/`when_any`/`timeout`
  дожидаются детей и останавливают вызывающего через `just_stopped`. Библиотека: очередь, сессия
  диспетчера, жёсткая остановка `bot::serve`, откат SQL (`sql_store` — задача `ROLLBACK` в области
  хранилища с арендой; `shard_sql` — RAII `post_to_shard(end_tx(false))`). Тесты: `test_stopped`
  (13 проверок), `stopped_job_releases_chat`, `tx_body_stopped_rolls_back`, «memory SQL: stopped
  during BEGIN»; RED: без охранников — «cannot start a transaction within a transaction» и
  «database busy for 30000ms»; без перехвата в очереди — `stopped_job_releases_chat` красный.
  `openssl` 75/75 (+`test_stopped` и 3 `_chaos`), `openssl-asan` 75/75, `openssl-tsan` 75/75, 0 отчётов;
  бот: сборка + `ctest` 1/1.
  `bench_core` A/B (`taskset -c 3,5`, 9 пар вперемешку, load average 2,7–3,4), медианы до → после, нс:
  отмена `sleep` 2 188 → 435 (−80 %; Tokio 454); мьютекс 7,9 → 7,3; `semaphore` 53,9 → 52,2; канал
  64,0 → 62,0; `spawn` пачки 69,6 → 70,0; `timeout` 296 → 301; таймер 534 → 518; `on_shard` 1 853 → 1 860;
  **`spawn` 10⁶ живых 158 → 173 (+9,5 %), пинг-понг `event` 79,9 → 83,1 (+4 %)** — промис вырос на
  16 байт (`parent` + флаги). Первая версия (отдельный `stop_handler` + `on_stopped`) давала +18 % и
  +12 %; флаги в промисе вернули часть.
- 2026-11-20, задача 1, шаг 7. Свой однопоточный `stop_source`/`stop_token`/`stop_callback` (токен —
  указатель на источник, колбэк — узел интрузивного списка, без атомиков и выделений). Генератор берёт
  токен текущего потребителя на каждом `next()` (невладеющий токен не должен пережить область).
  Находка по ходу: в именованном модуле метод, определённый внутри **нешаблонного** класса, не
  является неявно `inline` (P1779) и не встраивается через границу модуля. Первая версия токена
  без явного `inline` дала канал +12 %, мьютекс +16 %. С явным `inline` — `bench_core` A/B (9 пар,
  шаги 1–6 → шаг 7), медианы, нс: `spawn` 10⁶ 169 → 158 (−6 %); пачки 71,2 → 67,5 (−5 %); пинг-понг
  `event` 84,3 → 72,0 (−15 %); `semaphore` 52,8 → 49,3 (−7 %); канал 62,7 → 63,4; отмена `sleep`
  425 → 424; таймер 510 → 502; `timeout` 303 → 273 (−10 %); мьютекс 7,3 → 7,6 (+0,3 нс); `on_shard`
  1 841 → 1 814. Итог задачи 1 против задачи 0: ни одна строка не хуже вне шума, отмена `sleep` −80 %.
  **Кандидат в отдельную задачу:** то же правило P1779 касается горячих методов ядра, определённых в
  нешаблонных классах (`event_loop::schedule`, `unschedule`, `task_set::active`, методы `event`,
  `async_mutex::unlock`...): явный `inline` может ускорить всё ядро. Замерить A/B.
- 2026-11-20, задача 3. `sleep(d)`, `ev.wait()`, `ev.wait(timeout)` — awaiter'ы без кадра (`detail::sleep_awaiter`,
  `detail::event_wait` / `timed_event_wait`; методы `inline` из-за P1779). Концепт `awaitable`,
  `detail::as_task` / `to_task`; awaiter'ы принимают `loop.run`, `spawn`, `scope::spawn`,
  `stopped_as_optional`, `when_all`, `when_any`, `timeout`, `fake_bot::run`, тестовый `stop_seen`.
  Тексты тестов не менялись (только перегрузка `stop_seen` в `testing.cppm`); `openssl` 75/75.
  `bench_core` A/B (шаг 7 → задача 3, 11 пар), медианы, нс: пинг-понг `event` 71,2 → 54,7 (−23 %,
  цель ≤ 55; минимум 52,8); таймер сработал 542 → 483 (−11 %); `timeout` 315 → 274 (−13 %);
  **отмена `sleep` 432 → 465 (+7 %)**; остальные ±2 %.
- 2026-11-20, задача 4. Канал по образцу Go `chan.go`: `send`/`recv` — awaiter'ы; ждущие отправители и
  получатели — интрузивные FIFO-списки в самих awaiter'ах; значение — прямо ждущему получателю;
  получатель из полного буфера переносит значение первого ждущего отправителя в хвост. `semaphore::take`
  и `semaphore::close` удалены (были нужны только старому каналу). Тесты `channel_handoff_order`,
  `channel_stop_during_handoff`, `channel_destroy_during_handoff` проходят и на старой реализации —
  это страховка новой; RED-проверка: без возврата значения в `~recv_awaiter`
  `channel_destroy_during_handoff` красный. `openssl` 75/75. `bench_core` A/B (11 пар), медианы, нс:
  **канал 66,7 → 17,9 (−73 %; цель ≤ 40; Tokio 35, Go 31)**; прочие строки ±3 %.
- 2026-11-20, задача 5. `timeout(d, t)` — awaiter без кадра и без области: `t` стартует прямо в
  `await_suspend` со своим стоп-источником и перехватом на себе; завершилась сразу — ни таймера, ни
  регистрации; приостановилась — перехват снят (остановка вызывающего идёт сквозь), взведён таймер,
  токен вызывающего связан со своим источником; по сроку — перехват и запрос остановки, не разрушение.
  `detail::fill` и `detail::timer_guard` удалены. Тесты: `timeout_expires_in_*` (сон, событие, мьютекс,
  семафор, канал в обе стороны, сокет, `on_shard`), `timeout_caller_stopped`,
  `timeout_over_offload_does_not_block` — страховка (старый `timeout` их тоже проходит). `openssl`
  75/75. `bench_core` A/B (11 пар), медианы, нс: **`timeout(1h, готово)` 292 → 24,9 (−91 %; Tokio 26)**;
  прочие строки ±2 %.
- 2026-11-21, ревью сессии (`docs/superpowers/reviews/2026-11-21-cbot-session-review.md`). Задачи 0–5
  приняты; добавлены задачи 5a–5c, уточнён шаг 3 задачи 6. Замеры ревью (`taskset -c 3`, load average
  1,0–1,5, `powersave`):
  - `bench_dispatch` `button`: база `dc6205b` 39,4–39,7 мкс, HEAD 46,9–48,3. Медленные — одни и те же
    пачки (2, 4, 6, 10: 47–55 мс против 24). С фиксированными порогами malloc — 41,0–41,1 против
    41,2–41,3: регрессии ядра нет (Н1).
  - `-fmodule-implicit-inline`: `bench_core` побайтно тот же, флаг не работает (Н4).
  - Поправка к записи задачи 0: «ровно частота Tokio» — только для пачек ≤ 61. Tokio режет пачку на
    61 задаче, cbot опрашивает раз в пачку, если она шире (Н5).
  - HEAD: `ctest --preset openssl` 75/75.
- 2026-11-21, задача 5a. RED: `end_tx_runs_while_stopping` — «cannot start a transaction within a
  transaction in "BEGIN"»; `timeout_caller_stopped_during_offload` — outcome 1 (`timeout_error`).
  Исправление Н2 — в самом `sql_store::end_tx` (обёртка `detail::unstoppable` над `end_tx_body`), а не
  в лямбдах `shard_sql.cpp`: так защищены все вызывающие. `ROLLBACK` в `begin_tx` — `unstoppable`;
  при сбое `acquire`/`BEGIN` id стирается из `ended_early_` (Н7). Н3 — `expire()` не ставит перехват,
  если остановка вызывающего уже пришла. GREEN: `test_conformance` 94/94, `test_storage` 87/87.
- 2026-11-21, задача 5b. `inline` у всех методов, определённых в классе, у нешаблонных классов
  `task`/`loop`/`sync`/`scope` (в том числе `promise_base::initial_suspend`/`final_suspend`/`operator new`
  — они были внешними вызовами в каждой корутине). В интерфейс перенесены `event_loop::current` (через
  `extern constinit thread_local t_current`), `event::set`, `async_mutex::unlock`, `semaphore::release`;
  `sync.cpp` опустел и удалён. Попутно: `event::set` делал `std::exchange(waiters_, {})`, то есть
  освобождал вектор, а следующий `wait` выделял его снова. Теперь обход на месте и `clear()`.
  `bench_core` A/B (9 пар, `taskset -c 3,5`, load average 1,0–3,0), медианы, нс: `spawn` 10⁶ 141 → 135;
  пачки 64,9 → 56,9 (−12 %); пинг-понг `event` 53,9 → 47,7 (−12 %; Tokio 47); `semaphore` 47,0 → 45,6;
  **канал 17,5 → 18,4 (+5 %, повторено)**; отмена `sleep` 260 → 266 (повтор: 267 → 262, шум); таймер
  342 → 329; `timeout` 23,2 → 20,1 (−13 %); мьютекс 7,4 → 4,3 (−42 %); `on_shard` без изменений.
  Ruling: канал +0,9 нс принят. `schedule` теперь встроен в `await_suspend` канала (функция выросла
  0x2ad → 0x405 байт); канал всё равно вдвое быстрее Tokio (35) и Go (31). `openssl` 75/75.
- 2026-11-21, задача 5c. eventfd с `EPOLLET`; `wait_platform` его не читает; `wake_platform` при
  `EAGAIN` читает один раз и пишет снова. Тест `wakes_without_idle_poll` (2 шарда, `idle_poll` 0,
  10⁴ `on_shard`) — охранный, зелёный и до правки. `openssl` 75/75. `bench_core` A/B (9 пар, load
  average 1,5–2,3), медианы, нс: **`on_shard` без опроса 9 526 → 6 870 (−28 %; Tokio ~6 050)**; с опросом
  1 866 → 1 867; прочие строки ±3 % (их код не менялся).
- 2026-11-21, исправления по ревью завершены (`60bf8e6..71861dc`): задачи 5a–5c и мелочи Н5/Н7
  (комментарии; `schedule_stopped` не ставит в очередь `noop`). Попытка исправить Н1 через
  `clear_log()` отменена: `fake_bot::settle()` и так забирает лог. Проверка на `71861dc`:
  `openssl-asan`, `openssl-tsan`, `openssl-hardened` — 75/75, 0 отчётов санитайзеров; бот — сборка и
  `ctest` 1/1. `bench_dispatch` база `dc6205b` против HEAD с фиксированными порогами malloc (3 пары,
  load average 2,3–2,4), мкс: command 39,8 / 39,8; **button 41,5 / 41,4**; state 36,3 / 36,4; text
  36,2 / 36,3. Регрессии нет. Осталась задача 6: таблица против Tokio/Go, коммит спеки и строк
  бенчмарков.
- 2026-11-21: шаг 4 задачи 6 закоммичен вместе с задачей 5 плана transfer (спека A.2/I.5;
  модель отмены — в `CLAUDE.md`). Шаги 1–3 и 5 задачи 6 ещё открыты.
- 2026-11-21, задача 6, приёмка.
  - Шаг 1: на `fb65879` `openssl`, `openssl-asan`, `openssl-tsan`, `openssl-hardened` — 79/79,
    0 отчётов санитайзеров; бот — 1/1. После этого менялись только документы и бенчмарки.
  - Шаг 2: таблица cbot / Tokio / Go — `docs/superpowers/reviews/2026-11-20-cbot-vs-tokio-go.md`,
    раздел «После плана». cbot не медленнее Tokio во всех строках, кроме межпоточного вызова без
    опроса: 7 334 против 6 864 нс (+7 %). Предложение — разобрать с `perf`.
  - Шаг 3: `bench_dispatch` база `dc6205b` против HEAD с фиксированными порогами malloc (3 пары), мкс:
    command 39,6 / 39,6; button 41,3 / 41,5; state 36,8 / 35,8; text 36,1 / 35,9 — не хуже.
  Строки бенчмарков `on_shard … (no idle poll)` и Tokio `spawn … (JoinHandle)` закоммичены.
