#include <plainroot/wayland/wayland.h>

#include <stdio.h>

int plainroot_wayland_display_set_clipboard_file_v1(
    plainroot_wayland_display *display, int input_fd, uint64_t byte_length,
    char *error_buffer, size_t error_buffer_size) {
  (void)display;
  (void)input_fd;
  (void)byte_length;
  if (error_buffer != NULL && error_buffer_size > 0)
    (void)snprintf(error_buffer, error_buffer_size,
                   "profile injected clipboard file offer failure");
  (void)fprintf(stderr,
                 "plainroot-clipboard-failure-shim injected\n");
  return 0;
}
