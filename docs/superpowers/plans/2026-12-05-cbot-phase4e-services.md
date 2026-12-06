---
description: "Сервисы `[[=cbot::service]]`, `[[=cbot::single]]` и `remote<S>::call`, `from_callback`, `loop_handle`, `sleep_until`; сделано 2026-12-05."
status: done
---

# Фаза 4e: сервисы и колбэки — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом. Журнал — раздел «Журнал» в конце файла.

**Goal:** сервисы бота (`[[=cbot::service("name")]]`) — объекты с собственной фоновой работой и методами
для модулей, по экземпляру на шард или один на шарде 0 (`[[=cbot::single]]`, вызовы через
`cbot::remote<S>`); `from_callback<R>` — превращение колбэк-API (в том числе из чужого потока) в ожидание;
`sleep_until`.

**Architecture:** сервисы находятся тем же сканированием, что модули (`cbot.modules.scan`), и создаются
тем же набором шарда (`modules::shard_set`): сначала сервисы в порядке зависимостей, потом модули;
`run()` сервиса — задача в области набора, остановка — отмена этой задачи (модель «stopped»). Одиночный
сервис живёт на шарде 0; `remote<S>` — объект без состояния, `call` идёт через `on_shard(0, …)`; экземпляр
на шарде находится через `thread_local`-указатель на тип (без реестра и стирания типа). `from_callback`
строится на потокобезопасной «ручке» цикла (`event_loop::handle()`), переживающей сам цикл: колбэк,
пришедший после остановки, тихо отбрасывается (как `oneshot` в Tokio).

**Tech Stack:** C++26 (GCC 16.2.1, рефлексия P2996, аннотации P3394), модули, корутины `cbot::task`,
шарды `cbot.core` (`on_shard`, `shard_transferable`, `[[=cbot::shard_safe{}]]`).

**Spec:** `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`, часть G (G.1, G.2), а также C.5 (DI:
строка «сервис»), C.8 (что находит сканирование, лог найденного), B.7 (порядок остановки), «Порядок
работ» (4e: «демо-сервис в боте; `from_callback` с внешним потоком»), решение 14 (сервисы по умолчанию —
по экземпляру на шард). Где план расходится со спекой — «Решения исполнителя».

## Для нового исполнителя (читать первым)

**Состояние на момент написания (2026-12-05):** ветка `feat/phase4`, HEAD `fc1de52` (план 4d выполнен и
принят) плюс незакоммиченная работа «inline и LTO» (если её нет в `git log` — она закоммичена позже как
`perf(core): inline the tiny hot functions; CBOT_LTO`). `bot/cbot.db` — в старом формате (без слова
пользователя `migrate_cbot_kv.sql` не запускать).

**Первое действие:** найти первую задачу с неотмеченными шагами, прочитать её «Files» и код, который она
меняет. Перед задачей 1 — полный `lib` + `bot` + `ctest` (`openssl`) — база в «Журнал».

**Окружение:** как в `CLAUDE.md`: `-j12` для `openssl`, `-j8` для санитайзеров, сборки — на
`/mnt/pmb/cbot-build` (не смонтирован — попросить пользователя `sudo mount -o loop
/mnt/windows/nura/pmbootstrap.ext4 /mnt/pmb`); `lib/tools/build.sh <preset>` при сбое ninja после правки
интерфейса модуля; длинные сборки — в фоне; бенчи — `openssl-release`, сравнения только в одном заходе с
`uptime`.

**Подводные камни GCC 16** (`CLAUDE.md`): тела корутин нешаблонных функций — в `.cpp`; именованные
шаблоны-корутины в интерфейсе работают, лямбды-корутины в `.cppm` — нет (шаги `run_steps`, как в
`inject.cppm`); фигурные временные в циклящихся корутинах — ICE; `co_await` в операнде `&&`/`||`/`?:`
аргумента или `co_return` — ждать в именованную переменную; `-Wshadow -Werror` в санитайзерных
пресетах (у ожидающих объектов ядра есть член `h`); функция-член с телом в классе интерфейса — писать
`inline` (P1779); мелкую горячую функцию — телом в интерфейс.

**Карта кода, на который ложатся сервисы:**
- `lib/src/modules/annotations.cppm` — аннотации модулей (`module_t`, `priority`, `disabled`);
  `modules::module_name_of(info)`.
