// Entity managers (spec part F with the storage spec's 7.2; plan 4d): a typed cache of entities over
// their collection, one manager per entity type per shard. Changes to one entity run one at a time
// ("turns", FIFO per key), different entities in parallel; update() works on a copy: the function
// changes it, the storage gets it, then the cache does — a function that throws or a write that fails
// changes neither. get() returns a copy and never waits for a turn.
//   auto& users = c.manager<user>();
//   auto u = co_await users.get(id);                               // a hit: no I/O, no coroutine frame
//   co_await users.update(id, [](user& u) { u.points += 5; });
export module cbot.manager;
import std;
import cbot.error;
import cbot.core;
import cbot.log;
export import cbot.manager.entity;
import cbot.manager.sieve;
import cbot.storage.collection;
import cbot.storage.database;

namespace cbot::manager_detail {

consteval std::meta::info key_member(std::meta::info t) {
  for (auto m : std::meta::nonstatic_data_members_of(t, std::meta::access_context::unprivileged()))
    if (!std::meta::annotations_of_with_type(m, ^^cbot::key_t).empty()) return m;
  return ^^void;
}

}  // namespace cbot::manager_detail

export namespace cbot {

namespace detail {
// What the per-shard manager set needs of every manager (not on the path of get/update).
struct manager_base {
  virtual ~manager_base() = default;
  virtual task<void> close() = 0;
};
}  // namespace detail

template <class T>
class manager;

// One shard's managers, one per entity type, made on first use (no registration, spec C.8).
class manager_set {
 public:
  explicit manager_set(storage::shard_storage& st);
  ~manager_set();
  manager_set(const manager_set&) = delete;
  manager_set& operator=(const manager_set&) = delete;

  template <entity_type T>
  inline manager<T>& get() {
    auto& slot = made_[std::type_index(typeid(T))];
    if (!slot) slot = std::make_unique<manager<T>>(*st_);
    return static_cast<manager<T>&>(*slot);
  }
  // Every manager's last work (write-behind: the final flush), before the storage closes.
  task<void> close();
  // The calling shard's (the one made last on this thread), nullptr if none.
  static manager_set* current() noexcept;

 private:
  storage::shard_storage* st_;
  std::unordered_map<std::type_index, std::unique_ptr<detail::manager_base>> made_;
};


template <class T>
class manager final : public detail::manager_base {
  static_assert(entity_type<T>, entity_error<T>());

 public:
  using key_type = entity_key_t<T>;
  using value_type = T;
  static constexpr entity_policy policy = policy_of<T>;

  // Opens nothing: the collection is opened by open() or by the first call.
  // Made on its shard (a manager_set is per shard): it keeps that shard's id and the shard count.
  explicit manager(storage::shard_storage& st)
      : st_(&st), self_(shard_id()), shards_(shard_count()), cache_(std::max<std::size_t>(policy.cache, 1)) {}
  manager(const manager&) = delete;
  manager& operator=(const manager&) = delete;

  // The entity's collection (schema from the type); once, shared by callers that come meanwhile.
  task<void> open() {
    if (col_) co_return;
    if (opening_) {
      auto done = opening_;
      co_await done->wait();
      if (!col_) throw storage_error(storage_errc::unavailable, std::format("manager '{}': its collection did not open", policy.name));
      co_return;
    }
    opening_ = std::make_shared<event>();
    auto done = opening_;
    std::exception_ptr failed;
    try {
      auto* col = co_await st_->cols().template open<key_type, T>(std::string(policy.name));
      if constexpr (policy.preload) {  // this shard's entities only: the others are their owners'
        auto all = co_await col->scan();
        for (auto& [k, v] : all)
          if (owner_of(k) == self_ && !cache_.peek(k)) {
            entry fresh;
            fresh.value = std::move(v);
            fresh.loaded = stamp();
            cache_.insert(k, std::move(fresh));
          }
      }
      col_ = col;
      if constexpr (policy.write_behind.count() > 0) {
        if (shard_id() == 0)
          log::warn("manager '{}': write_behind {} — a crash loses up to that much of its changes", policy.name, policy.write_behind);
        tasks_.spawn(flush_loop());
      }
    } catch (...) {
      failed = std::current_exception();
    }
    opening_.reset();
    done->set();
    if (failed) std::rethrow_exception(failed);
  }

