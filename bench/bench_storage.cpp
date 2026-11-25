// Probe (storage plugin design): what a storage call costs in the library itself, without I/O.
// One op = read an existing short key from an in-process map, the same work in every row:
//   static      provider type known at compile time, coroutine member (1 frame per op + caller's)
//   virtual     same provider behind a virtual interface (what kv_store does today)
//   virt&&      virtual, key passed by && (no extra move per layer)
//   fntable     hand-made static table of function pointers (no virtual)
//   variant     closed set of providers, std::visit per op
//   ready       static provider whose hit completes without a coroutine frame (await_ready = true)
//   chain7      static, but 7 nested coroutine frames per op (the depth of sql_store::get today)
//   kv_store    today's memory store: make_memory_kv(1)->get(key)
//   database    today's facade: database::get<std::string> (adds JSON parse)
//   bench_storage [iterations]   (default 5'000'000; prints ns per op)
import std;
import cbot.core;
import cbot.storage;
import cbot.storage.memory;
import cbot.storage.database;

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

const std::string key = "user:123456";  // SSO: no allocation for the key copy
const std::string value = "\"Ann\"";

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

  auto kv = storage::make_memory_kv(1);
  co_await kv->set(key, value);
  storage::database db(std::shared_ptr<storage::kv_store>(storage::make_memory_kv(1)));
  co_await db.kv().set(key, value);

  std::vector<std::pair<std::string_view, double>> rows;
  auto row = [&](std::string_view name, double ns) { rows.emplace_back(name, ns); };
  row("static", co_await measure(n, [&] { return st.get(key); }));
  row("virtual", co_await measure(n, [&] { return vi->get(key); }));
  row("virt&&", co_await measure(n, [&] { return vi2->get(std::string(key)); }));
  row("fntable", co_await measure(n, [&] { return tr.get(key); }));
  row("variant", co_await measure(n, [&] { return via_variant(va, key); }));
  row("ready", co_await measure(n, [&] { return st.get_ready(key); }));
  row("chain7", co_await measure(n, [&] { return chain(st, key, 7); }));
  row("kv_store", co_await measure(n, [&] { return kv->get(key); }));
  // database::get<T> parses JSON: compare as text to keep the checksum
  row("database", co_await measure(n, [&]() -> task<opt_str> {
    auto v = co_await db.get<std::string>(key);
    co_return v ? opt_str(value) : opt_str{};
  }));
  for (auto& [name, ns] : rows) std::println("{:<10} {:7.1f} ns/op", name, ns);
}

}  // namespace

int main(int argc, char** argv) {
  long n = argc > 1 ? std::atol(argv[1]) : 5'000'000;
  bool pick_other = argc > 2;  // opaque to the optimizer: the virtual and variant targets are runtime choices
  event_loop loop;
  loop.run(run_all(n, pick_other));
}