- `lib/src/modules/scan.cppm` — `detail::collect`, `scan_all<Roots...>()` (порядок, дубли имён,
  `expect_modules`), `scan<Roots...>()`, `scan_entities<Roots...>()` (образец для сервисов).
- `lib/src/modules/rules.cppm` — `rules_error<M>()`: проверки модуля при компиляции.
- `lib/src/modules/inject.cppm` — `shard_env`, `shard_set<Roots...>`: `dependency_order`, `make<M>()`,
  `resolve<P>(owner)` (таблица DI), `start()`/`stop()`, `config<M>()` (проверка секции рефлексией).
- `lib/src/modules/app.cppm` — `cbot::app<Roots...>::install()` (`hooks_.start/stop`, `provide<T>`);
  `lib/src/testing/harness.cppm` — то же для стенда.
- `lib/src/app/bot.cpp` — порядок остановки шардов: шард 0 останавливается последним (`p.all_acked`);
  жёсткая остановка — `detail::unstoppable(hooks_.stop(i))`.
- `lib/src/core/loop.cppm/.cpp` — `event_loop::post` (потокобезопасно), `offload` (образец ожидающего
  объекта с общим состоянием), `sleep_awaiter`, `t_current`; `lib/src/core/shard.cppm` —
  `on_shard(n, f, args...)` (f без захватов; на своём шарде — прямой вызов), `shard_transferable`,
  `[[=cbot::shard_safe{}]]`; `lib/src/core/gen.cppm` — `every`.
- `lib/src/app/config.cppm` — `config` (`modules` — сырой JSON секции); `config_check.cppm`.

**Соглашения тестов:** `expect`, «N checks, M failed», RED → GREEN; новые цели — `cbot_test(...)` в
`lib/CMakeLists.txt` (`SHARDS` — `_n4`, `CHAOS` — `_chaos1..3`); «не компилируется» —
`cbot_compile_fail(<имя> EXPECT <regex>)` (`tests/compile_fail/<имя>.cpp`).

**Когда остановиться и спросить пользователя:** проба задачи 1 опровергает решение исполнителя 4 или 5;
решение противоречит «Решениям пользователя» спеки фазы 4; для выполнения нужна правка модели отмены
(`CLAUDE.md`, «Cancellation model»).

## Проверенные факты (2026-12-05)

**В коде (HEAD `fc1de52`):**
- Уже есть из G.2: `offload`, `every` (`core/gen.cppm`), `timeout`, `when_any`, `when_all`, `scope`,
  `channel<T>` (`core/sync.cppm`), `async_generator<T>`. Нет: `from_callback`, `sleep_until`,
  аннотаций `service`/`single`, `remote<S>`.
- `shard_transferable` отвергает указатели и указатели на члены (`core/shard.cppm:188, 247`: «is a
  pointer»); `[[=cbot::shard_safe{}]]` на типе пропускает его без разбора полей.
- `on_shard` на своём шарде вызывает функцию прямо (`core/shard.cppm:494`).
- У `event_loop` нет ручки, переживающей цикл: `offload` держит сырой `event_loop*` и потому блокирует
  разрушение кадра до конца задания (`core/loop.cppm`, `offload::awaiter::~awaiter`). Для колбэка,
  который может не прийти никогда, так нельзя.
- Шард 0 останавливается последним: остальные шарды закрывают диспетчер, задания, модули и менеджеры и
  подтверждают (`app/bot.cpp`, `p.all_acked`), только потом шард 0 — свои.

**Пробы, обязательные в задаче 1 (до кода; записать в «Журнал»):**
- П1: структура `[[=cbot::shard_safe{}]] method_ref<S, R, A...> { R (S::*m)(A...); }` проходит
  `shard_transferable` и передаётся аргументом `on_shard` с шарда 1 на 0 (`lib/tools/probes/phase4e/`).
- П2: `template <class S> inline thread_local S* t_service = nullptr;` в интерфейсе модуля (модульная
  связь, не экспортирована) читается экспортированной `inline`-функцией из импортирующего модуля, а
  запись на одном потоке не видна на другом (две нити).

**Источники (перечитаны 2026-12-05, через API GitHub):**
- Tokio `oneshot` (`tokio/src/sync/oneshot.rs`): `send` не асинхронный — «can be used anywhere… from
  non-async code»; получатель закрыт — `send` возвращает значение ошибкой; «If the sender is dropped
  without sending, the receiver will fail with `RecvError`». Образец `from_callback`: `resume` —
  отправитель, ожидающий — получатель.
