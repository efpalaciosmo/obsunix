// Video settings, the recording folder and the destinations survive reopening
// the application; stream keys only ever reach the key store.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#include "composition.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "settings_store.hpp"

using namespace obsunix;
using namespace obsunix::app;
using obsunix::testing::HeadlessClient;

namespace {

struct Folder {
  Folder() {
    auto name = (std::filesystem::temp_directory_path() / "obsunix-settings-XXXXXX").string();
    if (const auto* created = ::mkdtemp(name.data())) path = created;
  }
  ~Folder() {
    std::error_code error;
    if (!path.empty()) std::filesystem::remove_all(path, error);
  }
  std::filesystem::path path;
};

class MemoryKeys final : public KeyStore {
 public:
  std::optional<std::string> load(std::uint64_t id) override {
    std::lock_guard lock(mutex);
    const auto it = keys.find(id);
    if (it == keys.end()) return std::nullopt;
    return it->second;
  }
  bool store(std::uint64_t id, const std::string&, const std::string& key) override {
    std::lock_guard lock(mutex);
    keys[id] = key;
    return true;
  }
  void erase(std::uint64_t id) override {
    std::lock_guard lock(mutex);
    keys.erase(id);
  }
  std::mutex mutex;
  std::map<std::uint64_t, std::string> keys;
};

std::unique_ptr<Composition> open_app(const std::filesystem::path& file,
                                      std::shared_ptr<KeyStore> keys,
                                      const std::filesystem::path& videos = {}) {
  CompositionOptions options;
  options.desktop_backends = false;
  options.settings_file = file;
  options.keys = std::move(keys);
  options.recording_folder = videos;
  return Composition::create(std::move(options));
}

// Keys come back from the store's thread.
bool wait_for_keys(Core& core) {
  for (int i = 0; i < 200; ++i) {
    core.pump();
    bool all = true;
    for (const auto& d : core.snapshot().destinations) all = all && d.destination.key_set;
    if (all) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

std::string contents(const std::filesystem::path& file) {
  std::ifstream in(file);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

}  // namespace

OBSUNIX_TEST(settings_and_destinations_are_still_there_after_reopening) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  const auto file = folder.path / "config" / "settings.conf";
  const auto keys = std::make_shared<MemoryKeys>();
  const VideoSettings video{Resolution::P1080, 60, 6000};
  {
    auto app = open_app(file, keys, "/videos");
    CHECK_EQ(app->core().snapshot().recording.location, std::filesystem::path("/videos"));
    HeadlessClient client(app->core());
    client.issue(SetVideoSettings{video});
    client.issue(SetMicGain{1.35f});
    client.issue(SetMicMuted{true});
    client.issue(SetMicNoiseSuppression{true});
    client.issue(SetSystemGain{0.5f});
    client.issue(SetRecordingLocation{"/elsewhere"});
    client.issue(AddDestination{"YouTube", "rtmps://a.example/live", "secret-one",
                                CanvasId::Horizontal});
    client.issue(AddDestination{"Shorts", "rtmp://b.example/app", "secret-two",
                                CanvasId::Vertical});
    client.issue(SetDestinationEnabled{client.state().destinations[1].id, false});
  }
  CHECK_EQ(keys->keys.size(), 2u);
  CHECK(contents(file).find("secret-") == std::string::npos);
  const auto permissions = std::filesystem::status(file).permissions();
  CHECK((permissions & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) ==
        std::filesystem::perms::none);

  auto app = open_app(file, keys, "/videos");
  Core& core = app->core();
  REQUIRE(wait_for_keys(core));
  const auto state = core.snapshot();
  CHECK_EQ(state.video, video);
  CHECK_EQ(state.scene.mic, (MicSettings{1.35f, true, true}));
  CHECK_EQ(state.scene.system_audio, (MicSettings{0.5f, false}));
  CHECK(state.source(SourceSlot::Microphone).status == SourceStatus::Disabled);
  CHECK_EQ(state.recording.location, std::filesystem::path("/elsewhere"));
  REQUIRE_EQ(state.destinations.size(), 2u);
  CHECK_EQ(state.destinations[0].name, "YouTube");
  CHECK(state.destinations[0].enabled);
  CHECK_EQ(state.destinations[1].canvas, CanvasId::Vertical);
  CHECK(!state.destinations[1].enabled);
  CHECK_EQ(core.stream_key(state.destinations[0].id), "secret-one");
  CHECK_EQ(core.stream_key(state.destinations[1].id), "secret-two");
}

OBSUNIX_TEST(removing_a_destination_forgets_its_key) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  const auto file = folder.path / "settings.conf";
  const auto keys = std::make_shared<MemoryKeys>();
  {
    auto app = open_app(file, keys);
    HeadlessClient client(app->core());
    client.issue(AddDestination{"Gone", "rtmp://a.example/app", "secret-one",
                                CanvasId::Horizontal});
    client.issue(RemoveDestination{client.state().destinations[0].id});
  }
  CHECK(keys->keys.empty());
  auto app = open_app(file, keys);
  CHECK(app->core().snapshot().destinations.empty());
}

OBSUNIX_TEST(a_new_destination_without_a_key_never_inherits_an_old_one) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  const auto file = folder.path / "settings.conf";
  const auto keys = std::make_shared<MemoryKeys>();
  keys->keys[1] = "left-over-from-a-deleted-settings-file";
  {
    auto app = open_app(file, keys);
    HeadlessClient client(app->core());
    client.issue(AddDestination{"New", "rtmp://c.example/app", "", CanvasId::Horizontal});
  }
  CHECK(keys->keys.empty());
}

OBSUNIX_TEST(without_a_key_store_destinations_are_kept_without_keys) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  const auto file = folder.path / "settings.conf";
  {
    auto app = open_app(file, nullptr);
    HeadlessClient client(app->core());
    client.issue(AddDestination{"Main", "rtmp://a.example/app", "secret-one",
                                CanvasId::Horizontal});
  }
  CHECK(contents(file).find("secret-one") == std::string::npos);
  auto app = open_app(file, nullptr);
  const auto state = app->core().snapshot();
  REQUIRE_EQ(state.destinations.size(), 1u);
  CHECK(!state.destinations[0].destination.key_set);
}
