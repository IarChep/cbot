---
description: "Литературный бот на cbot вместо демо-бота — сделано 2026-12-06 (10 задач, приёмка: lib 119/119, бот openssl/ASan/TSan, Postgres)."
status: done
---

# Литературный бот на cbot — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует выполнять
> планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом файле и коммитьте
> вместе с кодом. Решения по ходу и замеры — раздел «Журнал» в конце файла.

**Goal:** `bot/` — школьный литературный бот на cbot (регистрация, отзывы с `.docx`, каталог, несколько
оценок на отзыв, сбор отзывов со сроками) вместо демо-бота.

**Architecture:** модули пространства `lit` (по одному на часть спеки), сценарии — `ask()`, кнопки —
типизированные данные, данные — сущности менеджеров, сроки — задания `on::job`, `.docx` из текста —
одиночный сервис со своим потоком LibreOffice поверх простого C++-моста к UNO (`bot/src/uno/`).

**Tech Stack:** C++26 (GCC 16.2.1, рефлексия, модули, корутины cbot), LibreOffice SDK (UNO, `cppumaker`),
Postgres на сервере (`postgres://`), SQLite и память в тестах.

**Spec:** `docs/superpowers/specs/2026-12-06-cbot-litbot-design.md` (её «Решения пользователя» не
переспрашивать). Где план отступает от «Решений, принятых мной» спеки — «Решения исполнителя» ниже.

## Для нового исполнителя (читать первым)

**Состояние (2026-12-06):** ветка `feat/phase4`, HEAD после `6861059` (спека). Библиотека — после плана 5a
(`docs/entry-point.md` — точка входа, задания, `everywhere`; `docs/managers.md`; `docs/services.md`).
Окружение, сборка, подводные камни GCC 16 — `docs/dev/build.md`, `docs/dev/gotchas.md` (сборки только на
`/mnt/pmb/cbot-build`, `-j12`/`-j8`, `lib/tools/build.sh` при сбое ninja; тела корутин — в `.cpp`).
Старый бот (только читать): `/opt/projects/literature-bot` — тексты сообщений брать оттуда
(`src/tools/state_machine.cpp`, `src/panels/*.cpp`), исправляя опечатки.

**Первое действие:** найти первую задачу с неотмеченными шагами, прочитать её «Files» и код рядом.

**Проверенные факты (пробы 2026-12-06, `/mnt/pmb/probe-uno/`):**
- `cppumaker -Gc -O<abs dir> types.rdb types/offapi.rdb` (из `/usr/lib/libreoffice/sdk/bin`) даёт все
  заголовки UNO: 27 МБ, 3329 `.hpp`; `-O` — без пробела, путь абсолютный.
- Обычный `.cpp` с заголовками UNO (`-I<gen> -I/usr/lib/libreoffice/sdk/include -DLINUX`) собирается с
  `-std=c++26 -fmodules -freflection`; модуль, который включает простой заголовок моста
  (`<string>`, `<vector>`) в глобальном фрагменте и затем `import std;`, собирается и линкуется
  (`-luno_cppuhelpergcc3 -luno_cppu -luno_sal`, `-L/usr/lib/libreoffice/sdk/lib -L/usr/lib/libreoffice/program`,
  `-Wl,-rpath,/usr/lib/libreoffice/program`).
- Запуск с `UNO_PATH=/usr/lib/libreoffice/program`: шаблон старого бота заполнен (`USER_NAME` → «Иван»,
  `REVIEW` → текст), файл 10.6 КБ. **`cppu::bootstrap()` запускает `soffice.bin`, который переживает
  процесс** — мост обязан закрывать офис (`XDesktop::terminate()`) при остановке сервиса.
- Локальный Postgres 18.7 принимает `postgres://postgres@127.0.0.1:5432/postgres` без пароля.
- `tg::api::pin_chat_message`, `send_document`, `edit_message_media` есть; `context::reply_document
  (tg::input_file::from_id(id), caption)`; `cbot::html(text)` экранирует для `parse_mode` HTML.
- `ask<tg::message>` принимает любое сообщение (документ); `ask<std::string>` — только текст, иначе
  повтор вопроса; кнопка другого типа во время `ask<T>` — тоже повтор.
- Сущность менеджера — один `[[=cbot::key]]` (целое или `std::string`); `query` нужен SQL-роль (память —
  `unsupported`), `for_each` работает на любой роли.

## Решения исполнителя (на проверку пользователю)

1. **Общие настройки школы — сервис `school`** (`"services": {"school": {"teachers": [...], "grades":
   [["8А","8Б","8В"],["9А","9Б","9В","9Г"]], "timezone": "Europe/Samara"}}`), а не настройки модулей
   `admin`/`signup` (спека, решения 3 и 8): список учителей нужен четырём модулям, источник один.
2. **Выборки — `for_each` менеджеров**, без SQL: работает на памяти (тесты), SQLite и Postgres одним кодом;
   потолок — полное чтение коллекции на запрос (сотни учеников и тысячи отзывов — миллисекунды), отмечен
   `ponytail:`-комментарием; переход на `query` — если замер на сервере покажет задержку.
3. **Номера** отзывов, авторов и книг — сущность-счётчик `counter` (ключ — имя последовательности),
   `update` в очереди ключа даёт уникальность при N > 1.
