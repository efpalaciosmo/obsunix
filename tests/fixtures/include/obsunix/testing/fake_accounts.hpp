#pragma once

// Accounts a test or the demo writes by hand, recording what was asked.

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "obsunix/accounts.hpp"

namespace obsunix::testing {

class FakeAccounts final : public Accounts {
 public:
  AccountsSnapshot state;
  std::vector<std::string> calls;
  std::optional<StreamIngest> stream;

  AccountState& account(Platform p) { return state.accounts[platform_index(p)]; }
  // Makes the changes to `state` visible, like an answer from the platform.
  void publish() {
    ++state.revision;
    if (wake_) wake_();
  }

  AccountsSnapshot snapshot() const override { return state; }
  std::uint64_t revision() const override { return state.revision; }
  void set_wake(std::function<void()> wake) override { wake_ = std::move(wake); }
  void restore() override { calls.push_back("restore"); }
  void configure(Platform p, std::string id, std::string secret) override {
    note(p, "configure " + id + " " + secret);
  }
  void sign_in(Platform p) override { note(p, "sign_in"); }
  void cancel_sign_in(Platform p) override { note(p, "cancel_sign_in"); }
  void sign_out(Platform p) override { note(p, "sign_out"); }
  void refresh_info(Platform p) override { note(p, "refresh_info"); }
  void set_stream_info(Platform p, std::string title, std::string category) override {
    note(p, "set_stream_info " + title + "|" + category);
  }
  void set_chat(Platform p, bool on) override {
    note(p, on ? "chat on" : "chat off");
    account(p).chat = on ? ChatLink::Connecting : ChatLink::Off;
    publish();
  }
  void set_visibility(Visibility v) override {
    note(Platform::YouTube, std::string("visibility ") + visibility_name(v));
    account(Platform::YouTube).next_broadcast.visibility = v;
    publish();
  }
  void prepare_live(std::optional<YouTubeBroadcast> broadcast) override {
    if (broadcast) account(Platform::YouTube).next_broadcast = *broadcast;
    note(Platform::YouTube, broadcast ? "prepare live" : "prepare stream");
    account(Platform::YouTube).live = LiveSetup::Preparing;
    publish();
  }
  std::optional<StreamIngest> ingest() const override { return stream; }

 private:
  void note(Platform p, const std::string& what) {
    calls.push_back(std::string(platform_name(p)) + " " + what);
  }
  std::function<void()> wake_;
};

}  // namespace obsunix::testing
