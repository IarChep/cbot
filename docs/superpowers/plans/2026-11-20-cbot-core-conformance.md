---
description: "Асинхронное ядро: соответствие стандартам, тесты, скорость."
status: done
---

# Асинхронное ядро cbot: соответствие стандартам, тесты, скорость — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом.

**Goal:** ядро (`lib/src/core`) проходит набор тестов на свойства, которые требуют стандарты и
прецеденты (Core Guidelines, P2300/P3552/P3149, cppcoro, Tokio, Seastar, Trio), и убирает
измеренные узкие места: системный вызов на каждом обороте loop, сон шарда, дорогую отмену.

**Architecture:** сначала бенчмарк и дешёвые исправления (список детей, порядок таймеров), затем
семантика (точки переключения и отмены), затем матрица тестов соответствия, затем оптимизации,
каждая — с замером до и после в `bench_core`.

**Tech Stack:** C++26, GCC 16.2.1, модули, CMake + Ninja, epoll; `std::exception_ptr_cast` (есть в
libstdc++ 16, проба в ревью).

**Spec:** `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md` (часть A — ядро, H — безопасность,
I.5 — тайм-аут обработчика) и ревью `docs/superpowers/reviews/2026-11-20-cbot-core-async-review.md`
(источники, замеры, находки П1–П4, Б1–Б3).

## Решения пользователя (2026-11-20, не переспрашивать)

1. Добавить `cbot::yield()`; `sleep(0)` (и отрицательная длительность) — переключение. Блокирующие
   примитивы — точки отмены и на готовом пути: проверяют стоп-токен, даже если могли бы завершиться
   сразу (модель Trio/Kotlin).
2. Опрос входящих очередей шарда перед сном — настраиваемый, по умолчанию 20 мкс
   (`shard_options::idle_poll`, конфиг `"idle_poll_us"`).
3. Цена отмены — дешёвые правки: `std::exception_ptr_cast` вместо повторного броска, меньше
   перебросов по цепочке, `timeout()` без отмены через исключение на успешном пути. Модель
   «`cancelled` — исключение» не меняется.

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски.
- Тела корутин — в `.cpp`; лямбды-корутины в интерфейсах модулей запрещены (GCC 16 «Bad file data»).
- Все сборки — под `/mnt/pmb/cbot-build` (ссылки `lib/build/<preset>`); `-j4`. Прерванная сборка
  портит BMI («not Encapsulated Lazy Records») — чистить пресет (`--target clean`).
- Замер: `lib/build/openssl-release/bench/bench_core`, `taskset -c 3`, медиана из 5+, до и после;
  оптимизация остаётся, только если её строка в `bench_core` лучше вне диапазона шума, а остальные
  строки и `bench_dispatch` не хуже.
- Приёмка каждой задачи: `openssl` зелёный; в конце — H.6 (asan, tsan, hardened, 0 отчётов).

## Review Focus

1. Корутина в цикле по всегда готовым ожиданиям (свободный мьютекс, непустой канал) — ожидаемо:
   таймеры и другие задачи шарда идут, `request_stop()` замечается → задача 3.
2. Завершение и отмена ожидания в одном обороте — ожидаемо: ровно одно возобновление, мьютекс или
   единица семафора не теряются → задача 4.
3. Пропуск `epoll_wait` при занятой очереди — ожидаемо: сокет всё равно обслуживается, пока другие
   корутины непрерывно переключаются → задача 5.
4. `timeout()` по быстрой операции — ожидаемо: значение, таймер снят, кадров не осталось → задача 7.
5. Произвольный порядок готовых задач — ожидаемо: примитивы и области корректны при любом порядке
   → задача 8.

---

### Task 1: `bench_core` и интрузивный список детей `task_set` (П4)

**Files:** Create `lib/bench/bench_core.cpp`; Modify `lib/bench/CMakeLists.txt`, `lib/src/core/loop.{cppm,cpp}`

- Produces: цель `bench_core [scale]` — строки: `spawn` (10⁶ живых; пачки по 64), пинг-понг `event`,
  `channel<long>(64)`, таймер (сработал / отменён), `async_mutex`, `on_shard` (2 шарда).
