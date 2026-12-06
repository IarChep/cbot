---
description: "Простой внешний API фазы 3 (router, лямбды, фильтры); заменён фазой 5a — только модули."
status: superseded
---

# cbot phase 3 — простой внешний API: дизайн

Дата: 2026-11-16. Ветка-основа: `feat/phase2` (9269e2c).

## Зачем

Библиотека умеет много (свой event loop, HTTP/TLS, полный Bot API 10.4 из спеки, роутер, FSM,
очередь, SQLite/PostgreSQL/Redis), но написать на ней бота всё ещё трудно: `bot/src/main.cpp` —
147 строк и 28 импортов склейки, которую повторит каждый бот; диалог из двух вопросов — 4
обработчика и ручной разбор чисел; доступ к БД — свободные функции с двумя nullable-указателями.

Цель фазы: **бот из нескольких строк, понятный новичку**, с возможностями уровня aiogram
(middleware, FSM, клавиатуры, фильтры, под-роутеры), одним объектом для KV и SQL и диалогами в
виде обычной корутины. Нижние слои (net/tls/http/json/tg) остаются как есть.

Как это должно выглядеть (весь бот):

```cpp
import cbot;
using namespace cbot;

int main() {
  bot b(load_config());                      // config.json + CBOT_TOKEN; или bot b("123:TOKEN")

  b.command("start", "Что умеет бот", [](context& c) -> task<> {
    co_await c.reply(std::format("Привет, {}!", c.user().first_name));
  });

  b.command("signup", "Регистрация", [](context& c) -> task<> {
    auto name = co_await c.ask("Как вас зовут?");
    auto age  = co_await c.ask<int>("Сколько вам лет?", {.check = between(1, 150)});
    co_await c.db().exec("INSERT INTO users(id, name, age) VALUES(?, ?, ?)", c.user().id, name, age);
    co_await c.reply(std::format("Готово: {}, {}", name, age));
  });

  b.on_text([](context& c) { return c.text(); });   // эхо: вернул строку — она отправлена

  return b.run();
}
```

## Часть 1. Что есть сейчас и что с этим не так

### 1.1 Устройство (кратко)

| Слой | Модули | Суть |
|---|---|---|
| net | `cbot.net`, `.task`, `.socket` | однопоточный loop (IOCP/epoll), ленивый `task<T>`, `spawn`, `sleep`, `run_blocking` (пул), `async_mutex` |
| tls/http | `cbot.tls.*`, `cbot.http.*` | 4 TLS-бэкенда, свой HTTP/1.1 клиент и сервер, multipart |
| json | `cbot.json` | yyjson + рефлексия C++26 (`^^T`, `template for`): struct ⇄ JSON |
| tg | `cbot.tg.api` (+gen) | все методы/типы Bot API, `api(params)`, лимитер, `sent_message`, `keyboard`, polling/webhook |
| bot | `cbot.bot.context/router/queue/tools` | контекст, правила «первое совпадение», middleware, FSM на KV, per-chat очередь, jobs, `F`, antiflood, i18n |
| storage | `cbot.storage.*` | `kv_store` + `sql_database`; memory, sqlite, postgres, redis |
| app | `bot/src` | **конфиг, открытие хранилища, запуск, graceful shutdown** — всё в приложении |

### 1.2 Слабые места внешнего API

| # | Проблема | Где |
|---|---|---|
| A1 | Нет объекта «бот»: loop, http-клиент, api, storage, queue, stop, polling/webhook, `get_me`, `publish_commands`, shutdown склеивает приложение | `bot/src/main.cpp:35-147` |
| A2 | Конфиг (структура, валидация, `CBOT_TOKEN`, `level_of`, `open_storage` с `#ifdef`) живёт в приложении; каждый бот перепишет | `bot/src/config.*`, `main.cpp:40-55,92-97` |
| A3 | Диалог = N обработчиков + enum + struct + ручной `from_chars` + свой `/cancel`; состояние и данные — два разных API | `handlers/signup.cppm` (56 строк на 2 вопроса) |
| A4 | Каждая операция FSM — load+save: шаг `signup::name` делает 5 обращений к KV (router load, update=2, set=2) | `context.cppm` (`fsm::set/update`), `context.cpp:95-117` |
| A5 | Хранилище — два сырых nullable-указателя; `storage::get<stats>(c.kv(), std::string(key))`; SQL-результат — `vector<vector<variant>>` без маппинга на struct, хотя рефлексия есть; параметры — `vector<sql_value>` | `context.cppm:68-70`, `storage.cppm:22-45` |
| A6 | Нет атомарного инкремента: `/stats` делает get→set через `co_await`, а чаты идут параллельно → счётчик теряет обновления | `handlers/stats.cppm:19-27` |
| A7 | `c.chat_id()` — optional (`*c.chat_id()`), `c.user()` — указатель (`c.user() ? … : …`) | `context.cppm:63-64` |
| A8 | `reply(text, kb)` принимает только inline-клавиатуру; reply-клавиатур, `remove`, parse_mode по умолчанию, ответа-цитаты нет; хелперы только для фото/документа; эхо медиа — switch на 8 веток (хотя есть `copyMessage`) | `context.cppm:73-87`, `handlers/echo.cppm` |
| A9 | Порядок регистрации — скрытый контракт: «echo последним», «on_state до on_text» | комментарии в `main.cpp:105`, `signup.cppm:19`, `router.cppm:60` |
| A10 | Обработчики сообщений срабатывают и на `edited_message`/`channel_post` (`msg()` сливает 4 вида): отредактировал `/remind` — напоминание создано повторно | `context.cpp:11-16`, `router.cpp:84-105` |
| A11 | Остальные виды апдейтов (inline_query, my_chat_member, join_request, платежи…) не маршрутизируются вообще: нет ни user, ни ключа очереди | `context.cpp`, `queue.cpp:55-63` |
| A12 | Фильтр к команде не приложить (только отдельный `when`); под-роутеров нет; из middleware в обработчик нечем передать данные | `router.cppm:63-83` |
| A13 | Аргументы команды — сырая строка, разбор руками | `handlers/remind.cppm:11-20` |
| A14 | Зависимости (`jobs`, `i18n`) протаскиваются вручную: `register_remind(router, jobs)`, `tr` в захвате лямбды | `main.cpp:112`, `start.cppm:33` |
| A15 | Путаница имён: `reply` = «отправить в чат» (не цитата), `answer` = ответ на callback; `api.send(params)` и `api.send(http::request)` — перегрузки с разным смыслом; три способа вызвать метод API | `context.cppm`, `api_core.cppm:83,101` |

