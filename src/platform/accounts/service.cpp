// Sign-in (OAuth device flow), stream information and chat for Twitch and
// YouTube, and setting up YouTube broadcasts. Each platform has its own thread, where all of its state lives, so a
// slow platform never holds up the other or the caller. Twitch chat has one more
// thread to sit on its socket.
//
// Tokens and stream keys never appear in a snapshot, a message or a log.

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>

#include "irc.hpp"
#include "json.hpp"
#include "obsunix/accounts/service.hpp"

namespace obsunix::accounts {
namespace {

using Steady = std::chrono::steady_clock;

constexpr char kTwitchId[] = "https://id.twitch.tv/oauth2/";
constexpr char kTwitchApi[] = "https://api.twitch.tv/helix/";
constexpr char kGoogleAuth[] = "https://oauth2.googleapis.com/";
constexpr char kYouTubeApi[] = "https://www.googleapis.com/youtube/v3/";
constexpr char kTwitchScopes[] = "channel:manage:broadcast chat:read";
constexpr char kYouTubeScope[] = "https://www.googleapis.com/auth/youtube";
constexpr char kDeviceGrant[] = "urn:ietf:params:oauth:grant-type:device_code";
constexpr char kForm[] = "application/x-www-form-urlencoded";

constexpr std::size_t kTwitchTitle = 140, kYouTubeTitle = 100;  // characters
constexpr std::size_t kAuthorBytes = 80, kMessageBytes = 500;
// Reading YouTube chat costs 5 of the 10,000 units a project gets per day.
constexpr std::int64_t kYouTubeFastestPollMs = 10'000;
constexpr int kYouTubeWaitForBroadcast = 30;  // seconds
// The reusable stream the studio's broadcasts are bound to, found by its name.
constexpr char kYouTubeStreamName[] = "OBSUnix";
// Left out, YouTube picks normal latency, which puts viewers some 15 s behind.
// "ultraLow" allows no captions and nothing above 1080p; the studio sends neither.
constexpr char kYouTubeLatency[] = "ultraLow";

std::string encode(const std::string& text) {
  std::string out;
  for (const char c : text) {
    const auto u = static_cast<unsigned char>(c);
    if (std::isalnum(u) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      out += '%';
      out += "0123456789ABCDEF"[u >> 4];
      out += "0123456789ABCDEF"[u & 15];
    }
  }
  return out;
}

std::string form(std::initializer_list<std::pair<const char*, std::string>> fields) {
  std::string out;
  for (const auto& [name, value] : fields) {
    if (!out.empty()) out += '&';
    out += std::string(name) + '=' + encode(value);
  }
  return out;
}

HttpRequest post_form(std::string url, std::string body) {
  return {"POST", std::move(url), {}, kForm, std::move(body)};
}

// Safe to put in a header or an IRC line.
bool printable_token(const std::string& s) {
  return !s.empty() && s.size() <= 4096 &&
         std::all_of(s.begin(), s.end(), [](char c) { return c > 0x20 && c < 0x7f; });
}

std::size_t characters(const std::string& s) {
  return static_cast<std::size_t>(std::count_if(
      s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xc0) != 0x80; }));
}

std::string lowered(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// What a platform says went wrong, in words fit to show.
std::string said(const HttpResponse& r) {
  if (r.status == 0) return "no connection";
  const Json body = Json::parse(r.body);
  std::string text = body.text("message");                          // Twitch
  if (text.empty()) text = body.at("error").text("message");        // Google APIs
  if (text.empty()) text = body.text("error_description");          // Google sign-in
  if (text.empty()) text = body.text("error");
  text = clean_text(text, 160);
  return text.empty() ? "error " + std::to_string(r.status) : text;
}

std::string privacy_value(Visibility v) { return lowered(visibility_name(v)); }

// The time `ahead` from now as RFC 3339 in UTC.
std::string utc_time(std::chrono::seconds ahead) {
  const std::time_t at =
      std::chrono::system_clock::to_time_t(std::chrono::system_clock::now() + ahead);
  std::tm parts{};
  gmtime_r(&at, &parts);
  std::array<char, 32> text{};
  const auto size = std::strftime(text.data(), text.size(), "%Y-%m-%dT%H:%M:%SZ", &parts);
  return {text.data(), size};
}

// A thread that runs jobs one at a time, each no earlier than asked.
class Worker {
 public:
  using Job = std::function<void(std::stop_token)>;

  Worker() : thread_([this](std::stop_token stop) { run(stop); }) {}

  void post(Job job, std::chrono::milliseconds delay = {}) {
    {
      std::lock_guard lock(mutex_);
      jobs_.emplace(Steady::now() + delay, std::move(job));
    }
    wake_.notify_all();
  }
  void stop() {
    thread_.request_stop();
    if (thread_.joinable()) thread_.join();
  }

 private:
  void run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
      if (jobs_.empty()) {
        wake_.wait(lock, stop, [&] { return !jobs_.empty(); });
        continue;
      }
      const auto due = jobs_.begin()->first;
      if (due > Steady::now()) {
        wake_.wait_until(lock, stop, due,
                         [&] { return !jobs_.empty() && jobs_.begin()->first < due; });
        continue;
      }
      Job job = std::move(jobs_.begin()->second);
      jobs_.erase(jobs_.begin());
      lock.unlock();
      job(stop);
      lock.lock();
    }
  }

  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::multimap<Steady::time_point, Job> jobs_;
  std::jthread thread_;  // last: started once the rest exists
};

struct Broadcast {
  std::string id, title, scheduled_start, chat_id;
  bool live = false;
};

struct LiveStream {
  std::string id;
  StreamIngest ingest;
};

// Everything a platform's thread owns.
struct Session {
  std::string client_id, client_secret, access, refresh;
  std::string user_id, login;
  std::string live_chat_id;  // of the broadcast prepared to go live
  std::string prepared_id;   // only edit an upcoming event we created
  std::jthread chat;  // Twitch's socket reader
  int chat_refusals = 0;
};

