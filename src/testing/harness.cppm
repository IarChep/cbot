// A test bench for a bot's modules (spec I.4; phase 5 B.2), on fake_bot: a fake Bot API that records
// what the bot sends, memory storage, one shard or several. It takes the steps of cbot::bot's run()
// without the network.
//   cbot::testing::harness<^^shop> t;
//   auto out = t.user(1).send("/catalog");
//   expect(t.replied("Books"));
//   t.user(1).press(open_book{.book = 7});       // a button by its data (the codec of part D)
//   t.user(1).press("Back");                     // or by its text on the last keyboard sent
//   t.advance(10min);                            // virtual time (harness_options::virtual_time)
export module cbot.testing.harness;
import std;
import cbot.core;
import cbot.button;
import cbot.bot.context;
import cbot.modules;
export import cbot.testing.bot;

export namespace cbot::testing {

struct harness_options {
  std::size_t threads = test_threads();
  std::string storage = "memory";  // the default and persistent roles (fake_bot_options::storage)
  std::string modules_json = {};  // config.json "modules": {...}
  std::string services_json = {};  // config.json "services": {...}
  std::string bot_username = {};   // "/cmd@other" is not this bot's command when set (getMe's username)
  std::chrono::seconds dialog_timeout{600};  // ask(), and the FSM's TTL
  // One thread only: time moves with advance(), timer by timer; blocking work (a SQLite statement)
  // takes none. SQL storage purges expired rows every 60 s, each a real statement: advance days on
  // it, not years.
  bool virtual_time = false;
};

template <auto... Roots>
class harness {
 public:
  using set_type = modules::shard_set<Roots...>;

  // `provided`: the test's own objects for the constructors (as cbot::bot::provide): a copy per shard.
  template <class... P>
    requires(std::copy_constructible<P> && ...)
  explicit harness(harness_options o = {}, P... provided)
      : bot_(fake_bot_options{.threads = o.threads,
                              .dialog_timeout = o.dialog_timeout,
                              .storage = o.storage,
                              .modules = &modules::tables<Roots...>::rules,
                              .help_command = "help",  // as cbot::bot does (config help_command)
                              .bot_username = o.bot_username}) {
    (provided_.template add<P>([v = std::move(provided)] { return v; }), ...);
    if (o.virtual_time) bot_.loop().use_manual_time();
    sets_.resize(bot_.threads());
    bot_.on_each_shard([this, json = o.modules_json, sjson = o.services_json](std::size_t i, services& s) -> task<void> {
      auto steps = modules::entity_openers<Roots...>(*s.managers);  // as cbot::bot: entities, then modules
      steps.emplace_back([this, i, &s, json, sjson] {
        sets_[i] = std::make_unique<set_type>(modules::shard_env{
            .shard = i, .api = &s.api, .db = s.db, .storage = s.storage, .managers = s.managers, .jobs = s.jobs, .modules_json = json, .services_json = sjson,
            .provided = &provided_});
        s.modules = sets_[i].get();
        modules::register_module_jobs(*sets_[i], s);
        return sets_[i]->start();
      });
      return modules::detail::run_steps(std::move(steps));
    });
    // as cbot::bot once every shard is ready: stored jobs are armed, overdue ones run now (not a
    // coroutine lambda: GCC 16 in an interface)
    bot_.on_each_shard([](std::size_t i, services& s) -> task<void> {
      return i == 0 && s.jobs ? s.jobs->resume_stored() : modules::detail::run_steps({});
    });
  }
  // Stops as the bot does (app/bot.cpp): every other shard first, shard 0 last, so a [[=cbot::single]]
  // service on shard 0 outlives the modules of the other shards that call it in their stop().
  ~harness() {
    try {
      bot_.on_each_shard([this](std::size_t i, services& s) -> task<void> {
        return i == 0 ? modules::detail::run_steps({}) : stop_shard(i, s);
      });
      bot_.on_each_shard([this](std::size_t i, services& s) -> task<void> {
        return i == 0 ? stop_shard(i, s) : modules::detail::run_steps({});
      });
    } catch (...) {
    }
  }
  harness(const harness&) = delete;
  harness& operator=(const harness&) = delete;

  // The fake bot: run(), configure(), language(), reply_with().
  fake_bot& bot() noexcept { return bot_; }
  // setMyCommands as cbot::bot sends it at start (the modules' commands with a description); one thread.
  std::vector<sent> publish_commands() {
    return bot_.publish_commands(sets_.at(0).get());
  }
  // Shard i's modules.
  set_type& modules(std::size_t i = 0) { return *sets_.at(i); }

  class user_t {
   public:
    // A message in the user's private chat (chat id = user id).
    const std::vector<sent>& send(std::string text) { return h_->keep(h_->bot_.text(std::move(text), id_, id_)); }
    // A document in the user's private chat.
    const std::vector<sent>& send_document(std::string file_id, std::string file_name) {
      return h_->keep(h_->bot_.document(std::move(file_id), std::move(file_name), id_, id_));
    }
    // A press of a button with this data.
    template <cbot::button_data T>
    const std::vector<sent>& press(const T& data) {
      return h_->keep(h_->bot_.press(encode_button(data), id_, id_));
    }
    // A press of the button with this text on the last keyboard the bot sent.
    const std::vector<sent>& press(std::string_view button_text) {
      for (auto it = h_->keyboards_.rbegin(); it != h_->keyboards_.rend(); ++it)
        for (auto& [text, data] : *it)
          if (text == button_text) return h_->keep(h_->bot_.press(data, id_, id_));
      throw std::logic_error(std::format("harness: no button \"{}\" on the keyboards sent", button_text));
    }

   private:
    friend class harness;
    user_t(harness* h, std::int64_t id) : h_(h), id_(id) {}
    harness* h_;
    std::int64_t id_;
  };
  user_t user(std::int64_t id) { return user_t(this, id); }

  // What the bot sent for the last action.
  const std::vector<sent>& last() const noexcept { return last_; }
  // Something the bot sent for the last action contains `part` (sendMessage, edits, answers).
  bool replied(std::string_view part) const {
    return std::ranges::any_of(last_, [&](const sent& s) { return s.json.contains(part); });
  }
  bool silent() const noexcept { return last_.empty(); }

  // Virtual time moves on (timers, jobs, dialog and handler timeouts fire).
  void advance(std::chrono::milliseconds d) { bot_.loop().advance(d); }

 private:
  task<void> stop_shard(std::size_t i, services& s) {
    s.modules = nullptr;
    std::vector<modules::detail::step> steps;
    steps.emplace_back([this, i] { return sets_[i]->stop(); });
    steps.emplace_back([this, i] {
      sets_[i].reset();  // in the shard's thread, as cbot::bot does
      return modules::detail::run_steps({});
    });
    return modules::detail::run_steps(std::move(steps));
  }
  const std::vector<sent>& keep(std::vector<sent> out) {
    last_ = std::move(out);
    for (auto& s : last_)
      if (auto b = buttons(s); !b.empty()) keyboards_.push_back(std::move(b));
    return last_;
  }

  fake_bot bot_;
  modules::providers provided_;  // before sets_: the shards' sets read it while they live
  std::vector<std::unique_ptr<set_type>> sets_;
  std::vector<sent> last_;
  std::vector<std::vector<std::pair<std::string, std::string>>> keyboards_;
};

}  // namespace cbot::testing