### 1.3 Дублирование

| # | Что повторяется | Где |
|---|---|---|
| D1 | Две системы фильтров: лямбды `on_text/on_media/on<K>` в роутере и `F::…` в tools; `!c.callback() && c.msg()` — 6 раз; при этом `F::text()` = «текст или подпись», а `on_text` = «только текст» | `router.cpp:107-118`, `router.cppm:68,113`, `tools.cpp` |
| D2 | sqlite и postgres: одинаковые `locked()`, `run()`, `transaction()` (BEGIN/COMMIT/ROLLBACK), `tx_view`, `unlock_on_exit` и 4 метода KV поверх SQL; таблицы при этом зовутся по-разному (`kv` / `cbot_kv`) | `sqlite.cpp:74-126`, `postgres.cpp:120-206` |
| D3 | «rethrow → `log::exception`» в 6 местах | `router.cpp:20-39`, `queue.cpp:25`, `tools.cpp:18`, `loop.cpp:18`, `updates.cpp:33` |
| D4 | Разбор команды выполняется в каждом правиле-команде заново, и матчер мутирует контекст (`set_args`) | `router.cpp:84-105` |
| D5 | 4 одинаковых `catch` в polling; каждый апдейт парсится дважды; локальные `get_updates_params`/`set_webhook_params` дублируют сгенерированные `tg::get_updates`/`tg::set_webhook` | `updates.cpp:14-27,70-88` |
| D6 | Обход «message / edited / channel_post / edited_channel_post» написан дважды | `context.cpp:12`, `queue.cpp:56` |
| D7 | Ошибки ловятся в двух местах: обработчик — в `route()`, middleware — в `dispatch()` | `router.cpp:142-171` |

### 1.4 Неочевидное и хрупкое внутри

| # | Что | Где | Чем грозит |
|---|---|---|---|
| F1 | Имя состояния и префикс callback — **неквалифицированное** имя типа (`identifier_of`) | `json.cppm:43-55`, `keyboard.cppm:11` | два `enum class step` / два `struct press` в разных модулях молча перехватывают чужие апдейты |
| F2 | Ошибка обработчика не проходит через middleware (ловится раньше) | `router.cpp:160-168` | middleware-метрики/транзакции не видят сбой |
| F3 | Растут без очистки: `api::chat_next_`, корзины antiflood; истёкшие FSM-записи удаляются только при чтении | `api_core.cppm:112`, `tools.cpp:162`, `context.cpp:103` | утечка памяти/места у бота с большим числом чатов |
| F4 | `fsm::default_ttl` — изменяемая статическая глобаль; `context::state_cache`, `set_args`, конструктор с сырыми указателями — публичные | `context.cppm:23,116` | внутренности в публичном API |
| F5 | Ожидание событий опросом: `while(!stop) sleep(200ms)`, `queue.idle` каждые 5 мс | `main.cpp:83`, `queue.cpp:47` | нет примитива «событие» |
| F6 | `spawn(lambda_с_захватом())` — висячие захваты (лямбда-корутина умирает раньше кадра); безопасного `spawn(callable)` нет | `loop.cpp:140` | UB в самом естественном для новичка коде |
| F7 | Загрузка файлов через `thread_local` коллектор во время сериализации; multipart заново парсит только что собранный JSON | `input_file.cppm:44-62`, `api.cpp:38-67` | скрытое глобальное состояние (работает, но неочевидно) |
| F8 | Лимитер выбирает методы по префиксу имени (`send*`, `edit*`…); 429 не сдвигает слоты | `api.cpp:21-35` | приемлемо, отметить |
| F9 | Одно соединение + один мьютекс на БД: долгая транзакция останавливает KV/FSM всех чатов | `sqlite.cppm:13`, `postgres.cppm:11` | известное ограничение, пул — позже |
| F10 | Webhook: апдейт подтверждается до обработки; сервер нельзя остановить (у polling есть stop-token) | `updates.cpp:113-129` | асимметрия режимов |
| F11 | `next` «вызывать не более одного раза» не проверяется | `router.cppm:38` | двойная обработка при ошибке в middleware |
| F12 | Разнобой: `sqlite_db`/`postgres`/`redis`; `open_sqlite` синхронный, `open_postgres` — task, `make_memory_kv` → unique_ptr, остальные → shared_ptr; `input_file::id/path` vs `from_url/from_bytes`; модуль-сборник `tools` | storage, `input_file.cppm`, `tools.cppm` | трудно угадывать имена |

### 1.5 Аудит рефлексии

Рефлексия (`^^T`, `template for`, `[:m:]`) используется **только в `cbot.json`** (9 мест): поля
struct ⇄ ключи JSON, имена enum, «поле без инициализатора = обязательное», `type_name`. Все эти
применения по делу, излишних нет. Теги вариантов (`json_type`/`json_tag`, 183 типа) рефлексией не
заменить: значение тега не равно имени типа — оставить как есть.

