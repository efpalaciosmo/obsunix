// The v0.5.6 LADSPA worker runs forever, even after cleanup(), and run()
// can block waiting for inference. Its lifetime here is one mic session.
#include <dlfcn.h>
#include <ladspa.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <string_view>

int main() {
  void* module = dlopen("$ORIGIN/libdeep_filter_ladspa.so", RTLD_NOW | RTLD_LOCAL);
  if (!module) return 1;
  const auto descriptor = reinterpret_cast<LADSPA_Descriptor_Function>(dlsym(module, "ladspa_descriptor"));
  const auto* plugin = descriptor ? descriptor(0) : nullptr;
  if (!plugin || std::string_view(plugin->Label) != "deep_filter_mono" || plugin->PortCount != 8) return 1;
  auto instance = plugin->instantiate(plugin, 48000);
  if (!instance) return 1;

  std::array<float, 480> in{}, out{};
  // Attenuation limit, minimum SNR, max ERB/DF SNR, extra buffering, post-filter.
  std::array<float, 6> controls{100, -10, 30, 20, 0, 0};
  plugin->connect_port(instance, 0, in.data());
  plugin->connect_port(instance, 1, out.data());
  for (unsigned i = 0; i < controls.size(); ++i) plugin->connect_port(instance, i + 2, &controls[i]);
  if (plugin->activate) plugin->activate(instance);
  while (recv(STDIN_FILENO, in.data(), sizeof(in), 0) == sizeof(in)) {
    plugin->run(instance, in.size());
    if (send(STDIN_FILENO, out.data(), sizeof(out), MSG_NOSIGNAL) != sizeof(out)) break;
  }
  if (plugin->deactivate) plugin->deactivate(instance);
  plugin->cleanup(instance);
}