  // A copy of the entity, or nullopt. A cache hit is ready at once (no frame).
  storage::op<std::optional<T>> get(const key_type& k) {
    if (auto o = owner_of(k); o != self_) return remote_get(o, k);
    if constexpr (policy.cache > 0) {
      if (col_)
        if (auto* e = cache_.find(k); e && !expired(k, *e)) return storage::op<std::optional<T>>(std::in_place, e->value);
    }
    return load_copy(k);
  }

  // Creates the entity; false if its key exists.
  task<bool> insert(T v) {
    key_type k = key_of(v);
    if (auto o = owner_of(k); o != self_)
      co_return co_await on_shard(o, [](T x) { return owner_insert(std::move(x)); }, std::move(v));
    turn_hold hold(*this, k);
    co_await lock_turn(hold);
    if (!col_) co_await open();
    bool created = co_await col_->create(k, v);
    if (created) {
      entry fresh;
      fresh.value = std::move(v);
      fresh.loaded = stamp();
      cache_.insert(k, std::move(fresh));
      settle(k);
    }
    co_return created;
  }

  // One turn: a copy of the entity -> f(copy) -> the storage -> the cache. f is void(T&), or
  // task<void>(T&) for I/O (no dialog: ask() inside throws std::logic_error), cut at the entity's
  // turn_timeout (timeout_error). An absent entity: storage_error (not_found). With a
  // [[=cbot::version]] field the write is a compare-and-set: a change made past this manager means a
  // re-read and f again, up to 3 times, then storage_error (conflict) — so f may run more than once:
  // keep side effects out of it. A stop during f rolls the turn back; once f is done, the write and
  // the cache change finish even if the caller is stopped (a commit). Not inside another update or
  // db.tx (std::logic_error): two turns waiting for each other would never end.
  template <class F>
  task<void> update(key_type k, F f) {
    using R = std::invoke_result_t<F&, T&>;
    static_assert(std::is_void_v<R> || std::same_as<R, task<void>>,
                  "manager::update: the function is void(T&) or task<void>(T&)");
    if (co_await detail::inside_transaction())
      throw std::logic_error(std::format("manager '{}': a manager's update cannot start inside another update or a transaction "
                                         "(two turns would wait for each other): update one entity after the other",
                                         policy.name));
    co_await detail::mark_transaction();  // ask() and another update below this frame throw
    if (auto o = owner_of(k); o != self_) {
      co_await update_remote(o, std::move(k), std::move(f));
      co_return;
    }
    turn_hold hold(*this, k);
    co_await lock_turn(hold);
    entry* e = col_ ? cache_.peek(k) : nullptr;
    if (!e || expired(k, *e)) e = co_await load(k);  // a hit needs no frame of load's
    if (!e) throw storage_error(storage_errc::not_found, std::format("manager '{}': no entity {}", policy.name, k));
    {
      pin_hold pin(cache_, k);
      for (int attempt = 0;; ++attempt) {
        if constexpr (policy.versioned) {
          if (!e->version_known) e = co_await refresh(k);
        }
        T copy = e->value;
        if constexpr (std::is_void_v<R>)
          f(copy);
        else
          co_await timeout(policy.turn_timeout, f(copy));
        if constexpr (!policy.versioned) {  // no frame when the storage answers at once
          std::optional<storage::op<std::uint64_t>> pending;
          if (commit_now(k, copy, pending)) break;
          auto version = co_await detail::unstoppable(finish_put(k, std::move(*pending)));
          apply_put(k, std::move(copy), version);
          break;
        }
        if (co_await commit(k, std::move(copy))) break;
        e = co_await refresh(k);
        if (attempt == 2)
          throw storage_error(storage_errc::conflict,
                              std::format("manager '{}': entity {} changed past the manager 3 times in a row", policy.name, k));
      }
    }
    settle(k);
  }

