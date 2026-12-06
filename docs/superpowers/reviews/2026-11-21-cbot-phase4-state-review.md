---
description: "Состояние фазы 4 перед этапом 4b; журнал решений 4b."
status: done
---

# Ревью состояния фазы 4 перед этапом 4b

Дата: 2026-11-21, вечер. Ветка `feat/phase4`, состояние `cdde104`. Предмет:
- работа, которую ещё никто не проверял: план transfer (`0bddacb..fb65879`: `shard_safe`, `frozen<T>`,
  `foreign<P>`), задача 6 плана stopped и сравнение с Tokio (`69d3aa5`, `d4400f0`), откат неявной
  копии представлений (`cdde104`);
- решения спеки `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md` для этапов 4b–4e, которые
  ещё не реализованы, — свежим взглядом и по первоисточникам;
- готовность кода к плану 4b.

Метод:
- транскрипт `2026-11-21-185218-*.txt` прочитан по решениям пользователя (3 сообщения) и итогам;
- код `lib/src/core/shard.cppm` прочитан целиком, `shard.cpp`, `loop.cpp` — в частях, изменённых
  после прошлого ревью; слой бота (`router`, `handler`, `keyboard`, `context`, `app/bot`,
  `dispatcher`, `fake_bot`) — целиком по интерфейсам, это основа плана 4b;
- **все 47 внешних ссылок** из спеки, исследования, планов и ревью скачаны заново (`curl`, плюс 11
  исходников через `raw.githubusercontent.com`, потому что `github.com` отвечал 429). Все живы. Плюс
  новые: Tokio `runtime/driver.rs` и `macros/cfg.rs`, aiogram `filters/callback_data.py`, PTB
  `_callbackdatacache.py`, Orleans «Request scheduling»;
- спорное проверено пробами: пробы фазы 4 пересобраны (`exec`, `hazard`, `cls2` падают, как и должны;
  `nsprobe`, `modprobe` работают), новые пробы для 4b — `lib/tools/probes/phase4b/annot4b.cpp`;
- `ctest --preset openssl` на `cdde104`: 79/79.

## 1. Итог

Ядро и шарды в хорошем состоянии: модель stopped, скорость на уровне Tokio при одинаковом механизме
сна (подтверждено по исходнику Tokio: без фичи `net` нет I/O-драйвера и поток спит на futex),
`frozen<T>` и `shard_safe` сделаны точно по прецедентам. Этап 4a можно считать закрытым.

Одна настоящая ошибка: **`foreign::with` не защищён от удаления, пришедшего с третьего шарда**
(Н1, воспроизведено тестом, use-after-free). Спека B.3a обещает обратное. Исправление небольшое,
вписано задачей 0 в план 4b.

В спеке для 4b одно решение стоит пересмотреть: тег кнопки = хэш(имя + схема) в 12 битах даёт
заметный шанс тихо декодировать устаревшую кнопку как другой тип и частые коллизии при росте числа
типов (Н2). Остальное — неточности текста (Н3–Н6).

## 2. Оценка решений (не проверявшихся ранее)

