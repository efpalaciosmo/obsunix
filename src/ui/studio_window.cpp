// Wayland client for the studio: xdg-shell toplevel, wl_egl_window + GLES2,
// keyboard through xkbcommon, pointer, clipboard paste, fractional scale.
//
// The loop never blocks on the compositor for drawing: swap interval is zero
// and frames are paced with wl_surface.frame, so an occluded or minimized
// window keeps pumping the core (outputs keep running) and simply stops
// painting.

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <wayland-egl.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <linux/input-event-codes.h>
#include <set>

#include "fractional-scale-v1-client-protocol.h"
#include "xdg-foreign-unstable-v2-client-protocol.h"
#include "frame.hpp"
#ifdef OBSUNIX_UI_HAVE_PORTALS
#include "appearance_portal.hpp"
#include "folder_portal.hpp"
#endif
#include "gl_renderer.hpp"
#include "raster.hpp"
#include "studio.hpp"
#include "viewporter-client-protocol.h"
#include "xdg-shell-client-protocol.h"

namespace obsunix::ui {
namespace {

// A request to end the process (Ctrl+C, logout, `kill`) closes the studio the
// way "Stop and close" does, so a recording is finalized. Each handler runs
// once: the same signal a second time ends the process at once.
volatile std::sig_atomic_t g_end_requested = 0;
volatile std::sig_atomic_t g_end_wake_fd = -1;

extern "C" void on_end_signal(int) {
  const int saved_errno = errno;
  g_end_requested = 1;
  const std::uint64_t one = 1;
  if (g_end_wake_fd >= 0 && write(g_end_wake_fd, &one, sizeof one) < 0) {
    // The loop also wakes on its own timer.
  }
  errno = saved_errno;
}

class EndSignals {
 public:
  explicit EndSignals(int wake_fd) {
    g_end_requested = 0;
    g_end_wake_fd = wake_fd;
    struct sigaction action {};
    action.sa_handler = on_end_signal;
    action.sa_flags = SA_RESTART | SA_RESETHAND;
    sigemptyset(&action.sa_mask);
    for (std::size_t i = 0; i < kSignals.size(); ++i) sigaction(kSignals[i], &action, &previous_[i]);
  }
  ~EndSignals() {
    for (std::size_t i = 0; i < kSignals.size(); ++i) sigaction(kSignals[i], &previous_[i], nullptr);
    g_end_wake_fd = -1;
  }
  EndSignals(const EndSignals&) = delete;
  EndSignals& operator=(const EndSignals&) = delete;

  // True once per request.
  static bool take() {
    if (!g_end_requested) return false;
    g_end_requested = 0;
    return true;
  }

 private:
  static constexpr std::array<int, 3> kSignals{SIGINT, SIGTERM, SIGHUP};
  std::array<struct sigaction, 3> previous_{};
};

using Clock_ = std::chrono::steady_clock;

void* load_gl(const char* name) { return reinterpret_cast<void*>(eglGetProcAddress(name)); }

class Window {
 public:
  Window(Core& core, const Clock& clock, PreviewMailbox& mailbox, const StudioConfig& config)
      : core_(core), clock_(clock), mailbox_(mailbox), config_(config) {}

  ~Window() { teardown(); }

  StudioExit run();

 private:
  // ---- setup / teardown ----
  bool connect(std::string& error);
  bool init_egl(std::string& error);
  void create_surface();
  void teardown();

  // ---- wayland callbacks (static trampolines below) ----
  void on_global(wl_registry*, uint32_t name, const char* interface, uint32_t version);
  void on_configure_surface(uint32_t serial);
  void on_configure_toplevel(int32_t w, int32_t h, wl_array* states);
  void on_seat_caps(uint32_t caps);
  void on_keymap(uint32_t format, int fd, uint32_t size);
  void on_key(uint32_t key, uint32_t state);
  void on_modifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group);
  void on_pointer_enter(uint32_t serial, double x, double y);
  void on_pointer_motion(double x, double y);
  void on_pointer_button(uint32_t button, uint32_t state);
  void on_surface_scale();

  // ---- behavior ----
  void apply_size();
  void set_cursor(const char* name);
  void update_cursor();
  void handle_key(uint32_t keycode, bool pressed, bool repeat);
  void paste();
  void draw();
  void loop();
  int poll_timeout_ms() const;

  // The host's holder, or one only the window's own dialogs read.
  ParentWindow& parent() { return config_.parent_window ? *config_.parent_window : own_parent_; }
  ParentWindow own_parent_;

  Core& core_;
  const Clock& clock_;
  PreviewMailbox& mailbox_;
  const StudioConfig& config_;

  // wayland
  wl_display* display_ = nullptr;
  wl_registry* registry_ = nullptr;
  wl_compositor* compositor_ = nullptr;
  uint32_t compositor_version_ = 0;
  xdg_wm_base* wm_base_ = nullptr;
  wl_seat* seat_ = nullptr;
  wl_keyboard* keyboard_ = nullptr;
  wl_pointer* pointer_ = nullptr;
  wl_shm* shm_ = nullptr;
  wl_data_device_manager* data_manager_ = nullptr;
  wl_data_device* data_device_ = nullptr;
  wl_data_offer* selection_ = nullptr;
  std::set<std::string> selection_types_;
  wp_viewporter* viewporter_ = nullptr;
  wp_fractional_scale_manager_v1* fractional_manager_ = nullptr;
  wl_surface* surface_ = nullptr;
  xdg_surface* xdg_surface_ = nullptr;
  xdg_toplevel* toplevel_ = nullptr;
  wp_viewport* viewport_ = nullptr;
  wp_fractional_scale_v1* fractional_ = nullptr;
  // Lets portal dialogs name this window as their parent.
  zxdg_exporter_v2* exporter_ = nullptr;
  zxdg_exported_v2* exported_ = nullptr;
  wl_egl_window* egl_window_ = nullptr;
  wl_callback* frame_cb_ = nullptr;
  std::vector<std::pair<wl_output*, int>> outputs_;
  std::set<wl_output*> entered_;