- Seastar `alien::run_on` / `submit_to` (`include/seastar/core/alien.hh`): из чужого потока —
  сообщение в очередь шарда; `run_on` требует `nothrow` и `void`, результат — через `submit_to`
  (`std::future`). У нас чужой поток не ждёт результата: он только будит ожидающую корутину.
- Orleans / Dapr (см. план 4d): один экземпляр с очередью вызовов — аналог одиночного сервиса;
  обращение к нему — сообщение на его поток (`remote<S>::call` = `on_shard(0, …)`).

## Решения исполнителя (на проверку пользователю)

1. **`run()` без `std::stop_token`.** Спека G.1 пишет `run(std::stop_token stop)`. Модель отмены
   библиотеки — «stopped» (P2300): остановленная корутина не возобновляется, очистка — через
   `detail::unstoppable` (`CLAUDE.md`); `std::stop_token` библиотека не использует (свой однопоточный
   токен). Поэтому `task<void> run()`: при остановке бота задача `run` отменяется в ближайшей точке
   приостановки, как обработчик. `run(std::stop_token)` — ошибка компиляции с подсказкой.
2. **Сервис не зависит от модулей** (параметр-модуль в конструкторе сервиса — ошибка компиляции):
   сервисы создаются раньше модулей и останавливаются позже. Сервис может зависеть от сервисов (цикл —
   ошибка компиляции), менеджеров, ролей, `tg::api&`, `bot_base&`, `const S::config&`, `provide<T>`.
3. **Конфиг сервиса — `"services": {"<name>": {...}}`** (отдельно от `"modules"`), проверяется так же
   (`check_config`, `CBOT__SERVICES__<NAME>__<FIELD>`). Выключить сервис конфигом нельзя (нет
   `"enabled"`): модуль без своего сервиса не создать. Имена сервисов и модулей уникальны вместе.
4. **`remote<S>` — объект без состояния**, `call(&S::f, args...)` — `on_shard(0, …)`; указатель на метод
   едет в структуре `[[=cbot::shard_safe{}]]` (проба П1), написание спеки сохраняется. Метод вызывается
   через указатель (косвенный вызов на межшардовом пути ~1,8 мкс — не горячий путь). Аргументы и результат
   — `shard_transferable` (проверка при компиляции, текст ошибки `on_shard`). Вызов, когда одиночного
   сервиса уже нет (жёсткая остановка), — `cbot::error("service 'mailer' is stopped")` вызывающему.
5. **Экземпляр сервиса на шарде — `thread_local`-указатель на тип** (`t_service<S>`, проба П2): его ставит
   набор шарда при создании и снимает при разрушении. Доступ из простого API: `cbot::service<S>()` →
   `S&` (сервис шарда; нет — `cbot::error`), одиночный — `cbot::remote<S>{}` (можно создать где угодно).
   `S&` для одиночного сервиса и `remote<S>&` для сервиса шарда — ошибки компиляции с подсказкой.
6. **`from_callback<R>(start)`**: `start(resume)` вызывается сразу, на потоке ожидающего; `resume` —
   копируемый объект: `resume(value)` (для `R = void` — `resume()`) и `resume.fail(std::exception_ptr)`
   с любого потока, возвращают `bool` — доставлено ли (`false`: уже вызывали, ожидающий остановлен, цикла
   нет). Последняя копия `resume` уничтожена без вызова — ожидающий получает `cbot::error("from_callback:
   the callback was dropped without being called")` (`RecvError` Tokio, `broken_promise`). Ожидание
   останавливаемо (отмена/таймаут): позднее значение отбрасывается. Возобновление — всегда через
   `post` цикла, на его потоке (никогда внутри чужого потока).
7. **`event_loop::handle()` → `loop_handle`** (копируемый, `post(fn) -> bool`, потокобезопасный): общий
   «якорь» (мьютекс + `event_loop*`), который `~event_loop` обнуляет под мьютексом; `post` после этого
   возвращает `false`. Нужен `from_callback`; `offload` не меняется.
8. **`sleep_until(clock::time_point)`** — ожидающий объект, `sleep(tp - now())` (прошедший срок — `yield()`).
9. **Лог при старте** (C.8): «found N module(s): …, M service(s): … (single: …), K entit(ies): …» на шарде 0.

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски; коммиты с
  `Co-Authored-By`-строкой из системной подсказки; не пушить; субагентов не запускать.
