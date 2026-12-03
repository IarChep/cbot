// Probe (storage plugin design): what a storage call costs in the library itself, without I/O.
// One op = read an existing short key from an in-process map, the same work in every row:
//   static      provider type known at compile time, coroutine member (1 frame per op + caller's)
//   virtual     same provider behind a virtual interface (what the old kv_store did)
//   virt&&      virtual, key passed by && (no extra move per layer)
//   fntable     hand-made static table of function pointers (no virtual)
//   variant     closed set of providers, std::visit per op
//   ready       static provider whose hit completes without a coroutine frame (await_ready = true)
//   chain7      static, but 7 nested coroutine frames per op (the depth of the old sql_store::get)
//   db_any      the facade over a "memory" role from the config: database::get<std::string> (adds JSON parse)
//   db_static   the same role bound in code: static_database<memory_provider>::get<std::string>
//   coll_any    a collection<std::string, std::string> over the same role (JSON in records)
//   db_sqlite   database::get<std::string> from a sqlite::memory: role: the SQL path (n / 50 ops)
//   op_ready    prototype op<R> holding a ready value (plan task 1: the shape of storage results)
//   op_task     prototype op<R> wrapping a task
//   mem_space   the memory provider's space (plan task 9): a hit without a frame
//   mem_any     the same through any_records (the config binding)
//   bench_storage [iterations]   (default 5'000'000; prints ns per op)
//   bench_storage --probe        op<R> under stop and exceptions; a mark found up the parent chain
//   bench_storage --pg "<postgres:// URL>" [n]   the facade over a postgres role: n incr + n get, and
//                                               n SELECT ? on the engine, us per op
import std;
import cbot.core;
import cbot.storage;
import cbot.storage.providers.memory;
import cbot.storage.database;
import cbot.storage.providers.postgres;
import cbot.storage.sql;
import cbot.storage.records;

using namespace cbot;
using opt_str = std::optional<std::string>;

namespace {

struct mem_records {
  std::unordered_map<std::string, std::string> m;
  task<opt_str> get(std::string key) {
    auto it = m.find(key);
    if (it == m.end()) co_return std::nullopt;
    co_return it->second;
  }
  // A hit is answered at once: no frame. (A real driver would return a frame-backed awaitable on a miss.)
  struct ready_get {
    opt_str v;
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    opt_str await_resume() { return std::move(v); }
  };
  ready_get get_ready(const std::string& key) {
    auto it = m.find(key);
    return {it == m.end() ? opt_str{} : opt_str{it->second}};
  }
};

struct other_records {  // a second alternative so the variant is not trivially single
  std::map<std::string, std::string> m;
  task<opt_str> get(std::string key) {
    auto it = m.find(key);
    if (it == m.end()) co_return std::nullopt;
    co_return it->second;
  }
};

struct records_iface {
  virtual ~records_iface() = default;
  virtual task<opt_str> get(std::string key) = 0;
};
template <class P>
struct erased final : records_iface {
  P p;
  task<opt_str> get(std::string key) override { return p.get(std::move(key)); }
};

// A hand-made static table of function pointers (what a vtable is, built by us): one table per
// provider type, a pointer to it and to the provider in the role object.
struct records_table {
  task<opt_str> (*get)(void* self, std::string key);
};
template <class P>
inline constexpr records_table table_of{[](void* self, std::string key) { return static_cast<P*>(self)->get(std::move(key)); }};
struct table_ref {
  const records_table* t;
  void* self;
  task<opt_str> get(std::string key) const { return t->get(self, std::move(key)); }
};

// Virtual, but the key is passed by && down to the provider: no extra std::string move per layer.
struct records_iface2 {
  virtual ~records_iface2() = default;
  virtual task<opt_str> get(std::string&& key) = 0;
};
template <class P>
struct erased2 final : records_iface2 {
  P p;
  task<opt_str> get(std::string&& key) override { return p.get(std::move(key)); }
};

using any_records = std::variant<other_records, mem_records>;

task<opt_str> via_variant(any_records& v, std::string key) {
  return std::visit([&](auto& p) { return p.get(std::move(key)); }, v);
}

task<opt_str> chain(mem_records& p, std::string key, int depth) {
  if (depth == 1) co_return co_await p.get(std::move(key));
  co_return co_await chain(p, std::move(key), depth - 1);
}

// Prototype of storage::op<R>: a ready value (no frame) or a task to await.
template <class R>
class op {
 public:
  op(R v) : ready_(true) { std::construct_at(&v_, std::move(v)); }
  op(task<R> t) : t_(std::move(t)) {}
  op(op&& o) noexcept(std::is_nothrow_move_constructible_v<R>) : ready_(o.ready_), t_(std::move(o.t_)) {
    if (ready_) std::construct_at(&v_, std::move(o.v_));
  }
  ~op() {
    if (ready_) std::destroy_at(&v_);
  }
  bool await_ready() const noexcept { return ready_; }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
    return t_.await_suspend(h);
  }
  R await_resume() { return ready_ ? std::move(v_) : t_.await_resume(); }

