// Twitch and YouTube behavior against scripted answers. Every token here is
// made up.

#include <gio/gio.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#include "irc.hpp"
#include "obsunix/accounts/service.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::accounts;
using namespace std::chrono_literals;

namespace {

struct FakeHttp final : HttpClient {
  using Handler = std::function<HttpResponse(const HttpRequest&)>;

  HttpResponse send(const HttpRequest& request, std::stop_token) override {
    std::lock_guard lock(mutex);
    requests.push_back(request);
    return handler(request);
  }
  // Requests whose URL contains `part`.
  std::vector<HttpRequest> to(const std::string& part) {
    std::lock_guard lock(mutex);
    std::vector<HttpRequest> out;
    for (const auto& r : requests) {
      if (r.url.find(part) != std::string::npos) out.push_back(r);
    }
    return out;
  }

  std::mutex mutex;
  std::vector<HttpRequest> requests;
  Handler handler;
};

struct FakeSecrets final : SecretStore {
  std::optional<std::string> load(const std::string& name) override {
    std::lock_guard lock(mutex);
    const auto found = values.find(name);
    if (found == values.end()) return std::nullopt;
    return found->second;
  }
  bool store(const std::string& name, const std::string&, const std::string& value) override {
    std::lock_guard lock(mutex);
    values[name] = value;
    return true;
  }
  void erase(const std::string& name) override {
    std::lock_guard lock(mutex);
    values.erase(name);
  }
  std::mutex mutex;
  std::map<std::string, std::string> values;
};

// A chat server the test speaks for.
struct Wire {
  void say(std::string line) {
    {
      std::lock_guard lock(mutex);
      incoming.push_back(std::move(line));
    }
    changed.notify_all();
  }
  std::vector<std::string> sent() {
    std::lock_guard lock(mutex);
    return outgoing;
  }
  std::mutex mutex;
  std::condition_variable_any changed;
  std::deque<std::string> incoming;
  std::vector<std::string> outgoing;
};

struct FakeStream final : ChatStream {
  explicit FakeStream(std::shared_ptr<Wire> w) : wire(std::move(w)) {}
  bool connect(std::stop_token) override { return true; }
  std::optional<std::string> read_line(std::stop_token stop) override {
    std::unique_lock lock(wire->mutex);
    if (!wire->changed.wait(lock, stop, [&] { return !wire->incoming.empty(); })) {
      return std::nullopt;
    }
    auto line = std::move(wire->incoming.front());
    wire->incoming.pop_front();
    return line;
  }
  bool write_line(const std::string& line, std::stop_token) override {
    std::lock_guard lock(wire->mutex);
    wire->outgoing.push_back(line);
    return true;
  }
  std::shared_ptr<Wire> wire;
};

struct Studio {
  Studio() {
    deps.http = http;
    deps.secrets = secrets;
    deps.twitch_chat = [w = wire] { return std::make_unique<FakeStream>(w); };
    deps.second = 1ms;
  }
  void start() { accounts = make_accounts(deps); }
  bool until(const std::function<bool(const AccountsSnapshot&)>& done) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!done(accounts->snapshot())) {
      if (std::chrono::steady_clock::now() > deadline) return false;
      std::this_thread::sleep_for(1ms);
    }
    return true;
  }
  AccountState account(Platform p) const { return accounts->snapshot().account(p); }

  std::shared_ptr<FakeHttp> http = std::make_shared<FakeHttp>();
  std::shared_ptr<FakeSecrets> secrets = std::make_shared<FakeSecrets>();
  std::shared_ptr<Wire> wire = std::make_shared<Wire>();
  Dependencies deps;
  std::shared_ptr<Accounts> accounts;
};

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

std::string header(const HttpRequest& r, const std::string& name) {
  for (const auto& [n, v] : r.headers) {
    if (n == name) return v;
  }
  return {};
}

