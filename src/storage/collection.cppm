// Collections (storage spec 5): everything stored, the library's data and the user's, is a named
// typed collection K -> T in a role. A row type (an aggregate of scalars) in a role with SQL gets a
// column per field; anything else is JSON in a record space. The table or prefix comes from the
// config, then [[=cbot::table]], then cbot_<name>. A user's own type marked
// [[=cbot::collection_impl("name")]] replaces the library's for that name.
export module cbot.storage.collection;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;
import cbot.storage.roles;

export namespace cbot::storage {

// ---- keys ----

namespace keys {

template <class K>
concept tuple_key = requires { std::tuple_size<K>::value; };
template <class K>
concept scalar_key = std::integral<K> || std::same_as<K, std::string>;

template <scalar_key P>
void encode_part(std::string& out, const P& p, bool in_tuple) {
  if constexpr (std::integral<P>) {
    out += std::to_string(p);
  } else {
    if (in_tuple && p.find('\x1f') != std::string::npos)
      throw storage_error(storage_errc::invalid, "collection key: a part of a composite key may not hold the byte 0x1F");
    out += p;
  }
}
template <scalar_key P>
P decode_part(std::string_view s) {
  if constexpr (std::integral<P>) {
    P v{};
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || p != s.data() + s.size()) throw storage_error(storage_errc::invalid, "collection key: not an integer");
    return v;
  } else {
    return std::string(s);
  }
}

// An integer as its decimal text, a string as it is, a pair/tuple as its parts joined by 0x1F.
template <class K>
std::string encode(const K& k) {
  std::string out;
  if constexpr (tuple_key<K>) {
    [&]<std::size_t... I>(std::index_sequence<I...>) {
      ((out += (I ? "\x1f" : ""), encode_part(out, std::get<I>(k), true)), ...);
    }(std::make_index_sequence<std::tuple_size_v<K>>{});
  } else {
    encode_part(out, k, false);
  }
  return out;
}
template <class K>
K decode(std::string_view s) {
  if constexpr (tuple_key<K>) {
    K k{};
    std::size_t pos = 0;
    [&]<std::size_t... I>(std::index_sequence<I...>) {
      (([&] {
         auto end = s.find('\x1f', pos);
         auto part = s.substr(pos, end == s.npos ? s.npos : end - pos);
         std::get<I>(k) = decode_part<std::tuple_element_t<I, K>>(part);
         pos = end == s.npos ? s.size() : end + 1;
       }()),
       ...);
    }(std::make_index_sequence<std::tuple_size_v<K>>{});
    return k;
  } else {
    return decode_part<K>(s);
  }
}
// The shard hint of a key: an integer, or the first integer of a composite key (a chat id).
template <class K>
std::optional<std::int64_t> hint(const K& k) {
  if constexpr (std::integral<K>) {
    return std::int64_t(k);
  } else if constexpr (tuple_key<K>) {
    if constexpr (std::integral<std::tuple_element_t<0, K>>) return std::int64_t(std::get<0>(k));
    return std::nullopt;
  } else {
    return std::nullopt;
  }
}

}  // namespace keys

// ---- rows: a type stored as a column per field ----

template <class T>
concept row_type = std::is_class_v<T> && std::is_aggregate_v<T> && rows::row_fields_ok<T>();

