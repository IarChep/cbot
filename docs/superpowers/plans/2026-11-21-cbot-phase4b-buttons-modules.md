---
description: "Этап 4b: кнопки `cbot.button`, модули ботов, аргументы-структуры и `/help`, тексты `c.tr`, лимит времени обработчика, стенд `harness`, фаззинг; сделано 2026-11-24."
status: done
---

# Этап 4b: компактные кнопки и модули — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans (пользователь требует
> выполнять планы самому, без субагентов). Шаги — чекбоксы `- [ ]`; отмечайте выполненные в этом
> файле и коммитьте вместе с кодом. Журнал — раздел «Журнал» в конце этого файла.

**Goal:** данные кнопок кодируются схемой из типа на пределе 64 байт Telegram и маршрутизируются
по стабильному тегу; бот собирается из модулей — классов с аннотированными методами, найденных
сканированием namespace, с правилами, проверяемыми при компиляции, и прямым вызовом метода из
сгенерированных таблиц; простой API фазы 3 работает рядом через тот же диспетчер. Плюс аргументы
команд структурой и `/help`, тексты модулей структурой, лимит времени обработчика, тестовый стенд,
фаззинг разборщиков.

**Architecture:**
- кодек кнопок — новый модуль `cbot.button` (`lib/src/button/`), зависит только от `std`;
  `cbot.tg.api:keyboard` и `cbot.bot.router` переходят на него;
- модули — новый модуль `cbot.modules` (`lib/src/modules/`): аннотации, проверки `consteval`,
  сканирование, DI, генерация таблиц; `cbot::app<Roots...>` (`cbot.app`) — наследник `cbot::bot`;
- в `router::route` появляется статическая таблица модулей (указатель, `nullptr` у простого бота),
  проверяемая первой на каждом этапе выбора (спека C.6).

**Tech Stack:** C++26, GCC 16.2.1 (`-freflection`, `-fcontracts`), модули, P2996 + P3394; пробы
`lib/tools/probes/phase4/` и `lib/tools/probes/phase4b/annot4b.cpp`.

**Spec:** `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`, части C, D, H.4, I.1, I.2, I.4,
I.5 и строка 4b «Порядка работ». Ревью перед планом:
`docs/superpowers/reviews/2026-11-21-cbot-phase4-state-review.md` (Н1–Н6).

## Для нового исполнителя (читать первым)

**Состояние на момент написания (2026-11-21):** ветка `feat/phase4`, HEAD `ce218a9` (ревью).
`ctest --preset openssl` — 79/79. В рабочем дереве не закоммичен RED-тест задачи 0
(`with_overtaken_by_delete_from_third_shard` в `lib/tests/test_transfer.cpp`); если его нет —
задача 0, шаг 1 пишет его заново (текст ниже).

**Первое действие:** найти первую задачу с неотмеченными шагами и продолжить с неё; прочитать её
«Files» и код, который она меняет.

**Окружение:**
- сборка: `cd lib && cmake --build --preset openssl -j4 --target <цели>`; тест: `build/openssl/<тест>`
  или `ctest --preset openssl -R <тест>`; полный прогон — `ctest --preset openssl -j4`;
- `-j12` для `openssl`, `-j8` для санитайзеров, две большие сборки одновременно не запускать (замер
  2026-11-24: пик cc1plus ~0,85 ГБ); отдельные файлы компилируются до минуты — это не
  зависание; длинные сборки запускать в фоне;
- все каталоги сборок — на `/mnt/pmb/cbot-build` (симлинки `lib/build/<preset>`). Не смонтирован →
  попросить пользователя: `sudo mount -o loop /mnt/windows/nura/pmbootstrap.ext4 /mnt/pmb`;
- санитайзеры: пресеты `openssl-asan`, `openssl-tsan`, `openssl-hardened` (каталоги уже есть);
- бот: `cd bot && cmake --build --preset openssl -j4 && ctest --preset openssl`. Живой запуск с
  токеном — только с разрешения пользователя; офлайн-проверка конфига — `unshare -rn`;
- `sudo` требует пароль: установку пакетов (`sudo pacman -S ...`) делает пользователь.

**Ритм сборки (решение пользователя):** в задаче собирать только затронутые цели и их тесты; полный
`lib` + `bot` + `ctest` — на контрольных точках (после задач 4, 9, 13, 17) и в приёмке, в фоне.

**Карта кода (то, что меняется):**
- `lib/src/tg/keyboard.cppm` — `keyboard::button(text, T)`, `encode_callback`/`decode_callback`
  (`prefix:json`, удаляется), `callback_prefix_of<T>`;
- `lib/src/bot/router.cppm/.cpp` — `router::on_callback<T>` (сейчас правило в `others_` с предикатом
  префикса), `route()` (состояние → команды → прочие), `add_callback_prefix` (проверка повторов),
  `publish_commands`, `descriptions_`;
- `lib/src/bot/handler.cppm` — `make_handler`, `make_command_handler`, `parse_args`, `param_list`,
  `usage_of`, `detail::deliver`;
- `lib/src/app/bot.cppm/.cpp` — `bot::serve_shard`: порядок старта шарда (клиент → API → хранилище →
  шард 0: миграции, getMe, меню, `notify` → копия роутера на шарде → `services` → `dispatcher`);
- `lib/src/bot/dispatcher.cpp` — сессии обработчиков, `ask()` (парковка), `close(grace)`;
- `lib/src/bot/context.cppm` — `reply/edit` (принимают `markup`), `tr`, `db()`;
- `lib/src/testing/fake_bot.cppm/.cpp` — поддельный бот (основа стенда I.4);
- `lib/src/json/json.cppm` — `qualified_name<T>()` (стабильное имя из `identifier_of`/`parent_of`),
  `enum_key`;
- `lib/src/core/shard.cppm` — `foreign<P>` (задача 0);
- `bot/src/handlers/*.cpp(m)` — демо-бот на простом API (задача 18 переносит часть на модули);
- `lib/bench/bench_dispatch.cpp` — замер диспетчера по видам (основа C.7).

**Соглашения тестов:** один исполняемый файл на тему (`lib/tests/test_<тема>.cpp`, `import
cbot.testing;`, `expect(cond, "имя: подробности")`, итог «N checks, M failed»), регистрация
`cbot_test(test_<тема> [CHAOS])` в `lib/CMakeLists.txt`. «Не компилируется» проверять через концепт
(`requires` вне шаблона с ложным требованием — жёсткая ошибка). Каждый тест кончается без живых
кадров корутин (проверка `frame_check` в `testing.cppm`). Тест сначала RED, затем код.