4. **Ключ оценки** — строка `"<review>:<teacher>"` (у сущности один ключ).
5. **`parse_mode` HTML** вместо Markdown старого бота; имена, названия и комментарии — через `cbot::html`.
6. **Доступ** — `on::middleware` своего модуля (только обработчики модуля; ответы на `ask()` его не
   проходят): `reviews`/`catalog` — подтверждённый ученик или учитель; `admin`/`grading`/`season` —
   учитель. Проверки — функции `lit::access` (задача 2).
7. **Старые сроки сбора** не отменяются: задание несёт номер сбора (`season.generation`), устаревшее
   задание при срабатывании ничего не делает.
8. **Мост без LibreOffice SDK** (`LITBOT_WITH_UNO=OFF` или SDK не найден) собирается заглушкой, которая
   бросает «LibreOffice is not built in»; тест настоящей сборки `.docx` — метка `libreoffice`, исключается
   из санитайзерных прогонов (UNO-библиотеки не инструментированы).
9. Команды `/approve12`, `/ban12`, `/unban12` (кликабельные в списке) — правило `on::text` с охраной по
   регулярному выражению в модуле `admin`; с пробелом — обычные `on::command` с аргументом. Команды
   учителя — без описания: их нет в меню команд (`setMyCommands` берёт только команды с описанием).
10. **Выход из вопроса** — `/cancel` и новая команда `/menu` («Главное меню»): `ask()` библиотеки
   прерывается любой зарегистрированной командой, а нажатие кнопки другого типа — повтор вопроса, поэтому
   кнопка «Главное меню» внутри вопроса не выводит (спека: «/cancel и „Главное меню“ выводят»). Каждый
   вопрос заканчивается строкой «/cancel — отменить, /menu — главное меню».

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски; коммиты с `Co-Authored-By`
  из системной подсказки; не пушить; субагентов не запускать.
- Бот — только на публичном API cbot (`import cbot;`): без своих потоков с опросом, без разбора
  `callback_data` руками, без глобальных изменяемых объектов (кроме моста UNO внутри сервиса).
- Каждый сценарий — тест на `cbot::testing::harness<^^lit>` при N = 1 и 4 (`for n : {1, 4}` в тесте).
- Санитайзеры — критерий приёмки: тесты бота под `openssl-asan` и `openssl-tsan` — 0 отчётов.
- `bot/config.json` (настоящий токен) не печатать; бот не запускать против Telegram без разрешения;
  офлайн-проверка: `unshare -rn bot/build/openssl/litbot --config <file>`.

## Review Focus

1. Двое учителей оценивают один отзыв одновременно (N = 4, разные шарды) — обе оценки сохранены, ни одна
   не перетёрта; повторная оценка того же учителя заменяет только его (задача 8).
2. Две заявки на подтверждение одного ученика нажаты двумя учителями — ученик подтверждён один раз, второй
   учитель видит «уже подтверждено (кем)» (задача 3).
3. Устаревшая кнопка (отзыв, автор, книга, страница больше не существуют) — понятный ответ, не исключение
   (задачи 6, 8).
4. Имя, название или комментарий с `<`, `>`, `&` — сообщение уходит, текст не ломает разметку (задачи 5, 8).
5. Сбор отзывов объявлен заново до наступления старых сроков — старые уведомления не приходят (задача 9).

---

### Task 1: стенд умеет документы

**Files:** Modify `lib/src/testing/fake_bot.cppm/.cpp`, `lib/src/testing/harness.cppm`; Test
`lib/tests/test_handler.cpp` (раздел документа).

**Interfaces — Produces:**
```cpp
std::vector<sent> fake_bot::document(std::string file_id, std::string file_name,
                                     std::int64_t chat = 1, std::int64_t user = 1);   // message.document
const std::vector<sent>& harness<...>::user_t::send_document(std::string file_id, std::string file_name);
```

- [x] **Шаг 1: RED.** В `test_handler`: модуль с `[[=cbot::on::media(cbot::media_kind::document)]]`
  отвечает `"doc " + file_name + " " + file_id`; `t.user(5).send_document("F1", "r.docx")` →
  `t.replied("doc r.docx F1")`; модуль с `ask<tg::message>` получает документ ответом. Сборка падает
  (нет `send_document`).
- [x] **Шаг 2: GREEN.** JSON обновления как у `push_text`, поле `"document":{"file_id":…,"file_unique_id":…,
  "file_name":…}`. `test_handler` зелёный (N = 1 и 4). Коммит `feat(testing): fake_bot and harness send
  documents`.

### Task 2: каркас `lit` вместо демо

**Files:** Delete `bot/src/modules/*` (демо), `bot/tests/test_demo.cpp`, `bot/tests/test_png.cpp`;
Create `bot/src/lit/{lit.cppm, model.cppm, school.cppm, school.cpp, access.cppm, access.cpp, errors.cppm,
errors.cpp}`, `bot/tests/test_lit.cpp`, `bot/docx/template.docx` (копия из старого бота); Modify
`bot/src/main.cpp`, `bot/CMakeLists.txt` (цели `lit_app`, `litbot`, `test_lit`), `bot/config.example.json`,
`bot/CONTEXT.md`.

