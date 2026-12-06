---
description: "Фаза 3: простой внешний API (router, лямбды, фильтры, `cbot::app`); удалён в 5a."
status: done
---

# cbot phase 3 — простой внешний API: план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task, inline in one session (the user forbids subagents: do NOT use subagent-driven-development or dispatch agents). Steps use checkbox (`- [ ]`) syntax for tracking. **Read «Для нового исполнителя» below before Task 1.**

**Goal:** бот из нескольких строк (`bot b(load_config()); b.command(...); return b.run();`) с диалогами-корутинами, единым `db` для KV и SQL и возможностями уровня aiogram.

**Architecture:** нижние слои (net/tls/http/json/tg) остаются; над ними появляются `database` (KV+SQL), переписанный `router` с единым типом фильтра и адаптером сигнатур, `dispatcher` с сессиями (на них стоит `ask`), класс `bot`, который владеет всем и запускает цикл. Старый внешний API удаляется, а не помечается устаревшим.

**Tech Stack:** C++26 (GCC 16.1, `-freflection`, модули, корутины), CMake 4 + Ninja, yyjson, SQLite, libpq, собственный тестовый модуль `cbot.testing`.

**Spec:** `docs/superpowers/specs/2026-11-16-cbot-simple-api-design.md` (номера A/D/F/R/T ниже — из неё).

## Для нового исполнителя (читать первым)

Этот раздел — всё, что знала сессия, написавшая план, и чего нет в коде. Сама спека обязательна к
прочтению целиком до первой задачи: план на неё опирается и её не повторяет.

### Состояние на момент передачи

- Ветка `feat/phase2`, последний коммит `9269e2c`. Код библиотеки и демо-бота **не менялся**.
- Не закоммичены: спека, этот план, `lib/tools/compile_probe.sh`, `lib/tools/probes/*.cppm`.
- **Первое действие:** `git switch -c feat/phase3` от `feat/phase2`, затем коммит этих файлов:
  `docs: phase 3 spec, plan and compile-time probes`.
- Файл `2026-11-16-124809-local-command-caveatthe-command-below-was-run-d.txt` в корне — чужой,
  не коммитить и не удалять без вопроса пользователю.
- `bot/config.json` содержит настоящий токен бота (в `.gitignore`): не печатать, не коммитить.

### Что решил пользователь (не переспрашивать)

- Все 14 пунктов раздела «Решения» спеки **подтверждены пользователем 2026-11-16**, включая: обратной
  совместимости нет; `ask`-диалоги живут в памяти; любая зарегистрированная команда прерывает
  диалог; обработчики сообщений не видят правки и посты каналов; приоритет «ask → состояние →
  команды → остальное»; вердикты части 5 (только `db.insert`, без пула, сохраняемые одноразовые jobs).
- Исполнение — в одной сессии, без субагентов. Установка любых пакетов разрешена заранее.
- Пользователь пишет по-русски; отчёты — по-русски, код и комментарии в коде — по-английски.

### Когда остановиться и спросить пользователя

Только в этих случаях (во всех остальных — принять решение, записать его в журнал и идти дальше):
1. Приёмка задачи 3 не достигнута после всех её шагов.
2. Нужно удалить или перезаписать файл, которого нет в плане (в т.ч. файл из корня, см. выше).
3. Требование спеки невыполнимо на этом компиляторе (ICE, отсутствующая возможность) и обход
   меняет внешний API из части 3 спеки.
4. Ручная проверка с настоящим токеном (задача 15) — запуск бота делает пользователь либо даёт
   явное разрешение.

### Окружение

- Windows 11; инструменты из MSYS2 UCRT64: `C:\msys64\ucrt64\bin` (`g++` 16.1.0, `cmake` 4.x,
  `ninja`, `ctest`, `initdb`/`pg_ctl` для теста PostgreSQL). Python 3.14 — для генератора.
- Команды плана рассчитаны на POSIX-оболочку (Git Bash). В PowerShell 5.1 нет `&&` — использовать `;`.
- Каталоги сборки уже существуют и сконфигурированы: `lib/build/schannel`, `bot/build/schannel`.
  Если их нет: `cmake --preset schannel` в `lib/` и в `bot/`.
- Библиотека: `cd lib && cmake --build --preset schannel && ctest --preset schannel`.
  Демо-бот (собирает библиотеку ещё раз как подпроект): то же в `bot/`.
- Тесты с метками `network` (нужен интернет) и `postgres` (поднимает временный кластер на порту
  54329) входят в общий прогон. Если они падают по причине окружения — записать в журнал и
  исключить: `ctest --preset schannel -LE "network|postgres"`; чинить код из-за них не нужно.
- **Одно дерево сборки** (с задачи 2): `bot/build/schannel`, сконфигурированное с
  `-DCBOT_BUILD_TESTS=ON`, собирает библиотеку, её тесты и бота: `cmake --build --preset schannel -j4` и
  `ctest --test-dir build/schannel` из `bot/`. `-j4` обязательно: при параллелизме по умолчанию
  `cc1plus` на этой машине (14 ГБ) падает с `out of memory`. `lib/build` больше не используется.
- **Сборка медленная** (спека 1.7): до задачи 3 один модуль с обработчиками или тест, создающий
  `tg::message`, компилируется 1.5–3.5 минуты, полная пересборка — десятки минут. Запускать
  сборку с таймаутом 10 минут или в фоне; не считать долгую компиляцию зависанием.
- Linux/WSL на машине нет. Пункт приёмки «Linux» в задаче 18 закрывается записью «не проверено»
  в отчёте пользователю — не ставить WSL ради этого.
- SQLite в сборке — 3.53 (`RETURNING` и `ON CONFLICT` доступны).

### Карта кода (модуль → файл)

| Модуль | Файл | Что там |
|---|---|---|
| `cbot.net`, `cbot.net.task`, `cbot.net.socket` | `lib/src/net/loop.cppm/.cpp`, `task.cppm`, `socket.cppm`, `win/`, `linux/` | event loop, `task<T>`, `spawn`, `sleep`, `run_blocking`, `async_mutex` |
| `cbot.json` | `lib/src/json/json.cppm` | struct ⇄ JSON на рефлексии; вся рефлексия проекта сейчас здесь |
| `cbot.tg.types`, `cbot.tg.methods` | `lib/src/tg/gen/*.cppm` | **сгенерировано** `lib/tools/gen_botapi.py` — руками не править: менять генератор и перегенерировать (как запускать — в шапке скрипта) |
| `cbot.tg.api` (партиции `:core`, `:keyboard`, `:sent_message`) | `lib/src/tg/api.cppm`, `api_core.cppm`, `keyboard.cppm`, `sent_message.cppm`, `api.cpp` | клиент Bot API, лимитер, клавиатуры |
| `cbot.tg.updates` | `lib/src/tg/updates.cppm/.cpp` | polling и webhook |
| `cbot.bot.context/router/queue/tools` | `lib/src/bot/*` | контекст, FSM, роутер, per-chat очередь, jobs/фильтры/i18n/antiflood |
| `cbot.storage`, `.memory`, `.sqlite`, `.postgres`, `.redis` | `lib/src/storage/*` | интерфейсы и адаптеры |
| `cbot.prelude` | `lib/src/prelude.cppm` | текущий зонтичный импорт (удаляется в задаче 15) |
| `cbot.testing`, `cbot.testing.tg` | `lib/tests/testing.cppm`, `tg_fake.cppm` | тестовые помощники |
| `cbot.app.*` | `bot/src/**` | демо-бот: конфиг, обработчики, `main.cpp` |

Список целей и файлов — `lib/CMakeLists.txt`: `cbot_add(cbot_lib MODULES … SOURCES …)`,
`cbot_add(… WHEN sqlite …)` для условных частей, `cbot_test(test_x [WHEN tag] [LABELS l] [LIBS t])`
→ `lib/tests/test_x.cpp`. Интерфейс модуля — `.cppm` (`export module x;`), реализация — `.cpp`
(`module x;`).

### Как писать тесты

Собственный минимальный фреймворк (`import cbot.testing;`): `expect(bool, "what")`,
`expect_throws<E>([&]{…}, "what")`, в конце `main` — `return finish();`. Один файл — один `main`.
Асинхронный код запускается так: `net::event_loop loop; auto r = loop.run(some_task());`
(один loop на поток; `spawn`/`sleep` работают только внутри `loop.run`).
Bot API подделывается транспортом: `testing::fake_transport ft; tg::api api("T", ft.make());` —
ответы кладутся в `ft.replies` полным конвертом
`R"({"ok":true,"result":{"message_id":2,"date":1,"chat":{"id":5,"type":"private"}}})"`,
отправленное читается из `ft.requests` (поля `http::request` — см. `lib/src/http/message.cppm`).
Образец целиком — `lib/tests/test_router.cpp`.
Тест «это не должно компилироваться» автоматизировать не нужно: строка-комментарий в тесте с
пометкой `checked manually`, как уже сделано для `command_name`.

### Стиль и соглашения

- `snake_case` для всего; ширина строки 120; файла `.clang-format` нет — повторять стиль соседнего кода.
- Комментарий — одна строка и только «почему». Упрощение: `// shortcut: <предел>, <когда улучшать>`.
- Ошибки — исключения из `cbot.error` (`cbot::error`, `storage_error`, `config_error`, `api_error`);
  разбор JSON возвращает `std::expected`.
