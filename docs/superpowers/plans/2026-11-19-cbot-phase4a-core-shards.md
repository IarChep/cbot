---
description: "Этап 4a: пресеты и флаги, утечки, ядро `cbot.core`, шарды, подменяемые часы, повторы обновлений, контракты."
status: done
---

# cbot phase 4a — безопасность сборки, ядро `cbot.core`, шарды: план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов — память `no-subagents-free-installs`). Шаги — чекбоксы
> `- [ ]`; отмечайте выполненные прямо в этом файле и коммитьте вместе с кодом.

**Goal:** нынешняя библиотека проходит ASan/UBSan/LSan/TSan без единого отчёта, event loop и
корутины живут в `cbot.core` со структурной отменой, и бот обрабатывает обновления на N потоках
(чат закреплён за потоком) с тем же поведением, что при N = 1.

**Architecture:** сначала пресеты и замеры (база для сравнения), затем механический перенос
`cbot.net` → `cbot.core`, затем области задач и отмена (они же чинят утечки), затем примитивы
ядра, затем шарды (`shards`, `on_shard`) и перевод `cbot::bot` на N шардов с копиями роутера и
шардированной памятью.

**Tech Stack:** C++26 (GCC 16.2.1, `-freflection`, C++-модули, `import std`), CMake 4.5 + Ninja,
epoll (Linux), IOCP (Windows — писать, не собирать), OpenSSL 4.1, libpq 18, SQLite 3.54.

**Spec:** `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md` — части A, B, H, I.4 (только
подменяемые часы), I.6, I.7 и C.6 (только копии обработчиков простого API на шард), E.4 (только
шардированная память). Остальное — планы 4b–4e.

## Global Constraints

- Язык: спеки/планы/журнал — по-русски; код, комментарии, сообщения коммитов — по-английски.
- Компилятор GCC 16.2.1; тела корутин — только в implementation units (`.cpp`), не в интерфейсах
  модулей (GCC 16 «Bad file data»).
- Всё ядро — в `namespace cbot` (без `cbot::net::task` и т. п.); в `cbot::net` остаются сокеты.
- `cbot::all` и `cbot::run_blocking` остаются псевдонимами `when_all` / `offload` (публичный API фазы 3).
- `"threads": "auto"` (= `std::thread::hardware_concurrency()`), `"pin_threads": false` по умолчанию.
- Шард ключа: `mix(key) % N`, `mix` = splitmix64; ключ обновления — как `update_queue::key_of`.
- `on_shard`: функция без захватов (`std::is_empty_v<F>`), аргументы и результат — `shard_transferable`.
- Общий лимит Telegram — один атомарный token bucket на процесс; лимиты на чат — в шарде.
- Окно повторов `update_id` — 4096, только в памяти.
- Аллокатор кадров корутин остаётся только при выигрыше ≥ 10 % в замере.
- Windows-код (IOCP, `SetThreadAffinityMask`) пишется вместе с Linux-кодом, сверяется по
  `/mnt/windows/msys64/ucrt64/include`, не собирается.
- Критерий приёмки каждой задачи, где не сказано иного: `openssl` — все тесты зелёные; в конце этапа
  (задача 20) — критерий H.6 спеки.
- Никаких голых `new`/`delete` и C-хэндлов вне `std::unique_ptr` с удалителем.

## Review Focus

1. Остановка бота посреди работы (Ctrl+C при 4 шардах, обработчики в `ask()`, в `sleep`, в
   сетевом чтении) — ожидаемо: всё отменено, ни одного живого кадра, ни одного отчёта LSan → тест в
   задаче 17.
2. Один чат шлёт много обновлений подряд при N = 4 — ожидаемо: обрабатываются строго по порядку и
   в одном потоке → тест в задаче 16.
3. Исключение в удалённой функции `on_shard` и отмена ждущей стороны до ответа — ожидаемо:
   исключение доходит до вызвавшего; при отмене ответ выбрасывается без обращения к уничтоженному
   кадру → тесты в задаче 12.
4. Лямбда простого API с move-only захватом — ожидаемо: понятная ошибка компиляции, а не падение →
   тест в задаче 14 (негативная проверка концептом).
5. Повтор webhook-обновления с тем же `update_id` — ожидаемо: обработано один раз → тест в задаче 18.

---

## Для нового исполнителя (прочитать целиком перед задачей 1)

### Состояние репозитория и первое действие

- Репозиторий `/opt/projects/cbot`, ветка `feat/phase4` (от `feat/phase3`). В корне два старых
  неотслеживаемых `2026-11-16-*-local-command-caveat*.txt` — не трогать и не коммитить.
- Первое действие: `git status && git log --oneline -5`, затем найти в этом файле первую задачу с
  неотмеченными шагами и продолжить с неё. Журнал хода — раздел «Журнал» в конце этого файла.

### Окружение и команды

- Сборка библиотеки: `cd lib && cmake --preset openssl && cmake --build --preset openssl -j4`;
  тесты: `ctest --preset openssl -j4`. Бот: то же в `bot/`.
- `-j4`, не больше: на этой машине 13 ГБ ОЗУ, cc1plus с модулями ест память.
- Полная сборка `cbot_lib` ~2 мин; файлы с `tg::message` по значению — до минут каждый: длинная
  компиляция ≠ зависание. Запускать долгие сборки в фоне с таймаутом 10 мин.
- **Диск:** на `/` почти нет места (дважды кончалось во время сборки). **Все** каталоги сборки — на
  `/mnt/pmb/cbot-build` (ext4-контейнер пользователя, ~40 ГБ): `lib/build/<preset>` и
  `bot/build/<preset>` — символические ссылки туда. Для нового пресета сначала
  `CBOT_BUILD_ROOT=/mnt/pmb/cbot-build lib/tools/build-root.sh <lib|bot> <preset>`, потом `cmake --preset`.
  Проверить `mountpoint /mnt/pmb`; если не смонтирован — попросить пользователя выполнить в своём
  терминале:
  `sudo mount -o loop /mnt/windows/nura/pmbootstrap.ext4 /mnt/pmb`.
  Перед каждой большой сборкой: `df -h / /mnt/pmb`.
- Пакеты ставит пользователь (`sudo` требует пароль, у `!`-команд нет терминала): попросить одной
  командой. Для 4a новых пакетов не нужно.
- Тесты: свой мини-фреймворк `lib/tests/testing.cppm` (`expect`, `expect_throws`, `finish`); тест —
  `lib/tests/<name>.cpp` с `main()`, регистрация `cbot_test(<name> ...)` в `lib/CMakeLists.txt`.
- Бот без Telegram для тестов: `cbot::testing::fake_bot` (`lib/src/testing/fake_bot.cppm`).

### Карта кода (до 4a)

| Что | Где |
|---|---|
| `task<T>` | `lib/src/net/task.cppm` |
| `event_loop`, `spawn`, `sleep`, `event`, `async_mutex`, `run_blocking`, `all` | `lib/src/net/loop.cppm`, `lib/src/net/loop.cpp` |
| epoll / IOCP | `lib/src/net/linux/{epoll.cppm,loop_epoll.cpp,socket_posix.cpp}`, `lib/src/net/win/{iocp.cppm,loop_iocp.cpp,socket_win.cpp,win32.h}` |
| сокеты | `lib/src/net/socket.cppm` |
| бот: запуск, polling/webhook, остановка | `lib/src/app/bot.cpp` (`bot::run`, `bot::serve`) |
| диспетчер и очередь чатов | `lib/src/bot/dispatcher.{cppm,cpp}`, `lib/src/bot/queue.{cppm,cpp}` |
| роутер, правила, middleware | `lib/src/bot/router.{cppm,cpp}`, `lib/src/bot/handler.cppm`, `lib/src/bot/filters.cppm` |
| хранилища | `lib/src/storage/*` (`memory.cppm` — память; `sql_store.cpp:90` — фоновая очистка) |
| лимиты Telegram | `lib/src/tg/api_core.cppm` (`rate_limits`) |
| CMake-помощники | `lib/cmake/CbotTargets.cmake` (`cbot_add`, `cbot_test`), `CbotToolchain.cmake` (флаги, `cbot_std`) |
| пробы фазы 4 | `lib/tools/probes/phase4/` |

### Известные ловушки компилятора

- GCC 16 падает с ICE на braced-временных в циклических корутинах — именованные переменные
  (см. `bot.cpp:122`).
- Строки в аннотациях — только структурный `fixed_string<N>`, не `const char*`.
- Захваты лямбд рефлексия не видит (проба `ctor.cpp`) — проверять их нельзя.
- Symmetric transfer держится на хвостовых вызовах; ASan/TSan их отключают → глубокие цепочки
  `co_await` переполняют стек (задача 1).

### Когда остановиться и спросить пользователя

- Решение спеки не реализуемо как написано (а не «неудобно»).
- Предупреждений одного вида после включения флагов (задача 1) > 200 — спросить, отключать ли вид.
- Замер N = 1 (задача 20) хуже базы (задача 1) более чем на 5 %.
- Нужен пакет, `sudo`, или не смонтирован `/mnt/pmb`.

### Протокол возобновления

Каждая задача заканчивается коммитом; отметки чекбоксов коммитятся вместе с кодом. После перерыва:
`git log --oneline -10`, найти первую неотмеченную задачу, перечитать её Interfaces и продолжить.
Числа замеров и неожиданные решения — в «Журнал» внизу.

---

## Карта файлов после 4a

