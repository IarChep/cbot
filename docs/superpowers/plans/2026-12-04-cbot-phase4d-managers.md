---
description: "Менеджеры `cbot.manager`: владельцы-шарды, очередь по ключу, SIEVE, ttl, preload, write-behind; `mgr_update` 257–277 нс при цели ~230 — не достигнуто, причины в «Журнале»; сделано 2026-12-05."
status: done
---

# Фаза 4d: менеджеры сущностей — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом. Журнал — раздел «Журнал» в конце файла.

**Goal:** `cbot::manager<T>` — типизированный кэш сущностей с шардом-владельцем, изменениями
«ходами» по одному на ключ, атомарным `update` (копия → запись → замена), склейкой загрузок и
политиками записи и вытеснения — поверх коллекций хранилища.

**Architecture:** новый модуль `cbot.manager` (`lib/src/manager/`): аннотации и проверки сущности
(`entity.cppm`), кэш SIEVE с закреплением (`sieve.cppm`), менеджер одного шарда и набор менеджеров
шарда (`manager.cppm/.cpp`). Хранение — коллекция `collections::open<K, T>(<имя сущности>)` (спека
хранилищ 5.1), поэтому роль, таблица, схема из типов и версии записей берутся готовыми. Менеджер —
шаблон над типом сущности без косвенных вызовов на пути `get`/`update`; набор менеджеров шарда
(реестр по типу) — единственное место со стиранием типа, не на горячем пути.

**Tech Stack:** C++26 (GCC 16.2.1, рефлексия P2996, аннотации P3394, контракты), модули, корутины
`cbot::task`/`storage::op<R>`, шарды `cbot.core` (`on_shard`, `shard_of`), коллекции `cbot.storage.collection`.

**Spec:** `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`, часть F (F.1–F.3) — с правками
спеки хранилищ `docs/superpowers/specs/2026-11-25-cbot-storage-plugins-design.md`, разделы 5.1
(хранение менеджера — коллекция), 7.2 (`ask()` внутри `update` — ошибка; асинхронный `update` — только
ввод-вывод без диалога; «сначала собрать ответы, потом одна короткая запись»), 7.3, 7.5. Где план
расходится со спекой — «Решения исполнителя» ниже (их проверяет пользователь).

## Для нового исполнителя (читать первым)

**Состояние на момент написания (2026-12-04):** ветка `feat/phase4`, HEAD `d4caa7d` (план хранилищ
`2026-11-25-cbot-storage-plugins.md` выполнен и принят: `lib` 92/92 в `openssl`, `-asan`, `-tsan`,
`-hardened`; бот 2/2). У пользователя `bot/cbot.db` в старом формате (нужен
`lib/tools/migrate_cbot_kv.sql`, без его слова не запускать).

**Первое действие:** найти первую задачу с неотмеченными шагами, прочитать её «Files» и код,
который она меняет. Перед задачей 1 — полный `lib` + `bot` + `ctest` (`openssl`) — база в «Журнал».

**Окружение:** как в `CLAUDE.md`: `-j12` для `openssl`, `-j8` для санитайзеров, сборки — на
`/mnt/pmb/cbot-build` (не смонтирован — попросить пользователя `sudo mount -o loop
/mnt/windows/nura/pmbootstrap.ext4 /mnt/pmb`); `lib/tools/build.sh <preset>` при сбое ninja после
правки интерфейса модуля; длинные сборки — в фоне; бенчи — `openssl-release`, сравнения только в
одном заходе с `uptime`. Временный Postgres — `lib/tools/probes/phase4c/README.md` (порт 54330).
Сеть к `raw.githubusercontent.com` и `learn.microsoft.com` отсюда закрыта: исходники — через
`https://api.github.com/repos/<org>/<repo>/contents/<path>` с `Accept: application/vnd.github.raw`.

**Подводные камни GCC 16** (`CLAUDE.md`): тела корутин нешаблонных функций — в `.cpp`; именованные
шаблоны-корутины в интерфейсе работают, лямбды-корутины в `.cppm` — нет; фигурные временные в
циклящихся корутинах — ICE (именованные переменные); `co_await` в операнде `&&`/`||`/`?:` аргумента
вызова или `co_return` — порядок нарушается (ждать в именованную переменную); сплайс как аргумент
шаблона — `typename[: :]` или `([: :])`; в `if constexpr (a && b<typename F::x>)` второй операнд
инстанцируется всегда — свойства через частичные специализации (как в `config_check.cppm`);
`-Wshadow` и `-Werror` в санитайзерных пресетах (имена вроде `list` в членах `shard_set`).
Файлы с CRLF — Edit-инструментом или в двоичном режиме (`lib/src/storage/database.cppm`,
`collection.cppm` и др.; `file <путь>`).

**Карта кода, на который ложится менеджер:**
- `lib/src/storage/collection.cppm` — `collection<K, T>`: `get(k) -> op<optional<T>>` (попадание в
  память — без кадра), `get_versioned(k) -> op<optional<versioned_value<T>>>`, `put(k, v) ->
  op<uint64_t>` (новая версия), `create(k, v) -> op<bool>`, `replace(k, v, expected) -> op<bool>`,
  `remove(k, expected = {}) -> op<bool>`, `scan() -> task<vector<pair<K, T>>>` (любой тип ключа);
  `collections::open<K, T>(name, defaults)`; строка-сущность раскладывается по колонкам
  (`row_type<T>`, `[[=cbot::key]]`, `[[=cbot::version]]` — `storage.cppm`, пространство `cbot`);
  `keys::hint(k)` — подсказка шарда (целое или первое целое составного ключа).
- `lib/src/storage/database.cppm` — `shard_storage` (`db(role)`, `role(role)`, `cols()`); фасад
  `database::query<R>(sql_text<...>, args...)`.
- `lib/src/core/shard.cppm` — `shard_of(key, n)` (`mix(key) % n`), `shard_id()`, `shard_count()`,
  `on_shard(n, f, args...)`: `f` **без захватов**, аргументы и результат `shard_transferable`;
  `shards::current()->send(n, fn)`.
- `lib/src/core/sync.cppm` — `async_mutex` (FIFO), `event`; `lib/src/core/scope.cppm` —
  `timeout(d, task) -> ... | timeout_error`, `when_all`; `lib/src/core/loop.cppm` — `yield()` (в конец
  очереди готовых), `offload`; `lib/src/core/task.cppm` — `detail::mark_transaction()`,
  `detail::inside_transaction()` (метка кадра, по которой `ask()` отказывает; задача 20 плана хранилищ).
- `lib/src/bot/context.cppm` — `services` (что видит контекст шарда), `bot_base`, `context::ask`
  (бросает `std::logic_error("ask() inside a transaction: ...")`).
- `lib/src/app/bot.cpp` — `shard_parts` (порядок владения на шарде; хранилище закрывается последним),
  `serve()` (закрытие при жёсткой остановке, `detail::unstoppable`), `serve_shard()`.
- `lib/src/modules/inject.cppm` — `shard_env`, `shard_set::resolve<P>()` (DI конструктора модуля);
  `lib/src/modules/scan.cppm` — сканирование провайдеров и `collection_impl` (образец для сущностей);
  `lib/src/modules/app.cppm` — `cbot::app::install()` (`hooks_.start/stop`).
- `lib/src/testing/fake_bot.cpp` (`shard_state`, `open_state`), `harness.cppm`.
- Бот: `bot/src/modules/signup.cppm/.cpp` (диалог `ask()` → после задачи 11 пишет профиль менеджером).

**Соглашения тестов:** как в прежних планах: `expect`, «N checks, M failed», RED → GREEN; новые цели —
`cbot_test(...)` в `lib/CMakeLists.txt` (`SHARDS` даёт `_n4`, `CHAOS` — `_chaos1..3`); тесты «не
компилируется» — `cbot_compile_fail(<имя> EXPECT <regex>)` (`tests/compile_fail/<имя>.cpp`).