// Twitch, answering one "pending" before the user has entered the code.
FakeHttp::Handler twitch(std::shared_ptr<int> pending = std::make_shared<int>(1)) {
  return [pending](const HttpRequest& r) -> HttpResponse {
    if (has(r.url, "oauth2/device")) {
      return {200, R"({"device_code":"dev-1","user_code":"ABCD-1234","interval":5,)"
                   R"("expires_in":3600,"verification_uri":"https://www.twitch.tv/activate"})"};
    }
    if (has(r.url, "oauth2/token")) {
      if (has(r.body, "grant_type=refresh_token")) {
        return {200, R"({"access_token":"access-2","refresh_token":"refresh-2"})"};
      }
      if ((*pending)-- > 0) return {400, R"({"status":400,"message":"authorization_pending"})"};
      return {200, R"({"access_token":"access-1","refresh_token":"refresh-1"})"};
    }
    if (has(r.url, "oauth2/validate")) return {200, R"({"login":"Someone","user_id":"42"})"};
    if (has(r.url, "search/categories")) {
      return {200, R"({"data":[{"id":"1","name":"Chess Masters"},{"id":"743","name":"Chess"}]})"};
    }
    if (has(r.url, "helix/channels")) {
      if (r.method == "PATCH") return {204, ""};
      return {200, R"({"data":[{"title":"Old title","game_name":"Art"}]})"};
    }
    return {200, "{}"};
  };
}

}  // namespace

OBSUNIX_TEST(chat_lines_are_parsed_and_made_safe) {
  const auto line = parse_irc(
      "@badges=moderator/1;display-name=Some\\sOne;id=m1 :someone!someone@x PRIVMSG #chan :hi: there");
  REQUIRE(line.has_value());
  CHECK_EQ(line->command, std::string("PRIVMSG"));
  CHECK_EQ(line->target, std::string("#chan"));
  CHECK_EQ(line->text, std::string("hi: there"));
  CHECK_EQ(line->tag("display-name"), std::string("Some One"));
  CHECK_EQ(line->nick(), std::string("someone"));
  CHECK_EQ(parse_irc("PING :tmi.twitch.tv")->text, std::string("tmi.twitch.tv"));
  CHECK(!parse_irc("").has_value());

  // Controls, a right-to-left override and broken UTF-8 are dropped; the cut is
  // on a character boundary.
  CHECK_EQ(clean_text("a\x01" "b\n\xE2\x80\xAE" "c\xff\xC3", 100), std::string("abc"));
  CHECK_EQ(clean_text("\xC3\xA9\xC3\xA9", 3), std::string("\xC3\xA9"));
}

OBSUNIX_TEST(signing_in_to_twitch_shows_a_code_and_keeps_only_the_refresh_token) {
  Studio studio;
  studio.http->handler = twitch(std::make_shared<int>(1000));  // not entered yet
  studio.start();
  studio.accounts->configure(Platform::Twitch, "my-client", "");
  studio.accounts->sign_in(Platform::Twitch);
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::Twitch).sign_in == SignInState::WaitingForUser;
  }));
  CHECK_EQ(studio.account(Platform::Twitch).user_code, std::string("ABCD-1234"));
  CHECK_EQ(studio.account(Platform::Twitch).verification_url,
           std::string("https://www.twitch.tv/activate"));
  const auto device = studio.http->to("oauth2/device").at(0);
  CHECK(has(device.body, "client_id=my-client"));
  CHECK(has(device.body, "scopes=channel%3Amanage%3Abroadcast%20chat%3Aread"));

  {
    std::lock_guard lock(studio.http->mutex);
    studio.http->handler = twitch(std::make_shared<int>(0));  // entered
  }
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::Twitch).title == "Old title";
  }));
  const auto account = studio.account(Platform::Twitch);
  CHECK(account.sign_in == SignInState::SignedIn);
  CHECK_EQ(account.user_name, std::string("someone"));
  CHECK_EQ(account.category, std::string("Art"));
  CHECK(account.user_code.empty());
  CHECK_EQ(studio.secrets->values.at("twitch.refresh-token"), std::string("refresh-1"));
  CHECK_EQ(studio.secrets->values.size(), std::size_t{1});

  studio.accounts->sign_out(Platform::Twitch);
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::Twitch).sign_in == SignInState::SignedOut;
  }));
  REQUIRE(studio.until([&](const AccountsSnapshot&) {
    return !studio.secrets->load("twitch.refresh-token").has_value();
  }));
  CHECK_EQ(studio.http->to("oauth2/revoke").size(), std::size_t{1});
  CHECK_EQ(studio.account(Platform::Twitch).client_id, std::string("my-client"));
}

