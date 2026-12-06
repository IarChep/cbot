---
description: "Одна точка входа `cbot::bot<^^roots>`, обработчики только в модулях, задания `[[=cbot::on::job]]`; простой API удалён; сделано 2026-12-06."
status: done
---

# Фаза 5a: одна точка входа, только модули — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом. Журнал — раздел «Журнал» в конце файла.

**Goal:** единственная точка входа `cbot::bot<^^корни>` (конфиг → `provide` → `run()`), обработчики —
только методы модулей; простой (линейный) API, задания-замыкания и наследование `app → bot → router`
удалены.

**Architecture:** нынешний класс `bot` (`lib/src/app/bot.cppm/.cpp`: шарды, хранилище, хуки, polling)
становится внутренним исполнителем `detail::runtime`; публичный `cbot::bot<Roots...>` — бывший `app`
(сканирование, `shard_set`, хуки шардов) поверх него. Роутер остаётся внутренней частью диспетчера, но
только со статическими таблицами модулей. Middleware и обработчик ошибок для всего бота — аннотации
модуля с `cbot::everywhere`; персистентные задания — метод модуля `[[=cbot::on::job]]`.

**Tech Stack:** C++26 (GCC 16.2.1, рефлексия P2996, аннотации P3394), модули, корутины `cbot::task`.

**Spec:** `docs/superpowers/specs/2026-12-05-cbot-phase5-i18n-entry-modules-only-design.md`, части B и C
(часть A — план 5b). Где план расходится со спекой — «Решения исполнителя».

## Для нового исполнителя (читать первым)

**Состояние (2026-12-05):** ветка `feat/phase4`, HEAD `9ad6508` (спека фазы 5; фаза 4 принята, `7baea59`).
`bot/cbot.db` — в старом формате (без слова пользователя `migrate_cbot_kv.sql` не запускать).

**Первое действие:** найти первую задачу с неотмеченными шагами, прочитать её «Files» и код. Перед
задачей 1 — полный `lib` + `bot` + `ctest` (`openssl`) — база в «Журнал».

**Окружение и подводные камни** — как в `CLAUDE.md` и плане 4e: `-j12`/`-j8`, сборки на
`/mnt/pmb/cbot-build`, `lib/tools/build.sh` при сбое ninja; тела корутин нешаблонных функций — в `.cpp`;
лямбды-корутины в `.cppm` нельзя (шаги `run_steps`); `inline` на членах с телом в интерфейсе (P1779);
`(x != ^^void) && y` — в скобках; под UBSan сравнение строк `define_static_string` в `static_assert` —
посимвольно; `-Wno-error=uninitialized` на файл, если TSan споткнётся о `__tu_has_violation`.

**Карта кода:**
- `lib/src/app/bot.cppm/.cpp` — `class bot : public router, public bot_base` (`run`, `on_startup`,
  `on_shutdown`, `migrate`, `settings`, `shard_hooks hooks_`); `serve`, `serve_shard` (порядок старта и
  остановки, `route_update`, `publish_commands`, копия роутера на шард `router::clone`).
- `lib/src/modules/app.cppm` — `template <auto... Roots> class app : public bot` (`provide<T>`, хуки,
  `found_report`); `lib/src/modules/inject.cppm` — `providers`, `shard_env`, `shard_set`.
- `lib/src/bot/router.cppm/.cpp` — публичная регистрация (`command`, `on_*`, `use`, `on_error`,
  `on_dialog_interrupted`, `add_help`), `dispatch`, `route`, `report_failure`, `publish_commands`,
  `use_modules`, `check_module_clashes`; `lib/src/bot/handler.cppm` — обработчики-лямбды и разбор
  аргументов команд (разбор нужен и таблицам модулей — проверить, что используется); `filters.cppm` —
  `predicate`, `F::…`; `antiflood.cppm/.cpp` — middleware `antiflood(rate, burst)`.
- `lib/src/bot/jobs.cppm/.cpp` — `jobs_t`: `run_once`/`run_repeating`/`run_daily` (замыкания), `on<T>`,
  `after`/`at`, `start`/`resume_stored`; `lib/src/bot/context.cppm` — `bot_base` (`jobs`, `texts`, `api`,
  `db`, `data`, `manager<T>`, `me`), `services`, `context::bot()`.
- `lib/src/modules/tables.cppm` — правила модулей; `on::middleware`/`on::error` — только своего модуля
  (`tables.cppm:215–240`); `lib/src/modules/annotations.cppm` — `cbot::on::*`.