class Service final : public Accounts {
 public:
  explicit Service(Dependencies deps) : deps_(std::move(deps)) {
    load_config();
    for (auto p : kPlatforms) worker(p) = std::make_unique<Worker>();
  }

  ~Service() override {
    set_wake({});
    if (deps_.secrets) deps_.secrets->cancel();
    for (auto p : kPlatforms) worker(p)->stop();
    for (auto& s : sessions_) s.chat = {};
  }

  AccountsSnapshot snapshot() const override {
    std::lock_guard lock(mutex_);
    return state_;
  }
  std::uint64_t revision() const override {
    std::lock_guard lock(mutex_);
    return state_.revision;
  }
  void set_wake(std::function<void()> wake) override {
    std::lock_guard lock(wake_mutex_);
    wake_ = std::move(wake);
  }

  void restore() override {
    for (auto p : kPlatforms) {
      const auto generation = auth_[platform_index(p)].load();
      worker(p)->post([this, p, generation](std::stop_token stop) { restore(p, generation, stop); });
    }
  }

  void configure(Platform p, std::string client_id, std::string client_secret) override {
    if (!client_id.empty() && !printable_token(client_id)) {
      update(p, [](AccountState& a) { a.error = "That is not a client ID."; });
      return;
    }
    worker(p)->post([this, p, id = std::move(client_id),
                     secret = std::move(client_secret)](std::stop_token) {
      Session& s = session(p);
      s.client_id = id;
      if (!secret.empty() && printable_token(secret)) {
        s.client_secret = secret;
        if (deps_.secrets) {
          deps_.secrets->store(secret_name(p, "client-secret"),
                               std::string("OBSUnix ") + platform_name(p) + " client secret",
                               secret);
        }
      }
      update(p, [&](AccountState& a) {
        a.client_id = s.client_id;
        a.has_client_secret = !s.client_secret.empty();
        a.error.clear();
      });
      save_config();
    });
  }

  void sign_in(Platform p) override {
    const auto generation = ++auth_[platform_index(p)];
    worker(p)->post([this, p, generation](std::stop_token stop) { begin(p, generation, stop); });
  }

  void cancel_sign_in(Platform p) override {
    ++auth_[platform_index(p)];
    update(p, [](AccountState& a) {
      if (a.sign_in == SignInState::SignedIn) return;
      a.sign_in = SignInState::SignedOut;
      a.user_code.clear();
      a.verification_url.clear();
    });
  }

  void sign_out(Platform p) override {
    ++auth_[platform_index(p)];
    ++chat_[platform_index(p)];
    worker(p)->post([this, p](std::stop_token stop) {
      Session& s = session(p);
      const std::string token = !s.refresh.empty() ? s.refresh : s.access;
      if (!token.empty()) {  // best effort: the platform forgets it too
        const std::string url = p == Platform::Twitch ? std::string(kTwitchId) + "revoke"
                                                      : std::string(kGoogleAuth) + "revoke";
        const std::string body = p == Platform::Twitch
                                     ? form({{"client_id", s.client_id},
                                             {"token", s.access.empty() ? token : s.access}})
                                     : form({{"token", token}});
        deps_.http->send(post_form(url, body), stop);
      }
      forget(p, {});
    });
  }

  void refresh_info(Platform p) override {
    worker(p)->post([this, p](std::stop_token stop) { read_info(p, stop); });
  }

  void set_stream_info(Platform p, std::string title, std::string category) override {
    worker(p)->post([this, p, title = std::move(title),
                     category = std::move(category)](std::stop_token stop) {
      write_info(p, title, category, stop);
    });
  }

  void set_chat(Platform p, bool on) override {
    const auto generation = ++chat_[platform_index(p)];
    update(p, [on](AccountState& a) {
      a.chat = on ? ChatLink::Connecting : ChatLink::Off;
      a.chat_note.clear();
    });
    worker(p)->post([this, p, on, generation](std::stop_token stop) {
      Session& s = session(p);
      s.chat = {};  // ends and joins a reader
      s.chat_refusals = 0;
      if (!on) return;
      if (s.access.empty()) {
        update(p, [](AccountState& a) {
          a.chat = ChatLink::Off;
          a.chat_note = "Sign in to read the chat.";
        });
      } else if (p == Platform::Twitch) {
        start_twitch_chat(generation);
      } else {
        poll_youtube_chat(generation, {}, {}, stop);
      }
    });
  }

  void set_visibility(Visibility visibility) override {
    update(Platform::YouTube, [visibility](AccountState& a) { a.next_broadcast.visibility = visibility; });
    worker(Platform::YouTube)->post([this](std::stop_token) { save_config(); });
  }

  void prepare_live(std::optional<YouTubeBroadcast> broadcast) override {
    constexpr auto p = Platform::YouTube;
    const auto generation = auth_[platform_index(p)].load();
    const auto chat = chat_[platform_index(p)].load();
    std::uint64_t request;
    update_snapshot([&](AccountsSnapshot& all) {
      request = ++setup_request_;
      AccountState& a = all.accounts[platform_index(p)];
      a.live = LiveSetup::Preparing;
      a.live_note.clear();
      ingest_.reset();
    });
    worker(p)->post([this, broadcast = std::move(broadcast), generation, chat, request](std::stop_token stop) {
      prepare(broadcast, generation, chat, request, stop);
    });
  }

  std::optional<StreamIngest> ingest() const override {
    std::lock_guard lock(mutex_);
    return ingest_;
  }

 private:
  // ---- plumbing ----
  std::unique_ptr<Worker>& worker(Platform p) { return workers_[platform_index(p)]; }
  Session& session(Platform p) { return sessions_[platform_index(p)]; }
  bool current(Platform p, std::uint64_t generation) const {
    return auth_[platform_index(p)].load() == generation;
  }
  bool chatting(Platform p, std::uint64_t generation) const {
    return chat_[platform_index(p)].load() == generation;
  }
  static std::string secret_name(Platform p, const char* what) {
    return std::string(p == Platform::Twitch ? "twitch." : "youtube.") + what;
  }
  std::chrono::milliseconds seconds_of(std::int64_t n) const { return deps_.second * n; }