namespace row_map {

consteval std::meta::info key_member(std::meta::info t) {
  for (auto m : std::meta::nonstatic_data_members_of(t, std::meta::access_context::unprivileged()))
    if (rows::is_key_field(m)) return m;
  return ^^void;
}
template <class T>
constexpr bool has_key = key_member(^^T) != ^^void;

template <class F>
struct unopt {
  using type = F;
};
template <class V>
struct unopt<std::optional<V>> {
  using type = V;
};
template <class F>
std::string type_of(const sql_dialect& d) {
  using V = typename unopt<F>::type;
  if constexpr (std::same_as<V, std::string>) return std::string(d.text_type);
  else if constexpr (std::floating_point<V>) return std::string(d.real_type);
  else return std::string(d.int_type);
}

// The value columns: every field but the key and the version.
template <class T>
std::vector<column_def> columns(const sql_dialect& d) {
  std::vector<column_def> out;
  template for (constexpr auto m : rows::fields_of<T>()) {
    if constexpr (!rows::is_key_field(m) && !rows::is_version_field(m)) {
      using F = [:std::meta::type_of(m):];
      out.push_back(column_def{std::string(rows::column_of(m)), type_of<F>(d), rows::is_opt<F>});
    }
  }
  return out;
}
template <class T>
std::vector<sql_value> values(const T& t) {
  std::vector<sql_value> out;
  template for (constexpr auto m : rows::fields_of<T>()) {
    if constexpr (!rows::is_key_field(m) && !rows::is_version_field(m)) out.push_back(rows::to_sql(t.[:m:]));
  }
  return out;
}
template <class T, class K>
T from(std::vector<sql_value>& vals, const K& key, std::uint64_t version) {
  T t{};
  std::size_t i = 0;
  template for (constexpr auto m : rows::fields_of<T>()) {
    using F = [:std::meta::type_of(m):];
    if constexpr (rows::is_key_field(m)) {
      if constexpr (std::is_assignable_v<F&, const K&>) t.[:m:] = key;
    } else if constexpr (rows::is_version_field(m)) {
      t.[:m:] = F(version);
    } else {
      t.[:m:] = rows::from_sql<F>(vals[i++], rows::column_of(m));
    }
  }
  return t;
}
template <class T>
std::string table_of() {
  if constexpr (std::meta::annotations_of_with_type(^^T, ^^cbot::table_t).size() > 0)
    return std::string(std::meta::extract<cbot::table_t>(std::meta::annotations_of_with_type(^^T, ^^cbot::table_t)[0]).name);
  else
    return {};
}

// The statements of a row type's table (not a coroutine: reflection stays out of coroutine frames).
template <class K, class T>
table_statements statements(const sql_dialect& d, const std::string& name, const std::optional<std::string>& configured) {
  auto table = configured ? *configured : table_of<T>();
  if (table.empty()) table = "cbot_" + name;
  std::string key_col = "key";
  if constexpr (has_key<T>) key_col = std::string(rows::column_of(key_member(^^T)));
  std::string key_type = std::integral<K> ? std::string(d.int_type) : std::string(d.key_text_type);
  return build_table_statements(d, table, key_col, key_type, columns<T>(d));
}

}  // namespace row_map

// The DDL of a row type's table, for one's own migration tool. The key column takes the type of the
// [[=cbot::key]] field (text without one).
template <class T>
  requires row_type<T>
std::string schema_sql(const sql_dialect& d, std::string_view table) {
  if constexpr (row_map::has_key<T>) {
    using K = [:std::meta::type_of(row_map::key_member(^^T)):];
    return row_map::statements<K, T>(d, std::string(table), std::string(table)).create_table;
  } else {
    return row_map::statements<std::string, T>(d, std::string(table), std::string(table)).create_table;
  }
}

template <class T>
struct versioned_value {
  T value;
  std::uint64_t version = 0;
};

// ---- a user's implementation of a collection ----

struct collection_impl_base {
  virtual ~collection_impl_base() = default;
};
template <class K, class T>
struct collection_impl_iface : collection_impl_base {
  virtual task<std::optional<T>> get(const K& k) = 0;
  virtual task<std::uint64_t> put(const K& k, const T& v) = 0;
  virtual task<bool> create(const K& k, const T& v) = 0;
  virtual task<bool> replace(const K& k, const T& v, std::uint64_t expected) = 0;
  virtual task<bool> remove(const K& k, std::optional<std::uint64_t> expected) = 0;
};

template <class C>
concept collection_impl_type = requires(C& c, const typename C::key_type& k, const typename C::value_type& v,
                                        std::uint64_t ver, std::optional<std::uint64_t> exp, role_handle& r) {
  C(r);
  { c.get(k) };
  { c.put(k, v) };
  { c.create(k, v) };
  { c.replace(k, v, ver) };
  { c.remove(k, exp) };
};