OBSUNIX_TEST(a_saved_sign_in_is_restored_and_renewed_when_it_lapses) {
  auto folder = (std::filesystem::temp_directory_path() / "obsunix-accounts-XXXXXX").string();
  REQUIRE(::mkdtemp(folder.data()) != nullptr);
  const auto file = std::filesystem::path(folder) / "accounts.conf";
  std::ofstream(file) << "twitch.client-id\tmy-client\n";

  Studio studio;
  studio.deps.config_file = file;
  studio.secrets->values["twitch.refresh-token"] = "refresh-0";
  const auto answers = twitch();
  auto lapsed = std::make_shared<bool>(true);
  studio.http->handler = [answers, lapsed](const HttpRequest& r) {
    if (r.method == "PATCH" && std::exchange(*lapsed, false)) return HttpResponse{401, "{}"};
    return answers(r);
  };
  studio.start();
  CHECK_EQ(studio.account(Platform::Twitch).client_id, std::string("my-client"));
  studio.accounts->restore();
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::Twitch).title == "Old title";
  }));
  // Twitch's refresh tokens work once: the new one replaces it.
  CHECK_EQ(studio.secrets->load("twitch.refresh-token"), std::optional<std::string>("refresh-2"));

  studio.accounts->set_stream_info(Platform::Twitch, "New \"title\"", "chess");
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::Twitch).info_note == "Updated on Twitch.";
  }));
  const auto patches = studio.http->to("helix/channels?broadcaster_id=42");
  CHECK_EQ(patches.back().method, std::string("PATCH"));
  CHECK_EQ(patches.back().body, std::string(R"({"title":"New \"title\"","game_id":"743"})"));
  CHECK_EQ(header(patches.back(), "Client-Id"), std::string("my-client"));
  CHECK(has(header(patches.back(), "Authorization"), "Bearer "));
  CHECK_EQ(studio.account(Platform::Twitch).category, std::string("Chess"));

  studio.accounts->set_stream_info(Platform::Twitch, std::string(141, 'x'), "");
  CHECK(studio.until(
      [](const AccountsSnapshot& s) { return s.account(Platform::Twitch).info_failed; }));
  std::filesystem::remove_all(folder);
}

OBSUNIX_TEST(an_expired_saved_sign_in_is_forgotten) {
  Studio studio;
  studio.secrets->values["twitch.refresh-token"] = "old";
  studio.http->handler = [](const HttpRequest&) {
    return HttpResponse{400, R"({"status":400,"message":"Invalid refresh token"})"};
  };
  studio.start();
  studio.accounts->configure(Platform::Twitch, "my-client", "");
  studio.accounts->restore();
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return has(s.account(Platform::Twitch).error, "expired");
  }));
  CHECK(!studio.secrets->load("twitch.refresh-token").has_value());
}

OBSUNIX_TEST(twitch_chat_joins_the_own_channel_and_honors_moderation) {
  Studio studio;
  studio.http->handler = twitch(std::make_shared<int>(0));
  studio.start();
  studio.accounts->configure(Platform::Twitch, "my-client", "");
  studio.accounts->sign_in(Platform::Twitch);
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::Twitch).sign_in == SignInState::SignedIn;
  }));
  studio.accounts->set_chat(Platform::Twitch, true);
  studio.wire->say(":tmi.twitch.tv 366 someone #someone :End of /NAMES list");
  studio.wire->say("PING :tmi.twitch.tv");
  studio.wire->say("@display-name=Ana;id=1;badges= :ana!ana@x PRIVMSG #someone :hello");
  studio.wire->say("@display-name=Bo;id=2;badges=moderator/1 :bo!bo@x PRIVMSG #someone :hi all");
  studio.wire->say("@display-name=Cy;id=3 :cy!cy@x PRIVMSG #someone :spam");
  studio.wire->say("@display-name=Ana;id=4 :ana!ana@x PRIVMSG #someone :\1ACTION waves\1");
  studio.wire->say("@login=cy;target-msg-id=3 :tmi.twitch.tv CLEARMSG #someone :spam");
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.chat.size() == 3 && s.chat.back().text == "waves";
  }));
  const auto snapshot = studio.accounts->snapshot();
  CHECK(snapshot.account(Platform::Twitch).chat == ChatLink::Connected);
  CHECK_EQ(snapshot.chat[0].author, std::string("Ana"));
  CHECK(snapshot.chat[1].highlighted);
  const auto sent = studio.wire->sent();
  CHECK_EQ(sent.at(1), std::string("PASS oauth:access-1"));
  CHECK_EQ(sent.at(2), std::string("NICK someone"));
  CHECK_EQ(sent.at(3), std::string("JOIN #someone"));
  CHECK_EQ(sent.at(4), std::string("PONG :tmi.twitch.tv"));

  studio.wire->say(":tmi.twitch.tv CLEARCHAT #someone :ana");  // a timeout
  CHECK(studio.until([](const AccountsSnapshot& s) { return s.chat.size() == 1; }));
  studio.accounts->set_chat(Platform::Twitch, false);
  CHECK(studio.account(Platform::Twitch).chat == ChatLink::Off);
}