| Файл | Ответственность |
|---|---|
| `lib/src/core/task.cppm` | `cbot.core.task`: `task<T>`, promise с токеном отмены, счётчик кадров |
| `lib/src/core/loop.cppm`, `core/loop.cpp` | `cbot.core.loop`: `event_loop`, таймеры, часы, `post`, пул, `offload`, `spawn`, `sleep` |
| `lib/src/core/sync.cppm`, `core/sync.cpp` | `cbot.core.sync`: `event`, `async_mutex`, `semaphore`, `channel<T>` |
| `lib/src/core/scope.cppm`, `core/scope.cpp` | `cbot.core.scope`: `scope`, `cancelled`, `when_all`, `when_any`, `timeout` |
| `lib/src/core/gen.cppm` | `cbot.core.gen`: `async_generator<T>`, `every` |
| `lib/src/core/shard.cppm`, `core/shard.cpp` | `cbot.core.shard`: `shards`, `shard_id`, `on_shard`, `post_to_shard`, `shard_transferable`, `shared<T>` |
| `lib/src/core/core.cppm` | `cbot.core`: реэкспорт |
| `lib/src/core/linux/{epoll.cppm,loop_epoll.cpp}` | реактор Linux (`cbot.core.linux`) |
| `lib/src/core/win/{iocp.cppm,loop_iocp.cpp}` | реактор Windows (`cbot.core.win`) |
| `lib/src/net/linux/socket_posix.cpp`, `net/win/socket_win.cpp` | сокеты (остаются в `net`) |
| `lib/src/bot/dedup.cppm` | окно повторов `update_id` |
| `lib/src/tg/api_core.cppm` | `rate_limits` → `chat_limits` (в шарде) + `global_rate` (атомарный) |
| `lib/tools/check_ownership.sh` | запрет голых `new`/`delete`/C-хэндлов |
| `lib/bench/bench_dispatch.cpp`, `lib/bench/bench_task.cpp` | замеры (не в ctest) |

---

### Task 1: Пресеты, флаги, база замеров

**Files:**
- Modify: `lib/CMakePresets.json`, `bot/CMakePresets.json`
- Modify: `lib/cmake/CbotToolchain.cmake` (предупреждения, контракты, `CBOT_COUNT_FRAMES`)
- Modify: `lib/cmake/CbotTargets.cmake` (`cbot_test`: параметр `SHARDS`, `ENV`)
- Modify: `lib/tests/test_async.cpp:46` (глубина из окружения)
- Create: `lib/bench/bench_dispatch.cpp`, `lib/bench/CMakeLists.txt` (подключается из `lib/CMakeLists.txt`, `EXCLUDE_FROM_ALL`)

**Interfaces:**
- Produces: пресеты `openssl`, `openssl-asan`, `openssl-tsan`, `openssl-hardened`, `openssl-release`
  (configure/build/test); `binaryDir` = `$env{CBOT_BUILD_ROOT}/${presetName}` если переменная задана,
  иначе `${sourceDir}/build/${presetName}` (две ветки через скрытые базовые пресеты `base-local`/`base-root`
  с условием `"condition": {"type": "notEquals", "lhs": "$env{CBOT_BUILD_ROOT}", "rhs": ""}`).
- Produces: `cbot_test(name ... SHARDS)` — регистрирует второй тест `name_n4` с окружением
  `CBOT_TEST_THREADS=4` и меткой `shards` (используется с задачи 16).
- Produces: определение `CBOT_COUNT_FRAMES` во всех пресетах, кроме `openssl-release`.

- [x] **Step 1: Пресеты.** Флаги по спеке H.3:
  - `openssl-asan`: `-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer`, тот же список в `CMAKE_EXE_LINKER_FLAGS`; test preset `environment`: `ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=1`, `UBSAN_OPTIONS=print_stacktrace=1`, `CBOT_TEST_DEEP=2000`.
  - `openssl-tsan`: `-fsanitize=thread -fno-omit-frame-pointer`; test env `TSAN_OPTIONS=halt_on_error=1`, `CBOT_TEST_DEEP=2000`.
  - `openssl-hardened`: `-fhardened`.
  - `openssl-release`: `CMAKE_BUILD_TYPE=Release`, `-O2 -fhardened`.
  - контракты: `-fcontracts` везде; `-fcontract-evaluation-semantic=enforce` везде, кроме `openssl-release` (`observe`).
- [x] **Step 2: Предупреждения** в `CbotToolchain.cmake` для целей библиотеки и тестов (не для `deps/`):
  `-Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Wcast-align
  -Woverloaded-virtual -Wnull-dereference -Wformat=2 -Wimplicit-fallthrough`; `-Werror` только в
  `openssl-asan`/`openssl-tsan`. Собрать `openssl`, посчитать предупреждения по видам
  (`grep -o '\[-W[a-z-]*\]' | sort | uniq -c`), исправить в `lib/src`, `lib/tests`, `bot/src`.
  Вид с > 200 вхождений — остановиться и спросить пользователя.
- [x] **Step 3: `test_async` глубина.** `nested(depth)` с `depth = env CBOT_TEST_DEEP or 100000`.
- [x] **Step 4: `bench_dispatch`** — 10⁶ обновлений через `fake_bot` с роутером из: 20 команд,
  `on_callback<T>` для 5 типов, 3 `on_state`, 20 `on_text` с несовпадающими фильтрами + 1 совпадающий.
  Вывод — нс/обновление по каждому виду (команда, кнопка, состояние, текст). Цель
  `bench_dispatch`, не в ctest.
- [x] **Step 5: База.** `cmake --build --preset openssl-release --target bench_dispatch` (с
  `CBOT_BUILD_ROOT=/mnt/pmb/cbot-build`), 3 прогона, медиана — в «Журнал» (строка «база фазы 3»).
  На коде фазы 3 прогон дольше ~30 с зависает (ошибки D1/D2 в «Журнал»), поэтому база снимается
  при `bench_dispatch 16000`; после задач 5–6 бенчмарк обязан проходить и при 250 000.
- [x] **Step 6: Проверить.** `ctest --preset openssl` — 30/30. `ctest --preset openssl-asan` —
  ожидаемо падают тесты с утечками (H.1 спеки), но **не** `test_async` (глубина 2000). Записать число
  упавших в «Журнал».
- [x] **Step 7: Commit** `build: sanitizer/hardened/release presets, warnings, contracts flags, dispatch benchmark`.

### Task 2: Запрет голых владений

**Files:**
- Create: `lib/tools/check_ownership.sh`
- Modify: `lib/CMakeLists.txt` (`add_test(NAME check_ownership COMMAND sh tools/check_ownership.sh)`)
- Modify: найденные нарушения в `lib/src`

**Interfaces:**
- Produces: тест `check_ownership`: код выхода 1 и список `file:line`, если в `lib/src` (кроме
  `deps`) есть `\bnew [A-Za-z_]`, `\bdelete\b` (кроме `= delete`), или объявления `PGconn*`,
  `sqlite3*`, `SSL*`, `SSL_CTX*`, `MYSQL*`, `PGresult*` вне `std::unique_ptr<...>`/удалителей.
  Разрешённые места помечаются комментарием `// ownership: <почему>` на той же строке.

- [x] **Step 1:** Написать скрипт (grep -nE по правилам выше, исключая строки с `// ownership:`).
- [x] **Step 2:** `ctest --preset openssl -R check_ownership` — увидеть список нарушений (ожидаемо есть: `BIO*` в openssl.cppm отдаются SSL — пометить `// ownership: SSL owns both BIOs`; хэндлы в sqlite/postgres).
- [x] **Step 3:** Обернуть хэндлы в `std::unique_ptr` с удалителями или пометить обоснованные места.
- [x] **Step 4:** `ctest --preset openssl` — всё зелёное, включая `check_ownership`.
- [x] **Step 5: Commit** `test: forbid raw ownership in library code`.

### Task 3: Перенос `cbot.net` → `cbot.core` (без изменения поведения)

**Files:**
- Create: `lib/src/core/{task.cppm,loop.cppm,loop.cpp,sync.cppm,sync.cpp,core.cppm}`, `lib/src/core/linux/{epoll.cppm,loop_epoll.cpp}`, `lib/src/core/win/{iocp.cppm,loop_iocp.cpp}`
- Delete: `lib/src/net/{task.cppm,loop.cppm,loop.cpp}`, `lib/src/net/linux/{epoll.cppm,loop_epoll.cpp}`, `lib/src/net/win/{iocp.cppm,loop_iocp.cpp}` (через `git mv`, чтобы сохранить историю)
- Modify: все 73 файла с `import cbot.net` и ~850 вхождений `net::` (lib/src, lib/tests, bot/src), `lib/CMakeLists.txt`, `lib/src/cbot.cppm`

**Interfaces:**
- Produces (namespace `cbot`): модули `cbot.core.task` (`task<T>`), `cbot.core.loop` (`event_loop`,
  `clock`, `timer_id`, `spawn`, `sleep`, `offload` = бывш. `run_blocking`), `cbot.core.sync`
  (`event`, `async_mutex`), `cbot.core` (реэкспорт + `when_all` = бывш. `all`). Псевдонимы
  `cbot::all` = `when_all`, `cbot::run_blocking` = `offload`.
- Produces: `cbot.core.linux` с `cbot::linux_::waiter` (бывш. `cbot::net::linux_::waiter`),
  `cbot.core.win` — аналогично.
- `cbot.net` теперь — только сокеты: `cbot.net.socket` (`cbot::net::tcp_socket`, `resolve`, ...),
  импортирует `cbot.core`.

- [x] **Step 1:** `git mv` файлов, переименовать модули и namespace (`cbot::net` → `cbot` для ядра).
- [x] **Step 2:** Механическая замена импортов и квалификаций (sed по списку символов ядра:
  `task`, `event_loop`, `spawn`, `sleep`, `event`, `async_mutex`, `run_blocking`, `all`, `clock`,
  `timer_id`); сокетные `net::` не трогать. Убрать из `cbot.cppm` строки `using net::...` для ядра.
- [x] **Step 3:** Сборка `openssl` lib и bot без ошибок.
- [x] **Step 4:** `ctest --preset openssl` — 30/30 (+`check_ownership`); тест бота зелёный.
- [x] **Step 5: Commit** `refactor(core): move event loop, task and sync primitives from cbot.net to cbot.core`.

### Task 4: Часы, счётчик кадров

**Files:**
- Modify: `lib/src/core/loop.cppm`, `lib/src/core/loop.cpp`, `lib/src/core/task.cppm`
- Test: `lib/tests/test_core_time.cpp` (новый, `cbot_test(test_core_time)`)

**Interfaces:**
- Produces: `clock::time_point event_loop::now() const` — все таймеры ядра считают время только
  через него (заменить прямые `clock::now()` в `core/`, `net/`, `tg/`, `bot/`).
