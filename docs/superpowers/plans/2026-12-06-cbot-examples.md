---
description: "Примеры cbot в lib/examples (9 тем) и бот-витрина из их модулей; офлайн-тесты на harness."
status: done
---

# Примеры cbot и бот-витрина — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует выполнять
> инлайн, без субагентов). Шаги — чекбоксы `- [ ]`; отмечать их и коммитить вместе с кодом.

**Goal:** `lib/examples/`: девять коротких ботов, каждый про одну особенность cbot, и бот-витрина с меню,
собранный из их модулей; каждый запускается с `CBOT_TOKEN` и проверяется офлайн в ctest.

**Architecture:** пример — C++-модуль `examples.<name>` (пространство имён `examples::<name>`), его
`main.cpp` и тест на `cbot::testing::harness`. Витрина — модуль `examples.showcase`, который
`export import`-ит все примеры и добавляет меню; её `main` сканирует пространство имён `examples`.
Сборка — `lib/examples/CMakeLists.txt` с функцией `cbot_example(<name>)`, под опцией `CBOT_BUILD_EXAMPLES`.

**Tech Stack:** C++26 (GCC 16, рефлексия, модули), cbot (`import cbot;`), CMake 4 + Ninja, ctest.

**Spec:** `docs/superpowers/specs/2026-12-06-cbot-examples-design.md` (читать целиком: «Решения
пользователя» не переспрашивать).

## Global Constraints

- Читатель — разработчик, впервые пишущий бота на cbot; модуль примера — один-два экрана, ориентир до
  ~100 строк кода без пустых строк и комментариев; превышение — только с причиной в «Журнале».
- Комментарии в модуле примера объясняют **особенность cbot**, а не синтаксис C++.
- Названия, тексты, ответы ботов, README — на английском; проза плана и журнал — на русском.
- Запуск: `CBOT_TOKEN=<token> ./example_<name>`; ничего, кроме `CBOT_TOKEN`, для запуска не нужно
  (хранилище по умолчанию `sqlite:cbot.db`; никаких Postgres/Redis).
- `/start` — только у витрины. Команды, типы кнопок, состояния, имена модулей и сервисов уникальны на все
  примеры (иначе витрина не скомпилируется).
- Библиотеку ради примеров не менять. Упёрлись в недостаток библиотеки — запись в «Журнал», не обход.
- Пример `texts` — без перевода (решение пользователя 9).
- GCC 16 (`docs/dev/gotchas.md`): тела корутин — только в `<name>.cpp` (implementation unit), не в
  `.cppm`; синхронные обработчики можно определять прямо в `.cppm`. Лямбда-корутины в интерфейсе запрещены.
- Против Telegram ничего не запускать без разрешения пользователя; приёмка офлайн.
- Окружение, сборка, кадр сборок — `docs/dev/build.md` (`tools/build.sh`, `-j12` для `openssl`, `-j8`
  для санитайзеров; сообщение CMake «Disagreement of the location of the 'std' module» безвредно).

## Review Focus

1. **Запуск без токена** — понятная ошибка конфига и код выхода 1, а не исключение со стеком.
   Тест: ctest `example_hello_no_token` (задача 1).
2. **Пример внутри витрины ведёт себя как отдельно** — команда каждого примера работает в витрине
   (задача 10, `test_showcase`).
3. **Нажатие пункта меню посреди диалога** (`/signup`, затем кнопка меню) — диалог отменяется, меню
   отвечает, «неверный формат» не приходит (поведение `ecbd758`). Тест в задаче 10.
4. **Неверный ввод в `/remind`** (0, отрицательное, больше суток, без текста) — подсказка формата, задание
   не ставится. Тест в задаче 6.
5. **Несколько шардов** — тесты примеров идут и с `CBOT_TEST_THREADS=4` (`_n4`), счётчик `services`
   точен при четырёх шардах. Тесты на виртуальном времени явно задают `threads = 1`. Задачи 1 и 7.

---

## Структура файлов