  // cursor
  wl_cursor_theme* cursor_theme_ = nullptr;
  wl_surface* cursor_surface_ = nullptr;
  std::string cursor_name_;
  uint32_t pointer_serial_ = 0;
  float last_x_ = 0;
  float last_y_ = 0;
  int cursor_scale_ = 1;

  // keyboard
  xkb_context* xkb_ = nullptr;
  xkb_keymap* keymap_ = nullptr;
  xkb_state* xkb_state_ = nullptr;
  int repeat_rate_ = 25;
  int repeat_delay_ms_ = 600;
  std::optional<uint32_t> repeat_key_;
  Clock_::time_point repeat_due_;

  // egl
  EGLDisplay egl_display_ = EGL_NO_DISPLAY;
  EGLContext egl_context_ = EGL_NO_CONTEXT;
  EGLSurface egl_surface_ = EGL_NO_SURFACE;
  EGLConfig egl_config_ = nullptr;

  // state
  std::unique_ptr<Font> font_;
  std::unique_ptr<GlRenderer> renderer_;
  std::unique_ptr<StudioController> ctl_;
  SubscriptionId subscription_;
  int wake_fd_ = -1;
#ifdef OBSUNIX_UI_HAVE_PORTALS
  std::optional<FolderPortal> folder_portal_;
  std::optional<FolderPortal> recovery_portal_;
  std::optional<FolderPortal> image_portal_;
#endif
  theme::Palette palette_ = theme::kDefault;
  Size logical_{0, 0};
  float scale_ = 1.0f;
  int integer_scale_ = 1;
  bool configured_ = false;
  bool fullscreen_requested_ = false;
  bool fullscreen_confirmed_ = false;
  Size windowed_size_{};
  bool pointer_down_ = false;
  bool tooltip_visible_ = false;
  std::optional<Clock_::time_point> tooltip_due_;
  bool frame_pending_ = false;
  bool needs_draw_ = true;
  bool done_ = false;
  // The newest picture of each canvas: horizontal, vertical.
  struct Picture {
    std::optional<VideoFrame> frame;
    bool fresh = false;  // not yet uploaded
  };
  std::array<Picture, 2> pictures_;
  Clock_::time_point next_tick_{};
  std::string failure_;

  friend struct Callbacks;
};

// ---------------------------------------------------------------------------
// Listener trampolines.

struct Callbacks {
  static Window* self(void* d) { return static_cast<Window*>(d); }

  static void registry_global(void* d, wl_registry* r, uint32_t name, const char* i, uint32_t v) {
    self(d)->on_global(r, name, i, v);
  }
  static void registry_remove(void*, wl_registry*, uint32_t) {}
  static constexpr wl_registry_listener registry{registry_global, registry_remove};

