// Roles (spec 3, 4.5): a role is the storage one URL opens on one shard — the provider, and what
// the library builds over it (the SQL engine and its pool, records over SQL), behind the config
// binding. Providers are registered by type: built-in ones in providers/builtin.cpp (the only
// place that knows them), others with register_provider<P> or found by cbot::bot<^^ns>.
export module cbot.storage.roles;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;

export namespace cbot::storage {

class role_handle {
 public:
  // What one provider type gives a role (built by register_provider<P>).
  struct holder {
    virtual ~holder() = default;
    virtual std::type_index type() const noexcept = 0;
    virtual void* provider() noexcept = 0;
    virtual any_sql* sql() noexcept = 0;
    virtual task<any_records> open_space(space_spec s) = 0;
    virtual bool records_over_sql() const noexcept = 0;
  };

  inline role_handle(std::string scheme, std::unique_ptr<holder> h) noexcept : scheme_(std::move(scheme)), h_(std::move(h)) {}

  inline std::string_view scheme() const noexcept { return scheme_; }
  // The SQL of the role (nullptr: the provider has none).
  inline any_sql* sql() noexcept { return h_->sql(); }
  // A record space, opened once per name: the provider's own, or built over its SQL.
  task<any_records*> records(space_spec s);
  // Its record spaces are tables of its SQL (no records of the provider's own): a transaction of
  // the role can hold them.
  inline bool records_over_sql() const noexcept { return h_->records_over_sql(); }
  // The provider itself, for what it offers beyond the facets (Lua, LISTEN, aggregations); nullptr
  // if the role is another provider (the "As" of Go CDK).
  template <class P>
  inline P* as() noexcept {
    return h_->type() == std::type_index(typeid(P)) ? static_cast<P*>(h_->provider()) : nullptr;
  }
  // What the role holds for provider type P (its engine, its records over SQL); nullptr if it is
  // another provider. For the static binding (storage::role<"name", P>).
  template <class P>
  auto* holder_as() noexcept;

 private:
  std::string scheme_;
  std::unique_ptr<holder> h_;
  std::map<std::string, std::unique_ptr<any_records>> spaces_;
};

namespace detail {

// The SQL part of a role: only for a provider with SQL (sql_engine<P> is constrained on it).
template <class P, bool = sql_provider<P>>
struct sql_part {
  any_sql* binding() noexcept { return nullptr; }
};
template <class P>
struct sql_part<P, true> {
  sql_engine<P> engine;
  any_sql sql_binding;
  std::optional<sql_records<P>> over_sql;  // records built over SQL, for a provider without its own
  sql_part(const P& p, std::size_t pool) : engine(p, pool), sql_binding(make_any_sql(engine)) {
    if constexpr (!records_provider<P>) over_sql.emplace(engine);
  }
  any_sql* binding() noexcept { return &sql_binding; }
};

template <storage_provider_type P>
struct provider_holder final : role_handle::holder {
  P p;
  sql_part<P> sql_side;

  provider_holder(P prov, std::size_t pool)
    requires sql_provider<P>
      : p(std::move(prov)), sql_side(p, pool) {}
  provider_holder(P prov, std::size_t)
    requires(!sql_provider<P>)
      : p(std::move(prov)) {}
  std::type_index type() const noexcept override { return typeid(P); }
  void* provider() noexcept override { return &p; }
  any_sql* sql() noexcept override { return sql_side.binding(); }
  bool records_over_sql() const noexcept override { return !records_provider<P>; }
  task<any_records> open_space(space_spec s) override {
    if constexpr (records_provider<P>) {
      auto sp = co_await p.open_space(std::move(s));
      co_return make_any_records<P>(std::move(sp));
    } else {
      auto sp = co_await sql_side.over_sql->open_space(std::move(s));
      co_return make_any_records<sql_records<P>>(std::move(sp));
    }
  }
};

template <storage_provider_type P>
task<std::unique_ptr<role_handle::holder>> open_holder(url u, std::size_t pool) {
  auto p = co_await P::open(u);
  co_return std::make_unique<provider_holder<P>>(std::move(p), pool);
}

using holder_factory = task<std::unique_ptr<role_handle::holder>> (*)(url, std::size_t);
}  // namespace detail

template <class P>
auto* role_handle::holder_as() noexcept {
  return h_->type() == std::type_index(typeid(P)) ? static_cast<detail::provider_holder<P>*>(h_.get()) : nullptr;
}

namespace detail {
// The same type under the same scheme again does nothing; another type throws std::logic_error.
void register_factory(std::string scheme, std::type_index type, holder_factory f);

}  // namespace detail

// Adds a provider type for a URL scheme (before the shards start).
template <storage_provider_type P>
void register_provider(std::string scheme) {
  detail::register_factory(std::move(scheme), typeid(P), &detail::open_holder<P>);
}

// Built-in and registered schemes, sorted.
std::vector<std::string> provider_schemes();

// Opens a role on the calling shard: its own connections. ?pool=N (1..256, default 1) sizes the
// SQL engine's pool. An unknown scheme throws config_error listing the available ones (the text
// never holds the URL: it may carry a password).
task<role_handle> open_role(std::string_view url_text);

}  // namespace cbot::storage

namespace cbot::storage::detail {
void register_builtin_providers();  // providers/builtin.cpp
}
