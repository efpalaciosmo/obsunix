#pragma once

// The Accounts implementation for Twitch and YouTube. It talks to the network
// only through HttpClient and ChatStream, so tests drive it with fakes.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "obsunix/accounts.hpp"

namespace obsunix::accounts {

struct HttpRequest {
  std::string method = "GET";
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string content_type;  // of `body`
  std::string body;
};

struct HttpResponse {
  int status = 0;  // 0: the request never got an answer
  std::string body;
};

class HttpClient {
 public:
  virtual ~HttpClient() = default;
  // Blocks until answered, or until `stop`. Redirects are not followed.
  // Callable from several threads at once.
  virtual HttpResponse send(const HttpRequest& request, std::stop_token stop) = 0;
};

// A line-based connection (IRC).
class ChatStream {
 public:
  virtual ~ChatStream() = default;
  virtual bool connect(std::stop_token stop) = 0;
  // The next line without its CR LF; empty optional when the connection is gone
  // or `stop` was requested.
  virtual std::optional<std::string> read_line(std::stop_token stop) = 0;
  virtual bool write_line(const std::string& line, std::stop_token stop) = 0;
};

using ChatStreamFactory = std::function<std::unique_ptr<ChatStream>()>;

struct Dependencies {
  std::shared_ptr<HttpClient> http;
  ChatStreamFactory twitch_chat;
  std::shared_ptr<SecretStore> secrets;  // null: sign-ins last for this run only
  std::filesystem::path config_file;     // client ids; empty: not saved
  // How long one second of a platform's polling interval lasts. Tests shorten
  // it.
  std::chrono::milliseconds second{1000};
};

std::shared_ptr<Accounts> make_accounts(Dependencies dependencies);

// The network implementations: HTTPS through libsoup, and a line stream over a
// GIO socket (TLS unless `tls` is false, for loopback tests).
std::shared_ptr<HttpClient> make_http_client(std::string user_agent);
std::unique_ptr<ChatStream> make_socket_chat_stream(std::string host, std::uint16_t port,
                                                    bool tls = true);
ChatStreamFactory twitch_chat_factory();

// $XDG_CONFIG_HOME/obsunix/accounts.conf, or under $HOME/.config.
std::filesystem::path default_accounts_file();

}  // namespace obsunix::accounts