  static void wm_ping(void*, xdg_wm_base* b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
  static constexpr xdg_wm_base_listener wm_base{wm_ping};

  static void xs_configure(void* d, xdg_surface*, uint32_t serial) { self(d)->on_configure_surface(serial); }
  static constexpr xdg_surface_listener xdg_surf{xs_configure};

  static void tl_configure(void* d, xdg_toplevel*, int32_t w, int32_t h, wl_array* s) {
    self(d)->on_configure_toplevel(w, h, s);
  }
  static void tl_close(void* d, xdg_toplevel*) {
    auto* w = self(d);
    if (w->ctl_ && w->ctl_->request_close()) w->done_ = true;
    w->needs_draw_ = true;
  }
  static void tl_bounds(void*, xdg_toplevel*, int32_t, int32_t) {}
  static void tl_caps(void*, xdg_toplevel*, wl_array*) {}
  static constexpr xdg_toplevel_listener toplevel{tl_configure, tl_close, tl_bounds, tl_caps};

  static void seat_caps(void* d, wl_seat*, uint32_t caps) { self(d)->on_seat_caps(caps); }
  static void seat_name(void*, wl_seat*, const char*) {}
  static constexpr wl_seat_listener seat{seat_caps, seat_name};

  static void kb_keymap(void* d, wl_keyboard*, uint32_t f, int fd, uint32_t size) { self(d)->on_keymap(f, fd, size); }
  static void kb_enter(void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {}
  static void kb_leave(void* d, wl_keyboard*, uint32_t, wl_surface*) { self(d)->repeat_key_.reset(); }
  static void kb_key(void* d, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state) {
    self(d)->on_key(key, state);
  }
  static void kb_mods(void* d, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    self(d)->on_modifiers(dep, lat, lock, grp);
  }
  static void kb_repeat(void* d, wl_keyboard*, int32_t rate, int32_t delay) {
    self(d)->repeat_rate_ = rate;
    self(d)->repeat_delay_ms_ = delay;
  }
  static constexpr wl_keyboard_listener keyboard{kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat};

  static void ptr_enter(void* d, wl_pointer*, uint32_t serial, wl_surface*, wl_fixed_t x, wl_fixed_t y) {
    self(d)->on_pointer_enter(serial, wl_fixed_to_double(x), wl_fixed_to_double(y));
  }
  static void ptr_leave(void* d, wl_pointer*, uint32_t, wl_surface*) {
    if (self(d)->ctl_) self(d)->ctl_->pointer_leave();
  }
  static void ptr_motion(void* d, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    self(d)->on_pointer_motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
  }
  static void ptr_button(void* d, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t state) {
    self(d)->on_pointer_button(button, state);
  }
  static void ptr_axis(void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {}
  static void ptr_frame(void*, wl_pointer*) {}
  static void ptr_axis_source(void*, wl_pointer*, uint32_t) {}
  static void ptr_axis_stop(void*, wl_pointer*, uint32_t, uint32_t) {}
  static void ptr_axis_discrete(void*, wl_pointer*, uint32_t, int32_t) {}
  // Built field by field so newer libwayland versions with extra events still compile.
  static wl_pointer_listener make_pointer_listener() {
    wl_pointer_listener l{};
    l.enter = ptr_enter;
    l.leave = ptr_leave;
    l.motion = ptr_motion;
    l.button = ptr_button;
    l.axis = ptr_axis;
    l.frame = ptr_frame;
    l.axis_source = ptr_axis_source;
    l.axis_stop = ptr_axis_stop;
    l.axis_discrete = ptr_axis_discrete;
    return l;
  }
  static inline const wl_pointer_listener pointer = make_pointer_listener();

  static void surf_enter(void* d, wl_surface*, wl_output* o) {
    self(d)->entered_.insert(o);
    self(d)->on_surface_scale();
  }
  static void surf_leave(void* d, wl_surface*, wl_output* o) {
    self(d)->entered_.erase(o);
    self(d)->on_surface_scale();
  }
  static void surf_pref_scale(void* d, wl_surface*, int32_t factor) {
    self(d)->integer_scale_ = std::max(1, factor);
    self(d)->on_surface_scale();
  }
  static void surf_pref_transform(void*, wl_surface*, uint32_t) {}
  static constexpr wl_surface_listener surface{surf_enter, surf_leave, surf_pref_scale, surf_pref_transform};

  static void out_geometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*,
                           const char*, int32_t) {}
  static void out_mode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
  static void out_done(void*, wl_output*) {}
  static void out_scale(void* d, wl_output* o, int32_t factor) {
    for (auto& [out, scale] : self(d)->outputs_) {
      if (out == o) scale = std::max(1, factor);
    }
    self(d)->on_surface_scale();
  }
  static void out_name(void*, wl_output*, const char*) {}
  static void out_desc(void*, wl_output*, const char*) {}
  static constexpr wl_output_listener output{out_geometry, out_mode, out_done, out_scale, out_name, out_desc};

  static void frac_preferred(void* d, wp_fractional_scale_v1*, uint32_t scale120) {
    self(d)->scale_ = static_cast<float>(scale120) / 120.0f;
    self(d)->on_surface_scale();
  }
  static constexpr wp_fractional_scale_v1_listener fractional{frac_preferred};

  static void exported_handle(void* d, zxdg_exported_v2*, const char* handle) {
    self(d)->parent().set(std::string("wayland:") + handle);
  }
  static constexpr zxdg_exported_v2_listener exported{exported_handle};

  static void frame_done(void* d, wl_callback* cb, uint32_t) {
    wl_callback_destroy(cb);
    auto* w = self(d);
    w->frame_cb_ = nullptr;
    w->frame_pending_ = false;
  }
  static constexpr wl_callback_listener frame{frame_done};

  static void dd_data_offer(void* d, wl_data_device*, wl_data_offer* offer) {
    static constexpr wl_data_offer_listener offer_listener{
        [](void* dd, wl_data_offer*, const char* mime) { self(dd)->selection_types_.insert(mime); },
        [](void*, wl_data_offer*, uint32_t) {}, [](void*, wl_data_offer*, uint32_t) {}};
    self(d)->selection_types_.clear();
    wl_data_offer_add_listener(offer, &offer_listener, d);
  }
  static void dd_enter(void*, wl_data_device*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t, wl_data_offer*) {}
  static void dd_leave(void*, wl_data_device*) {}
  static void dd_motion(void*, wl_data_device*, uint32_t, wl_fixed_t, wl_fixed_t) {}
  static void dd_drop(void*, wl_data_device*) {}
  static void dd_selection(void* d, wl_data_device*, wl_data_offer* offer) {
    auto* w = self(d);
    if (w->selection_) wl_data_offer_destroy(w->selection_);
    w->selection_ = offer;
  }
  static constexpr wl_data_device_listener data_device{dd_data_offer, dd_enter, dd_leave, dd_motion, dd_drop,
                                                       dd_selection};
};

// ---------------------------------------------------------------------------

void Window::on_global(wl_registry* r, uint32_t name, const char* interface, uint32_t version) {
  const std::string i = interface;
  if (i == wl_compositor_interface.name) {
    compositor_version_ = std::min<uint32_t>(version, 6);
    compositor_ = static_cast<wl_compositor*>(wl_registry_bind(r, name, &wl_compositor_interface, compositor_version_));
  } else if (i == xdg_wm_base_interface.name) {
    wm_base_ = static_cast<xdg_wm_base*>(wl_registry_bind(r, name, &xdg_wm_base_interface, std::min<uint32_t>(version, 5)));
    xdg_wm_base_add_listener(wm_base_, &Callbacks::wm_base, this);
  } else if (i == wl_seat_interface.name && !seat_) {
    seat_ = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, std::min<uint32_t>(version, 7)));
    wl_seat_add_listener(seat_, &Callbacks::seat, this);
  } else if (i == wl_shm_interface.name) {
    shm_ = static_cast<wl_shm*>(wl_registry_bind(r, name, &wl_shm_interface, 1));
  } else if (i == wl_data_device_manager_interface.name) {
    data_manager_ = static_cast<wl_data_device_manager*>(
        wl_registry_bind(r, name, &wl_data_device_manager_interface, std::min<uint32_t>(version, 3)));
  } else if (i == wp_viewporter_interface.name) {
    viewporter_ = static_cast<wp_viewporter*>(wl_registry_bind(r, name, &wp_viewporter_interface, 1));
  } else if (i == wp_fractional_scale_manager_v1_interface.name) {
    fractional_manager_ = static_cast<wp_fractional_scale_manager_v1*>(
        wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1));
  } else if (i == zxdg_exporter_v2_interface.name) {
    exporter_ = static_cast<zxdg_exporter_v2*>(wl_registry_bind(r, name, &zxdg_exporter_v2_interface, 1));
  } else if (i == wl_output_interface.name) {
    auto* out = static_cast<wl_output*>(wl_registry_bind(r, name, &wl_output_interface, std::min<uint32_t>(version, 4)));
    outputs_.emplace_back(out, 1);
    wl_output_add_listener(out, &Callbacks::output, this);
  }
}

