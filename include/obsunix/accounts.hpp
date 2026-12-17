#pragma once

// Platform accounts: signing in to Twitch and YouTube, the title of the stream,
// reading its chat, and setting up a YouTube broadcast. Separate from the core:
// the studio is what hands a platform's stream key to a destination. Plain values and an interface; the networking lives in
// src/platform/accounts.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace obsunix {

enum class Platform : std::uint8_t { Twitch, YouTube };
inline constexpr std::array<Platform, 2> kPlatforms{Platform::Twitch, Platform::YouTube};
constexpr std::size_t platform_index(Platform p) { return static_cast<std::size_t>(p); }
constexpr const char* platform_name(Platform p) {
  return p == Platform::Twitch ? "Twitch" : "YouTube";
}

enum class SignInState : std::uint8_t {
  SignedOut,
  Starting,        // asking the platform for a code, or restoring a sign-in
  WaitingForUser,  // the code has to be entered on the platform's page
  SignedIn,
};

enum class ChatLink : std::uint8_t { Off, Connecting, Connected };

// Who can watch a YouTube broadcast the studio creates.
enum class Visibility : std::uint8_t { Public, Unlisted, Private };
inline constexpr std::array<Visibility, 3> kVisibilities{Visibility::Public, Visibility::Unlisted,
                                                         Visibility::Private};
constexpr const char* visibility_name(Visibility v) {
  return v == Visibility::Public ? "Public" : v == Visibility::Unlisted ? "Unlisted" : "Private";
}

// Confirm these together so a later account refresh cannot change a pending start.
struct YouTubeBroadcast {
  std::string title = "Live stream";
  std::string description;
  Visibility visibility = Visibility::Unlisted;

  bool operator==(const YouTubeBroadcast&) const = default;
  std::string error() const {
    const auto length = [](const std::string& text) {
      return std::count_if(text.begin(), text.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; });
    };
    if (title.find_first_not_of(" \t\r\n") == std::string::npos) return "Enter a title for YouTube.";
    if (title.find_first_of("\r\n\t") != std::string::npos) return "Keep the title on one line.";
    if (length(title) > 100) return "Shorten the title to 100 characters.";
    if (length(description) > 5000) return "Shorten the description to 5,000 characters.";
    return {};
  }
};

// Where Accounts::prepare_live stands.
enum class LiveSetup : std::uint8_t { Idle, Preparing, Ready, Failed };

// Where to send a stream. The key is a secret, so it is not part of a snapshot.
struct StreamIngest {
  std::string endpoint;  // rtmps://
  std::string key;
};

struct AccountState {
  SignInState sign_in = SignInState::SignedOut;
  std::string client_id;          // the registered application, as configured
  bool has_client_secret = false;  // YouTube needs one; never reported back
  std::string user_code;           // while WaitingForUser
  std::string verification_url;    // while WaitingForUser; always https
  std::string user_name;           // while SignedIn
  std::string error;               // why signing in last failed
  // Stream information, as the platform last reported it.
  std::string title;
  std::string category;  // Twitch only
  bool info_busy = false;
  std::string info_note;  // the outcome of the last read or change
  bool info_failed = false;
  ChatLink chat = ChatLink::Off;
  std::string chat_note;  // why there is no chat yet, or why it stopped
  // YouTube only.
  YouTubeBroadcast next_broadcast;  // independent of the current or scheduled event
  LiveSetup live = LiveSetup::Idle;
  std::string live_note;  // why preparing failed

  bool operator==(const AccountState&) const = default;
};

// A chat line. Author and text come from strangers: they are valid UTF-8,
// bounded, and without control characters.
struct ChatMessage {
  std::uint64_t sequence = 0;  // unique and increasing
  Platform platform = Platform::Twitch;
  std::string author;
  std::string text;
  bool highlighted = false;  // the channel's owner or a moderator
  std::string id;            // the platform's, to honor deletions
  std::string author_login;

  bool operator==(const ChatMessage&) const = default;
};

inline constexpr std::size_t kChatHistory = 200;

struct AccountsSnapshot {
  std::array<AccountState, 2> accounts;  // indexed by platform_index()
  std::vector<ChatMessage> chat;         // oldest first, at most kChatHistory
  std::uint64_t revision = 0;

  const AccountState& account(Platform p) const { return accounts[platform_index(p)]; }
};

// Every method is thread safe and returns without waiting for the network;
// outcomes appear in later snapshots.
class Accounts {
 public:
  virtual ~Accounts() = default;
  virtual AccountsSnapshot snapshot() const = 0;
  virtual std::uint64_t revision() const = 0;
  // Called from any thread after the snapshot changes. Empty to stop.
  virtual void set_wake(std::function<void()> wake) = 0;

  // Restores earlier sign-ins from the secret store.
  virtual void restore() = 0;
  // The user's own registered application. An empty secret keeps the saved one.
  virtual void configure(Platform platform, std::string client_id, std::string client_secret) = 0;
  virtual void sign_in(Platform platform) = 0;
  virtual void cancel_sign_in(Platform platform) = 0;
  virtual void sign_out(Platform platform) = 0;
  virtual void refresh_info(Platform platform) = 0;
  // `category` is a Twitch category name; empty leaves it unchanged.
  virtual void set_stream_info(Platform platform, std::string title, std::string category) = 0;
  virtual void set_chat(Platform platform, bool on) = 0;

  // YouTube only. Kept between runs.
  virtual void set_visibility(Visibility visibility) = 0;
  // Without details, get the reusable YouTube stream only. With details,
  // also prepare a broadcast that starts when video arrives and
  // ends when it stops, and turns the chat on. The outcome shows in
  // AccountState::live; ingest() has a value once it is Ready.
  virtual void prepare_live(std::optional<YouTubeBroadcast> broadcast) = 0;
  virtual std::optional<StreamIngest> ingest() const = 0;
};

// Where tokens and client secrets are kept. Calls may block (a keyring can ask
// to be unlocked) and are made from the account threads.
class SecretStore {
 public:
  virtual ~SecretStore() = default;
  virtual std::optional<std::string> load(const std::string& name) = 0;
  virtual bool store(const std::string& name, const std::string& label,
                     const std::string& value) = 0;
  virtual void erase(const std::string& name) = 0;
  // Makes a call in progress or to come return quickly, for a quick exit.
  virtual void cancel() {}
};

}  // namespace obsunix
