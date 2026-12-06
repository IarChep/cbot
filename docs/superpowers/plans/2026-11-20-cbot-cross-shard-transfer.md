---
description: "`shard_safe`, `frozen<T>`, `foreign<P>` (спека B.3a); view-аргумент `on_shard` — ошибка компиляции; сделано 2026-11-21."
status: done
---

# Передача «опасных» типов между шардами — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом.

**Goal:** через `on_shard`/`post_to_shard` можно безопасно передавать (1) типы, за которые ручается
пользователь (`[[=cbot::shard_safe]]`), (2) представления (`string_view`, `span`) — они копируются
автоматически, (3) общие неизменяемые объекты (`frozen<T>`), (4) дескрипторы объектов, которые
остаются на своём шарде (`foreign<P>`). Всё проверяется при компиляции; горячий путь `on_shard`
для обычных аргументов не меняется.

**Architecture:** всё в `cbot.core.shard` (`lib/src/core/shard.cppm`, шаблоны — в интерфейсе, тела
корутин — именованные шаблоны, без лямбд-корутин). Проверки — `consteval`-функции рядом с
`shard_offender`.

**Tech Stack:** C++26, GCC 16.2.1 (`-freflection`), модули; `is_mutable_member`, `is_final_type`,
`is_polymorphic_type` (пробы 2026-11-20 и `lib/tools/probes/phase4/transfer.cpp`).

**Spec:** `docs/superpowers/specs/2026-11-20-cbot-cross-shard-transfer-research.md` (прецеденты и
дизайн, разделы 3–4) и `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`, B.3 / B.3a.

## Решение пользователя (2026-11-20, не переспрашивать)

Делать все четыре механизма: `shard_safe`, материализация представлений, `frozen<T>`, `foreign<P>`.
Перенос сокетов и межшардовый канал — не в этом плане (4d/4e).

## Решение пользователя (2026-11-21, после выполнения)

Копия представления — явная, как раньше: «пусть копия будет явной». Механизм задачи 2 (неявная
копия `string_view`/`span`, концепт `shard_argument`) удалён. Представление в аргументе
`on_shard`/`post_to_shard` — ошибка компиляции, текст подсказывает `std::string(sv)` и `freeze()`.
Замер перед решением: копия библиотекой стоила столько же, сколько ручная (`std::string(64)` ~1 895 нс,
`string_view(64)` ~1 865 нс на круговой вызов); довод — видимость O(n) в месте вызова.

## Порядок и поправки ревью (2026-11-20, вечер) — читать до начала

**Порядок:** этот план выполняется **после** `docs/superpowers/plans/2026-11-20-cbot-core-stopped-speed.md`.
Там отмена становится сигналом «stopped» (P2300), а `cancelled` остаётся только исключением
синхронных границ (`loop.run`, `shards::run`). Везде ниже «отменён → `cancelled`» читать как
«остановлен» (проверка — `stopped_as_optional`).

Ревью: `docs/superpowers/reviews/2026-11-20-cbot-session-review.md`. Поправки вписаны в задачи:
- задача 2 (П4): изменяемый `std::span<T>` не копировать — он остаётся ошибкой компиляции;
- задача 3:
  - (Н5) вложенный `shared_ptr<const U>` запрещён: из разделяемого внутри `frozen` — только `frozen<U>`;
  - (П5) правило «`final` или не полиморфный» — только для того, что за указателем (`unique_ptr<const U>`);
- задача 4:
  - (Н4) `with` принимает только синхронную `fn`;
  - (П6) порядок разрушения при остановке шардов.

## Валидация 2026-11-21 — читать до начала