namespace coll {
template <collection_impl_type C>
struct impl_adapter final : collection_impl_iface<typename C::key_type, typename C::value_type> {
  using K = typename C::key_type;
  using T = typename C::value_type;
  C c;
  explicit impl_adapter(role_handle& r) : c(r) {}
  task<std::optional<T>> get(const K& k) override { co_return co_await c.get(k); }
  task<std::uint64_t> put(const K& k, const T& v) override { co_return co_await c.put(k, v); }
  task<bool> create(const K& k, const T& v) override { co_return co_await c.create(k, v); }
  task<bool> replace(const K& k, const T& v, std::uint64_t e) override { co_return co_await c.replace(k, v, e); }
  task<bool> remove(const K& k, std::optional<std::uint64_t> e) override { co_return co_await c.remove(k, e); }
};
template <collection_impl_type C>
std::unique_ptr<collection_impl_base> make_impl(role_handle& r) {
  return std::make_unique<impl_adapter<C>>(r);
}
using impl_factory = std::unique_ptr<collection_impl_base> (*)(role_handle&);
struct impl_entry {
  std::type_index key, value;
  impl_factory make;
};
void register_impl(std::string name, impl_entry e);
std::optional<impl_entry> find_impl(const std::string& name);
}  // namespace coll

// C replaces the library's collection `name` (before the shards start; cbot::bot registers the
// ones its scan finds). C has key_type, value_type, C(role_handle&) and get/put/create/replace/remove.
template <collection_impl_type C>
void register_collection_impl(std::string name) {
  coll::register_impl(std::move(name), {typeid(typename C::key_type), typeid(typename C::value_type), &coll::make_impl<C>});
}

// ---- the collection ----

struct collection_base {
  virtual ~collection_base() = default;
};

template <class K, class T>
class collection final : public collection_base {
 public:
  collection(std::string name, any_records* records, std::chrono::milliseconds ttl)
      : name_(std::move(name)), records_(records), ttl_(ttl) {}
  collection(std::string name, any_sql* sql, std::shared_ptr<const table_statements> st, std::chrono::milliseconds ttl)
      : name_(std::move(name)), table_(std::in_place, *sql, std::move(st)), ttl_(ttl) {}
  collection(std::string name, std::unique_ptr<collection_impl_iface<K, T>> impl)
      : name_(std::move(name)), impl_(std::move(impl)) {}

  std::string_view name() const noexcept { return name_; }