  // Deletes the entity; false if it was absent.
  task<bool> remove(key_type k) {
    if (auto o = owner_of(k); o != self_)
      co_return co_await on_shard(o, [](key_type x) { return owner_remove(std::move(x)); }, std::move(k));
    turn_hold hold(*this, k);
    co_await lock_turn(hold);
    if (!col_) co_await open();
    bool removed = co_await col_->remove(k);
    cache_.erase(k);
    dirty_.erase(k);
    co_return removed;
  }

  // SQL over the storage, not the caches: every shard's entities; with write_behind, changes not
  // written yet are not seen. The entity's role must keep it as a SQL table, a column per field
  // (else storage_error, unsupported); the `?` count is checked at compile time.
  //   auto top = co_await users.query("SELECT * FROM cbot_users ORDER BY points DESC LIMIT ?", 10);
  template <class... A>
  task<std::vector<T>> query(storage::sql_text<std::type_identity_t<A>...> sql, const A&... args) {
    static_assert(storage::row_type<T>, "manager::query: the entity must be a row type (its fields scalars or optional scalars)");
    if (!col_) co_await open();
    auto role = st_->cols().role_of(std::string(policy.name));
    if (!st_->role(role).records_over_sql())
      throw storage_error(storage_errc::unsupported, std::format("manager '{}': query needs a SQL role (role '{}' is {})", policy.name,
                                                                 role, st_->role(role).scheme()));
    co_return co_await st_->db(role).template query<T, A...>(sql, args...);
  }

  // Every entity in storage, of every shard, once (as query: not the caches). f is void(const T&) or
  // task<void>(const T&), called on this shard. Reads the whole collection first.
  template <class F>
  task<void> for_each(F f) {
    using R = std::invoke_result_t<F&, const T&>;
    static_assert(std::is_void_v<R> || std::same_as<R, task<void>>, "manager::for_each: f is void(const T&) or task<void>(const T&)");
    if (!col_) co_await open();
    auto all = co_await col_->scan();  // ponytail: one vector of everything; page it if collections outgrow memory
    for (auto& kv : all) {
      if constexpr (std::is_void_v<R>)
        f(std::as_const(kv.second));
      else
        co_await f(std::as_const(kv.second));
    }
  }

  // Entities in this shard's cache (tests).
  std::size_t cached() const noexcept { return cache_.size(); }

  // The bot stops: remote turns still leased are given back (their callers get timeout_error).
  task<void> close() override {
    while (!leases_.empty()) end_lease(leases_.begin()->first, lease_end::closing);
    tasks_.request_stop();
    co_await tasks_.join();
    co_await write_dirty(true);
    if (!dirty_.empty())
      log::error("manager '{}': {} change(s) the storage refused to the end are lost", policy.name, dirty_.size());
  }

  // write_behind: writes every changed entity now (the last value of each); one that fails stays
  // changed for the next flush (logged).
  task<void> flush() { co_await write_dirty(true); }
  ~manager() override {
    if (auto* loop = event_loop::try_current())
      for (auto& [id, l] : leases_)
        if (l.timer) loop->cancel_timer(l.timer);
  }

 private:
  // Each write holds the entity's turn, so a remove cannot run between the copy and the write (the
  // write would bring the entity back). wait_turns = false (the periodic flush): an entity in a turn
  // is left for the next flush instead of holding up the others.
  task<void> write_dirty(bool wait_turns) {
    if constexpr (policy.write_behind.count() > 0) {
      std::vector<key_type> keys(dirty_.begin(), dirty_.end());
      for (auto& k : keys) {
        if (!wait_turns && turns_.contains(k)) continue;
        turn_hold hold(*this, k);
        co_await lock_turn(hold);
        auto* e = cache_.peek(k);
        if (!e || !e->dirty) continue;
        T value = e->value;
        std::exception_ptr failed;
        try {
          (void)co_await col_->put(k, value);
        } catch (...) {
          failed = std::current_exception();
        }
        if (failed) {
          try {
            std::rethrow_exception(failed);
          } catch (const std::exception& x) {
            log::warn("manager '{}': entity {} not written yet ({}): tried again at the next flush", policy.name, k, x.what());
          }
          continue;
        }
        e = cache_.peek(k);
        if (e && e->dirty) {  // the turn was held: nothing changed it meanwhile
          e->dirty = false;
          dirty_.erase(k);
          cache_.unpin(k);
          settle(k);
        }
      }
    }
    co_return;
  }

