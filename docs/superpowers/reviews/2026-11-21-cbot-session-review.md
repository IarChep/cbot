---
description: "Ревью вечера 2026-11-20: ревью планов, план stopped (задачи 0–5)."
status: done
---

# Ревью сессии 2026-11-20, вечер (ревью планов, план stopped: задачи 0–5, начало задачи 6)

Дата: 2026-11-21. Ветка `feat/phase4`, состояние `8d6a654` плюс незакоммиченные правки задачи 6
(спека A.2/I.5, строка `on_shard … (no idle poll)` в `bench_core`, строка `spawn … (JoinHandle)` в
Tokio-бенчмарке). Предмет: всё, что сделала сессия `2026-11-21-155806-c.txt`:
- ревью предыдущей сессии (`2026-11-20-cbot-session-review.md`) и поправки к обоим планам;
- задачи 0–5 плана `docs/superpowers/plans/2026-11-20-cbot-core-stopped-speed.md` (коммиты
  `dc6205b`, `17f8d2c`, `77880d8`, `efd461b`, `4364e56`, `8d6a654`);
- начатая задача 6: бенчмарки, правка спеки, поиск регрессии `button` в `bench_dispatch`.
  Сессия оборвалась на лимите посреди этого поиска.

Метод:
- транскрипт прочитан целиком, журнал исполнения
  `.superpowers/sdd/2026-11-20-cbot-core-stopped-speed/progress.md` — тоже;
- код ядра после изменений прочитан целиком (`task`, `loop`, `sync`, `scope`, `shard`, сокет
  Linux), из хранилища — охранники транзакций;
- все 46 внешних ссылок из документов скачаны заново (`curl`, `/tmp/rv2-src`), все ответили 200;
  нужные места перечитаны. Redpanda проверена через `gh api`;
- спорное проверено пробами и замерами (`/tmp/rv2-probe`): встраивание через границу модуля, флаг
  `-fmodule-implicit-inline`, регрессия `button`;
- `ctest --preset openssl` на HEAD: 75/75.

## 1. Итог

Сессия сильная. Модель «stopped» реализована по P2300/P3552 аккуратно. Поправки прошлого ревью
(Н1–Н3, П1–П3) внесены в код и закрыты тестами, причём RED проверялся отключением охранников.
Ускорения подтверждены A/B в одном заходе:
- отмена `sleep` 2 188 → ~430 нс, быстрее Tokio;
- пинг-понг 82 → 55 нс;
- канал 63 → 18 нс, быстрее Tokio и Go;
- `timeout` готового 292 → 25 нс, на уровне Tokio.

ASan и TSan: 0 отчётов на каждом коммите.

Главный открытый вопрос сессии — «регрессия `button` +19 %», найденная бисекцией до `17f8d2c`. Это
**не цена модели stopped**, а артефакт аллокатора в бенчмарке (Н1, замерено). Остальные находки —
дефекты на путях остановки шарда (Н2, Н3) и упущенные ускорения (Н4, Н6). Блокирующих ошибок в
сделанном нет.

## 2. Оценка решений сессии