- Сервисы — без базового класса и регистрации: аннотация, DI конструктором, проверка при компиляции
  (G.1, C.8); по умолчанию — по экземпляру на шард (решение пользователя 14).
- Нет стирания типов и виртуальных вызовов на путях `cbot::service<S>()` и вызова метода сервиса шарда.
- `remote<S>::call`: аргументы и результат `shard_transferable` (B.3a), проверка при компиляции.
- Порядок остановки (B.7): модули → сервисы (отмена `run`, `stop()`) → менеджеры → хранилище.
- Санитайзеры — критерий приёмки: ASan, UBSan, LSan, TSan (N = 1 и 4), hardened — 0 отчётов.

## Review Focus

1. Колбэк `from_callback` приходит из чужого потока **после** остановки бота (цикл разрушен) — ни UAF,
   ни зависания; `resume` возвращает `false` (задача 1: тест с разрушенным циклом под ASan/TSan).
2. Колбэк вызван дважды или не вызван вовсе (копии `resume` уничтожены) — второй вызов `false`, ожидающий
   получает ошибку, а не висит вечно (задача 1).
3. Модуль шарда 3 при остановке бота вызывает `remote<S>` одиночного сервиса — шард 0 к этому моменту ещё
   держит сервис (нормальная остановка) или вызывающий получает `cbot::error` (жёсткая) (задача 4).
4. `run()` сервиса пишет в хранилище при отмене (`detail::unstoppable`) — хранилище ещё открыто (задача 5).
5. 10³ одновременных `remote<S>::call` с 4 шардов — состояние сервиса трогает только поток шарда 0, итог
   точный (задача 4, TSan).

---

### Task 1: ядро — `loop_handle`, `from_callback`, `sleep_until`

**Files:** Create `lib/src/core/callback.cppm` (модуль `cbot.core.callback`, реэкспорт из `cbot.core`),
`lib/tools/probes/phase4e/` (пробы П1, П2, `README.md`); Modify `lib/src/core/loop.cppm/.cpp`
(`loop_handle`, `handle()`, `sleep_until`), `lib/src/core/core.cppm`, `lib/CMakeLists.txt`; Test
`lib/tests/test_callback.cpp` (`cbot_test(test_callback SHARDS CHAOS)`).

**Interfaces — Produces:**
```cpp
class loop_handle { public: bool post(std::move_only_function<void()> fn) const; };  // false: the loop is gone
loop_handle event_loop::handle();
template <class R> class resume_fn {  // copyable; any thread
 public:
  bool operator()(R v) const;            // R = void: bool operator()() const
  bool fail(std::exception_ptr e) const;
};
template <class R, class F> task<R> from_callback(F start);   // start(resume_fn<R>) runs at once
[[nodiscard]] detail::sleep_awaiter sleep_until(clock::time_point tp) noexcept;
```

- [x] **Шаг 1: пробы П1, П2** (`lib/tools/probes/phase4e/`, команды в `README.md`, как
  `probes/phase4/`). Итог — «Журнал»; опровергнута — стоп и вопрос (решения 4, 5).
- [x] **Шаг 2: RED** `test_callback`: значение из `std::thread` через 10 мс — получено, корутина
  продолжилась на потоке цикла (`std::this_thread::get_id()` до и после равны); `R = void`; `resume`
  внутри `start` до приостановки — значение; `fail(make_exception_ptr(std::runtime_error("x")))` —
  исключение «x»; второй вызов — `false`; все копии `resume` уничтожены без вызова — `cbot::error` с
  «dropped without being called»; `timeout(10ms, from_callback<int>(…))` при `resume`, сохранённом в
  нити, — `timeout_error`, позднее `resume(1)` из нити → `false`; цикл разрушен, затем `resume(1)` из
  нити → `false` (ASan: нет UAF); N = 4: ожидание на шарде 2, колбэк из чужой нити — продолжение на
  потоке шарда 2. `sleep_until(now() + 20ms)` — прошло ≥ 20 мс; прошедший срок — сразу.
- [x] **Шаг 3: GREEN.** Состояние — `shared_ptr` (значение/исключение, `handle` цикла, `h`, флаги
  `delivered` (атомарный обмен — один победитель), `abandoned` (только поток цикла)); счётчик живых
  `resume` — отдельный `shared_ptr<token>`, деструктор последнего без доставки — `fail(dropped)`. Коммит
  `feat(core): from_callback, loop_handle, sleep_until`.