OBSUNIX_TEST(youtube_updates_the_broadcast_title_and_reads_its_chat) {
  Studio studio;
  auto quota = std::make_shared<bool>(false);
  studio.http->handler = [quota](const HttpRequest& r) -> HttpResponse {
    if (has(r.url, "device/code")) {
      return {200, R"({"device_code":"d","user_code":"WXYZ","interval":5,"expires_in":3600,)"
                   R"("verification_url":"https://www.google.com/device"})"};
    }
    if (has(r.url, "/token")) return {200, R"({"access_token":"yt-a","refresh_token":"yt-r"})"};
    if (has(r.url, "channels?part=snippet")) {
      return {200, R"({"items":[{"snippet":{"title":"My Channel"}}]})"};
    }
    if (has(r.url, "liveBroadcasts")) {
      if (r.method == "PUT") return {200, "{}"};
      return {200, R"({"items":[{"id":"b1","snippet":{"title":"Friday",)"
                   R"("scheduledStartTime":"2026-01-01T10:00:00Z","liveChatId":"chat1"}}]})"};
    }
    if (has(r.url, "liveChat/messages")) {
      if (*quota) return {403, R"({"error":{"errors":[{"reason":"quotaExceeded"}]}})"};
      if (has(r.url, "pageToken=p2")) return {200, R"({"items":[],"nextPageToken":"p2"})"};
      return {200, R"({"nextPageToken":"p2","pollingIntervalMillis":1000,"items":[)"
                   R"({"id":"m1","snippet":{"type":"textMessageEvent","displayMessage":"first"},)"
                   R"("authorDetails":{"displayName":"Dee","channelId":"c1","isChatOwner":true}}]})"};
    }
    return {200, "{}"};
  };
  studio.start();
  studio.accounts->configure(Platform::YouTube, "yt-client", "");
  studio.accounts->sign_in(Platform::YouTube);
  CHECK(studio.until([](const AccountsSnapshot& s) {
    return has(s.account(Platform::YouTube).error, "client secret");
  }));
  studio.accounts->configure(Platform::YouTube, "yt-client", "yt-secret");
  studio.accounts->sign_in(Platform::YouTube);
  REQUIRE(studio.until(
      [](const AccountsSnapshot& s) { return s.account(Platform::YouTube).title == "Friday"; }));
  CHECK_EQ(studio.account(Platform::YouTube).user_name, std::string("My Channel"));
  CHECK_EQ(studio.secrets->load("youtube.client-secret"), std::optional<std::string>("yt-secret"));

  studio.accounts->set_stream_info(Platform::YouTube, "Saturday", "");
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::YouTube).info_note == "Updated on YouTube.";
  }));
  CHECK_EQ(studio.http->to("liveBroadcasts?part=snippet").at(0).body,
           std::string(R"({"id":"b1","snippet":{"title":"Saturday",)"
                       R"("scheduledStartTime":"2026-01-01T10:00:00Z"}})"));

  studio.accounts->set_chat(Platform::YouTube, true);
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::YouTube).chat == ChatLink::Connected && s.chat.size() == 1;
  }));
  CHECK(studio.accounts->snapshot().chat[0].highlighted);
  {
    std::lock_guard lock(studio.http->mutex);
    *quota = true;
  }
  CHECK(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::YouTube).chat == ChatLink::Off &&
           has(s.account(Platform::YouTube).chat_note, "quota");
  }));
}