- `lib/src/testing/fake_bot.cppm/.cpp` (`routes()`), `harness.cppm`.
- Старым API пользуются тесты (мест на файл, 2026-12-05): `test_router` 45, `test_dialog` 32,
  `test_tools` 16, `test_modules` 12, `test_handler` 10, `test_bot` 10, `test_bot_api` 7, `test_redis` 6,
  `test_manager` 3, `test_example` 3; демо-бот — `bot/src/main.cpp`, `bot/src/handlers/*`.

**Когда остановиться и спросить пользователя:** удаление требует убрать проверку, которую нельзя
выразить через модули (не «переписать», а «потерять»); решение противоречит спеке фазы 5 или «Решениям
пользователя» фазы 4, которые не отменены.

## Проверенные факты (2026-12-05)

- Таблицы модулей уже оборачивают обработчик в `on::middleware` и `on::error` его модуля
  (`tables.cppm:215–240`); диспетчер зовёт `router::dispatch` (`dispatcher.cpp`), роутер проверяет
  статические таблицы модулей раньше своих правил (`use_modules`).
- Шард ≠ 0 получает свою копию роутера (`bot.cpp:245`, `router::clone`) — без простого API копировать
  нечего: таблицы модулей статические.
- `jobs_t::on<T>(handler)` вызывает `handler(Owner&, T)`, `Owner` — то, что передано в `start()` (бот);
  персистентное задание выполняется на шарде `[[=cbot::shard_key]]`.
- `modules::providers::add<T>(factory)` делает объект на шард; `provide(obj)` ложится на него как
  `add<T>([obj] { return obj; })`.

## Решения исполнителя (на проверку пользователю)

1. **`cbot::bot<^^…>` строится из `app`**, а нынешний `bot` становится `cbot::detail::runtime`
   (не экспортируется). Сначала переименование с сохранением поведения (задача 2), удаление — в конце.
2. **`/help`** остаётся поведением библиотеки по `help_command` из конфига (как сейчас), а не встроенным
   модулем: у него нет настроек кроме имени, явный корень ничего не даст.
3. **`on_startup`/`on_shutdown`/`migrate` бота удаляются**: работа при старте и остановке — `start()`/
   `stop()` сервиса; миграции SQL — `co_await db.migrate(steps)` в `start()` сервиса (демо-бот так и
   делает). `c.bot()` удаляется; `c.jobs()` и `c.me()` (сведения о боте из `getMe`) — в `context`.
4. **antiflood** — встроенный модуль `cbot::antiflood` (класс с `[[=cbot::module("antiflood")]]` и
   `[[=cbot::on::middleware(cbot::everywhere)]]`, настройки `"modules": {"antiflood": {"rate": 3,
   "burst": 5}}`), подключается корнем `cbot::bot<^^demo, ^^cbot::antiflood>`. Состояние ведёрок — на
   шарде пользователя (как сейчас).
5. **`test_router` удаляется**, его проверки, которые относятся к модулям (порядок правил, middleware,
   ошибки, `/help`, кнопки, состояния), переносятся в `test_modules`; проверки только простого API
   (регистрация лямбд, предикаты `F::`) уходят вместе с ним — это и есть удаляемая функциональность.
   Счёт проверок до и после — в «Журнал» по каждому файлу.
6. **`harness` и `fake_bot`**: `harness<^^…>` получает `provide(obj)` и `config`; `fake_bot::routes()`
   удаляется, тесты диспетчера — через `harness`.

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски; коммиты с
  `Co-Authored-By`-строкой из системной подсказки; не пушить; субагентов не запускать.