### Task 2: сервисы — аннотации, сканирование, проверки

**Files:** Modify `lib/src/modules/annotations.cppm` (`service_t`, `service("name")`, `single_t`,
`single`), `lib/src/modules/scan.cppm` (сервисы под корнями и транзитивно из конструкторов),
`lib/src/modules/rules.cppm` (`service_error<S>()`); Test `lib/tests/test_modules.cpp` (раздел
«services»), `lib/tests/compile_fail/service_*.cpp`.

**Interfaces — Produces:**
```cpp
consteval service_t service(std::string_view name);   // [[=cbot::service("mailer")]]
inline constexpr single_t single{};                    // [[=cbot::single]]
template <auto... Roots> consteval std::span<const std::meta::info> scan_services();  // dependency order
template <class S> consteval std::string_view service_error();   // "" = a valid service
```

- [x] **Шаг 1: RED.** `scan_services<^^ns>()` находит сервисы namespace и сервис вне корней, который
  просит конструктор модуля; порядок — зависимости первыми. `compile_fail`: сервис с обработчиком
  `on::command` («a service has no handlers: make it a module»); класс с `module` и `service`; сервис,
  просящий модуль (решение 2); цикл сервисов; `run(std::stop_token)` (решение 1); одинаковые имена
  модуля и сервиса.
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): services found by the scan, checked at compile time`.

### Task 3: набор шарда — сервисы шарда, жизненный цикл, `cbot::service<S>()`

**Files:** Modify `lib/src/modules/inject.cppm/.cpp` (`shard_set`: сервисы перед модулями, `t_service<S>`,
`run()` в области набора, остановка), `lib/src/app/config.cppm`, `lib/src/app/config_check.cppm`
(секция `services`), `lib/src/modules/app.cppm`, `lib/src/testing/harness.cppm`; Test `test_modules.cpp`.

**Interfaces — Produces:** `template <class S> S& cbot::service();` (сервис этого шарда; нет — `cbot::error`);
`shard_set::start()` — сервисы (конструктор, `start()`, запуск `run()`), затем модули; `shard_set::stop()` —
модули (обратный порядок), затем отмена и ожидание `run()`, `stop()` сервисов (обратный порядок);
параметр `S&` в конструкторе модуля или сервиса — экземпляр шарда.

- [x] **Шаг 1: RED** (стенд `harness`, N = 1 и 4): модуль получает `counter_service&` — тот же объект, что
  `cbot::service<counter_service>()` в его обработчике, на каждом шарде свой; `run()` запущен после
  хранилища (пишет `db.set`), при остановке отменён раньше разрушения хранилища (очистка через
  `detail::unstoppable` пишет — запись видна); журнал вызовов: `ctor(svc) → start(svc) → ctor(mod) →
  start(mod) … stop(mod) → stop(svc)`; `const S::config&` из `"services": {"counter": {"step": 5}}` и
  ошибка с путём `services.counter.step`; лог старта (решение 9).
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): per-shard services: made before modules, run() and stop()`.

### Task 4: одиночный сервис — `[[=cbot::single]]`, `remote<S>`

**Files:** Create `lib/src/modules/remote.cppm` (или в `inject.cppm`, если модуль не нужен отдельно);
Modify `lib/src/modules/inject.cppm`; Test `test_modules.cpp` (N = 4), `compile_fail/service_single_ref.cpp`.

**Interfaces — Produces:**
```cpp
template <class S> class remote {
 public:
  template <class R, class... P, class... A> task<R> call(R (S::*m)(P...), A&&... args);        // R or task<R>
  template <class R, class... P, class... A> task<R> call(task<R> (S::*m)(P...), A&&... args);
};
```

