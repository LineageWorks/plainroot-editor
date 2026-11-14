#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <wayland-client.h>

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>
#include <string_view>
#include <system_error>

namespace {

struct RegistryState {
  zwlr_virtual_pointer_manager_v1 *virtual_pointer_manager = nullptr;
  wl_output *output = nullptr;
  std::uint32_t manager_version = 0;
};

void registry_global(void *data, wl_registry *registry, std::uint32_t name,
                     const char *interface, std::uint32_t version) {
  auto *state = static_cast<RegistryState *>(data);
  if (state == nullptr || interface == nullptr ||
      (std::string_view(interface) != "zwlr_virtual_pointer_manager_v1" &&
       std::string_view(interface) != "wl_output"))
    return;
  if (std::string_view(interface) == "wl_output") {
    if (state->output == nullptr) {
      const std::uint32_t output_version = version < 2 ? version : 2;
      state->output = static_cast<wl_output *>(wl_registry_bind(
          registry, name, &wl_output_interface, output_version));
    }
    return;
  }
  const std::uint32_t bind_version = version < 2 ? version : 2;
  state->virtual_pointer_manager =
      static_cast<zwlr_virtual_pointer_manager_v1 *>(wl_registry_bind(
          registry, name, &zwlr_virtual_pointer_manager_v1_interface,
          bind_version));
  state->manager_version = bind_version;
}

void registry_global_remove(void *, wl_registry *, std::uint32_t) {}

bool parse_extent(const char *value, std::uint32_t *output) {
  if (value == nullptr || output == nullptr) return false;
  const char *end = value;
  while (*end != '\0') ++end;
  std::uint32_t parsed = 0;
  const auto result = std::from_chars(value, end, parsed);
  if (result.ec != std::errc{} || result.ptr != end || parsed == 0)
    return false;
  *output = parsed;
  return true;
}

bool parse_position(const char *value, std::uint32_t extent,
                    std::uint32_t *output) {
  if (value == nullptr || output == nullptr) return false;
  const char *end = value;
  while (*end != '\0') ++end;
  std::uint32_t parsed = 0;
  const auto result = std::from_chars(value, end, parsed);
  if (result.ec != std::errc{} || result.ptr != end || parsed >= extent)
    return false;
  *output = parsed;
  return true;
}

std::uint32_t timestamp_ms() {
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch());
  return static_cast<std::uint32_t>(elapsed.count());
}

bool flush_roundtrip(wl_display *display) {
  if (wl_display_flush(display) < 0 && errno != EAGAIN) return false;
  return wl_display_roundtrip(display) >= 0;
}