**Когда остановиться и спросить пользователя:**
- замер задачи 1 опровергает решение исполнителя (например, межшардовый оптимистичный ход дороже
  ожидаемого в 10 раз или пачки не дают выигрыша — тогда задача 10 не делается, это не вопрос);
- решение противоречит «Решениям пользователя» спеки фазы 4 или спеки хранилищ;
- для выполнения нужна правка грани провайдера (концептов `records_space`/`sql_connection`).

## Проверенные факты (2026-12-04)

**Пробы на этой машине (GCC 16.2.1):**
- Структура-параметр шаблона со строковым полем, как в спеке F.3 (`manager<user, {.storage =
  "persistent", ...}>`), **не компилируется**: «"persistent" is not a valid template argument of type
  const char* because "persistent" is not a variable or function» — даже значение по умолчанию поля
  (`/tmp/p4d/nttp.cpp`). Отсюда решение исполнителя 1.
- `on_shard` статически запрещает захваты (`require_no_captures`: «the function must not capture
  anything; pass data as arguments»), а рефлексия GCC 16 не видит захватов лямбды (`CLAUDE.md`) —
  передать лямбду `update` на чужой шард с проверкой нельзя. Отсюда решение исполнителя 2.
- В `event_loop` нет точки «конец хода» (только `post`, `schedule`, `yield()` — в конец очереди
  готовых). Пачка «за один тик» строится так: первый промах создаёт пачку и запускает задачу,
  которая делает `co_await yield()` и затем грузит все накопленные ключи.

**Источники (перечитаны 2026-12-04, через API GitHub):**
- Orleans, планирование запросов (`dotnet/docs`, `docs/orleans/grains/request-scheduling.md`):
  активация однопоточна, по умолчанию запрос выполняется от начала до конца до следующего
  (non-reentrant); цена — живучесть: взаимные вызовы двух grain могут зависнуть («Case 2: The calls
  deadlock»); чередование — только явно (`[Reentrant]`, `[AlwaysInterleave]`, `[MayInterleave]`,
  `[ReadOnly]`). У нас ход держит только свой ключ, ход не вызывает чужих ходов изнутри (решение 3)
  — цикла нет.
- Orleans, хранение состояния (`docs/orleans/grains/grain-persistence/index.md`): состояние читается
  при активации, **пишется только явно** (`WriteStateAsync`); ошибка записи — исключение вызывающему;
  нарушение ETag — `InconsistentStateException`. У нас `update` = чтение + функция + запись в одном
  вызове; конфликт версии — `storage_error(conflict)` после 3 попыток (F.2).