**Подводные камни GCC 16 (обязательны):**
- тела корутин — в `.cpp` (implementation unit) или именованные шаблоны в интерфейсе; лямбды-корутины
  в интерфейсе — «Bad file data»;
- фигурные временные объекты в циклических корутинах — ICE; именованные переменные;
- строки в аннотациях — только структурный `fixed_string<N>`, не `const char*`;
- рефлексия не видит захватов лямбд;
- метод, определённый в классе в интерфейсе модуля, не `inline` (P1779): горячим — явный `inline`;
- `pre()` на шаблоне теряется через импорт модуля — в шаблонах `contract_assert` в теле;
- `requires` вне шаблона с ложным требованием — жёсткая ошибка: «не компилируется» — через концепт;
- ASan/TSan отключают хвостовые вызовы — глубокие цепочки `co_await` переполняют стек;
- `^^` не называет шаблоны, реэкспортированные модулем `std` через using: брать `template_of` от
  образца специализации (как `owning_by_arguments` в `shard.cppm`);
- `friend operator==(...) = default` в интерфейсе модуля роняет GCC 16.2 у импортёра (ICE в
  `module_state::mangle`): писать сравнение явно;
- `std::to_string` не `constexpr` в libstdc++ 16: в `consteval` — свой перевод числа в строку;
- `define_static_array(std::views::reverse(...))` от локальной константы — «не константное
  выражение»: обходить поля прямым проходом;
- под `-fsanitize=undefined` `string_view::find` в `static_assert` — не константное выражение
  (проверка указателя на null): в тестах — свой `consteval contains`;
- `^^T && x` разбирается как `T&&`: сравнения отражений брать в скобки; `^^std::exception_ptr`
  («using-declaration» модуля `std`) не работает — `dealias(^^decltype(std::current_exception()))`;
  отражения типов стандартной библиотеки сравнивать после `dealias` (`dealias(^^std::string)`);
- `guard<&M::method>` в аннотации требует, чтобы метод был объявлен раньше аннотированного метода
  (класс ещё неполный);
- в шаблоне класса в интерфейсе модуля нельзя `using X = [:expr:]` и член `std::array<T, N>` с
  `N` из `span` отражений: импортирующий **интерфейс** получает «Bad file data» (обычная единица
  трансляции — нет). Тип — через `decltype` объявленной функции с раскрытием пакета, массив — `vector`;
- лямбда, захватившая `span<const info>`, становится `consteval`: раскрывать параметры через
  `index_sequence` и сплайс внутри раскрытия, без захвата;
- значение по умолчанию члена, читающее `constexpr span<const info>` (`list.size()`), — «consteval-only
  expressions are only allowed in a constant-evaluated context»: сохранить размер в `static constexpr`;
- переменная-отражение (`constexpr info`, `template for` по `info`) внутри **корутины** — «consteval-only
  expressions are only allowed in a constant-evaluated context» (она уходит в кадр): в корутинах
  только сплайс прямо в выражении или рекурсия по индексу;
- под `-fsanitize=undefined` `std::string(p)` от указателя `define_static_string` в `consteval` — не
  константное выражение (проверка на null): строить строку посимвольно, `modules::detail::str()`
  (проба `probes/phase4b/ubsan_consteval.cpp`);
- `display_string_of` — не для стабильных имён (реализация вольна менять формат): имена для хэшей —
  из `identifier_of` + `parent_of` (как `json::qualified_name`).

**Когда остановиться и спросить пользователя:**
- решение противоречит «Решениям пользователя» спеки или этого плана;
- приёмка C.7 не проходит (модульный путь медленнее простого API) и причину не удаётся устранить;
- нужен живой запуск в Telegram (проверка алфавита `utf8` на других клиентах — риск спеки);
- нужен пакет, которого нет (`aflplusplus` для долгого фаззинга — не обязателен для приёмки).

**Что проверено, а что нет:**
- проверено пробами: аннотации со строками любой длины (`command_t<N, M>`), несколько
  `guard<&fn>` (свободная функция и метод), `range` на полях, `enumerators_of`, `std::format_string`
  из инициализатора поля `constexpr`-объекта, имя поля по указателю на член
  (`probes/phase4b/annot4b.cpp`); сканирование namespace через импорт модуля (`nsprobe`, порядок
  произвольный); диспетчеризация рефлексией по классу из модуля с корутинами в implementation unit
  (`modprobe`); `parameters_of` для конструкторов (`params.cpp`); `std::meta::exception` в
  `consteval` с текстом (`cls2.cpp`); Telegram принимает любой валидный UTF-8 до 64 байт и
  возвращает побайтно (живой тест 2026-11-19, один клиент);
- **не** проверено: время компиляции `main.cpp` с `app<^^ns>` на десятках модулей (замер — задача 17);
  поведение других клиентов Telegram с NUL/C0 в `callback_data`.

## Решения пользователя (не переспрашивать)

Из спеки: модули сканированием namespace `cbot::app<^^shop>` + выключение конфигом +
`cbot::expect_modules(n)`; простой API остаётся рядом; базового класса у модуля нет; многопоточность
с закреплением чатов; Linux — цель, Windows-путь существует, но не собирается; «лучшие решения из
лучших источников»; санитайзеры — критерий приёмки; аргументы-структуры и `/help`, тексты
структурой, тестовый стенд, лимит времени обработчика, контракты — в фазе; экраны с навигацией и
метрики — нет.

## Решения исполнителя в этом плане (на проверку пользователю)

1. **Тег кнопки = id типа (16 бит) + проверка схемы (12 бит)** вместо хэша (имя + схема) в 12 битах
   (спека D.4; ревью Н2). id — хэш `json::qualified_name<T>()` или `[[=cbot::button_id(n)]]`
   (`n` < 65536). Проверка — хэш описания схемы. Пространство тегов — константа библиотеки (кнопку
   строят без знания `app`). Цена — 16 бит сверх спеки. Устаревшая кнопка своего типа → «Кнопка
   устарела» с вероятностью 1 − 2⁻¹²; совпадение id двух типов — ошибка компиляции (модули) или
   старта (простой API) с подсказкой `button_id`.