- Коммиты — Conventional Commits на английском, как в `git log` (`feat(router): …`), с
  завершающей строкой `Co-Authored-By: Claude Fable 5.2 <noreply@anthropic.com>`.
- Параметр корутины, переживающий первую приостановку, принимается **по значению**; если функция
  принимает `const T&`, она обязана сериализовать или скопировать его до первого `co_await`
  (в коде это помечено «serialized before returning»).
- Лямбда-корутина обязана иметь явный `-> task<>`.

### Особенности компилятора, на которые уже наступали

- GCC 16 падает (ICE) на списке инициализации в фигурных скобках внутри корутины с циклом —
  завести именованную переменную (см. `lib/src/storage/redis.cpp:161`).
- Экспортируемый шаблон не может вызывать функции с внутренней связью (`static inline` из
  C-заголовков) — поэтому в `json.cppm` стоит `#define yyjson_api_inline inline`.
- `-Og` в Debug обязателен: без оптимизации хвостовых вызовов длинные цепочки `co_await`
  переполняют стек. Отдельные программы вне CMake линковать с `-static`, иначе они молча не
  запускаются (чужие `libstdc++-6.dll` в PATH).
- На MinGW включён `--allow-multiple-definition` (ошибка COMDAT в `std::format`) — не убирать.
- `const typename [: type_of(b) :]&` не разбирается — сначала `using B = [: … :];`.
- Сплайс в аргументе шаблона (`std::remove_cvref_t<[: … :]>`) не разбирается — тоже через `using`.
- Вызов `consteval`-функции рефлексии в невыбранной ветке `?:` всё равно вычисляется: проверки вида
  `has_identifier` — только через `if constexpr`.
- **BMI не читается** («failed to read compiled module cluster: Bad file data»), если интерфейс модуля
  определяет неинлайновые корутины или экспортированные функции, инстанцирующие обработчики-корутины.
  Обход: тела — в implementation unit (`.cpp`). `module :private;` GCC 16 не поддерживает.
- ninja помнит зависимости из depfile удалённых/переделанных модулей и сообщает ложный «dependency
  cycle»; удаление `.obj` не помогает. Лечение: `touch` этих `.obj` (зависимости станут устаревшими).

### Рефлексия: что проверено на этом компиляторе

Проверено отдельной программой (GCC 16.1, `-std=c++26 -freflection`, `#include <meta>`), работает:

```cpp
std::meta::identifier_of(r);  std::meta::parent_of(r);          // qualified name: walk parent_of up to ^^::
std::define_static_string(s); std::define_static_array(range);
std::meta::bases_of(^^T, std::meta::access_context::unprivileged());   // then type_of(base)
std::meta::nonstatic_data_members_of(^^T, ctx);  obj.[:m:];
std::meta::parameters_of(^^F::operator());      // lambda: parameter names via has_identifier / identifier_of
template for (constexpr auto m : std::define_static_array(...)) { }
auto f(this auto& self, P p);                   // deducing this instead of CRTP
```

**Не проверено** — проверить в начале указанной задачи, обход записать в журнал:

- задача 3: `extern template` для шаблонного метода класса в интерфейсе модуля плюс явная
  инстанциация в implementation unit того же модуля действительно убирает инстанцирование у
  импортёра (критерий: 0 функций `json::detail` в пробе `send_dice`). Обход: нешаблонные
  функции-обёртки, сгенерированные в `methods.cpp`;
- задача 11: `parameters_of` для `operator()` лямбды, объявленной в другом модуле. Обход описан в
  самой задаче (`arg1`, `arg2`);
- задача 5: добавление столбца в существующую таблицу (PostgreSQL — `ADD COLUMN IF NOT EXISTS`;
  SQLite этого не умеет — проверять столбец через `PRAGMA table_info`).

### Журнал и возобновление работы

- Журнал: `.superpowers/sdd/2026-11-16-cbot-phase3/progress.md` (каталог в `.gitignore`; образец —
  соседний `2026-11-16-cbot-phase2/progress.md`). Одна строка на задачу: статус, числа тестов,
  принятые решения (`Ruling: … | cost: …`), обходы компилятора.
- После каждой задачи отметить её шаги `- [x]` в этом файле и включить это в коммит задачи.
- Возобновление в новой сессии: прочитать этот раздел, журнал, `git log --oneline feat/phase2..`,
  найти первую задачу с неотмеченными шагами, убедиться, что `ctest` зелёный, продолжать.
- Задача выполнена, когда: её тесты написаны первыми и показали красный результат; `ctest`
  зелёный в `lib/` и `bot/`; демо-бот собирается; после задачи 3 — `lib/tools/compile_probe.sh
  reply` не вырос более чем вдвое; сделан один коммит.

## Global Constraints

- Исполнение — inline, без субагентов (правило пользователя). Любые пакеты ставить можно.
- Каждая задача: сначала падающий тест, затем код, затем зелёный `ctest`, затем коммит. Коммит заканчивается строкой `Co-Authored-By: Claude Fable 5.2 <noreply@anthropic.com>`.
- Сборка и тесты библиотеки: из `lib/` — `cmake --build --preset schannel && ctest --preset schannel` (один тест: `-R <имя>`). Демо-бот: то же из `bot/`. Новый тест регистрируется в `lib/CMakeLists.txt` строкой `cbot_test(<имя>)`, новый модуль — в списке `MODULES` цели `cbot_lib`.
- Демо-бот (`bot/`) обязан собираться после каждой задачи: если задача ломает его API, она же правит `bot/src`.
- Обратной совместимости нет: заменённые функции удаляются в той же задаче.
- Никаких макросов в пользовательском коде. Каждый шаблон на границе API имеет концепт или `static_assert` с человеческим текстом.
- Плейсхолдер SQL — `?`. Таблицы библиотеки: `cbot_kv`, `cbot_schema`. Префиксы ключей KV: `fsm:`, `job:`, `user:`, `chat:`.
- Имена пользовательского API — в `namespace cbot` (типы Bot API — `cbot::tg`). Комментарии в коде — на английском, только «почему».
- Известное упрощение помечается комментарием `// shortcut: <предел>, <когда улучшать>`.
- Время компиляции — требование: после задачи 3 `lib/tools/compile_probe.sh reply` прогоняется в конце каждого этапа; рост более чем вдвое относительно значения после задачи 3 — дефект этапа.

## Review Focus

Поведение, которое спека подразумевает, но прямо не описывает; каждому пункту соответствует тест в задаче-владельце.

1. **`c.db()` / `c.state()` внутри тела `db.tx(...)`** (вместо аргумента `tx`): соединение одно, наивная реализация зависнет навсегда. Ожидается `storage_error` с подсказкой — задача 6.
2. **Ссылка, взятая до `ask`, используется после** (`auto& m = c.msg(); co_await c.ask(...); m.text`): апдейт в контексте подменён. Ожидается: ссылка остаётся живой до конца диалога — задача 16.
3. **`parse_mode = "HTML"` и текст пользователя с `<` или `&`** (`c.reply(c.text())`): Telegram ответит 400. Ожидается функция `html(text)` для экранирования и понятная запись в логе — задача 13.
4. **Нажатие старой кнопки** после изменения struct или с обрезанными данными: ожидается запись в лог и снятый «спиннер», без исключения наружу — задача 10.
5. **Два сообщения подряд от одного пользователя, пока идёт диалог**, и два пользователя в одном групповом чате в своих диалогах: ничего не теряется и не перепутывается — задача 16.

## Структура файлов

| Файл | Ответственность | Задача |
|---|---|---|
| `lib/src/net/sync.cppm` (модуль `cbot.net.sync`, реэкспорт из `cbot.net`) | `event`, `all` | 1 |
| `lib/src/net/loop.cppm/.cpp` | + `spawn(callable)`, `async_mutex::scoped()` | 1 |
| `lib/src/core/log.cppm` | + `exception(std::exception_ptr)` | 1 |
| `lib/src/json/json.cppm` | + `enum_name`, `enum_from`, `qualified_name`, базовые классы, `serializable` | 2 |
| `lib/src/tg/gen/methods.cppm`, новый `lib/src/tg/gen/methods.cpp`, `lib/tools/gen_botapi.py` | явные инстанциации, deducing this | 3 |
| `lib/src/storage/storage.cppm`, `memory.cppm`, `redis.*` | `kv_store` c TTL и `incr` | 4 |
| `lib/src/storage/sql_store.cppm/.cpp` (модуль `cbot.storage.sql_store`) | общий SQL-базис, аренда соединения, KV поверх SQL | 5 |
| `lib/src/storage/sqlite.*`, `postgres.*` | только драйвер (`sql_backend`) | 5 |
| `lib/src/storage/database.cppm` (модуль `cbot.storage.database`) | `database`: типизированные KV и SQL, `insert`, `tx`, `migrate` | 6 |
| `lib/src/storage/open.cppm/.cpp` (модуль `cbot.storage.open`) | `open_storage(url)` | 7 |
| `lib/src/bot/filters.cppm/.cpp`, `jobs.cppm/.cpp`, `i18n.cppm/.cpp`, `antiflood.cppm/.cpp` | бывший `tools`, по одному назначению | 8 |
| `lib/src/bot/update_info.cppm` (модуль `cbot.bot.update_info`) | вид апдейта, `from`, `chat` через рефлексию | 9 |
| `lib/src/bot/router.cppm/.cpp` | правила, приоритеты, middleware, под-роутеры | 10–12 |
| `lib/src/bot/handler.cppm` (модуль `cbot.bot.handler`) | адаптер сигнатур, разбор аргументов команд | 11 |
| `lib/src/bot/context.cppm/.cpp` | `context`, `services`, `fsm` | 13, 14 |
| `lib/src/tg/keyboard.cppm` | + `reply_keyboard`, `remove_keyboard` | 13 |
| `lib/src/bot/dispatcher.cppm/.cpp` (модуль `cbot.bot.dispatcher`) | очередь + сессии + `ask` | 15, 16 |
| `lib/src/app/config.cppm/.cpp`, `lib/src/app/bot.cppm/.cpp` (модули `cbot.config`, `cbot.app`), `lib/src/cbot.cppm` (модуль `cbot`) | конфиг, класс `bot`, зонтичный модуль | 15 |
| `lib/tests/tg_fake.cppm` → `lib/src/testing/fake_bot.cppm` (модуль `cbot.testing.bot`) | `fake_bot` для тестов библиотеки и пользователей | 15 |
| `bot/src/**` | демо-бот, переводится по ходу; `config.cpp/.cppm` удаляются в задаче 15 | все |