| Решение | Оценка | Комментарий |
|---|---|---|
| Ревью предыдущей сессии: Н1–Н9, П1–П7 | верно | Все пять «багов в планах» подтверждаются чтением кода. Перепроверка источников нашла мёртвую ссылку и две неточности. |
| Задача 0: опрос I/O раз в 61 **возобновление** | верно, с оговоркой | Tokio (`current_thread/mod.rs`: `for _ in 0..event_interval` → `park_yield`) режет пачку на 61 задаче, а cbot пачку не режет (решение плана). Поэтому задержка I/O у cbot ≤ max(61, ширина пачки), а не «ровно частота Tokio», как написано в журнале (Н5). Для бота это приемлемо. |
| Задачи 1+2 одним коммитом | верно | Ядро без библиотечной части не зелёное: учёт очереди, закрытие бота, открытый `BEGIN`. |
| `stopped_unwind` по `parent`, флаги `intercept`/`stopped` в промисе | верно | Как `unhandled_stopped` в stdexec (`exec/task.hpp`: `__parent_.promise().unhandled_stopped()`), но без косвенного вызова. Вариант с отдельной `stop_handler` был замерен: +18 % на `spawn`, отвергнут. |
| Проверка остановки в `task::await_suspend` | верно | stdexec `task.hpp:678-681`: `if (__coro_.promise().stop_requested()) return __coroutine_unhandled_stopped(__parent)`. |
| `detail::shield` (для `join`) и `detail::unstoppable` (для очистки) | верно | Аналоги — Trio `CancelScope.shield`, Kotlin `withContext(NonCancellable)`. Trio в документации ограничивает экранированную очистку сроком (`move_on_after(CLEANUP_TIMEOUT, shield=True)`); у cbot срока нет, см. П2. |
| Свой однопоточный стоп-токен (шаг 7) | верно | `inplace_stop_source` в libstdc++ 16 есть только под `__cpp_lib_senders` (`bits/std.cc:3156`), которого нет: перепроверено компиляцией. Все `request_stop` вне ядра вызываются из корутин на потоке loop (проверено grep'ом: `jobs.cpp:97`, `dispatcher.cpp:105`, `bot.cpp:271`, `sql_store.cpp:47`); межпоточная остановка идёт через `post` (`shard.cpp:66`). Проверки «только поток loop» при выполнении нет; гонку поймает TSan в тестах. |
| Явный `inline` из-за P1779 | верно, вывод подтверждён | P1779R3 убирает неявный `inline` у методов, определённых в классе именованного модуля. Проба: такой метод GCC 16.2 -O2 **не** встраивает в импортирующий модуль (`jmp`), с `inline` — встраивает. Но `-fmodule-implicit-inline` в GCC 16.2 этого **не** исправляет (проба), и бинарник `bench_core` с флагом побайтно совпал с обычным. Кандидат «явный `inline` по ядру» реален: в HEAD `event_loop::schedule`, `unschedule`, `async_mutex::unlock`, `task_set::active`, `scope::active` — внешние вызовы (Н4). |
| Задача 3: ожидания без кадра, концепт `awaitable`, `as_task` | верно | Тексты тестов не менялись. +7 % на отмене `sleep` (432 → 465 нс) принято; это всё ещё на уровне Tokio (454). |
| Задача 4: канал по Go `chan.go` | верно | Перепроверено: `recv()` из полного буфера берёт голову, а значение отправителя кладёт в тот же слот (`chan.go`, «Queue is full. Take the item at the head»). `std::deque` вместо кольца обоснован: возврат значения разрушенным получателем может превысить ёмкость; в Go горутину разрушить нельзя, поэтому там этой ветки нет. |
| Задача 5: `timeout` — awaiter, `t` запускается в `await_suspend` | верно | Tokio `time/timeout.rs:215`: «First, try polling the future», таймер регистрируется при первом опросе `Sleep`. По сроку — остановка, а не разрушение (Н1 прошлого ревью). |
| Задача 5: значение после срока возвращается, а не `timeout_error` | верно | Trio `_timeouts.py`: `fail_at` бросает `TooSlowError`, только `if scope.cancelled_caught`. Если тело завершилось, не поймав `Cancelled`, ошибки нет. Прошлое ревью ошиблось в формулировке «как сейчас», журнал это честно признал. |
| Задача 5: остановка вызывающего проходит сквозь `t` (перехват снят) | верно | У `timeout` один ребёнок и одна цепочка, так что «сквозь лист `t`» равносильно правилу «дождаться ребёнка». Есть краевой случай с `offload`, см. Н3. |
| Задача 6, шаг 4: спека A.2 и I.5 | верно | Текст точен. Не закоммичено. |
| Задача 6: бисекция регрессии `button` | метод верный, вывод не доведён | Гипотеза «исключения» снята правильно (счётчик `__cxa_throw`). Причина — аллокатор (Н1). |
| Задача 6: «eventfd читается дважды за пробуждение» | верно | Подтверждено кодом (`loop_epoll.cpp`: `while (read(...) > 0)`) и сравнением с mio (Н6). |

## 3. Находки

**Н1. «Регрессия `button` +19 %» в `bench_dispatch` — артефакт аллокатора, не ядра.**
- Воспроизведено: база `dc6205b` (worktree `/mnt/pmb/cbot-wt-base`) против HEAD, `taskset -c 3`,
  3 прогона вперемешку. `button` 39,4–39,7 → 46,9–48,3 мкс; `command`, `state`, `text` ±1–2 %.
- Трассировка по пачкам (`CBOT_BENCH_TRACE=1`): в HEAD пачки 2, 4, 6 и 10 стабильно вдвое медленнее
  (47–55 мс против 24), остальные равны базе. Картина детерминирована, то есть это не шум и не
  «дороже каждый `co_await`».
- С фиксированными порогами malloc
  (`GLIBC_TUNABLES=glibc.malloc.trim_threshold=4294967295:glibc.malloc.mmap_threshold=4294967295`)
  `button`: база 41,1 / 41,0, HEAD 41,3 / 41,2 мкс. Регрессии нет.
- Механизм установлен не до конца. `button` — единственный вид, который на каждом обновлении зовёт
  Bot API (`answerCallbackQuery`), а `fake_bot::respond` пишет каждый вызов в `log` (`std::vector`).
  `settle()` забирает этот лог на каждой пачке, так что за пачку вектор дорастает до ~1000 записей
  и освобождается. Это иной профиль выделений, чем у других видов. Вместе с ростом кадров на 16 байт
  (`17f8d2c`) он сдвигает динамический порог mmap в glibc. Доказано только одно: при фиксированных
  порогах разницы нет.
  (Первая редакция этого пункта утверждала, что лог «растёт весь прогон», и предлагала
  `clear_log()`. Это неверно, `settle()` уже очищает лог; поправлено при исправлениях 2026-11-21.)
- Что делать (задача 6, шаг 3): A/B `bench_dispatch` база против HEAD **с** `GLIBC_TUNABLES` выше.
  Регрессией считать только то, что видно при фиксированных порогах.

**Н2. Конец транзакции на шарде 0 (`end_tx`) можно остановить — аренда соединения зависает.**
- `shard_sql.cpp` отправляет `end_tx` на шард 0 через `on_shard` (коммит) и `post_to_shard`
  (откат из охранника). Там они выполняются как корневые задачи: `serve_call` →
  `stopped_as_optional(F{}(...))`, а `run_posted` → `co_await F{}(...)`.
- При остановке шарда 0 (`cancel_all`) такая задача не стартует: проверка в
  `stopped_optional_awaiter`/`task::await_suspend`. Тогда аренда остаётся в `open_tx_`, и следующие
  запросы к соединению ждут `busy_timeout` (30 с) и падают. Либо `end_tx` останавливается перед
  `ROLLBACK`, и аренда возвращается с открытым `BEGIN`.
- `sql_store::transaction` этого уже избегает (`detail::unstoppable`); путь между шардами — нет. То
  же для `ROLLBACK` в `begin_tx` (ветка `ended_early_`).
- Исправление: в лямбдах `shard_sql.cpp` возвращать `detail::unstoppable(at(p).end_tx(...))`. Обе
  точки входа это пропустят: `shielded` проходит обе проверки, а `unstoppable` не берёт токен.
- Тест: на одном loop `begin_tx(id)`, затем область с уже запрошенной остановкой запускает
  `end_tx(id, false)` так же, как `run_posted`. Следующий `query` выполняется сразу, без
  `busy_timeout`.

**Н3. `timeout`: остановленный вызывающий может получить `timeout_error` вместо остановки.**
- Сценарий:
  1. `t` ждёт в `offload`, и в этот момент остановлен вызывающий: связь передаёт остановку в
     `src_`, лист `offload` её не слышит;
  2. истекает срок: `expire()` ставит `intercept = true`;
  3. `offload` завершается, и следующий `co_await` в `t` упирается в перехват на `t`;
  4. вызывающий возобновляется с `timeout_error` и работает дальше до следующего ожидания.
- По P2300 остановленный должен завершиться остановкой.
- Исправление в одну строку: в `expire()` при `src_.stop_requested()` перехват не ставить (только
  `expired_ = true`).
- Тест `timeout_caller_stopped_during_offload`: `stopped_as_optional(timeout(10ms, offload(200ms)))`,
  остановка области на 5 мс → `nullopt`, а не исключение.

**Н4. P1779: горячие методы ядра не встраиваются; флаг GCC не помогает.**
- Проба `/tmp/rv2-probe/p1779`: метод, определённый в классе именованного модуля, вызывается через
  `jmp` и с `-O2`, и с `-O2 -fmodule-implicit-inline`; с `inline` — встроен. Документация флага
  (`man g++`) обещает обратное; в GCC 16.2.1 он на кодогенерацию не влияет: `bench_core`, собранный
  с ним, побайтно равен обычному.
- В release `bench_core` внешними символами остались:
  - `event_loop::schedule` — на каждое пробуждение;
  - `event_loop::unschedule`;
  - `async_mutex::unlock`;
  - `task_set::active`, `scope::active`.
- Предложение — задача 5b плана stopped: явный `inline` у горячих методов нешаблонных классов
  ядра, A/B `bench_core`.

**Н5. Формулировка «ровно частота Tokio» неточна** (журнал задачи 0, комментарий `loop.cppm`).
Tokio опрашивает I/O через каждые 61 задачу и режет пачку. cbot опрашивает перед следующим оборотом,
если с прошлого опроса возобновлено ≥ 61. При пачке шире 61 опрос идёт раз в пачку. Поправить текст;
резать пачку — только если найдётся сценарий с широкими пачками и I/O (замерить).

**Н6. Пробуждение через eventfd: два `read` на каждое; у Tokio (mio) — ноль.**
- cbot (`loop_epoll.cpp`): eventfd зарегистрирован уровнем (`EPOLLIN`), после `epoll_wait` —
  `while (read(...) > 0)`. Это два системных вызова, второй всегда `EAGAIN`.
- mio (`sys/unix/waker/eventfd.rs`, `selector/epoll.rs`): все fd регистрируются с `EPOLLET`, `wake()`
  только пишет, а читает (`reset`) лишь при `WouldBlock` на записи, то есть при переполнении счётчика.
- Строка `on_shard (no idle poll)`: 8,5 мкс у cbot против 6,0 у Tokio. Эти два вызова — главный
  кандидат на разницу.
- Предложение — задача 5c: `EPOLLET` для eventfd, без `read` в `wait_platform`, `reset` при
  `EAGAIN` в `wake_platform`. A/B этой строки.

**Н7. Мелочи.**
- Устаревшие комментарии:
  - `loop.cpp:10` — «Trio shuffles its run batches the same way»; Trio разворачивает пачку с p = ½;
  - `task.cppm:332` — «one atomic load», атомиков больше нет;
  - `loop.cppm:42` — `on_error` «(cancelled included)».
- `timeout`, быстрый путь: если `t` остановилась синхронно, `schedule_stopped` ставит в очередь
  `noop_coroutine`. Вреда нет, но это лишнее возобновление и шаг счётчика `resumed_`.
- `sql_store::ended_early_`: если `BEGIN` упал после пришедшего `end_tx`, id остаётся навсегда.
  Утечка в байты, на редком пути.
- Windows-путь сокетов переписан вслепую и здесь не собирается (записано в журнале исполнения).

**Н8. Источник цитаты Redpanda уточнён** (исследование передачи между шардами).
- Слова «данные в куче, отправленные на другое ядро, обязаны быть в `foreign_ptr`» — пересказ ревью
  PR #1182 (redpanda-data/redpanda):
  > should we assert that `r` is in a foreign_ptr<> otherwise, isn't this violating the x-core
  > mechanics … technically, it works but it's relatively expensive on the seastar memory reclamation
- В блоге CNCF слова `foreign` нет вовсе.
- В Seastar освобождение на чужом ядре **работает**, но дорого. Вывод исследования для cbot не
  меняется: `foreign<P>` нужен ради деструктора на своём шарде, а не ради аллокатора. Формулировку
  и ссылку поправить.

## 4. Улучшения

- **П1.** Задача 6, шаг 3, в нынешнем виде («не хуже последнего замера») снова поймает пилу
  аллокатора: сначала Н1, затем A/B.
- **П2.** `detail::unstoppable` без срока: `ROLLBACK`, повисший в драйвере (будущий Postgres по
  сети), держит остановку шарда бесконечно. `offload` нельзя прервать, так что срок даст только
  отказ ждать, а не отмену. Сейчас ничего не делать; при Postgres-пуле (4c) — ограничить ожидание
  закрытия, как Trio `move_on_after(…, shield=True)`.
- **П3.** План transfer, задача 1: добавить `static_assert(!shard_transferable<cbot::stop_token>)`.
  После шага 7 токен — невладеющий однопоточный указатель на источник. `shard_offender` должен
  отвергнуть его по закрытому полю-указателю; тест это закрепит.

## 5. Источники: что перечитано

Все ссылки из `2026-11-20-*` документов скачаны 2026-11-21: 46 из 46 — HTTP 200.

| Источник | Что проверено | Итог |
|---|---|---|
| P3552R3 | «never resumed», `unhandled_stopped` (§ про `just_stopped`) | подтверждено |
| P2300R10 | «uncatchable exception», `stopped_as_optional` | подтверждено |
| P3149R11 | разрушение области с работой → `std::terminate` | подтверждено (cbot осознанно разрушает детей) |
| P1779R3 | нет неявного `inline` в именованном модуле; совет реализациям дать режим «inline без ключевого слова» | подтверждено; флаг GCC не работает (Н4) |
| libstdc++ 16 `bits/std.cc` | `inplace_stop_source` только под `__cpp_lib_senders` | подтверждено компиляцией |
| stdexec `exec/task.hpp`, `stdexec/stop_token.hpp` | проверка остановки при запуске ребёнка; `unhandled_stopped` родителя | подтверждено |
| Tokio `runtime/builder.rs`, `scheduler/current_thread/mod.rs` | `event_interval` = 61, «tick ≈ one poll of a task»; цикл режет пачку | подтверждено; Н5 |
| Tokio `time/timeout.rs` | сначала значение, потом срок; бюджет `coop` | подтверждено |
| Tokio `task/coop/mod.rs`, `task/join_set.rs` | бюджет 128; `JoinSet` | подтверждено |
| mio `sys/unix/waker/eventfd.rs`, `selector/epoll.rs` | `EPOLLET`, без `read` при пробуждении | **новый**; Н6 |
| Go `runtime/chan.go` | прямая передача ждущему; голова из полного буфера, значение отправителя — в хвост | подтверждено |
| Seastar `reactor.cc`, `sharded.hh`, `smp.hh`, docs 24 | `task-quota-ms` 0,5 («Max time between polls»); `idle-poll-time-us`; `overprovisioned` → 0; `foreign_ptr::destroy` → `run_in_background` | подтверждено |
| Trio `_timeouts.py`, `_core/_run.py`, `reference-core.rst` | `fail_at` бросает только при `cancelled_caught`; разворот пачки p = ½; `shield` | подтверждено; Н7 (комментарий) |
| Kotlin `NonCancellable.kt` | очистка в `withContext(NonCancellable)` | подтверждено |
| Asio 1.22 C++20 coroutines | `throw_if_cancelled` по умолчанию | подтверждено |
| std-proposals 2026/04/17598 | письмо частного лица | слабый источник (как и было отмечено) |
| C++ Core Guidelines CP.51–53, cppcoro `test/task_tests.cpp` | правила и состав тестов | подтверждено |
| Pony (AGERE 2015, блог acolyer) | `Sendable(T) iff κ ∈ {iso, val, tag}` | подтверждено |
| MSR OOPSLA 2012 / InfoQ | «recover immutability» из `isolated` | подтверждено |
| Swift SE-0430, SE-0414; Rust `fragile` 1.2; Nomicon | `sending`; `Fragile` паникует при разрушении на чужом потоке, `Sticky` течёт | подтверждено |
| Dart `deeply_immutable.md`, `TransferableTypedData` | `final`-класс, исключения для не-`final` типов SDK | подтверждено |
| Nim `std/isolation`, RFC 244 | `isolate[T](value: sink T): Isolated[T]` | подтверждено |
| Erlang binary handling | heap-binary до 64 байт | подтверждено |
| Orleans immutability | `[Immutable]` — пометка без копирования | подтверждено |
| Kotlin/Native migration | заморозка больше не нужна | подтверждено |
| Glommio `channels`, блог Datadog | `shared_channel` — SPSC между исполнителями | подтверждено |
| Redpanda #1204, #1814 (`gh api`) | `group_router` без `foreign_ptr`; `foreign_ptr<lw_shared_ptr<const T>>` | подтверждено; источник цитаты — PR #1182 (Н8) |
| CNCF-блог Redpanda | «all communication between cores is explicit» | подтверждено; цитаты о `foreign_ptr` в нём нет (Н8) |
| moby `profiles/seccomp/default.json` | `io_uring_*` нет в списке, `defaultAction` = `SCMP_ACT_ERRNO`, errno 1 (EPERM) | подтверждено |

## 6. Замеры этого ревью (не в репозитории, повторяемы)

- Проба P1779 (`/tmp/rv2-probe/p1779`): метод в классе без `inline` → `jmp`; с `inline` → встроен;
  `-fmodule-implicit-inline` → всё ещё `jmp`. GCC 16.2.1 20260810.
- `bench_core` release с `-fmodule-implicit-inline` побайтно равен обычному (`cmp`).
- `bench_dispatch`: база `dc6205b` против HEAD `8d6a654`, `taskset -c 3`, 16 000 обновлений на вид,
  load average 1,0–1,5, `powersave`. Без tunables: `button` 39,4–39,7 → 46,9–48,3 мкс. С
  фиксированными порогами malloc: 41,0–41,1 → 41,2–41,3. Сырые выводы: `/tmp/rv2-probe/*.trace`.
- `ctest --preset openssl` на HEAD: 75/75.

## 7. Исправления (2026-11-21)

| Находка | Коммит | Проверка |
|---|---|---|
| Н2 `end_tx` под остановкой | `7b08e52` | `end_tx_runs_while_stopping` RED → GREEN (исправлено в самом `sql_store::end_tx`, не в лямбдах) |
| Н3 `timeout` у остановленного | `7b08e52` | `timeout_caller_stopped_during_offload` RED (outcome 1) → GREEN |
| Н7 утечка `ended_early_` | `7b08e52` | id стирается при сбое `acquire`/`BEGIN` |
| Н4 P1779 `inline` | `37c80d1` | пинг-понг 53,9 → 47,7 нс, мьютекс 7,4 → 4,3, `timeout` 23,2 → 20,1, пачки −12 %; канал +0,9 нс (принято). Попутно `event::set` больше не перевыделяет вектор ждущих |
| Н6 eventfd `EPOLLET` | `9e2588c` | `on_shard` без опроса 9 526 → 6 870 нс (−28 %); тест `wakes_without_idle_poll` |
| Н5, Н7 комментарии, `noop` в очереди | `71861dc` | — |
| Н1 | — | правка кода не нужна. При фиксированных порогах malloc HEAD равен базе (`button` 41,4 / 41,5 мкс) |
| Н8 | `60bf8e6` | исследование поправлено |
| П3 | `60bf8e6` | тест вписан в план transfer |

На `71861dc`: `openssl`, `openssl-asan`, `openssl-tsan`, `openssl-hardened` — 75/75, 0 отчётов
санитайзеров; бот — 1/1.