 private:
  bool ready_ = false;
  union {
    R v_;
  };
  task<R> t_;
};

op<opt_str> op_get_ready(mem_records& p, const std::string& k) {
  auto it = p.m.find(k);
  return opt_str(it == p.m.end() ? opt_str{} : opt_str{it->second});
}
op<opt_str> op_get_task(mem_records& p, const std::string& k) { return p.get(k); }

// An op<optional<record>> as an awaitable of opt_str, keeping a ready op frame-free.
struct value_of {
  storage::op<std::optional<storage::record>> o;
  bool await_ready() const noexcept { return o.await_ready(); }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
    return o.await_suspend(h);
  }
  opt_str await_resume() {
    auto r = o.await_resume();
    return r ? opt_str(std::move(r->value)) : opt_str{};
  }
};

const std::string key = "user:123456";  // SSO: no allocation for the key copy
const std::string value = "\"Ann\"";

// A typed get (JSON parsed: "Ann") as an awaitable of opt_str carrying `value`, frame-free when ready:
// the checksum stays the raw rows'.
template <class O>
struct parsed {
  O o;
  bool await_ready() const noexcept { return o.await_ready(); }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
    return o.await_suspend(h);
  }
  opt_str await_resume() {
    auto r = o.await_resume();
    return r && *r == "Ann" ? opt_str(value) : opt_str{};
  }
};
template <class O>
parsed(O) -> parsed<O>;

template <class F>
task<double> measure(long n, F op) {
  std::size_t sum = 0;
  auto t0 = std::chrono::steady_clock::now();
  for (long i = 0; i < n; ++i) {
    auto r = co_await op();
    sum += r ? r->size() : 0;
  }
  auto dt = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
  if (sum != std::size_t(n) * value.size()) throw std::runtime_error("bad checksum");
  co_return dt / double(n);
}