| # | Наблюдение | Где | Вердикт |
|---|---|---|---|
| R1 | Цикл «enum ⇄ имя» написан трижды (`enum_key`, чтение, запись), каждый раз со своим `define_static_array(enumerators_of(^^T))` | `json.cppm:52,215,292` | один `enum_name(E)` / `enum_from(string_view)`; экспортировать — пригодится FSM и `F` |
| R2 | `type_name` / `enum_key` — неквалифицированные имена (см. F1) | `json.cppm:43-55` | `qualified_name<T>()` через `parent_of` |
| R3 | `variant_class`: генератор дважды выписывает список из 29 альтернатив (`rich_text`: база и `using json_variant`) только чтобы JSON узнал базу | `types.cppm:3037-3039`, `json.cppm:96` | после поддержки `bases_of` (нужна для конфига) определять «база — `std::variant`» рефлексией, алиас убрать из генератора |
| R4 | `access_context::unchecked()` при том, что тип обязан быть агрегатом | `json.cppm:107` | `unprivileged()`; приватные поля сериализовать не должны |
| R5 | `is_optional/is_shared/is_vector/is_variant` — частичные специализации | `json.cppm:69-76` | **оставить**: 8 понятных строк; замена на `template_of(^^T)` была бы рефлексией ради рефлексии |
| R6 | **Упущено:** вид апдейта. `tg::update` — 29 optional-полей, а `context::msg/user/chat_id` и `queue::key_of` вручную перебирают 5 из них | `context.cpp:11-34`, `queue.cpp:55-63` | `template for` по полям `tg::update`: найти заполненное, взять имя, достать `.from` / `.chat` / `.message.chat`, если у типа поля они есть (`requires`). ~25 строк закрывают A11 и D6 и сами подхватывают новые версии Bot API |
| R7 | **Упущено:** строки SQL → struct, аргументы команд → параметры обработчика, имена параметров в подсказке «Формат: …», `insert(struct)`, типизированные отложенные задачи | — | входит в эту фазу (3.3, 3.6, часть 5) |
| R8 | **Упущено:** проверка «тип сериализуем» — сейчас `static_assert(is_aggregate)` в глубине `read/write`, ошибка указывает во внутренности json | `json.cppm:247,297` | `concept json::serializable`, проверяется на границе API (`db.set`, `state().set`, `button(text, T)`, `ask<T>`) |
| R9 | Не рефлексия, но рядом: `chat.type` и подобные — `std::string`, сравниваются с литералами (`"private"`); в сгенерированных типах 0 enum | `types.cppm:491`, `tools.cpp:107-116` | **не генерировать enum**: неизвестное значение от новой версии Bot API ломало бы разбор всего апдейта. Оставить строки + `F::private_chat()` |
| R10 | **Подтверждено замером (см. 1.7)** и оказалось шире гипотезы: дорого не только инстанцирование JSON, но и синтез конструкторов/деструкторов графа `tg::message` в каждом модуле пользователя | `api_core.cppm:161-175`, `sent_message.cppm`, `types.cppm` | задача 3 плана: найти и убрать патологию в типах, (де)сериализацию инстанцировать один раз в библиотеке |

### 1.6 Аудит шаблонов и концептов

Концептов четыре осмысленных (`api_params`, `tls_engine`, json-внутренние, `command_name` как
consteval-проверка) — этого скорее мало, чем много. Оверинжиниринг точечный.

| # | Наблюдение | Где | Вердикт |
|---|---|---|---|
| T1 | `keyboard`: deducing `this Self&&` на 4 методах. Цепочка на временном и так работает с обычным `keyboard&` + `operator inline_keyboard_markup() const` | `keyboard.cppm:35-63` | **лишнее** → обычные методы, возвращающие `keyboard&` |
| T2 | `api_methods<Api>` — CRTP c `self()` ради ~200 сгенерированных однострочников | `methods.cppm:2150+` | вот здесь deducing this уместен: `auto send_message(this auto& self, tg::send_message p)` — CRTP-параметр и `self()` уходят |
| T3 | `basic_tls_stream<E>`: шаблон с единственной инстанциацией (`default_engine` выбирается `#if`), подмены движка в тестах нет | `tls.cppm:33-88` | обычный класс `tls_stream` + `static_assert(tls_engine<default_engine>)`; концепт остаётся как описание интерфейса бэкенда |
| T4 | `router::on<media_kind K>` — NTTP там, где достаточно аргумента функции | `router.cppm:66-69` | `on_media(kind, h)` (уже в 3.3) |
| T5 | Пять способов вызвать метод API: `api(p)`, `api.method(p)`, `api.send(p)`, `api.call<R,P>("name", p)`, `api.call_raw`; плюс `context::operator()(p)` | `api_core.cppm:57-77`, `context.cppm:84` | публичны: `api.method({...})` (основной, автодополнение), `api(p)` (обобщённый код), `api.send(p)` (→ `sent_message`), `call_raw` (аварийный выход). `call<R,P>` — во внутренности, `context::operator()` удалить |
| T6 | `requires std::is_enum_v<E>` повторён 7 раз | `context.cppm`, `router.cppm`, `json.cppm` | один `concept enumeration` |
| T7 | `on_callback<T, F>`, `fsm::update<T, F>`: `F` не ограничен — ошибка в лямбде пользователя всплывает из глубины корутины | `router.cppm:108`, `context.cppm:165` | `requires std::invocable<F&, context&, T>` и т.п.; для адаптера обработчиков — `static_assert` с перечнем допустимых сигнатур (см. анти-цели) |
| T8 | Тройное стирание типа у правила: `filter` (move_only_function) заворачивается в лямбду и снова в `move_only_function` (`rule::match`); `predicate` — третья обёртка на `std::function` | `router.cpp:120-123`, `tools.cppm:44` | один тип `predicate` (4.2) |
| T9 | `on_callback<T>` разбирает JSON кнопки дважды: в матчере и в обработчике | `router.cppm:109-116` | матчер сравнивает только префикс; разбор один раз в обработчике, ошибка разбора → лог + `answer()` |
| T10 | `run_driver<T>`: параметр шаблона не используется | `loop.cppm:139-147` | убрать параметр |
| T11 | `keyboard::button(text, T)`: ограничение `!convertible_to<string> && is_aggregate` подобрано под перегрузку | `keyboard.cppm:52` | `json::serializable` (R8) |
| T12 | Уместно, не трогать: `log::fmt` (consteval + `source_location`), `command_name`, `transport` как `move_only_function` (шов для тестов), виртуальные `kv_store`/`sql_database` (выбор в рантайме), приватные шаблоны `sent_message::targeted/edit` в implementation unit, `task<T>` | — | — |
| T13 | **Упущено:** концепты для новых границ API | — | `sql_param`, `sql_row`, `json::serializable`, `handler_for<Kind>` — чтобы ошибка называла нарушенное требование, а не строку внутри библиотеки |

### 1.7 Замер времени компиляции (R10)

GCC 16.1 (MSYS2), `-Og -g -freflection`, один файл, `-ftime-report`; модуль-проба импортирует
`cbot.prelude` и регистрирует один обработчик. Разброс между прогонами — до ×2 (фоновая нагрузка),
порядок величин устойчив.