- Produces: `detail::task_node {prev, next, frame}` в promise ребёнка; `task_set` — список + счётчик.

- [x] **Step 1:** Замер до/после (A/B, по 9 прогонов вперемешку) → «Журнал».
- [x] **Step 2:** `openssl` 43/43.
- [x] **Step 3: Commit** `perf(core): intrusive child list in task_set; bench_core`.

### Task 2: Таймеры с одинаковым сроком — в порядке взвода (Б1)

**Files:** Modify `lib/src/core/loop.cppm` (`timer::operator>` — по `(when, id)`); Test: `lib/tests/test_conformance.cpp` (новый, `cbot_test(test_conformance)`)

- [x] **Step 1: Тест** `equal_deadlines_fire_in_order`: ручное время; 100 корутин, каждая
  `co_await sleep(10ms)` и пишет свой номер; `advance(10ms)` → номера 0..99 по порядку.
- [x] **Step 2:** Падает. **Step 3:** Реализовать. **Step 4:** Зелёный.
- [x] **Step 5: Commit** `fix(core): timers with the same deadline fire in arming order`.

### Task 3: `yield()` и точки отмены на готовом пути (Б2, Б3; решение 1)

**Files:** Modify `lib/src/core/loop.{cppm,cpp}` (`yield`, `sleep`), `lib/src/core/sync.{cppm,cpp}` (`grant_awaiter`, `event::awaiter`); Test: `lib/tests/test_conformance.cpp`

**Interfaces:**
- Produces: `[[nodiscard]] detail::yield_awaiter yield() noexcept;` в `cbot` — ставит корутину в
  конец очереди готовых; при запрошенной остановке бросает `cancelled` без переключения.
- Produces: `sleep(d)` при `d <= 0` — то же, что `yield()`.
- Produces: `grant_awaiter` (мьютекс, `lock_for`, `scoped`, семафор, канал) и `event::wait`:
  `await_ready()` всегда `false`; `await_suspend(h) -> bool` — сначала стоп-токен
  (запрошен → `cancelled`, без приостановки), затем быстрый путь (взять ресурс → `false`), иначе
  встать в очередь (`true`).

- [x] **Step 1: Тесты:**
  - `yield_interleaves`: две корутины по 3 шага с `yield()` → порядок A0 B0 A1 B1 A2 B2.
  - `busy_loop_with_yield_lets_timers_run`: корутина 10⁵ раз `lock/unlock` свободного мьютекса и
    `yield()`; параллельно `sleep(1ms)` ставит флаг → флаг стоит раньше, чем цикл закончился.
  - `ready_awaits_are_cancellation_points`: в области с уже запрошенной остановкой каждое из
    `m.lock()`, `m.lock_for(1s)`, `m.scoped()`, `sem.acquire()` (единицы есть), `ch.recv()` (канал
    не пуст), `ch.send(x)` (место есть), `ev.wait()` (взведено), `sleep(0ms)`, `yield()` →
    `cancelled`; мьютекс после этого свободен, единица семафора на месте, канал не потерял элемент.
- [x] **Step 2:** Падают. **Step 3:** Реализовать.
- [x] **Step 4:** Зелёные; `bench_core` — `async_mutex` и `channel` не хуже вне шума → «Журнал».
- [x] **Step 5: Commit** `feat(core): yield(); blocking primitives are cancellation points on the ready path`.

### Task 4: Матрица соответствия (отмена, разрушение, гонка завершения, время жизни)

**Files:** Test: `lib/tests/test_conformance.cpp`; Modify — только если тест найдёт ошибку (каждую — отдельным ruling в журнале)

Примитивы матрицы (далее «все ожидания»): `sleep`, `event::wait`, `event::wait(timeout)`,
`async_mutex::lock`, `lock_for`, `semaphore::acquire`, `channel::send` (полон), `channel::recv`
(пуст), `scope::join`, `async_generator::next`, `on_shard` (2 шарда), чтение сокета.