- [x] **Шаг 1: RED** (N = 4): одиночный `visits` создан только на шарде 0 (счётчик конструкторов = 1);
  модуль на каждом шарде получает `remote<visits>&`; 4 × 250 `co_await v.call(&visits::hit)` одновременно
  — итог 1000, `hit` выполнялся только на потоке шарда 0 (запись `std::this_thread::get_id()`); метод,
  возвращающий `task<int>`; аргумент `std::string`; аргумент `std::string_view` — не компилируется (текст
  `on_shard`); `visits&` в конструкторе модуля — не компилируется («take cbot::remote<visits>&»); вызов
  после разрушения сервиса (тест: набор шарда 0 разрушен, вызов с шарда 1) — `cbot::error` «is stopped».
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): single services and remote<S>::call`.

### Task 5: бот — порядок остановки, `provide`, жёсткая остановка

**Files:** Modify `lib/src/app/bot.cpp` (если порядок B.7 требует правки), `lib/src/modules/app.cppm`;
Test `lib/tests/test_modules.cpp` или `test_bot.cpp` (через `fake_bot`/`harness`).

- [x] **Шаг 1: RED.** Нормальная остановка при N = 4: модуль шарда 3 в `stop()` вызывает `remote<visits>` —
  успешно (шард 0 останавливается последним); жёсткая остановка (второй сигнал) — вызов получает
  `cbot::error`, бот завершается, 0 отчётов ASan; `run()` сервиса, ждущий `from_callback`, при остановке
  отменён, позднее значение отброшено.
- [x] **Шаг 2: GREEN.** Коммит `feat(app): services in the bot's start and stop`.

### Task 6: демо-бот и документ

**Files:** Create `docs/services.md` (по-английски); `bot/src/modules/visits.cppm/.cpp` (одиночный сервис
`demo::visits` и команда `/visits` в модуле), `bot/src/modules/square.cppm/.cpp` (сервис шарда с
«внешней библиотекой» — своя нить `std::jthread` с очередью, колбэк; команда `/square 12` →
`from_callback<long>`); Modify `bot/src/modules/demo.cppm`, `bot/tests/test_demo.cpp`,
`bot/config.example.json` (`services`), `CLAUDE.md`.

- [x] **Шаг 1.** `test_demo` (N = 1 и 4): `/visits` трижды от разных пользователей — «Посещений: 3»;
  `/square 12` — «144»; бот собран, `ctest` зелёный; офлайн `unshare -rn` с `config.example.json` и
  `CBOT_TOKEN=1:x` доходит до сети. `docs/services.md`: сервис шарда и одиночный, `remote<S>`, жизненный
  цикл и остановка, `run()` и отмена, `from_callback` (правила `resume`, чужой поток, позднее значение),
  `sleep_until`/`every`. Коммит `feat(bot): demo services; docs/services.md`.

### Task 7: бенч и приёмка

**Files:** Create `lib/bench/bench_services.cpp` (цель в `bench/CMakeLists.txt`); спека фазы 4 («Порядок
работ», 4e), `CLAUDE.md`, память.

- [x] **Шаг 1: бенч** (`openssl-release`, 3 прогона в одном заходе, `uptime`): `service_call_local`
  (`cbot::service<S>().f()`), `remote_call` (N = 4, шард 1 → 0), `from_callback_thread` (колбэк из
  постоянной чужой нити, туда-обратно), рядом — `on_shard` и `offload` того же захода. Цели:
  `service_call_local` = прямой вызов (± 1 нс); `remote_call` ≤ `on_shard` + 10 %;
  `from_callback_thread` ≤ `offload` + 10 %. Не достигнуто — причина в «Журнал», бенч не подгонять.
- [x] **Шаг 2: приёмка H.6.** `openssl`, `openssl-asan`, `openssl-tsan` (с `_n4`), `openssl-hardened`: все
  тесты, 0 отчётов; бот собран, `ctest` зелёный. Спека: строка 4e — «сделано»; `CLAUDE.md` и память.
  Коммит `chore(services): acceptance`.

## Журнал

- 2026-12-05. План написан от кода на `fc1de52` (+ работа «inline и LTO»). Пробы П1, П2 — до кода, в
  задаче 1; решения исполнителя 1–9 — на проверку пользователю.
- 2026-12-05. Пользователь: «план ок, выполняй после приёмки» — план и решения исполнителя 1–9 приняты.
- Задача 1, шаг 1 (2026-12-05). База — приёмка на `80caaf1` («inline и LTO»): `lib` 99/99 в `openssl`,
  `-asan`, `-tsan`, `-hardened`, 0 отчётов; бот 2/2. П1 подтверждена (`probe_4e_method_ref`: результат 5,
  метод выполнен на потоке шарда-владельца; `int (visits::*)(int)` не `shard_transferable`, структура с ним
  и `[[=cbot::shard_safe{}]]` на шаблоне — да: аннотация шаблона действует на его специализации). П2
  подтверждена (`tlvar/`: свой слот на каждой нити, при -O2 ни вызова геттера, ни обёртки TLS). Команды —
  `lib/tools/probes/phase4e/README.md`.
