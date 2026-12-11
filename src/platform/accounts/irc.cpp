#include "irc.hpp"

#include <cstdint>

namespace obsunix::accounts {

std::string IrcLine::tag(std::string_view name) const {
  std::string_view rest = tags;
  while (!rest.empty()) {
    const auto end = rest.find(';');
    const auto pair = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
    const auto equals = pair.find('=');
    if (equals == std::string_view::npos || pair.substr(0, equals) != name) continue;
    std::string out;
    const auto value = pair.substr(equals + 1);
    for (std::size_t i = 0; i < value.size(); ++i) {
      if (value[i] != '\\') {
        out += value[i];
        continue;
      }
      if (++i >= value.size()) break;
      switch (value[i]) {
        case 's': out += ' '; break;
        case ':': out += ';'; break;
        case 'r': out += '\r'; break;
        case 'n': out += '\n'; break;
        default: out += value[i]; break;
      }
    }
    return out;
  }
  return {};
}

std::string IrcLine::nick() const { return prefix.substr(0, prefix.find('!')); }

std::optional<IrcLine> parse_irc(std::string_view line) {
  IrcLine out;
  const auto word = [&line] {
    const auto end = line.find(' ');
    const auto first = line.substr(0, end);
    line = end == std::string_view::npos ? std::string_view{} : line.substr(end + 1);
    return first;
  };
  if (line.starts_with('@')) out.tags = word().substr(1);
  if (line.starts_with(':')) out.prefix = word().substr(1);
  out.command = word();
  if (out.command.empty()) return std::nullopt;
  if (!line.empty() && !line.starts_with(':')) out.target = word();
  // Middle parameters beyond the first are of no use here.
  if (const auto colon = line.find(':'); colon != std::string_view::npos) {
    out.text = line.substr(colon + 1);
  }
  return out;
}

std::string clean_text(std::string_view text, std::size_t max_bytes) {
  std::string out;
  std::size_t i = 0;
  while (i < text.size()) {
    const auto lead = static_cast<unsigned char>(text[i]);
    const std::size_t length = lead < 0x80             ? 1
                               : (lead >> 5) == 0x06 ? 2
                               : (lead >> 4) == 0x0e ? 3
                               : (lead >> 3) == 0x1e ? 4
                                                     : 0;
    if (length == 0 || i + length > text.size()) {
      ++i;
      continue;
    }
    std::uint32_t point = length == 1 ? lead : lead & (0x7fu >> length);
    bool valid = true;
    for (std::size_t k = 1; k < length; ++k) {
      const auto next = static_cast<unsigned char>(text[i + k]);
      valid = valid && (next & 0xc0) == 0x80;
      point = (point << 6) | (next & 0x3fu);
    }
    constexpr std::uint32_t kSmallest[5] = {0, 0, 0x80, 0x800, 0x10000};
    valid = valid && point >= kSmallest[length] && point <= 0x10ffff &&
            (point < 0xd800 || point > 0xdfff);
    if (!valid) {
      ++i;
      continue;
    }
    // C0 and C1 controls, and the bidirectional overrides that can disguise text.
    const bool hidden = point < 0x20 || (point >= 0x7f && point < 0xa0) ||
                        (point >= 0x202a && point <= 0x202e) ||
                        (point >= 0x2066 && point <= 0x2069);
    if (!hidden) {
      if (out.size() + length > max_bytes) break;
      out.append(text.substr(i, length));
    }
    i += length;
  }
  return out;
}

}  // namespace obsunix::accounts