bool Window::connect(std::string& error) {
  display_ = wl_display_connect(nullptr);
  if (!display_) {
    error = "Cannot connect to a Wayland compositor (is WAYLAND_DISPLAY set?)";
    return false;
  }
  registry_ = wl_display_get_registry(display_);
  wl_registry_add_listener(registry_, &Callbacks::registry, this);
  wl_display_roundtrip(display_);
  wl_display_roundtrip(display_);  // output and seat events
  if (!compositor_ || !wm_base_) {
    error = "The compositor does not offer wl_compositor and xdg_wm_base";
    return false;
  }
  return true;
}

bool Window::init_egl(std::string& error) {
  const auto get_platform_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
      eglGetProcAddress("eglGetPlatformDisplayEXT"));
  egl_display_ = get_platform_display ? get_platform_display(EGL_PLATFORM_WAYLAND_KHR, display_, nullptr)
                                      : eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(display_));
  EGLint major = 0, minor = 0;
  if (egl_display_ == EGL_NO_DISPLAY || !eglInitialize(egl_display_, &major, &minor)) {
    error = "EGL could not initialize on the Wayland display";
    return false;
  }
  if (!eglBindAPI(EGL_OPENGL_ES_API)) {
    error = "EGL has no OpenGL ES API";
    return false;
  }
  const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLint n = 0;
  if (!eglChooseConfig(egl_display_, attrs, &egl_config_, 1, &n) || n < 1) {
    error = "No EGL config for an OpenGL ES 2 window";
    return false;
  }
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  egl_context_ = eglCreateContext(egl_display_, egl_config_, EGL_NO_CONTEXT, ctx_attrs);
  if (egl_context_ == EGL_NO_CONTEXT) {
    error = "Could not create an OpenGL ES 2 context";
    return false;
  }
  return true;
}

void Window::create_surface() {
  surface_ = wl_compositor_create_surface(compositor_);
  wl_surface_add_listener(surface_, &Callbacks::surface, this);
  xdg_surface_ = xdg_wm_base_get_xdg_surface(wm_base_, surface_);
  xdg_surface_add_listener(xdg_surface_, &Callbacks::xdg_surf, this);
  toplevel_ = xdg_surface_get_toplevel(xdg_surface_);
  xdg_toplevel_add_listener(toplevel_, &Callbacks::toplevel, this);
  xdg_toplevel_set_title(toplevel_, config_.title.c_str());
  xdg_toplevel_set_app_id(toplevel_, config_.app_id.c_str());
  xdg_toplevel_set_min_size(toplevel_, static_cast<int32_t>(kMinWindow.w), static_cast<int32_t>(kMinWindow.h));
  if (viewporter_) viewport_ = wp_viewporter_get_viewport(viewporter_, surface_);
  if (fractional_manager_ && viewport_) {
    fractional_ = wp_fractional_scale_manager_v1_get_fractional_scale(fractional_manager_, surface_);
    wp_fractional_scale_v1_add_listener(fractional_, &Callbacks::fractional, this);
  }
  if (exporter_) {
    exported_ = zxdg_exporter_v2_export_toplevel(exporter_, surface_);
    zxdg_exported_v2_add_listener(exported_, &Callbacks::exported, this);
  }
  wl_surface_commit(surface_);
}

// ---- scale and size -------------------------------------------------------

void Window::on_surface_scale() {
  if (compositor_version_ < 6) {
    int best = 1;
    for (auto* o : entered_) {
      for (const auto& [out, scale] : outputs_) {
        if (out == o) best = std::max(best, scale);
      }
    }
    integer_scale_ = best;
  }
  if (!fractional_) scale_ = static_cast<float>(integer_scale_);
  if (configured_) apply_size();
}

void Window::apply_size() {
  if (logical_.w <= 0 || logical_.h <= 0) return;
  int bw, bh;
  if (viewport_) {
    wp_viewport_set_destination(viewport_, static_cast<int32_t>(logical_.w), static_cast<int32_t>(logical_.h));
    wl_surface_set_buffer_scale(surface_, 1);
    bw = static_cast<int>(std::lround(logical_.w * scale_));
    bh = static_cast<int>(std::lround(logical_.h * scale_));
  } else {
    // Integer scale only: the buffer scale carries it and layout uses it too.
    scale_ = static_cast<float>(integer_scale_);
    wl_surface_set_buffer_scale(surface_, integer_scale_);
    bw = static_cast<int>(logical_.w) * integer_scale_;
    bh = static_cast<int>(logical_.h) * integer_scale_;
  }
  if (!egl_window_) {
    egl_window_ = wl_egl_window_create(surface_, bw, bh);
    egl_surface_ = eglCreateWindowSurface(egl_display_, egl_config_,
                                          reinterpret_cast<EGLNativeWindowType>(egl_window_), nullptr);
    eglMakeCurrent(egl_display_, egl_surface_, egl_surface_, egl_context_);
    eglSwapInterval(egl_display_, 0);
  } else {
    wl_egl_window_resize(egl_window_, bw, bh, 0, 0);
  }
  // A new cursor size for the new scale.
  const int cs = std::max(1, static_cast<int>(std::ceil(scale_)));
  if (cs != cursor_scale_ && cursor_theme_) {
    wl_cursor_theme_destroy(cursor_theme_);
    cursor_theme_ = wl_cursor_theme_load(nullptr, 24 * cs, shm_);
    cursor_scale_ = cs;
    update_cursor();
  }
  needs_draw_ = true;
}

void Window::on_configure_toplevel(int32_t w, int32_t h, wl_array* states) {
  bool fullscreen = false;
  const auto* values = static_cast<const uint32_t*>(states->data);
  for (std::size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
    if (values[i] == XDG_TOPLEVEL_STATE_FULLSCREEN) fullscreen = true;
  }
  if (fullscreen_confirmed_ && !fullscreen) {
    // The compositor can also leave fullscreen itself, optionally asking
    // the client to choose the restored size.
    if (ctl_) ctl_->leave_fullscreen();
    if (windowed_size_.w > 0) logical_ = windowed_size_;
  }
  fullscreen_confirmed_ = fullscreen;
  if (w > 0 && h > 0) {
    logical_ = {static_cast<float>(w), static_cast<float>(h)};
  } else if (logical_.w <= 0) {
    logical_ = config_.initial_size;
  }
}

