#pragma once

// The parts of Twitch's IRC dialect the chat reader needs. Pure.

#include <optional>
#include <string>
#include <string_view>

namespace obsunix::accounts {

struct IrcLine {
  std::string tags;     // without the leading '@'
  std::string prefix;   // without the leading ':'
  std::string command;
  std::string target;   // first parameter
  std::string text;     // the trailing parameter

  // The value of a tag with IRCv3 escapes undone; empty if absent.
  std::string tag(std::string_view name) const;
  // The nickname in the prefix.
  std::string nick() const;
};

std::optional<IrcLine> parse_irc(std::string_view line);

// Text from a stranger made safe to show: invalid UTF-8 and control characters
// are dropped, and it is cut at `max_bytes` on a character boundary.
std::string clean_text(std::string_view text, std::size_t max_bytes);

}  // namespace obsunix::accounts