---

## Этап 1. Основа

### Task 1: примитивы корутин и единое логирование исключений

**Files:** Create `lib/src/net/sync.cppm`; Modify `lib/src/net/loop.cppm`, `lib/src/net/loop.cpp`, `lib/src/core/log.cppm`, `lib/src/bot/queue.cpp`, `lib/src/bot/router.cpp`, `lib/src/bot/tools.cpp`, `lib/src/tg/updates.cpp`, `lib/src/storage/sqlite.cpp`, `lib/src/storage/postgres.cpp`, `lib/CMakeLists.txt`; Test `lib/tests/test_async.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot::net {
class event {                       // manual-reset; set() wakes every waiter and stays set until reset()
 public:
  void set(); void reset(); bool is_set() const noexcept;
  task<void> wait();
  task<bool> wait(std::chrono::milliseconds timeout);   // false = timed out
};
template <class F> requires std::invocable<F&> && std::same_as<std::invoke_result_t<F&>, task<void>>
void spawn(F f);                    // keeps `f` (and its captures) alive until the coroutine finishes
template <class... T> task<std::tuple<...>> all(task<T>... ts);      // task<void> -> std::monostate slot
template <class T> task<std::vector<T>> all(std::vector<task<T>> ts);
task<void> all(std::vector<task<void>> ts);
// async_mutex: auto guard = co_await m.scoped();  guard unlocks in its destructor, move-only, [[nodiscard]]
}
namespace cbot::log { void exception(std::exception_ptr e, std::source_location = std::source_location::current()); }
```
`all` запускает все задачи сразу, ждёт все; если были исключения — перебрасывает первое по порядку аргументов.

- [x] **Шаг 1: падающие тесты** в `test_async.cpp`:
  - `event`: два ожидающих просыпаются после `set()`; `wait(10ms)` без `set` → `false`; после `set` повторный `wait()` возвращается сразу; после `reset()` снова ждёт.
  - `spawn(lambda)`: лямбда с захваченной `std::string` (длиннее SSO), внутри `co_await sleep(5ms)`, затем запись строки наружу — значение совпадает (под ASan/без падения).
  - `all(a, b)`: две задачи со `sleep(30ms)` завершаются менее чем за 55 мс, результат — tuple; `all` с бросающей задачей перебрасывает после завершения второй (флаг второй выставлен).
  - `scoped()`: вторая корутина входит в секцию только после разрушения guard первой, в том числе при исключении.
  - `log::exception(std::current_exception())` не бросает для `std::runtime_error`, `cbot::error`, `int`.
- [x] **Шаг 2:** `ctest --preset schannel -R test_async` → FAIL (не компилируется).
- [x] **Шаг 3:** реализовать. `all` — счётчик + `event`. `spawn(F)` — корутина-обёртка, принимающая `F` по значению параметром.
- [x] **Шаг 4:** заменить шесть блоков «rethrow → лог» (`router.cpp:20-39`, `queue.cpp:25`, `tools.cpp:18`, `loop.cpp:18`, `updates.cpp:33`) на `log::exception(std::current_exception())`; `router::describe` оставить. Оба `unlock_on_exit` → `scoped()`. `update_queue::idle` — на `event` (без опроса раз в 5 мс).
- [x] **Шаг 5:** `ctest --preset schannel` → всё зелёное. Коммит `feat(net): event, all, spawn(callable), scoped lock`.

### Task 2: `cbot.json` — имена enum, квалифицированные имена, базовые классы, концепт

**Files:** Modify `lib/src/json/json.cppm`; Test `lib/tests/test_json.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot::json {
template <class E> requires std::is_enum_v<E> constexpr std::string_view enum_name(E v);            // "?" if not an enumerator
template <class E> requires std::is_enum_v<E> constexpr std::optional<E> enum_from(std::string_view s);
template <class T> consteval std::string_view qualified_name();   // "cbot::app::signup"; no leading "::"
template <class E> std::string enum_key(E v);                      // now "<qualified type>.<enumerator>"
template <class T> concept serializable = /* bool, arithmetic, std::string, enum, raw_json, optional/shared_ptr/vector/variant of serializable, or an aggregate class */;
}
```
Базовые классы: поля публичных баз читаются и пишутся в тот же JSON-объект, базы — раньше собственных полей. `parse`/`serialize` получают `requires serializable<T>` (типы с `to_json()` допускаются только в `serialize`).

- [x] **Шаг 1: тесты:** `enum_name(color::red) == "red"`; `enum_from<color>("blue") == color::blue`; `enum_from<color>("x") == nullopt`; `qualified_name<a::step>() != qualified_name<b::step>()` и равно `"a::step"`; `struct derived : base { int y = 0; }` c `base{ std::string token; }`: `parse<derived>(R"({"token":"t","y":2})")` заполняет оба, `serialize` даёт оба ключа; обязательное поле базы без инициализатора отсутствует → ошибка с путём `token: missing`.
- [x] **Шаг 2:** FAIL. **Шаг 3:** реализовать; три цикла по `enumerators_of` (R1) свести к `enum_name`/`enum_from`; `access_context::unchecked()` → `unprivileged()` (R4) (`variant_class`/R3 — в задаче 3).
- [x] **Шаг 4:** `ctest --preset schannel` зелёный (ключи FSM изменились — поправить ожидания в `test_router.cpp`/`test_bot_api.cpp`). Коммит `feat(json): enum_name, qualified names, base classes, serializable`.

### Task 3: время компиляции пользовательских модулей (R10)

**Измерено и продиагностировано до передачи** (спека 1.7; повторить: `lib/tools/compile_probe.sh`):

| Проба | Время | overload resolution | функций `cbot::` / `json::detail` |
|---|---|---|---|
| `import` | 2 с | 0.1 с | 1 / 0 |
| `answer` | 4 с | 0.7 с | 15 / 0 |
| `reply` (`co_await c.reply("ok")`) | 152 с | 134 с | 384 / 0 |
| `send_dice` (`co_await c.api().send_dice(...)`) | 225 с | 157 с | 1853 / 1506 |
| `message` (перемещение одного `tg::message`) | 114 с | 101 с | 127 / 0 |
| `rich_text` (перемещение `tg::rich_text`) | 8 с | 2.7 с | 18 / 0 |
| `type:tg::chat`, `type:tg::user` | 2 с | 0.9 с | 2 / 0 |

Диагноз: **одного виновного типа нет.** Пробы по каждому из 77 типов полей `tg::message` дают в сумме
90 с overload resolution (самый дорогой — 4 с) — столько же, сколько само сообщение. Цена — это
~0.4–0.9 с на каждую неявную функцию (конструктор перемещения, деструктор) × сотни типов графа.
Гипотеза про `rich_text` опровергнута. Значит, чинить отдельный тип бессмысленно: нужно, чтобы
модуль пользователя **не создавал, не перемещал и не разрушал по значению** `tg::message` и другие
большие сгенерированные типы, и не инстанцировал их (де)сериализацию.

**Files:** Modify `lib/tools/gen_botapi.py`, `lib/src/tg/gen/methods.cppm` (перегенерировать), `lib/src/tg/api_core.cppm`, `lib/src/tg/sent_message.cppm`, `lib/src/tg/api.cpp`, `lib/src/bot/context.cppm/.cpp`, `lib/CMakeLists.txt`, тесты и `bot/src/**`, использующие результат отправки; Create `lib/src/tg/gen/methods.cpp` (генерируется).

**Interfaces — Produces:**
```cpp
class sent_message {                               // cheap handle; all special members defined in api.cpp
 public:
  const message* msg() const noexcept;             // nullptr for inline messages
  const message& operator*() const;   const message* operator->() const;   // throw std::logic_error if no message
  // edit_text / edit_caption / edit_media / edit_keyboard / remove: unchanged
};
// generated shortcuts: every method whose result is Message now returns task<sent_message>:
//   auto m = co_await api.send_message({...});   m->message_id
// api(params) keeps returning P::result_type (generic path; documented as the slow-to-compile one)
```
`api.send(params)` остаётся (его вызывает `context::reply(P)`), но становится синонимом сокращённого метода.