  void changed() {
    std::lock_guard lock(wake_mutex_);
    if (wake_) wake_();
  }
  template <typename F>
  void update_snapshot(F&& change) {
    {
      std::lock_guard lock(mutex_);
      change(state_);
      ++state_.revision;
    }
    changed();
  }
  template <typename F>
  void update(Platform p, F&& change) {
    update_snapshot([&](AccountsSnapshot& s) { change(s.accounts[platform_index(p)]); });
  }

  // ---- the configuration file: no secrets ----
  void load_config() {
    if (deps_.config_file.empty()) return;
    std::ifstream in(deps_.config_file);
    std::string line;
    while (std::getline(in, line)) {
      const auto tab = line.find('\t');
      if (tab == std::string::npos) continue;
      const auto name = line.substr(0, tab);
      const auto value = line.substr(tab + 1);
      auto& next = state_.accounts[platform_index(Platform::YouTube)].next_broadcast;
      if (name == secret_name(Platform::YouTube, "title")) {
        next.title = clean_text(value, 400);
        continue;
      }
      if (name == secret_name(Platform::YouTube, "description")) {
        next.description = Json::parse(value).string();
        continue;
      }
      if (!printable_token(value)) continue;
      if (name == secret_name(Platform::YouTube, "visibility")) {
        for (const auto v : kVisibilities) {
          if (value == privacy_value(v)) {
            next.visibility = v;
          }
        }
      }
      for (auto p : kPlatforms) {
        if (name == secret_name(p, "client-id")) {
          session(p).client_id = value;
          state_.accounts[platform_index(p)].client_id = value;
        }
      }
    }
  }

  void save_config() {
    if (deps_.config_file.empty()) return;
    std::lock_guard file_lock(file_mutex_);
    const auto ids = snapshot();
    const auto& next = ids.account(Platform::YouTube).next_broadcast;
    std::error_code error;
    std::filesystem::create_directories(deps_.config_file.parent_path(), error);
    auto temporary = deps_.config_file;
    temporary += ".tmp";
    {
      std::ofstream out(temporary, std::ios::trunc);
      for (auto p : kPlatforms) {
        const auto& id = ids.account(p).client_id;
        if (!id.empty()) out << secret_name(p, "client-id") << '\t' << id << '\n';
      }
      out << secret_name(Platform::YouTube, "visibility") << '\t'
          << privacy_value(next.visibility) << '\n';
      out << secret_name(Platform::YouTube, "title") << '\t' << next.title << '\n';
      out << secret_name(Platform::YouTube, "description") << '\t' << json_string(next.description) << '\n';
      if (!out) return;
    }
    std::filesystem::permissions(temporary,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 error);
    std::filesystem::rename(temporary, deps_.config_file, error);
  }

  // ---- signing in ----
  void signed_out(Platform p, const std::string& why) {
    update(p, [&](AccountState& a) {
      a.sign_in = SignInState::SignedOut;
      a.user_code.clear();
      a.verification_url.clear();
      a.user_name.clear();
      a.error = why;
    });
  }

  // Drops the sign-in: tokens, chat and what was read with them.
  void forget(Platform p, const std::string& why) {
    Session& s = session(p);
    s.chat = {};
    s.access.clear();
    s.refresh.clear();
    s.user_id.clear();
    s.login.clear();
    s.live_chat_id.clear();
    s.prepared_id.clear();
    if (deps_.secrets) deps_.secrets->erase(secret_name(p, "refresh-token"));
    update_snapshot([&](AccountsSnapshot& all) {
      AccountState& a = all.accounts[platform_index(p)];
      const std::string id = a.client_id;
      const bool secret = a.has_client_secret;
      auto next = std::move(a.next_broadcast);
      a = {};
      a.client_id = id;
      a.has_client_secret = secret;
      a.next_broadcast = std::move(next);
      if (p == Platform::YouTube) ingest_.reset();
      a.error = why;
      std::erase_if(all.chat, [p](const ChatMessage& m) { return m.platform == p; });
    });
  }

  void keep_tokens(Platform p, const Json& body) {
    Session& s = session(p);
    s.access = body.text("access_token");
    // Twitch hands out a new refresh token each time; Google keeps the old one.
    if (const auto next = body.text("refresh_token"); !next.empty()) {
      s.refresh = next;
      if (deps_.secrets) {
        deps_.secrets->store(secret_name(p, "refresh-token"),
                             std::string("OBSUnix ") + platform_name(p) + " sign-in", next);
      }
    }
  }

  // False when the sign-in could not be renewed; it is then dropped, unless the
  // platform could not be reached.
  bool renew(Platform p, std::stop_token stop) {
    Session& s = session(p);
    if (s.refresh.empty()) return false;
    std::string body = form({{"grant_type", "refresh_token"},
                             {"refresh_token", s.refresh},
                             {"client_id", s.client_id}});
    if (p == Platform::YouTube) body += "&" + form({{"client_secret", s.client_secret}});
    const auto url = std::string(p == Platform::Twitch ? kTwitchId : kGoogleAuth) + "token";
    const auto answer = deps_.http->send(post_form(url, body), stop);
    if (answer.status == 200) {
      const Json json = Json::parse(answer.body);
      if (printable_token(json.text("access_token"))) {
        keep_tokens(p, json);
        return true;
      }
    }
    if (answer.status == 400 || answer.status == 401) {
      forget(p, std::string("Your ") + platform_name(p) + " sign-in expired. Sign in again.");
    }
    return false;
  }

  // An authorized API call, renewing the access token once if it has lapsed.
  HttpResponse call(Platform p, HttpRequest request, std::stop_token stop) {
    Session& s = session(p);
    const auto base = request.headers;
    for (int attempt = 0;; ++attempt) {
      if (!printable_token(s.access)) return {401, {}};
      request.headers = base;
      request.headers.emplace_back("Authorization", "Bearer " + s.access);
      if (p == Platform::Twitch) request.headers.emplace_back("Client-Id", s.client_id);
      auto answer = deps_.http->send(request, stop);
      if (answer.status != 401 || attempt > 0 || !renew(p, stop)) return answer;
    }
  }