bool connected_to_private_runtime() {
  const char *runtime = std::getenv("XDG_RUNTIME_DIR");
  const char *expected_runtime =
      std::getenv("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR");
  const char *display = std::getenv("WAYLAND_DISPLAY");
  const char *signature = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (runtime == nullptr || runtime[0] == '\0' || expected_runtime == nullptr ||
      expected_runtime[0] == '\0' || display == nullptr || display[0] == '\0' ||
      signature == nullptr || signature[0] == '\0')
    return false;

  try {
    const std::filesystem::path runtime_path =
        std::filesystem::canonical(runtime);
    if (std::filesystem::canonical(expected_runtime) != runtime_path)
      return false;

    const std::string_view signature_view(signature);
    for (const unsigned char character : signature_view) {
      if (!((character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') || character == '_'))
        return false;
    }
    struct stat instance_socket_status {};
    const std::filesystem::path instance_socket =
        runtime_path / "hypr" / signature_view / ".socket.sock";
    if (::stat(instance_socket.c_str(), &instance_socket_status) != 0 ||
        !S_ISSOCK(instance_socket_status.st_mode))
      return false;

    std::filesystem::path socket_path(display);
    if (!socket_path.is_absolute()) socket_path = runtime_path / socket_path;
    socket_path = std::filesystem::canonical(socket_path);
    if (socket_path.parent_path() != runtime_path) return false;

    struct stat socket_status {};
    return ::stat(socket_path.c_str(), &socket_status) == 0 &&
           S_ISSOCK(socket_status.st_mode);
  } catch (const std::filesystem::filesystem_error &) {
    return false;
  }
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 5) {
    std::fprintf(stderr,
                 "usage: %s X Y OUTPUT_WIDTH OUTPUT_HEIGHT\n"
                 "coordinates use the nested compositor's logical pixels\n",
                 argc > 0 ? argv[0] : "plainroot-editor-virtual-pointer");
    return 2;
  }

  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t x = 0;
  std::uint32_t y = 0;
  if (!parse_extent(argv[3], &width) || !parse_extent(argv[4], &height) ||
      !parse_position(argv[1], width, &x) ||
      !parse_position(argv[2], height, &y)) {
    std::fprintf(stderr,
                 "error: coordinates must be integers inside the output extent\n");
    return 2;
  }
  if (!connected_to_private_runtime()) {
    std::fprintf(stderr,
                 "error: refusing to send pointer input outside the private "
                 "Wayland runtime\n");
    return 2;
  }

  wl_display *display = wl_display_connect(nullptr);
  if (display == nullptr) {
    std::fprintf(stderr, "error: cannot connect to the current Wayland display\n");
    return 1;
  }

  wl_registry *registry = wl_display_get_registry(display);
  RegistryState state;
  static const wl_registry_listener listener = {
      registry_global,
      registry_global_remove,
  };
  if (registry == nullptr ||
      wl_registry_add_listener(registry, &listener, &state) != 0 ||
      wl_display_roundtrip(display) < 0 ||
      state.virtual_pointer_manager == nullptr || state.output == nullptr) {
    std::fprintf(stderr,
                 "error: compositor does not advertise a virtual pointer "
                 "manager and output\n");
    if (registry != nullptr) wl_registry_destroy(registry);
    if (state.output != nullptr) wl_output_destroy(state.output);
    wl_display_disconnect(display);
    return 1;
  }

  zwlr_virtual_pointer_v1 *pointer = nullptr;
  if (state.manager_version >= 2) {
    pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
        state.virtual_pointer_manager, nullptr, state.output);
  } else {
    pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
        state.virtual_pointer_manager, nullptr);
  }
  if (pointer == nullptr || wl_display_roundtrip(display) < 0) {
    std::fprintf(stderr, "error: compositor refused a virtual pointer\n");
    if (pointer != nullptr) zwlr_virtual_pointer_v1_destroy(pointer);
    zwlr_virtual_pointer_manager_v1_destroy(state.virtual_pointer_manager);
    wl_registry_destroy(registry);
    wl_output_destroy(state.output);
    wl_display_disconnect(display);
    return 1;
  }

  zwlr_virtual_pointer_v1_motion_absolute(pointer, timestamp_ms(), x, y,
                                          width, height);
  zwlr_virtual_pointer_v1_frame(pointer);
  bool success = flush_roundtrip(display);
  if (success) {
    zwlr_virtual_pointer_v1_button(pointer, timestamp_ms(), 0x110,
                                   WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(pointer);
    success = flush_roundtrip(display);
  }
  if (success) {
    zwlr_virtual_pointer_v1_button(pointer, timestamp_ms(), 0x110,
                                   WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(pointer);
    success = flush_roundtrip(display);
  }

  zwlr_virtual_pointer_v1_destroy(pointer);
  zwlr_virtual_pointer_manager_v1_destroy(state.virtual_pointer_manager);
  wl_output_destroy(state.output);
  wl_registry_destroy(registry);
  if (wl_display_flush(display) < 0 && errno != EAGAIN) success = false;
  wl_display_disconnect(display);

  if (!success) {
    std::fprintf(stderr, "error: virtual pointer event dispatch failed\n");
    return 1;
  }
  std::printf("virtual pointer click sent at %u,%u on %ux%u output\n", x, y,
              width, height);
  return 0;
}