- [x] **Шаг 1:** прогнать `lib/tools/compile_probe.sh import answer reply send_dice message` и записать таблицу «до» в журнал (цифры выше — ориентир, разброс до ×2).
- [x] **Шаг 2:** `sent_message`: `std::optional<message>` → `std::shared_ptr<const message>`; конструкторы, деструктор, копирование, перемещение объявлены в классе и определены в `api.cpp`; добавить `operator*`/`operator->`. Тест в `test_tg_edit.cpp`: `sent->message_id` читается, для inline-сообщения `msg() == nullptr`, `*sent` бросает `std::logic_error`.
- [x] **Шаг 3:** генератор: (1) `api_methods` без CRTP — `auto send_message(this auto& self, tg::send_message p)` (T2); методы с результатом Message вызывают `self.send(p)`; (2) убрать `using json_variant` у `rich_text`, `cbot.json` определяет «вариант-класс» по публичной базе `std::variant` (R3); (3) выпускать `methods.cpp` — implementation unit модуля `cbot.tg.api` с явными определениями инстанциаций `api::build_request<P>` для каждого params-типа и `api::perform<R>` для каждого различного типа результата; в `api_core.cppm` — соответствующие `extern template`. Сначала проверить на одном методе, что `extern template` в интерфейсе модуля действительно убирает инстанцирование у импортёра (проба `send_dice`: 0 функций `json::detail`); если нет — вместо этого генерировать в `methods.cpp` нешаблонные функции `task<R> api::do_<method>(tg::<method> p)`, а сокращённые методы вызывают их.
- [x] **Шаг 4:** `wrap_sent` и всё, что перемещает `tg::message`, остаётся в `api.cpp`; в `context.cppm` шаблон `reply(P)` не должен сам трогать `tg::message` (только вызывает `api.send`). Поправить тесты и демо-бот под `task<sent_message>`.
- [x] **Шаг 5:** пересобрать, `ctest` зелёный в `lib/` и `bot/`; повторить пробы шага 1.
- [x] **Шаг 6 (приёмка):** `reply` ≤ 15 с; `send_dice` ≤ 30 с и 0 функций `json::detail` в .obj. Проба `message` остаётся дорогой — это ожидаемо (её цель — показать цену типа), поэтому в документации к `api(params)` и к `tg::message` одна строка: «держите сообщение по ссылке или через `sent_message`; копия по значению стоит минуты компиляции». Если приёмка не достигнута — не усложнять типы дальше: записать фактические цифры и остаточную причину в спеку 1.7 и спросить пользователя. Таблицу «после» дописать в спеку 1.7.
- [x] **Шаг 7:** коммит `perf(tg): keep Bot API types and their JSON out of user modules`.

Следствие для остальных задач: тесты, которые сами строят `tg::update`/`tg::message` по значению, компилируются минутами — это допустимо, но новые тесты по возможности подают апдейты через `fake_bot::text/press` (задача 15), где сообщение строится внутри библиотеки.

---

## Этап 2. Хранилище

### Task 4: `kv_store` — TTL и атомарный счётчик

**Files:** Modify `lib/src/storage/storage.cppm`, `memory.cppm`, `redis.cppm/.cpp`, `sqlite.cpp`, `postgres.cpp` (временная реализация до задачи 5); Test `lib/tests/test_storage.cpp`, `test_redis.cpp`.

**Interfaces — Produces:**
```cpp
class kv_store {
  virtual net::task<std::optional<std::string>> get(std::string key) = 0;            // expired = absent
  virtual net::task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}) = 0;   // 0 = forever
  virtual net::task<bool> remove(std::string key) = 0;
  virtual net::task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix) = 0;    // sorted, no expired
  virtual net::task<std::int64_t> incr(std::string key, std::int64_t by = 1) = 0;    // absent = 0; value stored as decimal text
};
```
- [x] **Шаг 1: тесты** (общая функция `check_kv(kv_store&)`, вызывается для memory и sqlite; для redis — через fake RESP-сервер): `set("k","1",1s)` → через 1100 мс `get` пуст и `scan` его не содержит; `set` без ttl живёт; `incr("n")` трижды → 1,2,3; `incr("n",-5)` → -2; 50 параллельных `incr` через `all` дают 50; `incr` по нечисловому значению → `storage_error`.
- [x] **Шаг 2:** FAIL. **Шаг 3:** memory — `expires` рядом со значением; redis — `SET … EX`, `INCRBY`. **Шаг 4:** зелёный. Коммит `feat(storage): kv ttl and atomic incr`.

### Task 5: общий SQL-базис, `sql_store`

**Files:** Create `lib/src/storage/sql_store.cppm/.cpp`; Modify `sqlite.cppm/.cpp`, `postgres.cppm/.cpp`, `lib/CMakeLists.txt`, `bot/src/main.cpp`; Test `test_storage.cpp`, `test_postgres.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot::storage {
class sql_backend {                                  // blocking driver; called on the thread pool, one call at a time
 public:
  virtual ~sql_backend() = default;
  virtual sql_result exec(const std::string& sql, const std::vector<sql_value>& params) = 0;
  virtual bool is_postgres() const noexcept = 0;     // the only dialect switch
};
class sql_store final : public sql_database, public kv_store {
 public:
  explicit sql_store(std::unique_ptr<sql_backend> b);
  net::task<void> init();                            // creates/upgrades cbot_kv, starts the purge loop
  std::chrono::milliseconds busy_timeout{30'000};    // waiting for the connection longer than this throws
  std::chrono::milliseconds slow_tx_warning{1'000};
  // sql_database + kv_store overrides
};
net::task<std::shared_ptr<sql_store>> open_sqlite(std::filesystem::path path);   // ":memory:" allowed
net::task<std::shared_ptr<sql_store>> open_postgres(std::string conninfo);
}
```
Внутри: `acquire()` → `task<lease>` (RAII, пул размера 1 — шов под будущий пул, спека 5.2). Ожидание дольше `busy_timeout` → `storage_error("database busy for 30 s: a transaction is still open; inside db.tx use the `tx` argument, not c.db()")`. Транзакция дольше `slow_tx_warning` → `log::warn`. `tx_view` (один на оба драйвера) реализует `sql_database` **и** `kv_store` на соединении транзакции. Таблица: `cbot_kv(key TEXT PRIMARY KEY, value TEXT NOT NULL, expires_at BIGINT)`; SQLite: старая `kv` переименовывается, у существующей `cbot_kv` добавляется столбец. Очистка просроченных — `DELETE … WHERE expires_at <= ?` раз в 60 с, цикл останавливается при разрушении `sql_store` (`weak_ptr`). `incr` — одной командой: `INSERT … ON CONFLICT(key) DO UPDATE SET value = CAST(CAST(cbot_kv.value AS BIGINT) + ? AS TEXT) RETURNING value`. SQLite при открытии: `PRAGMA journal_mode=WAL`, `synchronous=NORMAL`, `busy_timeout=5000`.

- [x] **Шаг 1: тесты:** `check_kv` (задача 4) проходит на `open_sqlite(":memory:")`; файл со старой таблицей `kv` и строкой в ней открывается, значение читается через `get`; `transaction` — commit и rollback при исключении; запрос вне транзакции во время открытой транзакции с `busy_timeout = 50ms` → `storage_error`, текст содержит `tx`; внутри транзакции `tx`-представление делает `set`/`get` (приведение `dynamic_cast<kv_store&>`), после rollback значения нет; для postgres — те же проверки под меткой `postgres`.
- [x] **Шаг 2:** FAIL. **Шаг 3:** реализовать; из `sqlite.cpp`/`postgres.cpp` удалить `locked/run/transaction/tx_view` и методы KV — остаются `exec` и открытие. Классы `sqlite_db`, `postgres` удаляются. **Шаг 4:** поправить `bot/src/main.cpp` (`open_storage` приложения) под новые `open_*`; оба `ctest` зелёные. Коммит `refactor(storage): one sql_store over thin drivers`.

### Task 6: `database`