| Решение | Оценка | Комментарий |
|---|---|---|
| `shard_offender`: стандартные владеющие типы судятся по аргументам шаблона, остальные — по полям | верно | Проба прошлой сессии подтверждена кодом: обход полей `std::string` дал бы сырой указатель. |
| `[[=cbot::shard_safe]]` — обещание пользователя без проверки полей | верно | Swift `@unchecked Sendable` и Rust `unsafe impl Send` — тот же приём (SE-0430, Nomicon). |
| `frozen<T>`: запрет `shared_ptr<const U>` внутри, `unique_ptr<const U>` только к `final`/неполиморфному | верно | Правило Dart (`deeply_immutable.md`: класс `final`/`sealed`) применено только за указателем — поправка П5 прошлого ревью учтена. MSR «recover immutability» (InfoQ) — ровно `freeze(T&&)`. |
| `frozen` помечен `shard_safe` | верно | Создаётся только через `freeze`, где `freezable<T>` проверен. |
| `foreign<P>`: `with` только синхронный, удаление дома в порядке сообщений | **неполно** | Порядок держится только для пары шардов (откуда, домой). Удаление с третьего шарда обгоняет `with` (Н1). |
| Синхронная удалённая функция выполняется прямо при выборке входящих | верно | Цена — ~5 % на межпоточном вызове; нужна для порядка `foreign`. |
| Разрушение задач до остановки обслуживания входящих (`drain_timeout`) | верно | Seastar: `foreign_ptr::destroy` → `run_in_background` (перепроверено в `sharded.hh`). |
| `contract_assert` вместо `pre` в шаблонах | верно | Проба `ctrtmpl` есть в репозитории. |
| Сравнение с Tokio: фича `io = ["tokio/net"]` | верно | `runtime/driver.rs`: `IoStack::Disabled(ParkThread)` без драйвера; `macros/cfg.rs`: `cfg_io_driver` = `net` или `process`/`signal` на unix. Любой бот с сетью спит в epoll, так что сравнение «с `net`» — честное. Числа не перемерял: замеры разных сессий не сравнимы. |
| Откат неявной копии представлений (решение пользователя) | верно | Механизм снят целиком, ошибка компиляции подсказывает `std::string(sv)` и `freeze()`. |
| Предложение «шард без сокетов спит на futex» | отложить | У шардов бота всегда есть HTTP-клиент; выигрыш только в тестах и бенчмарках. |

## 3. Находки

**Н1. `foreign::with`: удаление с третьего шарда обгоняет вызов — use-after-free.**
- Сценарий: шард 2 вызывает `with` у объекта с домом 1 (сообщение в очереди 2 → 1), затем передаёт
  дескриптор шарду 0, и тот его разрушает (удаление в очереди 0 → 1). Шард 1 выбирает входящие по
  номеру отправителя: в следующем обороте очередь 0 → 1 раньше, чем 2 → 1. Удаление выполняется
  первым, `with` читает освобождённую память.
- То же, если дескриптор разрушен дома: `send_home` разрушает объект сразу, а `with` с чужого шарда
  ещё в пути. И то же после остановки вызывающего: кадр `with` разрушен, сообщение в пути, дескриптор
  (член модуля) потом уезжает на другой шард.
- Воспроизведено: тест `with_overtaken_by_delete_from_third_shard` в `test_transfer.cpp` (шард 1
  занят 50 мс синхронной задачей от шарда 2) — `with ran on a destroyed object true`. В тесте
  `with_stopped_caller` этого не видно: там два шарда.
- Исправление: счётчик вызовов «в пути» у объекта дома. Дескриптор при первом удалённом `with`
  заводит блок `{std::atomic<std::uint32_t> calls; P doomed;}` (лениво: дескриптор без удалённых
  вызовов ничего не платит), увеличивает `calls` до отправки, дом уменьшает после `fn`. Удаление
  дома при `calls > 0` откладывается в `doomed`; последний вызов разрушает объект. Увеличение
  происходит до отправки дескриптора куда-либо, а передача между шардами — release/acquire очередей,
  так что дом увидит `calls > 0`, когда бы ни пришло удаление. Цена — одно выделение на дескриптор с
  удалёнными вызовами и два атомика на вызов; `foreign` не на горячем пути.

**Н2. Тег кнопки (спека D.4): хэш (имя + схема) в 4096 значениях.**
- Устаревшая кнопка (схема изменилась) получает «старый» тег. С вероятностью n/4096 (n — число типов
  кнопок) он совпадает с тегом **другого** живого типа, и кнопка декодируется в его значения. При
  n = 20 — 0,5 % на каждое изменение схемы. Это ровно анти-цель «кнопка … молча декодируется в
  неправильные значения». Остаток после разбора отсекает часть случаев, но не все.
- Коллизии между типами — парадокс дней рождения: при 50 типах ~26 %, при 100 — ~70 %. Каждая —
  ошибка компиляции, и тег при этом зависит от схемы, то есть коллизия появляется и исчезает при
  правке полей.
- Размер пространства «константа `app`» невыполним: `keyboard::button(text, T)` строит кнопку без
  знания `app` (в обработчиках, в jobs). Пространство должно быть константой библиотеки.