  struct entry {
    T value{};
    std::uint64_t db_version = 0;  // the record's version in storage, when version_known
    bool version_known = false;
    std::uint64_t turn = 0;  // commits made through this manager
    clock::time_point loaded{};  // read or committed (ttl)
    bool dirty = false;  // write_behind: changed, not written yet (pinned meanwhile)
  };

  // When an entry was read or committed: only kept with a ttl (no clock read otherwise).
  static clock::time_point stamp() noexcept {
    if constexpr (policy.ttl.count() > 0)
      return now();
    else
      return {};
  }
  // ttl: read again once older (not while pinned: a turn or an unwritten change holds it)
  bool expired(const key_type& k, const entry& e) const noexcept {
    if constexpr (policy.ttl.count() > 0)
      return !e.dirty && !cache_.pinned(k) && now() - e.loaded > policy.ttl;
    else
      return false;
  }
  // cache(0): an entry lives only while something holds it.
  void settle(const key_type& k) {
    if constexpr (policy.cache == 0)
      if (!cache_.pinned(k)) cache_.erase(k);
  }

  // A turn's result into the cache and the storage (write_behind: only the cache, marked to write).
  // False: a versioned write lost to a change past the manager.
  task<bool> commit(key_type k, T v) {
    if constexpr (policy.write_behind.count() > 0) {
      commit_behind(k, std::move(v));
      co_return true;
    } else if constexpr (policy.versioned) {
      bool written = co_await detail::unstoppable(write_replace(k, v, cache_.peek(k)->db_version));
      if (!written) co_return false;
      auto* e = cache_.peek(k);
      e->value = std::move(v);
      e->version_known = false;  // replace does not say the new version: the next update reads it
      e->loaded = stamp();
      ++e->turn;
      co_return true;
    } else {
      auto version = co_await detail::unstoppable(write_put(k, v));
      apply_put(k, std::move(v), version);
      co_return true;
    }
  }
  // The commit when it needs no wait: write_behind (the cache only) or a write the storage answered at
  // once (memory); nullopt: the write is under way (`pending` holds it; await it with finish_put).
  bool commit_now(const key_type& k, T& v, std::optional<storage::op<std::uint64_t>>& pending) {
    if constexpr (policy.write_behind.count() > 0) {
      commit_behind(k, std::move(v));
      return true;
    } else {
      auto o = start_put(k, v);
      if (!o.await_ready()) {
        pending.emplace(std::move(o));
        return false;
      }
      apply_put(k, std::move(v), o.await_resume());
      return true;
    }
  }
  void commit_behind(const key_type& k, T v) {
    auto* e = cache_.peek(k);
    e->value = std::move(v);
    e->loaded = stamp();
    ++e->turn;
    if (!e->dirty) {
      e->dirty = true;
      cache_.pin(k);
      dirty_.insert(k);
    }
  }
  void apply_put(const key_type& k, T v, std::uint64_t version) {
    auto* e = cache_.peek(k);
    e->value = std::move(v);
    e->db_version = version;
    e->version_known = true;
    e->loaded = stamp();
    ++e->turn;
  }
  // col_->put, with write_put's rule for a call that throws at once (unknown outcome: drop the entry).
  storage::op<std::uint64_t> start_put(const key_type& k, const T& v) {
    try {
      return col_->put(k, v);
    } catch (const storage_error& x) {
      if (x.code() == storage_errc::unknown_outcome) cache_.erase(k);
      throw;
    }
  }
  task<std::uint64_t> finish_put(key_type k, storage::op<std::uint64_t> o) {
    std::exception_ptr failed;
    bool unknown = false;
    std::uint64_t version = 0;
    try {
      version = co_await std::move(o);
    } catch (const storage_error& x) {
      unknown = x.code() == storage_errc::unknown_outcome;
      failed = std::current_exception();
    }
    if (failed) {
      if (unknown) cache_.erase(k);
      std::rethrow_exception(failed);
    }
    co_return version;
  }
  task<void> flush_loop() {
    for (;;) {
      co_await sleep(policy.write_behind);
      co_await write_dirty(false);
    }
  }