void Window::on_configure_surface(uint32_t serial) {
  xdg_surface_ack_configure(xdg_surface_, serial);
  if (logical_.w <= 0) logical_ = config_.initial_size;
  configured_ = true;
  apply_size();
}

// ---- seat -----------------------------------------------------------------

void Window::on_seat_caps(uint32_t caps) {
  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard_) {
    keyboard_ = wl_seat_get_keyboard(seat_);
    wl_keyboard_add_listener(keyboard_, &Callbacks::keyboard, this);
    if (data_manager_ && !data_device_) {
      data_device_ = wl_data_device_manager_get_data_device(data_manager_, seat_);
      wl_data_device_add_listener(data_device_, &Callbacks::data_device, this);
    }
  }
  if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer_) {
    pointer_ = wl_seat_get_pointer(seat_);
    wl_pointer_add_listener(pointer_, &Callbacks::pointer, this);
  }
}

void Window::on_keymap(uint32_t format, int fd, uint32_t size) {
  if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
    close(fd);
    return;
  }
  void* map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (map == MAP_FAILED) return;
  if (!xkb_) xkb_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (xkb_state_) xkb_state_unref(xkb_state_);
  if (keymap_) xkb_keymap_unref(keymap_);
  keymap_ = xkb_keymap_new_from_string(xkb_, static_cast<const char*>(map), XKB_KEYMAP_FORMAT_TEXT_V1,
                                       XKB_KEYMAP_COMPILE_NO_FLAGS);
  munmap(map, size);
  xkb_state_ = keymap_ ? xkb_state_new(keymap_) : nullptr;
}

void Window::on_modifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
  if (xkb_state_) xkb_state_update_mask(xkb_state_, depressed, latched, locked, 0, 0, group);
}

void Window::on_key(uint32_t key, uint32_t state) {
  const bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
  if (pressed) {
    handle_key(key + 8, true, false);
    if (xkb_state_ && keymap_ && xkb_keymap_key_repeats(keymap_, key + 8) && repeat_rate_ > 0) {
      repeat_key_ = key + 8;
      repeat_due_ = Clock_::now() + std::chrono::milliseconds(repeat_delay_ms_);
    }
  } else if (repeat_key_ && *repeat_key_ == key + 8) {
    repeat_key_.reset();
  }
}