| Проба | Время | из них overload resolution | Функций `cbot::` в .obj | из них `json::detail` | .obj |
|---|---|---|---|---|---|
| только `import` | 2.1 с | 0.1 с | 1 | 0 | 5.8 МБ |
| `co_await c.answer("ok")` | 3.5 с | 0.6 с | 15 | 0 | 5.9 МБ |
| `co_await c.reply("ok")` | 152 с | 134 с | 384 | 0 | 10.0 МБ |
| `co_await c.api().send_dice({...})` | 225 с | 157 с | 1853 | 1506 | 32.1 МБ |
| `handlers/ping.cppm` (`reply`) | 85 с | 71 с | 384 | 0 | 11.1 МБ |
| `handlers/remind.cppm` (`api.send_message`) | 187 с | 130 с | — | 1510 | 32.4 МБ |
| `handlers/echo.cppm` (8 типов `reply(P)`) | 208 с | — | — | 1536 | 32.8 МБ |
| перемещение одного `tg::message` | 114 с | 101 с | 127 | 0 | 3 МБ |
| перемещение `tg::rich_text` | 8 с | 2.7 с | 18 | 0 | 2 МБ |
| перемещение `tg::chat` | 2 с | 0.9 с | 2 | 0 | <1 МБ |

Выводы:
1. **Импорт модулей дёшев (2 с).** Вся цена — в том, что инстанцируется в модуле пользователя.
2. **Главная цена — не JSON.** Один `c.reply("ok")` стоит 1.5–2.5 минуты: `sent_message` хранит
   `tg::message` по значению, и компилятор синтезирует в модуле пользователя 384 неявных
   конструктора/деструктора графа `tg::message`; почти всё время — разрешение перегрузок.
   Диагноз (пробы `lib/tools/compile_probe.sh type:<тип>` по всем 77 типам полей сообщения):
   одного виновного типа нет — самый дорогой стоит 4 с, сумма по всем 90 с, столько же, сколько
   перемещение самого `tg::message` (101 с). То есть это ~0.4–0.9 с на каждую неявную функцию,
   помноженные на сотни типов. Гипотеза про `tg::rich_text` опровергнута (8 с).
   Следствие: чинить отдельный тип бессмысленно; модуль пользователя не должен работать с
   `tg::message` по значению — результат отправки возвращается дескриптором `sent_message`,
   чьи конструкторы и деструктор определены в библиотеке.
3. **JSON добавляет** ~1500 функций, +22 МБ к объектному файлу и десятки секунд на каждый модуль,
   напрямую вызывающий метод API.
4. Сейчас любой модуль обработчиков компилируется 1.5–3.5 минуты — это противоречит цели
   «быстро и просто» сильнее, чем любой пункт раздела 1.2.

**После задачи 3 плана** (2026-11-16, те же пробы): сокращённые методы API — обычные функции-члены,
определённые в сгенерированном `methods.cpp` библиотеки; методы с результатом Message возвращают
`sent_message` (держит `shared_ptr<const message>`, его специальные функции определены в `api.cpp`).

| Проба | Время | overload resolution | Функций `cbot::` | `json::detail` | .obj |
|---|---|---|---|---|---|
| `co_await c.answer("ok")` | 4 с | 0.7 с | 15 | 0 | 4 МБ |
| `co_await c.reply("ok")` | 4 с | 0.5 с | 28 | 0 | 4 МБ |
| `co_await c.api().send_dice({...})` | 6 с | 1.2 с | 66 | 0 | 6 МБ |

Обобщённый вызов `api(params)` и работа с `tg::message` по значению в модуле пользователя по-прежнему
стоят минуты — это записано в комментарии к `tg::api`.

## Часть 2. Цели, не-цели, анти-цели

**Цели**
1. Бот «hello world» ≤ 10 строк; демо-бот (`bot/`) после миграции — `main.cpp` ≤ 30 строк, без
   собственного конфиг-парсера и без `open_storage`.
2. Диалог/авторизация/цепочка шагов — одна корутина (`co_await c.ask(...)`).
3. Паритет с aiogram по повседневному: middleware (с пробросом ошибок и данных), FSM с
   персистентностью, фильтры на любом правиле, под-роутеры, inline- и reply-клавиатуры.
4. Один объект `db`: KV (типизированный, TTL, атомарный счётчик) и SQL (параметры вариадиком,
   строки → struct через рефлексию, транзакции, миграции).
5. Убрать дубли D1–D7 и хрупкости F1–F6, F11, F12.
6. Модуль с обработчиками компилируется за секунды, а не минуты (1.7).

**Не-цели:** ORM/конструктор запросов (кроме `db.insert`, часть 5); пул соединений (часть 5);
персистентные `ask`-диалоги; многопоточный loop; отмена корутин общего вида; сцены/визарды aiogram-dialog; переписывание
F7–F10 (только отмечены).

**Анти-цели:** новый слой, под которым старый API остаётся вторым «правильным» способом (должен
быть один очевидный путь); макросы в пользовательском коде; магия, из-за которой ошибка
компиляции в обработчике нечитаема (каждый адаптер сигнатур обязан иметь `static_assert` с
человеческим текстом).

## Часть 3. Что меняется для пользователя

### 3.1 `cbot::bot` и модуль `cbot`

`import cbot;` заменяет `cbot.prelude` (prelude удаляется). Имена лежат прямо в `cbot::`
(`bot`, `context`, `router`, `task`, `sleep`, `spawn`, `all`, `F`, `keyboard`, `reply_keyboard`,
`input_file`, `config`, `load_config`, `database`), `cbot::tg::` — типы и методы Bot API.
Нынешний namespace `cbot::bot` переименовывается в `cbot::` (класс `bot` занимает имя).

```cpp
class bot : public router {
 public:
  explicit bot(config cfg);
  explicit bot(std::string token);          // остальное по умолчанию: polling, storage "memory"
  int run();                                // блокирует; 0 — штатная остановка, 1 — ошибка (уже залогирована)

  tg::api& api();
  database& db();                           // после старта (в обработчиках, on_startup, jobs)
  jobs_t jobs;                              // бывший bot::jobs
  i18n texts;                               // c.tr("key", args...)
  const tg::user& me() const;               // после старта

  bot& on_startup(std::move_only_function<task<>(bot&)>);
  bot& on_shutdown(std::move_only_function<task<>(bot&)>);
  bot& migrate(std::vector<std::string> steps);   // см. 3.6
};
```

`run()` делает всё, что сейчас делает `main.cpp`: loop, Ctrl+C (первый — дождаться обработчиков
≤ 10 с, второй — сразу), http/tls, открытие хранилища, миграции, `get_me` → username,
`setMyCommands`, polling или webhook, per-chat очередь, `on_startup/on_shutdown`. `config_error`
печатается одной строкой без стека. Нижние классы (`tg::api`, `router`, `update_queue`,
`tg::run_polling`) остаются публичными для тех, кто собирает запуск сам, и для тестов.