task<void> run_all(long n, bool pick_other) {
  mem_records st;
  st.m[key] = value;

  std::unique_ptr<records_iface> vi;
  if (pick_other) {
    auto e = std::make_unique<erased<other_records>>();
    e->p.m[key] = value;
    vi = std::move(e);
  } else {
    auto e = std::make_unique<erased<mem_records>>();
    e->p.m[key] = value;
    vi = std::move(e);
  }
  std::unique_ptr<records_iface2> vi2;
  if (pick_other) {
    auto e = std::make_unique<erased2<other_records>>();
    e->p.m[key] = value;
    vi2 = std::move(e);
  } else {
    auto e = std::make_unique<erased2<mem_records>>();
    e->p.m[key] = value;
    vi2 = std::move(e);
  }
  other_records ot;
  ot.m[key] = value;
  mem_records st2;
  st2.m[key] = value;
  table_ref tr = pick_other ? table_ref{&table_of<other_records>, &ot} : table_ref{&table_of<mem_records>, &st2};
  any_records va = pick_other ? any_records(other_records{}) : any_records(mem_records{});
  std::visit([](auto& p) { p.m[key] = value; }, va);

  std::map<std::string, std::string> roles{{"default", "memory"}};
  auto st_mem = co_await storage::shard_storage::open(std::move(roles), {});
  auto& db = st_mem->db();
  co_await db.set(key, std::string("Ann"));

  std::vector<std::pair<std::string_view, double>> rows;
  auto row = [&](std::string_view name, double ns) { rows.emplace_back(name, ns); };
  // CBOT_BENCH_ROWS=db_static,db_any: only these rows (a profile of one row)
  const char* only = std::getenv("CBOT_BENCH_ROWS");
  auto want = [only](std::string_view name) {
    if (!only) return true;
    for (auto part : std::views::split(std::string_view(only), ','))
      if (std::string_view(part.begin(), part.end()) == name) return true;
    return false;
  };
  if (want("static")) row("static", co_await measure(n, [&] { return st.get(key); }));
  if (want("virtual")) row("virtual", co_await measure(n, [&] { return vi->get(key); }));
  if (want("virt&&")) row("virt&&", co_await measure(n, [&] { return vi2->get(std::string(key)); }));
  if (want("fntable")) row("fntable", co_await measure(n, [&] { return tr.get(key); }));
  if (want("variant")) row("variant", co_await measure(n, [&] { return via_variant(va, key); }));
  if (want("op_ready")) row("op_ready", co_await measure(n, [&] { return op_get_ready(st, key); }));
  if (want("op_task")) row("op_task", co_await measure(n, [&] { return op_get_task(st, key); }));
  if (want("ready")) row("ready", co_await measure(n, [&] { return st.get_ready(key); }));
  if (want("chain7")) row("chain7", co_await measure(n, [&] { return chain(st, key, 7); }));
  // typed gets parse JSON; `parsed` maps the value back to the checksum without a frame
  auto& sdb = st_mem->bound<storage::memory_provider>("default");
  auto& coll = *co_await st_mem->cols().open<std::string, std::string>("bench");
  (void)co_await coll.put(key, std::string("Ann"));
  if (want("db_any")) row("db_any", co_await measure(n, [&] { return parsed(db.get<std::string>(key)); }));
  if (want("db_static")) row("db_static", co_await measure(n, [&] { return parsed(sdb.get<std::string>(key)); }));
  if (want("coll_any")) row("coll_any", co_await measure(n, [&] { return parsed(coll.get(key)); }));
  // the SQL path: a facade read from a sqlite::memory: role (pool, engine, offload to a pool thread)
  if (want("db_sqlite")) {
    std::map<std::string, std::string> sq{{"default", "sqlite::memory:"}};
    auto st_sql = co_await storage::shard_storage::open(std::move(sq), {});
    co_await st_sql->db().set(key, std::string("Ann"));
    row("db_sqlite", co_await measure(n / 50, [&] { return parsed(st_sql->db().get<std::string>(key)); }));
  }
  // the memory provider of plan task 9: a hit answered without a frame, directly and through any_records
  auto mp = co_await storage::memory_provider::open(storage::parse_url("memory"));
  auto msp = co_await mp.open_space({"bench"});
  (void)co_await msp.put(key, value, {}, {});
  auto many = storage::make_any_records<storage::memory_provider>(msp);
  if (want("mem_space")) row("mem_space", co_await measure(n, [&] { return value_of(msp.get(key, {})); }));
  if (want("mem_any")) row("mem_any", co_await measure(n, [&] { return value_of(many.get(key)); }));
  for (auto& [name, ns] : rows) std::println("{:<10} {:7.1f} ns/op", name, ns);
}

// ---- --probe -------------------------------------------------------------------------------

int failures = 0;
void check(bool ok, std::string_view what) {
  std::println("{} {}", ok ? "PASS" : "FAIL", what);
  if (!ok) ++failures;
}

task<int> throws_later() {
  co_await sleep(std::chrono::milliseconds(1));
  throw std::runtime_error("late");
}
op<int> op_throwing(bool ready) {
  if (ready) throw std::runtime_error("early");  // a ready path that fails throws at the call
  return throws_later();
}
task<int> waits_long() {
  co_await sleep(std::chrono::seconds(10));
  co_return 1;
}
task<int> awaits_op(op<int> o) { co_return co_await std::move(o); }

// The promise of the calling coroutine (resumes at once).
struct self_promise {
  detail::promise_base* p = nullptr;
  bool await_ready() const noexcept { return false; }
  template <class P>
  bool await_suspend(std::coroutine_handle<P> h) noexcept {
    p = detail::base_of(h);
    return false;
  }
  detail::promise_base* await_resume() const noexcept { return p; }
};

// A transaction marks its own frame; ask() walks up the parent chain. Prototype: a set of marked
// promises (production: a bool in promise_base, see the frame size check below).
std::unordered_set<const detail::promise_base*> marked;
task<bool> inside_marked() {
  for (auto* p = co_await self_promise{}; p; p = p->parent)
    if (marked.contains(p)) co_return true;
  co_return false;
}
task<bool> helper() { co_return co_await inside_marked(); }
task<bool> tx_like(std::move_only_function<task<bool>()> body, event& entered, event& release) {
  auto* me = co_await self_promise{};
  marked.insert(me);
  entered.set();
  auto r = co_await body();
  co_await release.wait();
  marked.erase(me);
  co_return r;
}