**Interfaces — Produces** (`lit.model`, все сущности — агрегаты скаляров и `std::optional`):
```cpp
enum class reg : std::uint8_t { pending, approved, banned };
enum class when : std::uint8_t { none, on_time, late_window, overdue };   // в срок / досдача / после срока
struct [[=cbot::entity("students")]] student { [[=cbot::key]] std::int64_t id = 0; std::string surname, name, grade; reg state = reg::pending; bool teacher = false; std::optional<std::int64_t> decided_by; };
struct [[=cbot::entity("reviews")]] review { [[=cbot::key]] std::int64_t id = 0; std::int64_t owner = 0; std::int64_t author = 0, book = 0; std::int64_t submitted_unix = 0; std::string file_id; when status = when::none; };
struct [[=cbot::entity("marks")]] mark { [[=cbot::key]] std::string key; std::int64_t review = 0, teacher = 0; std::string value; std::string comment; std::int64_t at_unix = 0; };
struct [[=cbot::entity("authors")]] author { [[=cbot::key]] std::int64_t id = 0; std::string name; };
struct [[=cbot::entity("books")]] book { [[=cbot::key]] std::int64_t id = 0; std::int64_t author = 0; std::string title; };
struct [[=cbot::entity("counters")]] counter { [[=cbot::key]] std::string name; std::int64_t value = 0; };
struct [[=cbot::entity("seasons")]] season { [[=cbot::key]] std::int64_t id = 1; std::int64_t generation = 0; std::optional<std::int64_t> end_day, late_day; };  // дни от эпохи, местные
std::string mark_key(std::int64_t review, std::int64_t teacher);
cbot::task<std::int64_t> next_id(cbot::manager<counter>& c, std::string name);  // 1, 2, 3, ...
```
`lit.school` — сервис `[[=cbot::service("school")]] school { struct config { std::vector<std::int64_t>
teachers; std::vector<std::vector<std::string>> grades; std::string timezone = "Europe/Samara"; };
bool is_teacher(std::int64_t) const; const std::vector<std::vector<std::string>>& grades() const;
std::int64_t local_day(std::int64_t unix) const; std::string date_text(std::int64_t day) const; }`
(`date_text` — «12 сентября 2025», как `Tools::dateToText` старого бота).
`lit.access` — `cbot::task<bool> approved_or_teacher(cbot::context&)`, `bool teacher(const cbot::context&)`,
`cbot::task<> refuse(cbot::context&)` (текст отказа старого бота).
`lit.errors` — модуль `errors`: `on::error(cbot::everywhere)` (лог + «Что-то пошло не так, попробуйте ещё
раз.») и `[[=cbot::on_dialog_interrupted]]` («Бот перезапущен! Начните, пожалуйста, сначала.»).
`main.cpp` — вид B.1 (`--config <path>`), `cbot::bot<^^lit, ^^cbot::antiflood>`; `config.example.json` —
`parse_mode: "HTML"`, `storage: "postgres://postgres@127.0.0.1:5432/litbot"`, секции `services.school`,
`services.docx`.

- [x] **Шаг 1: RED.** `test_lit` (N = 1 и 4): `next_id` из 4 шардов по 25 раз — 100 различных номеров 1…100;
  `school.local_day` для `2025-09-12T20:59:59Z` и `21:00:00Z` в `Europe/Samara` (UTC+4) — дни отличаются на 1;
  `date_text` → «12 сентября 2025»; ошибка в обработчике — ответ «Что-то пошло не так». Сборка падает.
- [x] **Шаг 2: GREEN.** Демо удалено; `litbot` собирается; `test_lit` зелёный; офлайн
  `unshare -rn bot/build/openssl/litbot --config config.example.json` с `CBOT_TOKEN=1:x` доходит до сети,
  лог «found N module(s)». Коммит `feat(bot): the literature bot replaces the demo: model, school, errors`.

### Task 3: `signup` — регистрация, подтверждение, меню

**Files:** Create `bot/src/lit/signup.cppm/.cpp`; Test `bot/tests/test_lit.cpp` (раздел signup).

**Interfaces — Produces:** команда `/menu` («Главное меню»); кнопки `struct approve_student { std::int64_t id; }`, `struct ban_student {
std::int64_t id; }`, `struct pick_grade { std::uint8_t row, col; }`, `struct main_menu {}`;
`cbot::task<> lit::show_main_menu(cbot::context&, bool edit)` (меню ученика; у учителя ещё «Панель
администратора»); `cbot::task<> lit::decide(cbot::context&, std::int64_t student, reg to)` — общая для
кнопок и команд задачи 7.

- [x] **Шаг 1: RED** (N = 1 и 4, учитель — id 900 в `services_json`): ученик 5 `/start` → вопрос ФИО;
  «Ivan Petrov» → повтор с подсказкой; «Петров Иван» → кнопки классов из конфига; «8Б» → «Спасибо за
  регистрацию»; учителю 900 пришло сообщение с `tg://user?id=5`, «Петров Иван» и двумя кнопками; ученик до
  подтверждения жмёт «Новый отзыв» (кнопка задачи 5 — здесь проверить на `main_menu`) → отказ; учитель жмёт
  «Подтвердить» → ученику «Ваша регистрация была успешно одобрена!» и меню; второй учитель 901 жмёт ту же
  кнопку → «уже подтверждено (… )», состояние не меняется (Review Focus 2); учитель 900 `/start` → ФИО, без
  класса, сразу меню с «Панель администратора»; «Заблокировать» → ученику сообщение о блокировке, его
  `/start` → отказ; посреди регистрации `/cancel` → вопрос закрыт, ученик не записан, следующий `/start`
  начинает заново; `/menu` подтверждённого ученика → главное меню.