**Files:** Create `lib/src/storage/database.cppm`; Modify `lib/CMakeLists.txt`; Test новый `lib/tests/test_database.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot::storage {
template <class T> concept sql_param = /* bool, integral, floating, std::string, std::string_view, const char*, std::optional of those */;
template <class T> concept sql_scalar = /* bool, integral, floating, std::string */;
template <class T> concept sql_row = sql_scalar<T> || (std::is_aggregate_v<T> && /* every field is sql_scalar or optional<sql_scalar> */);

class database {
 public:
  database(std::shared_ptr<kv_store> kv, std::shared_ptr<sql_database> sql = nullptr);
  template <json::serializable T> net::task<std::optional<T>> get(std::string key);
  template <json::serializable T> net::task<void> set(std::string key, const T& value, std::chrono::seconds ttl = {});
  net::task<bool> remove(std::string key);
  net::task<std::int64_t> incr(std::string key, std::int64_t by = 1);
  template <json::serializable T> net::task<std::vector<std::pair<std::string, T>>> scan(std::string prefix);

  template <sql_row R, sql_param... A> net::task<std::vector<R>> query(std::string sql, const A&... args);
  template <sql_row R, sql_param... A> net::task<std::optional<R>> one(std::string sql, const A&... args);
  template <sql_param... A> net::task<std::int64_t> exec(std::string sql, const A&... args);   // affected rows
  template <class Row> requires std::is_aggregate_v<Row> net::task<std::int64_t> insert(std::string_view table, const Row& row);
  net::task<void> tx(std::move_only_function<net::task<void>(database&)> body);
  net::task<void> migrate(std::vector<std::string> steps);

  bool has_sql() const noexcept;
  kv_store& kv();  sql_database& sql();     // sql() throws storage_error("SQL needs sqlite or postgres storage")
};
}
```
Правила маппинга: столбец ищется по имени поля; `NULL` → пустой `optional`; `NULL` в не-optional, отсутствующий столбец у поля без инициализатора, несовместимый тип → `storage_error("column 'age': …")`; лишние столбцы игнорируются; целое ↔ `bool` (0/1) допустимо; скалярный `R` берёт первый столбец. Аргументы сериализуются до первой приостановки. `insert` проверяет имя таблицы (`[A-Za-z0-9_.]+`, иначе `std::invalid_argument`). `tx` даёт `database` поверх `tx_view` (и KV, и SQL — на соединении транзакции). `migrate`: таблица `cbot_schema(version INTEGER NOT NULL)`; шаги с номера `version` по порядку, каждый в своей транзакции вместе с обновлением версии; шагов меньше, чем `version` → `storage_error` (нельзя удалять применённые).

- [x] **Шаг 1: тесты** (sqlite `:memory:`):
  - KV: `set("s", stats{3})` → `get<stats>("s")->n == 3`; отсутствующий ключ → `nullopt`; битый JSON под ключом → `storage_error` с именем ключа; `scan<stats>("p:")` отсортирован.
  - SQL: после `exec("CREATE TABLE users(id INTEGER, name TEXT, age INTEGER, note TEXT)")` и `insert("users", user_row{1,"Ann",30,std::nullopt})`: `query<user_row>("SELECT * FROM users WHERE age > ?", 18)` — одна строка, `note` пуст; `one<std::int64_t>("SELECT count(*) FROM users") == 1`; `one<user_row>(… WHERE id = ?, 99) == nullopt`; `exec("UPDATE users SET age = ? WHERE id = ?", 31, 1) == 1`; запрос без столбца `name` в struct с обязательным `name` → `storage_error`, текст содержит `name`; `insert("users; drop", row)` → `std::invalid_argument`.
  - `tx`: исключение в теле → изменений нет, исключение проброшено.
  - **Review Focus 1:** внутри `db.tx` вызвать внешний `db.get<int>("k")` при `busy_timeout = 50ms` → `storage_error`; внутри `tx` аргумент `tx.set("k", 1)` + `tx.exec(...)` работают и откатываются вместе.
  - `migrate({"CREATE TABLE a(x)"})`, затем `migrate({"CREATE TABLE a(x)", "CREATE TABLE b(y)"})` → обе таблицы есть, повторный вызов ничего не делает; `migrate({})` после этого → `storage_error`.
  - `database(memory_kv).query<int>("SELECT 1")` → `storage_error("SQL needs sqlite or postgres storage")`.
- [x] **Шаг 2:** FAIL. **Шаг 3:** реализовать (маппинг — `template for` по полям, как в `cbot.json`). **Шаг 4:** зелёный. Коммит `feat(storage): database — typed kv, typed sql rows, insert, tx, migrations`.

### Task 7: `open_storage(url)`

**Files:** Create `lib/src/storage/open.cppm/.cpp`; Modify `lib/CMakeLists.txt`; Test `test_database.cpp`.

**Interfaces — Produces:** `net::task<database> open_storage(std::string url);` и `std::vector<std::string_view> storage_kinds();`

Формы: `memory` (SQLite `:memory:`, если SQLite в сборке; иначе map без SQL) · `sqlite:<path>` · `postgres://…` / `postgresql://…` (строка целиком отдаётся libpq) · `redis://[:password@]host[:port][/db][?prefix=p]`. Неизвестная схема или вид, которого нет в сборке → `config_error("storage \"x\" is not available (memory, sqlite, …)")`. Это единственное место с `#ifdef CBOT_WITH_*`.

- [x] **Шаг 1: тесты:** `open_storage("memory")` → `has_sql()` равно наличию SQLite в сборке, KV работает; `sqlite:<tmp>/t.db` создаёт файл; `"mysql://x"` → `config_error`, текст содержит `memory`; разбор redis-URL вынесен в `parse_redis_url(std::string_view) -> redis_config` и проверен на `redis://:pw@h:7000/2?prefix=b:` и `redis://h`.
- [x] **Шаг 2–4:** FAIL → реализовать → зелёный. Удалить `open_storage` и `services` из `bot/src/main.cpp` в пользу библиотечной (конфиг приложения пока собирает URL из старых полей). Коммит `feat(storage): open_storage(url)`.

---

## Этап 3. Роутер и контекст

### Task 8: `namespace cbot`, раздел `tools` (механика)

**Files:** все `lib/src/bot/*`, `lib/src/prelude.cppm`, `lib/tests/*`, `bot/src/**`; Create `lib/src/bot/filters.cppm/.cpp`, `jobs.cppm/.cpp`, `i18n.cppm/.cpp`, `antiflood.cppm/.cpp`; Delete `lib/src/bot/tools.cppm/.cpp`.

- [x] **Шаг 1:** `namespace cbot::bot` → `namespace cbot` во всех файлах; класс `jobs` → `jobs_t`. Модули: `cbot.bot.filters`, `cbot.bot.jobs`, `cbot.bot.i18n`, `cbot.bot.antiflood` (чистый перенос кода, `deep_link` — в `filters`). `test_tools.cpp` остаётся одним файлом.
- [x] **Шаг 2:** оба `ctest` зелёные без изменения ожиданий. Коммит `refactor(bot): flat cbot namespace, split tools`.

### Task 9: `update_info` через рефлексию (R6)

**Files:** Create `lib/src/bot/update_info.cppm`; Modify `context.cpp`, `queue.cpp`; Test новый `lib/tests/test_update_info.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot {
struct update_info {
  std::string_view kind;            // name of the engaged tg::update field: "message", "callback_query", ...; "" if none
  const tg::user* from = nullptr;
  const tg::chat* chat = nullptr;
  const tg::message* message = nullptr;   // the message itself, or the one a callback button sits on
};
update_info inspect(const tg::update& u);
std::optional<std::int64_t> ordering_key(const update_info& i);   // chat id, else user id, else none
}
```
Обход — `template for` по полям `tg::update`; для заполненного поля: само сообщение, если тип поля — `tg::message`; иначе его `.message` (если это сообщение); `chat` — у сообщения, иначе поле `.chat`; `from` — поле `.from`, иначе `from` сообщения. Наличие полей — через `requires`.

- [x] **Шаг 1: тесты:** message → kind `"message"`, chat и from заданы; callback_query с сообщением → message = сообщение кнопки, from = нажавший; callback без сообщения → chat пуст, `ordering_key` = id пользователя; `inline_query` → from задан, chat пуст; `my_chat_member` → chat и from; пустой update → `kind == ""`.
- [x] **Шаг 2–4:** FAIL → реализовать; `context::msg/user/chat_id` и `update_queue::key_of` переводятся на `inspect` (D6) → зелёный. Коммит `feat(bot): update kind via reflection`.

### Task 10: единые фильтры, виды апдейтов, приоритеты

**Files:** Modify `router.cppm/.cpp`, `filters.cppm/.cpp`, `context.cppm`, `lib/src/tg/keyboard.cppm`, `bot/src/handlers/*`; Test `test_router.cpp`, `test_tools.cpp`.

**Interfaces — Produces** (обработчик пока `handler`, адаптер — задача 11):
```cpp
class predicate;                      // the only filter type; default-constructed = always true; && || !
struct F { /* existing */  static predicate caption(); static predicate callback(); static predicate new_message();
           template <class M> static predicate update(std::optional<M> tg::update::* field); };
class router {
  router& command(command_name, handler, predicate = {});
  router& command(command_name, std::string description, handler, predicate = {});
  router& on_text(handler, predicate = {});
  router& on_media(handler, predicate = {});
  router& on_media(media_kind, handler, predicate = {});
  router& on_callback(handler, predicate = {});
  template <class T, class Fn> router& on_callback(Fn f, predicate = {});
  template <class E> router& on_state(E state, handler, predicate = {});
  router& on_edited(handler, predicate = {});
  router& on_channel_post(handler, predicate = {});
  router& on_inline(handler, predicate = {});
  router& on(predicate, handler);       // was `when`
};
```
Поведение (спека 3.3): `command/on_text/on_media/on_state` — только `update.message`; `on_state` с фильтром `F::callback()` ловит и кнопки. Порядок выбора: правила текущего состояния → команды → остальные в порядке регистрации. Команда разбирается один раз на апдейт (имя, `@mention`, аргументы) и хранится в контексте; команды — в `unordered_map`. `F::text()` = есть `text` (не подпись). Два `on_callback<T>` с одним префиксом или два состояния с одним ключом → `std::logic_error` при регистрации. `on_callback<T>`: матчер сравнивает префикс, разбор — один раз в обработчике. Удаляются: `filter`, `when`, `on<K>`, `set_args`, публичный `state_cache` (становится приватным с `friend`).

