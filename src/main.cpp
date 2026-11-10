#include "editor_ui.hpp"

#include <plainroot/core/log.hpp>
#include <plainroot/i18n/i18n.h>
#include <plainroot/toolkit/toolkit.h>
#include <plainroot/ui/theme.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

class LoggingLifetime final {
 public:
  ~LoggingLifetime() { plainroot::core::logging::shutdown(); }
};

void usage() {
  std::puts(_("Usage: plainroot-editor [--font FONT_PATH] [FILE]"));
}

struct DeferredInitialOpen {
  plainroot::editor::EditorUi *ui = nullptr;
  plainroot_toolkit_application *application = nullptr;
  std::string path;
  std::thread worker;
};

void open_initial_path_on_application_thread(void *user_data) {
  auto *deferred = static_cast<DeferredInitialOpen *>(user_data);
  if (deferred != nullptr && deferred->ui != nullptr)
    deferred->ui->open_initial_path(deferred->path);
}

void open_initial_path_after_renderer_ready(
    void *user_data, plainroot_toolkit_window *) {
  auto *deferred = static_cast<DeferredInitialOpen *>(user_data);
  if (deferred == nullptr || deferred->ui == nullptr ||
      deferred->application == nullptr)
    return;
  try {
    deferred->worker = std::thread([deferred] {
      // Profiling can vary the settling delay to isolate window startup from
      // document-open work. Normal editor startup never uses this callback.
      const char *value =
          std::getenv("PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS");
      long delay_ms = 500;
      if (value != nullptr && value[0] != '\0') {
        char *end = nullptr;
        errno = 0;
        const long parsed = std::strtol(value, &end, 10);
        if (errno == 0 && end != value && *end == '\0' && parsed >= 0 &&
            parsed <= 5000) {
          delay_ms = parsed;
        } else {
          std::fprintf(stderr,
                       "plainroot-editor-profile: invalid deferred-open "
                       "delay; using 500 ms\n");
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
      const auto result = plainroot_toolkit_application_post_v1(
          deferred->application, open_initial_path_on_application_thread,
          deferred, nullptr);
      if (result != PLAINROOT_TOOLKIT_RESULT_OK)
        std::fprintf(stderr,
                     "plainroot-editor-profile: unable to post deferred open\n");
    });
  } catch (...) {
    std::fprintf(stderr,
                 "plainroot-editor-profile: unable to schedule deferred open\n");
  }
}

bool profile_deferred_open_enabled() {
  const char *value =
      std::getenv("PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN");
  return value != nullptr && value[0] != '\0' && value[0] != '0';
}

bool register_shortcuts(plainroot_toolkit_window* window,
                        plainroot::editor::EditorUi* ui) {
  struct Shortcut {
    const char* id;
    const char* description;
    std::uint32_t key;
    std::uint32_t modifiers;
  };
  const std::array<Shortcut, 10> definitions = {{
      {"new", _("Create a new document"), 'n', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"open", _("Open a document"), 'o', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"save", _("Save the document"), 's', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"save-as", _("Save the document to another path"), 's',
       PLAINROOT_TOOLKIT_SHORTCUT_CONTROL | PLAINROOT_TOOLKIT_SHORTCUT_SHIFT},
      {"undo", _("Undo the last edit"), 'z', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"redo", _("Redo the last edit"), 'y', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"find", _("Find text"), 'f', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"replace", _("Find and replace text"), 'h',
       PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"go-to-line", _("Go to a line"), 'g', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL},
      {"toggle-files", _("Toggle file navigation"), 'e',
       PLAINROOT_TOOLKIT_SHORTCUT_CONTROL | PLAINROOT_TOOLKIT_SHORTCUT_SHIFT},
  }};
  std::vector<plainroot_toolkit_shortcut_v1> shortcuts;
  shortcuts.reserve(definitions.size());
  for (const auto& definition : definitions) {
    plainroot_toolkit_shortcut_v1 shortcut{};
    shortcut.struct_size = sizeof(shortcut);
    shortcut.action_id = definition.id;
    shortcut.description = definition.description;
    shortcut.key = definition.key;
    shortcut.modifiers = definition.modifiers;
    shortcut.callback = plainroot::editor::EditorUi::shortcut_activated;
    shortcut.user_data = ui;
    shortcuts.push_back(shortcut);
  }
  return plainroot_toolkit_window_set_shortcuts_v1(
             window, shortcuts.data(), shortcuts.size()) ==
         PLAINROOT_TOOLKIT_RESULT_OK;
}

}  // namespace

int main(int argc, char** argv) {
  std::string logging_error;
  if (plainroot::core::logging::configure(
          {"plainroot-editor", PLAINROOT_LOG_LEVEL_INFO},
          &logging_error) != PLAINROOT_LOG_RESULT_OK) {
    std::fprintf(stderr, "plainroot-editor: %s\n", logging_error.c_str());
    return 1;
  }
  LoggingLifetime logging_lifetime;

  plainroot_i18n_options_v1 i18n_options{};
  i18n_options.struct_size = sizeof(i18n_options);
  i18n_options.fallback_language_tag = "en-US";
  std::array<char, 512> error_buffer{};
  if (plainroot_i18n_initialize_v1(&i18n_options, error_buffer.data(),
                                   error_buffer.size()) !=
          PLAINROOT_I18N_RESULT_OK ||
      plainroot_i18n_bind_domain_v1("plainroot-editor", nullptr,
                                    error_buffer.data(), error_buffer.size()) !=
          PLAINROOT_I18N_RESULT_OK) {
    std::fprintf(stderr, "plainroot-editor: %s\n", error_buffer.data());
    return 1;
  }

  std::string font_path;
  std::string initial_path;
  for (int index = 1; index < argc; ++index) {
    const std::string_view argument(argv[index]);
    if (argument == "--help" || argument == "-h") {
      usage();
      return 0;
    }
    if (argument == "--font" && index + 1 < argc) {
      font_path = argv[++index];
      continue;
    }
    if (!argument.empty() && argument.front() == '-') {
      usage();
      return 2;
    }
    if (!initial_path.empty()) {
      usage();
      return 2;
    }
    initial_path.assign(argument);
  }

  plainroot::editor::EditorUi ui;
  std::string error;
  if (!ui.initialize(font_path, plainroot_i18n_language_tag_v1(), &error)) {
    std::fprintf(stderr, "plainroot-editor: %s\n", error.c_str());
    return 1;
  }

  plainroot_toolkit_application_options_v1 application_options{};
  application_options.struct_size = sizeof(application_options);
  auto* application = plainroot_toolkit_application_create_v1(
      &application_options, error_buffer.data(), error_buffer.size());
  if (application == nullptr) {
    std::fprintf(stderr, "plainroot-editor: %s\n", error_buffer.data());
    return 1;
  }

  plainroot_toolkit_window_options_v1 window_options{};
  window_options.struct_size = sizeof(window_options);
  window_options.title = _("Plainroot Editor");
  window_options.app_id = "org.plainroot.Editor";
  window_options.initial_width = 1080;
  window_options.initial_height = 760;
  window_options.minimum_width = 390;
  window_options.minimum_height = 440;
  window_options.ui_context = ui.context();
  if (plainroot_ui_context_theme_color_v5(
          ui.context(), PLAINROOT_UI_COLOR_SURFACE_V3,
          window_options.clear_color) != PLAINROOT_UI_RESULT_OK) {
    std::fprintf(stderr, "%s\n", _("Unable to read the active theme."));
    plainroot_toolkit_application_destroy(application);
    return 1;
  }
  window_options.clear_color[3] = 1.0F;

  plainroot_toolkit_window* window = nullptr;
  if (plainroot_toolkit_window_create_v1(
          application, &window_options,
          plainroot::editor::EditorUi::close_requested, &ui, &window,
          error_buffer.data(), error_buffer.size()) !=
      PLAINROOT_TOOLKIT_RESULT_OK) {
    std::fprintf(stderr, "plainroot-editor: %s\n", error_buffer.data());
    plainroot_toolkit_application_destroy(application);
    return 1;
  }
  if (!ui.attach_window(window)) {
    std::fprintf(stderr, "%s\n", _("Unable to assemble the editor interface."));
    (void)plainroot_toolkit_window_destroy(window);
    plainroot_toolkit_application_destroy(application);
    return 1;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (plainroot_toolkit_window_set_presentation_callback_v1(
          window, plainroot::editor::EditorUi::presentation_feedback_received,
          &ui) != PLAINROOT_TOOLKIT_RESULT_OK) {
    std::fprintf(stderr, "%s\n", _("Unable to initialize the editor window."));
    (void)plainroot_toolkit_window_destroy(window);
    plainroot_toolkit_application_destroy(application);
    return 1;
  }
#endif
  if (!register_shortcuts(window, &ui)) {
    std::fprintf(stderr, "%s\n", _("Unable to register editor shortcuts."));
    (void)plainroot_toolkit_window_destroy(window);
    plainroot_toolkit_application_destroy(application);
    return 1;
  }
  if (!ui.initialize_file_operations(application, &error)) {
    std::fprintf(stderr, "plainroot-editor: %s\n", error.c_str());
    (void)plainroot_toolkit_window_destroy(window);
    plainroot_toolkit_application_destroy(application);
    return 1;
  }
  DeferredInitialOpen deferred_open{&ui, application, initial_path, {}};
  if (!initial_path.empty() && profile_deferred_open_enabled()) {
    if (plainroot_toolkit_window_set_ready_callback_v1(
            window, open_initial_path_after_renderer_ready,
            &deferred_open) != PLAINROOT_TOOLKIT_RESULT_OK) {
      std::fprintf(stderr, "%s\n", _("Unable to initialize the editor window."));
      ui.shutdown_file_operations();
      (void)plainroot_toolkit_window_destroy(window);
      plainroot_toolkit_application_destroy(application);
      return 1;
    }
  } else {
    ui.open_initial_path(initial_path);
  }

  const auto result = plainroot_toolkit_application_run_v1(
      application, error_buffer.data(), error_buffer.size());
  if (deferred_open.worker.joinable()) deferred_open.worker.join();
  if (result != PLAINROOT_TOOLKIT_RESULT_OK) {
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_ERROR, "application", error_buffer.data());
    std::fprintf(stderr, "plainroot-editor: %s\n", error_buffer.data());
  }
  ui.shutdown_file_operations();
  (void)plainroot_toolkit_window_destroy(window);
  plainroot_toolkit_application_destroy(application);
  return result == PLAINROOT_TOOLKIT_RESULT_OK ? 0 : 1;
}
