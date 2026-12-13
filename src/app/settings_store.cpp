#include "settings_store.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string_view>
#include <system_error>

namespace obsunix::app {
namespace {

constexpr std::string_view kHeader = "obsunix-settings 1";

std::string one_field(std::string text) {
  for (char& c : text) {
    if (static_cast<unsigned char>(c) < 0x20) c = ' ';
  }
  return text;
}

std::vector<std::string_view> split(std::string_view line) {
  std::vector<std::string_view> out;
  for (std::size_t start = 0;;) {
    const auto tab = line.find('\t', start);
    out.push_back(line.substr(start, tab - start));
    if (tab == std::string_view::npos) return out;
    start = tab + 1;
  }
}

template <class T>
bool number(std::string_view word, T& value) {
  const auto* end = word.data() + word.size();
  const auto result = std::from_chars(word.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end;
}

}  // namespace

std::filesystem::path default_settings_file() {
  if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && config[0] == '/') {
    return std::filesystem::path(config) / "obsunix" / "settings.conf";
  }
  if (const char* home = std::getenv("HOME"); home && home[0] == '/') {
    return std::filesystem::path(home) / ".config" / "obsunix" / "settings.conf";
  }
  return {};
}

SavedSettings load_settings(const std::filesystem::path& file) {
  SavedSettings out;
  std::ifstream in(file);
  std::string line;
  if (!std::getline(in, line)) return out;
  if (line != kHeader) {  // keep what saving over it would lose
    std::error_code error;
    std::filesystem::copy_file(file, file.string() + ".bak",
                               std::filesystem::copy_options::overwrite_existing, error);
    return out;
  }
  while (std::getline(in, line)) {
    const auto f = split(line);
    if (f[0] == "video" && f.size() == 4) {
      VideoSettings v;
      const auto found = std::find_if(kResolutions.begin(), kResolutions.end(),
                                      [&](Resolution r) { return f[1] == to_string(r); });
      if (found == kResolutions.end() || !number(f[2], v.fps) || !number(f[3], v.bitrate_kbps)) {
        continue;
      }
      v.resolution = *found;
      out.video = v;
    } else if ((f[0] == "mic" || f[0] == "system-audio") && f.size() == 3) {
      float gain = 1.0f;
      if (!number(f[1], gain) || !(gain >= 0.0f && gain <= MicSettings::kMaxGain)) continue;
      auto& settings = f[0] == "mic" ? out.mic : out.system_audio;
      settings.gain = gain;
      settings.muted = f[2] == "muted";
    } else if (f[0] == "mic-denoise" && f.size() == 2) {
      out.mic.noise_suppression = f[1] == "on";
    } else if (f[0] == "recording" && f.size() == 2) {
      out.recording_folder = std::string(f[1]);
    } else if (f[0] == "destination" && f.size() == 6) {
      SavedDestination d;
      if (!number(f[1], d.key_id) || d.key_id == 0 || f[4].empty()) continue;
      d.canvas = f[2] == to_string(CanvasId::Vertical) ? CanvasId::Vertical : CanvasId::Horizontal;
      d.enabled = f[3] != "off";
      d.name = f[4];
      d.endpoint = f[5];
      out.destinations.push_back(std::move(d));
    }
  }
  return out;
}

bool save_settings(const std::filesystem::path& file, const SavedSettings& s) {
  namespace fs = std::filesystem;
  std::error_code error;
  fs::create_directories(file.parent_path(), error);
  auto temporary = file;
  temporary += ".tmp";
  {
    std::ofstream out(temporary, std::ios::trunc);
    fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write, error);
    if (error) return false;
    out << kHeader << '\n'
        << "video\t" << to_string(s.video.resolution) << '\t' << std::to_string(s.video.fps) << '\t'
        << std::to_string(s.video.bitrate_kbps) << '\n';
    const auto audio = [&out](const char* name, const MicSettings& settings) {
      std::array<char, 32> gain{};
      const auto end =
          std::to_chars(gain.data(), gain.data() + gain.size(), settings.gain).ptr;
      out << name << '\t' << std::string_view(gain.data(), end) << '\t'
          << (settings.muted ? "muted" : "on") << '\n';
    };
    audio("mic", s.mic);
    if (s.mic.noise_suppression) out << "mic-denoise\ton\n";
    audio("system-audio", s.system_audio);
    if (!s.recording_folder.empty()) {
      out << "recording\t" << one_field(s.recording_folder.string()) << '\n';
    }
    for (const auto& d : s.destinations) {
      out << "destination\t" << std::to_string(d.key_id) << '\t' << to_string(d.canvas) << '\t'
          << (d.enabled ? "on" : "off") << '\t' << one_field(d.name) << '\t'
          << one_field(d.endpoint) << '\n';
    }
    out.flush();
    if (!out) return false;
  }
  fs::rename(temporary, file, error);
  return !error;
}

SettingsStore::SettingsStore(Core& core, std::filesystem::path file, std::shared_ptr<KeyStore> keys)
    : core_(core), file_(std::move(file)), keys_(std::move(keys)),
      worker_([this](std::stop_token stop) { work(stop); }) {}