- [x] **Шаг 1: тесты:**
  - `edited_message` с текстом `/ping` не вызывает `command("ping")`, но вызывает `on_edited`; `channel_post` → только `on_channel_post`.
  - `on_text`, зарегистрированный **до** `command("ping")`: `/ping` попадает в команду; `/unknown` — в `on_text`.
  - `on_state(s::a, …)`, зарегистрированный **после** `on_text`: в состоянии `s::a` текст попадает в обработчик состояния.
  - `command("ban", h, F::from(42))`: пользователь 7 → не вызывается и уходит дальше в `on_text`.
  - `on(F::update(&tg::update::inline_query), h)` и `on_inline(h)` получают inline_query.
  - `/ping@other_bot` при username `me` не совпадает; `/ping@ME arg` совпадает, `c.args() == "arg"`.
  - два `on_callback<press>` → `std::logic_error`; `enum class step` в двух namespace — без коллизии.
  - **Review Focus 4:** callback с данными `cnt:{"delta":"x"}` (не тот тип) и `cnt:{` (обрезано): обработчик не вызван, исключение наружу не вышло, отправлен `answerCallbackQuery`.
  - `F::text()` ложно для фото с подписью, `F::caption()` истинно.
- [x] **Шаг 2–4:** FAIL → реализовать → обновить демо-бот (`when`→`on`, порядок регистрации в `main.cpp` больше не комментировать как обязательный, кроме echo) → зелёный. Коммит `feat(router): one filter type, update kinds, priorities`.

### Task 11: адаптер сигнатур и аргументы команд

**Files:** Create `lib/src/bot/handler.cppm`; Modify `router.cppm`, `i18n.cppm/.cpp`, `bot/src/handlers/remind.cppm`, `echo.cppm`; Test новый `lib/tests/test_handler.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot {
template <class Fn> handler make_handler(Fn f);                    // (context&) -> task<> | void | text | task<text>
template <class Fn> handler make_command_handler(std::string_view name, Fn f);   // (context&, A...) with parsed arguments
std::string usage_of<Fn>(std::string_view name);                   // "/remind <seconds> <text>"
}
```
«text» = `std::string`, `std::string_view`, `const char*`; непустой результат отправляется `c.reply`. Типы аргументов: целые, `double`, `std::string`, `std::optional<…>` (только в хвосте); разделитель — пробелы; последний `std::string` забирает остаток строки; лишние слова при последнем не-строковом параметре — ошибка разбора. При ошибке обработчик не вызывается, отправляется `c.tr("cbot.usage", name, params)`. Имена параметров берутся рефлексией из `operator()` лямбды (`parameters_of`); если компилятор их не отдаёт — `arg1`, `arg2`. Все методы регистрации роутера становятся шаблонами `template <class Fn>` и вызывают `make_handler`; неподходящая сигнатура → `static_assert` с текстом `"handler must be callable as (context&) or (context&, args...) and return task<>, void or text"`. Встроенные тексты `i18n` (ключи и точные строки):

| Ключ | en | ru |
|---|---|---|
| `cbot.usage` | `Usage: /{} {}` | `Формат: /{} {}` |
| `cbot.retry` | `That doesn't look right, please try again.` | `Не подходит, попробуйте ещё раз.` |
| `cbot.cancelled` | `Cancelled.` | `Отменено.` |
| `cbot.nothing_to_cancel` | `Nothing to cancel.` | `Нечего отменять.` |

- [x] **Шаг 1: тесты:** обработчик `[](context&) { return "pong"; }` → один `sendMessage` с `pong`; `void`-обработчик вызывается; возвращённая пустая строка — без отправки; `[](context&, int n, std::string rest) -> task<>` на `/remind 10 buy milk` получает `10`, `"buy milk"`; на `/remind x y` и на `/remind` — обработчик не вызван, отправлено `Usage: /remind <n> <rest>`; `std::optional<int>` на `/page` → `nullopt`, на `/page 3` → 3; `int` на `99999999999` → usage.
- [x] **Шаг 2–4:** FAIL → реализовать → `remind.cppm` без `from_chars` (обработчик `(context& c, int seconds, std::string text)`, проверка диапазона 1..86400 остаётся в теле) → зелёный. Коммит `feat(router): handler signatures and typed command arguments`.

### Task 12: middleware — ошибки, данные, под-роутеры

**Files:** Modify `router.cppm/.cpp`, `context.cppm/.cpp`; Test `test_router.cpp`.

**Interfaces — Produces:**
```cpp
class router {
  router& use(middleware m);
  router& filter(predicate p);                 // applies to every rule of this router
  router& include(router sub);                 // sub's rules join here, keep sub's filter and middleware
  router& on_error(error_handler h);
};
class context {
  template <class T> void set(T value);        // keyed by type
  template <class T> T& get();                 // throws cbot::error("context has no <qualified name>")
  template <class T> T* find() noexcept;
};
```
Исключение обработчика проходит через все middleware и ловится один раз в `dispatch` → `on_error` или лог (F2, D7). Повторный `co_await n()` → `std::logic_error("next() called twice")`. Middleware под-роутера оборачивает только его правила и выполняется после middleware корня. Правила под-роутера занимают место вызова `include` в общем порядке.

- [x] **Шаг 1: тесты:** middleware с `try { co_await n(); } catch (...) { seen = true; throw; }` видит исключение обработчика, `on_error` вызван один раз; двойной `n()` → `logic_error`, попадает в `on_error`; `c.set(user_role{…})` в middleware → `c.get<user_role>()` в обработчике; `get` без `set` → `cbot::error`; под-роутер с `filter(F::from(42))`: для пользователя 7 его команда не срабатывает и апдейт идёт в правила корня; middleware под-роутера не вызывается для правил корня.
- [x] **Шаг 2–4:** FAIL → реализовать → зелёный. Коммит `feat(router): error propagation, context data, sub-routers`.

### Task 13: `context` — сервисы, геттеры, отправка, клавиатуры

**Files:** Modify `context.cppm/.cpp`, `lib/src/tg/keyboard.cppm`, `api_core.cppm`, `api.cpp`, `filters.cppm`, `bot/src/**`; Test `test_bot_api.cpp`, `test_tg_api.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot {
class bot;
struct services {                              // everything a context reaches; owned by bot / fake_bot
  tg::api& api;
  storage::database* db = nullptr;
  i18n* texts = nullptr;                       // nullptr = built-in texts only
  jobs_t* jobs = nullptr;
  cbot::bot* owner = nullptr;
  std::chrono::seconds dialog_timeout{600};
};
using markup = std::variant<std::monostate, tg::inline_keyboard_markup, tg::reply_keyboard_markup,
                            tg::reply_keyboard_remove, tg::force_reply>;   // keyboard / reply_keyboard convert implicitly
class context {
 public:
  context(services& s, tg::update u, std::string raw);
  const tg::update& update() const;  std::string_view raw() const;  std::string_view kind() const;
  bool has_msg() const; bool has_user() const; bool has_chat() const;
  const tg::message& msg() const;   const tg::user& user() const;   std::int64_t chat_id() const;   // throw cbot::error
  const tg::callback_query* callback() const;
  std::string_view text() const;  std::string_view args() const;
  tg::api& api();  storage::database& db();  cbot::bot& bot();  fsm& state();
  net::task<tg::sent_message> reply(std::string text, markup m = {});
  template <tg::api_params P> net::task<tg::sent_message> reply(P params);
  net::task<tg::sent_message> quote(std::string text, markup m = {});
  net::task<tg::sent_message> reply_photo(tg::input_file f, std::optional<std::string> caption = {});
  // same shape: reply_document, reply_video, reply_audio, reply_voice, reply_animation, reply_sticker (no caption)
  net::task<tg::sent_message> copy_to(std::int64_t chat);
  net::task<void> edit(std::string text, std::optional<tg::inline_keyboard_markup> kb = {});
  net::task<void> answer(std::string toast = {}, bool alert = false);
  template <class... A> std::string tr(std::string_view key, A&&... args) const;
  template <json::serializable T> net::task<T> user_data();              // T{} if absent; key "user:<id>:<qualified T>"
  template <json::serializable T> net::task<void> set_user_data(const T& v);
  // chat_data / set_chat_data: key "chat:<id>:<qualified T>"
};
std::string html(std::string_view text);       // escapes & < >
class reply_keyboard { button(text), contact(text), location(text), row(), resize(), one_time(), placeholder(text) };
tg::reply_keyboard_remove remove_keyboard();
}
// tg::api: std::string default_parse_mode;  raw_request(http::request) replaces send(http::request)
```
`default_parse_mode` подставляется для любого params-типа с полем `parse_mode`, если оно не задано. `db()` без хранилища → `cbot::error("no storage configured")`. Удаляются: `kv()`, `sql()`, `has_kv()`, `operator()`, `upd()`, свободные `storage::get/set`, публичный `api::call<R,P>` (остаётся для `updates.cpp` и `sent_message` как закрытый с `friend`). `keyboard` — обычные методы с `keyboard&` вместо deducing this (T1). Ошибка API с текстом `can't parse entities` логируется с добавкой `(text contains markup characters: wrap user input in html())`.