OBSUNIX_TEST(youtube_going_live_prepares_a_stream_a_broadcast_and_its_chat) {
  Studio studio;
  // What the scripted channel holds once the studio has created things.
  auto stream = std::make_shared<bool>(false);
  auto broadcast = std::make_shared<std::string>();  // its privacy
  auto active = std::make_shared<bool>(false);
  studio.secrets->values = {{"youtube.client-secret", "s"}, {"youtube.refresh-token", "r"}};
  studio.http->handler = [stream, broadcast, active](const HttpRequest& r) -> HttpResponse {
    if (has(r.url, "/token")) return {200, R"({"access_token":"yt-a"})"};
    if (has(r.url, "channels?part=snippet")) {
      return {200, R"({"items":[{"snippet":{"title":"My Channel"}}]})"};
    }
    const std::string made =
        R"({"id":"s1","snippet":{"title":"OBSUnix"},"cdn":{"ingestionInfo":{)"
        R"("rtmpsIngestionAddress":"rtmps://a.rtmps.youtube.com/live2","streamName":"abcd-1234"}}})";
    if (has(r.url, "liveStreams")) {
      if (r.method == "POST") {
        *stream = true;
        return {200, made};
      }
      return {200, *stream ? "{\"items\":[" + made + "]}" : std::string(R"({"items":[]})")};
    }
    if (has(r.url, "liveBroadcasts/bind")) return {200, "{}"};
    if (has(r.url, "liveBroadcasts")) {
      if (r.method == "PUT") return {200, R"({"status":{"privacyStatus":"private"}})"};
      if (r.method == "POST") {
        *broadcast = has(r.body, R"("privacyStatus":"public")") ? "public" : "unlisted";
        return {200, R"({"id":"b1","snippet":{"liveChatId":"chat1"},"status":{"privacyStatus":"public"}})"};
      }
      if (broadcast->empty() || !has(r.url, *active ? "broadcastStatus=active" : "broadcastStatus=upcoming")) {
        return {200, R"({"items":[]})"};
      }
      return {200, R"({"items":[{"id":"b1","snippet":{"title":"Friday night","liveChatId":"chat1",)"
                   R"("description":"Line one\nLine two","scheduledStartTime":"2026-06-01T12:00:00Z"},)"
                   R"("status":{"privacyStatus":")" + *broadcast +
                   R"("},"contentDetails":{"boundStreamId":"s1","enableAutoStart":true,)"
                   R"("latencyPreference":"ultraLow"}}]})"};
    }
    if (has(r.url, "liveChat/messages")) {
      return {200, R"({"items":[],"pollingIntervalMillis":60000})"};
    }
    return {200, "{}"};
  };
  const auto file = std::filesystem::temp_directory_path() /
                    ("obsunix-live-" + std::to_string(getpid())) / "accounts.conf";
  std::filesystem::create_directories(file.parent_path());
  std::ofstream(file) << "youtube.client-id\tyt-client\nyoutube.title\tFriday night\n";
  studio.deps.config_file = file;
  studio.start();
  studio.accounts->restore();
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::YouTube).sign_in == SignInState::SignedIn;
  }));
  CHECK(studio.account(Platform::YouTube).next_broadcast.visibility == Visibility::Unlisted);
  CHECK(!studio.accounts->ingest());

  const auto ready = [&] {
    return studio.until([](const AccountsSnapshot& s) {
      return s.account(Platform::YouTube).live == LiveSetup::Ready;
    });
  };
  // Only the stream key: nothing is broadcast.
  studio.accounts->prepare_live(std::nullopt);
  REQUIRE(ready());
  REQUIRE(studio.accounts->ingest().has_value());
  CHECK_EQ(studio.accounts->ingest()->endpoint, std::string("rtmps://a.rtmps.youtube.com/live2"));
  CHECK_EQ(studio.accounts->ingest()->key, std::string("abcd-1234"));
  CHECK(studio.http->to("liveBroadcasts?part=snippet,status").empty());

  studio.accounts->set_visibility(Visibility::Public);
  auto details = studio.account(Platform::YouTube).next_broadcast;
  details.description = "Line one\nLine two";
  studio.accounts->prepare_live(details);
  REQUIRE(ready());
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::YouTube).chat == ChatLink::Connected;
  }));
  const auto created = studio.http->to("liveBroadcasts?part=snippet,status,contentDetails");
  REQUIRE_EQ(created.size(), std::size_t{1});
  CHECK(has(created[0].body, R"("title":"Friday night")"));
  CHECK(has(created[0].body, R"("privacyStatus":"public")"));
  CHECK(has(created[0].body, R"("description":"Line one\u000aLine two")"));
  CHECK(has(created[0].body, R"("enableAutoStart":true)"));
  // Without this YouTube uses normal latency: viewers some 15 s behind.
  CHECK(has(created[0].body, R"("latencyPreference":"ultraLow")"));
  CHECK(has(studio.http->to("liveBroadcasts/bind").at(0).url, "id=b1&streamId=s1"));
  CHECK(has(studio.http->to("liveChat/messages").at(0).url, "liveChatId=chat1"));
  // The stream was created once and then reused.
  CHECK_EQ(studio.http->to("liveStreams?part=snippet,cdn,contentDetails").size(), std::size_t{1});

  // Reuse a prepared event. A change updates that same event before starting.
  const auto creations = [&] {
    return studio.http->to("liveBroadcasts?part=snippet,status,contentDetails").size();
  };
  studio.accounts->prepare_live(studio.account(Platform::YouTube).next_broadcast);
  REQUIRE(ready());
  CHECK_EQ(creations(), std::size_t{1});
  CHECK(studio.http->to("liveBroadcasts?part=snippet,status").size() == 1);
  details = {"Saturday", "Hola \"Canal\"\nDía 2", Visibility::Private};
  studio.accounts->prepare_live(details);
  REQUIRE(ready());
  CHECK_EQ(creations(), std::size_t{1});
  const auto updates = studio.http->to("liveBroadcasts?part=snippet,status");
  REQUIRE_EQ(updates.size(), 2u);
  CHECK_EQ(updates.back().method, "PUT");
  CHECK(has(updates.back().body, R"("id":"b1")"));
  CHECK(has(updates.back().body, R"("title":"Saturday")"));
  CHECK(has(updates.back().body, R"("scheduledStartTime":"2026-06-01T12:00:00Z")"));
  CHECK(has(updates.back().body, R"("description":"Hola \"Canal\"\u000aDía 2")"));
  CHECK(has(updates.back().body, R"("privacyStatus":"private")"));
  Studio reopened;
  reopened.deps.config_file = file;
  reopened.start();
  CHECK_EQ(reopened.account(Platform::YouTube).next_broadcast, details);

  // A live public broadcast must never consume a new private stream.
  {
    std::lock_guard lock(studio.http->mutex);
    *active = true;
  }
  studio.accounts->prepare_live(details);
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::YouTube).live == LiveSetup::Failed;
  }));
  CHECK(!studio.accounts->ingest());
  CHECK(has(studio.account(Platform::YouTube).live_note, "already live"));
  CHECK_EQ(studio.http->to("liveBroadcasts?part=snippet,status").size(), 2u);
  std::filesystem::remove_all(file.parent_path());
}