2. **HMAC-SHA256 — своя переносимая реализация** (`constexpr`-совместимая, ~100 строк) с
   векторами FIPS 180-4 и RFC 4231 в тестах, вместо обёрток над четырьмя TLS-бэкендами
   (openssl, wolfssl, mbedtls, schannel). Сравнение тега — за постоянное время. Нужна только защита
   `callback_data` от подделки (усечение до 32 бит, спека D.6).
3. **Команды модулей — `consteval`-отсортированный массив + двоичный поиск.** Идеальный хэш (C.6) —
   только если замер C.7 покажет, что поиск заметен (команд обычно десятки).
4. **Вынос данных кнопки (D.5)** пишется в KV `c.db()` (роль `cache` появится в 4c) в момент
   отправки: `keyboard` копит отложенные записи, `context::reply/edit/quote` их сохраняет; вне
   обработчика — `co_await kb.store(db)`. Кнопка с отложенной записью, отправленная мимо них, — ошибка
   при выполнении (`contract_assert` в `build()`), а не потерянные данные.
5. **DI в 4b** — только существующее: другие модули того же шарда, `tg::api&`, `bot_base&`,
   `storage::database&`, `const M::config&`, `b.provide<T>(factory)`. `manager<E>&`, сервисы,
   `storage::role<"x">&` — в 4c–4e (их отсутствие — понятная ошибка компиляции «not in this phase»).

## Global Constraints

- Спеки/планы/журнал — по-русски; код, комментарии, коммиты — по-английски.
- Анти-цели спеки обязательны: обработчик модуля не вызывается через `std::function`/виртуальную
  функцию/строковый поиск на горячем пути; кнопка не декодируется молча в неверные значения; N = 1
  не медленнее нынешнего.
- Ошибки правил — `consteval` с текстом, называющим модуль, метод и правило (пример спеки C.3:
  `module 'catalog': handler 'show': on::button handler takes (context&, T), got (context&, int, int)`).
- Декодер `callback_data` — граница доверия: только обычные проверки и отказ, никаких контрактов и
  `terminate` на внешних данных.
- Приёмка каждой задачи: `openssl` зелёный по затронутым тестам; на контрольных точках — полный
  прогон; в задаче 19 — H.6 (asan, tsan, hardened: 0 отчётов; `fuzz_smoke` чистый).

## Review Focus

1. Подделанная `callback_data` (случайные байты, обрезка, чужой тег, превышение домена, невалидный
   UTF-8, > 64 байт) — ожидаемо: отказ без падения и без UB → задачи 2–4, 16.
2. Схема типа изменилась, старая кнопка нажата — ожидаемо: «Кнопка устарела», не неверные значения →
   задача 3.
3. Два модуля с одной командой / одним типом кнопки / одним состоянием; модуль и простой API с одной
   командой — ожидаемо: ошибка компиляции / ошибка старта с обоими местами → задачи 8, 11.
4. Модуль с изменяемым статическим полем, неверной сигнатурой обработчика, двумя аннотациями `on::`
   — ожидаемо: ошибка компиляции с текстом → задача 8.
5. N = 4: у каждого шарда свои экземпляры модулей, модуль A получает экземпляр B своего шарда —
   ожидаемо: 0 отчётов TSan → задачи 10, 19.
6. Обработчик ждёт в `ask()` дольше `handler_timeout` — ожидаемо: время ожидания не считается →
   задача 14.
7. `foreign`: удаление с третьего шарда во время `with` — ожидаемо: `fn` видит живой объект →
   задача 0.

---

### Task 0: исправления ревью 2026-11-21 (Н1, Н3–Н6)

**Files:** Modify `lib/src/core/shard.cppm` (`foreign`); `lib/tests/test_transfer.cpp`;
`docs/superpowers/specs/2026-11-19-cbot-phase4-design.md` (B.3a, D.1, D.4, D.5, E.3, F.1, источники).

- [ ] **Шаг 1: RED.** Тест `with_overtaken_by_delete_from_third_shard` (3 шарда): шард 0 создаёт
  объект с домом 1 (`make_on(1, 7)`), отдаёт дескриптор шарду 2 через `on_shard`. Там: сначала
  `post_to_shard(1, sync sleep 50 ms)` (дом занят, а входящие от шарда 0 он берёт раньше, чем от 2),
  потом ребёнок области вызывает `r.with(fn)` (`fn` отмечает `g_with_saw_dead`, если
  `g_resource_alive == 0`), `co_await yield()`, затем `post_to_shard(0, [](foreign<...>) {}, std::move(h))`
  (дескриптор разрушается на шарде 0), `co_await s.join()`. Ожидание: `!g_with_saw_dead &&
  g_resource_alive == 0`. На `ce218a9` падает («with ran on a destroyed object true»). Второй тест
  `with_overtaken_by_delete_at_home`: то же, но дескриптор уезжает домой (шард 1) и разрушается там.
- [ ] **Шаг 2: GREEN.** В `foreign` — ленивый блок вызовов «в пути»:
  ```cpp
  struct inflight { std::atomic<std::uint32_t> calls{0}; P doomed; };
  mutable std::unique_ptr<inflight> c_;  // made by the first remote with(); moves with the handle
  ```
  - `with` с чужого шарда: `if (!c_) c_ = make_unique<inflight>()`; `c_->calls.fetch_add(1, relaxed)`
    до `on_shard`; в сообщение — адрес блока; дома после `fn` (в том числе при исключении):
    `if (c->calls.fetch_sub(1, acq_rel) == 1 && c->doomed) delete c` (блок и `doomed` разрушаются).
  - Удаление (`send_home` и разрушение дома): передаётся пара `(P, unique_ptr<inflight>)`; дома:
    если `c && c->calls.load(acquire) > 0` — `c->doomed = std::move(p)` и `c.release()` (владеет
    последний вызов), иначе разрушить обоих.
  - Почему верно: увеличение — на шарде вызывающего до любой передачи дескриптора; передача между
    шардами идёт через очереди (release/acquire), поэтому дом, получив удаление по любому пути,
    видит `calls > 0`. Уменьшения и `doomed` — только на потоке дома.
  - Комментарий у `foreign` и спека B.3a: порядок «удаление не обгонит `with`» держится для любого
    пути удаления.