- [x] **Шаг 2: GREEN.** Регистрация — одна корутина `ask` (ФИО: `^[А-ЯЁа-яё]+\s[А-ЯЁа-яё]+$`, фамилия
  первой), класс — `ask<pick_grade>`; запись `student` после всех ответов (не внутри `update`).
  Коммит `feat(bot): signup — registration, approval, main menu`.

### Task 4: сервис `docx` и мост UNO

**Files:** Create `bot/src/uno/uno_bridge.h`, `bot/src/uno/uno_bridge.cpp` (настоящий),
`bot/src/uno/uno_stub.cpp` (заглушка), `bot/src/lit/docx.cppm/.cpp`; Modify `bot/CMakeLists.txt`
(`option(LITBOT_WITH_UNO ON)`, `find_path` SDK, `add_custom_command` `cppumaker` в `${CMAKE_BINARY_DIR}/uno_inc`
со штампом, как в старом боте; `uno_bridge.cpp` — обычный C++-источник цели `lit_app` с этими include);
Test `bot/tests/test_docx.cpp` (`cbot_test(test_docx LABELS libreoffice)`), раздел в `test_lit.cpp`.

**Interfaces — Produces:**
```cpp
// uno_bridge.h (plain C++, no cbot): one office per process; all calls from one thread.
namespace uno_bridge {
void render(const std::string& template_path, const std::string& out_path,
            const std::vector<std::pair<std::string, std::string>>& fields);  // throws std::runtime_error
void shutdown() noexcept;   // XDesktop::terminate(), if started
}
// lit.docx
struct review_text { std::string surname, name, grade, author, book, text; };
struct [[=cbot::service("docx"), =cbot::single]] docx {
  struct config { std::string template_path = "docx/template.docx"; std::string out_dir = "docx/out"; std::string uno_path = "/usr/lib/libreoffice/program"; bool enabled = true; };
  cbot::task<std::string> render(review_text r);   // the .docx path; throws cbot::error("docx: unavailable") when disabled or the office fails
  cbot::task<> stop();                               // ends the worker, uno_bridge::shutdown()
};
```
Поля шаблона: `USER_NAME`, `USER_SURNAME`, `GRADE`, `AUTHOR`, `BOOK`, `REVIEW`. Рабочий поток — как
`square_lib` демо (очередь, условная переменная), результат — `cbot::from_callback<std::string>`;
`setenv("UNO_PATH", …, 0)` один раз в потоке до первого `render`. Файл — `<out_dir>/<review-uuid>.docx`.

- [x] **Шаг 1: RED.** `test_docx` (метка `libreoffice`): `render` шаблона → файл есть, в
  `word/document.xml` (через `unzip -p` или чтение zip-записи — `std::system` допустим в тесте) есть
  фамилия и текст, нет `USER_NAME`; после `stop()` нет процесса `soffice.bin` с нашим pipe-именем.
  `test_lit`: `enabled = false` → `render` бросает `cbot::error` с «unavailable».
- [x] **Шаг 2: GREEN.** Без SDK (`-DLITBOT_WITH_UNO=OFF`) бот собирается со заглушкой. Коммит
  `feat(bot): docx service over a UNO bridge thread`.

### Task 5: `reviews` — новый отзыв, мои отзывы, `/review N`

**Files:** Create `bot/src/lit/reviews.cppm/.cpp`, `bot/src/lit/render.cppm/.cpp` (тексты карточек: отзыв
с оценками, список «Мои отзывы»); Test `test_lit.cpp` (раздел reviews).

**Interfaces — Consumes:** `docx::render` (через `cbot::remote<docx>`), `next_id`, `school`, `access`.
**Produces:** кнопки `struct new_review {}`, `struct my_reviews {}`, `struct use_text {}`,
`struct confirm_review {}`, `struct back_to_choice {}`; `cbot::task<std::int64_t> lit::find_or_add_author
(cbot::context&, std::string name)`, `…find_or_add_book(cbot::context&, std::int64_t author, std::string
title)`; `std::string lit::review_card(const review&, const author&, const book&, const student&,
std::span<const mark>, std::span<const student> teachers, bool for_teacher)`.

- [x] **Шаг 1: RED** (подтверждённый ученик 5): «Новый отзыв» → вопрос; «Пушкин Капитанская дочка» в одну
  строку → повтор с примером; «Александр Сергеевич Пушкин\nКапитанская дочка» → выбор «пришлите .docx или
  напишите текст»; документ `r.pdf` → «Отправьте файл с отзывом в формате DOCX!»; `r.docx` → бот
  показывает файл (`sendDocument` с `F1`) и «Подтвердить/Назад»; «Подтвердить» → «Спасибо! Отзыв сохранён»,
  отзыв №1 в «Мои отзывы» с «не проверен»; второй отзыв той же книги — автор и книга не задвоены (одна
  запись `author`, одна `book`); путь «написать текстом» при `enabled = false` → «сейчас недоступно,
  пришлите .docx» и вопрос остаётся; `/review 1` от ученика 6 → «не найдено»; от учителя — карточка с
  файлом; имя с `<b>` в карточке экранировано (Review Focus 4); `/menu` посреди нового отзыва → главное
  меню, отзыв не сохранён.