- Produces: `void event_loop::use_manual_time()`; `void event_loop::advance(std::chrono::nanoseconds d)`
  — сдвигает ручное время и запускает все созревшие таймеры; при ручном времени `run_once` не
  блокируется в ожидании таймеров (ждёт только I/O с таймаутом 0, если таймеры не созрели).
- Produces: `long cbot::live_frames() noexcept` — число живых кадров `task` при `CBOT_COUNT_FRAMES`,
  иначе `-1`. Реализация — `promise_base::operator new/delete` + `std::atomic<long>`.

- [x] **Step 1: Тест.**
  ```cpp
  event_loop loop; loop.use_manual_time();
  bool done = false;
  spawn([&]() -> task<> { co_await sleep(1h); done = true; });
  loop.advance(59min); expect(!done, "not yet");
  loop.advance(1min);  expect(done, "fired after virtual hour");      // без реального ожидания
  // frames
  long before = live_frames();
  loop.run([]() -> task<int> { co_return 1; }());
  expect(live_frames() == before, "frame freed");
  ```
  `advance(d)` сам прогоняет loop: запускает созревшие таймеры и возобновляет готовые корутины,
  пока не останется готовых (I/O не ждёт). Поэтому `spawn` из теста стартует внутри первого `advance`.
- [x] **Step 2:** Тест падает (нет `use_manual_time`).
- [x] **Step 3:** Реализовать.
- [x] **Step 4:** `ctest --preset openssl` — всё зелёное, тест проходит мгновенно (< 1 с).
- [x] **Step 5: Commit** `feat(core): event_loop::now, manual time for tests, live frame counter`.

### Task 5: Отмена и области задач (чинит утечки)

**Files:**
- Create: `lib/src/core/scope.cppm`, `lib/src/core/scope.cpp`
- Modify: `lib/src/core/task.cppm` (токен в promise), `lib/src/core/loop.{cppm,cpp}` (корневая
  область, деструктор), `lib/src/core/sync.cpp` (`event::wait`, `async_mutex::lock` — отмена),
  `lib/src/net/linux/socket_posix.cpp`, `lib/src/net/win/socket_win.cpp` (ожидание готовности — отмена)
- Test: `lib/tests/test_scope.cpp`

**Interfaces:**
- Produces: `struct cancelled : std::exception` (`what()` = `"cancelled"`), в `cbot`.
- Produces: promise хранит `std::stop_token`; `task::await_suspend(std::coroutine_handle<P>)`
  передаёт токен родителя ребёнку, если у ребёнка его нет. `std::stop_token current_stop_token()`
  доступен awaiter-ам через promise (`h.promise().stop_token()`).
- Produces:
  ```cpp
  class scope {
   public:
    enum class errors { propagate, log };   // propagate: первая ошибка отменяет остальных и пробрасывается из join()
    explicit scope(errors e = errors::propagate);
    ~scope();                                // не присоединённые дети: request_stop + разрушение кадров, лог warn
    void spawn(task<void> t);
    task<void> join();                       // ждёт всех детей
    void request_stop() noexcept;
    std::stop_token token() const noexcept;
    std::size_t active() const noexcept;
    template <class F> static task<void> run(F f);   // f(scope&) -> task<void>; ждёт детей; ошибки — propagate
  };
  ```
- Produces: у `event_loop` корневая `scope` с `errors::log`; глобальный `cbot::spawn(task)` кладёт
  задачу в неё. `event_loop::~event_loop`: `request_stop()` корневой области → крутить loop, пока
  `active() > 0`, не дольше 5 с → оставшиеся кадры разрушить → только потом закрыть реактор.
- Produces: **отмена таймера освобождает его сразу** (ошибка D2 из «Журнал»): `cancel_timer` не
  оставляет отменённый таймер в куче до срока — например, куча перестраивается без отменённых, когда
  их больше половины, или таймеры живут в узлах с удалением за O(log n). Размер кучи после 10⁵
  отменённых ожиданий с таймаутом 30 с — не больше числа живых таймеров + константа.
- Produces: ожидания `sleep`, `event::wait`, `async_mutex::lock`, чтение/запись/accept/connect
  сокета при запросе остановки токена возобновляются и бросают `cancelled` (через
  `std::stop_callback`, который планирует возобновление в loop).

- [x] **Step 1: Тесты** (`test_scope.cpp`):
  - `scope_waits_children`: `scope::run` с двумя детьми `sleep(10ms)` → оба отработали.
  - `first_error_cancels_siblings`: ребёнок A бросает `std::runtime_error("a")` после `sleep(1ms)`,
    ребёнок B `sleep(1h)` и в `catch (cancelled&)` ставит флаг → `run` бросает `runtime_error("a")`,
    флаг стоит, прошло < 1 с.
  - `cancelled_sleep_throws`: `scope s; s.spawn(sleep(1h) в try/catch cancelled)`; `s.request_stop()`;
    `co_await s.join()` — флаг пойман.
  - `event_wait_cancelled`, `mutex_lock_cancelled` — то же для `event::wait()` и `async_mutex::lock()`.
  - `socket_read_cancelled`: `tcp_listener::bind("127.0.0.1", 0)`, подключиться, не писать; чтение
    в области, `request_stop()` → `cancelled`.
  - `cancelled_timers_do_not_accumulate`: 10⁵ раз `event::wait(30s)`, разбуженных `set()` сразу →
    `event_loop::pending_timers()` (новый метод для тестов, `std::size_t`) ≤ 16; следующий
    `sleep(1ms)` завершается за < 100 мс реального времени.
  - `loop_teardown_frees_frames`: в блоке `{ event_loop loop; spawn(sleep(1h)); loop.run(sleep(1ms)); }`
    → после блока `live_frames() == before` (при `CBOT_COUNT_FRAMES`).
- [x] **Step 2:** Тесты падают / не компилируются.
- [x] **Step 3:** Реализовать.
- [x] **Step 4:** `ctest --preset openssl` — всё зелёное.
- [x] **Step 5: Commit** `feat(core): structured scopes and cancellation; loop teardown destroys pending frames`.

### Task 6: Убрать оставшиеся утечки (ASan чистый)

**Files:**
- Modify: `lib/src/storage/sql_store.{cppm,cpp}` (фоновая очистка — в собственной `scope`, без
  `shared_from_this`; деструктор отменяет и ждёт; **аренда соединения — через `async_mutex`
  (FIFO-передача владения одному ждущему), а не `event` + повторная проверка** — ошибка D1 из
  «Журнал»: сейчас освобождение будит всех ждущих, O(N²) пробуждений на пачку), `lib/src/http/server.cpp` (accept-цикл —
  в области сервера), `lib/src/testing/fake_bot.cpp`, `lib/src/core/loop.cppm` (`drive`/`run_state`
  в `event_loop::run`), прочее по отчётам
- Test: существующие тесты под `openssl-asan`

**Interfaces:**
- Consumes: `scope` (задача 5).
- Produces: `sql_store` больше не наследует `enable_shared_from_this` (если больше нигде не нужен).

- [x] **Step 1:** `CBOT_BUILD_ROOT=/mnt/pmb/cbot-build cmake --preset openssl-asan && cmake --build --preset openssl-asan -j4 && ctest --preset openssl-asan -j4` — список упавших.
- [x] **Step 2:** По каждому отчёту LSan найти владельца кадра и перевести задачу в область владельца.
- [x] **Step 2a:** Тест D1 в `test_storage.cpp`: 1000 одновременных `kv.get` на `sql_store` (memory) —
  число возобновлений корутин (счётчик `event_loop::resumed()` — новый метод для тестов) < 5000;
  до исправления — порядка 10⁶. Сначала увидеть падение, затем перевести аренду на `async_mutex`.
- [x] **Step 2b:** `bench_dispatch 250000` в `openssl-release` проходит до конца (до исправлений D1/D2
  зависал через ~30 с); числа → «Журнал».
- [x] **Step 3:** `ctest --preset openssl-asan` — 0 упавших, 0 отчётов (`grep -c 'ERROR: \(Address\|Leak\)Sanitizer' ` по выводу = 0).
- [x] **Step 4:** `ctest --preset openssl` — зелёное.
- [x] **Step 5: Commit** `fix: no leaked coroutine frames at shutdown (sql_store purge, http accept loop, fake_bot)`.

### Task 7: `when_all`, `when_any`, `timeout`

**Files:**
- Modify: `lib/src/core/scope.{cppm,cpp}` (перенести `all` из `loop.cppm` сюда как `when_all`)
- Test: `lib/tests/test_scope.cpp`

**Interfaces:**
- Produces: `when_all(task<T>...) -> task<std::tuple<slot<T>...>>`, `when_all(std::vector<task<T>>)`
  (поведение нынешнего `all`, но дети в `scope`: первая ошибка отменяет остальных);
  `when_any(task<T>...) -> task<std::variant<slot<T>...>>` — первый завершившийся, остальные
  отменяются и дожидаются; `struct timeout_error : std::exception`;
  `template <class T> task<T> timeout(std::chrono::milliseconds d, task<T> t)`.

- [x] **Step 1: Тесты:** `when_any` двух `sleep`-задач (10 мс и 1 ч) → индекс 0, вторая получила
  `cancelled`; `timeout(10ms, sleep(1h))` → `timeout_error` за < 1 с; `timeout(1h, value 5)` → 5;
  `when_all` с ошибкой у первого → ошибка, второй отменён; старые проверки `all` из `test_async` проходят.
- [x] **Step 2:** Падают. **Step 3:** Реализовать. **Step 4:** Зелёные.
- [x] **Step 5: Commit** `feat(core): when_all/when_any/timeout on scopes`.

### Task 8: `semaphore`, `channel<T>`

**Files:**
- Modify: `lib/src/core/sync.{cppm,cpp}`
- Test: `lib/tests/test_sync.cpp`

**Interfaces:**
- Produces: `class semaphore { explicit semaphore(std::size_t n); task<void> acquire(); void release(); }`;
  `template <class T> class channel { explicit channel(std::size_t capacity); task<void> send(T); task<std::optional<T>> recv(); void close(); }`
  — `recv` после `close` и опустошения → `nullopt`; `send` после `close` → `std::logic_error`;
  оба ожидания отменяемы. Только в пределах одного шарда.

