// boxed<T>: an optional value kept on the heap. The interface of std::optional (has_value, ->, *,
// value, value_or, emplace, reset, = T, = std::nullopt, == std::nullopt) at the size of a pointer;
// copies are deep, moves pass the pointer (the value semantics of C++26 std::indirect, plus an
// empty state). The generated Bot API types hold their optional struct fields in it: a Telegram
// update carries one of ~30 kinds, and keeping every one by value made tg::update 274 KB.
export module cbot.boxed;
import std;

export namespace cbot {

template <class T>
class boxed {
  template <class U>
  static constexpr bool from_value = !std::same_as<std::remove_cvref_t<U>, boxed> &&
                                     !std::same_as<std::remove_cvref_t<U>, std::nullopt_t> &&
                                     std::constructible_from<T, U&&>;

 public:
  using value_type = T;

  boxed() noexcept = default;
  boxed(std::nullopt_t) noexcept {}
  template <class U = T>
    requires from_value<U>
  boxed(U&& v) : p_(std::make_unique<T>(std::forward<U>(v))) {}
  boxed(const boxed& o) : p_(o.p_ ? std::make_unique<T>(*o.p_) : nullptr) {}
  boxed(boxed&&) noexcept = default;

  boxed& operator=(const boxed& o) {
    if (this != &o) p_ = o.p_ ? std::make_unique<T>(*o.p_) : nullptr;
    return *this;
  }
  boxed& operator=(boxed&&) noexcept = default;
  boxed& operator=(std::nullopt_t) noexcept {
    p_.reset();
    return *this;
  }
  template <class U = T>
    requires from_value<U>
  boxed& operator=(U&& v) {
    if (p_)
      *p_ = std::forward<U>(v);
    else
      p_ = std::make_unique<T>(std::forward<U>(v));
    return *this;
  }

  template <class... A>
  T& emplace(A&&... a) {
    p_ = std::make_unique<T>(std::forward<A>(a)...);
    return *p_;
  }
  void reset() noexcept { p_.reset(); }

  bool has_value() const noexcept { return p_ != nullptr; }
  explicit operator bool() const noexcept { return p_ != nullptr; }

  // Unchecked, as std::optional's: the caller checks has_value() first.
  T* operator->() noexcept { return p_.get(); }
  const T* operator->() const noexcept { return p_.get(); }
  T& operator*() & noexcept { return *p_; }
  const T& operator*() const& noexcept { return *p_; }
  T&& operator*() && noexcept { return std::move(*p_); }

  T& value() & { return p_ ? *p_ : throw std::bad_optional_access(); }
  const T& value() const& { return p_ ? *p_ : throw std::bad_optional_access(); }
  T&& value() && { return p_ ? std::move(*p_) : throw std::bad_optional_access(); }
  template <class U>
  T value_or(U&& fallback) const& {
    return p_ ? *p_ : static_cast<T>(std::forward<U>(fallback));
  }

  friend bool operator==(const boxed& b, std::nullopt_t) noexcept { return !b.p_; }

 private:
  std::unique_ptr<T> p_;
};

}  // namespace cbot