- [ ] **Шаг 3.** `test_transfer` зелёный (`openssl`), затем `openssl-asan` и `openssl-tsan` по
  `test_transfer` (0 отчётов).
- [ ] **Шаг 4: спека.** D.1 — 7 байт без тега, 9 с тегом 12 бит; D.4 — тег по решению 1 этого плана
  (с пометкой «пересмотрено 2026-11-21, ревью Н2»); D.2 — «целое без `range`» ограничено своим типом,
  Elias-delta ради коротких малых значений; D.5 — запись выноса при отправке (решение 4); E.3 — CONC-613
  только Windows; F.1/источники — Orleans request scheduling.
- [ ] **Шаг 5: коммит** `fix(core): foreign deletes wait for with() calls in flight from any shard`.

### Task 1: длинная арифметика и перечислительное кодирование UTF-8

**Files:** Create `lib/src/button/bignum.cppm` (`cbot.button.bignum`), `lib/src/button/text.cppm`
(`cbot.button.text`); Test `lib/tests/test_button.cpp` (`cbot_test(test_button)`).

- Produces: `detail::big` — беззнаковое 512-битное (8 × `uint64_t`), `constexpr`: `mul_small`,
  `divmod_small` (множитель и делитель — `uint64_t`, внутри `unsigned __int128`), `add_small`, сравнение,
  `bit_length`; `enum class alphabet { utf8, ascii, printable }`; `encode_text(big, alphabet) ->
  std::string` (кратчайшая длина L ≥ 1 и ранг внутри длины), `decode_text(std::string_view,
  alphabet) -> std::optional<big>` (отказ: пусто, > 64 байт, невалидный UTF-8, суррогаты, overlong,
  символ вне алфавита); `capacity(alphabet)` — число значений, помещающихся в 1..64 байт.
- Алгоритм `utf8`: `c(n)` — число валидных UTF-8 строк ровно из n байт,
  `c(n) = 128·c(n−1) + 1920·c(n−2) + 61440·c(n−3) + 1048576·c(n−4)`, `c(0) = 1`. Номер `N`: найти L,
  где `Σ_{k<L} c(k) ≤ N < Σ_{k≤L} c(k)` (k от 1), ранг `r = N − Σ_{k<L} c(k)`; по позициям: класс
  первого символа (1/2/3/4 байта) выбирается жадно по `count_class · c(остаток)`, внутри класса —
  кодовая точка `cp = base + r / c(остаток)`; 3-байтный класс пропускает D800–DFFF. `ascii`: 128
  символов на байт, `printable`: 95 (0x20–0x7E). Таблица `c(n)` — `constexpr`.
- [x] **Шаг 1: RED** `test_button`: (а) `capacity(utf8)` даёт 459 бит (`bit_length` 460, т. е.
  2⁴⁵⁹ ≤ cap < 2⁴⁶⁰), ascii — 448, printable — 420; (б) круг `decode(encode(N)) == N` для N = 0, 1,
  127, 128, границ длин `Σ c(k)` ± 1, `capacity − 1` и 10⁴ случайных N (фиксированное зерно) на
  каждом алфавите; (в) `encode` выдаёт валидный UTF-8 ≤ 64 байт, длина минимальна (N из границы
  длины L даёт ровно L байт); (г) отказы `decode`: "", 65 байт, `"\xC0\x80"` (overlong),
  `"\xED\xA0\x80"` (суррогат), `"\xF4\x90\x80\x80"` (> U+10FFFF), обрыв последовательности,
  `0x7F` для `printable`, байт ≥ 0x80 для `ascii`; (д) `N ≥ capacity` при кодировании — исключение
  `std::length_error`.
- [x] **Шаг 2: GREEN.** Реализовать; модули добавить в `cbot_lib` (`lib/CMakeLists.txt`, `FILE_SET`).
- [x] **Шаг 3.** `test_button` зелёный. Коммит `feat(button): 512-bit numbers and enumerative UTF-8 coding of callback_data`.

### Task 2: схема из типа

**Files:** Create `lib/src/button/schema.cppm` (`cbot.button.schema`), аннотации в
`lib/src/button/annotations.cppm` (`cbot.button.annotations`: `range`, `max_len`, `button_id`,
`signed_button`, `inline_only` — экспортируются в `cbot`); Test `test_button`.

- Produces: `consteval` описание схемы типа `T` (агрегат) и `encode_value(const T&, big& acc)` /
  `decode_value(big&) -> std::optional<T>` по спеке D.2–D.3:
  - ограниченная часть — смешанная система: `bool` (2), `enum` (число перечислителей, значение ↔
    индекс в `enumerators_of`), целое с `range(lo, hi)` (hi − lo + 1), `optional<X>` (D(X) + 1),
    `array<X, N>` и вложенный агрегат (произведение), `variant<A...>` (сумма);
  - неограниченная часть — целое без `range`: zigzag для знаковых + Elias-delta в битовом потоке с
    ведущей единицей (число `U`); `std::string` с `max_len(n)` — длина в смешанной части (n + 1),
    байты — 256 на байт там же;
  - запрещено (`static_assert` с именем поля): `float`/`double` («use an integer with a scale»),
    `std::string` без `max_len`, указатели, ссылки, `string_view`, не-агрегаты;
  - `max_bits<T>()` — честный максимум (для целого без `range` — по ширине типа, Elias-delta от
    максимального модуля);
  - `schema_text<T>()` — описание схемы для хэша: имена полей (`identifier_of`), виды и домены,
    рекурсивно; имена типов — `json::qualified_name`.
- Значение `range` проверяется при кодировании: значение вне диапазона — `std::out_of_range` у
  отправителя (это ошибка программы, но приходит из данных — исключение, не контракт).
- [x] **Шаг 1: RED.** Типы спеки: `open_book {range(1, 10⁶) book; range(1, 999) page}`, пример D.1
  `{author<10⁵, book<10⁶, page<1000, sort∈4, desc∈2}` → `bounded_domain` = 10⁵·10⁶·10³·4·2,
  `log2 ≈ 49,5`; круг значений на краях доменов (lo, hi, nullopt, каждая альтернатива variant,
  INT64_MIN/MAX без range, пустая и максимальная строка); «не компилируется» через концепт
  `button_data<T>` для `float`, `std::string` без `max_len`, `int*`.
