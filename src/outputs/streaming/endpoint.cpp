#include <arpa/inet.h>

#include <algorithm>
#include <cctype>
#include <charconv>

#include "obsunix/streaming/rtmp_streaming.hpp"

namespace obsunix::streaming {
namespace {

bool is_control_or_space(unsigned char c) { return c <= 0x20 || c == 0x7f; }

std::string percent_encode(std::string_view s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 15]);
    }
  }
  return out;
}

bool valid_host_char(unsigned char c) {
  return std::isalnum(c) || c == '-' || c == '.' || c == '_';
}

}  // namespace

std::expected<Destination, std::string> parse_endpoint(std::string_view endpoint) {
  using Error = std::unexpected<std::string>;
  if (endpoint.empty()) return Error("Enter the stream destination");
  if (std::any_of(endpoint.begin(), endpoint.end(),
                  [](unsigned char c) { return is_control_or_space(c); })) {
    return Error("The destination must not contain spaces or control characters");
  }

  Destination d;
  std::string_view rest = endpoint;
  const auto starts = [&](std::string_view p) {
    return rest.size() >= p.size() &&
           std::equal(p.begin(), p.end(), rest.begin(), [](char a, char b) {
             return a == std::tolower(static_cast<unsigned char>(b));
           });
  };
  if (starts("rtmps://")) {
    d.secure = true;
    rest.remove_prefix(8);
  } else if (starts("rtmp://")) {
    rest.remove_prefix(7);
  } else {
    return Error("The destination must start with rtmp:// or rtmps://");
  }

  if (rest.find('#') != std::string_view::npos || rest.find('?') != std::string_view::npos) {
    return Error("The destination must not contain a query or a fragment; the key goes in its own field");
  }
  const auto slash = rest.find('/');
  std::string_view authority = rest.substr(0, slash);
  std::string_view path = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
  if (authority.find('@') != std::string_view::npos) {
    return Error("The destination must not contain a user name or password");
  }

  std::string_view port_text;
  if (!authority.empty() && authority.front() == '[') {
    const auto close = authority.find(']');
    if (close == std::string_view::npos) return Error("The destination has an invalid host");
    d.host = std::string(authority.substr(1, close - 1));
    in6_addr ip{};
    if (inet_pton(AF_INET6, d.host.c_str(), &ip) != 1) {
      return Error("The destination has an invalid host");
    }
    auto after = authority.substr(close + 1);
    if (!after.empty()) {
      if (after.front() != ':') return Error("The destination has an invalid host");
      port_text = after.substr(1);
    }
  } else {
    const auto colon = authority.rfind(':');
    std::string_view host = authority.substr(0, colon);
    if (colon != std::string_view::npos) port_text = authority.substr(colon + 1);
    if (host.empty() || !std::all_of(host.begin(), host.end(),
                                     [](unsigned char c) { return valid_host_char(c); }) ||
        host.front() == '.' || host.front() == '-') {
      return Error("The destination has an invalid host");
    }
    d.host = std::string(host);
  }

  d.port = d.secure ? 443 : 1935;
  if (!authority.empty() && authority.back() == ':') return Error("The destination has an invalid port");
  if (!port_text.empty()) {
    unsigned value = 0;
    const auto [end, ec] = std::from_chars(port_text.data(), port_text.data() + port_text.size(), value);
    if (ec != std::errc{} || end != port_text.data() + port_text.size() ||
        value == 0 || value > 65535) {
      return Error("The destination has an invalid port");
    }
    d.port = static_cast<std::uint16_t>(value);
  }

  while (!path.empty() && path.back() == '/') path.remove_suffix(1);
  if (path.empty()) return Error("The destination needs an application path, for example rtmp://host/live");
  if (path.find("//") != std::string_view::npos) return Error("The destination has an empty path segment");
  d.application = std::string(path);
  return d;
}

std::optional<std::string> check_key(std::string_view key) {
  if (key.empty()) return std::string("Enter the stream key");
  if (key.size() > 1024) return std::string("The stream key is too long");
  if (std::any_of(key.begin(), key.end(), [](unsigned char c) { return is_control_or_space(c); })) {
    return std::string("The stream key must not contain spaces or control characters");
  }
  return std::nullopt;
}

std::string redact(std::string text, std::string_view secret) {
  if (secret.empty()) return text;
  for (const std::string& needle : {std::string(secret), percent_encode(secret)}) {
    if (needle.empty()) continue;
    for (std::size_t at = 0; (at = text.find(needle, at)) != std::string::npos;) {
      text.replace(at, needle.size(), "[redacted]");
      at += 10;
    }
  }
  return text;
}

}  // namespace obsunix::streaming