  // One key's queue of turns; erased when nobody waits.
  struct turn_state {
    async_mutex m;
    std::size_t users = 0;
  };
  // A caller's place in a key's queue: leaves it (and unlocks, once locked) however the caller ends,
  // a stop while waiting included.
  struct turn_hold {
    manager& self;
    key_type key;
    bool locked = false;
    turn_hold(manager& s, const key_type& k) : self(s), key(k) {
      auto it = self.turns_.find(key);
      if (it == self.turns_.end()) {
        if (self.spare_turn_) {  // the last key's node (its deque included): no allocation per turn
          self.spare_turn_.key() = key;
          it = self.turns_.insert(std::move(self.spare_turn_)).position;
        } else {
          it = self.turns_.try_emplace(key).first;
        }
      }
      ++it->second.users;
    }
    turn_hold(const turn_hold&) = delete;
    turn_hold& operator=(const turn_hold&) = delete;
    ~turn_hold() {
      auto it = self.turns_.find(key);
      if (locked) it->second.m.unlock();
      if (--it->second.users == 0) self.spare_turn_ = self.turns_.extract(it);
    }
  };
  // Waits for the key's turn (no frame: a free turn is taken at once); a caller stopped while waiting
  // leaves the queue (the awaiter's destructor).
  struct turn_awaiter : async_mutex::lock_awaiter {
    turn_hold* hold;
    turn_awaiter(async_mutex& m, turn_hold& th) noexcept : async_mutex::lock_awaiter(m), hold(&th) {}
    void await_resume() {
      async_mutex::lock_awaiter::await_resume();
      hold->locked = true;
    }
  };
  turn_awaiter lock_turn(turn_hold& h) { return turn_awaiter(turns_.at(h.key).m, h); }
  struct pin_hold {
    detail::sieve_cache<key_type, entry>& c;
    key_type key;
    pin_hold(detail::sieve_cache<key_type, entry>& cache, const key_type& k) : c(cache), key(k) { c.pin(key); }
    pin_hold(const pin_hold&) = delete;
    pin_hold& operator=(const pin_hold&) = delete;
    ~pin_hold() { c.unpin(key); }
  };

  static const key_type& key_of(const T& v) noexcept { return v.[:manager_detail::key_member(^^T):]; }

  // ---- other shards (plan 4d task 7) ----
  // The shard that owns k; this one when there are no shards.
  inline std::size_t owner_of(const key_type& k) const noexcept { return shards_ > 1 ? owner_shard(k, shards_) : self_; }
  // This entity's manager on the calling shard (the owner's side of a remote call).
  static manager& here() { return manager_set::current()->template get<T>(); }
  static task<std::optional<T>> owner_get(key_type k) { co_return co_await here().get(k); }  // op -> task for on_shard
  // (no frames of their own: each returns the owner's task as it is)
  static task<bool> owner_insert(T v) { return here().insert(std::move(v)); }
  static task<bool> owner_remove(key_type k) { return here().remove(std::move(k)); }
  task<std::optional<T>> remote_get(std::size_t o, key_type k) {
    co_return co_await on_shard(o, [](key_type x) { return owner_get(std::move(x)); }, std::move(k));
  }