- [x] **Step 1: Тесты:** производитель шлёт 1..1000 в канал ёмкости 4, потребитель получает по
  порядку, сумма 500500; `close` будит ждущего `recv` → `nullopt`; `send` в полный канал отменяется
  → `cancelled`; семафор на 2 пускает не более двух одновременно (счётчик максимума = 2).
- [x] **Step 2–4:** падают → реализовать → зелёные.
- [x] **Step 5: Commit** `feat(core): semaphore and bounded channel`.

### Task 9: `async_generator<T>`, `every`

**Files:**
- Create: `lib/src/core/gen.cppm` (+ `gen.cpp`, если понадобятся тела корутин)
- Test: `lib/tests/test_gen.cpp`

**Interfaces:**
- Produces: `template <class T> class async_generator { task<std::optional<T>> next(); }` —
  корутина с `co_yield` и `co_await` внутри; разрушение генератора на середине разрушает его кадр;
  `async_generator<std::size_t> every(std::chrono::milliseconds interval)` — номера тиков с 1.

- [x] **Step 1: Тесты:** генератор `1,2,3` с `sleep(1ms)` между → `next()` даёт 1,2,3,`nullopt`;
  исключение внутри генератора доходит до `next()`; `every(10min)` с ручным временем: три `advance(10min)` → тики 1,2,3; ранний выход из цикла не оставляет кадров (`live_frames`).
- [x] **Step 2–4.** **Step 5: Commit** `feat(core): async_generator and every`.

### Task 10: Аллокатор кадров — только по замеру

**Files:**
- Create: `lib/bench/bench_task.cpp`
- Modify (только если выигрыш ≥ 10 %): `lib/src/core/task.cppm`

**Interfaces:**
- Produces: цель `bench_task`: 10⁷ раз создать, выполнить и разрушить `task<int>` с одним
  `co_await` вложенной задачи; вывод — нс на задачу.

- [x] **Step 1:** Написать `bench_task`, замер в `openssl-release` (3 прогона, медиана) → «Журнал».
- [x] **Step 2:** Реализовать пул: `thread_local` списки свободных блоков по классам размера
  (кратно 64 байтам, до 1024; больше — обычный `operator new`), блок с заголовком класса размера.
- [x] **Step 3:** Замер `bench_task` и `bench_dispatch` → «Журнал».
- [x] **Step 4:** Выигрыш `bench_task` ≥ 10 % и `bench_dispatch` не хуже — оставить; иначе `git checkout -- lib/src/core/task.cppm` и записать решение в «Журнал».
- [x] **Step 5:** `ctest --preset openssl` и `openssl-asan` зелёные (пул совместим с ASan: при
  `__SANITIZE_ADDRESS__` пул отключать, чтобы ASan видел каждый кадр).
- [x] **Step 6: Commit** `perf(core): coroutine frame pool` или `bench(core): frame allocation benchmark (pool rejected, see journal)`.

### Task 11: Шарды: потоки, межшардовые очереди

**Files:**
- Create: `lib/src/core/shard.cppm`, `lib/src/core/shard.cpp`
- Test: `lib/tests/test_shard.cpp` (`cbot_test(test_shard)`)

**Interfaces:**
- Produces:
  ```cpp
  std::uint64_t mix(std::uint64_t key) noexcept;                // splitmix64
  std::size_t shard_of(std::int64_t key, std::size_t n) noexcept; // mix(key) % n
  std::size_t shard_id() noexcept;     // текущего потока; 0 вне шардов
  std::size_t shard_count() noexcept;  // 1 вне шардов
  struct shard_options { std::size_t threads = 0; bool pin = false; };  // 0 = hardware_concurrency
  class shards {
   public:
    explicit shards(shard_options o);
    ~shards();                          // stop() + join
    std::size_t size() const noexcept;
    // Шард 0 — поток, вызвавший run(); f(i) выполняется на каждом шарде i (0..N-1) в его потоке;
    // run возвращает результат шарда 0, когда все шарды завершили f.
    template <class T> T run(std::function<task<T>(std::size_t)> f);
    void stop() noexcept;               // потокобезопасно
  };
  ```
- Produces: межшардовые SPSC-кольца на каждую пару, пробуждение получателя через существующий
  `event_loop::wake_platform()` (обёртка `event_loop::wake()`), флаг «спит», чтобы не будить лишний раз.
  `pin = true` → `pthread_setaffinity_np` (Linux) / `SetThreadAffinityMask` (Windows).

- [x] **Step 1: Тесты:** `shards s({.threads = 4})`; `run` с `f(i)` возвращающим `i` → на шарде 0 — 0;
  у каждого шарда своя `shard_id()` и свой `std::this_thread::get_id()`; `shard_of` распределяет
  10⁵ последовательных id по 4 шардам с отклонением < 5 % от равного; `threads = 1` — отдельных
  потоков не создаётся (`std::this_thread::get_id()` внутри = вызывающего).
- [x] **Step 2–4.** **Step 5: Commit** `feat(core): shard runtime (threads, loops, SPSC rings)`.

### Task 12: `on_shard`, `post_to_shard`, `shard_transferable`

**Files:**
- Modify: `lib/src/core/shard.{cppm,cpp}`
- Test: `lib/tests/test_shard.cpp`

**Interfaces:**
- Produces:
  ```cpp
  template <class T> concept shard_transferable = /* рефлексия: рекурсивно по полям агрегатов,
     элементам std::vector/std::optional/std::array/std::variant/std::tuple/std::pair/std::map и т.п.;
     запрещены: указатели, ссылки, std::string_view, std::span, std::reference_wrapper,
     std::shared_ptr, std::weak_ptr, типы с аннотацией [[=cbot::shard_local]];
     разрешены: арифметика, enum, std::string, std::chrono-типы, std::unique_ptr<T> с переносимым T */;
  struct shard_local {};   // аннотация
  template <class F, class... A>
    requires std::is_empty_v<F> && (shard_transferable<std::decay_t<A>> && ...)
  auto on_shard(std::size_t n, F f, A... args) -> task<R>;   // R — результат f (или T из task<T>), обязан быть shard_transferable
  template <class F, class... A> void post_to_shard(std::size_t n, F f, A... args);
  ```
  Нарушение — `static_assert` с текстом вида `on_shard: argument type 'std::string_view' is not shard_transferable (pass an owning type)`.
  При `n == shard_id()` и при N = 1 — прямой вызов. Ответ возвращается на шард вызвавшего; если
  ждущая корутина отменена — ответ выбрасывается, кадр вызвавшего не трогается.

- [x] **Step 1: Тесты:**
  - `on_shard(2, [](int x) -> task<int> { co_return x * 2 + int(shard_id()); }, 20)` с шарда 0 → 42; после ответа `shard_id() == 0`.
  - исключение в удалённой функции → то же исключение у вызвавшего (`expect_throws<std::runtime_error>`).
  - отмена ждущего (область с `request_stop`) пока удалённая функция спит 50 мс → вызвавший получает `cancelled`, удалённая завершается, TSan/ASan молчат.
  - стресс: каждый из 4 шардов шлёт 25 000 `on_shard` случайному шарду → сумма ответов верна.
  - статические проверки: `static_assert(!shard_transferable<std::string_view>)`, `!...<int*>`, `!...<std::span<int>>`, `shard_transferable<std::vector<std::string>>`, `shard_transferable<struct_with_string_and_optional_int>`, `!...<struct_with_string_view_member>`.
- [x] **Step 2–4.** Прогнать также `openssl-tsan` для `test_shard` — 0 отчётов.
- [x] **Step 5: Commit** `feat(core): on_shard/post_to_shard with compile-time transferability check`.

### Task 13: `shared<T>`

**Files:**
- Modify: `lib/src/core/shard.cppm`
- Test: `lib/tests/test_shard.cpp`

**Interfaces:**
- Produces: `template <class T> class shared { template <class F> auto with(F&& f) -> std::invoke_result_t<F, T&>; T get() const; }`
  — `std::mutex` внутри; `F`, возвращающий `task<...>`, — `static_assert` с текстом
  `shared<T>::with: the function must be synchronous (no co_await while holding the lock)`.

- [x] **Step 1: Тест:** 4 шарда × 10⁵ `with([](int& v){ ++v; })` → 400 000; под `openssl-tsan` чисто.
- [x] **Step 2–4.** **Step 5: Commit** `feat(core): shared<T> for explicit cross-shard state`.

### Task 14: Копируемые обработчики простого API

**Files:**
- Modify: `lib/src/bot/handler.cppm` (`handler` = `std::copyable_function<task<void>(context&)>`),
  `lib/src/bot/router.{cppm,cpp}` (`middleware`, `error_handler` — `std::copyable_function`;
  глубокое копирование `router`: правила и `scope` копируются, `shared_ptr<rule>` не делятся между копиями),
  `lib/src/bot/filters.cppm` (`predicate` остаётся `std::function` — уже копируемый)
- Test: `lib/tests/test_router.cpp`

**Interfaces:**
- Produces: `router(const router&)` и `router::clone() const -> router` — независимая копия со своими
  копиями обработчиков; регистрация move-only callable — `static_assert` с текстом
  `handlers must be copyable: every shard runs its own copy (capture shared state via cbot::shared<T>)`.

- [x] **Step 1: Тесты:** лямбда с захватом `int n = 0` по значению, увеличивает и отвечает `n`;
  `router r2 = r.clone()`; `/inc` через `r` дважды → «1», «2»; через `r2` → «1» (состояния независимы);
  `static_assert(!std::is_constructible_v<cbot::handler, move_only_lambda>)`.
- [x] **Step 2–4.** **Step 5: Commit** `refactor(router): copyable handlers, router clone per shard`.

### Task 15: Шардированная память и подсказка шарда в KV

