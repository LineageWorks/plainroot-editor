#include "virtual_pointer_session.hpp"

#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <wayland-client.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>

namespace plainroot::editor::testing {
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

std::uint32_t timestamp_ms() {
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch());
  return static_cast<std::uint32_t>(elapsed.count());
}

bool flush_roundtrip(wl_display *display) {
  if (wl_display_flush(display) < 0 && errno != EAGAIN)
    return false;
  return wl_display_roundtrip(display) >= 0;
}

bool batch_drag_events() {
  const char *value =
      std::getenv("PLAINROOT_EDITOR_VIRTUAL_POINTER_BATCH_DRAG_EVENTS");
  return value != nullptr && value[0] != '\0' && value[0] != '0';
}

} // namespace

struct VirtualPointerSession::Impl {
  wl_display *display = nullptr;
  wl_registry *registry = nullptr;
  RegistryState globals;
  zwlr_virtual_pointer_v1 *pointer = nullptr;

  ~Impl() {
    if (pointer != nullptr)
      zwlr_virtual_pointer_v1_destroy(pointer);
    if (globals.virtual_pointer_manager != nullptr)
      zwlr_virtual_pointer_manager_v1_destroy(globals.virtual_pointer_manager);
    if (globals.output != nullptr)
      wl_output_destroy(globals.output);
    if (registry != nullptr)
      wl_registry_destroy(registry);
    if (display != nullptr) {
      wl_display_flush(display);
      wl_display_disconnect(display);
    }
  }
};

VirtualPointerSession::VirtualPointerSession()
    : impl_(std::make_unique<Impl>()) {}
VirtualPointerSession::~VirtualPointerSession() = default;

bool VirtualPointerSession::connect() {
  impl_->display = wl_display_connect(nullptr);
  if (impl_->display == nullptr)
    return false;

  impl_->registry = wl_display_get_registry(impl_->display);
  static const wl_registry_listener listener = {
      registry_global,
      registry_global_remove,
  };
  if (impl_->registry == nullptr ||
      wl_registry_add_listener(impl_->registry, &listener, &impl_->globals) !=
          0 ||
      wl_display_roundtrip(impl_->display) < 0 ||
      impl_->globals.virtual_pointer_manager == nullptr ||
      impl_->globals.output == nullptr)
    return false;

  if (impl_->globals.manager_version >= 2) {
    impl_->pointer =
        zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
            impl_->globals.virtual_pointer_manager, nullptr,
            impl_->globals.output);
  } else {
    impl_->pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
        impl_->globals.virtual_pointer_manager, nullptr);
  }
  return impl_->pointer != nullptr && wl_display_roundtrip(impl_->display) >= 0;
}

bool VirtualPointerSession::click(std::uint32_t x, std::uint32_t y,
                                  std::uint32_t width,
                                  std::uint32_t height) const {
  if (impl_->pointer == nullptr || impl_->display == nullptr)
    return false;

  if (width > 1 || height > 1) {
    std::uint32_t away_x = x;
    std::uint32_t away_y = y;
    if (width > 1) {
      away_x = x == 0 ? 1 : x - 1;
    } else {
      away_y = y == 0 ? 1 : y - 1;
    }
    zwlr_virtual_pointer_v1_motion_absolute(impl_->pointer, timestamp_ms(),
                                            away_x, away_y, width, height);
    zwlr_virtual_pointer_v1_frame(impl_->pointer);
    if (!flush_roundtrip(impl_->display))
      return false;
  }

  zwlr_virtual_pointer_v1_motion_absolute(impl_->pointer, timestamp_ms(), x, y,
                                          width, height);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  if (!flush_roundtrip(impl_->display))
    return false;

  // Keep cursor-hover rendering outside the measured button-action latency.
  // The nested compositor runs at 60 Hz; this lets any hover frame settle
  // before the slider seek or text-caret action begins.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  zwlr_virtual_pointer_v1_button(impl_->pointer, timestamp_ms(), 0x110,
                                 WL_POINTER_BUTTON_STATE_PRESSED);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  if (!flush_roundtrip(impl_->display))
    return false;

  zwlr_virtual_pointer_v1_button(impl_->pointer, timestamp_ms(), 0x110,
                                 WL_POINTER_BUTTON_STATE_RELEASED);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  return flush_roundtrip(impl_->display);
}

bool VirtualPointerSession::drag(std::uint32_t start_x,
                                 std::uint32_t start_y,
                                 std::uint32_t end_x,
                                 std::uint32_t end_y,
                                 std::uint32_t width,
                                 std::uint32_t height) const {
  if (impl_->pointer == nullptr || impl_->display == nullptr || width == 0 ||
      height == 0 || start_x >= width || end_x >= width || start_y >= height ||
      end_y >= height)
    return false;

  std::uint32_t away_x = start_x == 0 ? 1 : start_x - 1;
  std::uint32_t away_y = start_y == 0 ? 1 : start_y - 1;
  if (width == 1) away_x = start_x;
  if (height == 1) away_y = start_y;
  zwlr_virtual_pointer_v1_motion_absolute(impl_->pointer, timestamp_ms(),
                                          away_x, away_y, width, height);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  if (!flush_roundtrip(impl_->display)) return false;

  zwlr_virtual_pointer_v1_motion_absolute(impl_->pointer, timestamp_ms(),
                                          start_x, start_y, width, height);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  if (!flush_roundtrip(impl_->display)) return false;
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  zwlr_virtual_pointer_v1_button(impl_->pointer, timestamp_ms(), 0x110,
                                 WL_POINTER_BUTTON_STATE_PRESSED);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  const bool batch_events = batch_drag_events();
  if (!batch_events && !flush_roundtrip(impl_->display))
    return false;

  zwlr_virtual_pointer_v1_motion_absolute(impl_->pointer, timestamp_ms(),
                                          end_x, end_y, width, height);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  if (!batch_events && !flush_roundtrip(impl_->display))
    return false;

  zwlr_virtual_pointer_v1_button(impl_->pointer, timestamp_ms(), 0x110,
                                 WL_POINTER_BUTTON_STATE_RELEASED);
  zwlr_virtual_pointer_v1_frame(impl_->pointer);
  if (batch_events)
    std::fprintf(
        stderr,
        "virtual pointer drag events queued before compositor roundtrip\n");
  return flush_roundtrip(impl_->display);
}

} // namespace plainroot::editor::testing