  // A remote update leases the key's turn from its owner: the owner takes the turn in its FIFO
  // queue and sends a copy; the caller runs f on its own shard (f may capture the caller's
  // locals); the owner commits the result under that lease and gives the turn back. A caller that
  // is stopped or gone gives the lease back by a message; a lease nobody commits ends after the
  // entity's turn_timeout (+1 s).
  struct remote_snapshot {
    T value{};
    std::uint64_t lease = 0;
  };
  enum commit_result : int { committed = 0, lease_gone = 1, conflicted = 2 };
  enum class lease_end { commit, abort, timer, closing };
  struct lease_state {
    key_type key;
    std::unique_ptr<turn_hold> hold;
    timer_id timer = 0;
    bool committing = false;
  };
  static task<std::optional<remote_snapshot>> owner_begin(key_type k) { return here().begin_remote(std::move(k)); }
  static task<int> owner_commit(key_type k, std::uint64_t lease, T v) { return here().commit_remote(std::move(k), lease, std::move(v)); }
  static void owner_abort(std::uint64_t lease) {
    if (auto* ms = manager_set::current()) ms->template get<T>().end_lease(lease, lease_end::abort);
  }

  task<std::optional<remote_snapshot>> begin_remote(key_type k) {
    auto hold = std::make_unique<turn_hold>(*this, k);
    co_await lock_turn(*hold);
    entry* e = co_await load(k);
    if (!e) co_return std::nullopt;
    if constexpr (policy.versioned) {
      if (!e->version_known) e = co_await refresh(k);
    }
    cache_.pin(k);
    auto id = next_lease_++;
    auto& loop = event_loop::current();
    auto timer = loop.add_timer(loop.now() + policy.turn_timeout + std::chrono::seconds(1), [this, id] { end_lease(id, lease_end::timer); });
    leases_.emplace(id, lease_state{k, std::move(hold), timer, false});
    remote_snapshot snap;
    snap.value = e->value;
    snap.lease = id;
    co_return snap;
  }
  // Ends a lease: unpins the entity and gives its turn back. A commit in progress is ended by the
  // commit only (not by the timer or a late abort).
  void end_lease(std::uint64_t id, lease_end why) {
    auto it = leases_.find(id);
    if (it == leases_.end()) return;
    if (it->second.committing && why != lease_end::commit && why != lease_end::closing) return;
    if (it->second.timer && why != lease_end::timer)
      if (auto* loop = event_loop::try_current()) loop->cancel_timer(it->second.timer);
    key_type k = it->second.key;
    cache_.unpin(k);
    leases_.erase(it);  // the turn_hold gives the key's turn to the next in line
    settle(k);
  }
  struct commit_end {
    manager& self;
    std::uint64_t lease;
    ~commit_end() { self.end_lease(lease, lease_end::commit); }
  };
  task<int> commit_remote(key_type k, std::uint64_t lease, T v) {
    auto it = leases_.find(lease);
    if (it == leases_.end()) co_return lease_gone;
    it->second.committing = true;
    commit_end ending{*this, lease};
    if (!cache_.peek(k)) co_return lease_gone;
    if constexpr (!policy.versioned) {  // no frame when the storage answers at once
      std::optional<storage::op<std::uint64_t>> pending;
      if (commit_now(k, v, pending)) co_return committed;
      auto version = co_await detail::unstoppable(finish_put(k, std::move(*pending)));
      apply_put(k, std::move(v), version);
      co_return committed;
    }
    if (!co_await commit(k, std::move(v))) {
      (void)co_await refresh(k);
      co_return conflicted;
    }
    co_return committed;
  }
  // The caller's side: gives the lease back unless the owner has taken the commit.
  struct lease_release {
    std::size_t owner;
    std::uint64_t lease;
    bool done = false;
    ~lease_release() {
      if (done) return;
      if (auto* sh = shards::current()) sh->send(owner, [l = lease] { owner_abort(l); });
    }
  };
  template <class F>
  task<void> update_remote(std::size_t o, key_type k, F f) {
    using R = std::invoke_result_t<F&, T&>;
    for (int attempt = 0;; ++attempt) {
      auto snap = co_await on_shard(o, [](key_type x) { return owner_begin(std::move(x)); }, k);
      if (!snap) throw storage_error(storage_errc::not_found, std::format("manager '{}': no entity {}", policy.name, k));
      lease_release release{o, snap->lease};
      T copy = std::move(snap->value);
      if constexpr (std::is_void_v<R>)
        f(copy);
      else
        co_await timeout(policy.turn_timeout, f(copy));
      release.done = true;  // from here the owner ends the lease, whatever happens to this caller
      int r = co_await on_shard(o, [](key_type x, std::uint64_t lease, T v) { return owner_commit(std::move(x), lease, std::move(v)); }, k,
                                snap->lease, std::move(copy));
      if (r == committed) co_return;
      if (r == lease_gone) throw timeout_error{};
      if (attempt == 2)
        throw storage_error(storage_errc::conflict,
                            std::format("manager '{}': entity {} changed past the manager 3 times in a row", policy.name, k));
    }
  }