- В публичном API после 5a нет: `router`, `app`, публичного не-шаблонного `bot`, обработчиков-лямбд,
  `predicate`/`F::`, `run_once`/`run_repeating`/`run_daily`, `jobs.on<T>`, `provide<T>(factory)`,
  `on_startup`/`on_shutdown`/`migrate`, `context::bot()` (проверка grep'ом в задаче 8).
- Диспетчер — без стирания типов и виртуальных вызовов на пути выбора обработчика (как C.6 фазы 4);
  `bench_dispatch` не медленнее нынешнего ни в одном виде (замер в задаче 9).
- Санитайзеры — критерий приёмки: ASan, UBSan, LSan, TSan (N = 1 и 4), hardened — 0 отчётов.

## Review Focus

1. Middleware `everywhere` двух модулей и middleware модуля вокруг одного обработчика — порядок
   предсказуем (по `priority`, затем имени; свой — внутри общих) и одинаков при N = 1 и 4 (задача 3).
2. Ошибка в обработчике модуля без своего `on::error` — уходит в `on::error(everywhere)`; ошибка внутри
   самого `on::error(everywhere)` — в лог, не наружу (задача 3).
3. Задание типа без обработчика `on::job` — ошибка компиляции в `after`, а не тихая потеря при
   срабатывании; два обработчика одного типа — ошибка компиляции (задача 4).
4. Ответ на `ask()` проходит через middleware `everywhere` так же, как сейчас через `b.use` (задача 3).
5. Перенос тестов не теряет проверок: число проверок каждого файла до и после — в «Журнал» (задача 7).

---

### Task 1: база и инвентарь

**Files:** —

- [x] **Шаг 1.** Полный `lib` + `bot` + `ctest` (`openssl`) — база в «Журнал».
- [x] **Шаг 2.** Инвентарь удаляемого: grep по `lib/src`, `lib/tests`, `bot/` для каждого имени из Global
  Constraints (число мест на файл) — в «Журнал»; это чек-лист задачи 8. Число проверок («N checks») каждого
  теста из списка карты кода — в «Журнал» (база для решения 5).

### Task 2: `cbot::bot<^^…>` и `detail::runtime`

**Files:** Modify `lib/src/app/bot.cppm/.cpp` (`bot` → `detail::runtime`, без публичных баз),
`lib/src/modules/app.cppm` (`app` → `bot`, `provide(obj)`), `lib/src/modules/inject.cppm` (`providers`),
`lib/src/testing/harness.cppm` (`provide`, `config`), все места `app<…>`/`bot b(…)` в `lib/` и `bot/`;
Test `lib/tests/test_entry.cpp` (`cbot_test(test_entry SHARDS)`).

**Interfaces — Produces:**
```cpp
template <auto... Roots> class bot {           // cbot::bot<^^demo>
 public:
  explicit bot(config cfg);
  template <class T> bot& provide(T obj);      // copyable; const T& in constructors, a copy per shard
  int run();                                   // as detail::runtime::run(): 0 clean stop, 1 error
  const config& settings() const noexcept;
};
template <class T> harness& harness<Roots...>::provide(T obj);   // before the first send
```

- [x] **Шаг 1: RED** `test_entry`: `cbot::bot<^^e2e>` строится из `cbot::config` (токен `0:test`) без сети;
  `provide(cli{.flag = true})` — модуль получает `const cli&` с `flag`, на каждом шарде своя копия (адреса
  различны при N = 4); тип, который просит конструктор и никто не дал, — `config_error` с именами модуля и
  типа; `harness<^^e2e>` с `provide` — то же.
- [x] **Шаг 2: GREEN.** Публичный `cbot::bot` пока сохраняет простой API через внутренний роутер
  (временно: удаляется в задаче 8), чтобы демо-бот и тесты собирались. Коммит `feat(app): cbot::bot<^^…>
  entry point, provide(obj); the runtime is internal`.

### Task 3: `everywhere` — middleware и ошибки для всего бота; antiflood модулем

**Files:** Modify `lib/src/modules/annotations.cppm` (`everywhere_t everywhere`; `on::middleware(…)`,
`on::error(…)` с областью), `lib/src/modules/rules.cppm`, `lib/src/modules/tables.cppm`,
`lib/src/bot/router.cpp`/`dispatcher.cpp` (общие middleware и ошибки модулей вокруг каждого обработчика и
ответа на `ask`), `lib/src/bot/antiflood.cppm/.cpp` (модуль `cbot::antiflood`); Test `test_modules.cpp`
(раздел «everywhere»), `test_tools.cpp` (antiflood).

**Interfaces — Produces:** `[[=cbot::on::middleware(cbot::everywhere)]] task<> f(context&, next)`,
`[[=cbot::on::error(cbot::everywhere)]] task<> g(context&, std::exception_ptr)`; модуль
`struct [[=cbot::module("antiflood")]] cbot::antiflood` с `config {double rate = 3.0; int burst = 5;}`.

- [x] **Шаг 1: RED** (стенд, N = 1 и 4): два модуля с `middleware(everywhere)` (priority 1 и 0) и третий со
  своим `middleware` — журнал вызовов `[mw1, mw0, own, handler]` для обработчика третьего модуля и
  `[mw1, mw0, handler]` для других; ответ на `ask()` проходит `[mw1, mw0]`; обработчик бросает — модуль без
  своего `on::error` → `on::error(everywhere)`; бросает сам `on::error(everywhere)` — лог, стенд жив;
  `cbot::bot<^^demo, ^^cbot::antiflood>` с `"modules": {"antiflood": {"rate": 1, "burst": 2}}` — третье
  сообщение подряд от пользователя отброшено. Два `on::error(everywhere)` — ошибка компиляции (один на бот).
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): middleware and errors for every handler (everywhere);
  antiflood as a module`.

### Task 4: задания — `on::job`, `job_context`, `c.jobs()`, `daily`

**Files:** Modify `lib/src/modules/annotations.cppm` (`on::job`), `lib/src/modules/rules.cppm`,
`lib/src/modules/tables.cppm` (таблица «тип задания → обработчик»), `lib/src/bot/jobs.cppm/.cpp`
(`job_context`, планирование без `on<T>`), `lib/src/bot/context.cppm` (`jobs()`, `me()`),
`lib/src/modules/inject.cppm` (параметр `cbot::jobs&` для сервисов), `lib/src/core/gen.cppm` (`daily`);
Test `test_bot.cpp` (раздел заданий), `test_gen.cpp` (`daily`), `compile_fail/job_*.cpp`.

**Interfaces — Produces:**
```cpp
[[=cbot::on::job]] task<> fire(cbot::job_context& j, reminder r);   // a module method; one per job type
task<std::string> context::jobs().after(std::chrono::seconds d, const T& job);   // T has an on::job handler
class job_context { public: tg::api& api(); storage::database& db(); template <entity_type E> manager<E>& manager();
                    jobs_t& jobs(); std::size_t shard() const; };