**Files:**
- Modify: `lib/src/storage/storage.cppm` (`kv_opts`), `lib/src/storage/{memory.cppm,redis.cpp,sql_store.cpp,database.cppm}`
- Modify: `lib/src/bot/context.cppm` (FSM, `chat_data`, `user_data` передают подсказку)
- Test: `lib/tests/test_storage.cpp`

**Interfaces:**
- Produces: `struct kv_opts { std::optional<std::int64_t> shard_hint; };` последним параметром
  каждого метода `kv_store` (`= {}`); провайдеры, кроме памяти, его игнорируют.
- Produces: память — один объект на процесс с разделом на каждый шард; владелец ключа —
  `shard_of(*hint)` или `shard_of(std::hash<std::string>{}(key))`; операции чужого раздела идут через
  `on_shard`. При N = 1 — прямой доступ.
- Produces: `database::get/set/remove/incr/scan` принимают `kv_opts` тем же последним параметром.

- [x] **Step 1: Тесты:** при 4 шардах `set("k", v)` с шарда 1 → `get("k")` с шарда 3 видит v; с
  подсказкой 7 операция выполняется на `shard_of(7, 4)` (проверка через тестовый хук-счётчик раздела);
  весь `kv_checks` (существующий набор) проходит на шардированной памяти при N = 4.
- [x] **Step 2–4.** **Step 5: Commit** `feat(storage): sharded memory store with shard hints`.

### Task 16: Бот на шардах: запуск, маршрутизация, сервисы шарда

**Files:**
- Modify: `lib/src/app/config.cppm` (`threads`, `pin_threads`), `lib/src/app/bot.{cppm,cpp}`,
  `lib/src/bot/dispatcher.cpp`, `lib/src/testing/fake_bot.{cppm,cpp}`, `lib/CMakeLists.txt`
  (`SHARDS` у `test_bot`, `test_dialog`, `test_router`, `test_handler`, `test_example`,
  `test_bot_api`, `test_tools`)
- Test: `lib/tests/test_bot.cpp`

**Interfaces:**
- Consumes: `shards` (11), `on_shard`/`post_to_shard` (12), `router::clone` (14), память (15).
- Produces: `config::threads` (`std::string`/число: `"auto"` или `1..256`; парсинг в `validate`),
  `config::pin_threads` (`bool`).
- Produces: `bot::run()` — `shards` из конфига; на каждом шарде: `event_loop`, `http::client`,
  `tg::api`, хранилище (сетевые/SQLite — открываются на каждом шарде, SQLite с
  `PRAGMA journal_mode=WAL` и `busy_timeout` = `sql_store::busy_timeout`; `memory` — общий объект),
  копия роутера (`clone()`), `dispatcher`, `jobs`. Шард 0 дополнительно: polling/webhook и
  маршрутизация: `post_to_shard(shard_of(key, N), ...)`, без ключа — по кругу.
- Produces: `fake_bot(fake_bot_options o = {})`, `struct fake_bot_options { std::size_t threads = env CBOT_TEST_THREADS or 1; }`;
  `text/press/feed/settle` ждут, пока все шарды не простаивают; `sent` собирается со всех шардов в
  порядке отправки.

- [x] **Step 1: Тесты** (`test_bot.cpp`, выполняются и как `test_bot_n4`):
  - 100 чатов × 20 сообщений `"/n <i>"` вперемешку; обработчик пишет `(chat, i, std::this_thread::get_id())`
    в `shared<std::vector<...>>` → у каждого чата `i` строго возрастают и поток один и тот же.
  - FSM и `ask()` в чате работают при N = 4 (существующие сценарии `test_dialog` под `_n4`).
- [x] **Step 2–4:** падают → реализовать → `ctest --preset openssl` зелёные, включая все `*_n4`.
- [x] **Step 5: Commit** `feat(bot): run on N shards, chats pinned by key`.

### Task 17: Остановка на шардах, персистентные задачи

**Files:**
- Modify: `lib/src/app/bot.cpp`, `lib/src/bot/jobs.{cppm,cpp}`
- Test: `lib/tests/test_bot.cpp`, `lib/tests/test_tools.cpp` (jobs)

**Interfaces:**
- Produces: последовательность остановки B.7: шард 0 прекращает приём → каждому шарду
  (`post_to_shard`): `disp.shutdown()`, ожидание до 10 с, отмена корневой области → закрыть
  хранилища → соединить потоки. Второй сигнал — `shards::stop()` немедленно.
- Produces: аннотация `struct shard_key {};` (в `cbot`); персистентные задачи-структуры при старте
  читает шард 0 и отправляет на `shard_of(поле с [[=cbot::shard_key]])`, без поля — шард 0.

- [x] **Step 1: Тесты:** `fake_bot` с N = 4: обработчики в `ask()`, в `sleep(1h)` и в чтении сокета;
  остановка → все получили `cancelled`/`dialog_cancelled`, `live_frames()` после разрушения бота
  равен значению до создания; персистентная задача `struct remind { [[=cbot::shard_key]] std::int64_t chat; }`
  выполняется на `shard_of(chat, 4)`.
- [x] **Step 2–4.** Прогнать `test_bot_n4` под `openssl-asan` и `openssl-tsan` — 0 отчётов.
- [x] **Step 5: Commit** `feat(bot): graceful shutdown across shards; persistent jobs follow their shard key`.

### Task 18: Повторы обновлений и лимиты Telegram

**Files:**
- Create: `lib/src/bot/dedup.cppm`
- Modify: `lib/src/tg/api_core.cppm` (+ реализация лимитера), `lib/src/app/bot.cpp` (dedup перед маршрутизацией)
- Test: `lib/tests/test_queue.cpp` (dedup), `lib/tests/test_tg_limits.cpp` (лимиты)

**Interfaces:**
- Produces: `class update_dedup { explicit update_dedup(std::size_t window = 4096); bool first_time(std::int64_t update_id); std::uint64_t dropped() const noexcept; }`.
- Produces: `rate_limits` делится на `chat_limits` (в `tg::api` шарда: ~1/с на чат, ~20/мин на группу
  — как сейчас) и `global_rate` (один на процесс, ~30/с, token bucket на `std::atomic`, CAS);
  `tg::api` получает ссылку на `global_rate`.

- [x] **Step 1: Тесты:** `first_time(5)` → true, повтор → false, после 4096 других id `5` снова true;
  `fake_bot` получает одно и то же webhook-обновление дважды → обработчик вызван один раз;
  `global_rate` при 4 шардах, каждый шлёт 100 сообщений разным чатам, с ручным временем: за
  виртуальную секунду ушло не больше 30.
- [x] **Step 2–4.** **Step 5: Commit** `feat(bot): drop repeated update ids; process-wide Telegram rate limit`.

### Task 19: Контракты на границах API

**Files:**
- Modify: `lib/src/tg/api_core.cppm`, `lib/src/bot/context.cppm`, `lib/src/tg/keyboard.cppm`,
  `lib/src/core/shard.cppm`, `lib/src/core/log.cppm` (обработчик нарушения)
- Test: `lib/tests/test_contracts.cpp`

**Interfaces:**
- Produces: `pre(...)` только там, где условие точное и не зависит от внешних данных:
  `keyboard::button(text, std::string)` (callback_data 1..64 байт), `on_shard`/`post_to_shard`
  (`n < shard_count()`), `context::db()` (хранилище открыто), `event_loop::advance` (ручное время
  включено). Длину текста сообщений контрактом **не** проверять: Telegram считает её после разбора
  разметки (`parse_mode`), и контракт срабатывал бы на валидных сообщениях.
- Produces: `void handle_contract_violation(const std::contracts::contract_violation&)` в `cbot.log`
  — пишет `log::error("contract violated: {} at {}:{}", comment, file, line)`; в `enforce` затем
  завершение (поведение компилятора).

- [x] **Step 1: Тест:** запуск самого себя подпроцессом (`std::system(argv[0] + " violate")`)
  с вызовом `keyboard{}.button("x", std::string(65, 'a'))` → код выхода ≠ 0 и в stderr
  `contract violated`; без аргумента — кнопка с 64 байтами проходит.
- [x] **Step 2–4.** **Step 5: Commit** `feat: contracts on public API boundaries`.

### Task 20: Приёмка этапа 4a

**Files:**
- Modify: `bot/config.example.json` (`"threads": "auto"`), `bot/src/main.cpp` (если нужно), этот план («Журнал»)

- [x] **Step 1:** `ctest --preset openssl` (lib) — всё зелёное, включая `*_n4`, `check_ownership`; бот: сборка и `ctest`.
- [x] **Step 2:** `openssl-asan`: всё зелёное, 0 отчётов ASan/LSan/UBSan.
- [x] **Step 3:** `openssl-tsan`: всё зелёное, 0 отчётов.
- [x] **Step 4:** `openssl-hardened`: всё зелёное.
- [x] **Step 5:** `bench_dispatch` в `openssl-release` при `threads = 1`: медиана из 3 → «Журнал»; хуже базы
  (задача 1) более чем на 5 % — остановиться и спросить пользователя.
- [ ] **Step 6:** Проверка запуска без сети: `unshare -rn bot/build/openssl/cbot <копия конфига с токеном "0:fake">`
  → разбор конфига проходит, ошибка только `resolve api.telegram.org` (так конфиг проверяется,
  ничего не отправляя). Затем ручной прогон с настоящим токеном **только с разрешения пользователя**
  (`threads: 4`): `/start`, `/signup`, кнопки, Ctrl+C — без ошибок в логе. Локальный
  `bot/config.json` пользователя в старом формате (`"storage": {"kind": ...}`) — бот с ним не
  стартует; попросить пользователя заменить на `"storage": "memory"` (файл содержит токен —
  самому не переписывать без разрешения).
- [x] **Step 7:** Обновить память проекта (`cbot-phase4-design.md`: 4a готов, план 4b — следующий шаг).
- [x] **Step 8: Commit** `chore(phase4a): acceptance`.

---

## Исправления по ревью 4a (задачи 21–27)

Ревью: `docs/superpowers/reviews/2026-11-19-cbot-phase4a-review.md` — там находки 1–7 с номерами
строк и разбором. Задачи ниже закрывают находки 1–5 и часть находки 7. Порядок важен: задача 21
делает безопасным разрушение кадров, на которое опираются задачи 22 и 25.