- [x] **Шаг 1: тесты:** `chat_id()` на inline_query → `cbot::error`, `has_chat() == false`; `reply("hi", reply_keyboard{}.button("A").row().contact("Tel").resize())` → JSON содержит `"keyboard":[[{"text":"A"}],[{"text":"Tel","request_contact":true}]]` и `"resize_keyboard":true`; `reply("x", remove_keyboard())` → `"remove_keyboard":true`; `quote("x")` → `reply_parameters.message_id` равен id сообщения; `copy_to(9)` → метод `copyMessage` с `from_chat_id`, `message_id`, `chat_id:9`; `default_parse_mode = "HTML"` → `sendMessage` и `sendPhoto` содержат `parse_mode`, явно заданный не перезаписывается, `sendDice` поля не получает; **Review Focus 3:** `html("a<b & c>") == "a&lt;b &amp; c&gt;"`; `user_data<profile>()` без записи → `profile{}`, после `set_user_data` читается обратно; `tr("cbot.cancelled")` при `language_code = "ru"` → `Отменено.`, без `i18n` в сервисах — тоже работает.
- [x] **Шаг 2–4:** FAIL → реализовать → демо: `stats` на `c.db().incr("stats:messages")`, `echo` на `c.copy_to(c.chat_id())`, `start` на `c.tr`, везде убрать `*c.chat_id()` и `c.user() ? …` → оба `ctest` зелёные. Коммит `feat(context): services, throwing getters, markup, quote, copy_to, parse mode`.

### Task 14: FSM — кеш и одна запись

**Files:** Modify `context.cppm/.cpp`, `router.cpp`; Test `test_router.cpp`.

**Interfaces — Produces:**
```cpp
class fsm {
  template <enumeration E> net::task<void> set(E state);
  template <enumeration E, json::serializable T> net::task<void> set(E state, const T& data);
  template <enumeration E> net::task<bool> is(E state);
  net::task<std::string> current();
  template <json::serializable T> net::task<T> data();
  template <json::serializable T> net::task<void> set_data(const T& value);
  template <json::serializable T, std::invocable<T&> Fn> net::task<T> update(Fn f);
  net::task<void> clear();
};
template <class E> concept enumeration = std::is_enum_v<E>;   // replaces 7 copies of the requires-clause (T6)
```
Запись (состояние + данные) читается из KV не более одного раза на апдейт и живёт в контексте; каждая изменяющая операция — ровно одна запись в KV с TTL `services::dialog_timeout` (0 = без срока). Поле `expires` из записи и `fsm::default_ttl` удаляются. Ключ: `fsm:<chat>:<user>`.

- [x] **Шаг 1: тесты** (KV-обёртка, считающая вызовы): шаг диалога «прочитать данные, изменить, сменить состояние» — 1 `get` и 1 `set`; `set(s::age, form)` → `data<form>()` возвращает то же без нового `get`; состояние исчезает по TTL (`dialog_timeout = 1s`, ожидание 1100 мс); `clear()` удаляет ключ.
- [x] **Шаг 2–4:** FAIL → реализовать → зелёный. Коммит `refactor(fsm): cached record, single write, storage ttl`.

---

## Этап 4. Бот, диалоги, задачи

### Task 15: `config`, `dispatcher`, `bot`, `fake_bot`, модуль `cbot`

**Files:** Create `lib/src/app/config.cppm/.cpp`, `lib/src/app/bot.cppm/.cpp`, `lib/src/bot/dispatcher.cppm/.cpp`, `lib/src/cbot.cppm`, `lib/src/testing/fake_bot.cppm`; Modify `lib/src/tg/updates.cppm/.cpp`, `lib/CMakeLists.txt`, `bot/src/main.cpp`, `bot/CMakeLists.txt`, `bot/config.example.json`; Delete `bot/src/config.cpp`, `bot/src/config.cppm`, `lib/src/prelude.cppm`, `lib/tests/tg_fake.cppm`; Move `bot/tests/test_config.cpp` → `lib/tests/test_config.cpp`; Test новый `lib/tests/test_bot.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot {
enum class run_mode { polling, webhook };
struct config {
  std::string token;                 // CBOT_TOKEN wins
  run_mode mode = run_mode::polling;
  tg::webhook_config webhook = {};
  std::string storage = "memory";    // CBOT_STORAGE wins
  std::string parse_mode = {};       // "", "HTML", "Markdown", "MarkdownV2"
  int dialog_timeout_s = 600;
  std::string log_level = "info";    // debug | info | warn | error
  std::string ca_file = {};
};
template <std::derived_from<config> T = config> T parse_config(std::string_view json, const std::function<std::optional<std::string>(std::string_view)>& env);
template <std::derived_from<config> T = config> T load_config(const std::filesystem::path& path = "config.json");
void validate(const config& c);      // throws config_error; non-template, defined in config.cpp

class dispatcher {                   // per-chat ordering + context creation; sessions are added in task 16
 public:
  dispatcher(router& root, services& s);
  void push(tg::update u, std::string raw);
  std::size_t in_flight() const noexcept;
  net::task<bool> idle(std::chrono::milliseconds timeout);
  void shutdown();
};

class bot : public router {
 public:
  explicit bot(config cfg);
  explicit bot(std::string token);
  int run();
  tg::api& api();   storage::database& db();   const tg::user& me() const;
  jobs_t jobs;   i18n texts;   std::string cancel_command = "cancel";
  bot& on_startup(std::move_only_function<net::task<void>(bot&)> f);
  bot& on_shutdown(std::move_only_function<net::task<void>(bot&)> f);
  bot& migrate(std::vector<std::string> steps);
};
}
namespace cbot::testing {
struct sent { std::string method; std::string json; };
class fake_bot {                     // router + services over a fake transport and memory storage, own event loop
 public:
  fake_bot();
  cbot::router& routes();   cbot::services& env();   storage::database& db();
  void reply_with(std::string result_json);                 // queue a Bot API "result"; default: a minimal Message
  std::vector<sent> text(std::string text, std::int64_t chat = 1, std::int64_t user = 1);   // feed, run until idle, return what was sent
  std::vector<sent> press(std::string callback_data, std::int64_t chat = 1, std::int64_t user = 1);
  std::vector<sent> feed(tg::update u);
};
}
```
`validate`: пустой токен → `config: no bot token (set CBOT_TOKEN or "token")`; webhook без `https://`-URL; неизвестные `log_level`/`parse_mode`; `dialog_timeout_s < 0`. `load_config`: файла нет и `CBOT_TOKEN` задан → значения по умолчанию; файла нет и токена нет → `config_error` с путём. `bot::run()` (спека 3.1): уровень логов; loop и Ctrl+C (первый — перестать принимать и ждать обработчики ≤ 10 с, второй — немедленно); http/tls; `open_storage`; `migrate`; `get_me`; `set_bot_username`; `setMyCommands` (ошибка — предупреждение); `on_startup`; polling или webhook → `dispatcher::push`; при остановке — `dispatcher::shutdown`, `on_shutdown`. Возвращает 0/1, `config_error` и прочие — одной записью в лог, наружу не бросает. Ожидание остановки — на `net::event`, не опросом. `webhook_receiver` получает `std::stop_token`. Polling: один `catch (const cbot::error&)` c пробросом 401/404, сгенерированные `tg::get_updates/delete_webhook/set_webhook`, `update_id` из разобранного апдейта (D5). Модуль `cbot` реэкспортирует всё пользовательское: `bot`, `config`, `load_config`, `context`, `router`, `task`, `sleep`, `spawn`, `all`, `event`, `F`, `predicate`, `keyboard`, `reply_keyboard`, `remove_keyboard`, `input_file`, `sent_message`, `database`, `html`, `between` и `not_empty` (появляются в задаче 16), `media_kind`, `jobs_t`, `i18n`, `antiflood`, `deep_link`, namespace `tg`, `log`.

- [x] **Шаг 1: тесты:** `test_config.cpp` — прежние проверки на новый формат + `struct my : config { std::int64_t admin = 0; }` читает `admin`; `storage` из env побеждает файл; старый формат `"storage": {…}` → `config_error` с путём `storage`. `test_bot.cpp` на `fake_bot`: `routes().command("ping", [](context&) { return "pong"; })`, `text("/ping")` → один `sendMessage` c `pong`; два сообщения одного чата обрабатываются по порядку (первый обработчик спит 20 мс); `press("x")` без обработчика → `answerCallbackQuery`; `dispatcher::idle` возвращает `true` после завершения.
- [x] **Шаг 2–4:** FAIL → реализовать → `bot/src/main.cpp` переписать на `bot b(load_config(argc > 1 ? argv[1] : "config.json")); … return b.run();`; модули обработчиков — на `import cbot; using namespace cbot;`; `register_remind(router&)` берёт задачи из `c.bot().jobs` → оба `ctest` зелёные; ручная проверка: `bot/build/schannel/cbot.exe` с реальным токеном отвечает на `/start`, Ctrl+C завершает штатно. Коммит `feat(app): bot, config, dispatcher, fake_bot, cbot module`.

### Task 16: сессии и `ask`