  // Learns who signed in. Empty on success, else why not.
  std::string identify(Platform p, std::stop_token stop) {
    Session& s = session(p);
    std::string name;
    if (p == Platform::Twitch) {
      const auto answer = deps_.http->send(
          {"GET", std::string(kTwitchId) + "validate", {{"Authorization", "OAuth " + s.access}},
           {}, {}},
          stop);
      const Json json = Json::parse(answer.body);
      s.login = lowered(json.text("login"));
      s.user_id = json.text("user_id");
      const bool usable =
          !s.login.empty() && !s.user_id.empty() &&
          std::all_of(s.login.begin(), s.login.end(), [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
          });
      if (answer.status != 200 || !usable) return "Twitch: " + said(answer);
      name = s.login;
    } else {
      const auto answer = call(
          p, {"GET", std::string(kYouTubeApi) + "channels?part=snippet&mine=true", {}, {}, {}},
          stop);
      const auto items = Json::parse(answer.body).at("items").items();
      if (answer.status != 200) return "YouTube: " + said(answer);
      if (items.empty()) return "That Google account has no YouTube channel.";
      name = clean_text(items.front().at("snippet").text("title"), kAuthorBytes);
    }
    update(p, [&](AccountState& a) {
      a.sign_in = SignInState::SignedIn;
      a.user_name = name;
      a.user_code.clear();
      a.verification_url.clear();
      a.error.clear();
    });
    return {};
  }

  void restore(Platform p, std::uint64_t generation, std::stop_token stop) {
    Session& s = session(p);
    // Never set up: leave the keyring alone.
    if (!deps_.secrets || s.client_id.empty()) return;
    if (p == Platform::YouTube) {
      s.client_secret = deps_.secrets->load(secret_name(p, "client-secret")).value_or("");
      update(p, [&](AccountState& a) { a.has_client_secret = !s.client_secret.empty(); });
    }
    const auto saved = deps_.secrets->load(secret_name(p, "refresh-token"));
    if (!saved || !current(p, generation)) return;
    s.refresh = *saved;
    update(p, [](AccountState& a) { a.sign_in = SignInState::Starting; });
    if (!renew(p, stop)) {
      // Unreachable: the saved sign-in stays for next time.
      update(p, [&](AccountState& a) {
        a.sign_in = SignInState::SignedOut;
        if (a.error.empty()) {
          a.error = std::string("Could not reach ") + platform_name(p) + ".";
        }
      });
      return;
    }
    if (const auto why = identify(p, stop); !why.empty()) return signed_out(p, why);
    read_info(p, stop);
  }

  void begin(Platform p, std::uint64_t generation, std::stop_token stop) {
    if (!current(p, generation)) return;
    Session& s = session(p);
    if (s.client_id.empty()) return signed_out(p, "Enter the client ID of your application first.");
    if (p == Platform::YouTube && s.client_secret.empty()) {
      return signed_out(p, "YouTube also needs the client secret of your application.");
    }
    update(p, [](AccountState& a) {
      a.sign_in = SignInState::Starting;
      a.error.clear();
    });
    const auto request =
        p == Platform::Twitch
            ? post_form(std::string(kTwitchId) + "device",
                        form({{"client_id", s.client_id}, {"scopes", kTwitchScopes}}))
            : post_form(std::string(kGoogleAuth) + "device/code",
                        form({{"client_id", s.client_id}, {"scope", kYouTubeScope}}));
    const auto answer = deps_.http->send(request, stop);
    if (!current(p, generation)) return;
    const Json json = Json::parse(answer.body);
    const std::string device = json.text("device_code");
    const std::string code = clean_text(json.text("user_code"), 32);
    std::string url = json.text("verification_uri");
    if (url.empty()) url = json.text("verification_url");
    if (answer.status != 200 || device.empty() || code.empty() || !url.starts_with("https://") ||
        !printable_token(url)) {
      return signed_out(p, std::string(platform_name(p)) + ": " + said(answer));
    }
    const auto interval = std::clamp<std::int64_t>(json.at("interval").number(), 5, 60);
    const auto lifetime = std::clamp<std::int64_t>(json.at("expires_in").number(), 60, 3600);
    update(p, [&](AccountState& a) {
      a.sign_in = SignInState::WaitingForUser;
      a.user_code = code;
      a.verification_url = url;
    });
    poll(p, generation, device, interval, Steady::now() + seconds_of(lifetime));
  }

  void poll(Platform p, std::uint64_t generation, std::string device, std::int64_t interval,
            Steady::time_point deadline) {
    worker(p)->post(
        [this, p, generation, device = std::move(device), interval,
         deadline](std::stop_token stop) {
          if (!current(p, generation)) return;
          if (Steady::now() > deadline) return signed_out(p, "The code expired. Sign in again.");
          Session& s = session(p);
          std::string body = form(
              {{"client_id", s.client_id}, {"device_code", device}, {"grant_type", kDeviceGrant}});
          body += "&" + (p == Platform::Twitch ? form({{"scopes", kTwitchScopes}})
                                               : form({{"client_secret", s.client_secret}}));
          const auto url = std::string(p == Platform::Twitch ? kTwitchId : kGoogleAuth) + "token";
          const auto answer = deps_.http->send(post_form(url, body), stop);
          if (!current(p, generation)) return;
          const Json json = Json::parse(answer.body);
          if (answer.status == 200 && printable_token(json.text("access_token"))) {
            keep_tokens(p, json);
            if (const auto why = identify(p, stop); !why.empty()) return forget(p, why);
            return read_info(p, stop);
          }
          const std::string error = json.text(p == Platform::Twitch ? "message" : "error");
          if (answer.status == 0 || error == "authorization_pending") {
            return poll(p, generation, device, interval, deadline);
          }
          if (error == "slow_down") return poll(p, generation, device, interval + 5, deadline);
          signed_out(p, error == "access_denied"
                            ? std::string("The request was declined.")
                            : std::string(platform_name(p)) + ": " + said(answer));
        },
        seconds_of(interval));
  }

