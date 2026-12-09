#include "text.hpp"

namespace obsunix::ui {

float FixedMetrics::width(std::string_view utf8, float px, bool) const {
  return static_cast<float>(utf8_length(utf8)) * px * 0.6f;
}

char32_t utf8_decode(std::string_view s, std::size_t& i) {
  const auto byte = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
  const unsigned char c = byte(i);
  int extra = 0;
  char32_t cp = 0;
  if (c < 0x80) {
    ++i;
    return c;
  } else if ((c & 0xE0) == 0xC0) {
    extra = 1;
    cp = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    extra = 2;
    cp = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    extra = 3;
    cp = c & 0x07;
  } else {
    ++i;
    return 0xFFFD;
  }
  if (i + static_cast<std::size_t>(extra) >= s.size()) {
    i = s.size();
    return 0xFFFD;
  }
  for (int k = 1; k <= extra; ++k) {
    const unsigned char cc = byte(i + static_cast<std::size_t>(k));
    if ((cc & 0xC0) != 0x80) {
      ++i;
      return 0xFFFD;
    }
    cp = (cp << 6) | (cc & 0x3F);
  }
  i += static_cast<std::size_t>(extra) + 1;
  return cp;
}

void utf8_append(std::string& out, char32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

std::size_t utf8_prev(std::string_view s, std::size_t i) {
  if (i == 0) return 0;
  --i;
  while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
  return i;
}

std::size_t utf8_next(std::string_view s, std::size_t i) {
  if (i >= s.size()) return s.size();
  utf8_decode(s, i);
  return i;
}

std::size_t utf8_length(std::string_view s) {
  std::size_t n = 0;
  for (std::size_t i = 0; i < s.size(); ++n) utf8_decode(s, i);
  return n;
}

std::string ellipsize(const WidthFn& width, std::string_view s, float max_width) {
  if (width(s) <= max_width) return std::string(s);
  const std::string ellipsis = "\xE2\x80\xA6";
  if (width(ellipsis) > max_width) return {};
  std::string out(s);
  while (!out.empty()) {
    out.erase(utf8_prev(out, out.size()));
    // Trailing spaces before the ellipsis look untidy.
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (width(out + ellipsis) <= max_width) return out + ellipsis;
  }
  return ellipsis;
}

std::vector<std::string> wrap(const WidthFn& width, std::string_view s, float max_width,
                              std::size_t max_lines) {
  std::vector<std::string> lines;
  if (max_lines == 0) return lines;

  std::string line;
  const auto push_word = [&](std::string word) {
    const std::string joined = line.empty() ? word : line + " " + word;
    if (width(joined) <= max_width) {
      line = joined;
      return;
    }
    if (!line.empty()) {
      lines.push_back(std::move(line));
      line.clear();
    }
    // A single word wider than a line is split on code point boundaries.
    while (width(word) > max_width && utf8_length(word) > 1) {
      std::size_t cut = utf8_next(word, 0);
      while (cut < word.size()) {
        const std::size_t next = utf8_next(word, cut);
        if (width(std::string_view(word).substr(0, next)) > max_width) break;
        cut = next;
      }
      lines.push_back(word.substr(0, cut));
      word.erase(0, cut);
    }
    line = std::move(word);
  };

  std::size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && s[i] == ' ') ++i;
    std::size_t j = i;
    while (j < s.size() && s[j] != ' ') ++j;
    if (j > i) push_word(std::string(s.substr(i, j - i)));
    i = j;
  }
  if (!line.empty() || lines.empty()) lines.push_back(std::move(line));

  if (lines.size() > max_lines) {
    std::string rest;
    for (std::size_t k = max_lines - 1; k < lines.size(); ++k) {
      if (!rest.empty()) rest += ' ';
      rest += lines[k];
    }
    lines.resize(max_lines);
    lines.back() = ellipsize(width, rest, max_width);
  }
  return lines;
}

}  // namespace obsunix::ui