```
lib/CMakeLists.txt                 + option CBOT_BUILD_EXAMPLES, add_subdirectory(examples)
lib/examples/CMakeLists.txt        cbot_example(<name>), цели всех примеров и витрины
lib/examples/README.md             как собрать и запустить, порядок чтения, строка на пример
lib/examples/<name>/<name>.cppm    export module examples.<name>; namespace examples::<name>
lib/examples/<name>/<name>.cpp     module examples.<name>; тела корутин (если есть)
lib/examples/<name>/main.cpp       точка входа
lib/examples/<name>/test_<name>.cpp офлайн-тест на harness
lib/examples/showcase/...          то же для витрины
```

Общая форма `main.cpp` (у `buttons` и `showcase` — ещё секрет кнопок, задачи 4 и 11):

```cpp
import std;
import cbot;
import examples.hello;

int main() try {
  return cbot::bot<^^examples::hello>(cbot::load_config()).run();  // CBOT_TOKEN from the environment
} catch (const cbot::config_error& e) {
  cbot::log::error("{}", e.what());
  return 1;
}
```

Общая форма теста: `import std; import cbot; import cbot.testing; import cbot.testing.harness; import
examples.<name>;`, проверки `expect(cond, "what")`, в конце `return finish();` (как `lib/tests/*.cpp`).
API стенда: `t.user(id).send(text)`, `t.user(id).press(T{...})`, `t.user(id).press("text")`,
`t.replied(part)`, `t.last()`, `t.silent()`, `t.advance(d)`, `t.bot().settle()`, опции
`{.threads, .storage, .modules_json, .virtual_time}` (`lib/src/testing/harness.cppm`). Фейковый
пользователь `id` приходит с `first_name = "User<id>"` (`lib/src/testing/fake_bot.cpp:258`).

---

### Task 1: Каркас и `hello`

**Files:**
- Modify: `lib/CMakeLists.txt` (после блока `cbot_testing`, строка ~216)
- Create: `lib/examples/CMakeLists.txt`, `lib/examples/README.md`, `lib/examples/hello/{hello.cppm,main.cpp,test_hello.cpp}`
- Modify: `AGENTS.md` (таблица «Where things live»), `lib/CONTEXT.md` (таблица «Where things live»)

**Interfaces:**
- Produces: CMake-функция `cbot_example(<name> [NO_SOURCES] [VIRTUAL_TIME])`: библиотека
  `example_<name>_mod` (STATIC; `MODULES <name>/<name>.cppm`, `SOURCES <name>/<name>.cpp`, если файл есть;
  `LIBS cbot_lib`), исполняемые `example_<name>` (`main.cpp`) и `test_example_<name>` (`test_<name>.cpp`,
  `LIBS example_<name>_mod cbot_testing`); ctest `test_example_<name>` (метка `examples`, рабочий каталог —
  `lib/examples/<name>`) и `test_example_<name>_n4` (`CBOT_TEST_THREADS=4`, метки `examples;shards`);
  `cbot_warnings` на всех целях; в санитайзерных сборках `-Wno-error=uninitialized` (как в
  `bot/CMakeLists.txt:76-83`). Опция: `option(CBOT_BUILD_EXAMPLES "Build lib/examples" ${PROJECT_IS_TOP_LEVEL})`.
- Produces: `export module examples.hello;` с `struct [[=cbot::module("hello")]] hello` в `examples::hello`:
  `[[=cbot::on::command("hello", "Say hello")]] std::string hi(context&)` → `"Hello, <first_name>!"`;
  `[[=cbot::on::command("add", "Add two numbers: /add 2 3")]] std::string add(context&, int a, int b)` →
  `"2 + 3 = 5"`.

- [x] **Step 1: Тест** `lib/examples/hello/test_hello.cpp`:

```cpp
cbot::testing::harness<^^examples::hello> t;
t.user(5).send("/hello");    expect(t.replied("Hello, User5!"), "a command answered with a string");
t.user(5).send("/add 2 3");  expect(t.replied("2 + 3 = 5"), "arguments parsed into int, int");
t.user(5).send("/add 2 x");  expect(!t.replied(" = ") && t.replied("/add"), "a bad argument: the usage, not a crash");
t.user(5).send("/help");     expect(t.replied("Add two numbers"), "/help lists the commands with their descriptions");
```