  // ---- stream information ----
  void info_result(Platform p, std::string note, bool failed) {
    update(p, [&](AccountState& a) {
      a.info_busy = false;
      a.info_note = std::move(note);
      a.info_failed = failed;
    });
  }

  // The broadcast being sent, or the next one planned. Empty id: none. Empty
  // optional: the question failed, and `why` says how.
  std::optional<Broadcast> find_broadcast(std::stop_token stop, std::string& why) {
    for (const bool live : {true, false}) {
      const auto answer =
          call(Platform::YouTube,
               {"GET",
                std::string(kYouTubeApi) + "liveBroadcasts?part=id,snippet&broadcastStatus=" +
                    (live ? "active" : "upcoming"),
                {}, {}, {}},
               stop);
      if (answer.status != 200) {
        why = "YouTube: " + said(answer);
        return std::nullopt;
      }
      const auto items = Json::parse(answer.body).at("items").items();
      if (items.empty()) continue;
      const Json snippet = items.front().at("snippet");
      return Broadcast{items.front().text("id"), clean_text(snippet.text("title"), 400),
                       snippet.text("scheduledStartTime"), snippet.text("liveChatId"), live};
    }
    return Broadcast{};
  }

  void read_info(Platform p, std::stop_token stop) {
    Session& s = session(p);
    if (s.access.empty()) return;
    update(p, [](AccountState& a) { a.info_busy = true; });
    if (p == Platform::Twitch) {
      const auto answer = call(p,
                               {"GET",
                                std::string(kTwitchApi) + "channels?broadcaster_id=" +
                                    encode(s.user_id),
                                {}, {}, {}},
                               stop);
      const auto items = Json::parse(answer.body).at("data").items();
      if (answer.status != 200 || items.empty()) {
        return info_result(p, "Twitch: " + said(answer), true);
      }
      update(p, [&](AccountState& a) {
        a.title = clean_text(items.front().text("title"), 600);
        a.category = clean_text(items.front().text("game_name"), 200);
        a.info_busy = false;
        a.info_note.clear();
        a.info_failed = false;
      });
      return;
    }
    std::string why;
    const auto broadcast = find_broadcast(stop, why);
    if (!broadcast) return info_result(p, why, true);
    update(p, [&](AccountState& a) {
      a.title = broadcast->id.empty() ? a.next_broadcast.title : broadcast->title;
      a.info_busy = false;
      a.info_failed = false;
      a.info_note = broadcast->id.empty() ? "A broadcast is created when you go live."
                    : broadcast->live     ? "Live on YouTube now."
                                          : "This is the next planned broadcast.";
    });
  }

  void write_info(Platform p, const std::string& title, const std::string& category,
                  std::stop_token stop) {
    Session& s = session(p);
    if (s.access.empty()) return;
    const std::size_t limit = p == Platform::Twitch ? kTwitchTitle : kYouTubeTitle;
    if (title.find_first_not_of(' ') == std::string::npos) {
      return info_result(p, "Write a title.", true);
    }
    if (characters(title) > limit) {
      return info_result(p, "The title is longer than " + std::to_string(limit) + " characters.",
                         true);
    }
    update(p, [](AccountState& a) {
      a.info_busy = true;
      a.info_note.clear();
    });
    if (p == Platform::Twitch) {
      std::string body = "{\"title\":" + json_string(title);
      std::string chosen;
      if (!category.empty()) {
        const auto found = call(
            p,
            {"GET",
             std::string(kTwitchApi) + "search/categories?first=20&query=" + encode(category),
             {}, {}, {}},
            stop);
        if (found.status != 200) return info_result(p, "Twitch: " + said(found), true);
        const auto items = Json::parse(found.body).at("data").items();
        if (items.empty()) return info_result(p, "Twitch has no category like that.", true);
        Json match = items.front();
        for (const auto& item : items) {
          if (lowered(item.text("name")) == lowered(category)) {
            match = item;
            break;
          }
        }
        body += ",\"game_id\":" + json_string(match.text("id"));
        chosen = clean_text(match.text("name"), 200);
      }
      body += "}";
      const auto answer = call(p,
                               {"PATCH",
                                std::string(kTwitchApi) + "channels?broadcaster_id=" +
                                    encode(s.user_id),
                                {}, "application/json", body},
                               stop);
      if (answer.status != 204) return info_result(p, "Twitch: " + said(answer), true);
      update(p, [&](AccountState& a) {
        a.title = title;
        if (!chosen.empty()) a.category = chosen;
      });
      return info_result(p, "Updated on Twitch.", false);
    }
    update(p, [&](AccountState& a) { a.next_broadcast.title = clean_text(title, 400); });
    save_config();
    std::string why;
    const auto broadcast = find_broadcast(stop, why);
    if (!broadcast) return info_result(p, why, true);
    if (broadcast->id.empty()) {
      update(p, [&](AccountState& a) { a.title = title; });
      return info_result(p, "Saved for your next broadcast.", false);
    }
    // An update of the snippet must repeat the planned start; what is left out
    // keeps its value.
    const std::string body = "{\"id\":" + json_string(broadcast->id) +
                             ",\"snippet\":{\"title\":" + json_string(title) +
                             ",\"scheduledStartTime\":" +
                             json_string(broadcast->scheduled_start) + "}}";
    const auto answer = call(p,
                             {"PUT", std::string(kYouTubeApi) + "liveBroadcasts?part=snippet", {},
                              "application/json", body},
                             stop);
    if (answer.status != 200) return info_result(p, "YouTube: " + said(answer), true);
    update(p, [&](AccountState& a) { a.title = title; });
    info_result(p, "Updated on YouTube.", false);
  }

