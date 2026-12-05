// The config binding of a record space (spec 4.4, 4.5): one indirect call per operation; a ready
// op (a hit in memory) stays without a coroutine frame through the adapter.
export module cbot.storage.records;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;

export namespace cbot::storage {

class any_records {
 public:
  struct iface {
    virtual ~iface() = default;
    virtual capabilities caps() const noexcept = 0;
    virtual op<std::optional<record>> get(std::string_view key, record_opts o) = 0;  // copied only if it waits
    virtual op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o) = 0;
    virtual op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o) = 0;
    virtual op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl,
                             record_opts o) = 0;
    virtual op<bool> remove(std::string key, std::optional<std::uint64_t> expected, record_opts o) = 0;
    virtual op<std::int64_t> add(std::string key, std::int64_t delta, record_opts o) = 0;
    virtual op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts o) = 0;
  };
  inline explicit any_records(std::unique_ptr<iface> i) noexcept : i_(std::move(i)) {}

  inline capabilities caps() const noexcept { return i_->caps(); }
  inline op<std::optional<record>> get(std::string_view key, record_opts o = {}) { return i_->get(key, o); }
  inline op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl = {}, record_opts o = {}) {
    return i_->put(std::move(key), std::move(value), ttl, o);
  }
  inline op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl = {}, record_opts o = {}) {
    return i_->create(std::move(key), std::move(value), ttl, o);
  }
  inline op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl = {},
                          record_opts o = {}) {
    return i_->replace(std::move(key), std::move(value), expected, ttl, o);
  }
  inline op<bool> remove(std::string key, std::optional<std::uint64_t> expected = {}, record_opts o = {}) {
    return i_->remove(std::move(key), expected, o);
  }
  inline op<std::int64_t> add(std::string key, std::int64_t delta = 1, record_opts o = {}) {
    return i_->add(std::move(key), delta, o);
  }
  inline op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts o = {}) {
    return i_->scan(std::move(prefix), o);
  }

 private:
  std::unique_ptr<iface> i_;
};

// Owns the space (a space is a small handle: a store pointer and a name).
template <records_space S>
any_records make_any_records_of(S space, capabilities space_caps) {
  struct impl final : any_records::iface {
    S s;
    capabilities c;
    inline impl(S sp, capabilities cs) : s(std::move(sp)), c(cs) {}
    inline capabilities caps() const noexcept override { return c; }
    inline op<std::optional<record>> get(std::string_view key, record_opts o) override {
      if constexpr (requires { s.get(key, o); })
        return s.get(key, o);  // a space that reads by view (memory): no copy of the key
      else
        return s.get(std::string(key), o);
    }
    inline op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o) override {
      return s.put(std::move(key), std::move(value), ttl, o);
    }
    inline op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o) override {
      return s.create(std::move(key), std::move(value), ttl, o);
    }
    op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl,
                     record_opts o) override {
      return s.replace(std::move(key), std::move(value), expected, ttl, o);
    }
    inline op<bool> remove(std::string key, std::optional<std::uint64_t> expected, record_opts o) override {
      return s.remove(std::move(key), expected, o);
    }
    inline op<std::int64_t> add(std::string key, std::int64_t delta, record_opts o) override {
      return s.add(std::move(key), delta, o);
    }
    inline op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts o) override {
      return s.scan(std::move(prefix), o);
    }
  };
  return any_records(std::make_unique<impl>(std::move(space), space_caps));
}
template <records_provider P>
any_records make_any_records(typename P::space s) {
  return make_any_records_of(std::move(s), P::caps);
}

}  // namespace cbot::storage
