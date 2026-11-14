#pragma once

#include <cstdint>
#include <memory>

namespace plainroot::editor::testing {

class VirtualPointerSession final {
public:
  VirtualPointerSession();
  ~VirtualPointerSession();

  VirtualPointerSession(const VirtualPointerSession &) = delete;
  VirtualPointerSession &operator=(const VirtualPointerSession &) = delete;

  bool connect();
  bool click(std::uint32_t x, std::uint32_t y, std::uint32_t width,
             std::uint32_t height) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace plainroot::editor::testing