### 3.2 Конфиг (в библиотеке)

```cpp
struct config {
  std::string token;                 // или CBOT_TOKEN (побеждает)
  run_mode mode = run_mode::polling;
  tg::webhook_config webhook;
  std::string storage = "memory";    // или CBOT_STORAGE (побеждает)
  std::string parse_mode;            // "", "HTML", "MarkdownV2" — по умолчанию для всех отправок
  int dialog_timeout_s = 600;        // ask() и FSM-состояния; 0 = бессрочно
  std::string log_level = "info";
  std::string ca_file;
};
template <class T = config> T load_config(std::filesystem::path = "config.json");
```

- `storage` — одна строка-URL вместо секции с полями на все случаи:
  `memory` · `sqlite:cbot.db` · `postgres://user:pass@host/db` · `redis://:pass@host:6379/0?prefix=cbot:`.
  Недоступный в сборке вид → `config_error` со списком доступных (как сейчас).
- Свои поля — наследованием: `struct my_config : cbot::config { std::int64_t admin = 0; };`
  `auto cfg = load_config<my_config>();` Для этого `cbot.json` учится разворачивать базовые классы
  (`std::meta::bases_of`) в тот же JSON-объект.
- Файла нет, но `CBOT_TOKEN` задан → работает на значениях по умолчанию.
- **Ломает формат:** `storage:{kind,path,url,redis}` → строка; `tls.ca_file` → `ca_file`.

### 3.3 Обработчики и маршрутизация

Сигнатуры (адаптер выводит по типу вызываемого):

| Обработчик | Поведение |
|---|---|
| `(context&) -> task<>` | как сейчас |
| `(context&) -> void` | синхронный |
| возвращает `std::string` / `string_view` / `const char*` (или `task<std::string>`) | результат отправляется как `c.reply(...)`; пустая строка — ничего |
| `command`: `(context&, A1, A2, …)` | аргументы команды разбираются по пробелам: целые, `double`, `std::string`; последний `std::string` забирает хвост; `std::optional<T>` — необязательный. Не разобралось → ответ «Формат: /remind <seconds> <text>» (имена параметров — из рефлексии, текст задаётся в `b.texts`), обработчик не вызывается |
| `on_callback<T>`: `(context&, T)` | как сейчас |

Регистрация (у `router`, значит и у `bot`). У каждого метода последний необязательный параметр —
фильтр `F`:

```cpp
b.command("ban", "Забанить", handler, F::from(cfg.admin));
b.on_text(h);        b.on_media(h);       b.on_media(media_kind::photo, h);   // вместо on<K>
b.on_callback(h);    b.on_callback<T>(h);
b.on_state(signup::age, h);
b.on_edited(h);      b.on_channel_post(h);   b.on_inline(h);
b.on(F::update(&tg::update::my_chat_member), h);   // любой вид апдейта; `when` переименован в `on`
b.use(middleware);   b.on_error(h);
b.include(std::move(sub));   // под-роутер со своими filter()/use()
```

Правила выбора (заменяют «порядок регистрации — всё»):

1. `command`, `on_text`, `on_media`, `on_state`, `ask` видят **только новые сообщения**
   (`update.message`). Правки и посты каналов — только через `on_edited` / `on_channel_post` (A10).
2. Приоритет: ожидающий `ask` этого (чат, пользователь) → правила текущего состояния FSM →
   команды → остальное в порядке регистрации. «Регистрируй echo последним» остаётся верным только
   среди catch-all правил.
3. `on_text` = сообщение с `text` (не подпись). `F::text()` приводится к тому же смыслу,
   для подписи — `F::caption()`.
4. Под-роутер: `router admin; admin.filter(F::from(id)); admin.use(mw); b.include(std::move(admin));`
   Его правила участвуют в общем порядке на месте `include`; его middleware оборачивает только их.
5. Исключение обработчика проходит наружу через все middleware (F2) и ловится один раз, затем
   `on_error` (или лог). Повторный вызов `next` — `std::logic_error`.
6. Данные из middleware в обработчик: `c.set(value)` / `c.get<T>()` (по типу; `get` бросает
   понятную ошибку, `c.find<T>()` → указатель).
7. Два `on_callback<T>` с одинаковым префиксом и два enum состояний с одинаковым ключом →
   исключение при регистрации; ключ состояния строится из **квалифицированного** имени (F1).

### 3.4 `context`

```cpp
const tg::message& msg();          // бросает, если апдейт без сообщения; has_msg() для проверки
const tg::user&    user();         // то же; has_user()
std::int64_t       chat_id();      // то же; has_chat()
std::string_view   text();  std::string_view args();
const tg::update&  update();       // было upd()
cbot::bot& bot();  tg::api& api();  database& db();  fsm& state();

task<sent_message> reply(std::string text, markup = {});      // markup: keyboard, reply_keyboard,
task<sent_message> reply(P params);                           //   remove_keyboard(), force_reply
task<sent_message> quote(std::string text, markup = {});      // ответ-цитата на это сообщение
task<sent_message> reply_photo/…document/…video/…audio/…voice/…sticker(input_file, caption = {});
task<sent_message> copy_to(std::int64_t chat);                // copyMessage; эхо = c.copy_to(c.chat_id())
task<>             edit(std::string text, keyboard = {});     // сообщение под кнопкой
task<>             answer(std::string toast = {}, bool alert = false);   // авто, если не вызван
std::string        tr(std::string_view key, args...);         // b.texts по языку пользователя

task<T>            ask<T = std::string>(std::string question, ask_options<T> = {});   // 3.5
task<std::size_t>  choose(std::string question, std::vector<std::string> options);    // inline-кнопки
```

`chat_id()/user()/msg()` бросают `cbot::error("this update has no chat")` вместо optional/nullptr:
в обработчиках сообщений и кнопок значение есть всегда, а проверка нужна только в общих
middleware. `parse_mode` из конфига подставляется в `tg::api` для любого метода, у которого есть
поле `parse_mode` и оно не задано. `received`, `raw()` остаются; `set_args`, `state_cache`,
публичный конструктор с указателями уходят во внутренности.

Клавиатуры: `keyboard` (inline) без изменений; добавляются
`reply_keyboard{}.button("Да").button("Нет").row().contact("Мой номер").location("Где я").resize().one_time()`
и `remove_keyboard()`.

### 3.5 Диалоги

**Корутинный диалог (`ask`) — основной способ.**