- [x] **Шаг 2: GREEN.** Автор — первая строка ровно из трёх слов кириллицей, название — вторая
  (`[А-Яа-яЁёA-Za-z0-9\s]+`), как в старом боте. `status` отзыва — по `season` (задача 9 даст функцию;
  здесь `when::none`). Коммит `feat(bot): reviews — submit (docx or text), my reviews, /review`.

### Task 6: `catalog`

**Files:** Create `bot/src/lit/catalog.cppm/.cpp`; Test `test_lit.cpp` (раздел catalog).

**Interfaces — Produces:** кнопки `struct catalog_open {}`, `struct authors_page { std::int32_t page; }`,
`struct books_page { std::int64_t author; std::int32_t page; }`, `struct book_card { std::int64_t book; }`;
`std::pair<std::size_t, std::size_t> lit::page_slice(std::size_t total, std::int32_t page, std::size_t per = 10)`
(пустая выборка — страница 1 из 1).

- [x] **Шаг 1: RED:** 23 автора → «1/3», ▶ → «2/3», на странице 3 — 3 автора; книги автора → карточка книги
  со списком только **оценённых хотя бы одним учителем** отзывов (номер, ученик, оценки); кнопка
  `book_card{999}` → «Книга не найдена» (Review Focus 3); `authors_page{7}` при 3 страницах → последняя.
- [x] **Шаг 2: GREEN.** Сортировка авторов и книг по имени. Коммит `feat(bot): catalog`.

### Task 7: `admin` — панель, пользователи, подтверждение и блокировка

**Files:** Create `bot/src/lit/admin.cppm/.cpp`; Test `test_lit.cpp` (раздел admin).

**Interfaces — Consumes:** `lit::decide` (задача 3). **Produces:** кнопки `struct admin_panel {}`,
`struct users_grades {}`, `struct users_of { std::uint8_t row, col; }`; команды `approve`, `ban`, `unban`
(`std::int64_t id`); `on::text` с охраной `^/(approve|ban|unban)(\d+)$`.

- [x] **Шаг 1: RED:** панель и кнопки — только учителю (ученик 5 жмёт `admin_panel{}` → отказ, команда
  `/ban 6` → отказ); список класса «8Б»: ученики с пометками и командами `/approve6`, `/ban6`, `/unban6`;
  кнопки классов — только классы, где есть ученики; `/approve6` и `/approve 6` одинаково подтверждают; `/unban6` возвращает `approved`; неизвестный номер →
  «Пользователь не найден!».
- [x] **Шаг 2: GREEN.** Коммит `feat(bot): admin — users by grade, approve, ban, unban`.

### Task 8: `grading` — несколько оценок

**Files:** Create `bot/src/lit/grading.cppm/.cpp`; Test `test_lit.cpp` (раздел grading).

**Interfaces — Produces:** кнопки `struct unchecked_grades {}`, `struct unchecked_of { std::uint8_t row, col; }`,
`struct unchecked_page { std::uint8_t row, col; std::int32_t page; }`, `struct open_marks { std::int64_t
review; std::uint8_t row, col; std::int32_t page; }`, `struct set_mark { std::int64_t review; std::uint8_t
mark; std::uint8_t row, col; std::int32_t page; }` (`mark`: 0…14 → «А1…А5, П1…П5, Э1…Э5»),
`struct write_comment { std::int64_t review; std::uint8_t row, col; std::int32_t page; }`.

- [x] **Шаг 1: RED** (учителя 900 и 901, отзывы №1, №2 ученика 5 класса 8Б; N = 1 и 4):
  «Непроверенные» у 900 → кнопки только классов, где у 900 есть неоценённые; класс 8Б → №1 с файлом, «1/2», «Оценить»; сетка 3 × 5; «П4» → ученику 5
  «Ваш отзыв №1 оценён: П4 (<Фамилия Имя 900>)», у 900 список «1/1» (только №2), у 901 — по-прежнему «1/2»;
  901 ставит «А5» на №1 — у ученика в «Мои отзывы» обе оценки с именами, `mark` двух ключей (Review Focus 1;
  при N = 4 оценки — из разных шардов одновременно: `push_text`/`settle`); 900 «Переоценить» №1 → «Э2»
  заменяет только его оценку, ученику новое уведомление; комментарий с `<i>` — следующее сообщение 900,
  экранирован в уведомлении; кнопка `set_mark` на отзыв, которого нет → «Отзыв не найден» (Review Focus 3);
  в карточке у учителя — оценки других учителей.
- [x] **Шаг 2: GREEN.** Комментарий — `ask<std::string>` (не пустой); оценка сразу пишется в `mark` и
  уведомляет (без шага «сохранить/отменить»). Коммит `feat(bot): grading — one mark per teacher, notices`.