  // ---- going live on YouTube ----
  // The studio's own reusable stream, created the first time.
  std::optional<LiveStream> find_stream(std::stop_token stop, std::string& why) {
    const std::string base = std::string(kYouTubeApi) + "liveStreams?part=";
    const auto listed = call(
        Platform::YouTube,
        {"GET", base + "id,snippet,cdn&mine=true&maxResults=50", {}, {}, {}}, stop);
    if (listed.status != 200) {
      why = "YouTube: " + said(listed);
      return std::nullopt;
    }
    Json stream;
    for (const auto& item : Json::parse(listed.body).at("items").items()) {
      if (item.at("snippet").text("title") == kYouTubeStreamName) {
        stream = item;
        break;
      }
    }
    if (!stream) {
      const std::string body =
          "{\"snippet\":{\"title\":" + json_string(kYouTubeStreamName) +
          "},\"cdn\":{\"ingestionType\":\"rtmp\",\"resolution\":\"variable\","
          "\"frameRate\":\"variable\"},\"contentDetails\":{\"isReusable\":true}}";
      const auto made = call(
          Platform::YouTube,
          {"POST", base + "snippet,cdn,contentDetails", {}, "application/json", body}, stop);
      if (made.status != 200) {
        why = "YouTube: " + said(made);
        return std::nullopt;
      }
      stream = Json::parse(made.body);
    }
    const Json info = stream.at("cdn").at("ingestionInfo");
    LiveStream out{stream.text("id"),
                   {info.text("rtmpsIngestionAddress"), info.text("streamName")}};
    if (out.id.empty() || !out.ingest.endpoint.starts_with("rtmps://") ||
        !printable_token(out.ingest.endpoint) || !printable_token(out.ingest.key)) {
      why = "YouTube did not say where to send the stream.";
      return std::nullopt;
    }
    return out;
  }

  // Leaves a broadcast bound to `stream`: the one already live, one prepared
  // earlier with the same choices, or a new one. A broadcast bound to another
  // stream, such as one scheduled by hand, is never touched.
  bool ready_broadcast(const std::string& stream, const YouTubeBroadcast& settings,
                       std::stop_token stop, std::string& why) {
    Session& s = session(Platform::YouTube);
    const std::string privacy = privacy_value(settings.visibility);
    const std::string fields = "\"snippet\":{\"title\":" + json_string(settings.title) +
                               ",\"description\":" + json_string(settings.description) +
                               ",\"scheduledStartTime\":";
    const auto privacy_matches = [&](const Json& result) {
      if (result.at("status").text("privacyStatus") == privacy) return true;
      why = "YouTube did not confirm the chosen visibility. Check the event in YouTube Studio.";
      return false;
    };
    const std::string base = std::string(kYouTubeApi) + "liveBroadcasts";
    for (const bool live : {true, false}) {
      const auto answer = call(Platform::YouTube,
                               {"GET",
                                base + "?part=id,snippet,status,contentDetails&maxResults=50" +
                                    "&broadcastStatus=" + (live ? "active" : "upcoming"),
                                {}, {}, {}},
                               stop);
      if (answer.status != 200) {
        why = "YouTube: " + said(answer);
        return false;
      }
      for (const auto& item : Json::parse(answer.body).at("items").items()) {
        const Json details = item.at("contentDetails");
        if (details.text("boundStreamId") != stream) continue;
        const Json snippet = item.at("snippet");
        const bool same = item.at("status").text("privacyStatus") == privacy &&
                          snippet.text("title") == settings.title &&
                          snippet.text("description") == settings.description;
        if (live && !same) {
          why = "A broadcast with different details is already live. End it in YouTube Studio first.";
          return false;
        }
        if (!live && (!details.at("enableAutoStart").boolean() ||
                      details.text("latencyPreference") != kYouTubeLatency)) continue;
        if (!same) {
          if (s.prepared_id.empty() || item.text("id") != s.prepared_id) {
            why = "Another event uses this stream. Check its details in YouTube Studio first.";
            return false;
          }
          // A retry can change the settings. Keep the existing binding and start time.
          const auto body = "{\"id\":" + json_string(item.text("id")) + "," + fields +
                            json_string(snippet.text("scheduledStartTime")) +
                            "},\"status\":{\"privacyStatus\":" + json_string(privacy) + "}}";
          const auto changed = call(Platform::YouTube,
                                    {"PUT", base + "?part=snippet,status", {}, "application/json", body},
                                    stop);
          if (changed.status != 200) {
            why = "YouTube: " + said(changed);
            return false;
          }
          if (!privacy_matches(Json::parse(changed.body))) return false;
        }
        s.live_chat_id = snippet.text("liveChatId");
        return true;
      }
    }
    const std::string body =
        "{" + fields + json_string(utc_time(std::chrono::seconds(60))) +
        "},\"status\":{\"privacyStatus\":" + json_string(privacy) +
        ",\"selfDeclaredMadeForKids\":false},\"contentDetails\":{\"enableAutoStart\":true,"
        "\"enableAutoStop\":true,\"latencyPreference\":" + json_string(kYouTubeLatency) +
        ",\"monitorStream\":{\"enableMonitorStream\":false}}}";
    const auto made = call(Platform::YouTube,
                           {"POST", base + "?part=snippet,status,contentDetails", {},
                            "application/json", body},
                           stop);
    if (made.status != 200) {
      why = "YouTube: " + said(made);
      return false;
    }
    const Json broadcast = Json::parse(made.body);
    if (!privacy_matches(broadcast)) return false;
    const auto bound = call(Platform::YouTube,
                            {"POST",
                             base + "/bind?part=id&id=" + encode(broadcast.text("id")) +
                                 "&streamId=" + encode(stream),
                             {}, "application/json", {}},
                            stop);
    if (bound.status != 200) {
      why = "YouTube: " + said(bound);
      return false;
    }
    s.prepared_id = broadcast.text("id");
    s.live_chat_id = broadcast.at("snippet").text("liveChatId");
    return true;
  }