**Files:** Modify `dispatcher.cppm/.cpp`, `context.cppm/.cpp`, `router.cppm/.cpp`, `app/bot.cpp`, `bot/src/handlers/signup.cppm`; Test новый `lib/tests/test_dialog.cpp`.

**Interfaces — Produces:**
```cpp
namespace cbot {
struct dialog_cancelled : error { enum class why { command, timeout, shutdown } reason; };
template <class T> struct ask_options {
  std::function<bool(const T&)> check = {};
  std::string retry = {};            // empty = tr("cbot.retry")
  markup keyboard = {};
};
inline constexpr auto between = [](auto lo, auto hi) { /* returns a predicate: lo <= v && v <= hi */ };
inline constexpr auto not_empty = [] { /* returns a predicate: !v.empty() */ };
class context {
  template <class T = std::string> net::task<T> ask(std::string question, ask_options<T> opts = {});
  net::task<std::size_t> choose(std::string question, std::vector<std::string> options);   // index of the pressed button
};
}
```
`T`: `std::string` (текст сообщения), целые и `double` (`from_chars`, всё сообщение целиком), `tg::message` (любое новое сообщение), агрегат с `callback_prefix`/сериализуемый (нажатие кнопки с этими данными; нажатие автоматически `answer`-ится). Неподходящий ввод или `check == false` → отправить `retry`, ждать дальше.

Механика (спека 4.1): обработчик выполняется в **сессии** (`shared_ptr`: `context`, корутина, `event` «завершилась или припарковалась», `std::deque<tg::update>` всех апдейтов сессии). Задача очереди ждёт этот `event`. Припаркованная сессия лежит в `waiters_[(chat, user)]` и не считается in-flight. Приход апдейта с тем же ключом, после middleware корня:
1. команда `cancel_command` → в сессию бросается `dialog_cancelled{command}`, отправляется `tr("cbot.cancelled")`, апдейт дальше не идёт;
2. другая зарегистрированная команда → `dialog_cancelled{command}` без сообщения, затем обычная маршрутизация;
3. иначе апдейт добавляется в deque сессии, становится текущим в её `context`, корутина возобновляется.
Таймаут `dialog_timeout` → `dialog_cancelled{timeout}`. `dispatcher::shutdown()` → `dialog_cancelled{shutdown}` во все припаркованные. Непойманный `dialog_cancelled` не считается ошибкой (`on_error` не вызывается). `ask` в апдейте без чата или пользователя → `cbot::error("ask needs a chat and a user")`. `bot::run` регистрирует `cancel_command` (если не пустая и пользователь не зарегистрировал свою): очищает FSM; отвечает `cbot.cancelled`, либо `cbot.nothing_to_cancel`, если не было ни диалога, ни состояния.

- [x] **Шаг 1: тесты** (`fake_bot`; обработчик `signup`: `name = ask(...)`, `age = ask<int>(..., {.check = between(1,150)})`, затем `reply(format("{} {}", name, age))`):
  - `/signup`, `Ann`, `30` → последний ответ `Ann 30`; между шагами `dispatcher::in_flight() == 0`.
  - `abc` и `200` на втором шаге → `That doesn't look right, please try again.`, диалог продолжается; затем `30` завершает.
  - `/cancel` посреди диалога → ответ `Cancelled.`, следующий текст идёт в `on_text`; деструктор локального объекта обработчика отработал.
  - `/ping` посреди диалога → отвечает `pong`, диалог прерван без сообщения.
  - `/unknowncmd` посреди `ask<std::string>` → возвращается как текст.
  - `dialog_timeout = 1s`: через 1100 мс следующий текст идёт в `on_text`.
  - `ask<press>` с клавиатурой: нажатие возвращает struct, отправлен `answerCallbackQuery`; текстовое сообщение вместо нажатия → `retry`.
  - `choose("?", {"A","B"})` → нажатие второй кнопки возвращает 1.
  - **Review Focus 2:** `const auto& first = c.msg(); co_await c.ask("?"); expect(first.text == "/signup")` — проходит.
  - **Review Focus 5:** пользователи 1 и 2 в чате 100 ведут диалоги одновременно, ответы не перепутаны; два сообщения пользователя, поданные подряд без ожидания (`feed` дважды, затем idle), приходят в два последовательных `ask` в порядке подачи.
  - `shutdown()` при двух припаркованных диалогах: обе корутины завершены, утечек нет (счётчик живых объектов в 0).
  - `ask` в обработчике `on_inline` → `cbot::error`, попадает в `on_error`.
- [x] **Шаг 2–4:** FAIL → реализовать → `signup.cppm` переписать на `ask` (≤ 15 строк), FSM-вариант сохранить в `lib/tests/test_router.cpp` → оба `ctest` зелёные. Коммит `feat(dialog): coroutine dialogs with ask/choose`.

### Task 17: сохраняемые типизированные задачи

**Files:** Modify `lib/src/bot/jobs.cppm/.cpp`, `app/bot.cpp`, `bot/src/handlers/remind.cppm`; Test `lib/tests/test_tools.cpp`.

**Interfaces — Produces:**
```cpp
class jobs_t {
 public:
  // in-memory closures: unchanged (run_once, run_repeating, run_daily, cancel(id))
  template <json::serializable T, class Fn> jobs_t& on(Fn handler);          // Fn: (bot&, T) -> task<>; one handler per T
  template <json::serializable T> net::task<std::string> after(std::chrono::seconds delay, const T& payload);   // -> job id
  template <json::serializable T> net::task<std::string> at(std::chrono::system_clock::time_point when, const T& payload);
  net::task<bool> cancel(std::string job_id);
  net::task<void> start(bot& owner, storage::database& db);                  // called by bot::run; loads and schedules
};
```
Запись: ключ `job:<id>` (`id` — 16 hex случайных символов), значение `{"type": qualified_name<T>, "payload": …, "run_at": <unix seconds>}`. `start`: `scan("job:")`, просроченные выполняются сразу. После успешного выполнения запись удаляется; обработчик бросил → лог, запись удаляется (без ретраев; гарантия «хотя бы один раз» — при падении процесса между выполнением и удалением). Тип без обработчика → `log::warn`, запись остаётся. Второй `on<T>` → `std::logic_error`. `after`/`at` до `start` → `cbot::error("jobs are available after the bot has started")`.

- [x] **Шаг 1: тесты:** `after(1s, reminder{…})` → обработчик вызван через ~1 с, ключ `job:*` удалён; запись с `run_at` в прошлом, созданная до `start`, выполняется при `start`; новый `jobs_t` на той же `database` (имитация перезапуска) подхватывает невыполненную задачу; `cancel(id)` → `true`, обработчик не вызван, повторный `cancel` → `false`; запись неизвестного типа остаётся после `start`; бросающий обработчик — запись удалена, цикл жив.
- [x] **Шаг 2–4:** FAIL → реализовать → `/remind` в демо на `reminder` + `jobs.on<reminder>` → зелёный. Коммит `feat(jobs): persistent typed one-shot jobs`.

### Task 18: уборка и приёмка

**Files:** Modify `lib/src/tg/api.cpp`, `api_core.cppm`, `antiflood.cpp`, `lib/src/tls/tls.cppm`, `lib/src/net/loop.cppm`, `bot/config.example.json`, `docs/superpowers/specs/2026-11-16-cbot-simple-api-design.md`; Test `test_tg_limits.cpp`, `test_tools.cpp`.

- [x] **Шаг 1: тесты:** после 1000 разных чатов и паузы дольше `group_interval` размер таблицы лимитера не превышает числа чатов, отправлявших за последний интервал (метод `api::tracked_chats()` для теста); то же для antiflood (`tracked_users`).
- [x] **Шаг 2:** очистка `chat_next_` и корзин antiflood при вставке (F3); `basic_tls_stream<E>` → класс `tls_stream` + `static_assert(tls_engine<default_engine>)` (T3); `run_driver` без параметра шаблона (T10); единые имена: `input_file::from_id/from_url/from_path/from_bytes` (F12).
- [~] **Шаг 3:** `bot/config.example.json` в новом формате; удалить из репозитория случайный файл `2026-11-16-124809-local-command-caveatthe-command-below-was-run-d.txt` — **только после подтверждения пользователя**.
- [x] **Шаг 4 (приёмка по спеке):** пример из раздела «Зачем» лежит как `lib/tests/test_example.cpp` и компилируется; `bot/src/main.cpp` ≤ 30 строк; `signup.cppm` ≤ 15 строк; в `remind.cppm` нет `from_chars`; `stats.cppm` использует `db().incr`; в `bot/` нет `config.cpp`; `grep -r "cbot.prelude\|c.kv()\|\.when(" lib bot` пуст; `ctest` зелёный в `lib/` и `bot/` (Windows); сборка и тесты на Linux (WSL или CI) — зелёные либо расхождения записаны.
- [x] **Шаг 5:** коммит `chore: phase 3 cleanup and acceptance`.

---

## Порядок и зависимости

1 → 2 → 3 (независима от 4–7, но раньше, чтобы последующие сборки шли быстрее) → 4 → 5 → 6 → 7 → 8 → 9 → 10 → 11 → 12 → 13 → 14 → 15 → 16 → 17 → 18. Задачи 4–7 и 8–12 между собой не пересекаются по файлам, но выполняются последовательно (одно рабочее дерево, inline).