- [x] **Шаг 2: GREEN.** Реализовать (`template for` по `nonstatic_data_members_of`, аннотации —
  `annotations_of_with_type`).
- [x] **Шаг 3.** Коммит `feat(button): button data schema from the type (mixed radix + Elias-delta tail)`.

### Task 3: тег, полный кодек, отказ подделок

**Files:** Create `lib/src/button/codec.cppm` (`cbot.button`, реэкспорт); Test `test_button`.

- Produces:
  - `button_tag<T>()` = (id 16 бит, check 12 бит): id — `[[=cbot::button_id(n)]]` или
    `fnv1a64(json::qualified_name<T>()) % 65536`, check — `fnv1a64(schema_text<T>()) % 4096`;
    id 0 зарезервирован под вынесенные данные (D.5) — хэш, давший 0, сдвигается в 1;
  - `encode_button<T>(const T&, alphabet = utf8) -> std::string`: `N = id + 2¹⁶·(check + 2¹²·(V +
    B·U))` → `encode_text`; превышение ёмкости — `std::length_error` (вынос — задача 7);
  - `peek_tag(std::string_view) -> std::optional<tag>` (разбор числа и двух младших цифр) и
    `decode_button<T>(std::string_view) -> decode_result<T>`: `ok(T)`, `stale` (id совпал, check нет;
    или остаток после разбора не ноль), `invalid` (нет такого id, мусор, невалидный текст);
  - глобальный выбор алфавита — `button_alphabet()` / `set_button_alphabet(a)` (до запуска шардов;
    читается всеми шардами без записи после старта).
- [x] **Шаг 1: RED:** круг для всех типов задачи 2; изменение поля (тип `v1{range(0,9) a}` против
  `v2{range(0,9) a; bool b}` с одним `button_id`) → `stale`; 10⁵ случайных байтовых строк ≤ 64 —
  ни одна не даёт `ok` для типа с узким доменом, ни одна не падает; длина `open_book{7, 3}` ≤ 9 байт.
- [x] **Шаг 2: GREEN.** Коммит `feat(button): stable type tag with a schema check; forged data is rejected`.

### Task 4: подписанные кнопки (HMAC-SHA256, 32 бита)

**Files:** Create `lib/src/button/hmac.cppm` (`cbot.button.hmac`); Modify `codec.cppm`,
`lib/src/app/config.cppm` (`button_secret`); Test `test_button`.

- Produces: `sha256(span<const byte>)`, `hmac_sha256(key, msg)`, `constant_time_equal`;
  `[[=cbot::signed_button]]` на типе: перед тегом — цифра 2³² = первые 32 бита
  `HMAC(secret, tag ‖ bytes(V, U))`; неверная подпись → `invalid`. Секрет:
  `set_button_secret(std::string)` (до старта шардов; `cbot::bot::run` берёт `config::button_secret`,
  пустой при наличии подписанных типов → ошибка старта «button_secret is empty»).
- [x] **Шаг 1: RED:** векторы FIPS 180-4 (`"abc"`, пустая строка, 1 млн `'a'`) и RFC 4231 тест-кейсы
  1–4, 6, 7; подпись: изменение одного бита данных или ключа → `invalid`.
- [x] **Шаг 2: GREEN.** Коммит `feat(button): signed buttons (truncated HMAC-SHA256)`.
- [x] **Шаг 3: контрольная точка** — полный `lib` + `ctest` в фоне.

### Task 5: `keyboard` и `router::on_callback<T>` на новом кодеке

**Files:** Modify `lib/src/tg/keyboard.cppm`, `lib/src/bot/router.cppm/.cpp`,
`lib/tests/test_router.cpp`, `lib/tests/test_handler.cpp` (то, что проверяло `prefix:json`),
`lib/bench/bench_dispatch.cpp`, `bot/src/handlers/buttons.cpp`.

- Produces:
  - `keyboard::button(text, const T&)` — `encode_button(data)`; `T::callback_prefix` и
    `encode_callback/decode_callback/callback_prefix_of` удаляются (спека D.7);
  - в роутере кнопки — отдельный этап после команд (C.6): `std::unordered_map<std::uint16_t, rule>`
    по id типа; `on_callback<T>` регистрирует id (повтор id другого типа — `std::logic_error` с обоими
    именами и подсказкой `button_id`); `route()` при `callback_query` с данными делает `peek_tag` и
    один поиск в таблице; `stale` → `c.answer(c.tr("cbot.button_stale"))` («Кнопка устарела» /
    «This button is out of date») и лог; `invalid` → лог `debug`, правила `on_callback(f)` для сырых
    строк получают обновление как раньше (D.7);
  - тексты `cbot.button_stale` — во встроенные тексты `i18n` (ru, en).
- [x] **Шаг 1: RED** в `test_router`: нажатие кнопки типа `T` доходит до `on_callback<T>` с теми же
  значениями (N = 1 и `CBOT_TEST_THREADS=4`); устаревшая → ответ «устарела», обработчик не вызван;
  сырая строка `"yes"` → `on_callback(f)`; два типа с одним `button_id` → `logic_error`.
- [x] **Шаг 2: GREEN.** `bench_dispatch`: типы `b0..b4` без `callback_prefix`.
- [x] **Шаг 3.** Демо-бот: `counter_press` без `callback_prefix`, `[[=cbot::range(-1, 1)]] delta`.
  Сборка `bot` + его `ctest`. Коммит `feat(bot)!: typed buttons use the compact codec, routed by type id`.

### Task 6: тесты свойств и фаззинг кодека

**Files:** Create `lib/tests/fuzz/fuzz.cppm` (драйвер: мутации случайных и опорных входов,
фиксированное зерно), `lib/tests/fuzz/fuzz_button.cpp`; `lib/tests/test_fuzz_smoke.cpp`
(`cbot_test(fuzz_smoke)`, 10⁵ итераций на цель).

- Produces: `void fuzz_button(std::span<const std::byte>)` — декодирование под 4 типами; драйвер
  мутирует (замена/вставка/удаление байта, склейка опорных входов). Цели H.4 для JSON, HTTP,
  multipart, RESP, аргументов команд, конфига добавляются в задаче 16.
- [x] **Шаг 1.** Драйвер + цель; прогон в `openssl` и `openssl-asan` — 0 отчётов.
- [x] **Шаг 2.** Коммит `test(button): fuzz smoke for the callback_data decoder`.