  void prepare(const std::optional<YouTubeBroadcast>& broadcast, std::uint64_t generation,
               std::uint64_t chat, std::uint64_t request, std::stop_token stop) {
    constexpr auto p = Platform::YouTube;
    if (!current(p, generation)) return;
    const auto failed = [this, request](const std::string& why) {
      update(p, [&](AccountState& a) {
        if (request != setup_request_) return;
        a.live = LiveSetup::Failed;
        a.live_note = why;
      });
    };
    Session& s = session(p);
    if (s.access.empty()) return failed("Sign in to YouTube first.");
    if (broadcast) {
      if (const auto error = broadcast->error(); !error.empty()) return failed(error);
      update(p, [&](AccountState& a) { a.next_broadcast = *broadcast; });
      save_config();
    }
    std::string why;
    const auto stream = find_stream(stop, why);
    if (!stream) return failed(why);
    if (broadcast && !ready_broadcast(stream->id, *broadcast, stop, why)) return failed(why);
    if (!current(p, generation)) return;
    update_snapshot([&](AccountsSnapshot& all) {
      if (request != setup_request_) return;
      auto& account = all.accounts[platform_index(p)];
      if (broadcast) account.title = broadcast->title;
      account.live = LiveSetup::Ready;
      ingest_ = stream->ingest;
    });
    // Unless the chat was switched while this was under way.
    auto expected = chat;
    if (!broadcast || !chat_[platform_index(p)].compare_exchange_strong(expected, chat + 1)) return;
    update(p, [](AccountState& a) {
      a.chat = ChatLink::Connecting;
      a.chat_note.clear();
    });
    poll_youtube_chat(chat + 1, {}, {}, stop);
  }

  // ---- chat ----
  void add_messages(std::vector<ChatMessage> messages) {
    if (messages.empty()) return;
    update_snapshot([&](AccountsSnapshot& s) {
      for (auto& m : messages) {
        m.sequence = ++sequence_;
        s.chat.push_back(std::move(m));
      }
      if (s.chat.size() > kChatHistory) {
        s.chat.erase(s.chat.begin(),
                     s.chat.begin() + static_cast<std::ptrdiff_t>(s.chat.size() - kChatHistory));
      }
    });
  }

  template <typename F>
  void remove_messages(F&& matches) {
    update_snapshot([&](AccountsSnapshot& s) { std::erase_if(s.chat, matches); });
  }

  void start_twitch_chat(std::uint64_t generation) {
    Session& s = session(Platform::Twitch);
    s.chat = std::jthread([this, generation, token = s.access, login = s.login](
                              std::stop_token stop) { read_twitch(generation, token, login, stop); });
  }

  void chat_state(Platform p, std::uint64_t generation, ChatLink link, const std::string& note) {
    if (!chatting(p, generation)) return;
    update(p, [&](AccountState& a) {
      a.chat = link;
      a.chat_note = note;
    });
  }

  // The socket reader. `token` and `login` were checked to be safe in a line.
  void read_twitch(std::uint64_t generation, const std::string& token, const std::string& login,
                   std::stop_token stop) {
    constexpr auto p = Platform::Twitch;
    std::int64_t wait = 1;
    std::mutex mutex;
    std::condition_variable_any pause;
    while (!stop.stop_requested() && chatting(p, generation)) {
      const auto stream = deps_.twitch_chat();
      if (stream && stream->connect(stop) &&
          stream->write_line("CAP REQ :twitch.tv/tags twitch.tv/commands", stop) &&
          stream->write_line("PASS oauth:" + token, stop) &&
          stream->write_line("NICK " + login, stop) &&
          stream->write_line("JOIN #" + login, stop)) {
        while (const auto raw = stream->read_line(stop)) {
          const auto line = parse_irc(*raw);
          if (!line) continue;
          if (line->command == "PING") {
            stream->write_line("PONG :" + line->text, stop);
          } else if (line->command == "RECONNECT") {
            break;
          } else if (line->command == "NOTICE" &&
                     line->text.find("authentication failed") != std::string::npos) {
            // Probably an expired token: the platform thread renews it.
            worker(p)->post([this, generation](std::stop_token s) { chat_refused(generation, s); });
            return;
          } else if (line->command == "366" || line->command == "ROOMSTATE") {
            wait = 1;
            chat_state(p, generation, ChatLink::Connected, {});
          } else if (line->command == "PRIVMSG") {
            handle_privmsg(*line);
          } else if (line->command == "CLEARMSG") {
            const auto id = line->tag("target-msg-id");
            remove_messages(
                [&](const ChatMessage& m) { return m.platform == p && !id.empty() && m.id == id; });
          } else if (line->command == "CLEARCHAT") {
            const auto& who = line->text;
            remove_messages([&](const ChatMessage& m) {
              return m.platform == p && (who.empty() || m.author_login == who);
            });
          }
        }
      }
      if (stop.stop_requested() || !chatting(p, generation)) return;
      chat_state(p, generation, ChatLink::Connecting, "Reconnecting to the chat.");
      std::unique_lock lock(mutex);
      pause.wait_for(lock, stop, seconds_of(wait), [] { return false; });
      wait = std::min<std::int64_t>(wait * 2, 30);
    }
  }

  void handle_privmsg(const IrcLine& line) {
    ChatMessage m;
    m.platform = Platform::Twitch;
    m.author_login = line.nick();
    m.author = clean_text(line.tag("display-name"), kAuthorBytes);
    if (m.author.empty()) m.author = clean_text(m.author_login, kAuthorBytes);
    std::string_view text = line.text;
    // "/me waves" arrives wrapped in a CTCP ACTION.
    if (text.starts_with("\1ACTION ")) text.remove_prefix(8);
    m.text = clean_text(text, kMessageBytes);
    const auto badges = line.tag("badges");
    m.highlighted = badges.find("broadcaster/") != std::string::npos ||
                    badges.find("moderator/") != std::string::npos;
    m.id = line.tag("id");
    if (!m.text.empty()) add_messages({std::move(m)});
  }

  void chat_refused(std::uint64_t generation, std::stop_token stop) {
    constexpr auto p = Platform::Twitch;
    if (!chatting(p, generation)) return;
    Session& s = session(p);
    s.chat = {};
    if (++s.chat_refusals > 1 || !renew(p, stop)) {
      return chat_state(p, generation, ChatLink::Off,
                        "Twitch refused the chat sign-in. Sign out and sign in again.");
    }
    start_twitch_chat(generation);
  }