  // One read of a key in flight (single-flight): the callers that miss meanwhile wait for it and get
  // its result or its error; nothing of it is kept once it ends (the next miss reads again).
  struct load_state {
    event done;
    std::exception_ptr error;
    bool absent = false;
    bool finished = false;  // false when the reader was stopped: a waiter reads itself
  };
  // The reader's part: always wakes the waiters and leaves the map, a stop included.
  struct load_hold {
    manager& self;
    key_type key;
    std::shared_ptr<load_state> st;
    ~load_hold() {
      self.loads_.erase(key);
      st->done.set();
    }
  };

  // The cached entry, or the entity read from storage into the cache; nullptr if absent. An entry
  // that reached the cache while the read was out (a turn's commit) wins over what was read.
  task<entry*> load(key_type k) {
    if (!col_) co_await open();
    for (;;) {
      if (auto* e = cache_.peek(k)) {
        if (!expired(k, *e)) co_return e;
        cache_.erase(k);
      }
      auto it = loads_.find(k);
      if (it == loads_.end()) break;
      auto st = it->second;  // shared: the reader erases its entry before the waiters run
      co_await st->done.wait();
      if (st->error) std::rethrow_exception(st->error);
      if (st->absent) co_return nullptr;
    }
    auto st = std::make_shared<load_state>();
    loads_.emplace(k, st);
    load_hold hold{*this, k, st};
    std::exception_ptr failed;
    entry* got = nullptr;
    try {
      got = co_await read_into_cache(k);
    } catch (...) {
      failed = std::current_exception();
    }
    st->finished = true;
    st->absent = !failed && !got;
    st->error = failed;
    if (failed) std::rethrow_exception(failed);
    co_return got;
  }
  task<entry*> read_into_cache(key_type k) {
    entry fresh;
    if (col_->reads_in_batches()) {  // a SQL table: the misses of one loop turn are one statement
      auto r = co_await batched_read(k);
      if (!r) co_return nullptr;
      fresh.value = std::move(r->value);
      fresh.db_version = r->version;
      fresh.version_known = policy.versioned;
    } else if constexpr (policy.versioned) {
      auto r = co_await col_->get_versioned(k);
      if (!r) co_return nullptr;
      fresh.value = std::move(r->value);
      fresh.db_version = r->version;
      fresh.version_known = true;
    } else {
      auto r = co_await col_->get(k);
      if (!r) co_return nullptr;
      fresh.value = std::move(*r);
    }
    if (auto* e = cache_.peek(k)) co_return e;
    fresh.loaded = stamp();
    co_return &cache_.insert(k, std::move(fresh));
  }
  // Batched loads (DataLoader): the first miss of a loop turn opens a batch and starts its read,
  // which yields once so that the misses of the same turn join it, then reads them all with one
  // get_many; each caller takes its slot. A failed read fails every caller of the batch.
  struct batch {
    std::vector<key_type> keys;
    std::vector<std::optional<storage::versioned_value<T>>> got;
    std::exception_ptr error;
    event done;
    bool finished = false;
  };
  // Wakes the batch's callers however its read ends (a stop at close() included).
  struct batch_end {
    manager& self;
    std::shared_ptr<batch> b;
    ~batch_end() {
      if (self.batch_ == b) self.batch_.reset();
      if (!b->finished && !b->error)
        b->error = std::make_exception_ptr(storage_error(storage_errc::unavailable, std::format("manager '{}': closing", policy.name)));
      b->done.set();
    }
  };
  task<std::optional<storage::versioned_value<T>>> batched_read(key_type k) {
    if (!batch_) {
      batch_ = std::make_shared<batch>();
      tasks_.spawn(run_batch(batch_));
    }
    auto b = batch_;
    auto slot = b->keys.size();
    b->keys.push_back(std::move(k));
    co_await b->done.wait();
    if (b->error) std::rethrow_exception(b->error);
    co_return std::move(b->got[slot]);
  }
  task<void> run_batch(std::shared_ptr<batch> b) {
    batch_end end{*this, b};
    co_await yield();  // the rest of this turn's misses join
    if (batch_ == b) batch_.reset();  // later misses open the next batch
    try {
      b->got = co_await col_->get_many(std::span<const key_type>(b->keys));
      b->finished = true;
    } catch (...) {
      b->error = std::current_exception();
    }
  }