async_generator<std::size_t> daily(std::chrono::seconds utc_time_of_day);   // as every(), fixed UTC times
```

- [x] **Шаг 1: RED.** Задание `reminder{chat, text}` с `[[=cbot::shard_key]]`, обработчик — метод модуля:
  срабатывает на шарде своего чата (N = 4), переживает пересоздание бота на `sqlite:` файле (запись в
  коллекции, повторный старт — сработало); `compile_fail`: `after` с типом без `on::job`; два `on::job` на
  один тип. `daily` с ручным временем (`use_manual_time`): тики в заданное время суток.
- [x] **Шаг 2: GREEN.** Коммит `feat(jobs): job handlers are module methods (on::job); daily()`.

### Task 5: демо-бот на модулях

**Files:** Modify `bot/src/main.cpp` (вид B.1 спеки: свой разбор `--config`, `load_config`, `provide`,
`run`), `bot/src/handlers/*` → модули `bot/src/modules/{start,ping,stats,edit,remind,echo}.cppm/.cpp`,
`bot/CMakeLists.txt`, `bot/tests/test_demo.cpp`; миграции демо — `start()` сервиса.

- [x] **Шаг 1.** `test_demo` покрывает каждую команду бывших `handlers` (как раньше — по одной проверке
  ответа на каждую), N = 1 и 4; бот собран; офлайн `unshare -rn` с `config.example.json` и
  `CBOT_TOKEN=1:x` доходит до сети; в `bot/` нет `register_`, `b.command`, `b.use`, `on_error`. Коммит
  `feat(bot): the demo bot on modules only; main as cbot::bot<^^demo>`.

### Task 6: `context` без `bot()`, стенд без `routes()`

**Files:** Modify `lib/src/bot/context.cppm/.cpp` (`bot()` → удалить; `jobs()`, `me()` есть с задачи 4),
`lib/src/testing/fake_bot.cppm/.cpp` (`routes()` — оставить временно для задачи 7, пометить
устаревшим), места `c.bot()` в `lib/` (15 мест на 2026-12-05).

- [x] **Шаг 1.** Сборка без `context::bot()`; тесты, что его звали, — на `c.jobs()`/`c.me()`/DI. Коммит
  `refactor(bot): context without bot(); jobs() and me()`.

### Task 7: тесты библиотеки — на модули и стенд

**Files:** Modify `lib/tests/{test_dialog,test_tools,test_modules,test_handler,test_bot,test_bot_api,
test_redis,test_manager,test_example}.cpp`; Delete `lib/tests/test_router.cpp` (решение 5), его модульные
проверки — в `test_modules.cpp`; `lib/CMakeLists.txt`.

- [x] **Шаг 1.** По одному файлу: сценарии простого API → модули в своём namespace теста + `harness`;
  число проверок до/после — «Журнал» (меньше — только с перечнем удалённых проверок простого API);
  `test_example` — пример спеки «Зачем» на модулях. После каждого файла — его цель зелёная (N = 1 и 4).
  Коммиты по файлу: `test: <file> on modules`.

### Task 8: удаление старого API

**Files:** Modify/Delete `lib/src/bot/router.cppm/.cpp` (регистрация, `clone`, `predicate`-правила →
внутренний маршрутизатор только по таблицам модулей), `lib/src/bot/handler.cppm` (лямбды; разбор
аргументов, нужный таблицам, — остаётся), `lib/src/bot/filters.cppm`, `lib/src/bot/jobs.cppm/.cpp`
(замыкания, `on<T>`), `lib/src/app/bot.cppm/.cpp` (`on_startup`, `on_shutdown`, `migrate`, копия роутера),
`lib/src/modules/app.cppm` (временный простой API), `lib/src/testing/fake_bot.*` (`routes()`),
`lib/src/cbot.cppm` (экспорты).

- [x] **Шаг 1.** Удалить; чек-лист задачи 1 (grep каждого имени) — пусто во всех трёх деревьях; полный
  `lib` + `bot` + `ctest` зелёные. Коммит `refactor!: remove the simple API: router, lambda handlers,
  filters, closure jobs, app`.

### Task 9: документ, бенч, приёмка

**Files:** Create `docs/entry-point.md` (порядок `run()`, `provide`, `everywhere`, задания); Modify
`docs/managers.md`, `docs/services.md` (примеры), `CLAUDE.md`, спека фазы 5 («Порядок работ», 5a), память.

- [x] **Шаг 1: бенч** `bench_dispatch` (`openssl-release`, база — сборка на коммите задачи 1, тот же заход,
  `uptime`, `GLIBC_TUNABLES` из `CLAUDE.md`): ни один вид не медленнее; итог — «Журнал».
- [x] **Шаг 2: приёмка H.6.** `openssl`, `openssl-asan`, `openssl-tsan` (с `_n4`), `openssl-hardened`: все
  тесты, 0 отчётов; бот собран, `ctest` зелёный. Коммит `chore(5a): acceptance`.

## Журнал

- 2026-12-05. План написан от кода на `9ad6508`. Решения исполнителя 1–6 — на проверку пользователю.
- Задача 1 (2026-12-05). База — приёмка 4e на `7baea59` (код `lib/`, `bot/` с тех пор не менялся,
  `git diff --stat 7baea59 HEAD -- lib bot` пуст): `lib` 116/116 в `openssl`, `-asan`, `-tsan`,
  `-hardened`, 0 отчётов; бот 2/2. Инвентарь старого API (мест на файл, grep по `router`, `app<`,
  `.command(`/`.on_*(`/`.use(`, `predicate`, `F::`, `run_once`/`run_repeating`/`run_daily`, `jobs.on<`,
  `provide<`, `on_startup`/`on_shutdown`/`.migrate(`, `.bot()`, `routes()`): `lib/src` — `router.cppm` 60,
  `router.cpp` 46, `filters.cpp` 32, `filters.cppm` 30, `fake_bot.cpp` 11, `jobs.cppm` 10, `context.cppm` 10,
  `app/bot.cpp` 9, `jobs.cpp` 7, `app/bot.cppm` 6, `modules/app.cppm` 5, `dispatcher.cppm` 5, `harness.cppm`
  4, `fake_bot.cppm` 4, `inject.cppm` 3, `cbot.cppm` 3, `dispatcher.cpp` 3, ещё по 1–2 в `tables`, `scan`,
  `handler`, `context.cpp`, `antiflood.*`, `rules`, `annotations`, `keyboard`, `roles`, `config_check`,
  `loop.*` (часть — ложные: `db.migrate(` хранилища остаётся, слово «router» в комментариях);
  `lib/tests` — `test_router` 61, `test_dialog` 40, `test_tools` 28, `test_modules` 19, `test_handler` 12,
  `test_bot` 11, `test_bot_api` 9, `test_redis` 6, `test_example` 5, `test_manager` 4, `test_database` 4
  (`db.migrate` — остаётся), `test_services` 2, 6 `compile_fail/service_*` (`app<` → `bot<`); `bot/src` —
  `main.cpp` 3 и все `handlers/*`. Проверок до переноса (N = 1; при N = 4 столько же): `test_router` 53,
  `test_dialog` 61, `test_tools` 40, `test_modules` 72, `test_handler` 22, `test_bot` 12, `test_bot_api` 26,
  `test_redis` 23, `test_manager` 73, `test_example` 4, `test_database` 31, `test_services` 30,
  `test_storage_core` 44.
- Задача 2 (2026-12-05). `class bot` → `cbot::detail::runtime` (`app/bot.cppm/.cpp`, поведение то же,
  простой API пока через его `router`); `template <auto... Roots> class app` → `cbot::bot` (наследует
  `detail::runtime` до задачи 8), `provide(T obj)` (копия на шард через `providers::add<T>`), старый
  `provide<T>(factory)` оставлен до задачи 8. Ruling (отступает от плана): стенд получает свои объекты
  **в конструкторе** — `harness<^^…>(options, objs...)`, а не методом `provide` после: наборы шардов
  создаются в конструкторе стенда, метод опоздал бы; `config` стенду не понадобился (`modules_json`/
  `services_json` в `harness_options` уже есть). Пользователи переименования: `test_modules`,
  `test_example`, 6 `compile_fail/service_*` (`cbot::bot<…>`), демо `main.cpp` и `handlers/remind`.
  `test_entry` 6 (N = 1 и 4: своя копия объекта на каждом шарде; не данный тип — `config_error` с именами
  модуля и типа). Полный `lib` 115/115 (без `network`), бот 2/2; ASan и TSan (`test_entry`, `test_modules`,
  `test_services`) — 7/7, 0 отчётов.
- Задача 3 (2026-12-05). `cbot::everywhere`; `on::middleware`/`on::error` стали вызываемыми константами
  (`middleware(cbot::everywhere)`, как `on::media(kind)`); `rules::is_everywhere`; `tables`:
  `method_of_kind` — только свои (не `everywhere`), `everywhere_of` собирает общие в порядке модулей,
  два `on::error(everywhere)` — ошибка компиляции (`clash`, `compile_fail/everywhere_two_errors`);
  `module_rules::middleware/error/error_module`. Роутер: общие middleware модулей — в той же цепочке
  `next::chain` после `b.use` (указатели на функции, без объектов со стиранием типа на обновление;
  выключенные модули пропускаются), значит и ответ на `ask()` (тот же `dispatch(ctx, last)`); ошибку берёт
  `on::error(everywhere)` раньше `on_error` простого API (`module_error`), сбой его самого — в лог.
  **Ruling (уточняет решение 4):** antiflood — модуль `cbot::antiflood` (`config {rate, burst}`, проверка
  в конструкторе) и сервис шарда `cbot::flood_buckets` (подтягивается из конструктора модуля): ведёрко
  пользователя — в сервисе шарда `shard_of(user)`, вызов — `on_shard` (как раньше, но без общего состояния
  через `shared_ptr`); обратный вызов `on_drop` не перенесён — отброшенное обновление просто не доходит до
  обработчика. Тесты antiflood перенесены в `test_antiflood` (6: N = 1 и 4 — по 3); из `test_tools` ушли 2,
  из `test_bot` — 1 и строка `use(antiflood(...))` в тесте порядка чатов (проверка порядка осталась).
  Найдено тестом: забытые ведёрки чистятся на следующем `take` своего шарда — при N = 4 после паузы нужен
  пользователь на каждом шарде. Демо-бот: `cbot::bot<^^demo, ^^cbot::antiflood>`. `test_modules` 82 (+10),
  `test_tools` 38, `test_bot` 11; полный `lib` 117/117 (без `network`), бот 2/2; ASan и TSan (`test_modules`,
  `test_antiflood`, `test_tools`, `test_bot`, `test_dialog`) — 10/10, 0 отчётов.
- Задача 4 (2026-12-05). `on::job` (вид `kind::job`, не правило выбора; проверка сигнатуры `(job_context&,
  T)` → `task<>`); `job_context` (`api`, `db`, `manager<E>`, `jobs`, `shard`) и `context::jobs()` — в
  `context.cppm`; `jobs_t::on_job<T>(f)` и `modules::register_module_jobs(set, services&)` — `cbot::bot` и
  стенд регистрируют обработчики модулей на планировщике каждого шарда при создании его набора
  (`detail::run_module_job`: модуль выключен — лог). **Ruling (отступает от плана и Review Focus 3):**
  «тип задания без `on::job` — ошибка компиляции в `after`» невозможна: `after<T>` компилируется в коде
  модуля, который не знает корней бота; вместо этого `at`/`after` бросают `cbot::error` сразу при
  планировании («no handler for job type …»), задание не теряется молча при срабатывании. Два `on::job` на
  один тип — ошибка компиляции (`tables::clash`, `compile_fail/job_two_handlers`). **Найдено (гонка):**
  шард 0 оповещает остальные до своего `hooks_.start`, и они копируют прототип планировщика (`fork_of`),
  пока шард 0 регистрировал бы в него обработчики — поэтому обработчики `on_job` живут в своих таблицах
  планировщика (`module_typed_`, `module_keys_`), которые `fork_of` не копирует; поиск — сначала свои,
  затем `typed_`. `daily(utc_time_of_day)` — в `cbot.bot.jobs` рядом с `next_daily` (ядро не зависит от
  заданий), а не в `core/gen`. Тесты — отдельный `test_jobs` (7: задание на шарде своего чата при N = 1 и
  4; отказ типа без обработчика; переживает пересоздание бота на sqlite-файле — стенд вызывает
  `resume_stored()` на шарде 0, как бот; `daily`). Найдено в тесте: при одном шарде цикл `fake_bot` крутится
  только внутри его вызовов — ожидание через `t.bot().run(sleep(...))`. Полный `lib` 119/119 (без `network`), бот 2/2;
  ASan и TSan (`test_jobs`, `test_bot`, `test_modules`) — 0 отчётов.
- Задача 5 (2026-12-05). `bot/src/handlers/*` удалены; модули: `demo.basics` (`start`, `ping`, `echo` с
  `priority(-1)`, `errors` с `on::error(everywhere)` вместо `b.on_error`), `demo.stats` (`on::middleware
  (everywhere)` вместо `b.use`), `demo.remind` (`on::job` вместо `jobs.on<T>`), `demo.edit` (`make_png`
  экспортирована для `test_png`). `main.cpp` — вид B.1: свой разбор `--config <path>`/`<path>`,
  `load_config`, `cbot::bot<^^demo, ^^cbot::antiflood>`, `run()`. Ruling: текст `/start` — пока текст модуля
  `struct texts` на русском (английский вариант через `i18n` ушёл вместе с `register_start`; переводы
  вернутся в 5b через Fluent); `provide` демо-боту не понадобился. Миграций SQL у демо нет — пример
  `db.migrate` в `start()` сервиса — в `docs/entry-point.md` (задача 9). `test_demo` 36 (N = 1 и 4, по
  проверке на каждую бывшую команду), `test_png` 7; офлайн `unshare -rn ... --config config.example.json`
  доходит до сети, лог: «found 12 module(s) …; 3 service(s) …». В `bot/` нет `register_`, `b.command`,
  `b.use`, `on_error`.
- Задача 6 (2026-12-05). `context::bot()` удалён (вызовов в коде уже не было — только определение и
  комментарии); `context::me()` (сведения о боте из `getMe`; вне работающего бота — `cbot::error`);
  `c.jobs()` — с задачи 4. `fake_bot::routes()` оставлен до задачи 7. Полный `lib` 119/119, бот 2/2.
- Задача 7 (2026-12-05). Тесты на модулях и стенде, проверок до → после: `test_example` 4 → 4,
  `test_manager` 73 → 73, `test_bot_api` 26 → 26, `test_bot` 11 → 11 (N = 1 и 4), `test_handler` 22 → 22,
  `test_redis` — без изменений (совпадения инвентаря — `command()` конвейера Redis), `test_tools` 38 → 23,
  `test_dialog` 61 → 55, `test_modules` 82 → 75, `test_router` 53 → `test_routing` 43. Удалённые проверки —
  только удаляемого API: задания-замыкания (6), предикаты `F::` (9 в `test_tools`, 1 в роутере), копии
  роутера (2), фильтр команды (2) и `filter()` бота поверх модулей (2), подроутеры (3), `c.dialog_id`/
  `dialog_name` (4) и проверка имени обработчика при старте (2), «простой API рядом с модулями» (4),
  конфликт команды модуля с простым API (1), два обработчика одного типа кнопки / один id у двух типов (2;
  у модулей — ошибки компиляции). Смысл одной изменён: «второй `on<T>` — ошибка» → «повторный `on_job`
  заменяет» (`compile_fail/job_two_handlers` ловит два `on::job`). Стенд: `/help` по умолчанию (как бот),
  `publish_commands()`, опции `bot_username`, `dialog_timeout`. Найдено: имена пространств тестов
  сталкиваются с именами `cbot` при `using namespace cbot` (`guard`, `fsm`) — переименованы. Полный `lib`
  119/119 (без `network`), бот 2/2; в тестах нет старого API (grep пуст).
- Задача 8 (2026-12-06). Удалено: публичный `router` (регистрация `command`/`on_*`/`use`/`on_error`/
  `on_dialog_interrupted`/`filter`/`include`, `clone`, `generation`) — остался `cbot::detail::router`:
  статические таблицы модулей и две команды библиотеки (cancel, help), `publish_commands`, `dispatch`,
  `route`, `report_*`; `predicate`/`F::` (`filters` — только `media_kind`, `kind_of`, `deep_link`); класс
  `handler` и построители лямбд (`handler.cppm` — разбор аргументов для таблиц); `c.dialog_id`,
  `dialog_name`; `jobs_t::run_once/run_repeating/run_daily`, `on<T>`, `start(owner, store)`, `fork_of`,
  `set_owner`; у `detail::runtime` — база `router`, `on_startup`/`on_shutdown`/`migrate`, копия роутера на
  шард; `bot_base::jobs`; старый `provide<T>(factory)`; `fake_bot::routes()`. Один роутер на бот,
  общий для шардов (готов до оповещения шардов 1…N−1, дальше только читается); планировщик — свой у
  каждого шарда (`shard_parts::jobs`), обработчики `on::job` регистрируются в нём при старте шарда — гонки
  задачи 4 с прототипом больше нет. **Ruling (спека B.2 «ни от чего публичного не наследуется»):**
  `cbot::bot` наследует `detail::runtime` закрыто (`using run`, `using settings`), проверка
  `static_assert(!is_convertible_v<bot*, runtime*>)` в `test_modules`; параметр конструктора `bot_base&`
  (поле `shard_env::bot`) убран — им никто не пользовался, нужное есть параметрами (`tg::api&`,
  `storage::database&`, менеджеры, сервисы) и в `context` (`me()`); цена ошибки — вернуть один параметр
  DI. **Ruling (решение 6):** `fake_bot` настраивает свой роутер из `fake_bot_options` (`modules`,
  `help_command`, `bot_username`) один раз до старта шардов и даёт `publish_commands(mods)`; копий по
  шардам и `refresh_routes` больше нет. **Ruling (бенч):** `bench_dispatch` на простом API удалён,
  `bench_modules` (те же виды, обновления и порядок правил на таблицах модуля) переименован в
  `bench_dispatch`; задача 9 сравнивает его с обоими бенчами сборки задачи 1. Проверка имён хуков
  прерванных диалогов при старте (`check_dialog_hooks`) ушла: у модулей хук — указатель на метод
  (`on_interrupted<&f>`), опечатка — ошибка компиляции. Тесты: `test_tools` — `attach` + `resume_stored`
  вместо `start(owner, store)` (23 → 23), `test_modules` 75 → 75. Grep чек-листа задачи 1 по `lib/src`,
  `lib/tests`, `lib/bench`, `bot/` — только ложные совпадения (`c.command()`, `detail::router`,
  `event_loop::run_once`). Полный `lib` 119/119 (без `network`), бот 2/2.
- Задача 9 (2026-12-06). **Найдено (пробел спеки C.2):** параметр конструктора для планирования заданий
  сервисом не был сделан в задаче 4 — добавлен `cbot::jobs_t&` (`shard_env::jobs`, `4bf5dca`; RED: сервис
  получал `config_error`, GREEN: `test_jobs` 7 → 9, N = 1 и 4). **Ruling:** имя параметра — `cbot::jobs_t&`
  (имя типа планировщика), а не `cbot::jobs&` спеки: `jobs` — уже имя доступа `c.jobs()`, псевдоним того
  же имени в `cbot::` сталкивался бы с пространствами и переменными пользователя под `using namespace
  cbot`; цена — переименование одного типа. Спека поправлена (C.2: имя, отказ задания без обработчика при
  планировании, `daily(9h)` вместо строки; B.1: `cfg.storage = std::string("memory")` — у `config::storage`
  нет поля `default_role`). Документы: `docs/entry-point.md` (новый: шаги, порядок `run()` по коду,
  `everywhere`, задания, стенд); `docs/services.md` (параметры конструктора: без `bot_base&` и
  `provide<T>`, с `jobs_t&`), `docs/managers.md`, `docs/storage-providers.md` (`cbot::bot`); `CLAUDE.md`.
  **Бенч** (`openssl-release`, один заход 11:31, `uptime` load 4.4→4.2, `GLIBC_TUNABLES` из `CLAUDE.md`,
  6 кругов вперемешку; база — сборка `86717d9` в отдельном worktree): медианы нс/обновление —
  command: простой API 2411, модули 2350, HEAD 2247; button: 4058, 4088, 3961; state: 2504, 2476, 2401;
  text: 2507, 2455, 2436. `instructions:u` на вид (весь прогон): HEAD меньше обеих баз в каждом виде
  (command 688.5 M против 695.3/689.8, button 932.0 против 944.6/933.6, state 707.9 против 715.2/709.5,
  text 726.2 против 738.1/728.2). Ни один вид не медленнее. **Приёмка H.6:** `openssl`, `openssl-asan`,
  `openssl-tsan` (с `_n4`), `openssl-hardened` — по 119/119 (без `network`), отчётов санитайзеров 0
  (grep `LastTest.log`); бот собран, 2/2. Самопроверка всей ветки 5a (субагентов нет по правилу
  пользователя): найдено и исправлено в документе — ошибка обработчика без `on::error` уходит в лог без
  ответа (ответ «что-то пошло не так» — только при таймауте обработчика), как и до 5a.