void Window::handle_key(uint32_t keycode, bool pressed, bool repeat) {
  if (!pressed || !xkb_state_ || !ctl_) return;
  const xkb_keysym_t sym = xkb_state_key_get_one_sym(xkb_state_, keycode);
  const bool shift = xkb_state_mod_name_is_active(xkb_state_, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
  const bool ctrl = xkb_state_mod_name_is_active(xkb_state_, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
  const bool alt = xkb_state_mod_name_is_active(xkb_state_, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0;

  if (ctrl && !repeat && (sym == XKB_KEY_q || sym == XKB_KEY_Q || sym == XKB_KEY_w || sym == XKB_KEY_W)) {
    if (ctl_->request_close()) done_ = true;
    needs_draw_ = true;
    return;
  }
  if (ctrl && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
    paste();
    return;
  }

  Key key = Key::Other;
  bool shift_override = shift;
  switch (sym) {
    case XKB_KEY_Tab: key = Key::Tab; break;
    case XKB_KEY_ISO_Left_Tab:
      key = Key::Tab;
      shift_override = true;
      break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: key = Key::Enter; break;
    case XKB_KEY_space: key = Key::Space; break;
    case XKB_KEY_F11:
      if (repeat) return;
      key = Key::F11;
      break;
    case XKB_KEY_Escape: key = Key::Escape; break;
    case XKB_KEY_Left: key = Key::Left; break;
    case XKB_KEY_Right: key = Key::Right; break;
    case XKB_KEY_Up: key = Key::Up; break;
    case XKB_KEY_Down: key = Key::Down; break;
    case XKB_KEY_Home: key = Key::Home; break;
    case XKB_KEY_End: key = Key::End; break;
    case XKB_KEY_BackSpace: key = Key::Backspace; break;
    case XKB_KEY_Delete: key = Key::Delete; break;
    case XKB_KEY_z:
    case XKB_KEY_Z: key = Key::Z; break;
    case XKB_KEY_y:
    case XKB_KEY_Y: key = Key::Y; break;
    default: break;
  }

  // Printable input goes to a focused text field as text.
  if (!ctrl && !alt && ctl_->wants_text_input()) {
    char buf[16];
    const int n = xkb_state_key_get_utf8(xkb_state_, keycode, buf, sizeof buf);
    if (n > 0 && static_cast<unsigned char>(buf[0]) >= 0x20 && buf[0] != 0x7F) {
      ctl_->text_input(std::string_view(buf, static_cast<std::size_t>(n)));
      return;
    }
  }
  if (key != Key::Other) ctl_->key_press({key, shift_override, ctrl, alt});
}

void Window::paste() {
  if (!selection_ || !ctl_ || !ctl_->wants_text_input()) return;
  const char* wanted[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING"};
  const char* mime = nullptr;
  for (const char* m : wanted) {
    if (selection_types_.contains(m)) {
      mime = m;
      break;
    }
  }
  if (!mime) return;
  int fds[2];
  if (pipe2(fds, O_CLOEXEC) != 0) return;
  wl_data_offer_receive(selection_, mime, fds[1]);
  close(fds[1]);
  wl_display_flush(display_);
  std::string data;
  const auto deadline = Clock_::now() + std::chrono::milliseconds(500);
  // A YouTube description can contain 5,000 four-byte characters.
  while (data.size() < 24 * 1024) {
    pollfd p{fds[0], POLLIN, 0};
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock_::now()).count();
    if (left <= 0 || poll(&p, 1, static_cast<int>(left)) <= 0) break;
    char buf[1024];
    const auto n = read(fds[0], buf, sizeof buf);
    if (n <= 0) break;
    data.append(buf, static_cast<std::size_t>(n));
  }
  close(fds[0]);
  ctl_->text_input(data);
}

// ---- pointer --------------------------------------------------------------

void Window::on_pointer_enter(uint32_t serial, double x, double y) {
  pointer_serial_ = serial;
  cursor_name_.clear();
  on_pointer_motion(x, y);
}

void Window::on_pointer_motion(double x, double y) {
  last_x_ = static_cast<float>(x);
  last_y_ = static_cast<float>(y);
  if (ctl_) {
    const auto previous = ctl_->hover();
    ctl_->pointer_motion(last_x_, last_y_);
    if (previous != ctl_->hover()) {
      tooltip_visible_ = false;
      tooltip_due_.reset();
      if (ctl_->hover() && !pointer_down_) tooltip_due_ = Clock_::now() + std::chrono::milliseconds(500);
    }
  }
  update_cursor();
}

void Window::on_pointer_button(uint32_t button, uint32_t state) {
  if (!ctl_ || button != BTN_LEFT) return;
  pointer_down_ = state == WL_POINTER_BUTTON_STATE_PRESSED;
  tooltip_due_.reset();
  tooltip_visible_ = false;
  // The press position is the last motion position the controller saw.
  if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
    ctl_->pointer_press(last_x_, last_y_);
  } else {
    ctl_->pointer_release(last_x_, last_y_);
  }
  update_cursor();
}

void Window::set_cursor(const char* name) {
  if (!pointer_ || !cursor_theme_ || !cursor_surface_ || cursor_name_ == name) return;
  cursor_name_ = name;
  wl_cursor* cursor = wl_cursor_theme_get_cursor(cursor_theme_, name);
  if (!cursor && std::string(name) == "pointer") cursor = wl_cursor_theme_get_cursor(cursor_theme_, "hand2");
  if (!cursor && std::string(name) == "text") cursor = wl_cursor_theme_get_cursor(cursor_theme_, "xterm");
  if (!cursor && std::string(name) == "move") cursor = wl_cursor_theme_get_cursor(cursor_theme_, "fleur");
  if (!cursor) cursor = wl_cursor_theme_get_cursor(cursor_theme_, "left_ptr");
  if (!cursor || cursor->image_count == 0) return;
  wl_cursor_image* image = cursor->images[0];
  wl_buffer* buffer = wl_cursor_image_get_buffer(image);
  if (!buffer) return;
  wl_pointer_set_cursor(pointer_, pointer_serial_, cursor_surface_,
                        static_cast<int32_t>(image->hotspot_x) / cursor_scale_,
                        static_cast<int32_t>(image->hotspot_y) / cursor_scale_);
  wl_surface_set_buffer_scale(cursor_surface_, cursor_scale_);
  wl_surface_attach(cursor_surface_, buffer, 0, 0);
  wl_surface_damage_buffer(cursor_surface_, 0, 0, static_cast<int32_t>(image->width),
                           static_cast<int32_t>(image->height));
  wl_surface_commit(cursor_surface_);
}

void Window::update_cursor() {
  const char* shape = "left_ptr";
  switch (ctl_ ? ctl_->cursor() : CursorShape::Default) {
    case CursorShape::Default: break;
    case CursorShape::Pointer: shape = "pointer"; break;
    case CursorShape::Text: shape = "text"; break;
    case CursorShape::Move: shape = "move"; break;
    case CursorShape::ResizeWidth: shape = "ew-resize"; break;
    case CursorShape::ResizeHeight: shape = "ns-resize"; break;
    case CursorShape::ResizeTopLeft: shape = "nw-resize"; break;
    case CursorShape::ResizeTopRight: shape = "ne-resize"; break;
    case CursorShape::ResizeBottomLeft: shape = "sw-resize"; break;
    case CursorShape::ResizeBottomRight: shape = "se-resize"; break;
  }
  set_cursor(shape);
}

// ---- drawing --------------------------------------------------------------

void Window::draw() {
  if (!configured_ || !egl_window_ || !renderer_) return;
  const auto view = ctl_->view();
  auto& [horizontal, vertical] = pictures_;
  const Frame frame = build_frame({view, logical_, scale_, *font_, ctl_->focus(), ctl_->hover(),
                                   horizontal.frame.has_value(), vertical.frame.has_value(), tooltip_visible_, palette_});
  ctl_->set_hits(frame.hits, logical_);

  int bw = static_cast<int>(std::lround(logical_.w * scale_));
  int bh = static_cast<int>(std::lround(logical_.h * scale_));
  eglMakeCurrent(egl_display_, egl_surface_, egl_surface_, egl_context_);
  renderer_->render(frame.ops, bw, bh, scale_, horizontal.frame ? &*horizontal.frame : nullptr,
                    horizontal.fresh, vertical.frame ? &*vertical.frame : nullptr, vertical.fresh);
  horizontal.fresh = vertical.fresh = false;

  frame_cb_ = wl_surface_frame(surface_);
  wl_callback_add_listener(frame_cb_, &Callbacks::frame, this);
  frame_pending_ = true;
  eglSwapBuffers(egl_display_, egl_surface_);
  needs_draw_ = false;
}

int Window::poll_timeout_ms() const {
  auto now = Clock_::now();
  auto wake = next_tick_;
  if (tooltip_due_) wake = std::min(wake, *tooltip_due_);
  if (repeat_key_ && repeat_due_ < wake) wake = repeat_due_;
  // A pending frame callback will wake us when Wayland can display more.
  if (!frame_pending_ && ctl_) {
    const auto& snapshot = ctl_->snapshot();
    const Scene* scene = snapshot.scene.active_scene();
    for (const CanvasId canvas : kAllCanvases) {
      if (canvas == CanvasId::Vertical && !config_.vertical_preview) continue;
      const bool overlaid =
          scene && std::any_of(scene->overlays.begin(), scene->overlays.end(),
                               [&](const Overlay& o) { return o.box(canvas).visible; });
      if (overlaid || scene_visibility(snapshot, canvas).any()) {
        wake = std::min(wake, now + std::chrono::milliseconds(8));
        break;
      }
    }
  }
  const auto ms = std::chrono::ceil<std::chrono::milliseconds>(wake - now).count();
  return static_cast<int>(std::clamp<long long>(ms, 0, 1000));
}

void Window::loop() {
#ifdef OBSUNIX_UI_HAVE_PORTALS
  AppearancePortal appearance;
#endif
  next_tick_ = Clock_::now();
  while (!done_) {
    while (wl_display_prepare_read(display_) != 0) wl_display_dispatch_pending(display_);
    if (wl_display_flush(display_) < 0 && errno != EAGAIN) {
      wl_display_cancel_read(display_);
      failure_ = "Lost the connection to the compositor";
      return;
    }
    pollfd fds[2] = {{wl_display_get_fd(display_), POLLIN, 0}, {wake_fd_, POLLIN, 0}};
    const int rc = poll(fds, 2, poll_timeout_ms());
    if (rc < 0 && errno != EINTR) {
      wl_display_cancel_read(display_);
      failure_ = "poll failed";
      return;
    }
    if (fds[0].revents & POLLIN) {
      if (wl_display_read_events(display_) < 0) {
        failure_ = "Lost the connection to the compositor";
        return;
      }
    } else {
      wl_display_cancel_read(display_);
    }
    if (wl_display_dispatch_pending(display_) < 0) {
      failure_ = "Wayland protocol error";
      return;
    }
    if (fds[1].revents & POLLIN) {
      std::uint64_t n;
      if (read(wake_fd_, &n, sizeof n) < 0) { /* nothing to drain */ }
    }

    // The core runs here, on the window's thread, so every observer callback
    // (including the controller) happens on one thread.
#ifdef OBSUNIX_UI_HAVE_PORTALS
    if (folder_portal_) {
      if (auto result = folder_portal_->take()) {
        ctl_->recording_folder_chosen(std::move(result->path), std::move(result->error));
      }
    }
    if (recovery_portal_) {
      if (auto result = recovery_portal_->take()) {
        ctl_->recovery_finished(std::move(result->path), std::move(result->error));
      }
    }
    if (image_portal_) {
      if (auto result = image_portal_->take()) {
        ctl_->image_chosen(std::move(result->path), std::move(result->error));
      }
    }
#endif
    ctl_->poll_accounts();
    core_.pump();
    ctl_->settle();
    if (EndSignals::take()) {
      if (ctl_->shut_down()) done_ = true;
      needs_draw_ = true;
    }

    const auto now = Clock_::now();
    if (repeat_key_ && now >= repeat_due_) {
      handle_key(*repeat_key_, true, true);
      repeat_due_ = now + std::chrono::milliseconds(1000 / std::max(1, repeat_rate_));
    }
    if (tooltip_due_ && now >= *tooltip_due_) {
      tooltip_due_.reset();
      tooltip_visible_ = ctl_->hover().has_value();
      needs_draw_ = true;
    }
    if (now >= next_tick_) {
      next_tick_ = now + std::chrono::seconds(1);
#ifdef OBSUNIX_UI_HAVE_PORTALS
      if (const auto colors = appearance.poll(); colors != palette_) {
        palette_ = colors;
        needs_draw_ = true;
      }
#endif
      ctl_->tick();
      if (config_.mic_level) ctl_->set_mic_level(config_.mic_level());
      if (config_.system_level) ctl_->set_system_level(config_.system_level());
      ctl_->set_preview_drops(mailbox_.dropped() +
                              (config_.vertical_preview ? config_.vertical_preview->dropped() : 0));
    }
    const auto& mic = ctl_->snapshot().source(SourceSlot::Microphone);
    if (config_.mic_level && mic.status == SourceStatus::Active && !ctl_->snapshot().scene.mic.muted) {
      ctl_->set_mic_level(config_.mic_level());
    }
    const auto& system = ctl_->snapshot().source(SourceSlot::SystemAudio);
    if (config_.system_level && system.status == SourceStatus::Active &&
        !ctl_->snapshot().scene.system_audio.muted) {
      ctl_->set_system_level(config_.system_level());
    }
    // Leave frames in the mailboxes while occluded so the engine can suspend
    // preview-only composition. An unchanged picture gets a new PTS each tick.
    if (!frame_pending_) {
      for (const CanvasId canvas : kAllCanvases) {
        PreviewMailbox* source = canvas == CanvasId::Horizontal ? &mailbox_ : config_.vertical_preview;
        if (!source) continue;
        auto frame = source->take();
        if (!frame) continue;
        auto& picture = pictures_[canvas_index(canvas)];
        const auto& old = picture.frame;
        if (old && old->storage == frame->storage && old->width == frame->width &&
            old->height == frame->height && old->format == frame->format &&
            old->planes == frame->planes) {
          continue;
        }
        picture.frame = std::move(*frame);
        picture.fresh = true;
        needs_draw_ = true;
      }
    }
    if (ctl_->fullscreen() != fullscreen_requested_) {
      fullscreen_requested_ = ctl_->fullscreen();
      if (fullscreen_requested_) {
        windowed_size_ = logical_;
        xdg_toplevel_set_fullscreen(toplevel_, nullptr);
      } else {
        xdg_toplevel_unset_fullscreen(toplevel_);
      }
    }
    if (ctl_->take_dirty()) needs_draw_ = true;
    if (ctl_->close_ready()) done_ = true;
    if (needs_draw_ && configured_ && !frame_pending_ && !done_) draw();
  }
}

StudioExit Window::run() {
  std::string error;
  font_ = Font::open(config_.font_family);
  if (!font_) return {false, "No usable font found through fontconfig"};
  if (!connect(error) || !init_egl(error)) return {false, error};

  if (shm_) {
    cursor_scale_ = 1;
    cursor_theme_ = wl_cursor_theme_load(nullptr, 24, shm_);
    cursor_surface_ = wl_compositor_create_surface(compositor_);
  }

  wake_fd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (wake_fd_ < 0) return {false, "Cannot create the wake-up descriptor"};

  auto wake = [fd = wake_fd_] {
    const std::uint64_t one = 1;
    if (write(fd, &one, sizeof one) < 0) { /* the loop also wakes on its own timer */ }
  };
  auto hooks = config_.hooks;
#ifdef OBSUNIX_UI_HAVE_PORTALS
  if (!hooks.choose_recording_folder) {
    folder_portal_.emplace();
    hooks.choose_recording_folder = [this, wake] { folder_portal_->start(wake, parent().get()); };
  }
  if (config_.recover && !hooks.recover_recording) {
    recovery_portal_.emplace();
    hooks.recover_recording = [this, wake](const std::filesystem::path& folder) {
      recovery_portal_->start(wake, parent().get(), PortalPick::Recording,
          [recover = config_.recover, folder](const auto& input, std::stop_token stop) {
            auto file = recover(input, folder, stop);
            return file ? FolderChoice{*file, {}} : FolderChoice{{}, file.error()};
          });
    };
  }
  if (!hooks.choose_image) {
    image_portal_.emplace();
    hooks.choose_image = [this, wake] {
      image_portal_->start(wake, parent().get(), PortalPick::Image);
    };
  }
#endif
  ctl_ = std::make_unique<StudioController>([this](Command c) { return core_.submit(std::move(c)); }, clock_,
                                            std::move(hooks));
  subscription_ = core_.subscribe(*ctl_);
  core_.set_wake_handler(wake);
  if (config_.hooks.accounts) {
    config_.hooks.accounts->set_wake(wake);
    ctl_->poll_accounts();
  }

  create_surface();
  // Wait for the first configure so the window has a size before the context
  // is bound to it.
  while (!configured_ && wl_display_dispatch(display_) >= 0) {}
  if (!configured_) return {false, "The compositor never configured the window"};

  eglMakeCurrent(egl_display_, egl_surface_, egl_surface_, egl_context_);
  renderer_ = GlRenderer::create(*font_, load_gl, &error);
  if (!renderer_) return {false, "OpenGL ES renderer: " + error};

  {
    const EndSignals signals(wake_fd_);
    loop();
  }
  teardown();
  return failure_.empty() ? StudioExit{} : StudioExit{false, failure_};
}

void Window::teardown() {
  if (ctl_ && subscription_) core_.unsubscribe(subscription_);
  subscription_ = {};
  core_.set_wake_handler({});
  ctl_.reset();
  renderer_.reset();
  if (egl_display_ != EGL_NO_DISPLAY) {
    eglMakeCurrent(egl_display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (egl_surface_ != EGL_NO_SURFACE) eglDestroySurface(egl_display_, egl_surface_);
    if (egl_context_ != EGL_NO_CONTEXT) eglDestroyContext(egl_display_, egl_context_);
    eglTerminate(egl_display_);
    egl_display_ = EGL_NO_DISPLAY;
    egl_surface_ = EGL_NO_SURFACE;
    egl_context_ = EGL_NO_CONTEXT;
  }
  if (egl_window_) wl_egl_window_destroy(egl_window_);
  egl_window_ = nullptr;
  if (frame_cb_) wl_callback_destroy(frame_cb_);
  frame_cb_ = nullptr;
  if (selection_) wl_data_offer_destroy(selection_);
  selection_ = nullptr;
  if (fractional_) wp_fractional_scale_v1_destroy(fractional_);
  fractional_ = nullptr;
  // Nothing may wake a loop that is gone.
  if (config_.hooks.accounts) config_.hooks.accounts->set_wake({});
  parent().set({});
  if (exported_) zxdg_exported_v2_destroy(exported_);
  exported_ = nullptr;
  if (exporter_) zxdg_exporter_v2_destroy(exporter_);
  exporter_ = nullptr;
  if (viewport_) wp_viewport_destroy(viewport_);
  viewport_ = nullptr;
  if (toplevel_) xdg_toplevel_destroy(toplevel_);
  toplevel_ = nullptr;
  if (xdg_surface_) xdg_surface_destroy(xdg_surface_);
  xdg_surface_ = nullptr;
  if (surface_) wl_surface_destroy(surface_);
  surface_ = nullptr;
  if (cursor_surface_) wl_surface_destroy(cursor_surface_);
  cursor_surface_ = nullptr;
  if (cursor_theme_) wl_cursor_theme_destroy(cursor_theme_);
  cursor_theme_ = nullptr;
  if (xkb_state_) xkb_state_unref(xkb_state_);
  if (keymap_) xkb_keymap_unref(keymap_);
  if (xkb_) xkb_context_unref(xkb_);
  xkb_state_ = nullptr;
  keymap_ = nullptr;
  xkb_ = nullptr;
  if (keyboard_) wl_keyboard_destroy(keyboard_);
  if (pointer_) wl_pointer_destroy(pointer_);
  keyboard_ = nullptr;
  pointer_ = nullptr;
#ifdef OBSUNIX_UI_HAVE_PORTALS
  folder_portal_.reset();
  recovery_portal_.reset();
  image_portal_.reset();
#endif
  if (wake_fd_ >= 0) close(wake_fd_);
  wake_fd_ = -1;
  if (display_) {
    wl_display_flush(display_);
    wl_display_disconnect(display_);
  }
  display_ = nullptr;
}

}  // namespace

bool studio_window_available() { return true; }

StudioExit run_studio(Core& core, const Clock& clock, PreviewMailbox& preview, const StudioConfig& config) {
  Window window(core, clock, preview, config);
  return window.run();
}

}  // namespace obsunix::ui
