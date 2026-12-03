module cbot.storage.providers.tiered;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;
import cbot.storage.records;
import cbot.storage.roles;

namespace cbot::storage {

namespace detail {
struct tiered_state {
  role_handle cache, persistent;
  std::chrono::milliseconds ttl;
  tiered_state(role_handle c, role_handle p, std::chrono::milliseconds t) : cache(std::move(c)), persistent(std::move(p)), ttl(t) {}
};
}  // namespace detail

namespace {

using ms = std::chrono::milliseconds;

// A cache entry: the persistent record's version (what a CAS needs), a newline, the value.
std::string entry(std::uint64_t version, std::string_view value) { return std::format("{}\n{}", version, value); }
std::optional<record> from_entry(std::optional<record> r) {
  if (!r) return std::nullopt;
  auto nl = r->value.find('\n');
  if (nl == r->value.npos) throw storage_error(storage_errc::invalid, "tiered: a cache entry without its version");
  std::uint64_t v = 0;
  std::from_chars(r->value.data(), r->value.data() + nl, v);
  return record{r->value.substr(nl + 1), v};
}
// A record that expires sooner than the cache's TTL leaves the cache with it.
ms cache_ttl(ms ttl, ms record_ttl) { return record_ttl.count() > 0 ? std::min(ttl, record_ttl) : ttl; }

task<std::optional<record>> miss(any_records* cache, any_records* persistent, ms ttl, std::string key, record_opts o) {
  auto p = co_await persistent->get(key, o);
  if (p) (void)co_await cache->put(key, entry(p->version, p->value), ttl, o);
  co_return p;
}
task<std::optional<record>> slow(op<std::optional<record>> c, any_records* cache, any_records* persistent, ms ttl,
                                 std::string key, record_opts o) {
  auto r = co_await std::move(c);
  if (r) co_return from_entry(std::move(r));
  co_return co_await miss(cache, persistent, ttl, std::move(key), o);
}
task<std::uint64_t> put_through(any_records* cache, any_records* persistent, ms ttl, std::string key, std::string value,
                                ms record_ttl, record_opts o) {
  auto v = co_await persistent->put(key, value, record_ttl, o);
  (void)co_await cache->put(key, entry(v, value), cache_ttl(ttl, record_ttl), o);
  co_return v;
}
// A write the cache cannot mirror (no new version known, or a refused CAS): the entry goes, so the
// next read (a CAS loop's retry) sees the persistent record.
template <class R>
task<R> then_drop(op<R> write, any_records* cache, std::string key, record_opts o) {
  auto r = co_await std::move(write);
  (void)co_await cache->remove(std::move(key), std::nullopt, o);
  co_return r;
}

task<tiered_space> open_both(std::shared_ptr<detail::tiered_state> st, space_spec s) {
  auto* cache = co_await st->cache.records(s);
  auto* persistent = co_await st->persistent.records(s);
  auto caps = persistent->caps();
  if (!caps.cas || !caps.ttl)
    throw config_error(std::format("storage tiered: its persistent role ({}:) has no versions or no TTL", st->persistent.scheme()));
  co_return tiered_space(cache, persistent, st->ttl);
}

}  // namespace

op<std::optional<record>> tiered_space::get(std::string key, record_opts o) {
  auto c = cache_->get(key, o);
  if (c.await_ready()) {  // memory: no frame for a hit
    auto r = c.await_resume();
    if (r) return from_entry(std::move(r));
    return miss(cache_, persistent_, ttl_, std::move(key), o);
  }
  return slow(std::move(c), cache_, persistent_, ttl_, std::move(key), o);
}
op<std::uint64_t> tiered_space::put(std::string key, std::string value, ms ttl, record_opts o) {
  return put_through(cache_, persistent_, ttl_, std::move(key), std::move(value), ttl, o);
}
op<bool> tiered_space::create(std::string key, std::string value, ms ttl, record_opts o) {
  return then_drop(persistent_->create(key, std::move(value), ttl, o), cache_, key, o);
}
op<bool> tiered_space::replace(std::string key, std::string value, std::uint64_t expected, ms ttl, record_opts o) {
  return then_drop(persistent_->replace(key, std::move(value), expected, ttl, o), cache_, key, o);
}
op<bool> tiered_space::remove(std::string key, std::optional<std::uint64_t> expected, record_opts o) {
  return then_drop(persistent_->remove(key, expected, o), cache_, key, o);
}
op<std::int64_t> tiered_space::add(std::string key, std::int64_t delta, record_opts o) {
  return then_drop(persistent_->add(key, delta, o), cache_, key, o);
}
op<std::vector<std::pair<std::string, record>>> tiered_space::scan(std::string prefix, record_opts o) {
  return persistent_->scan(std::move(prefix), o);
}

op<tiered_space> tiered_provider::open_space(space_spec s) { return open_both(state, std::move(s)); }
std::chrono::milliseconds tiered_provider::ttl() const noexcept { return state->ttl; }

std::string tiered_notice(std::string_view cache, std::string_view persistent, ms ttl) {
  return std::format("storage tiered ({}: over {}:): a write that bypasses this role is seen through it after up to {} "
                     "(the cache's ttl)",
                     cache, persistent, std::chrono::duration_cast<std::chrono::seconds>(ttl));
}

task<tiered_provider> tiered_provider::open(const url& u) {
  if (u.scheme != "tiered") throw config_error("storage URL: expected tiered");
  auto body = std::string_view(u.text).substr(std::string_view("tiered:").size());
  body = body.substr(0, body.find('?'));
  auto plus = body.find('+');
  if (plus == body.npos || body.find('+', plus + 1) != body.npos)
    throw config_error("storage URL: expected tiered:<cache>+<persistent>");
  auto a = tiered_unpart(body.substr(0, plus)), b = tiered_unpart(body.substr(plus + 1));
  if (a.starts_with("tiered:") || b.starts_with("tiered:")) throw config_error("storage URL: tiered over tiered");
  ms ttl{300'000};
  if (auto it = u.query.find("ttl"); it != u.query.end()) {
    long s = 0;
    auto [p, ec] = std::from_chars(it->second.data(), it->second.data() + it->second.size(), s);
    if (ec != std::errc() || p != it->second.data() + it->second.size() || s <= 0)
      throw config_error("storage URL: tiered ?ttl must be a positive number of seconds");
    ttl = std::chrono::seconds(s);
  }
  auto cache = co_await open_role(a);
  auto persistent = co_await open_role(b);
  if (shard_id() == 0) log::warn("{}", tiered_notice(cache.scheme(), persistent.scheme(), ttl));
  co_return tiered_provider{std::make_shared<detail::tiered_state>(std::move(cache), std::move(persistent), ttl)};
}

}  // namespace cbot::storage