- [x] **Step 1: Тесты:**
  - `cancel_while_suspended_<x>` для всех ожиданий: `cancelled` в корутине, область пуста.
  - `destroy_while_suspended_<x>`: область разрушается без `join`, затем примитив исправен (следующий
    `lock()` проходит; `available()` прежний; канал принимает и отдаёт; `pending_timers()` как до
    теста; `live_frames()` как до теста).
  - `complete_and_cancel_same_turn`: в одном обороте `ev.set()` + `request_stop()`; `unlock()` ждущему
    + `request_stop()`; `release()` + `request_stop()` → ровно одно возобновление (счётчик), мьютекс
    либо у ждущего (и он его отдаёт), либо свободен; единица семафора не теряется.
  - уровня cppcoro (тип `counted` со счётчиками конструкторов/деструкторов):
    `task_is_lazy`, `unawaited_task_destroys_arguments`, `by_value_parameter_moved_once`,
    `result_destroyed_with_task`, `million_sync_completions_no_stack_overflow` (глубина из
    `CBOT_TEST_DEEP`, как `test_async`), `generator_million_sync_yields`,
    `generator_early_destroy_destroys_locals`.
  - структурная параллельность (Trio/Kotlin): `child_failure_cancels_siblings_and_parent_waits`,
    `cancelled_child_is_not_a_failure`, `outer_cancel_reaches_nested_scope`,
    `failure_during_cancellation_reported_once`.
- [x] **Step 2:** Прогнать; каждый красный тест — найти причину, исправить, ruling в журнал.
- [x] **Step 3:** `openssl` + `openssl-asan` + `openssl-tsan` для `test_conformance` — чисто.
- [x] **Step 4: Commit** `test(core): conformance matrix (cancellation, destruction, races, lifetime)`.

### Task 5: I/O опрашивается раз в 61 оборот при занятой очереди (П1)

**Files:** Modify `lib/src/core/loop.{cppm,cpp}` (`turn`); Test: `lib/tests/test_conformance.cpp`

- Produces: `turn()` вызывает `wait_platform(0)`, только если очередь готовых пуста или это 61-й
  оборот подряд с непустой очередью (константа `io_poll_interval = 61`, источник — Tokio/Go).
  Сон (`wait > 0`) — всегда через платформу.

- [x] **Step 1: Тест** `io_not_starved_by_busy_queue`: две корутины непрерывно передают друг другу
  управление (`event` пинг-понг, без конца); третья читает сокет, клиент пишет 1 байт → чтение
  завершается < 100 мс, затем всех останавливаем.
- [x] **Step 2:** Зелёный и до правки (страховка). **Step 3:** Реализовать.
- [x] **Step 4:** Зелёный; `bench_core` до/после → «Журнал».
- [x] **Step 5: Commit** `perf(core): poll I/O every 61st turn while work is queued`.

### Task 6: Опрос входящих очередей шарда перед сном (П2; решение 2)

**Files:** Modify `lib/src/core/{loop,shard}.{cppm,cpp}`, `lib/src/app/config.{cppm,cpp}`, `lib/src/app/bot.cpp`, `bot/config.example.json`; Test: `lib/tests/test_config.cpp`

- Produces: `shard_options::idle_poll` (`std::chrono::microseconds`, по умолчанию 20);
  `event_loop::set_idle_poll(us)`; `turn()` перед объявлением сна опрашивает входящие очереди до
  `idle_poll`. Конфиг `"idle_poll_us"` (0..10000, по умолчанию 20).

- [x] **Step 1: Тест** `test_config`: по умолчанию 20; `-1` → ошибка с именем поля.
- [x] **Step 2:** Реализовать; `bench_core` `on_shard` до/после → «Журнал».
- [x] **Step 3: Commit** `perf(core): shards poll their inbox before sleeping (idle_poll, 20 us)`.

### Task 7: Дешёвая отмена (П3; решение 3)

**Files:** Modify `lib/src/core/{loop.cpp,scope.cppm,scope.cpp,shard.cpp}`, `lib/src/app/bot.cpp`, `lib/src/storage/shard_sql.cpp`; `lib/bench/bench_core.cpp` (строка `timeout(1h, ready)`); Test: `lib/tests/test_conformance.cpp`