- [x] **Step 2: CMake и пустой модуль**: опция и `add_subdirectory(examples)` в `lib/CMakeLists.txt`
  (под `if(CBOT_BUILD_EXAMPLES)`, с `enable_testing()`), `lib/examples/CMakeLists.txt` с `cbot_example`,
  `cbot_example(hello NO_SOURCES)`; `hello.cppm` с модулем без обработчиков. Плюс ctest
  `example_hello_no_token`: `COMMAND env -u CBOT_TOKEN $<TARGET_FILE:example_hello>`, рабочий каталог —
  временный (`${CMAKE_CURRENT_BINARY_DIR}`, там нет `config.json`), `PASS_REGULAR_EXPRESSION "CBOT_TOKEN"`.

- [x] **Step 3: Убедиться, что тест падает**

Run: `cd lib && cmake --preset openssl && tools/build.sh openssl -j12 --target test_example_hello example_hello && ctest --preset openssl -R example`
Expected: `test_example_hello` FAIL (проверки ответов); `example_hello_no_token` PASS.

- [x] **Step 4: Обработчики** `hi`, `add` в `hello.cppm` (синхронные, inline). Комментарий в модуле:
  модуль — класс с `[[=cbot::module]]`, его находит скан (`cbot::bot<^^examples::hello>`), обработчик
  возвращает строку — она отправляется; аргументы команды разбираются по типам параметров; описание команды
  попадает в `/help` и в меню «/» Telegram. `main.cpp` — общая форма.

- [x] **Step 5: Тест проходит** — та же команда; Expected: все `example*` PASS (`_n4` тоже).

- [x] **Step 6: README** `lib/examples/README.md`: сборка (`cmake --preset openssl && cmake --build --preset
  openssl --target example_hello`), запуск (`CBOT_TOKEN=... build/openssl/examples/example_hello`; где взять
  токен — @BotFather), порядок чтения (таблица: каталог, особенность, команды — из спеки, раздел «Примеры»),
  «каждый `test_<name>.cpp` — заодно пример, как тестировать своего бота без Telegram». Строки на
  `examples/README.md` в `AGENTS.md` и `lib/CONTEXT.md`. Проверка: `python -I _tools/links.py --skip deps` — 0 broken.

- [x] **Step 7: Commit** — `feat(examples): scaffold and hello`.

### Task 2: `dialogs`

**Files:** Create `lib/examples/dialogs/{dialogs.cppm,dialogs.cpp,main.cpp,test_dialogs.cpp}`; Modify `lib/examples/CMakeLists.txt` (`cbot_example(dialogs)`).

**Interfaces:** `struct [[=cbot::module("dialogs")]] dialogs` с `[[=cbot::on::command("signup", "Sign up: a short dialog")]] task<> signup(context&)`:
`ask<std::string>("What is your name?", {.check = cbot::not_empty()})`, `ask<int>("How old are you?",
{.check = cbot::between(1, 150), .retry = "A number from 1 to 150, please."})`, `choose("Pick a plan", {"Free", "Pro"})`,
ответ `"Welcome, Ann (30), plan Pro."`.

- [x] **Step 1: Тест**:

```cpp
t.user(5).send("/signup");  expect(t.replied("What is your name?"), "ask sends the question");
t.user(5).send("Ann");      expect(t.replied("How old are you?"), "the answer goes back into the handler");
t.user(5).send("abc");      expect(t.replied("A number from 1 to 150"), "not a number: the retry text");
t.user(5).send("200");      expect(t.replied("A number from 1 to 150"), "out of range: the retry text");
t.user(5).send("30");       expect(t.replied("Pick a plan"), "choose shows buttons");
t.user(5).press("Pro");     expect(t.replied("Welcome, Ann (30), plan Pro."), "the dialog reads top to bottom");
t.user(5).send("/signup"); t.user(5).send("/cancel");
expect(t.replied("Cancelled."), "/cancel ends a dialog");
```

- [x] **Step 2: Падает** — `tools/build.sh openssl -j12 --target test_example_dialogs && ctest --preset openssl -R example_dialogs`; Expected: FAIL.
- [x] **Step 3: Реализация**: объявление в `.cppm`, тело-корутина в `dialogs.cpp`. Комментарий: диалог —
  обычный код сверху вниз, ответ приходит из следующего сообщения этого пользователя; неверный ответ — повтор
  вопроса; `/cancel`, другая команда или нажатие чужой кнопки бросают в обработчик `dialog_cancelled` (не
  ошибка); диалог не переживает перезапуск (для этого — `states`).
