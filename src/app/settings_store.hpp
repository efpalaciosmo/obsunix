#pragma once

// What the user should not have to set up again: video settings, the volume and
// mute of the microphone and the system audio, the recording folder and the streaming destinations. Chosen
// devices are not kept: nothing is opened without being asked. A small
// line-based file next to the saved scenes. Stream keys are never written to it; they go to a KeyStore.

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "obsunix/accounts.hpp"
#include "obsunix/core.hpp"
#include "obsunix/state.hpp"

namespace obsunix::app {

struct SavedDestination {
  std::uint64_t key_id = 0;  // names the destination's key in the KeyStore
  std::string name;
  std::string endpoint;
  CanvasId canvas = CanvasId::Horizontal;
  bool enabled = true;
  bool operator==(const SavedDestination&) const = default;
};

struct SavedSettings {
  VideoSettings video;
  MicSettings mic;
  MicSettings system_audio;
  std::filesystem::path recording_folder;
  std::vector<SavedDestination> destinations;
  bool operator==(const SavedSettings&) const = default;
};

// $XDG_CONFIG_HOME/obsunix/settings.conf, or under $HOME/.config. Empty when
// neither variable is set.
std::filesystem::path default_settings_file();

// A missing file yields the defaults; unreadable lines are skipped. A file with
// an unknown header is first copied to "<name>.bak".
SavedSettings load_settings(const std::filesystem::path& file);

// Atomic, and readable by the user only: a server URL can carry credentials.
bool save_settings(const std::filesystem::path& file, const SavedSettings& settings);

// Where stream keys are kept. Calls may block (a keyring can ask to be
// unlocked), so they run on the SettingsStore's own thread.
class KeyStore {
 public:
  virtual ~KeyStore() = default;
  virtual std::optional<std::string> load(std::uint64_t id) = 0;
  virtual bool store(std::uint64_t id, const std::string& label, const std::string& key) = 0;
  virtual void erase(std::uint64_t id) = 0;
  // Makes a load() in progress or to come return nothing, for a quick exit.
  virtual void cancel_loads() {}
};

// The desktop's secret service (in a Flatpak, a file encrypted with a secret
// from the Secret portal). Null when this build has no libsecret.
std::shared_ptr<KeyStore> make_secret_key_store();

// The same secret service for the platform accounts' tokens and client
// secrets. Null when this build has no libsecret.
std::shared_ptr<SecretStore> make_account_secret_store();

// Restores the saved settings into a core and then keeps the file and the keys
// up to date. Create, restore() and destroy it on the core thread, before the
// core. `keys` may be null: keys are then not kept.
class SettingsStore final : public StateObserver {
 public:
  SettingsStore(Core& core, std::filesystem::path file, std::shared_ptr<KeyStore> keys);
  // Stops following the core and finishes the pending key writes.
  ~SettingsStore() override;
  SettingsStore(const SettingsStore&) = delete;
  SettingsStore& operator=(const SettingsStore&) = delete;

  // Applies the file to the core (a new one, with no destinations), falling back
  // to `default_folder` for recordings. Keys arrive later, from the store.
  void restore(const std::filesystem::path& default_folder);

  void on_snapshot(const Snapshot& snapshot) override;
  void on_update(const Update& update) override;

 private:
  struct Tracked {
    std::uint64_t key_id = 0;
    std::string key;  // as last handed to the store
  };
  struct Job {
    bool load = false;
    std::function<void()> run;
  };

  void sync_destinations(const std::vector<DestinationState>& destinations);
  void write();
  void enqueue(Job job);
  void work(std::stop_token stop);

  Core& core_;
  std::filesystem::path file_;
  std::shared_ptr<KeyStore> keys_;
  SubscriptionId subscription_;
  SavedSettings current_;
  SavedSettings written_;
  std::map<std::uint64_t, Tracked> tracked_;  // by DestinationId
  std::uint64_t last_key_id_ = 0;

  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::deque<Job> jobs_;
  std::jthread worker_;  // last: stopped and joined first
};

}  // namespace obsunix::app