**Решение пользователя (2026-11-19, не переспрашивать):** `"memory"` при N > 1 сохраняет SQL — один
SQLite `:memory:` на шарде 0, остальные шарды ходят к нему через `on_shard`. KV — шардированный
`memory_kv`.

**Review Focus для 21–27:**

1. Кадр разрушен, пока его задание `offload` выполняется в пуле (`~scope`, остановка loop) —
   ожидаемо: задание не трогает освобождённую память → тест в задаче 21.
2. `shards::stop()` (второй Ctrl+C), пока обработчики работают во вложенных областях — ожидаемо:
   они получают `cancelled` и раскручиваются, а не разрушаются → тест в задаче 22.
3. Все шарды одновременно уходят в `offload` — ожидаемо: потоков пула не больше настроенного числа
   на процесс → тест в задаче 23.
4. Транзакция `db.tx` на шарде ≠ 0 при `"memory"` и N = 4 падает или отменяется посреди тела —
   ожидаемо: откат, соединение шарда 0 свободно для следующих запросов → тест в задаче 24.
5. `"memory"` при N = 1 и N = 4 — ожидаемо: одинаковое поведение KV и SQL (`test_example` в `SHARDS`)
   → задача 24.

### Task 21: `offload` дожидается задания при разрушении кадра (находка 1)

**Files:**
- Modify: `lib/src/core/loop.cppm` (`detail::offload_state`, `offload` — awaiter)
- Test: `lib/tests/test_scope.cpp`

**Interfaces:**
- Produces: `offload`/`run_blocking` гарантируют: после разрушения ожидающего кадра задание уже не
  выполняется. Деструктор awaiter'а при незавершённом задании блокирует поток loop до его конца
  (это путь остановки, не горячий путь).
- Порядок в задании пула: выполнить `f` → `loop->post(resume)` → **затем** отметить «задание
  закончено» (`std::atomic<bool> finished` + `notify_one`). Иначе деструктор вернётся раньше `post`,
  и loop может быть уничтожен посреди `post`.

- [x] **Step 1: Тест** `offload_waits_for_job_on_frame_destruction`: в `event_loop` — `scope s(errors::log)`;
  `s.spawn` корутины, которая делает `co_await run_blocking([&] { started = true; sleep_for(100ms); local.size(); done = true; })`
  (`local` — `std::string` кадра); `loop.run(sleep(20ms))`; выйти из блока `scope` →
  `expect(done, "the job finished before ~scope returned")`.
- [x] **Step 2:** `openssl`: тест падает (`done == false`).
- [x] **Step 3:** Реализовать.
- [x] **Step 4:** `openssl` — всё зелёное; `openssl-asan` — `test_scope` без отчётов.
- [x] **Step 5: Commit** `fix(core): offload waits for its job when the waiting frame is destroyed`.

### Task 22: Вложенные области отменяются вместе с корнем loop (находка 4)

**Files:**
- Modify: `lib/src/core/scope.{cppm,cpp}`, `lib/src/app/bot.cpp` (`serve`), `lib/src/testing/fake_bot.cpp` (если нужен жёсткий стоп)
- Test: `lib/tests/test_scope.cpp`, `lib/tests/test_shard.cpp`

**Interfaces:**
- Produces: `scope` при первом `spawn` на loop связывается со стоп-токеном `event_loop::current().root()`
  (`std::stop_callback` → `request_stop()`). Если loop сменился (второй `bot.run()`), связь
  переустанавливается. Связь — по `spawn`, а не в конструкторе: `bot::jobs` создаётся до loop.
- Produces: `~scope` предупреждает «destroyed with running tasks» только если остановку никто не
  запрашивал. После `request_stop()` разрушение детей — штатный путь.
- Produces: `bot::serve` при отмене тела (второй Ctrl+C, сбой шарда) всё равно закрывает
  диспетчер (`close(0ms)`) и планировщик (`close()`) до разрушения хранилища. `dispatcher`/`jobs_t`
  объявить `std::optional` в начале тела; `try` → запомнить исключение → закрыть → перебросить
  (`co_await` в `catch` запрещён).

- [x] **Step 1: Тесты:**
  - `test_scope` `scope_follows_loop_root`: `scope s;` → `s.spawn(sleep_catching(1h, seen))`;
    `loop.run(...)`, внутри после `sleep(1ms)` → `loop.root().request_stop()` и `co_await s.join()` →
    `seen == true`, `s.active() == 0`.
  - `test_shard` `stop_cancels_member_scopes`: 4 шарда; тело каждого создаёт `scope` и спавнит в неё
    `sleep_catching(1h, seen[i])`; с шарда 0 через 10 мс `shards::current()->stop()`; тело ждёт
    `join()` → `run` возвращается, все `seen[i]` (атомарные) истинны.
- [x] **Step 2:** Тесты падают.
- [x] **Step 3:** Реализовать `scope` и `bot::serve`.
- [x] **Step 4:** `openssl` — всё зелёное; `openssl-tsan` — `test_scope`, `test_shard`, `test_bot*` без отчётов.
- [x] **Step 5: Commit** `fix(core): nested scopes follow the loop's root cancellation; bot closes handlers on a hard stop`.

### Task 23: Один пул `offload` на процесс шардов (находка 3, спека B.4)

**Files:**
- Modify: `lib/src/core/loop.{cppm,cpp}`, `lib/src/core/shard.{cppm,cpp}`, `lib/src/app/config.{cppm,cpp}`, `lib/src/app/bot.cpp`, `bot/config.example.json`
- Test: `lib/tests/test_shard.cpp`, `lib/tests/test_config.cpp`

**Interfaces:**
- Produces (`cbot.core.loop`):
  ```cpp
  class blocking_pool {
   public:
    explicit blocking_pool(std::size_t threads);  // 0 = max(2, hardware_concurrency)
    ~blocking_pool();                             // joins; queued jobs still run
    void submit(std::move_only_function<void()> job);
    std::size_t size() const noexcept;
  };
  void event_loop::use_pool(blocking_pool* p);    // before the first offload; nullptr = own lazy pool
  ```
  `submit_blocking` идёт в `use_pool`, если задан, иначе в собственный ленивый пул (как сейчас, для
  loop вне шардов).
- Produces: `shard_options::blocking_threads` (`0` = авто). `shards::run_all` создаёт один
  `blocking_pool` до потоков шардов, `shard_main` вызывает `loop->use_pool(&pool)`, пул
  разрушается после соединения всех потоков (все loop уже разрушены, задание 21 гарантирует, что
  заданий их кадров нет).
- Produces: `config::blocking_threads` (`int`, `0` = авто, проверка `0..1024` в `validate`) →
  `shard_options`. В `bot/config.example.json` — `"blocking_threads": 0`.

- [x] **Step 1: Тесты:**
  - `test_shard` `one_blocking_pool`: `shards({.threads = 4, .blocking_threads = 2})`; каждый шард
    делает 8 `offload` по 5 мс и пишет `std::this_thread::get_id()` в `shared<std::set<std::thread::id>>`
    → размер множества ≤ 2.
  - `test_config`: `"blocking_threads": -1` → ошибка с именем поля; по умолчанию `0`.
- [x] **Step 2:** Тесты падают / не компилируются.
- [x] **Step 3:** Реализовать.
- [x] **Step 4:** `openssl` — всё зелёное; `openssl-tsan` `test_shard` — без отчётов.
- [x] **Step 5: Commit** `feat(core): one blocking pool shared by all shards`.

### Task 24: `"memory"` — одинаково при любом N: KV в памяти, SQL на шарде 0 (находка 2)

**Files:**
- Modify: `lib/src/storage/sql_store.{cppm,cpp}` (транзакция по шагам), `lib/src/storage/open.{cppm,cpp}`, `lib/src/app/bot.cpp`, `lib/src/testing/fake_bot.cpp`, `lib/src/app/config.cpp` (`sqlite::memory:` при N > 1 — остаётся ошибкой), `lib/CMakeLists.txt` (`test_example` → `SHARDS`)
- Create: `lib/src/storage/shard_sql.{cppm,cpp}` (модуль `cbot.storage.shard_sql`)
- Test: `lib/tests/test_storage.cpp`, `lib/tests/test_database.cpp`

**Interfaces:**
- Produces: `"memory"` при **любом** N = `database(make_memory_kv(), sql)`, где `sql` — SQLite
  `:memory:` (если SQLite собран; иначе только KV, как сейчас). При N = 1 поведение меняется только
  в одном: KV больше не лежит в таблице SQLite, поэтому KV внутри `db.tx` не откатывается вместе с
  SQL (так же, как при N > 1). Записать в комментарий `open_storage` и в «Журнал».
- Produces (`cbot.storage.sql_store`): транзакция по шагам для удалённых шардов:
  ```cpp
  task<std::uint64_t> begin_tx();                 // acquires the lease, BEGIN; the lease is kept in tx_
  task<sql_result> tx_query(std::uint64_t id, std::string sql, std::vector<sql_value> params);
  task<void> end_tx(std::uint64_t id, bool commit);  // COMMIT/ROLLBACK, releases the lease; unknown id: no-op
  ```
- Produces (`cbot.storage.shard_sql`): `std::shared_ptr<sql_database> shard0_sql(std::shared_ptr<sql_store> s)`
  — на шарде 0 вызывает `s` напрямую, на остальных — `on_shard(0, ...)` с адресом хранилища числом
  (как `memory_kv`). `transaction(body)`: `begin_tx` → тело с видом, чей `query` идёт в `tx_query` →
  `end_tx(id, true)`; при исключении или отмене тела — откат через `post_to_shard(0, ...)` (не
  отменяемый: иначе отменённый шард оставит аренду занятой навсегда). Вид транзакции — не `kv_store`
  (KV в `db.tx` идёт в `memory_kv`).
- `bot::serve`: шард 0 открывает `"memory"` один раз (`p.memory` → `database`), остальные шарды
  получают `database(тот же memory_kv, shard0_sql(тот же sql_store))`.

