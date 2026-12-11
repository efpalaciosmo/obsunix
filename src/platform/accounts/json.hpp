#pragma once

// Reading and writing the small JSON bodies of the platform APIs, with json-glib
// kept to one file. A missing or mistyped member reads as empty.

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace obsunix::accounts {

class Json {
 public:
  Json() = default;  // empty
  static Json parse(const std::string& text);

  Json at(const char* member) const;
  std::vector<Json> items() const;  // of an array
  std::string string() const;
  std::int64_t number() const;
  bool boolean() const;
  explicit operator bool() const { return node_ != nullptr; }

  std::string text(const char* member) const { return at(member).string(); }

 private:
  Json(std::shared_ptr<void> document, void* node) : document_(std::move(document)), node_(node) {}
  std::shared_ptr<void> document_;  // keeps the parsed tree alive
  void* node_ = nullptr;
};

// `text` as a quoted JSON string.
std::string json_string(const std::string& text);

}  // namespace obsunix::accounts
