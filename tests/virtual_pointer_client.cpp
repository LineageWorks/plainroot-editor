#include "virtual_pointer_session.hpp"

#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>

namespace {

using plainroot::editor::testing::VirtualPointerSession;

bool parse_extent(const char *value, std::uint32_t *output) {
  if (value == nullptr || output == nullptr)
    return false;
  const char *end = value;
  while (*end != '\0')
    ++end;
  std::uint32_t parsed = 0;
  const auto result = std::from_chars(value, end, parsed);
  if (result.ec != std::errc{} || result.ptr != end || parsed == 0)
    return false;
  *output = parsed;
  return true;
}

bool parse_position(const char *value, std::uint32_t extent,
                    std::uint32_t *output) {
  if (value == nullptr || output == nullptr)
    return false;
  const char *end = value;
  while (*end != '\0')
    ++end;
  std::uint32_t parsed = 0;
  const auto result = std::from_chars(value, end, parsed);
  if (result.ec != std::errc{} || result.ptr != end || parsed >= extent)
    return false;
  *output = parsed;
  return true;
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
    struct stat instance_socket_status{};
    const std::filesystem::path instance_socket =
        runtime_path / "hypr" / signature_view / ".socket.sock";
    if (::stat(instance_socket.c_str(), &instance_socket_status) != 0 ||
        !S_ISSOCK(instance_socket_status.st_mode))
      return false;

    std::filesystem::path socket_path(display);
    if (!socket_path.is_absolute())
      socket_path = runtime_path / socket_path;
    socket_path = std::filesystem::canonical(socket_path);
    if (socket_path.parent_path() != runtime_path)
      return false;

    struct stat socket_status{};
    return ::stat(socket_path.c_str(), &socket_status) == 0 &&
           S_ISSOCK(socket_status.st_mode);
  } catch (const std::filesystem::filesystem_error &) {
    return false;
  }
}