  // A hit in memory is answered without a coroutine frame.
  op<std::optional<T>> get(const K& k) {
    if (records_) {
      auto o = records_->get(keys::encode(k), {.shard_hint = keys::hint(k)});
      if (o.await_ready()) return ready(o.await_resume());
      return get_record(std::move(o));
    }
    if (table_) return get_row(k);
    return impl_->get(k);
  }
  op<std::optional<versioned_value<T>>> get_versioned(const K& k) {
    if (records_) return get_record_versioned(records_->get(keys::encode(k), {.shard_hint = keys::hint(k)}));
    if (table_) return get_row_versioned(k);
    throw storage_error(storage_errc::unsupported, std::format("collection '{}': no versions in its implementation", name_));
  }
  op<std::uint64_t> put(const K& k, const T& v) {
    if (records_) return records_->put(keys::encode(k), json_of(v), ttl_, {.shard_hint = keys::hint(k)});
    if constexpr (row_type<T>)
      if (table_) return table_->put(sql_key(k), row_map::values(v), ttl_);
    return impl_->put(k, v);
  }
  op<bool> create(const K& k, const T& v) {
    if (records_) return records_->create(keys::encode(k), json_of(v), ttl_, {.shard_hint = keys::hint(k)});
    if constexpr (row_type<T>)
      if (table_) return table_->create(sql_key(k), row_map::values(v), ttl_);
    return impl_->create(k, v);
  }
  op<bool> replace(const K& k, const T& v, std::uint64_t expected) {
    if (records_) return records_->replace(keys::encode(k), json_of(v), expected, ttl_, {.shard_hint = keys::hint(k)});
    if constexpr (row_type<T>)
      if (table_) return table_->replace(sql_key(k), row_map::values(v), expected, ttl_);
    return impl_->replace(k, v, expected);
  }
  op<bool> remove(const K& k, std::optional<std::uint64_t> expected = {}) {
    if (records_) return records_->remove(keys::encode(k), expected, {.shard_hint = keys::hint(k)});
    if (table_) return table_->remove(sql_key(k), expected);
    return impl_->remove(k, expected);
  }
  // Many keys at once, each value with its version (0 when the implementation keeps none), in the
  // order of `keys`; an absent key is an empty slot. A SQL table reads them with
  // SELECT ... WHERE key IN (...) in chunks of 256; records read them concurrently.
  task<std::vector<std::optional<versioned_value<T>>>> get_many(std::span<const K> keys) {
    std::vector<std::optional<versioned_value<T>>> out(keys.size());
    if (table_) {
      if constexpr (row_type<T>) {
        std::vector<sql_value> ks;
        ks.reserve(keys.size());
        for (auto& k : keys) ks.push_back(sql_key(k));
        auto rows = co_await table_->get_many(std::move(ks));
        std::multimap<sql_value, std::size_t> slots;  // a key asked twice gets the row in both slots
        for (std::size_t i = 0; i < keys.size(); ++i) slots.emplace(sql_key(keys[i]), i);
        for (auto& [key, r] : rows) {
          auto [b, e] = slots.equal_range(key);
          if (b == e) continue;
          versioned_value<T> got;  // named: a braced temporary in a looping coroutine is an ICE in GCC 16
          got.value = row_map::from<T>(r.values, keys[b->second], r.version);
          got.version = r.version;
          for (auto it = std::next(b); it != e; ++it) out[it->second] = got;
          out[b->second] = std::move(got);
        }
      }
    } else if (records_) {
      std::vector<task<std::optional<versioned_value<T>>>> reads;
      reads.reserve(keys.size());
      for (auto& k : keys) reads.push_back(as_task(get_versioned(k)));
      out = co_await when_all(std::move(reads));
    } else {
      for (std::size_t i = 0; i < keys.size(); ++i) {
        auto v = co_await impl_->get(keys[i]);
        if (!v) continue;
        versioned_value<T> got;
        got.value = std::move(*v);
        out[i] = std::move(got);
      }
    }
    co_return out;
  }
  // get_many is one statement per chunk (a SQL table), not one read per key.
  bool reads_in_batches() const noexcept { return table_.has_value(); }

  // An integer collection: atomic add (absent counts as 0).
  op<std::int64_t> add(const K& k, std::int64_t delta)
    requires std::integral<T>
  {
    if (records_) return records_->add(keys::encode(k), delta, {.shard_hint = keys::hint(k)});
    throw storage_error(storage_errc::unsupported, std::format("collection '{}': add needs a record space", name_));
  }
  // Keys starting with `prefix` (a text key), by key.
  task<std::vector<std::pair<K, T>>> scan(std::string prefix)
    requires std::same_as<K, std::string>
  {
    std::vector<std::pair<K, T>> out;
    if (records_) {
      auto rs = co_await records_->scan(std::move(prefix));
      for (auto& [k, r] : rs) out.emplace_back(k, parse_value(r.value, k));
    } else if (table_) {
      if constexpr (row_type<T>) {
        auto rs = co_await table_->scan(std::move(prefix));
        for (auto& [k, r] : rs) out.emplace_back(k, row_map::from<T>(r.values, k, r.version));
      }
    } else {
      throw storage_error(storage_errc::unsupported, std::format("collection '{}': no scan in its implementation", name_));
    }
    co_return out;
  }
  // Every record, by key; any key type (a composite key is decoded from its stored text).
  task<std::vector<std::pair<K, T>>> scan() {
    std::vector<std::pair<K, T>> out;
    if (records_) {
      auto rs = co_await records_->scan(std::string());
      for (auto& [k, r] : rs) out.emplace_back(keys::decode<K>(k), parse_value(r.value, k));
    } else if (table_) {
      if constexpr (row_type<T>) {
        auto rs = co_await table_->scan(std::string());
        for (auto& [k, r] : rs) {
          auto key = keys::decode<K>(k);  // the typed key fills the [[=cbot::key]] field (text would not, for an integer)
          out.emplace_back(key, row_map::from<T>(r.values, key, r.version));
        }
      }
    } else {
      throw storage_error(storage_errc::unsupported, std::format("collection '{}': no scan in its implementation", name_));
    }
    co_return out;
  }