```cpp
struct ask_options<T> {
  std::function<bool(const T&)> check;      // between(a,b), not_empty(), свои
  std::string retry;                        // текст при неверном вводе; по умолчанию из b.texts
  markup keyboard;                          // показать вместе с вопросом
};
```

- `ask<std::string>` ждёт текст; `ask<int|int64|double>` — число; `ask<tg::message>` — любое
  сообщение (фото, контакт…); `ask<T>` для struct кнопки — нажатие (`keyboard{}.button("Да", yes{})`).
  Неверный ввод → `retry` и ждём дальше, обработчик этого не видит.
- После `ask` тот же `c` смотрит на ответ: `c.msg()`, `c.text()` — уже новое сообщение.
- Прерывание: `/cancel` (имя в `b.cancel_command`, команда регистрируется сама) или таймаут
  `dialog_timeout_s` → в корутину бросается `dialog_cancelled`; если её не поймали — диспетчер
  молча завершает диалог и (для `/cancel`) отвечает `b.texts["cancelled"]`. Любая **другая
  зарегистрированная команда** тоже прерывает диалог и затем выполняется как обычно.
- Ключ ожидания — (чат, пользователь): в группе чужие сообщения диалог не трогают.
- **Ограничение (явное):** состояние живёт в кадре корутины, т.е. в памяти. Перезапуск бота
  обрывает такие диалоги; следующее сообщение пользователя пойдёт по обычным правилам. Нужна
  переживаемость перезапуска — FSM ниже.

**FSM на хранилище — для длинных/переживающих перезапуск сценариев.** API остаётся, упрощается:

```cpp
co_await c.state().set(signup::age);            // состояние
co_await c.state().set(signup::age, form);      // состояние + данные одной записью
auto form = co_await c.state().data<signup_form>();
co_await c.state().clear();
b.on_state(signup::age, handler /*, F::callback() чтобы ловить и кнопки */);
```

Запись (состояние+данные) загружается один раз на апдейт и кешируется в контексте, каждая
операция — одна запись в KV (A4). TTL — `dialog_timeout_s` через TTL хранилища (3.6), статическая
`fsm::default_ttl` удаляется. `update<T>(f)` остаётся как сахар. `/cancel` очищает и состояние FSM.

### 3.6 `database`: KV и SQL в одном объекте

```cpp
auto& db = c.db();                                    // или b.db()
// KV — работает с любым storage
co_await db.set("stats", s);                          // любой рефлексируемый тип / скаляр / строка
co_await db.set("otp:42", code, 5min);                // TTL
auto s = co_await db.get<stats>("stats");             // optional<T>
auto n = co_await db.incr("updates");                 // атомарно → int64 (A6)
co_await db.remove("k");   auto all = co_await db.scan<T>("prefix:");
// данные пользователя/чата (ключ user:<id>:<тип>)
auto p = co_await c.user_data<profile>();   co_await c.set_user_data(p);    // и chat_data
// SQL — sqlite/postgres; на memory/redis бросает storage_error("SQL needs sqlite or postgres storage")
auto rows = co_await db.query<user_row>("SELECT id, name, age FROM users WHERE age > ?", 18);
auto one  = co_await db.one<user_row>("SELECT … WHERE id = ?", id);        // optional<user_row>
auto cnt  = co_await db.one<std::int64_t>("SELECT count(*) FROM users");   // скаляр — первый столбец
auto changed = co_await db.exec("UPDATE users SET age = ? WHERE id = ?", age, id);   // затронуто строк
co_await db.tx([&](database& tx) -> task<> { … });                         // commit / rollback при throw
```

- Строка → struct: столбец ищется по имени поля; типы `bool`, целые, `double`, `std::string`,
  `std::optional<…>` (NULL). Нет столбца для поля без значения по умолчанию или не тот тип →
  `storage_error` с именем столбца. Лишние столбцы игнорируются.
- Параметры — вариадик тех же типов (+ `std::optional` → NULL); плейсхолдер `?` везде.
- Миграции: `b.migrate({"CREATE TABLE users(…)", "ALTER TABLE users ADD …"})` — шаги применяются
  по порядку при старте, каждый в транзакции; номер последнего — в таблице `cbot_schema`.
  Правило для пользователя: только дописывать в конец.
- `storage = "memory"` в сборке с SQLite открывает SQLite `:memory:` — SQL работает и в демо.
  Без SQLite — прежняя map (только KV).
- Низкоуровневые `kv_store`/`sql_database` остаются точкой расширения (свой адаптер);
  `db.kv()` / `db.sql()` дают к ним доступ, `redis::command()` — через `db.kv()`.

### 3.7 Корутины

| Добавляется | Зачем |
|---|---|
| `spawn(callable)` — хранит вызываемое вместе с кадром | безопасные лямбды с захватом (F6); `spawn(task)` остаётся |
| `co_await all(a, b, …)` → tuple; `all(std::vector<task<T>>)` | параллельные запросы к API/БД |
| `event` (`set()`, `co_await wait()`, `wait(timeout)` → bool) | вместо опроса (F5); на нём стоят `ask`, остановка, `queue.idle` |
| `co_await mutex.scoped()` — RAII-замок | убирает два `unlock_on_exit` |
| `co_await c.sleep(1s)` не нужен — есть `sleep(1s)` | — |

В документации — один абзац «три правила корутин»: обработчик-лямбда пишет `-> task<>`; `task`
без `co_await` не запускается (`[[nodiscard]]` подскажет); фоновая работа — `spawn(лямбда)` или
`b.jobs`.

## Часть 4. Что меняется внутри

### 4.1 Сессия апдейта и `ask`

Сейчас задача очереди владеет `context` на своём кадре и `co_await`-ит обработчик. Так `ask`
невозможен: обработчик, ждущий следующее сообщение того же чата, заблокировал бы очередь чата.

Новое: диспетчер создаёт **сессию** — `shared_ptr` с `context` и корутиной обработчика,
запущенной отдельно. Задача очереди ждёт `event` «сессия завершилась **или припарковалась** в
`ask`». Припаркованная сессия лежит в `waiters_[(chat,user)]` и не считается in-flight.
Следующий апдейт этого ключа: диспетчер (после middleware) находит ожидающего, проверяет
правила прерывания (3.5), подменяет апдейт в `context` сессии, будит корутину и снова ждёт
«завершилась или припарковалась». Порядок внутри чата сохраняется, очередь не блокируется.
Таймаут — таймер loop, который будит сессию с флагом отмены. При остановке бота припаркованные
сессии уничтожаются (кадры корутин разрушаются, деструкторы локальных объектов отрабатывают).