OBSUNIX_TEST(youtube_checks_character_limits_before_preparing_a_broadcast) {
  YouTubeBroadcast details;
  details.title = "  ";
  CHECK(!details.error().empty());
  details.title = std::string(99, 'a') + "é";
  details.description = std::string(4999, 'x') + "🎥";
  CHECK(details.error().empty());
  details.description += "x";
  CHECK(!details.error().empty());
  details.description.clear();
  details.title += "x";
  CHECK(!details.error().empty());
}

OBSUNIX_TEST(youtube_says_why_it_cannot_go_live) {
  Studio studio;
  studio.start();
  studio.accounts->prepare_live(studio.account(Platform::YouTube).next_broadcast);
  REQUIRE(studio.until([](const AccountsSnapshot& s) {
    return s.account(Platform::YouTube).live == LiveSetup::Failed;
  }));
  CHECK(has(studio.account(Platform::YouTube).live_note, "Sign in"));
  CHECK(!studio.accounts->ingest());
}

namespace {

// Accepts one connection on a loopback port and hands it to `serve`.
struct Loopback {
  explicit Loopback(std::function<void(GInputStream*, GOutputStream*)> serve) {
    listener = g_socket_listener_new();
    GInetAddress* local = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    GSocketAddress* any = g_inet_socket_address_new(local, 0);
    GSocketAddress* bound = nullptr;
    g_socket_listener_add_address(listener, any, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP,
                                  nullptr, &bound, nullptr);
    if (bound) {
      port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(bound));
      g_object_unref(bound);
    }
    g_object_unref(any);
    g_object_unref(local);
    thread = std::jthread([this, serve = std::move(serve)] {
      GSocketConnection* c = g_socket_listener_accept(listener, nullptr, cancel, nullptr);
      if (!c) return;
      serve(g_io_stream_get_input_stream(G_IO_STREAM(c)),
            g_io_stream_get_output_stream(G_IO_STREAM(c)));
      g_object_unref(c);
    });
  }
  ~Loopback() {
    g_cancellable_cancel(cancel);
    thread.join();
    g_object_unref(listener);
    g_object_unref(cancel);
  }
  GSocketListener* listener = nullptr;
  GCancellable* cancel = g_cancellable_new();
  std::uint16_t port = 0;
  std::jthread thread;
};