 private:
  static sql_value sql_key(const K& k) {
    if constexpr (std::integral<K>) return std::int64_t(k);
    else return keys::encode(k);
  }
  std::string json_of(const T& v) const {
    if constexpr (json::serializable<T>) return json::serialize(v);
    else throw storage_error(storage_errc::unsupported, std::format("collection '{}': the type is not JSON-serializable", name_));
  }
  void read_into(const std::string& text, T& out, std::string_view key) const {
    if constexpr (json::serializable<T>) {
      if (auto r = json::parse_into(text, out); !r)
        throw storage_error(storage_errc::invalid, std::format("collection '{}' key '{}': {}", name_, key, r.error()));
    } else {
      throw storage_error(storage_errc::unsupported, std::format("collection '{}': the type is not JSON-serializable", name_));
    }
  }
  T parse_value(const std::string& text, std::string_view key) const {
    T out{};
    read_into(text, out, key);
    return out;
  }
  std::optional<T> parse(std::optional<record> r) const {
    if (!r) return std::nullopt;
    std::optional<T> v(std::in_place);
    read_into(r->value, *v, "");
    return v;
  }
  // The value read straight into the optional the op holds: one move of it, into the op.
  op<std::optional<T>> ready(std::optional<record> r) const {
    if (!r) return op<std::optional<T>>(std::optional<T>());
    std::optional<T> v(std::in_place);
    read_into(r->value, *v, "");
    return op<std::optional<T>>(std::in_place, std::move(v));
  }
  task<std::optional<T>> get_record(op<std::optional<record>> o) { co_return parse(co_await std::move(o)); }
  task<std::optional<versioned_value<T>>> get_record_versioned(op<std::optional<record>> o) {
    auto r = co_await std::move(o);
    if (!r) co_return std::nullopt;
    co_return versioned_value<T>{parse_value(r->value, ""), r->version};
  }
  template <class R>
  static task<R> as_task(op<R> o) {
    co_return co_await std::move(o);
  }
  task<std::optional<T>> get_row(K k) {
    auto r = co_await table_->get(sql_key(k));
    if (!r) co_return std::nullopt;
    if constexpr (row_type<T>) co_return row_map::from<T>(r->values, k, r->version);
    else co_return std::nullopt;
  }
  task<std::optional<versioned_value<T>>> get_row_versioned(K k) {
    auto r = co_await table_->get(sql_key(k));
    if (!r) co_return std::nullopt;
    if constexpr (row_type<T>) co_return versioned_value<T>{row_map::from<T>(r->values, k, r->version), r->version};
    else co_return std::nullopt;
  }

  std::string name_;
  any_records* records_ = nullptr;
  std::optional<sql_table<any_sql>> table_;  // only for a row type
  std::unique_ptr<collection_impl_iface<K, T>> impl_;
  std::chrono::milliseconds ttl_{};
};

// "collections": {"<name>": {...}} as the storage sees it (the config's collection_config).
struct collection_settings {
  std::optional<std::string> role;    // a storage role (default: "default")
  std::optional<std::string> table;   // SQL table (default: [[=cbot::table]], then cbot_<name>)
  std::optional<std::string> prefix;  // key prefix in key-value stores (default: <name>)
  std::optional<std::int64_t> ttl_s;  // records expire after this many seconds
  std::optional<std::string> schema;  // create | validate | off (default: create)
};