SettingsStore::~SettingsStore() {
  if (subscription_) core_.unsubscribe(subscription_);
  if (keys_) keys_->cancel_loads();
  worker_.request_stop();
}

void SettingsStore::restore(const std::filesystem::path& default_folder) {
  const SavedSettings saved = load_settings(file_);
  written_ = saved;
  for (const auto& d : saved.destinations) last_key_id_ = std::max(last_key_id_, d.key_id);

  if (saved.video != VideoSettings{}) core_.submit(SetVideoSettings{saved.video});
  if (saved.mic.gain != MicSettings{}.gain) core_.submit(SetMicGain{saved.mic.gain});
  if (saved.mic.muted) core_.submit(SetMicMuted{true});
  if (saved.mic.noise_suppression) core_.submit(SetMicNoiseSuppression{true});
  if (saved.system_audio.gain != MicSettings{}.gain) {
    core_.submit(SetSystemGain{saved.system_audio.gain});
  }
  if (saved.system_audio.muted) core_.submit(SetSystemMuted{true});
  const auto& folder = saved.recording_folder.empty() ? default_folder : saved.recording_folder;
  if (!folder.empty()) core_.submit(SetRecordingLocation{folder});
  const std::size_t before = core_.snapshot().destinations.size();
  for (const auto& d : saved.destinations) {
    core_.submit(AddDestination{d.name, d.endpoint, "", d.canvas});
  }
  core_.pump();
  const auto added = core_.snapshot().destinations;
  for (std::size_t i = 0; i < saved.destinations.size() && before + i < added.size(); ++i) {
    const DestinationId id = added[before + i].id;
    tracked_[id.value] = {saved.destinations[i].key_id, {}};
    if (!saved.destinations[i].enabled) core_.submit(SetDestinationEnabled{id, false});
  }
  core_.pump();
  subscription_ = core_.subscribe(*this);

  if (!keys_) return;
  for (const auto& [destination, tracked] : tracked_) {
    enqueue({true, [this, id = DestinationId{destination}, key_id = tracked.key_id] {
               if (auto key = keys_->load(key_id)) core_.submit(RestoreStreamKey{id, *key});
             }});
  }
}

void SettingsStore::on_snapshot(const Snapshot& snapshot) {
  current_.video = snapshot.video;
  current_.mic = snapshot.scene.mic;
  current_.system_audio = snapshot.scene.system_audio;
  current_.recording_folder = snapshot.recording.location;
  sync_destinations(snapshot.destinations);
  write();
}

void SettingsStore::on_update(const Update& update) {
  if (const auto* video = std::get_if<VideoChanged>(&update.event)) {
    current_.video = video->settings;
  } else if (const auto* scene = std::get_if<SceneChanged>(&update.event)) {
    current_.mic = scene->state.mic;  // write() skips changes that are not saved here
    current_.system_audio = scene->state.system_audio;
  } else if (const auto* recording = std::get_if<RecordingChanged>(&update.event)) {
    current_.recording_folder = recording->state.location;
  } else if (const auto* destinations = std::get_if<DestinationsChanged>(&update.event)) {
    sync_destinations(destinations->destinations);
  } else {
    return;
  }
  write();
}

void SettingsStore::sync_destinations(const std::vector<DestinationState>& destinations) {
  current_.destinations.clear();
  std::map<std::uint64_t, Tracked> next;
  for (const auto& d : destinations) {
    const std::string key = core_.stream_key(d.id);
    const auto found = tracked_.find(d.id.value);
    const bool fresh = found == tracked_.end();
    Tracked t = fresh ? Tracked{++last_key_id_, {}} : found->second;
    // A new destination without a key also clears whatever an earlier one with
    // the same number may have left, so it can never receive that key.
    if (keys_ && (fresh || key != t.key)) {
      enqueue({false, [this, id = t.key_id, label = "OBSUnix: " + d.name, key] {
                 if (key.empty()) return keys_->erase(id);
                 if (!keys_->store(id, label, key)) {
                   std::cerr << "obsunix: a stream key could not be saved in the keyring\n";
                 }
               }});
    }
    t.key = key;
    next[d.id.value] = t;
    current_.destinations.push_back(
        {t.key_id, d.name, d.destination.endpoint, d.canvas, d.enabled});
  }
  if (keys_) {
    for (const auto& [destination, t] : tracked_) {
      if (!next.contains(destination)) {
        enqueue({false, [this, id = t.key_id] { keys_->erase(id); }});
      }
    }
  }
  tracked_ = std::move(next);
}

void SettingsStore::write() {
  if (current_ == written_) return;
  if (save_settings(file_, current_)) written_ = current_;  // else retried with the next change
}

void SettingsStore::enqueue(Job job) {
  {
    std::lock_guard lock(mutex_);
    jobs_.push_back(std::move(job));
  }
  wake_.notify_one();
}

void SettingsStore::work(std::stop_token stop) {
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, stop, [this] { return !jobs_.empty(); });
    if (jobs_.empty()) return;  // stopped, nothing left to write
    Job job = std::move(jobs_.front());
    jobs_.pop_front();
    if (job.load && stop.stop_requested()) continue;
    lock.unlock();
    job.run();
    lock.lock();
  }
}

}  // namespace obsunix::app