### Task 7: вынос данных на сервер (D.5)

**Files:** Modify `lib/src/tg/keyboard.cppm` (отложенные записи), `lib/src/bot/context.cpp`
(`reply/quote/edit` сохраняют их), `lib/src/bot/router.cpp` (id 0 → чтение из KV);
Test `test_router`.

- Produces: если `max_bits<T>` ≤ ёмкости — путь выноса не генерируется (`if constexpr`). Иначе
  значение, не влезшее в 64 байта: ключ 96 бит (`std::random_device` → `std::mt19937_64` на шард),
  кнопка = id 0 + ключ; запись `{"btn:<key>": <encoded value as text>}` с TTL 30 дней ложится в
  `keyboard`; `context::reply/quote/edit` пишут их в `c.db()` до отправки; `co_await kb.store(db)` —
  вне обработчика; `build()` с несохранёнными записями — `contract_assert`.
  `[[=cbot::inline_only]]`: ограниченный домен больше ёмкости — ошибка компиляции, иначе
  `std::length_error` при создании кнопки.
- [x] **Шаг 1: RED:** тип со `std::string` `max_len(200)`: короткое значение — в кнопке, длинное —
  через KV и обратно; истёкшая запись → «устарела».
- [x] **Шаг 2: GREEN.** Коммит `feat(button): oversized button data goes to the KV store`.

### Task 8: аннотации модулей и правила (`consteval`)

**Files:** Create `lib/src/modules/annotations.cppm` (`cbot.modules.annotations`: `module`,
`on::command/button/state/text/media/edited/channel_post/inline_query/update/middleware/error`,
`guard<F>`, `priority`, `disabled`, `timeout` — все экспортируются в `cbot`),
`lib/src/modules/rules.cppm` (`cbot.modules.rules`); Test `lib/tests/test_modules.cpp`.

- Produces: `module_rules_error<M>()` — `consteval std::string` («» — модуль корректен), правила
  спеки C.3 (1–9) с текстами в формате C.3; `on::state(E::v)` — значение перечисления как аргумент
  шаблона аннотации; строки — `fixed_string<N>` (проба `annot4b.cpp`).
- [x] **Шаг 1: RED** — по концепту `valid_module<M>` и по тексту ошибки (функция `consteval`
  возвращает строку — её можно сравнивать в `static_assert`): по одному типу на правило (имя с
  заглавной, два `on::`, `on::button` с двумя параметрами, изменяемый `static int`, два
  конструктора, `start(int)`, `config` не агрегат), плюс корректный модуль.
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): module annotations and compile-time rules`.

### Task 9: сканирование, `app<Roots...>`, `expect_modules`

**Files:** Create `lib/src/modules/scan.cppm`; Modify `lib/src/app/bot.cppm` (шаблон `app`),
`lib/src/cbot.cppm`; Test `test_modules` (+ модуль-фикстура `lib/tests/mod_fixture.cppm` с
namespace `fx` и вложенным `fx::admin`).

- Produces: `modules_of<Roots...>()` — `consteval std::vector<info>`: namespace — рекурсивно
  (`members_of`), класс — сам (без аннотации — ошибка); `^^::` — ошибка; `[[=cbot::disabled]]` —
  пропуск; сортировка по `priority` (убывание), затем имени модуля; уникальность имён (ошибка с
  полными именами обоих); `expect_modules(n)` — значение-маркер среди корней, несовпадение — ошибка
  со списком найденного. `template <auto... Roots> class app : public bot`.
- [x] **Шаг 1: RED:** фикстура из 3 модулей в двух namespace находится вся, порядок
  детерминирован; `expect_modules(2)` — не компилируется (концепт); дубликат имени — не компилируется.
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): modules found by namespace scan; cbot::app<^^ns>`.
- [x] **Шаг 3: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне.

### Task 10: DI, создание на шардах, жизненный цикл, конфиг модулей

**Files:** Create `lib/src/modules/inject.cppm`; Modify `lib/src/app/bot.cppm/.cpp` (точка
расширения шарда), `lib/src/app/config.cppm/.cpp` (`modules` — сырой JSON по имени); Test
`test_modules`.

- Produces:
  - в `bot` — защищённый виртуальный хук `shard_extension` (не горячий путь: вызывается раз на шард
    при старте и остановке): `task<void> start_shard(shard_context&)` / `stop_shard`; `app`
    реализует его, создавая `std::tuple<std::optional<M>...>` модулей в порядке зависимостей
    (топологическая сортировка `consteval`; цикл — ошибка компиляции с цепочкой);
  - параметры конструктора (`parameters_of`): модуль этого `app` → ссылка на экземпляр шарда; модуль
    вне корней — ошибка компиляции (C.5); `tg::api&`, `bot_base&`, `storage::database&`,
    `const M::config&` (из `"modules": {"<name>": {...}}` через `json::parse`; нет секции —
    значения по умолчанию); иное — `b.provide<T>(factory)` (фабрика вызывается на каждом шарде; не
    предоставлено — ошибка старта с именами модуля и типа);
  - `"enabled": false` в секции модуля — модуль не создаётся, его правила пропускаются (битовая
    маска шарда), команды не публикуются; выключить модуль, от которого зависит включённый, —
    ошибка старта с цепочкой;
  - `start()` после хранилищ и до приёма обновлений; `stop()` при остановке до закрытия хранилищ
    (спека B.7), в обратном порядке создания.