// The collections of one shard, opened on first use and kept.
class collections {
 public:
  collections(std::map<std::string, role_handle*> roles, std::map<std::string, collection_settings> settings)
      : roles_(std::move(roles)), settings_(std::move(settings)) {}
  collections(const collections&) = delete;
  collections& operator=(const collections&) = delete;
  inline ~collections() { tasks_.request_stop(); }

  // The role a collection is in: collections.<name>.role, else "default".
  inline std::string role_of(const std::string& name) const {
    auto it = settings_.find(name);
    return it != settings_.end() && it->second.role ? *it->second.role : std::string("default");
  }

  // `defaults`: the library's own settings of a collection (the FSM's TTL); the config's win.
  template <class K, class T>
  inline task<collection<K, T>*> open(std::string name, collection_settings defaults = {}) {
    if (auto it = open_.find(name); it != open_.end()) co_return checked<K, T>(name, it->second);
    auto s = settings_.contains(name) ? settings_.at(name) : collection_settings{};
    if (!s.role) s.role = std::move(defaults.role);
    if (!s.table) s.table = std::move(defaults.table);
    if (!s.prefix) s.prefix = std::move(defaults.prefix);
    if (!s.ttl_s) s.ttl_s = defaults.ttl_s;
    if (!s.schema) s.schema = std::move(defaults.schema);
    auto role_name = s.role.value_or("default");
    auto r = roles_.find(role_name);
    if (r == roles_.end())
      throw config_error(std::format("collections.{}: no storage role \"{}\"", name, role_name));
    auto& role = *r->second;
    std::chrono::milliseconds ttl{s.ttl_s.value_or(0) * 1000};
    auto what = "collections." + name;
    auto mode = s.schema ? schema_mode_of(*s.schema, what) : schema_mode::create;
    std::unique_ptr<collection<K, T>> c;
    if (auto impl = coll::find_impl(name)) {
      if (impl->key != std::type_index(typeid(K)) || impl->value != std::type_index(typeid(T)))
        throw config_error(std::format("collections.{}: its collection_impl has another key or value type", name));
      auto base = impl->make(role);
      std::unique_ptr<collection_impl_iface<K, T>> typed(static_cast<collection_impl_iface<K, T>*>(base.release()));
      c = std::make_unique<collection<K, T>>(name, std::move(typed));
    } else if (row_type<T> && role.records_over_sql()) {  // a SQL database: a column per field
      if constexpr (row_type<T>) {
        auto& sql = *role.sql();
        auto st = std::make_shared<const table_statements>(row_map::statements<K, T>(sql.dialect(), name, s.table));
        co_await apply_schema(sql, sql.dialect(), *st, mode, what);
        if (ttl.count() > 0 && shard_id() == 0) tasks_.spawn(purge_loop(sql, st));
        c = std::make_unique<collection<K, T>>(name, &sql, std::move(st), ttl);
      }
    } else {
      static_assert(json::serializable<T> || row_type<T>, "collection<K, T>: T must be a row type or JSON-serializable");
      auto space = role.records_over_sql() ? s.table.value_or("cbot_" + name) : s.prefix.value_or(name);
      auto* rec = co_await role.records({.name = space, .schema = mode});
      c = std::make_unique<collection<K, T>>(name, rec, ttl);
    }
    auto* out = c.get();
    open_.emplace(name, entry{typeid(K), typeid(T), std::move(c)});
    co_return out;
  }

 private:
  struct entry {
    std::type_index key, value;
    std::unique_ptr<collection_base> c;
  };
  template <class K, class T>
  inline static collection<K, T>* checked(const std::string& name, entry& e) {
    if (e.key != std::type_index(typeid(K)) || e.value != std::type_index(typeid(T)))
      throw config_error(std::format("collections.{}: opened before with another key or value type", name));
    return static_cast<collection<K, T>*>(e.c.get());
  }

  std::map<std::string, role_handle*> roles_;
  std::map<std::string, collection_settings> settings_;
  std::map<std::string, entry> open_;
  scope tasks_{scope::errors::log};  // TTL purges; last member
};

}  // namespace cbot::storage