- **Источники исследования** (`specs/2026-11-20-cbot-cross-shard-transfer-research.md`) скачаны
  заново, все ссылки отвечают 200. Утверждения сверены по первоисточникам:
  - Pony: `tag` — только идентичность и асинхронный вызов, `Sendable ⇔ iso/val/tag`;
  - Seastar `sharded.hh`: проверка шарда только в `check_shard()` под `SEASTAR_DEBUG_SHARED_PTR`;
    разрушение через `smp::submit_to` / `run_in_background`; `copy()` — `submit_to` владельцу;
  - Dart: поля функционального типа — проверка захватов при выполнении;
  - Kotlin/Native: заморозка устарела и всегда выключена, старый менеджер удалён в 1.9.20;
  - Rust: `impl<T, A> Send for Arc<T, A> where T: Sync + Send`;
  - Glommio: `shared_channel` — SPSC без блокировок, есть сетка каналов;
  - Orleans, Erlang, Nim (`isolate`, RFC 244 «'isolated' data for Nim»), Swift (`@unchecked
    Sendable`, `sending`), MSR, Redpanda (#1204, #1814, PR #1182).
  Таблица прецедентов верна; поправка Н8 о цитате Redpanda уже внесена.
- **Проба** `lib/tools/probes/phase4/transfer.cpp` (GCC 16.2.1, `-freflection`), всё выполняется:
  - аннотация на шаблоне класса видна у специализации (`annotations_of_with_type(^^boxed<int>, …)`);
  - `is_mutable_member`, `is_polymorphic_type`, `is_const_type` у аргумента шаблона;
  - функция называется **`is_final_type`** (в Tech Stack было `is_final`; исправлено).
- **Задача 4, П6 — дополнение.** После цикла `while (drained_ < n_) poll(1ms)` нужна ещё одна выборка
  входящих (`loop->poll(0ms)`). Сообщение, отправленное прямо перед последним `fetch_add`, видно
  (seq_cst), но цикл мог выйти, не забрав его. Для `destroy_all` по loop нужен открытый метод
  `event_loop::destroy_tasks()`. Ту же работу сейчас делает `~event_loop`; вынести её туда.
- **Состояние.** План stopped выполнен до задачи 5c включительно; его приёмка (задача 6) отложена
  решением пользователя. Модель «stopped» уже в коде, поэтому «отменён» ниже читать как «остановлен».

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски.
- Тела корутин — именованные шаблоны в интерфейсе или `.cpp`; лямбды-корутины в интерфейсе
  запрещены (GCC 16 «Bad file data»).
- Сборки — под `/mnt/pmb/cbot-build`, `-j4`; прерванная сборка → `--target clean` пресета.
- Ошибка проверки — `static_assert` с текстом, называющим поле (как у `shard_transferable`).
- Горячий путь: `bench_core` (`on_shard round trip`) не хуже вне шума (медиана из 5, `taskset -c 3`).
- Приёмка каждой задачи: `openssl` зелёный; в конце — H.6 (asan, tsan, hardened, 0 отчётов).

## Review Focus

1. `foreign` разрушается на чужом шарде, пока владелец останавливается — ожидаемо: объект разрушен
   один раз, без утечки и use-after-free → задача 4.
2. Корутина на удалённом шарде хранит параметр `string_view` дольше одного `co_await` — ожидаемо:
   копия живёт до конца вызова → задача 2.
3. `frozen<T>` с `unique_ptr<U>` (неглубокий `const`), с `unique_ptr<const Base>` полиморфного
   не-`final` `Base` или с `shared_ptr<const U>` (тот же объект может держать другой владелец как
   `shared_ptr<U>`) — ожидаемо: ошибка компиляции → задача 3.
4. `foreign::with` у остановленного вызывающего — ожидаемо: вызывающий остановлен, объект цел,
   следующий `with` работает → задача 4. Удаление, отправленное домой, не обгоняет `with`: `fn`
   синхронная (Н4).
6. `foreign` в задаче, которую разрушает остановка шардов (`~event_loop`), — ожидаемо: объект
   разрушен на своём шарде (П6) → задача 4.
5. Один `frozen` читают 4 шарда одновременно — ожидаемо: 0 отчётов TSan → задача 3.

---

### Task 1: `[[=cbot::shard_safe]]`

**Files:** Modify `lib/src/core/shard.cppm` (`struct shard_safe {};`, проверка в `shard_offender`); Test: `lib/tests/test_transfer.cpp` (новый, `cbot_test(test_transfer CHAOS)`)

- Produces: тип с аннотацией `[[=cbot::shard_safe{}]]` — `shard_transferable` без проверки полей
  (пользователь ручается, что тип потокобезопасен сам).

- [x] **Step 1: Тест:** `struct [[=cbot::shard_safe{}]] counter { std::atomic<int>* p; std::mutex* m; };`
  → `static_assert(shard_transferable<counter>)`; та же структура без аннотации →
  `static_assert(!shard_transferable<...>)`; `on_shard(1, [](counter c) { ... }, counter{...})` при
  2 шардах выполняется. Ещё (ревью 2026-11-21, П3): `static_assert(!shard_transferable<cbot::stop_token>)`.
  После шага 7 плана stopped токен — невладеющий однопоточный указатель на источник. Его должно
  отвергнуть закрытое поле-указатель; если `shard_offender` закрытых полей не видит, это ошибка.
- [x] **Step 2:** Не компилируется / падает. **Step 3:** Реализовать (проверка аннотации — сразу
  после `remove_cv`, до остальных правил). **Step 4:** Зелёный.
- [x] **Step 5: Commit** `feat(core): [[=cbot::shard_safe]] opt-in for self-synchronised types`.

### Task 2: Представления в аргументах копируются автоматически

**Files:** Modify `lib/src/core/shard.cppm` (`on_shard`, `post_to_shard`, `serve_call`, `run_posted`); Test: `lib/tests/test_transfer.cpp`

**Interfaces:**
- Produces: `detail::owned_t<A>` — `std::string_view` → `std::string`, `std::span<const T>` →
  `std::vector<T>`, иначе `A`. Изменяемый `std::span<T>` **не** копируется и остаётся ошибкой
  компиляции (ревью, П4): функция может писать в него и рассчитывать, что вызывающий увидит запись;
  текст ошибки — «pass std::span<const T> or an owning type». Аргумент сохраняется в сообщении как
  `owned_t<A>` (проверка `shard_transferable` — на `owned_t<A>`), и `f` вызывается с ним как с
  **lvalue** (представление указывает в кадр `serve_call`/`run_posted`, который живёт до конца `f`);
  прочие аргументы — как сейчас, перемещением.
- То же на пути «тот же шард» и при N = 1: копия делается всегда (поведение не зависит от N).
- Результат `R` — по-прежнему без представлений.

- [x] **Step 1: Тесты** (2 шарда):
  - `views_are_copied`: `std::string local = "hello"`; `co_await on_shard(1, [](std::string_view s) -> task<std::size_t> { co_await sleep(5ms); co_return s.size(); }, std::string_view(local))` → 5.
  - `view_outlives_caller_buffer`: `post_to_shard(1, f, std::string_view(*buf))`, где `f` спит 10 мс и читает `s`; `buf` (unique_ptr<std::string>) разрушается сразу после `post_to_shard` → `f` видит прежние данные (под ASan — без отчёта).
  - `span_is_copied`: `std::vector<int> v{1,2,3}` → `on_shard(1, [](std::span<const int> s) { return s[0] + s[2]; }, std::span<const int>(v))` → 4.
  - `static_assert`: `on_shard` с `std::string_view` в результате не компилируется (проверка остаётся).
  - `static_assert`: аргумент `std::span<int>` (изменяемый) не компилируется (П4).
- [x] **Step 2:** Не компилируются. **Step 3:** Реализовать. **Step 4:** Зелёные; `bench_core`
  `on_shard` до/после → «Журнал».
- [x] **Step 5: Commit** `feat(core): on_shard copies string_view and span arguments for the callee`.

### Task 3: `frozen<T>` и `freeze`

**Files:** Modify `lib/src/core/shard.cppm`; Test: `lib/tests/test_transfer.cpp`

**Interfaces:**
- Produces:
  ```cpp
  template <class T> concept freezable = /* detail::freeze_offender(^^T).empty() */;
  template <class T> class frozen {   // [[=cbot::shard_safe]]: library-vouched
   public:
    const T& operator*() const noexcept; const T* operator->() const noexcept; const T& get() const noexcept;
    std::size_t use_count() const noexcept;
  };
  template <class T> requires (!std::is_lvalue_reference_v<T>)
  frozen<std::remove_cvref_t<T>> freeze(T&& v);   // static_assert(freezable<...>, text naming the field)
  ```
  Внутри — `std::shared_ptr<const T>`.
- Produces: `detail::freeze_offender(info)` — «почему тип нельзя заморозить» (`""` — можно):
  - `shard_safe` → можно;
  - арифметика, enum → можно; указатель, ссылка, указатель на член → нельзя;
  - `shard_local` → нельзя; `string_view`, `span`, `reference_wrapper`, `weak_ptr` → нельзя;
  - `frozen<U>` → можно;
  - `std::shared_ptr<U>` → нельзя, **и с `const U` тоже** (ревью, Н5): `freeze` забирает единственного
    владельца `T`, но не объекта за `shared_ptr`; тот же объект может держать другой владелец как
    `shared_ptr<U>` и менять его. Разделяемое внутри `frozen` — только `frozen<U>`;
  - `std::unique_ptr<U>` — только если `U` `const` и замораживаем (у `const unique_ptr` указуемое
    изменяемо — неглубокий `const`); за указателем может стоять наследник, поэтому `U` ещё и
    `final` или не полиморфный (правило Dart);
  - стандартные владеющие контейнеры (список `by_arguments` из `shard_offender`, кроме `unique_ptr`) —
    по аргументам шаблона;
  - класс: `mutable`-поле → нельзя; базы и поля — рекурсивно. Правило «`final` или не полиморфный»
    к самому `T` и полям-значениям **не** применять (ревью, П5): `freeze(T&&)` строит объект ровно
    типа `T`, лишнее срезается; иначе будет отвергнут, например, класс с виртуальным деструктором;
  - `std::function`, `std::move_only_function`, `std::copyable_function` — нельзя (оказываются нельзя
    и по полям; тест это фиксирует).
- `frozen<T>` переносим между шардами (`shard_safe`), копия — атомарный счётчик.

- [x] **Step 1: Тесты:**
  - `static_assert(freezable<...>)` для `int`, `std::string`, `std::map<std::string, std::vector<int>>`,
    `struct cfg { std::string name; std::vector<int> ids; std::optional<std::string> note; }`,
    `frozen<cfg>` внутри структуры, `std::unique_ptr<const cfg>`, `final`-класс с виртуальной
    функцией, не-`final` класс с виртуальным деструктором (П5);
  - `static_assert(!freezable<...>)` для `struct { mutable int c; }`, `struct { int* p; }`,
    `struct { std::string_view v; }`, `std::unique_ptr<const Base>` с полиморфным не-`final` `Base`,
    `std::unique_ptr<int>`, `std::shared_ptr<int>`, `std::shared_ptr<const cfg>` (Н5),
    `std::function<void()>`, типа с `[[=cbot::shard_local]]`;
  - `frozen_read_by_four_shards`: `freeze(cfg{...})` на шарде 0 → `on_shard` каждому из 3 шардов,
    каждый 10⁴ раз читает поля и возвращает сумму → суммы верны (под TSan — 0 отчётов);
  - `frozen_destroyed_once`: тип со счётчиком деструкторов; копии раздаются 4 шардам и
    разрушаются там → деструктор один раз, после последней копии.
- [x] **Step 2:** Не компилируются. **Step 3:** Реализовать. **Step 4:** Зелёные.
- [x] **Step 5: Commit** `feat(core): frozen<T> — deeply immutable values shared by every shard`.

### Task 4: `foreign<P>`

**Files:** Modify `lib/src/core/shard.cppm`; Test: `lib/tests/test_transfer.cpp`, `lib/tests/test_contracts.cpp`

**Interfaces:**
- Produces:
  ```cpp
  template <class P>   // std::unique_ptr<T> or std::shared_ptr<T>; T: anything
  class foreign {      // [[=cbot::shard_safe]]: the object never leaves its home shard
   public:
    explicit foreign(P p);                       // home = shard_id()
    foreign(foreign&&) noexcept; foreign& operator=(foreign&&) noexcept;  // the old object goes home to die
    ~foreign();                                  // on another shard: the object is destroyed at home
    std::size_t home() const noexcept;
    explicit operator bool() const noexcept;
    element_type& get() const pre(home() == shard_id());   // at home only
    // fn(T&, args...) on the home shard; fn must not capture and must be synchronous (no task:
    // a suspended fn could be overtaken by the delete sent home); args and the result are shard_transferable
    template <class F, class... A> auto with(F fn, A... args) const -> task<R>;
    task<foreign> copy() const requires /* P is shared_ptr */;   // a new handle, made at home
  };
  template <class P> foreign<P> make_foreign(P p);
  ```
- Разрушение на чужом шарде: `P` уходит домой внутренним `shards::send` (не через проверку
  `shard_transferable` — объект там и создавался) и разрушается там. Если шардов уже нет (после
  `shards::run`) — разрушается на месте.
- `with` на домашнем шарде — прямой вызов; иначе `on_shard(home, ...)` с адресом объекта числом.
- `with` — только синхронная `fn`; `static_assert`, что результат не `task`, как у
  `shared<T>::with` (ревью, Н4). Почему: очереди между шардами упорядочивают начало заданий, но не их
  окончание. Приостановленный на домашнем шарде `with` может обогнать удаление, которое отправил
  `~foreign` разрушенного вызывающего, — use-after-free. Асинхронная работа с объектом — на домашнем
  шарде через `get()`.
- Остановка шардов (ревью, П6): сейчас оставшиеся кадры разрушаются в `~event_loop` после барьера,
  когда шарды уже не обслуживают входящие очереди, и удаление, отправленное домой оттуда, никто не
  выполнит. В `shards::shard_main` после срока ожидания (5 с) разрушать оставшиеся задачи
  (`destroy_all` всех областей loop) **до** `drained_.fetch_add`, пока все шарды ещё обслуживают
  входящие очереди. Так поступает и Seastar: `foreign_ptr::destroy` → `run_in_background`, которую
  рантайм дожидается.

- [x] **Step 1: Тесты** (4 шарда, `CHAOS`):
  - `with_runs_at_home`: `foreign` создан на шарде 2; `with` с шарда 0 → внутри `fn`
    `shard_id() == 2`, результат вернулся на шард 0;
  - `destroyed_at_home`: тип пишет `std::this_thread::get_id()` в деструкторе; дескриптор
    разрушается на шарде 3 → поток шарда 2;
  - `move_assign_sends_old_home`: присваивание на шарде 1 разрушает старый объект на его шарде;
  - `copy_shared`: `foreign<std::shared_ptr<T>>::copy()` с шарда 0 → новый дескриптор, тот же объект, `use_count` вырос;
  - `with_stopped_caller`: вызывающий остановлен во время `with` (`fn` блокирует домашний шард 20 мс
    через `sleep_for`) → вызывающий остановлен (`stopped_as_optional` → `nullopt`); следующий `with`
    работает;
  - `with_async_fn_rejected`: `static_assert`: `fn`, возвращающая `task`, не компилируется (Н4);
  - `foreign_in_task_destroyed_by_shard_stop` (П6): задача на шарде 1 держит `foreign` с домом на
    шарде 2 и спит час; `shards::stop()` → деструктор объекта выполнился на потоке шарда 2;
  - `test_contracts`: `get()` на чужом шарде в подпроцессе → выход ≠ 0 и «contract violated».
  - `static_assert(shard_transferable<foreign<std::unique_ptr<net::tcp_socket>>>)`.
- [x] **Step 2:** Не компилируются. **Step 3:** Реализовать. **Step 4:** Зелёные, `openssl-tsan` и
  `openssl-asan` для `test_transfer*` — 0 отчётов.
- [x] **Step 5: Commit** `feat(core): foreign<P> — a handle to an object that stays on its shard`.

### Task 5: Спека, документация, приёмка

**Files:** Modify `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md` (раздел B.3a по
исследованию), `lib/src/core/shard.cppm` (комментарий-обзор «как передать X между шардами»), `CLAUDE.md` (строка в «Where things stand»)

- [x] **Step 1:** Раздел B.3a: таблица «что передаётся и как» (владеющее значение / `frozen` /
  `foreign` / `shared<T>` / `shard_safe` / представления), ссылка на исследование.
- [x] **Step 2:** H.6: `openssl`, `openssl-asan`, `openssl-tsan`, `openssl-hardened` — всё зелёное,
  0 отчётов; бот: сборка + `ctest`; `bench_core` → «Журнал».
- [x] **Step 3: Commit** `docs+chore: cross-shard transfer accepted (spec B.3a)`.

---

## Журнал

(даты, числа замеров, отклонения от плана и почему)

- 2026-11-20, вечер, ревью плана (`docs/superpowers/reviews/2026-11-20-cbot-session-review.md`):
  порядок — после плана stopped; поправки Н4, Н5, П4–П6 вписаны в задачи 2–4. Замеры горячего
  пути `on_shard` — A/B в одном заходе (числа разных сессий не сравнимы, см. журнал плана stopped).
- 2026-11-21, задача 1. `struct shard_safe {}`; в `shard_offender` аннотация проверяется до
  `shard_local` и до обхода полей. RED: `shard_safe` не существует (не компилируется). GREEN:
  `counter` переносим, `plain_counter` и `cbot::stop_token` — нет (`static_assert`); `on_shard` с
  `counter` на 2 шардах.
- 2026-11-21, задача 2. `detail::owned`/`owned_t`/`own`/`pass`; новый открытый концепт
  `shard_argument<A>` (переносимое или копируемое представление; изменяемый `span` — нет, со своим
  текстом ошибки). Удалённый путь: копии в захвате сообщения и в параметрах `serve_call`/`run_posted`
  (A теперь задаётся явно). Тот же шард: копии в кадре `on_shard`, но только если среди аргументов
  есть представление. Первая версия держала кортеж копий в кадре всегда и дала `on_shard` +4–6 %.
  RED: не компилировалось (`shard_argument` нет, `string_view` отвергался). GREEN: `views_are_copied` 5,
  `span_is_copied` 4, `view_outlives_caller_buffer` (`post_to_shard` на шард 1 и на свой, буфер
  разрушен сразу). `openssl` 79/79. `bench_core` A/B (11 пар, load average 1,7–3,5), медианы, нс:
  `on_shard` 1 850 → 1 871 (+1,2 %, шум); без опроса 6 994 → 7 029 (+0,5 %).
- 2026-11-21, задача 3. `detail::freeze_offender`, концепт `freezable`, `frozen<T>` (`[[=shard_safe]]`,
  внутри `std::shared_ptr<const T>`), `freeze(T&&)`. Список стандартных владеющих шаблонов вынесен
  в `owning_by_arguments()`, общий для обеих проверок. `std::function_ref` тоже запрещён. RED: не
  компилировалось. GREEN: все `static_assert` из шага 1, `frozen_read_by_four_shards` (суммы 59 999 ×
  3, после — единственный владелец), `frozen_destroyed_once` (0 до последней копии, 1 всего). Текст
  ошибки проверен: «freeze: type 'with_mutable' is not freezable: with_mutable::cache is mutable».
- 2026-11-21, задача 4. `foreign<P>` (`unique_ptr`/`shared_ptr`, `[[=shard_safe]]`): `get()` только
  дома, `with(fn, args...)` (дома — прямой вызов), удаление дома при разрушении и присваивании,
  `copy()` для `shared_ptr`. Отклонения от плана (все — в журнале исполнения):
  1. **Н4 было недостаточно.** Удалённый `serve_call` запускался через `spawn`, то есть на следующем
     обороте, а удаление, пришедшее следом, выполнялось прямо при выборке — и обгоняло синхронный
     `with`. Теперь синхронные функции `on_shard`/`post_to_shard` на удалённом шарде выполняются при
     выборке входящих, в порядке сообщений (`serve_now`). Тест `with_stopped_caller` проверяет, что `fn`
     не видит разрушенного объекта. `bench_core` A/B (11 пар): `on_shard` 1 913 → 1 808 (−5,5 %); без
     опроса 7 007 → 7 374 (+5,2 %, повторено; причина не найдена; строка диагностическая).
  2. `copy()` синхронный: у `std::shared_ptr` атомарный счётчик, ходить домой незачем (Seastar ходит,
     потому что `lw_shared_ptr` не атомарный).
  3. `with` с асинхронной `fn` отвергается ограничением (`requires synchronous_on`), а не
     `static_assert`, — так это проверяет тест. `make_foreign` не сделан: хватает CTAD.
  4. **GCC 16: `pre()` у шаблонов теряется при импорте модуля** (проба `tools/probes/phase4/ctrtmpl`).
     Мёртвыми оказались и старые `pre(n < shard_count())` у `on_shard`/`post_to_shard`: `on_shard(7)`
     при 4 шардах писал за пределы массива очередей. Все три проверки — теперь `contract_assert` в теле;
     в `test_contracts` добавлены `violate_foreign` и `violate_on_shard`.
  5. П6 с дополнением из валидации. `shard_options::drain_timeout` (по умолчанию 5 с, тест — 50 мс);
     `event_loop::destroy_tasks()`. При выносе кода из `~event_loop` найден скрытый use-after-free:
     обход копии `sets_` при разрушении вложенной области. Тест `destroy_tasks_with_nested_scope`.
  6. `static_assert` про `net::tcp_socket` заменён локальным типом с указателем (тест ядра не тянет `net`).
  `openssl` 79/79; `test_transfer` 13, `test_contracts` 7, `test_conformance` 96 проверок.
- 2026-11-21, задача 5, приёмка. Спека B.3a (таблица «что передаётся и как», порядок и время
  жизни), обзор в `shard.cppm`, `CLAUDE.md`. Первая приёмка нашла `-Wshadow` в тесте: санитайзерные
  пресеты собираются с `-Werror`, а обычный — без него. Исправлено. Итог: `openssl`,
  `openssl-asan`, `openssl-tsan`, `openssl-hardened` — 79/79, 0 отчётов санитайзеров; бот — сборка
  и `ctest` 1/1. `bench_core` — в записи задачи 4 (`on_shard` 1 808 нс с опросом, 7 374 без).
- 2026-11-21, после приёмки. Неявная копия представлений снята по решению пользователя (см. раздел
  «Решение пользователя» выше). В `test_transfer` вместо тестов копии — `static_assert`, что
  `string_view`, `span<const int>`, `span<int>` не переносимы. В `bench_core` осталась строка
  `on_shard, std::string(64) argument` — цена ручной копии. Синхронный удалённый вызов при выборке
  входящих (задача 4) остаётся: он нужен `foreign`.