  task<std::optional<T>> load_copy(key_type k) {
    auto* e = co_await load(k);
    if (!e) co_return std::nullopt;
    T copy = e->value;
    settle(k);
    co_return copy;
  }
  // The entity as storage has it now (a versioned write lost to a change past the manager).
  task<entry*> refresh(key_type k) {
    auto r = co_await col_->get_versioned(k);
    if (!r) {
      cache_.erase(k);
      throw storage_error(storage_errc::not_found, std::format("manager '{}': entity {} was removed past the manager", policy.name, k));
    }
    auto* e = cache_.peek(k);
    if (!e) {  // evicted while the read was out (unpinned: begin_remote pins after this)
      entry fresh;
      e = &cache_.insert(k, std::move(fresh));
    }
    e->value = std::move(r->value);
    e->db_version = r->version;
    e->version_known = true;
    e->loaded = stamp();
    co_return e;
  }
  // A write whose outcome is unknown drops the cached entry: the next read asks the storage.
  task<std::uint64_t> write_put(key_type k, const T& v) {
    std::exception_ptr failed;
    bool unknown = false;
    std::uint64_t version = 0;
    try {
      version = co_await col_->put(k, v);
    } catch (const storage_error& x) {
      unknown = x.code() == storage_errc::unknown_outcome;
      failed = std::current_exception();
    }
    if (failed) {
      if (unknown) cache_.erase(k);
      std::rethrow_exception(failed);
    }
    co_return version;
  }
  task<bool> write_replace(key_type k, const T& v, std::uint64_t expected) {
    std::exception_ptr failed;
    bool unknown = false;
    bool written = false;
    try {
      written = co_await col_->replace(k, v, expected);
    } catch (const storage_error& x) {
      unknown = x.code() == storage_errc::unknown_outcome;
      failed = std::current_exception();
    }
    if (failed) {
      if (unknown) cache_.erase(k);
      std::rethrow_exception(failed);
    }
    co_return written;
  }

  storage::shard_storage* st_;
  std::size_t self_, shards_;  // shard_id() and shard_count() where it was made: no call per operation
  storage::collection<key_type, T>* col_ = nullptr;
  std::shared_ptr<event> opening_;  // set while the collection opens
  detail::sieve_cache<key_type, entry> cache_;
  std::unordered_map<key_type, turn_state> turns_;
  typename std::unordered_map<key_type, turn_state>::node_type spare_turn_;  // a free turn_state, kept
  std::unordered_map<key_type, std::shared_ptr<load_state>> loads_;
  std::unordered_map<std::uint64_t, lease_state> leases_;  // after turns_: a lease's turn_hold uses it
  std::uint64_t next_lease_ = 1;
  std::unordered_set<key_type> dirty_;  // write_behind
  std::shared_ptr<batch> batch_;        // the loop turn's batch of misses, while it takes keys
  scope tasks_{scope::errors::log};     // the flush loop; joined by close()
};

template <class M>
inline constexpr bool is_manager = false;
template <class T>
inline constexpr bool is_manager<manager<T>> = true;

}  // namespace cbot