std::string read_until(GInputStream* in, const std::string& end) {
  std::string got;
  char byte = 0;
  while (got.find(end) == std::string::npos && g_input_stream_read(in, &byte, 1, nullptr, nullptr) == 1) {
    got += byte;
  }
  return got;
}

void write_text(GOutputStream* out, const std::string& text) {
  g_output_stream_write_all(out, text.data(), text.size(), nullptr, nullptr, nullptr);
}

}  // namespace

OBSUNIX_TEST(the_http_client_sends_what_it_is_given_and_does_not_follow_redirects) {
  std::string seen;
  Loopback server([&](GInputStream* in, GOutputStream* out) {
    seen = read_until(in, "\r\n\r\n");
    seen += read_until(in, "a=1");  // the body follows the headers
    write_text(out,
               "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/elsewhere\r\n"
               "Content-Length: 2\r\nConnection: close\r\n\r\nok");
  });
  REQUIRE(server.port != 0);
  const auto answer = make_http_client("obsunix-test")
                          ->send({"POST",
                                  "http://127.0.0.1:" + std::to_string(server.port) + "/x",
                                  {{"Authorization", "Bearer made-up"}},
                                  "application/x-www-form-urlencoded",
                                  "a=1"},
                                 {});
  CHECK_EQ(answer.status, 302);
  CHECK_EQ(answer.body, std::string("ok"));
  CHECK(has(seen, "POST /x HTTP/1.1"));
  CHECK(has(seen, "Authorization: Bearer made-up"));
  CHECK(has(seen, "a=1"));
}

OBSUNIX_TEST(the_chat_socket_reads_lines_and_stops_when_asked) {
  std::string seen;
  Loopback server([&](GInputStream* in, GOutputStream* out) {
    seen = read_until(in, "\r\n");
    write_text(out, "one\r\ntwo\r\n");
    read_until(in, "never");  // stay open until the client leaves
  });
  REQUIRE(server.port != 0);
  {
    auto stream = make_socket_chat_stream("127.0.0.1", server.port, false);
    REQUIRE(stream->connect({}));
    CHECK(stream->write_line("HELLO", {}));
    CHECK(!stream->write_line("two\r\nlines", {}));
    CHECK_EQ(stream->read_line({}), std::optional<std::string>("one"));
    CHECK_EQ(stream->read_line({}), std::optional<std::string>("two"));
    std::stop_source stop;
    std::jthread stopper([&] {
      std::this_thread::sleep_for(20ms);
      stop.request_stop();
    });
    CHECK(!stream->read_line(stop.get_token()).has_value());
  }
  CHECK_EQ(seen, std::string("HELLO\r\n"));
}