- Produces: одна функция `bool cbot::is_cancelled(const std::exception_ptr&) noexcept` (в
  `cbot.core.task`) на `std::exception_ptr_cast`; все локальные копии удалить.
- Produces: ребёнок `task_set` забирает исключение задачи без переброса (ждёт `task` своим
  awaiter'ом, читает `promise().exc`).
- Produces: `timeout(d, t)` — таймер + область: таймер просит остановку области; успешный путь
  только снимает таймер (без исключения). Семантика прежняя: значение, если `t` успел; иначе
  `timeout_error`.

- [x] **Step 1: Тесты** `timeout_fast_value_leaves_no_timer` (`pending_timers()` и `live_frames()`
  как до), старые тесты `timeout` из `test_scope` зелёные.
- [x] **Step 2:** Реализовать; `bench_core` до/после (таймер-отмена, `timeout`) → «Журнал».
- [x] **Step 3: Commit** `perf(core): cheaper cancellation (exception_ptr_cast, no rethrow per level, timeout without a cancelled sleep)`.

### Task 8: Перемешанный порядок готовых задач в тестовых сборках (как Trio)

**Files:** Modify `lib/src/core/loop.cpp` (только при `CBOT_COUNT_FRAMES`: `CBOT_TEST_SHUFFLE=<seed>`
перемешивает пачку готовых в `turn`), `lib/cmake/CbotTargets.cmake` (`cbot_test(... CHAOS)` → тесты
`<name>_chaos1..3`), `lib/CMakeLists.txt`

- [x] **Step 1:** `CHAOS` у `test_sync`, `test_scope`, `test_shard`, `test_storage`, `test_bot`,
  `test_dialog`, части `test_conformance` (тесты, проверяющие строгий порядок, читают
  `CBOT_TEST_SHUFFLE` и пропускаются).
- [x] **Step 2:** Все `*_chaos*` зелёные (найденные ошибки — ruling + исправление).
- [x] **Step 3: Commit** `test(core): run concurrency tests with shuffled ready order`.

### Task 9: Нет живых кадров в конце каждого теста (спека H.2)

**Files:** Modify `lib/tests/testing.cppm` (`finish()`: при `live_frames() > 0` — провал с числом кадров)

- [x] **Step 1:** Реализовать; прогнать все тесты; каждый найденный остаток — исправить или ruling.
- [x] **Step 2: Commit** `test: every test ends with no live coroutine frame`.

### Task 10: Приёмка

- [x] **Step 1:** `openssl`, `openssl-asan`, `openssl-tsan`, `openssl-hardened` — всё зелёное, 0 отчётов;
  бот: сборка + `ctest`.
- [x] **Step 2:** `bench_core` и `bench_dispatch` (5 прогонов) → «Журнал»; обновить ревью (статус находок).
- [x] **Step 3: Commit** `chore(core): conformance and performance pass accepted`.

---

## Журнал

(даты, числа замеров, отклонения от плана и почему)

- 2026-11-20, до плана. A/B `task_set` (`bench_core`, `taskset -c 3`, 9 пар прогонов, медианы):
  `spawn` 10⁶ живых 250,9 → 133,2 нс (−47 %), пачки по 64 97,0 → 72,3 нс (−25 %), прочие строки в
  пределах шума. Эксперименты (откатаны): `epoll_wait` раз в 61 оборот — пинг-понг 416 → 82 нс;
  опрос входящих 20 мкс — `on_shard` 8,6 → 1,3 мкс. Отмена `sleep` — 3,9 мкс против 0,39 мкс у
  срабатывания.
- 2026-11-20, задача 3. Цена «точки отмены на готовом пути» (`bench_core`, 5 прогонов, медианы):
  `async_mutex` без конкуренции 5,5 → 7,9 нс, `channel<long>(64)` 69,5 → 73,7 нс; пинг-понг и `spawn`
  без изменений. Стоп-токен виден только в `await_suspend`, поэтому быстрый путь переехал туда из
  `await_ready`, и кадр готовится к приостановке даже без неё. Это цена решения 1, а не оптимизация.
- 2026-11-20, задача 4. Матрица (`test_conformance`, 65 проверок) прошла без единой правки
  библиотеки, в т. ч. под ASan и TSan: отмена и разрушение во всех ожиданиях, гонка завершения и
  отмены, время жизни (уровень cppcoro), структурная параллельность.
- 2026-11-20, задача 5. I/O раз в 61 оборот при занятой очереди (`bench_core`, A/B по 5 прогонов,
  `taskset -c 3`): пинг-понг 414,9 → 80,1 нс (−81 %), `channel` 73,1 → 63,9 (−13 %), пачки `spawn`
  74,7 → 64,2 (−14 %), прочие строки ±1 %. `bench_dispatch 16000` (5, `taskset`): 48 608 / 38 113 /
  34 366 / 34 005 нс — не хуже приёмки 4a. `io_not_starved_by_busy_queue` зелёный до и после.
- 2026-11-20, задача 6. Опрос входящих 20 мкс перед сном: `on_shard` (2 шарда) 8 539 → 1 319 нс
  (медиана из 5). Опрашиваются только входящие очереди шардов (атомарные загрузки), не `post()` с
  мьютексом; `pause` на x86.
- 2026-11-20, задача 7 (`bench_core`, A/B по 5, `taskset -c 3`): отмена `sleep` 3 893 → 2 070 нс
  (−47 %), успешный `timeout(1h, готово)` 2 470 → 302 нс (−88 %); прочие строки ±2 %. Найдено по
  ходу: под `taskset -c 3` (оба шарда на одном ядре) `on_shard` стоил 48 мкс — опрос задачи 6 с
  `pause` отнимал ядро у соседа. Опрос теперь отдаёт ядро (`std::this_thread::yield()`): на
  свободной машине 1,8 мкс (было 1,3 с `pause`, 8,5 без опроса), на одном ядре 3,9 мкс. Одно
  падение `test_tls` за 5 полных прогонов — обрыв TLS-рукопожатия с `api.telegram.org` (сетевой
  тест), не связано с правками.
- 2026-11-20, задача 8. `CBOT_TEST_SHUFFLE` перемешивает очередь готовых в отладочных сборках
  (`CBOT_CHAOS` только на `loop.cpp`); `CHAOS` у `test_async`, `test_scope`, `test_conformance`,
  `test_sync`, `test_gen`, `test_shard`, `test_storage`, `test_bot`, `test_dialog` — 27 новых тестов,
  `openssl` 71/71 (3 прогона), `-L chaos` под ASan и TSan 27/27, 0 отчётов. Найдено: (1)
  `equal_deadlines_fire_in_order` сам зависел от порядка старта корутин — теперь сравнивает с
  порядком взвода; (2) ошибка библиотеки: SQLite ставил `busy_timeout` **после**
  `journal_mode=WAL`, и одновременное открытие одного файла (тесты параллельно, шарды) падало
  «database is locked» без ожидания — порядок исправлен; файл `test_storage` уникален на вариант.
- 2026-11-20, задача 9. Проверка «нет живых кадров» — не в `finish()` (он вызывается, пока
  `event_loop` в `main` ещё жив), а в статическом объекте `cbot.testing`, который разрушается после
  `main`: при остатке — сообщение и `std::_Exit(1)`. Все 71 тест проходят с ней; намеренная утечка
  (`new task`) в `test_gen` даёт «1 coroutine frame(s) still alive».
- 2026-11-20, задача 10 (приёмка). lib: `openssl`, `openssl-asan`, `openssl-tsan`, `openssl-hardened` —
  по 71/71 (44 прежних + 27 `*_chaos*`), 0 отчётов; бот: сборка и `ctest` 1/1. `bench_core`
  (`taskset -c 3`, медиана из 5): `spawn` 132,6 / 65,5 нс, пинг-понг 82,4, канал 65,5, отмена `sleep`
  2 173, таймер 401, `timeout` 302,8, мьютекс 8,0 нс, `on_shard` 3 858 нс (оба шарда на одном ядре;
  без `taskset` ~1,8 мкс). `bench_dispatch 16000` (5, `taskset`): 48 650 / 39 645 / 35 512 / 35 184 нс.