bool send_socket_message(int socket_fd, std::string_view message) {
  while (!message.empty()) {
    const ssize_t sent =
        ::send(socket_fd, message.data(), message.size(), MSG_NOSIGNAL);
    if (sent < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    message.remove_prefix(static_cast<std::size_t>(sent));
  }
  return true;
}

bool parse_click_request(std::string_view request, std::uint32_t *x,
                         std::uint32_t *y, std::uint32_t *width,
                         std::uint32_t *height) {
  std::istringstream input{std::string(request)};
  std::string x_text;
  std::string y_text;
  std::string width_text;
  std::string height_text;
  std::string extra;
  if (!(input >> x_text >> y_text >> width_text >> height_text) ||
      (input >> extra))
    return false;
  return parse_extent(width_text.c_str(), width) &&
         parse_extent(height_text.c_str(), height) &&
         parse_position(x_text.c_str(), *width, x) &&
         parse_position(y_text.c_str(), *height, y);
}

bool parse_drag_request(std::string_view request, std::uint32_t *start_x,
                        std::uint32_t *start_y, std::uint32_t *end_x,
                        std::uint32_t *end_y, std::uint32_t *width,
                        std::uint32_t *height) {
  std::istringstream input{std::string(request)};
  std::string command;
  std::string start_x_text;
  std::string start_y_text;
  std::string end_x_text;
  std::string end_y_text;
  std::string width_text;
  std::string height_text;
  std::string extra;
  if (!(input >> command >> start_x_text >> start_y_text >> end_x_text >>
        end_y_text >> width_text >> height_text) ||
      command != "drag" || (input >> extra))
    return false;
  return parse_extent(width_text.c_str(), width) &&
         parse_extent(height_text.c_str(), height) &&
         parse_position(start_x_text.c_str(), *width, start_x) &&
         parse_position(start_y_text.c_str(), *height, start_y) &&
         parse_position(end_x_text.c_str(), *width, end_x) &&
         parse_position(end_y_text.c_str(), *height, end_y);
}

int run_server(const char *socket_name) {
  if (!connected_to_private_runtime()) {
    std::fprintf(stderr,
                 "error: refusing to serve pointer input outside the private "
                 "Wayland runtime\n");
    return 2;
  }
  const char *runtime = std::getenv("XDG_RUNTIME_DIR");
  if (socket_name == nullptr || runtime == nullptr)
    return 2;

  std::filesystem::path socket_path(socket_name);
  if (!socket_path.is_absolute())
    socket_path = std::filesystem::path(runtime) / socket_path;
  try {
    const auto runtime_path = std::filesystem::canonical(runtime);
    if (socket_path.parent_path() != runtime_path) {
      std::fprintf(stderr,
                   "error: pointer server socket must live directly in the "
                   "private Wayland runtime\n");
      return 2;
    }
    struct stat existing_socket{};
    if (::lstat(socket_path.c_str(), &existing_socket) == 0) {
      std::fprintf(stderr, "error: pointer server socket already exists: %s\n",
                   socket_path.c_str());
      return 2;
    }
    if (errno != ENOENT) {
      std::fprintf(stderr,
                   "error: cannot inspect pointer server socket path\n");
      return 2;
    }
  } catch (const std::filesystem::filesystem_error &) {
    std::fprintf(stderr, "error: cannot validate pointer server socket path\n");
    return 2;
  }
  if (socket_path.native().size() >= sizeof(sockaddr_un::sun_path)) {
    std::fprintf(stderr, "error: pointer server socket path is too long\n");
    return 2;
  }

  const int server_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (server_fd < 0) {
    std::fprintf(stderr, "error: cannot create pointer server socket: %s\n",
                 std::strerror(errno));
    return 1;
  }
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, socket_path.c_str(),
              socket_path.native().size() + 1);
  if (::bind(server_fd, reinterpret_cast<sockaddr *>(&address),
             sizeof(address)) != 0) {
    std::fprintf(stderr, "error: cannot start pointer server: %s\n",
                 std::strerror(errno));
    ::close(server_fd);
    return 1;
  }
  if (::chmod(socket_path.c_str(), 0600) != 0 || ::listen(server_fd, 4) != 0) {
    std::fprintf(stderr, "error: cannot prepare pointer server socket: %s\n",
                 std::strerror(errno));
    ::close(server_fd);
    ::unlink(socket_path.c_str());
    return 1;
  }

  VirtualPointerSession session;
  if (!session.connect()) {
    std::fprintf(stderr,
                 "error: compositor does not provide a usable virtual pointer "
                 "and output\n");
    ::close(server_fd);
    ::unlink(socket_path.c_str());
    return 1;
  }
  std::printf("virtual pointer server ready: %s\n", socket_path.c_str());
  std::fflush(stdout);

  for (;;) {
    const int client_fd = ::accept(server_fd, nullptr, nullptr);
    if (client_fd < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    std::string request;
    char buffer[128];
    bool received_line = false;
    while (request.size() < sizeof(buffer)) {
      const ssize_t count = ::recv(client_fd, buffer, sizeof(buffer), 0);
      if (count < 0 && errno == EINTR)
        continue;
      if (count <= 0)
        break;
      const std::string_view chunk(buffer, static_cast<std::size_t>(count));
      const auto newline = chunk.find('\n');
      request.append(chunk.substr(0, newline));
      if (newline != std::string_view::npos) {
        received_line = true;
        break;
      }
    }

    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool acted = false;
    bool valid = received_line &&
                 parse_click_request(request, &x, &y, &width, &height);
    if (valid) {
      acted = session.click(x, y, width, height);
    } else {
      std::uint32_t start_x = 0;
      std::uint32_t start_y = 0;
      std::uint32_t end_x = 0;
      std::uint32_t end_y = 0;
      valid = received_line && parse_drag_request(
                                   request, &start_x, &start_y, &end_x, &end_y,
                                   &width, &height);
      if (valid) {
        acted = session.drag(start_x, start_y, end_x, end_y, width, height);
        if (acted)
          std::printf("virtual pointer drag sent from %u,%u to %u,%u on %ux%u output\n",
                      start_x, start_y, end_x, end_y, width, height);
      }
    }
    if (acted) {
      send_socket_message(client_fd, "ok\n");
      if (request.starts_with("drag ")) {
        // The drag-specific coordinates were logged above.
      } else {
        std::printf("virtual pointer click sent at %u,%u on %ux%u output\n",
                    x, y, width, height);
      }
      std::fflush(stdout);
    } else {
      send_socket_message(client_fd, "error\n");
    }
    ::close(client_fd);
  }

  ::close(server_fd);
  ::unlink(socket_path.c_str());
  return 1;
}

} // namespace

int main(int argc, char **argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--serve")
    return run_server(argv[2]);

  if (argc != 5) {
    std::fprintf(stderr,
                 "usage: %s X Y OUTPUT_WIDTH OUTPUT_HEIGHT\n"
                 "       %s --serve SOCKET_PATH\n"
                 "coordinates use the nested compositor's logical pixels\n",
                 argc > 0 ? argv[0] : "plainroot-editor-virtual-pointer",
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
    std::fprintf(
        stderr,
        "error: coordinates must be integers inside the output extent\n");
    return 2;
  }
  if (!connected_to_private_runtime()) {
    std::fprintf(stderr,
                 "error: refusing to send pointer input outside the private "
                 "Wayland runtime\n");
    return 2;
  }

  VirtualPointerSession session;
  if (!session.connect()) {
    std::fprintf(stderr,
                 "error: cannot connect to the current Wayland display\n");
    return 1;
  }

  if (!session.click(x, y, width, height)) {
    std::fprintf(stderr, "error: virtual pointer event dispatch failed\n");
    return 1;
  }
  std::printf("virtual pointer click sent at %u,%u on %ux%u output\n", x, y,
              width, height);
  return 0;
}