- Задача 1 (2026-12-05). `cbot.core.callback` (реэкспорт из `cbot.core`): `from_callback<R>(start)`,
  `resume_fn<R>`; `loop_handle`/`event_loop::handle()` и `sleep_until` — в `loop.cppm/.cpp`. Ruling: если
  значение уже доставлено (обмен `delivered` выигран), остановка ожидающего его не отбрасывает — значение
  побеждает (как `fired` у `sleep_awaiter`), иначе `resume` вернул бы `true` за отброшенное. Ruling: якорь
  `loop_handle` обнуляется первым делом в `~event_loop` (колбэк во время разборки цикла отбрасывается:
  ожидающие к этому моменту отменены). Аргумент `resume_fn<void>` — через `std::monostate` (параметр типа
  `void` в объявлении члена шаблона класса недопустим). `start`, бросивший исключение, — оно у ожидающего,
  `resume`, отданный им дальше, отвергается. Мутация: без обнуления якоря `loop_handle::post` после
  разрушения цикла возвращает `true` (тест падает; проверка `from_callback` «после цикла» держится ещё и на
  `abandoned` от остановки — два независимых предохранителя). `test_callback` 14 (+ `_chaos1..3`); ASan и
  TSan (с тестами ядра) — 24/24, 0 отчётов.
- Задача 2 (2026-12-05). `service_t`/`service("name")`, `single_t`/`single` (`annotations.cppm`);
  `service_name_of`, `is_single_service`, `service_error<S>()` (`rules.cppm`: имя, не модуль одновременно,
  без обработчиков, без параметра-модуля, `run()` без параметров и `task<>`, `start`/`stop`, изменяемое
  статическое поле, один конструктор); `scan_services<Roots...>()`, `services_error<Roots...>()`
  (`scan.cppm`: под корнями и транзитивно из конструкторов модулей и сервисов, по имени, затем зависимости
  первыми, цикл с путём, имена уникальны вместе с модулями); `cbot::app` проверяет `services_error`.
  `ctor_of`/`params_of` перенесены из `inject.cppm` в экспортированный `detail` файла `scan.cppm` (нужны
  обоим). Тесты сервисов — отдельный `test_services.cpp` (`SHARDS CHAOS`), не раздел `test_modules.cpp`
  (там 610 строк). Найдено: `s != ^^void && …` разбирается как рефлексия типа `void&&` — в `CLAUDE.md`.
  Нарушение порядка TDD: проверки написаны раньше тестов — каждый из 6 `compile_fail` ждёт свой текст
  ошибки (`service_handler`, `service_needs_module`, `service_cycle`, `service_run_token`,
  `service_name_clash`, `service_and_module`); compile_fail 10/10, `test_modules` 72.
- Задача 3 (2026-12-05). `shard_set`: сервисы (`detail::service_slot<S>` — снимает `t_service<S>` при любом
  уходе, в том числе при исключении в конструкторе набора) создаются раньше модулей в порядке
  `scan_services`; параметр-сервис разрешается в экземпляр шарда; `start()` — `start()` и запуск `run()`
  сервисов (область `runs_`, создаётся первым `run()`), затем модули; `stop()` — модули (обратный порядок),
  отмена и ожидание `run()`, `stop()` сервисов (обратный порядок); деструктор сначала разрушает оставшиеся
  кадры `run()`, потом модули, потом сервисы. `cbot::service<S>()` (экспорт, `inline`, `thread_local`
  по пробе П2). Конфиг: поле `services` в `config`, `shard_env::services_json`, `harness_options::
  services_json`; `config<M>()` общий для модулей и сервисов (путь `services.<name>`, без `"enabled"`);
  сообщения DI называют владельца «module 'x'» или «service 'x'». Лог старта `found_report<Roots...>()`
  (`consteval`: `std::meta::info` во время выполнения недоступен) пишет `cbot::app` в `hooks_.prepare`.
  Нарушение порядка TDD: код написан раньше тестов — мутация (отмена `run()` до остановки модулей) даёт 2
  провала (N = 1 и 4). `test_services` 11, `test_modules` 72; полный `lib` 114/114; ASan и TSan (`test_services`,
  `test_modules` с `_n4`/`_chaos`) — 6/6, 0 отчётов. Под UBSan `string_view::contains`/`==` в `static_assert` по
  строке `define_static_string` — не константное выражение: в тесте посимвольные `has`/`same`.