- Предложение (вписано в план 4b как решение исполнителя, на проверку пользователю): тег из двух
  цифр — **id типа** 16 бит (хэш полного имени из `identifier_of`/`parent_of`, не из
  `display_string_of`, или `[[=cbot::button_id(n)]]`) и **проверка схемы** 12 бит (хэш описания
  схемы). Устаревшая кнопка своего типа ловится с вероятностью 1 − 1/4096; чужой тип по-прежнему
  требует совпадения 16 бит id. Коллизии id зависят только от имён (детерминированы): 50 типов —
  ~1,9 %. Цена — 28 бит вместо 12, то есть ~2 байта из 64.

**Н3. Пример ёмкости в D.1 неточен.** 49,5 бита помещаются в **7** байт (в 7 байтах валидного UTF-8
2^50,05 значений), а с тегом 12 бит (61,5 бита) — в **9**, а не в 8. Ёмкость 459,06 бита, ASCII
448,01, печатный 420,47, base85 410,20 — пересчитано, верно.

**Н4. Orleans — не та ссылка.** Обзор Orleans не описывает «ходы»; модель F.1 («изменения сущности
по очереди») описана на странице Request scheduling: «Grain activations have a single-threaded
execution model… process each request from beginning to completion before the next request»
(https://learn.microsoft.com/en-us/dotnet/orleans/grains/request-scheduling). Добавить в источники.

**Н5. MariaDB CONC-613 — не «известный баг неблокирующего TLS» вообще.** Это проблема только Windows
(«If I run the same code on Centos7 it works fine»), заведена как New Feature, открыта. CONC-594
(«Non blocking api appears to be blocking for secure connections», Bug, открыт) — по делу. Вывод E.3
(при TLS — `offload`) не меняется; формулировку уточнить. Замечание про DNS подтверждено
документацией MariaDB: `mysql_real_connect_start` резолвит имя блокирующе.

**Н6. Мелочи спеки.**
- D.2: «целое без `range` — неограниченный» неточно: `std::int32_t` ограничен 2³²; Elias-delta нужен
  ради коротких малых значений, а максимум размера конечен у любого допустимого типа (строки требуют
  `max_len`). Поэтому «вынос на сервер» (D.5) генерируется по честному максимуму схемы.
- D.5: вынос требует асинхронной записи в KV, а `keyboard::button` синхронный и без контекста. Нужен
  способ записать отложенные данные: при отправке через `context` (reply/edit/send) или явным
  `co_await kb.store(db)` вне обработчика. В спеке не описано — вписано в план.
- C.6: в 4b DI может дать только то, что уже есть: другие модули, `tg::api&`, `bot_base&`,
  `storage::database&`, `const M::config&`, `provide<T>`. `manager<E>&`, сервисы и роли хранилищ —
  в 4c–4e.

## 4. Что остаётся открытым из прошлых ревью

- П2 (2026-11-21): `detail::unstoppable` без срока — решать в 4c вместе с пулом Postgres.
- `yield()` вместо бюджета Tokio: цикл по непустому каналу без `yield()` держит шард. Пока не найден
  такой цикл в боте — не трогать.
- Windows-путь сокетов не собирается здесь (решение пользователя: не обязательно).
- Локальный `bot/config.json` пользователя в старом формате `storage` — до ручного запуска попросить
  заменить на строку.

## 5. Источники: что перечитано

Все 47 ссылок документов — HTTP 200 (11 — через `raw.githubusercontent.com` после 429 от GitHub).
`P1779R3` лежит в `papers/2020/`, а не `2019/` (ссылки в документах на него нет, только номер).

| Источник | Что проверено | Итог |
|---|---|---|
| Telegram Bot API | `callback_data`: «1-64 bytes» | подтверждено |
| aiogram `CallbackData` (docs + `callback_data.py`) | префикс + разделитель `:`, `MAX_CALLBACK_LENGTH = 64`, ошибка при превышении | подтверждено |
| PTB Arbitrary callback_data (wiki + `_callbackdatacache.py`) | данные на сервере под `uuid4`, `LRUCache(maxsize=1024)`, `InvalidCallbackData` | подтверждено; прецедент выноса D.5 |
| seroperson.me (protobuf + base85) | base85 из-за 64 байт; «evil users … unexpected callback_data» | подтверждено |
| P3394R4 | `annotations_of`, `annotations_of_with_type`, структурные типы аннотаций | подтверждено; пробы `annot4b.cpp` |
| P3149R11, P3552R3, P2300R10 | `counting_scope`; «never resumed»; `stopped_as_optional` | подтверждено |
| stdexec `exec/task.hpp` | проверка `stop_requested` при запуске ребёнка; `unhandled_stopped` родителя | подтверждено |
| Tokio `builder.rs`, `current_thread/mod.rs`, `coop/mod.rs`, `timeout.rs`, `driver.rs`, `cfg.rs` | 61 («copied from golang»), бюджет 128, I/O-драйвер только с `net` | подтверждено |
| mio `eventfd.rs`, `selector/epoll.rs` | `EPOLLET` | подтверждено |
| Go `runtime/chan.go` | «Queue is full. Take the item at the head» | подтверждено |
| Trio `_run.py`, `_timeouts.py`, `reference-core.rst` | разворот пачки с p = ½ | подтверждено |
| Kotlin `NonCancellable.kt`, Native migration guide | очистка без отмены; заморозка не нужна | подтверждено |
| Seastar `reactor.cc`, `sharded.hh`, `smp.hh`, docs 24, tutorial | `idle-poll-time-us`, `task-quota-ms 0.5`, `overprovisioned`; `foreign_ptr::destroy` → `run_in_background` | подтверждено |
| Asio 1.22 C++20 coroutines | `throw_if_cancelled` | подтверждено |
| userver component system | зависимости — `FindComponent` в конструкторе, разрушение в обратном порядке | подтверждено; C.5 повторяет это при компиляции |
| DataLoader | склейка загрузок «within a single frame of execution (a single tick…)» | подтверждено |
| rednafi singleflight | `golang.org/x/sync/singleflight`, подавление дублей | подтверждено |
| Orleans overview / immutability / request scheduling | «single-threaded execution model» — только на странице request scheduling | Н4 |
| libpq pipeline mode (PG 18) | `PQpipelineSync`, `PGRES_PIPELINE_ABORTED`, лучше в неблокирующем режиме | подтверждено |
| MariaDB non-blocking library | `*_start`/`*_cont`, `MYSQL_OPT_NONBLOCK`, блокирующий DNS | подтверждено |
| MariaDB CONC-594, CONC-613 | открыты; 613 — только Windows, New Feature | Н5 |
| Pony AGERE 2015, acolyer | sendable при равных deny-свойствах (`iso`/`val`/`tag`) | подтверждено |
| MSR OOPSLA 2012, InfoQ | «recover immutability» | подтверждено |
| Swift SE-0430, SE-0414; Rust `fragile` 1.2 | `sending`; `Fragile` паникует, `Sticky` течёт | подтверждено |
| Dart deeply immutable, `TransferableTypedData` | `final`-классы, исключения SDK | подтверждено |
| Nim `isolation`, RFC 244 | `isolate[T](value: sink T): Isolated[T]` | подтверждено |
| Erlang binary handling | heap binaries «up to 64 bytes» | подтверждено |
| Glommio channels, Datadog | `shared_channel`, `channel_mesh` | подтверждено |
| Redpanda #1182, #1204, #1814; CNCF | как в ревью 2026-11-21 | подтверждено |
| std-proposals 2026/04/17598 | письмо частного лица | слабый источник (как и было) |
| C++ Core Guidelines, cppcoro tests, crates.io-index | живы | подтверждено |

## 6. Пробы этого ревью

- `lib/tools/probes/phase4b/annot4b.cpp` (GCC 16.2.1, `-std=c++26 -freflection`), всё работает:
  - аннотация-обработчик со строками любой длины `on::command("catalog", "Book catalog")`
    (`command_t<N, M>` из `fixed_string`), чтение через `template for` и сплайс типа аннотации;
  - несколько `guard<&fn>` на методе, в том числе `guard<&catalog::mod_guard>` (указатель на метод
    — структурное значение);
  - `[[=range{lo, hi}]]` на полях, `enumerators_of` для домена `enum`;
  - тексты I.2: `std::format_string<int>` строится из инициализатора поля `constexpr texts{}` —
    проверка формата при компиляции возможна; имя поля по указателю на член (`&texts::empty` →
    `"empty"`) — через `template for` по полям.
- `nsprobe`: порядок `members_of` произвольный (tools, panel, catalog) — сортировка по
  `priority`/имени обязательна, как в C.8.