- [x] **Step 4: Проходит** (обе вариации). **Step 5: Commit** — `feat(examples): dialogs`.

### Task 3: `buttons`

**Files:** Create `lib/examples/buttons/{buttons.cppm,buttons.cpp,main.cpp,test_buttons.cpp}`; Modify CMake.

**Interfaces:**
- `struct step { [[=cbot::range(-1, 1)]] std::int8_t delta; [[=cbot::range(-1000, 1000)]] std::int16_t value; };`
  — счётчик хранится в самой кнопке, не в базе.
- `struct [[=cbot::signed_button{}]] reset { [[=cbot::range(-1000, 1000)]] std::int16_t from; };`
- `/counter` (`"A counter in buttons"`) → `"Count: 0"` с кнопками `-1` (`step{-1, 0}`), `+1` (`step{1, 0}`),
  `Reset` (`reset{0}`); `on::button` для `step` → `c.edit("Count: N", kb)` с новым `value` в кнопках;
  `on::button` для `reset` → `c.edit("Count: 0 (reset from N)", kb)`.
- `main.cpp`: `cbot::config cfg = cbot::load_config(); if (cfg.button_secret.empty()) cfg.button_secret = <32
  случайных hex-символа из std::random_device>;` с комментарием: секрет на время запуска — подписанные кнопки,
  отправленные до перезапуска, проверку не пройдут; у настоящего бота секрет в конфиге или `CBOT_BUTTON_SECRET`.

- [x] **Step 1: Тест** (в начале `cbot::set_button_secret("test-secret")`):

```cpp
t.user(5).send("/counter");      expect(t.replied("Count: 0"), "a keyboard of typed buttons");
t.user(5).press(step{1, 0});     expect(t.replied("Count: 1"), "the press decodes into the struct; the message is edited");
t.user(5).press(step{1, 1});     expect(t.replied("Count: 2"), "the value travels in the button");
t.user(5).press(reset{2});       expect(t.replied("Count: 0 (reset from 2)"), "a signed button");
auto forged = cbot::encode_button(reset{2}); forged.back() = forged.back() == 'A' ? 'B' : 'A';
t.bot().press(forged, 5, 5);     // через fake_bot: данные кнопки подделаны
expect(std::ranges::none_of(t.bot().settle(), [](auto& s) { return s.json.contains("reset from"); }), "a forged signed button is refused");
cbot::testing::harness<^^examples::buttons> again;                  // a "restarted" bot
again.user(5).press(step{-1, 7}); expect(again.replied("Count: 6"), "an old button still works after a restart: no storage");
```

  (Если подмена одного символа даёт не отказ, а другой валидный номер — исполнитель подбирает подделку так,
  чтобы тег подписи не сошёлся, и записывает в «Журнал».)
- [x] **Step 2: Падает. Step 3: Реализация** (комментарий: тип кнопки — её маршрут: один поиск по id типа;
  `range` даёт плотную упаковку в 64 байта `callback_data`; схема меняется — старые кнопки отвечают «out of
  date», а не декодируются в мусор; `signed_button` — HMAC, подделку отклоняет библиотека). **Step 4:
  Проходит. Step 5: Commit** — `feat(examples): typed buttons`.

### Task 4: `states`

**Files:** Create `lib/examples/states/{states.cppm,states.cpp,main.cpp,test_states.cpp}`; Modify CMake.

**Interfaces:** `enum class order_step { size, address };`, `struct order { std::string size; };`;
`/order` (`"Order a t-shirt (survives a restart)"`) → `c.state().set(order_step::size)`, `"Which size: S, M or L?"`;
`[[=cbot::on::state(order_step::size)]]` → размер не из S/M/L: `"S, M or L, please."`; иначе
`set(order_step::address, order{size})`, `"Where should we deliver it?"`; `[[=cbot::on::state(order_step::address)]]` →
`data<order>()`, `clear()`, `"Ordered: size M to <address>."`.

- [x] **Step 1: Тест**:

```cpp
auto file = std::filesystem::temp_directory_path() / std::format("example-states-{}.db", std::random_device{}());
auto url = "sqlite:" + file.string();
{ cbot::testing::harness<^^examples::states> t({.storage = url});
  t.user(5).send("/order"); expect(t.replied("Which size"), "a state is set");
  t.user(5).send("XL");     expect(t.replied("S, M or L, please."), "the state's rule validates");
  t.user(5).send("M");      expect(t.replied("Where should we deliver"), "the next state, with data"); }
{ cbot::testing::harness<^^examples::states> t({.storage = url});   // the bot restarted
  t.user(5).send("Baker Street 221b");
  expect(t.replied("Ordered: size M to Baker Street 221b."), "the state and its data survive a restart"); }
for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
```

- [x] **Step 2–5:** падает → реализация (комментарий: состояние лежит в хранилище и переживает перезапуск, в
  отличие от `ask`; правило `on::state` берёт обновление раньше прочих; `/cancel` сбрасывает и состояние) →
  проходит → commit `feat(examples): states`.

### Task 5: `storage`

**Files:** Create `lib/examples/storage/{storage.cppm,storage.cpp,main.cpp,test_storage.cpp}`; Modify CMake.

**Interfaces:**
- `struct prefs { std::string city; };` — данные пользователя: `/city Paris` → `c.set_user_data(prefs{...})`,
  `"Saved: Paris"`; `/city` без аргумента → `c.user_data<prefs>()`, `"Your city: Paris"` или `"No city yet: /city Paris"`.
- `struct [[=cbot::entity("notes")]] notebook { [[=cbot::key]] std::int64_t user = 0; std::vector<std::string> notes; };`
  — `/note <text>` → `manager<notebook>().insert(notebook{.user = id})` (false — уже есть), затем
  `update(id, [&](notebook& n) { n.notes.push_back(text); })`, `"Saved (N notes)"`; `/notes` → `get(id)`,
  список `"1. tea\n2. milk"` или `"No notes yet"`.

- [x] **Step 1: Тест** (обе вариации шардов):

```cpp
t.user(5).send("/city");          expect(t.replied("No city yet"), "nothing stored yet");
t.user(5).send("/city Paris");    t.user(5).send("/city"); expect(t.replied("Your city: Paris"), "per-user data");
t.user(6).send("/city");          expect(t.replied("No city yet"), "another user has their own");
t.user(5).send("/note tea");      t.user(5).send("/note milk with honey");
expect(t.replied("Saved (2 notes)"), "an entity updated through its manager; the last string takes the rest of the line");
t.user(5).send("/notes");         expect(t.replied("1. tea") && t.replied("2. milk with honey"), "get returns a copy");
```

- [x] **Step 2–5:** падает → реализация (комментарий: `user_data<T>` — по ключу (тип, пользователь), без
  схемы; сущность — тип с ключом, у каждого ключа свой шард-владелец, изменения одной сущности идут по
  очереди, `update` меняет копию и пишет в хранилище до кэша; `get` попадания не ходит в базу) → проходит →
  commit `feat(examples): storage and managers`.

### Task 6: `jobs`

**Files:** Create `lib/examples/jobs/{jobs.cppm,jobs.cpp,main.cpp,test_jobs.cpp}`; Modify CMake.

**Interfaces:** `struct reminder { [[=cbot::shard_key{}]] std::int64_t chat = 0; std::string text; };`;
`/remind <minutes> <text>` (`"Remind me: /remind 10 tea"`): `minutes` в 1..1440 и непустой текст, иначе
`"Usage: /remind <minutes 1-1440> <text>"`; иначе `c.jobs().after(std::chrono::minutes(minutes), reminder{...})`,
`"OK, in N min."`; `[[=cbot::on::job]] task<> fire(job_context&, reminder)` → `send_message` в `r.chat`
`"Reminder: tea"`.

- [x] **Step 1: Тест**:

```cpp
cbot::testing::harness<^^examples::jobs> t({.threads = 1, .virtual_time = true});
t.user(5).send("/remind 2 tea"); expect(t.replied("OK, in 2 min."), "a job is scheduled");
t.advance(std::chrono::minutes(1)); expect(std::ranges::none_of(t.bot().settle(), [](auto& s) { return s.json.contains("Reminder"); }), "not yet");
t.advance(std::chrono::minutes(2)); expect(std::ranges::any_of(t.bot().settle(), [](auto& s) { return s.json.contains("Reminder: tea"); }), "the job runs its handler");
for (auto bad : {"/remind 0 tea", "/remind -3 tea", "/remind 2000 tea", "/remind 5"}) {
  t.user(5).send(bad); expect(t.replied("Usage: /remind"), std::format("{}: usage, no job", bad)); }
```

  Перезапуск с сохранённым заданием уже проверен в `lib/tests/test_jobs.cpp` — здесь он только в комментарии
  примера («задание хранится и срабатывает после перезапуска»).
- [x] **Step 2–5:** падает → реализация (комментарий: задание хранится до срабатывания; тип полезной нагрузки
  выбирает обработчик `on::job`; `shard_key` — на каком шарде он выполнится; повторяющаяся работа — в
  `run()` сервиса, см. `services`) → проходит → commit `feat(examples): jobs`.

### Task 7: `services`

**Files:** Create `lib/examples/services/{services.cppm,services.cpp,main.cpp,test_services.cpp}`; Modify CMake.

**Interfaces:**
- `struct [[=cbot::service("visits"), =cbot::single]] visits { std::int64_t count = 0; std::int64_t minutes_up = 0;
  std::int64_t visit(); std::string report() const; task<> run(); };` — `run()` — `for (auto g = cbot::every(1min);;)
  { co_await g.next(); ++minutes_up; }`; один объект на весь бот (шард 0).
- `struct [[=cbot::module("services")]] counter { cbot::remote<visits>& v; explicit counter(cbot::remote<visits>&); ... }`
  с `/visit` (`"Count a visit"`) → `"Visit #N"` и `/stats` (`"Visits and uptime"`) → `"Visits: N, up M min"`.

- [x] **Step 1: Тест**:

```cpp
{ cbot::testing::harness<^^examples::services> t;      // N = 1, and 4 in the _n4 run
  for (std::int64_t u = 1; u <= 20; ++u) t.user(u).send("/visit");   // users land on different shards
  t.user(1).send("/stats"); expect(t.replied("Visits: 20"), "one shared counter, exact from every shard"); }
{ cbot::testing::harness<^^examples::services> t({.threads = 1, .virtual_time = true});
  t.advance(std::chrono::minutes(3)); t.user(1).send("/stats");
  expect(t.replied("up 3 min"), "run() ticks in the background"); }
```

- [x] **Step 2–5:** падает → реализация (комментарий: сервис — не обработчик, а объект, который модули
  получают в конструкторе; `single` — один на бот, вызов `remote<S>::call` идёт на его шард без блокировок;
  `run()` запускается после `start()` и отменяется при остановке) → проходит → commit `feat(examples): services`.

### Task 8: `guards`

**Files:** Create `lib/examples/guards/{guards.cppm,guards.cpp,main.cpp,test_guards.cpp}`; Modify CMake.

**Interfaces:**
- `struct [[=cbot::module("guards")]] guards { struct config { std::int64_t owner = 0; }; explicit guards(const config&);
  bool is_owner(const context&) const; ... };`
- `[[=cbot::on::command("admin", "Owner only"), =cbot::guard<&guards::is_owner>{}]] std::string admin(context&)` → `"Hello, owner."`
- `[[=cbot::on::command("boom", "Fail on purpose")]] std::string boom(context&)` — бросает `std::runtime_error("boom")`.
- `[[=cbot::on::middleware]] task<> timing(context&, cbot::next)` — замер, `cbot::log::info("{} took {} us", ...)`, затем `co_await n()`.
- `[[=cbot::on::error]] task<> failed(context&, std::exception_ptr)` → `"Sorry, that failed: boom"`.
- Все три — модульные, без `cbot::everywhere`: в витрине не трогают чужие модули.
- `main.cpp`: `cbot::bot<^^examples::guards, ^^cbot::antiflood>` и комментарий про
  `CBOT__MODULES__GUARDS__OWNER=<your id>`.

- [x] **Step 1: Тест**:

```cpp
cbot::testing::harness<^^examples::guards> t({.modules_json = R"({"guards": {"owner": 7}})"});
t.user(7).send("/admin"); expect(t.replied("Hello, owner."), "the guard lets the owner in; owner from the module's config");
t.user(8).send("/admin"); expect(!t.replied("Hello, owner."), "the guard refuses anyone else");
t.user(8).send("/boom");  expect(t.replied("Sorry, that failed: boom"), "the module's on::error answers");
```

- [x] **Step 2–5:** падает → реализация (комментарий: guard — условие правила, отказ пропускает правило;
  middleware оборачивает обработчики модуля; `on::error` модуля получает его исключения; конфиг модуля —
  секция `"modules": {"guards": {...}}` или `CBOT__MODULES__GUARDS__OWNER`, проверяется при старте; antiflood —
  готовый модуль библиотеки, подключается корнем) → проходит → commit `feat(examples): guards, middleware, errors`.

### Task 9: `texts`

**Files:** Create `lib/examples/texts/{texts.cppm,main.cpp,test_texts.cpp}`; Modify CMake (`cbot_example(texts NO_SOURCES)`).

**Interfaces:** `struct [[=cbot::module("texts")]] greeter { struct texts { std::string_view greeting = "Hello, {}! You have {} new messages."; }; ... };`
`/greet` (`"Greet with a module text"`) → `c.tr(&texts::greeting, c.user().first_name, 3)`.

- [x] **Step 1: Тест**: `t.user(5).send("/greet"); expect(t.replied("Hello, User5! You have 3 new messages."), "a module text with its arguments");`
- [x] **Step 2–5:** падает → реализация (комментарий: английский текст живёт в коде как значение поля;
  число и типы аргументов проверяются при компиляции — `c.tr(&texts::greeting, 1)` не соберётся
  (`lib/tests/compile_fail/text_args.cpp`); перевод по ключу `"texts.greeting"` появится вместе с фазой 5b) →
  проходит → commit `feat(examples): module texts`.

### Task 10: витрина

**Files:** Create `lib/examples/showcase/{showcase.cppm,main.cpp,test_showcase.cpp}`; Modify CMake (`cbot_example(showcase NO_SOURCES)`, `LIBS` всех `example_*_mod`).

**Interfaces:**
- `export module examples.showcase;` `export import examples.hello;` … `export import examples.texts;` — один
  модуль проекта, который `export import`-ит все модули бота (так видно скану).
- `struct topic { [[=cbot::range(1, 9)]] std::uint8_t n; };` `struct back {};`
- `struct [[=cbot::module("showcase")]] showcase` с `[[=cbot::on::command("start", "The menu")]]` →
  `"cbot examples: pick a feature"` и девять кнопок `topic{1..9}` с заголовками (`"1. Hello"`, `"2. Dialogs"`,
  …, `"9. Texts"`); `on::button(topic)` → `c.edit("<Title>\n<one line about the feature>\nTry: /<command>", kb с
  кнопкой "Back" = back{})`; `on::button(back)` → меню снова (edit). Тексты — из `constexpr` массива из
  девяти `{title, about, try_command}` (команды — как в задачах 1–9).
- `main.cpp`: `cbot::bot<^^examples, ^^cbot::antiflood, cbot::expect_modules(N)>` (N — сколько модулей
  находит скан; уточнить по логу `found N module(s)`), секрет кнопок — как в задаче 3.

- [x] **Step 1: Тест** (`cbot::set_button_secret("test-secret")`; `harness<^^examples>`):

```cpp
t.user(5).send("/start");
expect(testing::callback_data(t.last().at(0)).size() == 9, "the menu: one button per example");
for (std::uint8_t n = 1; n <= 9; ++n) { t.user(5).press(topic{n}); expect(t.replied("Try: /"), std::format("topic {}", n)); }
t.user(5).send("/hello");   expect(t.replied("Hello, User5!"), "an example's command works inside the showcase");
t.user(5).send("/add 2 3"); expect(t.replied("2 + 3 = 5"), "and its arguments");
t.user(5).send("/counter"); expect(t.replied("Count: 0"), "buttons inside the showcase");
t.user(5).send("/signup");  t.user(5).press(topic{1});
expect(t.replied("Try: /") && !t.replied("from 1 to 150") && !t.replied("try again"),
       "a menu press in the middle of a dialog opens the menu item; the dialog ends");
```

  Проверка «по команде на каждый пример»: дополнительно `/greet`, `/stats`, `/notes`, `/order`, `/remind 1 x`
  отвечают (`!t.silent()`).