Middleware для апдейта-ответа выполняются (antiflood, счётчики видят его); `next()` у них
возвращается, когда сессия снова припаркуется или закончится.

### 4.2 Роутер

- Разбор команды один раз в диспатче (имя, упоминание бота, аргументы) → поля контекста; матчер
  команды — сравнение строк, без побочных эффектов (D4). Команды — в `unordered_map`.
- Один тип фильтра `predicate` (`F`): `on_text/on_media/…` реализованы через те же `F::…`,
  отдельный `filter`/лямбды удаляются (D1). Вид апдейта определяется одной функцией
  `update_kind(const tg::update&)` + `chat_of/user_of`, которыми пользуются `context` и
  `update_queue::key_of` (D6); поддерживаются все виды апдейтов, где есть `from`/`chat` (A11).
- Адаптер сигнатур — одна шаблонная функция `make_handler(F)`, покрытая `static_assert`-ами.
- Один `try/catch` в `dispatch` (D7); `log::exception(std::exception_ptr)` в `cbot.log` заменяет
  шесть копий rethrow-блока (D3).
- Правило хранит указатель на свой роутер (для цепочки его middleware/фильтра); `include`
  переносит правила в общий список.

### 4.3 Хранилище

- `sql_kv` — `kv_store` поверх любого `sql_database` (таблица `cbot_kv(key, value, expires_at)`):
  заменяет 4+4 метода KV в sqlite/postgres. Драйвер реализует только `exec` (блокирующий вызов);
  общий базовый класс даёт `locked/run/transaction/tx_view` (D2). В SQLite существующая таблица
  `kv` переименовывается при открытии.
- `kv_store` получает `set(key, value, ttl)` и `incr(key, by)`: redis — `SET … EX` / `INCRBY`;
  sql — `expires_at` + `UPDATE … RETURNING`/upsert в одной команде; memory — поле в map.
  Просроченные строки SQL/memory чистит фоновая задача раз в минуту (F3).
- `database` — конкретный класс: `shared_ptr<kv_store>` + `shared_ptr<sql_database>` (может быть
  пустым) + шаблонные методы 3.6. Маппинг строк — `template for` по полям, как в `cbot.json`.
- `open_storage(url)` → `task<database>` в библиотеке (единственное место с `#ifdef` бэкендов).
  Имена классов: `sqlite`, `postgres`, `redis`, `memory`; все `open_*` возвращают `task<shared_ptr<…>>`.

### 4.4 Прочее

- `tg::api`: `default_parse_mode`; `api.send(http::request)` → `api.raw_request(...)` (A15);
  `chat_next_` и корзины antiflood вычищаются при вставке, когда запись старше своего интервала (F3).
- polling: один `catch (const cbot::error&)` с исключением для 401/404; сгенерированные
  `tg::get_updates/set_webhook/delete_webhook` вместо локальных структур; `update_id` берётся из
  разобранного `tg::update`, отдельный парс только при ошибке (D5). `webhook_receiver` получает
  stop-token (F10, часть про остановку).
- `cbot.json`: разворачивание базовых классов; `qualified_name<T>()`.
- Модули: `cbot.bot.tools` делится на `cbot.jobs`, `cbot.filters`, `cbot.i18n`, `cbot.antiflood`;
  `cbot.app` (класс `bot`, `config`); зонтичный `cbot`.
- `cbot.testing` (публикуется из `lib/tests/tg_fake.cppm`): `fake_bot` — подать апдейт, получить
  отправленные запросы; на нём пишутся тесты самой фазы и тесты ботов пользователей.

## Часть 5. Ранее отложенное: анализ и вердикт

### 5.1 ORM-хелперы — **частично берём: только `db.insert`**

```cpp
co_await db.insert("users", user_row{.id = 1, .name = "Ann", .age = 30});
// → INSERT INTO users(id, name, age) VALUES(?, ?, ?)
```

- **За:** перебор полей и привязка параметров уже пишутся для `query<Row>` — `insert` стоит ~15
  строк сверху и убирает самый частый класс ошибок в ручном SQL (список столбцов разошёлся с
  числом `?`). Имя таблицы — явная строка, без угадывания по имени типа.
- **Не берём `create_table<T>()`, upsert/find по ключу, связи.** Причины: (1) схема уже описана
  миграциями (3.6) — таблица из struct дала бы второй источник правды, который молча расходится
  при первом же изменении struct; (2) нужны сведения, которых в struct нет (первичный ключ,
  индексы, ограничения) — это аннотации либо соглашения, т.е. начало настоящей ORM;
  (3) `UPDATE`/`WHERE` всё равно пишутся руками, и это нормально: SQL — и есть «сложные таблицы».
- Вернуться, если в реальных ботах появятся повторяющиеся `INSERT … ON CONFLICT` на одни и те же
  struct.

### 5.2 Пул соединений — **не берём; закладываем шов и делаем две дешёвые вещи**

Что на самом деле ограничивает одно соединение с мьютексом:

- **Пропускная способность — не проблема.** SQLite: запись и так одна на файл, пул помог бы
  только чтениям; локальный запрос — десятки микросекунд. PostgreSQL: ~0.2–1 мс на запрос в LAN,
  т.е. тысячи запросов в секунду при 3–6 запросах на апдейт; Telegram отдаёт боту ~30 сообщений/с
  на отправку. Упереться в соединение раньше, чем в лимиты Telegram, обычный бот не может.
- **Реальная проблема — блокировка «головой очереди» (F9):** обработчик внутри `db.tx` делает
  `co_await c.reply(...)` (сеть 50–300 мс, а с лимитером — секунды), и на это время встают KV и
  FSM **всех** чатов.

Вердикт:
1. Общий SQL-базис (4.3) строится вокруг `acquire()` → «аренда соединения» (сейчас пул размера 1).
   Тогда пул для PostgreSQL позже — параметр URL (`?pool=4`) без изменения API. Для SQLite пул не
   планируется вовсе.
2. Сейчас: предупреждение в лог, если транзакция держит соединение дольше 1 с, и строка в
   документации «не делайте сетевых вызовов внутри `tx`».
3. Сейчас: SQLite открывается с `PRAGMA journal_mode=WAL; synchronous=NORMAL; busy_timeout` —
   сегодня прагм нет (`sqlite.cpp:23-30`), каждая запись KV/FSM — отдельный fsync. Это даёт
   больше, чем дал бы пул.