task<void> probe() {
  check(co_await awaits_op(op<int>(7)) == 7, "op ready value");
  bool threw = false;
  try {
    (void)co_await awaits_op(op_throwing(false));
  } catch (const std::runtime_error& e) {
    threw = std::string_view(e.what()) == "late";
  }
  check(threw, "op task path: exception reaches the awaiter");
  threw = false;
  try {
    (void)co_await awaits_op(op_throwing(true));
  } catch (const std::runtime_error& e) {
    threw = std::string_view(e.what()) == "early";
  }
  check(threw, "op ready path: exception at the call");
  {
    scope sc;
    bool finished = false;
    sc.spawn([](bool& f) -> task<void> {
      (void)co_await op<int>(waits_long());
      f = true;
    }(finished));
    co_await sleep(std::chrono::milliseconds(5));
    sc.request_stop();
    co_await sc.join();
    check(!finished, "op task path: a stopped await does not resume the caller");
  }
  {
    event entered, release;
    scope sc;
    bool in_tx = false, other = true;
    sc.spawn([](bool& r, event& e, event& rel) -> task<void> {
      r = co_await tx_like([]() -> task<bool> { co_return co_await helper(); }, e, rel);
    }(in_tx, entered, release));
    co_await entered.wait();
    other = co_await helper();  // another task of the same loop while the transaction is open
    release.set();
    co_await sc.join();
    check(in_tx, "mark: seen from a nested helper inside the transaction");
    check(!other, "mark: not seen by another task of the same shard");
  }
  std::println("sizeof(promise_base) = {}, sizeof(promise<int>) = {}", sizeof(detail::promise_base),
               sizeof(detail::promise<int>));
  struct with_one_more_bool : detail::promise_base {
    bool tx = false;
  };
  check(sizeof(with_one_more_bool) == sizeof(detail::promise_base) ||
            sizeof(with_one_more_bool) <= sizeof(detail::promise_base) + alignof(std::max_align_t),
        std::format("one more bool: {} bytes (base {})", sizeof(with_one_more_bool), sizeof(detail::promise_base)));
}

// ---- --pg ----------------------------------------------------------------------------------

task<void> pg_bench(std::string url, long n) {
  std::map<std::string, std::string> roles{{"default", url}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  auto& db = st->db();
  co_await db.set("bench:k", std::string("v"));
  auto t0 = std::chrono::steady_clock::now();
  for (long i = 0; i < n; ++i) (void)co_await db.incr("bench:counter");
  auto t1 = std::chrono::steady_clock::now();
  for (long i = 0; i < n; ++i) (void)co_await db.get<std::string>("bench:k");
  auto t2 = std::chrono::steady_clock::now();
  auto us = [&](auto a, auto b) { return std::chrono::duration<double, std::micro>(b - a).count() / double(n); };
  std::println("postgres incr {:.1f} us/op, get {:.1f} us/op ({} each)", us(t0, t1), us(t1, t2), n);
  // the same statement through the facade (config binding) and through the provider's engine
  auto t3 = std::chrono::steady_clock::now();
  for (long i = 0; i < n; ++i) (void)co_await db.run("SELECT ?", {std::int64_t{i}});
  auto t4 = std::chrono::steady_clock::now();
  auto p = co_await storage::postgres_provider::open(storage::parse_url(url));
  storage::sql_engine<storage::postgres_provider> e(std::move(p), 1);
  (void)co_await e.query("SELECT 1");
  auto t5 = std::chrono::steady_clock::now();
  for (long i = 0; i < n; ++i) (void)co_await e.query("SELECT ?", {std::int64_t{i}});
  auto t6 = std::chrono::steady_clock::now();
  std::println("postgres SELECT ?: facade {:.1f} us/op, engine {:.1f} us/op", us(t3, t4), us(t5, t6));
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::string_view(argv[1]) == "--probe") {
    event_loop loop;
    loop.run(probe());
    std::println("{} failed", failures);
    return failures ? 1 : 0;
  }
  if (argc > 2 && std::string_view(argv[1]) == "--pg") {
    event_loop loop;
    loop.run(pg_bench(argv[2], argc > 3 ? std::atol(argv[3]) : 2000));
    return 0;
  }
  long n = argc > 1 ? std::atol(argv[1]) : 5'000'000;
  bool pick_other = argc > 2;  // opaque to the optimizer: the virtual and variant targets are runtime choices
  event_loop loop;
  loop.run(run_all(n, pick_other));
}
