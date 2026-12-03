# Пробы этапа 4c (2026-11-24)

Машина: Ryzen 5 5600U, Arch, GCC 16.2.1. Числа — localhost, по одному прогону ×3.

## pgnb.cpp — libpq неблокирующий и pipeline mode

```
D=/tmp/cbot_pg_probe; initdb -D $D -U postgres --auth=trust -E UTF8
pg_ctl -D $D -o "-p 54330 -c listen_addresses=127.0.0.1 -k /tmp" -l /tmp/pgprobe.log -w start
g++ -std=c++23 -O2 pgnb.cpp -lpq -o /tmp/pgnb && /tmp/pgnb "host=127.0.0.1 port=54330 user=postgres"
pg_ctl -D $D -m fast -w stop
```

`PQconnectStart/Poll`, `PQsendQueryParams` + `PQflush`/`PQconsumeInput`/`PQisBusy` поверх `poll()`
на `PQsocket` — работает. 2000 upsert: по одному 65,0 мкс на запрос, pipeline (`PQenterPipelineMode`,
`PQpipelineSync`) — 29,1 мкс (×2,2).

## mariadb_nb.cpp — MariaDB Connector/C 3.4.10, неблокирующий API

Временный сервер (MariaDB 13.0.2):

```
D=/tmp/cbot_my_probe; mkdir -p $D
mariadb-install-db --no-defaults --datadir=$D/data --auth-root-authentication-method=normal --skip-test-db
mariadbd --no-defaults --datadir=$D/data --port=33069 --bind-address=127.0.0.1 --socket=$D/sock \
  --pid-file=$D/pid --skip-grant-tables --log-error=$D/err.log &
# готов, когда появился $D/sock; остановка:
mariadb-admin --no-defaults -S $D/sock -u root shutdown
g++ -std=c++23 -O2 mariadb_nb.cpp -I/usr/include/mysql -lmariadb -o /tmp/mariadb_nb && /tmp/mariadb_nb 127.0.0.1 33069
```

`MYSQL_OPT_NONBLOCK`, `mysql_real_connect_start/_cont` по IP (подключение 3 раза вернуло «ждать»),
`mysql_stmt_prepare/execute/store_result_start/_cont` с `?`-параметром: каждый из 2000 запросов
хотя бы раз вернул «ждать» — вызовы не блокируются. `mysql_stmt_fetch` после `store_result` сокет
не трогает. Подготовленный upsert по одному — 45,6–49,7 мкс. `?` внутри `'x?'` — не параметр.

## Valkey 9.2.0 (вместо Redis)

```
valkey-server --port 63799 --bind 127.0.0.1 --save "" --appendonly no --dir $D --daemonize no &
valkey-cli -p 63799 shutdown nosave
```

`EVAL` работает (нужен для `compare_and_set`).

## Пробы плана «хранилища: плагины» (2026-11-25, `lib/bench/bench_storage.cpp`, `openssl-release`)

- `bench_storage --probe`: прототип `op<R>` (готовое значение без кадра / обёрнутая `task`) —
  значение, исключение в обоих путях, остановка во время ожидания не возобновляет вызывающего;
  метка «внутри транзакции» видна вложенной корутине по цепочке `promise_base::parent` и не видна
  другой задаче того же цикла; `sizeof(promise_base)` = 40, с ещё одним `bool` — 40 (влезает в
  выравнивание). Все PASS.
- `bench_storage 5000000` (3 прогона): `ready` 10,1; `op_ready` 14,5 (×1,44); `static` 32,3–34,6;
  `op_task` 34,0–34,8 нс/оп. `op` — `bool` + `union { R }` + `task<R>`: вариант с
  `std::optional<R>` давал 14,9.
- `bench_storage --pg "host=127.0.0.1 port=54330 user=postgres" 2000` (временный кластер, как выше;
  load 2,9–3,3): `incr` 109,9–115,9 мкс, `get` 68,0–82,1 мкс — база для задачи 7.

## `await_shortcircuit/` — `co_await` в операнде `&&`, `||`, `?:` (2026-12-03, GCC 16.2.1)

Найдено в задаче 15 плана «хранилища: плагины»: `expect(co_await people.remove(1) &&
!(co_await people.get(1)), …)` выполнял `get` раньше `remove`. В аргументе вызова и в операнде
`co_return` GCC вычисляет операнд **каждого** `co_await` заранее, не глядя на `&&`/`||`/`?:`, а при
нетривиальном результате (`std::optional<std::string>`) и само ожидание идёт не по порядку (правое
раньше левого). Инициализация переменной и условие `if` — верны. Баги GCC: PR 101027 (открыт с
2021), 101244, 114728, 123863. Правило проекта: `co_await` в операнде `&&`, `||`, `?:` — только в
инициализации переменной или в условии `if`/`while`; иначе — сначала в именованную переменную.

    g++ -std=c++26 -O2 await_shortcircuit/main.cpp -o /tmp/await_sc && /tmp/await_sc

Итог: переменная и `if` — ok; аргумент `&&`, `||`, `?:`, простое левое `false`, порядок с
`optional<string>`, `co_return` — WRONG (6 из 8).