### Task 9: `season` — сбор отзывов и сроки

**Files:** Create `bot/src/lit/season.cppm/.cpp`; Modify `bot/src/lit/reviews.cpp` (статус при сдаче);
Test `test_lit.cpp` (раздел season).

**Interfaces — Produces:** кнопки `struct organize {}`, `struct confirm_season { std::int64_t end_day;
std::optional<std::int64_t> late_day; }`; задание `struct deadline { std::int64_t generation; std::uint8_t
stage; }` (`stage` 1 — конец сбора, 2 — конец досдачи) с `[[=cbot::on::job]]`;
`cbot::task<when> lit::status_now(cbot::context&)` (по `season` и `school::local_day`).

- [x] **Шаг 1: RED:** «Организовать сбор» → вопрос; «32.09.2025» → «некорректная первая дата», вопрос
  остаётся; «12.09.2099\n19.09.2099» → подтверждение со сроками словами; «Подтвердить» → всем
  зарегистрированным (кроме автора) закреплённое объявление (`sendMessage` и `pinChatMessage`), запись
  `season` с `generation` 1; задание `deadline{1,1}` срабатывает (стенд с `virtual_time`, `advance`) →
  закреплённое «СДАЧА ОТЗЫВОВ ЗАКОНЧЕНА» с датой досдачи; отзыв, сданный после первого срока, —
  «досдача» в карточке учителя, после второго — «после срока»; объявление нового сбора до срока, затем
  срабатывание `deadline{1,1}` — уведомления нет (Review Focus 5); сбор переживает пересоздание стенда на
  `sqlite:` файле (задание из коллекции `jobs`, как в `lib/tests/test_jobs.cpp`).
- [x] **Шаг 2: GREEN.** Срок — конец местного дня (`at` на начало следующего дня в часовом поясе школы).
  Коммит `feat(bot): season — review collection with deadlines`.

### Task 10: документы и приёмка

**Files:** Modify `bot/CONTEXT.md`, `docs/managers.md`, `docs/services.md`, `docs/entry-point.md`
(примеры из демо → модули `lit`), спека («Порядок»/статус), этот план («Журнал», `status: done`),
`docs/superpowers/*/_index.md` (`python -I _tools/index.py docs/superpowers/specs docs/superpowers/plans
docs/superpowers/reviews`).

- [x] **Шаг 1.** Полный `lib` (`openssl`) и бот: `ctest` зелёный; бот под `openssl-asan` и `openssl-tsan`:
  `ctest -LE libreoffice` — 0 отчётов; `test_docx` в `openssl` — зелёный.
- [x] **Шаг 2.** Тест бота на настоящем Postgres: `test_lit` с `LITBOT_TEST_STORAGE=postgres://postgres@127.0.0.1:5432/postgres`
  (стенд берёт хранилище из переменной, по умолчанию `memory`) — зелёный; таблицы `cbot_students`,
  `cbot_reviews`, `cbot_marks` созданы из типов. Удалить созданные таблицы после теста.
- [x] **Шаг 3.** Офлайн-проверка конфига (`unshare -rn`); `grep` по `bot/`: нет `std::thread` вне
  `docx.cpp`, нет разбора `callback_data`. Коммит `chore(litbot): acceptance`. Живой запуск — спросить
  пользователя.

## Журнал

- 2026-12-06. План написан от кода на `6861059` после проб (`/mnt/pmb/probe-uno/`). Решения исполнителя
  1–9 — на проверку пользователю.
- Задача 1 (2026-12-06). `fake_bot::document`, `harness::user_t::send_document`; `test_handler` 22 → 26
  (N = 1 и 4: `on::media(document)` и `ask<tg::message>` получают документ).
- Задача 2 (2026-12-06). Демо удалено (`src/modules`, `test_demo`, `test_png`); `lit.model`, `lit.school`,
  `lit.access`, `lit.errors`, `litbot`, `test_lit` 8 (N = 1 и 4). **Ruling:** перечисления в сущностях
  хранилище не считает скалярами (`storage::scalar` — bool, целые, вещественные, строка): сущность с полем
  `enum` легла бы JSON-значением, а не таблицей — поэтому `student` хранит `approved`/`banned`/`teacher`
  (`bool`), `review.status` — `std::uint8_t` с `lit::when` и `status_of()`; цена — приведение в одном месте.
  **Ruling (ошибка плана):** в `Europe/Samara` (UTC+4) день меняется в 20:00 UTC, а не в 21:00 — тест
  `local_day` на 19:59:59Z / 20:00:00Z. `school` получил `day_start_unix`, `parse_day`, `grade_at`,
  `position_of` (нужны задачам 3, 7–9). Офлайн `unshare -rn`: «found 2 module(s): antiflood, errors; 2
  service(s): antiflood_buckets, school; 7 entit(ies)», затем отказ Postgres без сети — как ожидалось.
  Неизвестная секция `services.docx` (сервиса ещё нет) конфиг не отвергает.