- [x] **Шаг 1: RED** на `fake_bot`-подобном стенде (до задачи 15 — прямой вызов хука на loop):
  B зависит от A — A создан раньше, `B::a_` указывает на A того же шарда (N = 4, сверить адреса по
  шардам); `start`/`stop` вызваны по разу на шард в нужном порядке; `config` модуля прочитан;
  выключенный модуль не создан; выключение зависимости — ошибка старта.
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): constructor injection, per-shard instances, start/stop, module config`.

### Task 11: таблицы диспетчера и единый выбор правила

**Files:** Create `lib/src/modules/tables.cppm`; Modify `lib/src/bot/router.cppm/.cpp`
(`const module_table*`, проверка совпадений при старте), `lib/src/app/bot.cpp`; Test
`test_modules`, `test_router` (порядок выбора не изменился для простого API).

- Produces: `module_table` — `constexpr` данные `app`:
  - команды: отсортированный массив `{name, fn}` + двоичный поиск (решение 3);
  - кнопки: массив `{id, fn}` (по id типа данных);
  - состояния: отсортированный `{json::enum_key, fn}`;
  - прочие: массив `{guard_fn, rule_kind, fn, module_index}` в порядке C.8;
  - `fn` — `task<void>(*)(void* shard_modules, context&)`, сгенерированная на каждый обработчик:
    достаёт экземпляр модуля из кортежа шарда и **прямо** вызывает метод (через `detail::deliver`
    для текстового результата; кнопка — с декодированием `T`; команда — с разбором аргументов как
    `make_command_handler`).
  - `router::route`: на каждом этапе (состояние → команды → кнопки → прочие) сначала таблица
    модулей, затем правила простого API (C.6); middleware и `on_error` бота оборачивают и модульные
    обработчики; `on::middleware` модуля — только его обработчики.
  - при старте: команда/тип кнопки/состояние модуля, совпавшие с простым API, — `std::logic_error`
    с обоими местами; меню `setMyCommands` включает команды модулей с описанием (выключенные — нет).
- [x] **Шаг 1: RED** на стенде: каждая аннотация из таблицы C.4 вызывает свой метод; `guard`
  отсекает; совпадение команды модуля и `b.command` — ошибка старта; порядок «поймать всё» между
  модулями — по `priority`, затем имени.
- [x] **Шаг 2: GREEN.** Коммит `feat(modules): static dispatch tables, one rule order for modules and the simple API`.

### Task 12: аргументы команды структурой и `/help` (I.1)

**Files:** Modify `lib/src/bot/handler.cppm` (агрегат-аргумент, `help`), `lib/src/bot/router.cpp`
(`/help`), `lib/src/app/config.cppm` (`help_command`, по умолчанию `"help"`); Test `test_handler`.

- Produces: `(context&, Args)` где `Args` — агрегат: поля разбираются по порядку правилами
  `parse_arg`, `range` проверяется; ошибка → использование `/ban <who> [hours] [reason]` + строки
  `help` полей (тексты `cbot.usage`, `cbot.usage_field`); `/help` — список команд с описаниями (модули
  и простой API), `/help <cmd>` — использование; своя команда `help` пользователя главнее;
  `"help_command": ""` — выключить.
- [x] **Шаг 1: RED → GREEN.** Коммит `feat(bot): struct command arguments and an automatic /help`.

### Task 13: тексты модулей структурой (I.2)

**Files:** Modify `lib/src/bot/context.cppm` (`tr(&M::texts::field, args...)`), `lib/src/bot/i18n.cpp`
(сверка переводов при старте), `lib/src/modules/inject.cppm` (регистрация текстов модулей); Test
`test_modules`.

- Produces: `c.tr(&texts::title, n)` — формат проверяется при компиляции:
  `std::format_string<Args...>(T{}.*p)` от `constexpr`-объекта (проба `annot4b.cpp`); ключ —
  `<module>.<field>` (имя поля — `template for` по полям, сравнение указателя на член); при старте
  переводы сверяются с текстом по умолчанию по множеству плейсхолдеров → ошибка старта со списком
  (язык, ключ); отсутствующие — одно предупреждение.
- [x] **Шаг 1: RED → GREEN.** Коммит `feat(modules): module texts as a struct, checked at compile time and at start`.
- [x] **Шаг 2: контрольная точка** — полный `lib` + `bot` + `ctest` в фоне.

### Task 14: лимит времени обработчика (I.5)

**Files:** Modify `lib/src/bot/dispatcher.cpp/.cppm`, `lib/src/bot/context.cppm` (пауза счёта на
время `ask()`), `lib/src/app/config.cppm` (`handler_timeout_s` = 60), `lib/src/modules/tables.cppm`
(`[[=cbot::timeout(10s)]]`); Test `lib/tests/test_dialog.cpp`.

- Produces: обработчик выполняется в своей области; таймер на «активное» время (на входе в `ask()`
  оставшееся время запоминается и таймер снимается, после ответа — заводится заново); по сроку —
  остановка области (stopped, не исключение), `on_error` получает `handler_timeout`, пользователь —
  `cbot.error`; очередь чата освобождается. Виртуальное время (`use_manual_time`) в тесте.
- [x] **Шаг 1: RED:** обработчик `sleep(2h)` при лимите 1 с → остановлен, `on_error` вызван; `ask()`
  ждёт 5 мин при лимите 1 с → не остановлен; следующее обновление чата обработано.
- [x] **Шаг 2: GREEN.** Коммит `feat(bot): handler time limit (active time only)`.

### Task 15: тестовый стенд `cbot::testing::harness` (I.4)

**Files:** Create `lib/src/testing/harness.cppm` (+ `.cpp` для корутин); Test `test_modules`
(перевести на стенд).

- Produces: `harness<Roots...>` поверх `fake_bot` (+ модули через тот же хук шарда):
  `t.user(id).send(text)`, `.press(T{...})` (кодек задачи 3), `.press("текст кнопки")` (по последней
  клавиатуре), `t.expect_reply(contains("..."))`, `t.expect_no_reply()`, `t.advance(d)`
  (виртуальное время), `{.threads = 4}`, `{.storage = "..."}`.
- [x] **Шаг 1: RED → GREEN.** Коммит `feat(testing): harness for modules and the simple API with virtual time`.

### Task 16: цели фаззинга H.4

**Files:** `lib/tests/fuzz/fuzz_*.cpp` для JSON обновлений (`json::parse<tg::update>`), HTTP-сообщения,
multipart, RESP, аргументов команд (`parse_args`), конфига (`parse_config`); подключить к
`fuzz_smoke`.

- [x] **Шаг 1.** Прогон в `openssl-asan`: 0 отчётов (найденное — исправить с RED-тестом).
- [x] **Шаг 2.** Коммит `test: fuzz smoke for every parser of external data`.

### Task 17: замер C.7 и время компиляции

**Files:** Create `lib/bench/bench_modules.cpp` (тот же набор, что `bench_dispatch`, но правила в
модулях); запись в «Журнал».

- [x] **Шаг 1.** `openssl-release`, `taskset -c 3`, 5 прогонов вперемешку `bench_dispatch` и
  `bench_modules`, с `GLIBC_TUNABLES` из `CLAUDE.md`, `uptime` в журнал. Критерий: модульный путь не
  медленнее ни в одном виде (команда, кнопка, состояние, текст с 20 правилами впереди).
- [x] **Шаг 2.** Время компиляции `main.cpp` с `app<^^ns>` на 2, 10, 30 сгенерированных модулях;
  > 2× от простого бота — вынести генерацию таблиц в отдельный TU (риск спеки).
- [x] **Шаг 3: контрольная точка** — полный `lib` + `bot` + `ctest`. Коммит `bench: modules against the simple API (spec C.7)`.

### Task 18: демо-бот частично на модулях

**Files:** `bot/src/modules/*.cppm/.cpp` (каталог/счётчик кнопок, регистрация с `ask()`), `bot/src/main.cpp`
(`cbot::app<^^demo>` + оставшиеся обработчики простого API), `bot/tests`.

- [x] **Шаг 1.** Перенести `buttons` и `signup` в модули; `stats`/`ping`/`echo` оставить простым
  API (показать, что они живут рядом). Тест бота на стенде.
- [x] **Шаг 2.** Коммит `feat(bot): demo bot built from modules next to the simple API`.

### Task 19: приёмка 4b (H.6)

- [x] `openssl`, `openssl-asan`, `openssl-tsan` (`CBOT_TEST_THREADS=1` и `4`), `openssl-hardened`:
  все тесты зелёные, 0 отчётов; `fuzz_smoke` чистый; бот собран, его `ctest` зелёный.
- [x] Спека: «Порядок работ» 4b — сделано (ссылка на план); `CLAUDE.md` и память — «4b done, next 4c».
- [x] Коммит `chore(phase4b): acceptance`.

## Журнал

- 2026-11-21. План написан после ревью `reviews/2026-11-21-cbot-phase4-state-review.md`. Пробы
  гипотез: `probes/phase4b/annot4b.cpp` (всё работает), `nsprobe`, `modprobe` пересобраны.
- 2026-11-24, задача 17 (замер C.7). `openssl-release`, `taskset -c 3`, `GLIBC_TUNABLES` с
  фиксированными порогами malloc, 10 прогонов `bench_dispatch`/`bench_modules` вперемешку, 16 000
  обновлений на вид, load average 1,1–1,5, мкс/обновление, медианы:

  | Вид | простой API | модули | разница |
  |---|---:|---:|---:|
  | команда (20 команд) | 55,7 | 48,5 | −12,9 % |
  | кнопка (5 типов) | 42,5 | 43,2 | **+1,7 %** (разбросы 41,95–42,76 и 42,68–44,17) |
  | состояние | 36,9 | 34,4 | −6,8 % |
  | текст, 20 отказывающих правил впереди | 36,2 | 34,4 | −5,0 % |

  Первый замер дал кнопку +8 % и текст +10 %: проверка каждого модульного правила была корутиной,
  охранники — ещё корутинами. Сделаны синхронная проверка (`sync_check`, если все охранники
  возвращают `bool`) и проверка правила без кадра корутины в `router::route`. Попытка убрать кадр
  `call` (возвращать задачу тела) оказалась медленнее на командах (~53,8 против ~48 мкс) — откачена.
  Кнопка остаётся на +1,7 %: у модульного пути даже меньше кадров, причина чтением кода не найдена;
  нужен профилировщик (`sudo pacman -S perf`). Это условие «остановиться и спросить» — вынесено
  пользователю.
- Время компиляции (`-O3`, одна единица трансляции, команды/кнопка/текст с охранником на модуль
  против того же на простом API): 2 — 14,2 против 9,2 с; 10 — 33,0 против 26,4; 30 — 80,4 против
  70,2. Рост 1,15–1,5×, ниже порога 2×: отдельная единица трансляции для таблиц не нужна.
- 2026-11-24, задача 19 (приёмка H.6) на `c9899c2`: `openssl`, `openssl-asan` (ASan+UBSan+LSan),
  `openssl-tsan`, `openssl-hardened` — 82/82 каждый, 0 отчётов (набор включает варианты `_n4` и
  `_chaos`, `fuzz_smoke` — 6×10⁵ входов); бот собран, `ctest` 2/2 (`test_png`, `test_demo` при N = 1
  и N = 4). Первый приёмочный прогон (`86225c0`) дал отчёт TSan в `test_router_n4` под нагрузкой
  (1 из 80): `fake_bot` публиковал копию роутера шарда только через `std::latch`, ожидание которого в
  libstdc++ 16 идёт через неинструментированный прокси в `libstdc++.so`. Исправлено `visible_latch`
  (мьютекс + условная переменная), 160 прогонов под нагрузкой — 0 отчётов. Санитайзеры гонялись из
  отдельного worktree `/mnt/pmb/cbot-wt-san`, чтобы правки в рабочем дереве не попадали в прогон.
- Итоговая самопроверка (субагентов не запускаем — правило пользователя): Review Focus 1–7 сверены
  с тестами; найден пробел — у обнаружения конфликтов между модулями не было теста (`8adb6a8`).
- Открытые вопросы пользователю: кнопки модулей +1,7 % к простому API (задача 17); решения
  исполнителя 1–5 в начале плана (тег 16+12 бит, своя HMAC-SHA256, сортированный массив команд,
  вынос при отправке, DI в 4b); `c.tr<&texts::field>()` вместо `c.tr(&texts::field, ...)`.
- 2026-11-24, вечер: ревью `docs/superpowers/reviews/2026-11-24-cbot-phase4b-review.md`. Открытые
  вопросы закрыты: кнопки модулей не медленнее — по `perf stat` модульный путь выполняет на 0,24 %
  меньше инструкций, знак разницы по времени зависит от порядка видов в прогоне (раскладка кучи
  после 274-килобайтных `tg::update`, Р5 ревью); решения исполнителя 1–5 приняты ревью; запись
  текстов возвращена к спеке — `c.tr(&texts::f, args...)` с проверкой формата при компиляции
  (`consteval`-конструктор `text_ref`, проба `probes/phase4b/trform.cpp`). Исправлены: сырая
  `callback_data`, совпавшая по id с типом, уходила «устаревшей кнопкой» (Р1); `provide<T>` — один
  объект на тип и шард (Р2). Кэш подготовленных выражений SQLite: `/ping` −30 %.