- [x] **Step 1: Тесты** (`test_storage`, `shards({.threads = 4})`, хранилище создано на шарде 0):
  - с шарда 2: `query("CREATE TABLE t(x)")`, `insert`, `SELECT` с шарда 3 видит строку;
  - с шарда 1: `transaction` с `INSERT` и `throw` → строки нет; следующий `query` с шарда 0 не ждёт
    (`busy_timeout` не сработал, время < 1 с);
  - с шарда 1: тело транзакции отменено (`scope.request_stop()` во время `sleep(1h)` в теле) →
    следующий `query` с шарда 0 выполняется;
  - `test_database`: `open_storage("memory")` — `has_sql()` и KV работают (как сейчас).
- [x] **Step 2:** Тесты падают / не компилируются.
- [x] **Step 3:** Реализовать; `test_example` добавить в `SHARDS`.
- [x] **Step 4:** `openssl` — всё зелёное, включая `test_example_n4`; `openssl-tsan` — `test_storage`, `test_example_n4` без отчётов.
- [x] **Step 5: Commit** `feat(storage): "memory" keeps SQL on every shard count (SQLite on shard 0)`.

### Task 25: Пропущенные шаги плана (находка 5)

**Files:**
- Modify: `lib/src/storage/sql_store.{cppm,cpp}`, `lib/src/storage/sqlite.cpp`, `lib/src/app/bot.cpp`, `lib/src/testing/fake_bot.cpp`
- Test: `lib/tests/test_storage.cpp`, `lib/tests/test_bot.cpp`

**Interfaces:**
- Produces: фоновая очистка `sql_store` — в собственной `scope purge_` (член, объявлен после
  `backend_`, чтобы разрушаться раньше); без `weak_from_this`/`enable_shared_from_this`;
  деструктор: `purge_.request_stop()` (кадр разрушается членом, задача 21 делает это безопасным).
  Очистку запускает только хранилище, открытое на шарде 0 (`shard_id() == 0`): иначе N циклов
  делают `DELETE` по одному файлу.
- Produces: SQLite `PRAGMA busy_timeout` = значение `sql_store::busy_timeout` по умолчанию (30 000 мс),
  одна константа на оба места.
- Produces: повторы `update_id` в логе: `log::debug("dropped repeated update {}", id)` на каждый и
  `log::info("dropped {} repeated update(s)", n)` при остановке, если `n > 0` (бот и `fake_bot`).

- [x] **Step 1: Тесты:** `test_storage` — SQLite-хранилище, разрушенное, пока цикл очистки спит, не
  оставляет кадров (`live_frames()` до и после равны); `test_bot` — после повтора webhook-обновления
  `fake_bot` сообщает `dropped_updates() == 1` (новый метод только для тестов).
- [x] **Step 2:** Падают. **Step 3:** Реализовать. **Step 4:** `openssl` зелёный, `openssl-asan` `test_storage` чисто.
- [x] **Step 5: Commit** `fix: sql_store purge in its own scope on shard 0; SQLite busy_timeout; log dropped updates`.

### Task 26: Мелочи из находки 7

**Files:**
- Modify: `lib/src/core/linux/loop_epoll.cpp:1` (удалить устаревший комментарий), `lib/src/core/loop.cppm` (`mutable std::mutex posted_mtx_`, убрать `const_cast` в `busy()`), `bot/src/handlers/remind.cpp` (`[[=cbot::shard_key{}]]` на `reminder::chat`)
- Measure-only: `detail::task_set` на интрузивном списке вместо `std::unordered_set<void*>`

- [x] **Step 1:** Правки выше; сборка `openssl` lib и bot, тесты зелёные.
- [x] **Step 2:** Интрузивный список в `task_set` (узел в promise ребёнка `child`): `bench_dispatch 16000`
  в `openssl-release`, 5 прогонов до и после, медиана → «Журнал». Оставить, только если медиана лучше
  на ≥ 5 % по всем видам; иначе откатить файл (разброс прогонов ~30 %, см. ревью).
- [x] **Step 3: Commit** `chore: review nits (stale comment, mutable mutex, demo shard_key)` (+ `perf(core): ...`, если список оставлен).

### Task 27: Повторная приёмка H.6

- [x] **Step 1:** `openssl` (lib + bot), `openssl-asan`, `openssl-tsan`, `openssl-hardened` — всё зелёное, 0 отчётов (`grep -c 'ERROR: \(Address\|Leak\)Sanitizer\|WARNING: ThreadSanitizer'` = 0).
- [x] **Step 2:** `bench_dispatch 16000`, `openssl-release`, 5 прогонов, медиана → «Журнал»; не хуже
  базы фазы 3 (задача 1).
- [x] **Step 3:** Без сети: `unshare -rn bot/build/openssl/cbot <копия config.example.json с токеном "0:fake" и "storage": "memory">` →
  ошибка только `resolve api.telegram.org`, выход < 1 с.
- [x] **Step 4:** Обновить ревью (статус находок), память проекта (`cbot-phase4-design.md`), «Журнал».
- [x] **Step 5: Commit** `chore(phase4a): review fixes accepted`.

---

## После этапа 4a: следующие планы

Планы 4b–4e пишутся навыком superpowers:writing-plans по спеке **после** приёмки 4a — по реальным
интерфейсам `cbot.core`/шардов, с тем же разделом «Для нового исполнителя» и журналом:

| План | Части спеки | Файл |
|---|---|---|
| 4b | D (кнопки), C (модули, C.8 подключение), H.4 (фаззинг), I.1, I.2, I.4, I.5 | `docs/superpowers/plans/YYYY-MM-DD-cbot-phase4b-modules-buttons.md` |
| 4c | E (хранилища, MySQL/MariaDB, Redis-конвейер), I.3, I.8 | `...-phase4c-storage.md` |
| 4d | F (менеджеры) | `...-phase4d-managers.md` |
| 4e | G (сервисы) | `...-phase4e-services.md` |

Для 4c понадобятся пакеты `mariadb` и `valkey`/`redis` (ставит пользователь), для долгого фаззинга
в 4b — `aflplusplus` (необязательно).

## Журнал

(даты, числа замеров, отклонения от плана и почему)

- 2026-11-19, задача 1. **База фазы 3** (`openssl-release`, `bench_dispatch 16000`, медиана из 3,
  нс/обновление): команда 174 428, кнопка 179 236, состояние 190 339, текст 199 772.
- 2026-11-19, задача 1. Найдены две ошибки производительности фазы 3 (исправляются в задачах 5–6):
  - **D1** — `sql_store::acquire`: освобождение аренды делает `free_.set()`, будит всех ждущих
    (~1000 при пачке), каждый перепроверяет `busy_` и снова ждёт с новым таймером → O(N²)
    возобновлений; это и есть ~170–200 мкс на обновление.
  - **D2** — `event_loop::cancel_timer` только помечает id; отменённый таймер лежит в куче до срока.
    `event::wait(busy_timeout = 30 s)` на каждое ожидание аренды → через ~30 с нагрузки разом
    «срабатывают» миллионы мёртвых таймеров, loop стоит > 10 с (`fake_bot: handlers still running
    after 10 s` при `bench_dispatch 64000`).
- 2026-11-19, задача 1. Все сборки cbot перенесены на `/mnt/pmb/cbot-build` (на `/` кончилось место
  во время сборки бота): `lib/build/openssl`, `bot/build/openssl` — символические ссылки туда.
- 2026-11-19, задача 1. `openssl-asan` (с `-Werror`, 0 предупреждений): 15 из 30 тестов падают, все —
  отчёты LeakSanitizer класса H.1; переполнения стека в `test_async` больше нет (`CBOT_TEST_DEEP=2000`,
  30/30 проверок), он падает только на утечке — как и прочие, чинится в задачах 5–6.
- 2026-11-19, задача 1. Предупреждения: включены по H.3, `-Wmissing-field-initializers` отключён
  (466 срабатываний в 54 местах — назначенные инициализаторы); `-Wshadow` заглушён прагмой в
  `update_info.cppm::inspect` (ложное срабатывание GCC 16 на `template for` в нешаблонной функции);
  `SSL_set1_host` (устарел в OpenSSL 4.0) → `SSL_set1_dnsname`. `-Wnull-dereference` даёт
  предупреждения из `stl_deque.h` только при `-O2` (release, без `-Werror`).
- 2026-11-19, задача 5. Сборка `openssl-asan` падала на `cbot.tg.api:sent_message: error: not
  Encapsulated Lazy Records of Named Declarations` — испорченный BMI партиции после прерванной
  сборки; удаление `.gcm`/`.o` этой партиции и пересборка лечат. Не путать с ошибкой кода.
- 2026-11-19, задача 5. После областей и разбора кадров в `~event_loop`: `openssl-asan` — 33/33
  тестов, 0 отчётов ASan/LSan/UBSan (в задаче 1 падали 15 из 30 на утечках). Шаг 1 задачи 6 сделан
  этим прогоном; D1 и `bench_dispatch 250000` остаются в задаче 6.
- 2026-11-19, задача 6. D1: аренда соединения `sql_store` — `async_mutex::lock_for` (FIFO, будит одного);
  1000 одновременных `kv.get` на SQLite `:memory:` — было 500 502 возобновлений из очереди loop,
  стало < 5000 (тест в `test_storage.cpp`).
- 2026-11-19, задача 6. `bench_dispatch` (`openssl-release`, нс/обновление). 16000, медиана из 3:
  команда 58 851, кнопка 52 041, состояние 47 405, текст 46 673 (база фазы 3: 174 428 / 179 236 /
  190 339 / 199 772 — в 3,0–4,3 раза быстрее). 250 000 на вид (10⁶ всего) — проходит за 47 с:
  46 068 / 47 539 / 44 990 / 44 596.
- 2026-11-19, задача 6. Шаг 2 («по каждому отчёту LSan») — отчётов нет после задачи 5, поэтому
  `sql_store` (фоновая очистка на `weak_from_this`), accept-цикл сервера и `fake_bot` не
  переделывались: их кадры теперь разрушает корневая область loop.