- Задача 3 (2026-12-06). `lit.ui` (кнопки меню и заявок, `show_main_menu`, `send_main_menu`, `send_to` —
  `context(env, chat, chat)` с `reply`, проверка кириллицы без регулярных выражений), `lit.signup`
  (`/start`, `/menu`, `decide`). **Ruling:** кнопки всех меню — в `lit.ui` (а не по модулям): меню ссылается на
  кнопки задач 5–7 раньше, чем те написаны. Учителю без записи в `students` хватает списка в конфиге (кнопки
  заявок работают и до его `/start`). `test_lit` 34 (+13 на N).
- После задачи 3 (2026-12-06), автоматическая проверка безопасности: регистрация, начатая в другом чате
  (группа) и законченная после блокировки, перезаписывала запись (`insert`, иначе `update(x = rec)`) и
  снимала блокировку. Исправлено: только `insert`, иначе ответ по существующей записи; тест — запись
  `banned` и `decided_by` остаются (RED → GREEN, `test_lit` 36).
- Задача 4 (2026-12-06). Мост `bot/src/uno/uno_bridge.{h,cpp}` (офис — `frame::Desktop::create`, поиск
  `SearchWords` + `SearchCaseSensitive`, шрифт Times New Roman, `storeToURL` «MS Word 2007 XML»;
  `shutdown()` — `XDesktop::terminate()`), заглушка `uno_stub.cpp`; цель `lit_uno` — обычный C++ с
  SYSTEM-include сгенерированных заголовков (`cppumaker` один раз, штамп в `build/<preset>/uno_inc`),
  `CXX_SCAN_FOR_MODULES OFF`, `CXX_MODULE_STD OFF`. Сервис `lit.docx` (`single`, свой поток, очередь,
  `from_callback`; `UNO_PATH` из конфига в потоке). `test_docx` 3 (метка `libreoffice`: файл заполнен, после
  `stop()` число `soffice.bin` как до теста), `test_lit` 37 (выключенный сервис — «unavailable»); заглушка
  проверена `g++ -fsyntax-only`. Сообщения CMake «Disagreement of the location of the 'std' module» при
  новом `cmake --preset` — и в сборке `lib` до этого плана (`/tmp/5a8b.log`): свойство общей настройки
  `cbot_std`, сборка успешна; не трогаю.
- Задача 5 (2026-12-06). `lit.render` (`load_review`, `marks_of`, `person`, `review_card`, `marks_line`),
  `lit.reviews` (новый отзыв, «Мои отзывы», `/review N`), индексы `author_key`/`book_key` в модели (вставка по
  имени атомарна: двое, добавляющие одного автора одновременно, получают один номер) вместо поиска полным
  проходом. **Rulings:** (1) выбор «файл или текст» — один вопрос `ask<tg::message>` (документ или текст), а не
  кнопки `use_text`/`back_to_choice`: `ask<T>` ждёт один тип, и лишний шаг ученику не нужен; подтверждение —
  одна кнопка-тип `review_step{action}` (0 — подтвердить, 1 — назад). (2) Название — любая строка до 200
  символов, не только `[А-Яа-яЁёA-Za-z0-9\s]` старого бота: «Что делать?», «451° по Фаренгейту» иначе не
  сдать. (3) В словах кириллицей разрешён внутренний дефис (Римский-Корсаков, Сент-Экзюпери). (4) Проверка
  экранирования (Review Focus 4) — в задаче 8: в имена и названия `<` не проходит проверку ввода, проходит
  только в комментарий. GCC 16: внутренняя ошибка на фигурном временном объекте в цикле корутины
  (`load_review`) — именованные переменные, как в `docs/dev/gotchas.md`. `test_lit` 65.
- Задача 6 (2026-12-06). `lit.catalog` (авторы → книги → карточка книги; число книг у автора и отзывов у
  книги на кнопках, как в старом боте); в `lit.ui` — `page_slice` (структура `page_of` вместо пары: нужна и
  поправленная страница, и их число) и `pager_row` («⬅ n/m ➡», индикатор — кнопка `noop`, её обработчик в
  `signup`). `test_lit` 77.
- Задача 7 (2026-12-06). `lit.admin` (панель, классы с учениками, список класса, `/approve`, `/ban`,
  `/unban` с номером и слитно — правило `on::text` с охраной `id_command`, разбор без регулярных выражений);
  кнопки панели `unchecked_grades`, `organize` — в `lit.ui` (обработчики — задачи 8, 9). **Ruling:** ученику
  на кнопку и команду учителя — «Это только для учителей.» (`refuse_teacher_only`), а не общий отказ «вы
  заблокированы или не подтверждены»: подтверждённому ученику он неправдив. `test_lit` 95.
- Задача 8 (2026-12-06). `lit.grading` (классы с неоценёнными этим учителем, отзывы по одному с файлом и
  страницами, сетка 3 × 5, комментарий через `ask`, уведомление ученику сразу). **Rulings:** (1) переоценка и
  комментарий к уже оценённому — кнопки на карточке `/review N` у учителя (`row = 255`, `from_review`): из
  своего списка оценённый отзыв уходит (решение пользователя 4), другого места для «Переоценить» нет.
  (2) Кнопки оценки (`open_marks`, `set_mark`, `write_comment`) — в `lit.ui`: на них ссылается и `reviews`.
  (3) Отзыв считается оценённым, если у него есть оценка со значением (`has_grade`); один комментарий — не
  оценка. (4) Review Focus 1 проверен последовательными нажатиями двух учителей: у оценок разные ключи
  (`"<review>:<teacher>"`), перетереть чужую нечем; одновременность тут не добавляет случая. `test_lit` 119.