- [x] **Step 2–5:** падает → реализация (комментарий в `showcase.cppm`: бот складывается из модулей — витрина
  не повторяет код примеров, а сканирует пространство имён `examples`; столкновение команд, типов кнопок или
  состояний модулей — ошибка компиляции; `expect_modules(N)` — забытый `export import` тоже ошибка компиляции)
  → проходит → commit `feat(examples): the showcase bot`.

### Task 11: Приёмка

- [x] **Step 1:** полный `openssl`: `cd lib && tools/build.sh openssl -j12 && ctest --preset openssl -j12 -LE network` — 100 %, в том числе все `example*` и `_n4`.
- [x] **Step 2:** `openssl-asan`, затем `openssl-tsan` (`-j8`): `ctest --preset <p> -L examples` — 100 %, 0 отчётов
  (`grep -E "ERROR: AddressSanitizer|WARNING: ThreadSanitizer|runtime error"` по выводу пуст). Свободного места
  на `/mnt/pmb` должно быть ≥ 5 ГБ до старта (`df -h /mnt/pmb`).
- [x] **Step 3:** длина модулей: `grep -cvE '^\s*(//|$)' lib/examples/*/*.cppm lib/examples/*/*.cpp` — превышения ~100 строк кода записаны в «Журнал» с причиной.
- [x] **Step 4:** карта: строка в `lib/map/effects/CONTEXT.md` («From outside»): `lib/examples/` — потребители
  публичного API (`import cbot;`) и `harness`; `python -I _tools/links.py --skip deps` — 0 broken.
- [x] **Step 5:** статусы: план `status: done`, спека `status: done`; `python -I _tools/index.py
  docs/superpowers/specs docs/superpowers/plans docs/superpowers/reviews`.
- [x] **Step 6: Commit** — `chore(examples): acceptance`. Push не делать. Запуск против Telegram — только по
  разрешению пользователя.

## Журнал

- Задачи 1–10 (2026-12-06): девять примеров и витрина, у каждого тест на `harness` (одна и четыре
  нити). **Rulings:** (1) `buttons`: проверка подделки читает отправленное из `fake_bot::press`, а не из
  `settle()` (press уже ждёт и возвращает его). (2) `jobs`: `/remind` принимает
  `std::optional<std::string>` текст — без текста своя подсказка «Usage: /remind ...». (3) `services`:
  `visits::report` не `const` (как вызовы `remote<S>::call` в `lib/tests/test_services.cpp`).
  (4) `showcase`: `expect_modules(11)` — скан находит 10 модулей `examples` и `antiflood` (лог офлайн-запуска
  под `unshare -rn`).
- Задача 11 (2026-12-06). Приёмка: `openssl` — lib + примеры 140/140, бот 2/2; `openssl-asan` и
  `openssl-tsan` — `ctest -L examples` 21/21, `test_dialog`, `test_routing`, `test_handler` зелёные,
  0 отчётов. Длина модулей: 13–59 строк кода на пример (без пустых и комментариев), превышений нет.
  **Найдено и исправлено (библиотека):** `fake_bot` не регистрировал команду `/cancel`, которую добавляет
  `cbot::bot` (выход из состояния FSM): в тестах на стенде состояние оставалось. Теперь это
  `router::add_cancel`, его вызывают и рантайм, и `fake_bot` (`d372897`). Спека запрещала менять
  библиотеку ради примеров — это не новая возможность, а расхождение стенда с ботом. **Rulings:**
  (5) бинарники примеров, кроме `example_hello` (его запускает тест без токена), — `EXCLUDE_FROM_ALL`:
  с отладочной информацией каждый ~300 МБ (под ASan 6 ГБ на все), место на `/mnt/pmb` кончилось; README
  и так собирает их `--target`. (6) В `states`, пока состояние задано, команды идут в правило состояния
  (порядок маршрутизации библиотеки: правила состояния, затем команды; обходит их только `/cancel`) —
  вопросы примера называют `/cancel`, тест витрины это фиксирует. Вопрос пользователю: должны ли
  команды прерывать состояние так же, как прерывают `ask()` (`ecbd758`)?