- 2026-11-19, задача 7. Лямбда-корутины в интерфейсе модуля (`co_await scope::run([&](scope&) -> task<> {...})`
  внутри шаблона `when_all`) дают GCC 16 «Bad file data» у всех импортёров `cbot.core.scope`; именованные
  шаблонные корутины (`detail::fill`, `detail::race`) работают. `when_all`/`when_any` поэтому пишут
  `scope s; s.spawn(...); co_await s.join();` — `join()` сам передаёт отмену вызывающего детям.
- 2026-11-19, задача 10. **Пул кадров отвергнут.** `bench_task` (`openssl-release`, 10⁷, медиана из 3):
  без пула 41,3 нс/задачу, с пулом (`thread_local` списки по 64 байта до 1024) 30,6 (−26 %). Но
  `bench_dispatch 16000` с пулом: команда 231 451, кнопка 236 445, состояние 85 691, текст 46 681 —
  в 4 раза хуже (без пула 57 982 / 50 047 / 45 954 / 45 292). Причина замерена: системное время
  0,55 → 2,96 с, minor page faults 0,25 → 1,73 млн; с `GLIBC_TUNABLES=glibc.malloc.trim_threshold=…:
  glibc.malloc.mmap_threshold=32M` пул снова быстрый (53 469 нс) — пул, удерживая мелкие блоки в
  куче glibc, ломает её trim/mmap-эвристику, и память для больших объектов (`tg::update`) многократно
  отдаётся ядру и берётся снова. Выигрыш пула ≈10 нс на кадр при ≈50 мкс на обновление — < 0,1 %;
  оставлен только `bench_task`. Вернуться, если кадры станут заметны в профиле: пул на собственных
  slab-страницах (не вперемешку с кучей glibc).
- 2026-11-19, задача 11. `std::atomic_thread_fence` под `-fsanitize=thread` у GCC 16 — предупреждение
  `-Wtsan` (с `-Werror` — ошибка). Протокол «будить, только если спит» поэтому без барьеров: запись
  `written` в SPSC-очереди, загрузки в `has_jobs`, запись и чтение `sleeping_` — все `seq_cst`
  (Деккер в модели C++). `test_shard`: по 30 прогонов в `openssl`, `openssl-tsan`, `openssl-asan` —
  0 сбоев, 0 отчётов; 200 прогонов `openssl` без зависаний.
- 2026-11-19, задача 11. Пул `offload` пока у каждого loop свой (ленивый); спека B.4 требует один
  общий — сделать в задаче 16 (общий пул должен ждать незавершённые задания loop перед его разрушением).
- 2026-11-19, задача 12. `^^std::span` и т. п. внутри модуля с `import std` не компилируется («`^^` cannot
  be applied to a using-declaration»: модуль `std` реэкспортирует имена using-объявлениями) — шаблон
  берётся как `template_of(dealias(^^std::span<int>))`. `test_shard`: 4 шарда × 25 000 `on_shard`
  (10⁵ вызовов туда-обратно) — 0,24 с; по 20 прогонов `openssl`, `openssl-tsan`, `openssl-asan` —
  0 сбоев, 0 отчётов.
- 2026-11-19, задача 15. `memory_kv` с корутинами (шаблон `run_at` с лямбдой внутри) в интерфейсе
  модуля — снова GCC 16 «Bad file data» у импортёров; реализация перенесена в `storage/memory.cpp`,
  в интерфейсе — `make_memory_kv` и тестовый `memory_partition_ops`. `test_storage` и `test_shard`
  по 5 прогонов в `openssl-tsan` и `openssl-asan` — 0 отчётов.
- 2026-11-19, задача 16. Бот на шардах: шард 0 открывает хранилище, миграции, задачи, getMe, меню
  команд, затем даёт остальным «старт», ждёт, пока у каждого будет диспетчер, и только потом берёт
  обновления. Без сети (`unshare -rn`, 4 шарда, фиктивный токен) — выход с кодом 1 за 0 с, без
  зависания. `memory` при N > 1 — только KV (шардированная `memory_kv`), SQL — нет (у SQLite
  `:memory:` одно соединение, аренда — однопоточный `async_mutex`); `sqlite::memory:` при N > 1 —
  ошибка конфига. `test_example` (SQL) и `test_tools` (ручное время, свои `jobs_t`) — без `SHARDS`.
- 2026-11-19, задача 16. Найдена и исправлена гонка: копии `antiflood` в роутерах шардов делили
  `shared_ptr<state>`; теперь раздел на шард. Тест в `test_bot` (N = 4, TSan): до исправления — 47
  отчётов, после — 0. `test_dialog` при N = 4 под TSan: гонка была в самом тесте (`int alive`) —
  счётчики теста атомарные.
- 2026-11-19, задача 17. Задачи обработчиков и планировщика теперь в собственных `scope` (очередь
  диспетчера, `jobs_t`); `dispatcher::close(grace)` и `jobs_t::close()` отменяют и дожидаются их
  в теле шарда до разрушения хранилища (иначе задача, проснувшаяся после `offload`, трогала бы
  закрытую базу). `cancelled` больше не попадает в `on_error`/лог как ошибка обработчика.
  `test_bot`, `test_dialog`, `test_router`, `test_handler`, `test_bot_api` при N = 1 и 4 и
  `test_tools` — по 3 прогона в `openssl-tsan` и `openssl-asan`, 0 отчётов.
- 2026-11-19, задача 18. Общий лимит — `global_rate`: прежний «следующий свободный слот» (34 мс),
  но в `std::atomic` с CAS, один на процесс (`global_rate::process()`); лимиты на чат остаются в
  `api` шарда. Тест «4 шарда × 100 сообщений, ≤ 30 за секунду» — на самом `global_rate` из 4 потоков
  с явным временем (у loop каждого шарда свои ручные часы, синхронно их не продвинуть). Приём
  обновлений (polling/webhook) на шарде 0 — в своей `scope`, её дожидаются до закрытия диспетчеров.
- 2026-11-19, задача 19. Обработчик `handle_contract_violation` объявлен в интерфейсе `cbot.log` в
  блоке `extern "C++"` (глобальный модуль) — заменяет стандартный во всех программах с cbot (объект
  `cbot.log` линкуется всегда). `pre` на корутине-шаблоне `on_shard` GCC 16 принимает.
- 2026-11-19, задача 20 (приёмка). lib: `openssl` 42/42 (включая `*_n4`), `check_ownership` чистый;
  `openssl-asan` 42/42 — 0 отчётов ASan/LSan/UBSan; `openssl-tsan` 42/42 — 0 отчётов; `openssl-hardened`
  42/42; бот: сборка и `ctest` 1/1. `bench_dispatch 16000` (`openssl-release`, один шард, медиана из 3):
  команда 68 530, кнопка 62 474, состояние 55 560, текст 59 183 нс — в 2,5–3,6 раза быстрее базы
  фазы 3 (критерий выполнен), но на 15–25 % медленнее замера задачи 6 (58 851 / 52 041 / 47 405 /
  46 673): цена областей задач и маршрутизации по шардам, часть — шум (замер сразу после сборок);
  разобрать профилем в 4b, если важно. Без сети (`unshare -rn`, копия `config.example.json` с токеном
  `0:fake`) — конфиг разобран, ошибка только `resolve api.telegram.org`.
- 2026-11-19, задача 20. Шаг 6 не закрыт: ручной прогон с настоящим токеном — только с разрешения
  пользователя; его `bot/config.json` в старом формате (`"storage"` — объект, ключ `tls`) — бот с ним
  не стартует, пользователь заменяет сам (в файле токен).
- 2026-11-19, задача 20. Не сделано и перенесено: общий пул `offload` (спека B.4) — у каждого шарда
  свой ленивый пул; разрешения `shard_transferable` для `shared_ptr<const T>` и `[[=cbot::shard_safe]]`
  — пользователь решит позже.
- 2026-11-20, задачи 21–25 (исправления по ревью 4a). 21: `offload` ждёт задание при разрушении кадра
  (ASan-подтверждённый UAF). 22: вместо «связи при `spawn`» — реестр `task_set` в loop
  (`cancel_all`, `live_tasks`); `~event_loop` разрушает остатки областей, пока сам жив (раньше
  `bot::jobs`, переживший loop, падал в `terminate`). 23: один `blocking_pool` на `shards`
  (`blocking_threads`); тест без `use_pool` видел 32 потока на 4 шарда. 24: `"memory"` при любом N —
  `memory_kv` + SQLite `:memory:`, при N > 1 SQL через `storage::shard_view` на шард 0; транзакция по
  шагам (`begin_tx/tx_query/end_tx`) с «надгробием» для отката, обогнавшего `BEGIN`. 25: очистка
  `sql_store` в своей `scope` и только на шарде 0; `PRAGMA busy_timeout` = 30 с; повторы в логе.
- 2026-11-20, задача 26. Интрузивный список в `task_set` вместо `unordered_set` — **отвергнут**.
  `bench_dispatch 16000`, `openssl-release`, 5 прогонов, медианы нс/обновление
  (команда / кнопка / состояние / текст): до 47 967 / 42 961 / 35 961 / 35 393, после 49 344 / 39 438 /
  34 604 / 34 873 — команда хуже на 3 %, остальные лучше на 1–8 %; правило «≥ 5 % по всем видам» не
  выполнено. Замечание: вчерашние числа ревью (72 / 62 / 58 / 55) были сняты сразу после сборок —
  на спокойной машине база ~48 / 43 / 36 / 35 мкс.
- 2026-11-20, задача 27 (повторная приёмка H.6). lib: `openssl`, `openssl-asan`, `openssl-tsan`,
  `openssl-hardened` — по 43/43 (добавился `test_example_n4`), 0 отчётов санитайзеров; бот: сборка и
  `ctest` 1/1. `bench_dispatch 16000`, `openssl-release`, 5 прогонов, медианы: команда 51 759, кнопка
  44 279, состояние 37 658, текст 36 663 нс — в 3,4–5,4 раза быстрее базы фазы 3. Без сети
  (`unshare -rn`, `"storage": "memory"`, 4 шарда, токен `0:fake`): единственная ошибка
  `resolve api.telegram.org`, выход 1 за 0,15 с.
