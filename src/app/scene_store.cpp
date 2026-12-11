#include "scene_store.hpp"

#include <charconv>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

namespace obsunix::app {
namespace {

constexpr std::string_view kHeader = "obsunix-scenes 1";

// Numbers go through to_chars/from_chars so the user's locale cannot change them.
std::string number(float value) {
  char buffer[32];
  const auto end = std::to_chars(buffer, buffer + sizeof buffer, value).ptr;
  return std::string(buffer, end);
}

template <class T>
bool read_number(std::istream& in, T& value) {
  std::string word;
  if (!(in >> word)) return false;
  const auto* end = word.data() + word.size();
  const auto result = std::from_chars(word.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end;
}

std::string one_line(std::string name) {
  for (char& c : name) {
    if (static_cast<unsigned char>(c) < 0x20) c = ' ';
  }
  return name;
}

std::optional<CanvasId> canvas_from(std::string_view word) {
  for (auto canvas : kAllCanvases) {
    if (word == to_string(canvas)) return canvas;
  }
  return std::nullopt;
}

std::optional<SourceSlot> video_slot_from(std::string_view word) {
  for (auto slot : {SourceSlot::Screen, SourceSlot::Camera}) {
    if (word == to_string(slot)) return slot;
  }
  return std::nullopt;
}

std::optional<Layout> layout_from(std::string_view word) {
  for (auto layout : {Layout::ScreenOnly, Layout::CameraOnly, Layout::ScreenWithCameraOverlay}) {
    if (word == to_string(layout)) return layout;
  }
  return std::nullopt;
}

}  // namespace

std::filesystem::path default_scene_file() {
  if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && *config == '/') {
    return std::filesystem::path(config) / "obsunix" / "scenes.conf";
  }
  if (const char* home = std::getenv("HOME"); home && *home == '/') {
    return std::filesystem::path(home) / ".config" / "obsunix" / "scenes.conf";
  }
  return {};
}

SavedScenes load_scenes(const std::filesystem::path& file) {
  SavedScenes out;
  std::ifstream in(file);
  if (!in) return out;

  bool damaged = false;
  std::string line;
  if (!std::getline(in, line) || line != kHeader) {
    damaged = true;
  } else {
    std::optional<Scene> scene;
    std::array<std::size_t, 2> layers{};
    const auto finish = [&] {
      if (!scene) return;
      bool complete = layers[0] == 2 && layers[1] == 2;
      for (const auto& canvas : scene->canvases) {
        complete = complete && canvas.layers[0].slot != canvas.layers[1].slot;
      }
      if (complete) {
        out.scenes.push_back(std::move(*scene));
      } else {
        damaged = true;
      }
      scene.reset();
    };

    while (std::getline(in, line)) {
      if (line.empty()) continue;
      std::istringstream words(line);
      std::string kind;
      words >> kind;
      if (kind == "active") {
        if (!read_number(words, out.active.value)) damaged = true;
      } else if (kind == "scene") {
        finish();
        Scene next;
        std::string layout;
        const bool ok = read_number(words, next.id.value) && static_cast<bool>(words >> layout) &&
                        layout_from(layout).has_value() && words.get() == ' ' &&
                        std::getline(words, next.name) && !next.name.empty();
        if (!ok) {
          damaged = true;
          continue;
        }
        next.layout = *layout_from(layout);
        scene = std::move(next);
        layers = {};
      } else if (kind == "overlay" && scene) {
        Overlay overlay;
        std::string kind_word;
        int color = 0, backdrop = 0;
        bool ok = read_number(words, overlay.id.value) && static_cast<bool>(words >> kind_word) &&
                  (kind_word == "text" || kind_word == "image") && read_number(words, color) &&
                  color >= 0 && color < static_cast<int>(kTextColors.size()) &&
                  read_number(words, backdrop);
        for (auto& box : overlay.canvases) {
          int visible = 0;
          ok = ok && read_number(words, visible) && read_number(words, box.rect.x) &&
               read_number(words, box.rect.y) && read_number(words, box.rect.width) &&
               read_number(words, box.rect.height) && is_valid(box.rect);
          box.visible = visible != 0;
        }
        ok = ok && words.get() == ' ' && std::getline(words, overlay.content) &&
             !overlay.content.empty();
        if (!ok) {
          damaged = true;
          continue;
        }
        overlay.kind = kind_word == "text" ? OverlayKind::Text : OverlayKind::Image;
        overlay.color = static_cast<TextColor>(color);
        overlay.backdrop = backdrop != 0;
        scene->overlays.push_back(std::move(overlay));
      } else if (kind == "layer" && scene) {
        std::string canvas_word, slot_word;
        int visible = 0;
        words >> canvas_word >> slot_word;
        const auto canvas = canvas_from(canvas_word);
        const auto slot = video_slot_from(slot_word);
        Layer layer;
        const bool ok = canvas && slot && read_number(words, visible) &&
                        read_number(words, layer.rect.x) && read_number(words, layer.rect.y) &&
                        read_number(words, layer.rect.width) &&
                        read_number(words, layer.rect.height) && is_valid(layer.rect) &&
                        layers[canvas_index(*canvas)] < 2;
        if (!ok) {
          damaged = true;
          scene.reset();
          continue;
        }
        layer.slot = *slot;
        layer.visible = visible != 0;
        scene->canvas(*canvas).layers[layers[canvas_index(*canvas)]++] = layer;
      } else {
        damaged = true;
      }
    }
    finish();
  }

  if (damaged) {
    auto backup = file;
    backup += ".bak";
    std::error_code error;
    std::filesystem::copy_file(file, backup, std::filesystem::copy_options::overwrite_existing,
                               error);
  }
  return out;
}

bool save_scenes(const std::filesystem::path& file, const SceneState& state) {
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  auto temporary = file;
  temporary += ".tmp";
  {
    std::ofstream out(temporary, std::ios::trunc);
    out << kHeader << '\n' << "active " << std::to_string(state.active.value) << '\n';
    for (const auto& scene : state.scenes) {
      out << "scene " << std::to_string(scene.id.value) << ' ' << to_string(scene.layout) << ' '
          << one_line(scene.name) << '\n';
      for (auto canvas : kAllCanvases) {
        for (const auto& l : scene.canvas(canvas).layers) {
          out << "layer " << to_string(canvas) << ' ' << to_string(l.slot) << ' '
              << (l.visible ? '1' : '0') << ' ' << number(l.rect.x) << ' ' << number(l.rect.y)
              << ' ' << number(l.rect.width) << ' ' << number(l.rect.height) << '\n';
        }
      }
      for (const auto& o : scene.overlays) {
        out << "overlay " << std::to_string(o.id.value) << ' '
            << (o.kind == OverlayKind::Text ? "text" : "image") << ' '
            << std::to_string(static_cast<int>(o.color)) << ' ' << (o.backdrop ? '1' : '0');
        for (const auto& box : o.canvases) {
          out << ' ' << (box.visible ? '1' : '0') << ' ' << number(box.rect.x) << ' '
              << number(box.rect.y) << ' ' << number(box.rect.width) << ' '
              << number(box.rect.height);
        }
        out << ' ' << one_line(o.content) << '\n';
      }
    }
    out.flush();
    if (!out) return false;
  }
  std::filesystem::rename(temporary, file, error);
  return !error;
}

void SceneStore::on_snapshot(const Snapshot& snapshot) {
  // What is already there is what was loaded (or the default): nothing to write.
  scenes_ = snapshot.scene.scenes;
  active_ = snapshot.scene.active;
}

void SceneStore::on_update(const Update& update) {
  const auto* changed = std::get_if<SceneChanged>(&update.event);
  if (!changed) return;
  const SceneState& state = changed->state;
  if (state.scenes == scenes_ && state.active == active_) return;  // microphone only
  if (!save_scenes(file_, state)) return;  // retried with the next change
  scenes_ = state.scenes;
  active_ = state.active;
}

}  // namespace obsunix::app