- Задача 4 (2026-12-05). `cbot::remote<S>` и `modules::detail::method_ref<S, M>`
  (`[[=cbot::shard_safe{}]]`, проба П1) — в `inject.cppm` (рядом с `t_service`); `scan.cppm` узнаёт параметр
  `remote<S>&` по имени шаблона (определить `remote` в модуле сканирования нельзя: ему нужен набор шарда).
  Ruling (уточняет решение 4): одна перегрузка `call(M m, A... args)` для любого указателя на метод —
  неконстантного и константного, результат `R`, `void` или `task<R>`; аргументы по значению и переносятся
  (`std::string_view` — ошибка `on_shard`). Одиночный сервис создаётся только на шарде с `shard_env::shard
  == 0`. `S&` одиночного и `remote<S>&` сервиса шарда — `static_assert` в `resolve` с подсказкой. Найдено:
  `^^typename T::service_type` — рефлексия псевдонима, у него нет аннотаций: `service_name_of` и
  `is_single_service` снимают псевдоним (`dealias`). Мутация «одиночный на каждом шарде» — провал при N = 4.
  `test_services` 22 (N = 1 и 4: 4 × 250 одновременных вызовов — точный итог, методы только на шарде 0),
  compile_fail 12 (`service_single_ref`, `service_remote_view`). Полный `lib` 116/116; ASan и TSan — 6/6, 0 отчётов.
  Сборка TSan `test_services.cpp` споткнулась о известное `-Wuninitialized` в созданном компилятором
  обработчике контрактов (как `fake_bot.cpp`): тот же `-Wno-error=uninitialized` на файл.
- Задача 5 (2026-12-05). Ruling: `bot.cpp` не меняется — порядок B.7 там уже нужный: шарды 1..N−1
  закрывают диспетчер, задания, модули и сервисы (`hooks_.stop`), менеджеры и подтверждают, шард 0 —
  последним; жёсткая остановка отменяет все шарды сразу, вызов исчезнувшего одиночного сервиса —
  `cbot::error` (тест задачи 4). Тест бота целиком через `run()` офлайн невозможен (нужна сеть), поэтому
  стенд `harness` теперь останавливается так же, как бот: сначала шарды 1..N−1, потом шард 0
  (`stop_shard`). Тест: модуль каждого шарда в `stop()` вызывает одиночный `tally` — успешно на всех (N = 1
  и 4); `run()` сервиса шарда 0, ждущий `from_callback`, отменён при остановке, позднее `resume(1)` —
  `false`. Мутация «шард 0 первым» — провал при N = 4. `test_services` 30; полный `lib` 115/116 — упал
  `test_http_client_net` (метка `network`, настоящая сеть), при повторе прошёл; ASan и TSan (`test_services`,
  `test_modules`, `test_manager`) — 11/11, 0 отчётов.
- Задача 6 (2026-12-05). Демо: `demo::visits` (одиночный) и модуль `guests` (`/visits`; имя модуля не
  `visits` — имена модулей и сервисов общие), `demo::squarer` (сервис шарда над `square_lib` — своя нить с
  очередью и колбэком) и модуль `math` (`/square 12` → «12² = 144» через `from_callback`). `test_demo` 24
  (N = 1 и 4); офлайн `unshare -rn` с `config.example.json` и `CBOT_TOKEN=1:x` доходит до сети, в логе —
  «found 4 module(s): counter, guests, math, signup; 2 service(s): squarer, visits (single); 1 entit(ies)».
  `config.example.json` — пустая секция `services`; `docs/services.md`; `CLAUDE.md`.
- Задача 7 (2026-12-05). `bench_services` (`openssl-release`, 3 прогона в одном заходе, нагрузка ~5):
  `service_call_local` 0,49–0,52 нс против прямого вызова 0,24–0,29 (цель ± 1 нс — ✓, разница — чтение
  TLS); `remote_call` (4 шарда, 1 → 0) 1803–2020 нс против `on_shard` 1886–1902 (≤ +10 % — ✓);
  `from_callback_thread` 7665–8003 нс против `offload` 8260–8838 (✓, быстрее). Приёмка H.6: `openssl`,
  `openssl-asan`, `openssl-tsan`, `openssl-hardened` — 116/116 каждый (с `_n4`, `_chaos1..3`), 0 отчётов;
  бот собран, `ctest` 2/2.