- Dapr actors: ход — полное выполнение метода или таймера, блокировка на актор, а не глобальная;
  вызовы актора прерываются по таймауту, чтобы разорвать взаимоблокировку
  (https://docs.dapr.io/developing-applications/building-blocks/actors/actors-features-concepts/).
- DataLoader (`graphql/dataloader`, README, `src/index.js`): пачка — все `load` одного «кадра
  выполнения» (тик цикла; в Node — `process.nextTick` после разрешённого промиса); свой планировщик
  `batchScheduleFn`; кэш — на запрос (один экземпляр на запрос), функция пачки обязана вернуть
  значения в порядке ключей.
- singleflight (`golang/sync`, `singleflight/singleflight.go`): один вызов на ключ в полёте,
  дубликаты ждут и получают **тот же результат и ту же ошибку** (`shared`), паника переносится всем;
  после завершения ключ забывается (следующий вызов выполняется заново), `Forget` — раньше.
- SIEVE (NSDI'24, Zhang и др., «SIEVE is Simpler than LRU»; эталон — `1a1a11a/libCacheSim`,
  `libCacheSim/cache/eviction/Sieve.c`): очередь FIFO, новый объект — в голову с `visited = 0`;
  попадание — `visited = 1`, объект не двигается; вытеснение — стрелка от хвоста к голове (с места
  прошлой остановки, у головы — снова с хвоста): `visited == 1` → сбросить и шагнуть, иначе вытеснить
  и оставить стрелку на предыдущем. Закреплённый (pinned) объект стрелка **пропускает, не трогая
  бит**; бюджет обхода — `n + 1` шагов, чтобы полностью закреплённая очередь не зациклила.
- Ehcache 3 write-behind (https://www.ehcache.org/documentation/3.9/writers.html): «coalescing» — в
  хранилище уходит только последнее изменение ключа; повторов при ошибке записи библиотека не делает;
  запись идёт вне транзакции, отказ возможен всегда.

## Решения исполнителя (на проверку пользователю)

1. **Политики — аннотации на типе сущности, роль — из конфига.** Синтаксис F.3 невозможен (проба
   выше), а два `manager<user, A>`/`manager<user, B>` дали бы два несогласованных кэша одной
   сущности. Поэтому один менеджер на тип на шард:
   `struct [[=cbot::entity("users"), =cbot::cache(100'000), =cbot::ttl(1h), =cbot::write_behind(5s),
   =cbot::preload, =cbot::turn_timeout(10s)]] user {...}`; роль, таблица, TTL записи —
   `collections.users` в конфиге (спека хранилищ 5.2).
2. **`update` с чужого шарда — оптимистичный удалённый ход**: прочитать копию с версией у владельца
   (`on_shard`), выполнить функцию **на своём шарде** над копией, отправить результат владельцу; тот
   в своём ходе принимает его, только если версия не изменилась, иначе — повтор (до 3 попыток, затем
   `storage_error(conflict)`). Функция может захватывать что угодно и не трогает чужой поток; цена —
   при конфликте она выполняется ещё раз (как и при конфликте версии в F.2 — в документации:
   «без побочных эффектов внутри»).
3. **`turn_timeout` остаётся** (по умолчанию 30 с) только для асинхронного `update` без диалога;
   `ask()` внутри `update` — `std::logic_error` той же меткой кадра, что `db.tx` (текст ошибки
   «ask() inside a transaction or a manager's update: collect the answers first, then write»).
   По той же метке `update` не начинается внутри другого `update` (любого менеджера) или `db.tx` —
   `std::logic_error`: два хода, ждущие друг друга, — взаимоблокировка (как у non-reentrant Orleans);
   `get` внутри можно. Изменить две сущности — два `update` подряд, не вложенно.
4. **write-behind пишет каждую грязную сущность отдельно**, последнее значение ключа (coalescing),
   неудачная остаётся грязной до следующего интервала (`log::warn`); не «одной транзакцией», как в
   F.3: спека хранилищ 7.3 — откат только явный и своего куска. При остановке бота — финальный сброс
   (`detail::unstoppable`) до закрытия хранилища; на старте — предупреждение с окном потерь (7.5).
5. **Кэш по умолчанию — 10 000 сущностей на шард**; `cbot::cache(0)` — без кэша (каждый `get` читает
   хранилище, ходы и склейка загрузок остаются).
6. `update` отсутствующей сущности — `storage_error(not_found)`; `insert` — `bool` (`false`: уже
   есть); `remove` — `bool`. `ensure_table()` из F.3 не нужен: схема из типов (спека хранилищ 6)
   создаёт таблицу при открытии коллекции.
7. `query` и `for_each` читают **хранилище**, а не кэши (видят сущности всех шардов); при
   write-behind несброшенные изменения в них не видны (документировано).
8. `preload` — каждый шард сканирует коллекцию и оставляет свои ключи.
9. Пачки DataLoader — только для коллекций-таблиц SQL (один `SELECT … WHERE key IN (…)` на ход
   цикла), и только если замер задачи 1 даёт выигрыш (порог там); провайдеры записей и так
   выполняют одновременные `get` конвейером.
10. Шард-владелец: целый ключ — `shard_of(key, n)`; составной — по первому целому (как `keys::hint`);
    строковый — `shard_of(fnv1a64(key), n)`.

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски; коммиты с
  `Co-Authored-By`-строкой из системной подсказки; не пушить; субагентов не запускать.
- Нет стирания типов и виртуальных вызовов на пути `get`/`update`/`insert`/`remove` (реестр
  `manager_set` — только при получении менеджера).
- Попадание `get` в кэш — без кадра корутины и без ввода-вывода (`op<std::optional<T>>` готово).
- `get` возвращает копию; ссылка на рабочую копию живёт только внутри функции `update`; кэш наружу
  не выдаётся (F.2).
- Исключение в функции `update` или ошибка записи — кэш и хранилище не изменены (F.2); при
  `unknown_outcome` запись кэша сбрасывается (следующий `get` перечитает).
- Сущность — `shard_transferable` (проверка при компиляции), ровно одно поле `[[=cbot::key]]`.
- Санитайзеры — критерий приёмки: ASan, UBSan, LSan, TSan (N = 1 и 4), hardened — 0 отчётов.

## Review Focus

1. Функция `update` бросает после частичного изменения копии; запись в хранилище падает с
   `unknown_outcome` — кэш и база не расходятся молча (задача 4).
2. Бот останавливается во время асинхронного `update` и при грязных сущностях write-behind: ход
   откатан целиком, грязные сброшены до закрытия хранилища (задачи 5, 8).
3. Под давлением вытеснения сущность с открытым ходом, загрузкой или грязной записью не вытеснена
   (задачи 3, 8).
4. `update` одного ключа с четырёх шардов одновременно с местными `update` — итог точный, ни одного
   потерянного изменения (задача 7; стресс 10⁴ из «Порядка работ» спеки).
5. Загрузка, на которую склеились несколько `get`, падает — все получают ту же ошибку, ошибка не
   кэшируется, следующий `get` грузит заново (задача 5).

---

### Task 1: база и замеры

**Files:** Create `lib/bench/bench_manager.cpp`; Modify `lib/bench/CMakeLists.txt` (цель
`bench_manager`, как `bench_storage`).

- [x] **Шаг 1: база.** Полный `lib` + `bot` + `ctest` (`openssl`) — итог в «Журнал».
- [x] **Шаг 2: пачки.** `bench_manager --batch "<URL>" [n]`: таблица `cbot_b(id BIGINT PRIMARY KEY,
  v TEXT)` из 1000 строк; K ∈ {1, 8, 32} одновременных промахов: (а) K задач `db.one<std::string>("SELECT
  v FROM cbot_b WHERE id = ?", id)` через `when_all` на роли с `?pool=1`; (б) один
  `db.query<row>(dynamic_sql{"SELECT id, v FROM cbot_b WHERE id IN (?,...)"}, ...)`. Прогнать на
  `sqlite:/tmp/x.db` и Postgres (временный кластер, порт 54330), по 3 прогона, мкс на пачку.
  **Порог:** (б) быстрее (а) хотя бы в 3 раза при K = 8 на Postgres — задача 10 делается; иначе
  задача 10 отменяется (запись в «Журнал»).
- [x] **Шаг 3: межшардовые цены.** `bench_manager --shards`: N = 4, `on_shard` туда-обратно с
  `std::int64_t` и со структурой из двух `int` и `std::string` (16 байт) — нс на вызов, 3 прогона.
  Это база для задачи 7 (удалённый `get` — один `on_shard`, удалённый `update` — два).
- [x] **Шаг 4: ход.** `async_mutex` без конкуренции: `lock`+`unlock` в цикле корутины — нс на ход
  (база для цели «ход ≤ 2× этой цены» в задаче 12).
- [x] **Шаг 5.** Итоги и решения по порогам — «Журнал»; коммит `chore(bench): manager baselines`.

### Task 2: сущность — аннотации, проверки, политика

**Files:** Create `lib/src/manager/entity.cppm` (модуль `cbot.manager.entity`); Modify
`lib/CMakeLists.txt` (модуль в `cbot_lib`); Create `lib/tests/test_manager.cpp` (`cbot_test(test_manager
SHARDS CHAOS)`).

**Interfaces — Produces:**
```cpp
export namespace cbot {
struct entity_t { const char* name; };              consteval entity_t entity(std::string_view name);
struct cache_t { std::size_t entries; };           consteval cache_t cache(std::size_t entries);
struct ttl_t { std::int64_t ms; };                 consteval ttl_t ttl(std::chrono::milliseconds d);
struct write_behind_t { std::int64_t ms; };        consteval write_behind_t write_behind(std::chrono::milliseconds d);
struct preload_t {};                               inline constexpr preload_t preload{};
struct turn_timeout_t { std::int64_t ms; };        consteval turn_timeout_t turn_timeout(std::chrono::milliseconds d);

struct entity_policy {
  std::string_view name;                           // collection name: table cbot_<name>, prefix <name>:
  std::size_t cache = 10'000;                      // entries per shard; 0 = no cache
  std::chrono::milliseconds ttl{0};                // 0 = cached until evicted
  std::chrono::milliseconds write_behind{0};       // 0 = write-through
  bool preload = false;
  std::chrono::milliseconds turn_timeout{30'000};
  bool versioned = false;                          // has a [[=cbot::version]] field
};
template <class T> consteval std::string_view entity_error();   // "" = a valid entity
template <class T> concept entity_type = entity_error<T>().empty();
template <entity_type T> inline constexpr entity_policy policy_of = /* from T's annotations */;
template <entity_type T> using entity_key_t = /* type of the [[=cbot::key]] field */;
template <class K> std::size_t owner_shard(const K& key, std::size_t shards) noexcept;  // decision 10
}
```

- [x] **Шаг 1: RED** (`test_manager.cpp`, раздел «entity»): `static_assert(policy_of<user>.name ==
  "users" && policy_of<user>.cache == 10'000 && !policy_of<user>.versioned)`; сущность с
  `cbot::cache(5)`, `ttl(1h)`, `write_behind(2s)`, `preload`, `turn_timeout(10s)` и полем
  `[[=cbot::version]]` — все поля политики; `entity_error<no_annotation>()` содержит
  «[[=cbot::entity(\"name\")]]», `entity_error<two_keys>()` — «exactly one [[=cbot::key]]»,
  `entity_error<holds_view>()` — «shard_transferable», `entity_error<bad_name>()` — «[A-Za-z0-9_]»;
  `owner_shard(std::int64_t(7), 4) == shard_of(7, 4)`, `owner_shard(std::pair{-100LL, 5LL}, 4) ==
  shard_of(-100, 4)`, строка — стабильна между вызовами и равна `shard_of(fnv1a64("ann"), 4)`.
  (Тест «не компилируется» `manager_no_key` — в задаче 4, когда появится `manager`.)
- [x] **Шаг 2: GREEN.** `entity_error<T>` — `consteval`, как `rules_error` модулей: аннотация есть,
  имя `[A-Za-z0-9_]{1,48}`, `row_type<T>`-совместимость (агрегат из скаляров/опциональных/строк),
  ровно одно `[[=cbot::key]]`, `shard_transferable<T>`, `json::serializable<T>`. `fnv1a64` —
  `constexpr` в этом модуле. Коммит `feat(manager): entity annotations, checks and policy`.

### Task 3: кэш SIEVE с закреплением

**Files:** Create `lib/src/manager/sieve.cppm` (модуль `cbot.manager.sieve`, шаблон целиком в
интерфейсе, горячие члены `inline`); Test `test_manager.cpp` (раздел «sieve»).

**Interfaces — Produces:**
```cpp
export namespace cbot::detail {
template <class K, class V>
class sieve_cache {
 public:
  explicit sieve_cache(std::size_t capacity);          // > 0
  V* find(const K& k) noexcept;                        // sets visited
  V& insert(const K& k, V v);                          // evicts first if full; the new one is not visited
  bool erase(const K& k) noexcept;
  void pin(const K& k) noexcept;   void unpin(const K& k) noexcept;   // counted
  std::size_t size() const noexcept;
  std::function<void(const K&, V&)> on_evict;          // optional (tests, write-behind guard)
};
}
```

- [x] **Шаг 1: RED.** Ёмкость 3: вставить a, b, c; `find(a)`; вставить d — вытеснен **b** (стрелка с
  хвоста: a посещён → сброс, шаг; b не посещён — вытеснить); вставить e — вытеснен **c**; затем
  вытеснение идёт с места остановки стрелки (по эталону libCacheSim: после «e» очередь от головы
  `e, d, a`, стрелка у `d`). Закрепить d и e, вставить f — вытеснен a (стрелка: d и e закреплены —
  пропущены без сброса бита, у головы — снова с хвоста, a не посещён). Все закреплены — вставка всё
  равно проходит: никто не вытеснен, `size() == capacity + 1` (бюджет обхода `n + 1`), при следующей
  вставке после открепления размер возвращается к ёмкости — закреплённая сущность не теряется
  никогда. Менеджер с `cache(0)` кэш не создаёт (задача 8), поэтому `capacity == 0` здесь не нужна:
  конструктор с 0 — `contract_assert`.
- [x] **Шаг 2: GREEN.** Узлы — интрузивный двусвязный список в `std::unordered_map<K, node>` (адреса
  узлов стабильны); `visited` — `bool`, закрепление — счётчик. Коммит `feat(manager): SIEVE cache with pinning`.

### Task 4: менеджер шарда — get, insert, remove, синхронный update

**Files:** Create `lib/src/manager/manager.cppm` (модуль `cbot.manager`, `export import
cbot.manager.entity`), `lib/src/manager/manager.cpp` (нешаблонное: сообщения ошибок, метка хода);
Modify `lib/CMakeLists.txt` (модуль; `cbot_compile_fail(manager_no_key EXPECT "exactly one
\\[\\[=cbot::key\\]\\]")`); Create `lib/tests/compile_fail/manager_no_key.cpp` (`cbot::manager<no_key>`,
сущность без `[[=cbot::key]]`); Test `test_manager.cpp` (раздел «local»).

**Interfaces — Consumes:** задачи 2–3; `storage::shard_storage` (`cols()`, `db(role)`),
`collection<K, T>`. **Produces:**
```cpp
export namespace cbot {
template <entity_type T>
class manager {
 public:
  using key_type = entity_key_t<T>;
  explicit manager(storage::shard_storage& st);            // opens nothing
  task<void> open();                                       // the collection (schema, preload); once, shared
  op<std::optional<T>> get(const key_type& k);             // hit: ready copy, no frame
  task<bool> insert(T v);                                  // false: the key exists
  template <class F> task<void> update(const key_type& k, F f);  // F: void(T&) here; task<void>(T&) in task 5
  task<bool> remove(const key_type& k);
  std::size_t cached() const noexcept;                     // entries in this shard's cache (tests)
};
}
```
Внутренняя запись кэша: `{ T value; std::uint64_t db_version; std::uint64_t turn; bool dirty;
clock::time_point loaded; }` (`turn` — счётчик фиксаций в памяти: база задачи 7).

- [x] **Шаг 1: RED** (fake_bot не нужен: `shard_storage::open({{"default", "memory"}}, {})` и
  `manager<user> m(*st)` в `event_loop`; тот же блок — на `sqlite::memory:`):
  `get(1)` пусто; `insert(user{1, "Ann"})` → `true`, второй раз → `false`; `get(1)` → копия, изменение
  копии не видно следующему `get`; `get` второй раз — `await_ready()` (попадание без кадра);
  `update(1, [](user& u) { u.points += 5; })` → `get(1)->points == 5` и в коллекции то же
  (`st->cols().open<std::int64_t, user>("users")` → `get(1)`); `update` с функцией, которая меняет
  копию и бросает `std::runtime_error` — исключение у вызывающего, `get` и коллекция не изменились
  (Review Focus 1); `update(99, ...)` → `storage_error` с классом `not_found`; `remove(1)` → `true`,
  затем `false`, `get` пусто. Сущность с `[[=cbot::version]]`: запись мимо менеджера в коллекцию
  (`replace` с новой версией) между `get` и `update` — `update` перечитывает и применяет функцию к
  свежему значению (функция вызвана дважды); три записи мимо подряд на каждой попытке (функция
  сама пишет в коллекцию) — `storage_error(conflict)`, кэш = последнее значение базы. Отказ записи
  `unknown_outcome` (провайдер-обёртка в тесте, `collection_impl`, бросающий его из `put`) — ошибка у
  вызывающего, запись кэша сброшена, следующий `get` читает хранилище (Review Focus 1).
  `manager_no_key` — не компилируется с текстом из задачи 2.
- [x] **Шаг 2: GREEN.** Ход ключа — FIFO-очередь на ключ (`std::unordered_map<key_type, turn>` с
  `async_mutex`-подобной очередью; запись удаляется, когда очередь пуста). `update`: занять ход →
  закрепить запись кэша → загрузить (кэш или `get_versioned`) → копия → `f(копия)` → запись:
  `versioned` ? `replace(k, копия, db_version)` (до 3 попыток с перечитыванием) : `put` → замена
  в кэше, `turn += 1` → открепить, отдать ход. Ошибки — `storage_error` с классом. Без версии —
  `put` (последний пишущий выигрывает, F.2). Коммит `feat(manager): per-shard manager — get, insert,
  update, remove, write-through`.

### Task 5: асинхронный update, turn_timeout, ask(), склейка загрузок

**Files:** Modify `lib/src/manager/manager.cppm/.cpp`, `lib/src/bot/context.cppm` (текст ошибки
`ask()`), `lib/tests/test_dialog.cpp` (текст); Test `test_manager.cpp` (раздел «turns»).

**Interfaces — Produces:** `update(k, F)` принимает и `F: task<void>(T&)`; исключения
`timeout_error` (из `cbot.core`) по `turn_timeout`; `std::logic_error` — `ask()` внутри `update`,
`update` внутри `update` или `db.tx` (решение исполнителя 3).

- [x] **Шаг 1: RED.** Асинхронная функция (`co_await sleep(20ms)` внутри) — `get` того же ключа во
  время хода не ждёт и видит **прошлое** зафиксированное значение (F.2); два `update` одного ключа
  подряд из двух задач — второй начинается после первого (порядок FIFO: журнал вызовов `[1, 2]`), два
  ключа — параллельно (общее время < суммы). `turn_timeout(50ms)` на сущности и функция `sleep(1s)` —
  `timeout_error`, кэш и база не изменены, следующий `update` того же ключа проходит. `ask()` внутри
  функции через `fake_bot` (команда → `update(..., [&](user& u) -> task<> { (void)co_await c.ask("?"); })`)
  — `std::logic_error`, текст содержит «manager's update», вопрос не отправлен. Внутри `update(1, …)` —
  `update(2, …)` (того же или другого менеджера) и `update` внутри `db.tx` → `std::logic_error`
  («a manager's update cannot start inside another update or a transaction»); `get(2)` внутри — можно. Склейка: 10 одновременных `get(7)` при промахе
  на провайдере-обёртке со счётчиком чтений — одно чтение, 10 одинаковых ответов; провайдер бросает
  на этом чтении — все 10 получают `storage_error`, счётчик ошибок не закэширован: следующий `get(7)`
  читает снова (Review Focus 5). Остановка (`scope` просит стоп) во время асинхронной функции — ход
  откатан, кэш и база не изменены, ход отдан (Review Focus 2).
- [x] **Шаг 2: GREEN.** `update` первым делом проверяет `co_await detail::inside_transaction()` (→
  `std::logic_error`), затем помечает свой кадр `detail::mark_transaction()`; текст ошибки `ask()` в
  `context.cppm` — «ask() inside a transaction or a manager's update: collect the answers first, then
  write» (обновить ожидание в `test_dialog.cpp`). `timeout(policy.turn_timeout, f(copy))` — только
  для асинхронной функции. Загрузка — одна задача на ключ (`std::unordered_map<key_type,
  std::shared_ptr<load_state>>` + `event`), результат или исключение — всем ждущим, запись удаляется
  по завершении. Коммит `feat(manager): async turns, turn timeout, no ask() inside, single-flight loads`.

### Task 6: набор менеджеров шарда, контекст, DI, жизненный цикл

**Files:** Modify `lib/src/manager/manager.cppm/.cpp` (`manager_set`), `lib/src/bot/context.cppm`
(`services::managers`, `context::manager<T>()`, `bot_base::manager<T>()`), `lib/src/app/bot.cpp`
(`shard_parts`: менеджеры после `data`, закрытие до хранилища), `lib/src/modules/inject.cppm`
(`shard_env::managers`, `resolve<manager<E>&>`), `lib/src/modules/scan.cppm` (`scan_entities`),
`lib/src/modules/app.cppm` (открыть найденные сущности в `hooks_.start` до модулей),
`lib/src/testing/fake_bot.cpp`, `harness.cppm`, `lib/src/cbot.cppm` (`export import cbot.manager`);
Test `test_manager.cpp` (раздел «wiring»), `test_modules.cpp`.

**Interfaces — Produces:**
```cpp
export namespace cbot {
class manager_set {                                     // one shard's managers
 public:
  explicit manager_set(storage::shard_storage& st);
  template <entity_type T> manager<T>& get();           // made on first use, opened lazily
  task<void> close();                                   // every manager: final flush (task 8), no new turns
  static manager_set* current() noexcept;               // the calling shard's (remote calls, task 7)
};
// context: template <entity_type T> cbot::manager<T>& manager();  bot_base: the same, calling shard
// modules: a constructor parameter cbot::manager<T>& gets this shard's
}
```

- [x] **Шаг 1: RED.** `fake_bot`: команда `/pts` → `co_await c.manager<user>().update(c.user().id, …)` и
  ответ из `get` — работает при N = 1 и 4 (`_n4`); `harness<^^mods>` с модулем, чей конструктор
  принимает `cbot::manager<user>&` — тот же объект, что `c.manager<user>()` на этом шарде; сущность,
  найденная сканированием `cbot::app<^^mods>`, открыта до первого обновления (таблица `cbot_users`
  есть в `sqlite:` файле сразу после старта шарда — проверка через `fake_bot` с `storage =
  "sqlite:<tmp>"` и `harness`); сущность с ошибкой схемы (поле сменило тип) — ошибка старта (как у
  коллекций). Порядок закрытия: `manager_set::close()` вызывается после `hooks_.stop` модулей и до
  разрушения хранилища (журнал вызовов в тесте `harness`).
- [x] **Шаг 2: GREEN.** Реестр — `std::unordered_map<std::type_index, std::unique_ptr<detail::
  manager_base>>` (`virtual task<void> close()`); `current()` — `thread_local`, ставится в
  конструкторе и снимается в деструкторе (как `dispatcher::current`). Коммит `feat(manager): per-shard
  manager set, c.manager<T>(), DI, open at start, close before storage`.

### Task 7: межшардовые вызовы и стресс

**Files:** Modify `lib/src/manager/manager.cppm/.cpp`; Test `test_manager.cpp` (раздел «shards»,
`SHARDS`).

**Interfaces — Produces:** те же методы `manager<T>`; если `owner_shard(k, shard_count()) !=
shard_id()`: `get`/`insert`/`remove` — один `on_shard` к функциям-статическим членам (без захватов),
которые находят `manager_set::current()->get<T>()` на шарде владельца; `update` — решение
исполнителя 2: `on_shard` «прочитать» → `std::optional<std::pair<T, std::uint64_t>>` (значение и
`turn`) → функция на своём шарде → `on_shard` «зафиксировать, если `turn` прежний» → `bool`; до 3
попыток, затем `storage_error(conflict)`.

- [x] **Шаг 1: RED.** N = 4 (`fake_bot{.threads = 4}`, `on_each_shard`): с каждого шарда `get`,
  `insert`, `remove` чужого ключа — результат как локальный, кэш живёт только у владельца (`cached()`
  на остальных — 0). **Стресс (Review Focus 4, критерий 4d):** 10⁴ `update(1, [](user& u) {
  ++u.points; })` — по 2500 с каждого из 4 шардов разом (для одного из них ключ свой, для трёх — чужой) —
  `get(1)->points == 10000` и в коллекции то же; функция, бросающая на каждом 100-м вызове, —
  ровно столько же провалов у вызывающих, сколько бросков, итог = 10⁴ − броски, база = кэш. Удалённая
  функция захватывает ссылку на локальную переменную вызывающего — работает (выполнена на его
  шарде: `shard_id()` внутри функции = шард вызывающего). `turn` при конфликте: удалённый `update`
  при 1000 местных `update` того же ключа одновременно — либо проходит, либо `storage_error(conflict)`
  после 3 попыток, итог = число успешных.
- [x] **Шаг 2: GREEN.** Коммит `feat(manager): owner shards — remote get/insert/remove, optimistic
  remote update`.

### Task 8: политики — вытеснение, ttl, preload, write-behind

**Files:** Modify `lib/src/manager/manager.cppm/.cpp`, `lib/src/app/bot.cpp` (предупреждение
write-behind на старте); Test `test_manager.cpp` (раздел «policies»).

- [x] **Шаг 1: RED.** `cache(3)`: после `get` 5 разных ключей `cached() == 3`; ключ с открытым
  асинхронным ходом и ключ в загрузке не вытеснены при 10 новых `get` (Review Focus 3); `cache(0)` —
  `cached() == 0` всегда, `update` работает. `ttl(50ms)`: запись мимо менеджера, `get` до TTL — старое,
  после `sleep(60ms)` — новое. `preload` на `sqlite:` с 10 строками — после `open()` `cached()` на
  каждом шарде = число его ключей, `get` без чтения хранилища (провайдер-счётчик). `write_behind(50ms)`:
  `update` завершается без записи (коллекция видит старое), через 60 мс — новое; три `update` одного
  ключа за интервал — одна запись (последнее значение); грязная сущность не вытесняется при
  `cache(1)`; запись падает — остаётся грязной, следующий интервал пишет; `manager_set::close()` пишет
  всё грязное, даже если шард останавливают (`detail::unstoppable`; Review Focus 2); на старте
  `cbot::bot` — `log::warn` «manager 'users': write_behind 5s — a crash loses up to 5s of changes».
- [x] **Шаг 2: GREEN.** Закрепление в SIEVE: ход, загрузка, грязная запись. Цикл сброса — задача в
  `scope` менеджера (`every(interval)`), закрытие — `request_stop` + финальный `flush()`. Коммит
  `feat(manager): eviction with pins, ttl, preload, write-behind`.

### Task 9: query и for_each

**Files:** Modify `lib/src/manager/manager.cppm`, `lib/src/storage/collection.cppm` (`collections::
role_of(name) -> std::string` — роль коллекции из настроек); Test `test_manager.cpp` (раздел «read»).

**Interfaces — Produces:**
```cpp
template <class... A>
task<std::vector<T>> query(storage::sql_text<std::type_identity_t<A>...> sql, const A&... args);   // the role's SQL
template <class F> task<void> for_each(F f);   // F: void(const T&) | task<void>(const T&); every entity in storage
```

- [x] **Шаг 1: RED.** На `sqlite:`: 5 сущностей, `query("SELECT * FROM cbot_users WHERE points > ?
  ORDER BY points", 2)` — по порядку, поле `[[=cbot::version]]` заполнено; ошибка числа `?` — не
  компилируется (тот же `sql_text`); роль `memory` — `storage_error(unsupported)`. `for_each` при N = 4
  видит сущности всех шардов ровно по разу; при `write_behind` несброшенное изменение не видно
  (документированное поведение).
- [x] **Шаг 2: GREEN.** Коммит `feat(manager): query and for_each read the storage`.

### Task 10: пачки загрузок (только если задача 1 дала порог)

**Files:** Modify `lib/src/storage/collection.cppm` (`get_many`), `lib/src/storage/sql_records.cppm`
(`sql_table::get_many`), `lib/src/manager/manager.cppm`; Test `test_collection.cpp`, `test_manager.cpp`.

**Interfaces — Produces:** `collection<K, T>::get_many(std::span<const K> keys) ->
task<std::vector<std::optional<versioned_value<T>>>>` (в порядке ключей; таблица SQL — `SELECT … WHERE
key IN (?, …)` кусками по 256, записи — одновременные `get`).

- [x] **Шаг 1: RED.** `get_many` на sqlite и memory — значения в порядке ключей, дыры пустые; 300
  ключей — два куска. Менеджер: 32 промаха в одном ходе цикла на `sqlite:` — одно чтение `get_many`
  (провайдер-счётчик операторов), каждый получает своё; ошибка пачки — у всех 32 (как склейка).
- [x] **Шаг 2: GREEN** (пачка: первый промах хода создаёт её и задачу `yield()` → `get_many`; промахи
  того же хода добавляют ключи). Коммит `feat(manager): batched loads per loop turn`.

### Task 11: демо-бот и документ

**Files:** Create `docs/managers.md` (по-английски, как `docs/storage-providers.md`); Modify
`bot/src/modules/signup.cppm/.cpp` (сущность `demo::profile`, запись после обоих ответов, команда
`/profile`), `bot/config.example.json` (`collections.profiles` — пример), `CLAUDE.md`.

- [x] **Шаг 1.** `docs/managers.md`: модель (владелец, ходы, копии), гарантии (атомарность, порядок,
  `get` не ждёт), функция `update` может выполниться больше одного раза — без побочных эффектов
  внутри, `ask()` — до `update` («collect the answers first, then write»: пример из `signup`),
  политики и окно потерь write-behind, `query`/`for_each` читают хранилище, межшардовые вызовы.
  Демо: `signup` собирает имя и возраст, затем одна запись `insert`/`update` профиля; `/profile`
  показывает его. Бот собран, его `ctest` зелёный; офлайн-проверка `unshare -rn
  bot/build/openssl/cbot bot/config.example.json` (с `CBOT_TOKEN=1:x`, из временного каталога) доходит
  до сети. Коммит `feat(bot): profiles through a manager; docs/managers.md`.

### Task 12: бенч и приёмка

**Files:** Modify `lib/bench/bench_manager.cpp` (строки менеджера); спека фазы 4 («Порядок работ»,
4d), `CLAUDE.md`, память.

- [x] **Шаг 1: бенч** (`openssl-release`, 3 прогона в одном заходе, `uptime`): `mgr_get_hit` (память,
  локальный ключ, сущность из двух `int` и короткой строки), `mgr_update` (память, write-through),
  `mgr_update_behind`, `mgr_get_remote` (N = 4), `mgr_update_remote`. Цели: `mgr_get_hit` ≤
  `mem_any` (21 нс) + цена копии сущности + 10 нс; `mgr_update` ≤ ход (задача 1) + `put` памяти + 50 нс;
  удалённые — не дороже 1 и 2 `on_shard` (задача 1) + 20 %. Не достигнуто — причина в «Журнал»
  (как в плане хранилищ), бенч не подгонять.
- [x] **Шаг 2: приёмка H.6.** `openssl`, `openssl-asan`, `openssl-tsan` (с `_n4`), `openssl-hardened`:
  все тесты, 0 отчётов; бот собран, `ctest` зелёный. Спека фазы 4: строка 4d — «сделано», ссылка на
  план; `CLAUDE.md` и память — «4d done, next 4e (сервисы)». Коммит `chore(manager): acceptance`.

## Журнал

- 2026-12-04. План написан от кода на `d4caa7d` (после приёмки плана хранилищ). Пробы и источники —
  в «Проверенных фактах»; решения исполнителя 1–10 — на проверку пользователю.
- 2026-12-04. Пользователь: «в целом можешь выполнять без субагентов» — план и решения исполнителя
  1–10 приняты.
- Задача 1 (2026-12-04, load 0,9–1,4). База — приёмка плана хранилищ на `d4caa7d` (код с тех пор не
  менялся): `lib` 92/92 во всех пресетах, бот 2/2. `bench_manager` (`openssl-release`), по 3 прогона:
  ход (`async_mutex` lock + unlock без конкуренции) — 4,2–4,3 нс; `on_shard` туда-обратно при 4 шардах
  — `int64` 1,8–2,0 мкс, сущность (2×`int` + строка) 1,9–2,0 мкс (межпоточное пробуждение, не
  копирование). Пачки (роль `?pool=1`, 200 пачек; мкс на пачку): SQLite файл — K=1: 13–20 против 13–22
  (×1,0), K=8: 105–137 против 21–23 (×4,9–6,1), K=32: 411–459 против 32–34 (×12–14); Postgres (порт
  54330) — K=1: 56–59 против 54–58 (×1,0), K=8: 436–524 против 72–74 (×6,1–7,3), K=32: 1753–1783 против
  98–106 (×16,8–17,9). Порог задачи 1 (×3 при K=8 на Postgres) пройден — задача 10 делается. Цели
  задачи 12 от этих чисел: удалённый `get` ≲ 2,4 мкс (1 `on_shard` + 20 %), удалённый `update` ≲ 4,8 мкс.
- Задача 2 (2026-12-04). `cbot.manager.entity` реэкспортирует `cbot.storage` (пользователю сущности
  нужны `cbot::key`/`cbot::version`). Ruling: текст ошибки `shard_transferable` — общий («owning fields:
  no views, pointers or references»), без имени поля: `detail::shard_offender` не экспортируется из
  модуля ядра, расширять его API ради текста не стал. Ruling: сущность — агрегат, сериализуемый в JSON
  (не обязательно `row_type`): в SQL-роли не-строковая сущность хранится записью JSON (как коллекция),
  `query` (задача 9) требует `sql_row<T>` отдельно. `test_manager` — все `static_assert` + 4 проверки.
- Задача 3 (2026-12-04). `sieve_cache` — как эталон libCacheSim (стрелка с места остановки, у головы —
  снова с хвоста; закреплённые пропускаются без сброса бита, бюджет — `n + 1` шагов по закреплённым).
  Ruling: в отличие от эталона, при исчерпании бюджета закреплённый **не** вытесняется — кэш растёт сверх
  ёмкости и возвращается к ней на следующих вставках (`insert` вытесняет, пока `size() >= capacity` и
  есть незакреплённые); плюс `peek` (без отметки посещения) и `for_each` для менеджера. 14 проверок.
- Задача 4 (2026-12-04). `cbot.manager`: `manager<T>` (проверка сущности — `static_assert` с текстом
  `entity_error`, поэтому `manager_no_key` печатает «needs exactly one [[=cbot::key]] field»). Ход ключа
  — `turn_hold` (место в очереди; уходит и при остановке ожидающего: кадр разрушается, деструктор
  снимает счётчик), `async_mutex` на ключ, запись очереди удаляется без ждущих. Ruling: сущность без
  `[[=cbot::version]]` грузится `get` (не `get_versioned`): версия ей не нужна, а `collection_impl` версий
  не умеет. Ruling: после `replace` версия записи неизвестна (грань возвращает только `bool`; менять
  концепт провайдера — вопрос пользователю), поэтому следующий `update` версионной сущности сначала
  перечитывает её версию: два обращения к хранилищу на `update` вместо одного. Найдено при написании:
  загрузка, вернувшаяся после чужой фиксации, затёрла бы свежее значение кэша устаревшим — `load`
  проверяет кэш и после чтения. Ruling: тест «три конфликта подряд → conflict» — в задаче 5 (нужна
  асинхронная функция, пишущая в коллекцию на каждой попытке). `test_manager` 36 (memory и
  `sqlite::memory:`, `_chaos1..3` тоже), `manager_no_key` — compile_fail.
- Задача 5 (2026-12-04). Ruling: после того как функция отработала, запись и замена в кэше идут как
  неостанавливаемая фиксация (`detail::unstoppable`): стоп посреди функции откатывает ход (ничего не
  записано), стоп во время записи её не обрывает — иначе исход записи был бы неизвестен, а кэш и база
  разошлись. Склейка загрузок — `load_state` на ключ (`event`, ошибка, «нет записи»); читатель уходит из
  таблицы и будит ждущих в деструкторе (`load_hold`), поэтому остановленный читатель не оставляет их
  висеть: ждущий, увидев незаконченное чтение, читает сам. Найдено: GCC 16 падает (ICE в
  `get_callee_fndecl`) на `for (x : co_await when_all(...))` и немедленно вызванных лямбдах-корутинах в
  цикле корутины — в тестах именованные функции и переменная. Тест FIFO под `_chaos` задаёт порядок
  прихода паузами (порядок запуска порождённых задач перемешивается). `test_manager` 46 (и `_chaos1..3`,
  `_n4`), `test_dialog` 61 (текст ошибки `ask()` теперь «…or a manager's update…»).
- Задача 6 (2026-12-04). `manager_set` (`thread_local` «текущий» — в `manager.cpp`), `services::managers`,
  `context::manager<T>()`, `bot_base::manager<T>()` (по шардам, как `data()`), `shard_env::managers` и
  параметр `cbot::manager<E>&` в конструкторе модуля; `cbot.bot.context` реэкспортирует `cbot.manager`.
  Открытие найденных сущностей — `modules::entity_openers<Roots...>(managers)`: **шаги** для
  `run_steps`, а не корутина-шаблон в интерфейсе (`inject.cppm` предупреждает: GCC 16 не читает
  интерфейс с телами корутин, которые используют шаблоны других модулей); `cbot::app` и `harness`
  открывают сущности до модулей. Закрытие `manager_set::close()` — после `hooks_.stop` модулей, до
  разрушения хранилища (и в пути жёсткой остановки, `unstoppable`); `fake_bot` — после диспетчера и
  заданий. Нарушение порядка TDD: код задачи написан раньше тестов — компенсировано мутацией (без
  `entity_openers` в `harness` тест открытия падает на «нет таблицы»). Проверка «close до хранилища»
  наблюдаема только с write-behind — в задаче 8. `test_manager` 47, `test_modules` 72 (N = 1 и 4),
  полный `lib` 98/98 (новые цели: `test_manager` с `_n4`, `_chaos1..3`, `manager_no_key`), бот 2/2.
- Задача 7 (2026-12-04). **Ruling (меняет решение исполнителя 2):** удалённый `update` не оптимистичный
  с 3 повторами, а **аренда хода у владельца**: владелец занимает ход ключа в своей очереди FIFO
  (`owner_begin`), отдаёт копию и номер аренды; функция выполняется на шарде вызывающего (захваты по-
  прежнему можно); фиксация — по номеру аренды (`owner_commit`), ход отдаётся. Причина: при 10⁴
  одновременных `update` одного ключа с 4 шардов почти каждая оптимистичная попытка конфликтовала бы с
  местными фиксациями — 3 повторов не хватило бы, и критерий спеки «точный итог» не выполнялся; кроме
  того, F.2 требует FIFO на ключ. Цена: ход владельца занят на время межшардового обмена (2 `on_shard`
  ≈ 4 мкс) и функции. Аренда кончается: фиксацией; сообщением от вызывающего, если функция бросила
  или его остановили (`lease_release` → `shards::send` → `owner_abort`); по таймеру `turn_timeout + 1 с`,
  если не пришло ни то ни другое; при `close()` — всеми арендами (их фиксация получит `timeout_error`).
  Фиксацию в полёте не обрывают ни таймер, ни поздняя отмена (`committing`). Конфликт версии при записи
  (запись мимо менеджера) — `conflicted`, вызывающий начинает заново (до 3 раз, F.2). `manager_set`
  объявлен до `manager` (функции владельца находят свой менеджер через `manager_set::current()`).
  Под ASan первый прогон упал переполнением стека: 2500 `update` на роли `memory` идут без единой
  настоящей приостановки, а без хвостовых вызовов (санитайзеры) цепочка ожиданий растёт на стеке
  (`CLAUDE.md`); в тесте — `yield()` каждые 100 изменений (как `CBOT_TEST_DEEP` в `test_async`).
  Тестовый `contains` — посимвольно: `string_view::find` по строке `define_static_string` под UBSan не
  константное выражение. Тест подсчёта кэша получил барьер (удаление с соседнего шарда успевало к
  владельцу раньше подсчёта). Мутации: без отмены аренды тест остановленного удалённого `update` ждёт
  таймера (с `turn_timeout(50ms)` — 1030 мс: путь таймера работает). `test_manager` 52: стресс 10⁴ с 4
  шардов — итог и хранилище точные, броски каждой 100-й функции — ровно столько же провалов; N = 1/4,
  `_chaos1..3`; ASan и TSan (N = 1 и 4) — 0 отчётов.
- Задача 8 (2026-12-05). Прошлая сессия оборвалась на лимите посреди задачи (код не собирался: перечислитель
  `expired` из `commit_result` задачи 7 совпал с новым методом `expired()` — переименован в `lease_gone`).
  **Ruling:** `write_behind` вместе с полем `[[=cbot::version]]` — ошибка компиляции сущности: конфликт
  версии, найденный при сбросе, уже нельзя решить повтором функции `update` (вызывающий ушёл); тестовая
  `ents::tuned` потеряла поле версии. **Ruling:** сброс держит ход ключа на время записи: иначе `remove`
  (пишет сразу, ход берёт) проходит между копией и `put`, и запоздавший `put` возвращает сущность в базу —
  тест с медленным `put` это ловил (RED). Периодический сброс пропускает ключ с занятым ходом до
  следующего интервала (не ждёт асинхронный `update` до `turn_timeout`), финальный в `close()` ждёт. В
  Hazelcast удаление при write-behind само стоит в очереди (`WriteBehindStore::remove` →
  `newDeletedEntry`), у нас удаление write-through — поэтому ход. **Ruling:** неудачная запись остаётся
  грязной до следующего интервала (`log::warn`), без пауз и счётчика повторов (Hazelcast
  `DefaultWriteBehindProcessor`: 3 попытки через 1 с, затем снова в начало очереди — бесконечно);
  оставшееся грязным после финального сброса — `log::error` с числом потерянных изменений. Грязная запись
  закреплена в SIEVE, и при недоступном хранилище кэш растёт сверх ёмкости (Hazelcast вытесняет такие в
  «staging area» и ограничивает очередь `hazelcast.map.write.behind.queue.capacity`) — потолок, принят.
  **Ruling:** предупреждение об окне потерь печатает `open()` менеджера на шарде 0, а не `bot.cpp`
  (сущности открываются на старте `entity_openers`, так что момент тот же, и `fake_bot`/`harness` его
  тоже видят). Закреплённая запись (ход, аренда, грязная) не истекает по `ttl` (у Caffeine вес 0
  спасает только от вытеснения по размеру, не от истечения — у нас запись держит незаписанное или
  открытый ход, перечитывать её нельзя). `cache(0)`: запись живёт, пока закреплена (`settle` после
  хода, загрузки, аренды). Найдено при тесте `preload`: `collection::scan()` строковой сущности с
  **целым** ключом в SQL падал `bad_variant_access` (`sql_table::scan` брал ключ как строку, а условие
  префикса строилось по `INTEGER`-колонке — в SQLite случайно истинно, в Postgres `starts_with(bigint,
  text)` — ошибка): для целого ключа `scan` без условия префикса, ключ — десятичный текст
  (`scan(prefix)` для целого ключа и так не компилируется); тест в `test_collection`. Найдено чтением:
  `refresh` после чтения разыменовывал запись, которую могли вытеснить (аренда `begin_remote` закрепляет
  после `refresh`), — теперь вставляет её заново. Мутации: без закрепления грязной записи — 2 провала
  (`cache(1)` вытесняет, `close()` теряет запись). `test_manager` 64, `test_collection` 25.
- Задача 9 (2026-12-05). `manager::query` — `db(<роль коллекции>).query<T>` с тем же `sql_text` (число `?`
  при компиляции, `compile_fail/manager_query_count`); сущность — `row_type` (`static_assert`); роль, где
  сущность не SQL-таблица (`records_over_sql() == false`: `memory`, провайдеры записей), —
  `storage_error(unsupported)` с именем роли и схемы, а не «no such table». `collections::role_of(name)` —
  роль из `collections.<имя>.role`, иначе `default`. **Ruling:** `rows::row_to` читает поле
  `[[=cbot::version]]` из колонки `version` (так её называет таблица коллекции, `build_table_statements`),
  а не по имени поля — иначе `query` сущности с полем `rev` оставлял бы его нулём; для поля с именем
  `version` ничего не меняется. `for_each` — `scan()` коллекции целиком, затем функция на своём шарде
  (`ponytail:` один вектор — постранично, если коллекции перерастут память). Найдено тестом: `collection::
  scan()` строковой сущности с целым ключом отдавал сущности с `id == 0` — `row_map::from` получал ключ
  текстом, а поле ключа присваивается, только если тип совместим (молча пропускалось); теперь ключ
  раскодируется один раз и идёт в `from` типизированным; проверка `id` добавлена в `test_collection`.
  Сначала заподозрил структурную привязку в цикле корутины — замер (цикл без неё) гипотезу опроверг.
  `test_manager` 70 (`for_each` с 4 шардов на одном sqlite-файле — каждая сущность ровно раз;
  несброшенное `write_behind` не видно), `test_collection` 25.
- Задача 10 (2026-12-05). `collection::get_many(span<const K>)` → значения с версиями в порядке ключей,
  отсутствующий ключ — пустой; таблица SQL — `SELECT … WHERE <live> AND key IN (?, …)` кусками по 256
  (полный кусок — подготовленный оператор `id + 8`, хвост — без кэша, `id 0`: свободные слоты из 16 на
  таблицу), ключ, спрошенный дважды, заполняет оба места; записи — одновременные `get` через `when_all`;
  `collection_impl` — по очереди, версия 0. `reads_in_batches()` — только у SQL-таблиц (решение
  исполнителя 9: провайдеры записей и так конвейерят одновременные `get`). Менеджер: первый промах хода
  открывает пачку и запускает в `scope` менеджера задачу `yield()` → `get_many`; промахи того же хода
  добавляют ключи; склейка загрузок одного ключа остаётся (ключ попадает в пачку один раз). Пачку, чью
  задачу остановили при `close()`, деструктор `batch_end` завершает ошибкой `unavailable` и будит
  ждущих (как `load_hold`). Тест — провайдер-обёртка над sqlite, считающая `SELECT` по `cbot_bat`
  (`register_provider<counting_sqlite>("csqlite")`): 33 промаха одного хода — 1 пачка, 0 одиночных чтений;
  `DROP TABLE` — все 32 вызывающих получают ошибку. Нарушение порядка TDD: `get_many` коллекции написан
  раньше теста — компенсировано мутацией батчинга менеджера (без него — 0 пачек, 33 одиночных чтения).
  `test_collection` 29 (sqlite 300 ключей — два куска, порядок; memory), `test_manager` 73.
- Задача 11 (2026-12-05). `docs/managers.md` (модель, гарантии `update`, «сначала ответы, потом одна
  запись» из `signup`, политики и окно потерь write-behind, `query`/`for_each`, склейка и пачки, где
  хранится). Демо: `demo::profile` (`[[=cbot::entity("profiles")]]`, найдена сканированием `demo`);
  `/signup` после обоих ответов — `insert`, если профиль есть — `update` (одна короткая запись); `/profile`.
  `config.example.json` — `collections.profiles` (роль и таблица). `test_demo` 20 (N = 1 и 4); мутация «без
  `update`» — повторный `/signup` не меняет профиль (2 провала). Офлайн-проверка `unshare -rn` с
  `config.example.json` и `CBOT_TOKEN=1:x` из временного каталога доходит до сети (`resolve
  api.telegram.org`); таблица профилей там не появляется — сущности открываются после `getMe`, до которого
  офлайн не дойти (открытие покрыто `test_modules`/`harness`, задача 6). `CLAUDE.md` — строка о менеджерах.
- Задача 12 (2026-12-05). Бенч: `bench_manager --manager` и `--manager-remote` (роль `memory`; сущность —
  целый ключ, `int`, короткая строка). Первый замер: `mgr_get_hit` 15,5–20,5 нс, `mgr_update` 469–500 нс
  (цель ≈ 245), `mgr_update_behind` 198–206 нс (без записи вовсе — чистая цена менеджера). Профиль
  (`perf record -e cycles:u`): `clock_gettime` на каждой фиксации (метка `loaded` без `ttl`), кадры
  корутин `open()` (звался всегда), `load()` (и при попадании), `lock_turn()`, `commit()`, `write_put()`,
  узел `turns_` с его `std::deque` (libstdc++ выделяет и пустой) на каждый ход. Исправлено (`b2b014a`):
  метка только при `ttl`; `open`/`load` не зовутся при попадании; ход берётся ожидающим объектом
  (`turn_awaiter` поверх `lock_awaiter`, `locked` ставится в `await_resume`, остановленный ожидающий
  уходит из очереди деструктором `grant_awaiter`); узел очереди ключа хранится для следующего ключа
  (`extract`/`insert` узла); фиксация без кадров, когда хранилище ответило сразу или при write-behind
  (`commit_now`), кадр `finish_put` — только когда запись приостановилась; `owner_*` без своих кадров
  (кроме `owner_get`: `on_shard` не принимает `op`); шард и число шардов — в менеджере. Итог (одним
  заходом, 3 прогона, нагрузка 1,95–2,03; ход 4,8–4,9 нс, `mem_any` 21,2–22,1, `put` памяти 175–177,
  `on_shard` с сущностью 1949–1952):

  | строка | было | стало | цель | итог |
  |---|---|---|---|---|
  | `mgr_get_hit` | 15,5–20,5 нс | 12,2–12,3 нс | ≤ 36 | ✓ |
  | `mgr_update` | 469–500 нс | 257–277 нс | ≤ ≈ 230 | ✗ +12–20 % |
  | `mgr_update_behind` | 198–206 нс | 68,8–69,8 нс | — | — |
  | `mgr_get_remote` | 2049–2103 нс | 2056–2136 нс | ≤ ≈ 2340 | ✓ |
  | `mgr_update_remote` | 5293–5422 нс | 4826–5088 нс | ≤ ≈ 4680 | ✗ +3–9 % |

  Не достигнуто — причины (бенч не подгонялся): `mgr_update` — кадр самой корутины `update` (функция
  может быть асинхронной, кадр неизбежен) и учёт хода (поиск очереди ключа, закрепление в SIEVE — по
  два поиска в хэш-таблицах); остальное в профиле — хранилище (JSON, `memory_space::put`,
  `next_version` → `clock_gettime`), то есть база `put`. Запас «+ 50 нс» в формуле не учёл кадр.
  `mgr_update_remote` — запись в память у владельца (~175 нс, в формулу цели не входит) и учёт аренды
  (таймер, `make_unique<turn_hold>`, узел `leases_`). Приёмка H.6: `openssl`, `openssl-asan`,
  `openssl-tsan`, `openssl-hardened` — 99/99 каждый (с `_n4`, `_chaos1..3`), 0 отчётов санитайзеров; бот
  собран, `ctest` 2/2. Сборка санитайзеров нашла `-Wshadow` (параметр `h` у `turn_awaiter` перекрывал член
  `grant_awaiter::h`) — переименован; `openssl`/`hardened` прогонялись до переименования (только имя),
  `test_manager` после него — 73/73.