- Задача 9 (2026-12-06). `lit.season` (модуль `collection`: вопрос дат с отдельной ошибкой на каждый случай,
  подтверждение кнопкой `confirm_season{end_day, late_day}` вне диалога, объявление с закреплением всем
  подтверждённым кроме автора, задания `deadline{generation, stage}` на местную полночь после срока;
  `status_now` — статус при сдаче, его пишет `reviews`). **Rulings:** (1) первая дата раньше сегодняшней —
  ошибка («уже прошла»); спека этого не говорила, а прошедший срок сразу объявил бы конец сбора. (2) Тест
  перезапуска проверяет, что оба задания срока и запись сбора лежат в хранилище после пересоздания бота на
  `sqlite:` файле; что задание срока срабатывает — `season_flow` (N = 1, виртуальное время, память), что
  сохранённое задание срабатывает после перезапуска — `lib/tests/test_jobs`. **Найдено (стенд библиотеки,
  не исправлено):** `harness` с `virtual_time` на `sqlite:` файле — один `advance` на десятки лет истекает
  ожидания соединения пула сразу («database busy for 30000ms: every connection is leased», сотни раз), после
  чего соединения так и остаются занятыми и стенд не завершается (тест висел; логи со стеком на каждую ошибку
  заполнили `/tmp`). На памяти так не бывает. Похоже на утечку аренды соединения при истечении ожидания по
  виртуальным часам — разобрать отдельно в библиотеке. Ошибка теста: `advance_past` считал сдвиг от
  настоящего «сейчас», а не накопительно. `test_lit` 141.
- Задача 10 (2026-12-06). Приёмка: `lib` 119/119 (`openssl`, без `network`); бот `openssl` 2/2 (`test_lit`,
  `test_docx` с настоящим LibreOffice); бот `openssl-asan` и `openssl-tsan` — `ctest -LE libreoffice` 1/1,
  0 отчётов; `test_handler` библиотеки (задача 1 меняла стенд) под ASan и TSan — 26 проверок, 0 отчётов.
  Postgres: `test_lit` с `LITBOT_TEST_POSTGRES=postgres://postgres@127.0.0.1:5432` — своя база `litbot_test`
  на прогон (создаётся и удаляется через `psql`), N = 1 и 4, таблицы `cbot_students`, `cbot_reviews`,
  `cbot_marks` созданы из типов; `test_lit` 148 с Postgres, 143 без. Офлайн `unshare -rn`: «found 8
  module(s) …; 3 service(s) …; 9 entit(ies)». Grep: `std::thread` только в `docx.cpp`, разбора
  `callback_data` нет. **Rulings:** (1) `test_config` библиотеки читал `bot/config.example.json` и требовал
  `sqlite:cbot.db` — теперь только «роль по умолчанию задана»: пример конфига принадлежит боту. (2) Под
  санитайзерами GCC 16 даёт ложное `-Wuninitialized` в сгенерированном обработчике контрактов
  (`__tu_has_violation`) — у целей бота `-Wno-error=uninitialized` только в санитайзерных сборках (в
  библиотеке то же — по файлам; список файлов бота меняется вместе с кодом). (3) Шаг 2 плана предлагал
  переменную хранилища для всего `test_lit` — сделан отдельный прогон `postgres_smoke` на чистой базе:
  остальные тесты считают сущности и номера с нуля.
  **Найдено живым запуском пользователя (исправлено, `71394af`):** `/review` без номера — подсказка
  формата библиотеки «/review <id>» уходила с `parse_mode` HTML, Telegram отвергал («Unsupported start tag
  "id"»), обработчик ошибок писал стек в лог на каждое нажатие. Собственные ответы библиотеки (подсказка
  формата, `/help`, отмена, повтор вопроса, «что-то пошло не так») — простой текст: `context::plain()`
  экранирует его под HTML, MarkdownV2, Markdown. Тесты: `test_handler` 26 → 29 (HTML и MarkdownV2),
  `test_lit` — `/review` без номера при HTML.
- После приёмки (2026-12-06). **Разобрано (стенд библиотеки, задача 9):** утечки аренды не было.
  (1) `event_loop::advance` не ждал работу в пуле `offload` (запрос SQLite): виртуальное время уходило
  вперёд, пока соединение было занято, и ожидания пула истекали по своим 30 с — отсюда «every connection is
  leased». Теперь `advance` ждёт такую работу в реальном времени (`blocking_returned`; `test_core_time`).
  (2) «Не завершается» — честная цена: SQL-хранилище чистит просроченные строки каждые 60 с
  (`purge_loop`), и 73 виртуальных года — это ~38 млн настоящих запросов; виртуальное время на SQL —
  дни, не годы (комментарий у `harness_options::virtual_time`). (3) `harness` не возобновлял сохранённые
  задания при старте, как `cbot::bot` (`resume_stored` на шарде 0) — теперь возобновляет.
  `season_restart` проверяет, что срок срабатывает после перезапуска на `sqlite:` файле (срок — завтра).