  void poll_youtube_chat(std::uint64_t generation, std::string chat_id, std::string page,
                         std::stop_token stop) {
    constexpr auto p = Platform::YouTube;
    if (!chatting(p, generation)) return;
    const auto again = [&](std::string id, std::string next, std::chrono::milliseconds delay) {
      worker(p)->post(
          [this, generation, id = std::move(id), next = std::move(next)](std::stop_token s) {
            poll_youtube_chat(generation, id, next, s);
          },
          delay);
    };
    Session& s = session(p);
    // A prepared broadcast has its chat before it is live.
    if (chat_id.empty()) chat_id = s.live_chat_id;
    if (chat_id.empty()) {
      std::string why;
      const auto broadcast = find_broadcast(stop, why);
      if (!broadcast || !broadcast->live || broadcast->chat_id.empty()) {
        chat_state(p, generation, ChatLink::Connecting,
                   broadcast ? "Waiting for your YouTube broadcast to be live." : why);
        return again({}, {}, seconds_of(kYouTubeWaitForBroadcast));
      }
      chat_id = broadcast->chat_id;
      page.clear();
    }
    std::string url = std::string(kYouTubeApi) +
                      "liveChat/messages?part=snippet,authorDetails&maxResults=200&liveChatId=" +
                      encode(chat_id);
    if (!page.empty()) url += "&pageToken=" + encode(page);
    const auto answer = call(p, {"GET", url, {}, {}, {}}, stop);
    if (!chatting(p, generation)) return;
    const Json json = Json::parse(answer.body);
    if (answer.status != 200) {
      const auto errors = json.at("error").at("errors").items();
      const std::string reason = errors.empty() ? std::string() : errors.front().text("reason");
      if (reason == "quotaExceeded") {
        return chat_state(p, generation, ChatLink::Off,
                          "Today's YouTube quota of your application is used up.");
      }
      if (reason == "liveChatDisabled") {
        return chat_state(p, generation, ChatLink::Off, "This broadcast has its chat turned off.");
      }
      chat_state(p, generation, ChatLink::Connecting, "YouTube: " + said(answer));
      if (chat_id == s.live_chat_id) {
        // It may only not be open yet.
        if (reason != "liveChatEnded" && reason != "liveChatNotFound") {
          return again(chat_id, page, seconds_of(kYouTubeFastestPollMs / 1000));
        }
        s.live_chat_id.clear();
      }
      // A chat that ended or went away is looked up again.
      const bool gone = answer.status == 403 || answer.status == 404;
      return again(gone ? std::string() : chat_id, gone ? std::string() : page,
                   seconds_of(kYouTubeWaitForBroadcast));
    }
    std::vector<ChatMessage> messages;
    for (const auto& item : json.at("items").items()) {
      const Json snippet = item.at("snippet");
      const std::string type = snippet.text("type");
      if (type == "messageDeletedEvent") {
        const auto id = snippet.at("messageDeletedDetails").text("deletedMessageId");
        std::erase_if(messages, [&](const ChatMessage& m) { return m.id == id; });
        remove_messages(
            [&](const ChatMessage& m) { return m.platform == p && !id.empty() && m.id == id; });
        continue;
      }
      if (type == "userBannedEvent") {
        const auto who =
            snippet.at("userBannedDetails").at("bannedUserDetails").text("channelId");
        std::erase_if(messages, [&](const ChatMessage& m) { return m.author_login == who; });
        remove_messages([&](const ChatMessage& m) {
          return m.platform == p && !who.empty() && m.author_login == who;
        });
        continue;
      }
      const Json author = item.at("authorDetails");
      ChatMessage m;
      m.platform = p;
      m.author = clean_text(author.text("displayName"), kAuthorBytes);
      m.text = clean_text(snippet.text("displayMessage"), kMessageBytes);
      m.highlighted = author.at("isChatOwner").boolean() || author.at("isChatModerator").boolean();
      m.id = item.text("id");
      m.author_login = author.text("channelId");
      if (!m.text.empty()) messages.push_back(std::move(m));
    }
    add_messages(std::move(messages));
    if (!json.text("offlineAt").empty()) {
      s.live_chat_id.clear();
      return chat_state(p, generation, ChatLink::Off, "The YouTube broadcast has ended.");
    }
    chat_state(p, generation, ChatLink::Connected, {});
    const auto wait = std::clamp<std::int64_t>(json.at("pollingIntervalMillis").number(),
                                               kYouTubeFastestPollMs, 60'000);
    again(chat_id, json.text("nextPageToken"), deps_.second * wait / 1000);
  }

  const Dependencies deps_;

  mutable std::mutex mutex_;
  AccountsSnapshot state_;
  std::uint64_t sequence_ = 0;  // under mutex_
  std::optional<StreamIngest> ingest_;   // under mutex_
  std::uint64_t setup_request_ = 0;  // a late reply cannot start a newer review

  std::mutex wake_mutex_;
  std::function<void()> wake_;
  std::mutex file_mutex_;

  std::array<std::atomic<std::uint64_t>, 2> auth_{};  // bumped to abandon a sign-in
  std::array<std::atomic<std::uint64_t>, 2> chat_{};  // bumped to abandon a chat
  std::array<Session, 2> sessions_;
  std::array<std::unique_ptr<Worker>, 2> workers_;
};

}  // namespace

std::shared_ptr<Accounts> make_accounts(Dependencies dependencies) {
  return std::make_shared<Service>(std::move(dependencies));
}

std::filesystem::path default_accounts_file() {
  if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && *config == '/') {
    return std::filesystem::path(config) / "obsunix" / "accounts.conf";
  }
  if (const char* home = std::getenv("HOME"); home && *home == '/') {
    return std::filesystem::path(home) / ".config" / "obsunix" / "accounts.conf";
  }
  return {};
}

}  // namespace obsunix::accounts