4. Вернуться к пулу, когда появится бот на PostgreSQL с долгими транзакциями или замер покажет
   очередь на `acquire()`.

### 5.3 Персистентные jobs — **берём в урезанном виде: типизированные одноразовые задачи**

Сейчас `/remind` после перезапуска молча теряется — для напоминаний и отложенных рассылок это
ошибка корректности, а не удобства. Замыкание сохранить нельзя, поэтому сохраняемая задача —
это **struct с данными + обработчик, зарегистрированный по типу** (тот же приём, что у
типизированных кнопок):

```cpp
struct reminder { std::int64_t chat; std::string text; };

b.jobs.on<reminder>([](bot& b, reminder r) -> task<> {
  co_await b.api().send_message({.chat_id = r.chat, .text = "⏰ " + r.text});
});
// в обработчике:
auto id = co_await c.bot().jobs.after(10s, reminder{c.chat_id(), text});   // или .at(time_point, …)
co_await c.bot().jobs.cancel(id);
```

- Хранение — в KV под префиксом `job:` (`{type, payload, run_at}`), т.е. работает с любым
  storage; с `memory` задачи естественно не переживают перезапуск.
- При старте задачи загружаются; просроченные за время простоя выполняются сразу.
- Гарантия — «хотя бы один раз»: запись удаляется после успешного выполнения; падение между
  выполнением и удалением даст повтор. Обработчик, бросивший исключение, логируется, задача
  удаляется (без ретраев).
- Тип задачи без зарегистрированного обработчика при старте → предупреждение, запись остаётся.
- **Не берём:** персистентность `run_repeating`/`run_daily` (они объявляются кодом при каждом
  старте — сохранять нечего), ретраи, cron-выражения, часовые пояса. Замыкания
  (`run_once(delay, lambda)`) остаются как есть — в памяти, для мелочей внутри одного запуска.
- Цена: ~100 строк поверх существующих `jobs` и `database`.

## Часть 6. Порядок работ

Каждый шаг — тест первым, `ctest` зелёный, отдельный коммит; демо-бот переводится по ходу.

1. **Основа:** `event`, `spawn(callable)`, `all`, `mutex.scoped()`, `log::exception(exception_ptr)`;
   `cbot.json`: `enum_name/enum_from`, `qualified_name`, базовые классы, `json::serializable`
   (R1, R2, R4, R8); время компиляции (R3, R10, T2 — по итогам замера 1.7).
2. **Хранилище:** общий SQL-базис с `acquire()` + `sql_kv`, прагмы SQLite, TTL/`incr`, `database`
   (KV + типизированный SQL + `insert`), `open_storage(url)`, миграции, предупреждение о долгой
   транзакции (5.1, 5.2).
3. **Роутер:** вид апдейта через рефлексию (R6), единые фильтры, разбор команды один раз,
   только-новые-сообщения, приоритеты, адаптер сигнатур с концептами (T7, T13), аргументы команд,
   проброс ошибок через middleware, `c.set/get`, `include`, проверка коллизий, T8, T9.
4. **Контекст:** бросающие геттеры, `reply` с любым markup, `quote`, `copy_to`, медиа-хелперы,
   `reply_keyboard`, `parse_mode`.
5. **`bot` + `config` + модуль `cbot`:** перенос запуска из `main.cpp`, конфиг в библиотеку.
6. **Диалоги:** сессии, `ask`/`choose`, отмена/таймаут; FSM с кешем и одной записью.
7. **Задачи:** типизированные сохраняемые одноразовые jobs (5.3); `/remind` в демо переводится на них.
8. **Уборка:** polling, очистка map-ов, переименования, раздел `tools`, `cbot.testing`, удаление
   `prelude`, обновление демо-бота и `config.example.json`; шаблоны: T1 (`keyboard` без deducing
   this), T2 (генератор: deducing this вместо CRTP, R3), T3 (`tls_stream` — обычный класс), T5,
   T6, T10.

Критерии приёмки: пример из «Зачем» компилируется и работает как написано; `bot/src/main.cpp`
≤ 30 строк; `signup.cppm` ≤ 15 строк; `remind.cppm` без `from_chars`; `stats` на `db.incr`;
в `bot/` нет `config.cpp`; все существующие тесты (после адаптации) и новые — зелёные на
Windows и Linux.

## Оставлено разработчику

Точные имена внутренних типов; формат сообщений об ошибках; способ хранения правил; реализация
`all` (счётчик + `event`); тексты по умолчанию в `b.texts` (ru/en); разбиение на файлы.

## Решения (предложены исполнителем, подтверждены пользователем 2026-11-16)

1. **Обратной совместимости нет**: внешних пользователей у библиотеки пока нет, старый API
   (`prelude`, `c.kv()`, `c.sql()`, `when`, `on<K>`, optional-геттеры) удаляется, а не помечается
   устаревшим. Формат `config.json` меняется.
2. `ask`-диалоги — в памяти и не переживают перезапуск; персистентность — только через FSM.
3. Любая зарегистрированная команда прерывает `ask`-диалог.
4. Обработчики сообщений перестают срабатывать на отредактированные сообщения и посты каналов.
5. Приоритет «ask → состояние → команды → остальное» вместо чистого порядка регистрации.
6. Обработчик, вернувший строку, отправляет её ответом.
7. `chat_id()/user()/msg()` бросают вместо optional/nullptr.
8. `storage` — URL-строка; `memory` = SQLite `:memory:`, если SQLite в сборке.
9. Конфиг расширяется наследованием (нужна поддержка базовых классов в `cbot.json`).
10. Миграции — простой список строк без отката.
11. Вердикты части 5: `db.insert` — да, остальная ORM — нет; пул соединений — нет (только шов
    `acquire()`, прагмы SQLite и предупреждение о долгой транзакции); сохраняемые jobs — да, но
    только типизированные одноразовые, «хотя бы один раз», без ретраев.
12. Убрать deducing this из `keyboard` (T1) и шаблон из `tls_stream` (T3), хотя оба — «витрина»
    возможностей языка; deducing this переезжает в сгенерированные методы API (T2), где он
    заменяет CRTP по делу.
13. Enum для строковых полей Bot API не генерируются (R9).
14. Не входит: компактное (не-JSON) кодирование callback-данных — кандидат на следующую фазу.
