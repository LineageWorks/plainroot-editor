#pragma once

#include "document.hpp"

#include <plainroot/toolkit/toolkit.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace plainroot::editor {

class EditorUi final {
 public:
  explicit EditorUi(Document* document) : document_(document) {}
  ~EditorUi();
  EditorUi(const EditorUi&) = delete;
  EditorUi& operator=(const EditorUi&) = delete;

  bool initialize(const std::string& font_path, const char* language_tag,
                  std::string* error);
  plainroot_ui_context* context() const { return context_; }
  void attach_window(plainroot_toolkit_window* window) { window_ = window; }
  void open_initial_path(const std::string& path);

  static void shortcut_activated(void* user_data,
                                 plainroot_toolkit_application* application,
                                 plainroot_toolkit_window* window,
                                 const char* action_id);
  static int close_requested(void* user_data,
                             plainroot_toolkit_window* window);

 private:
  enum class PromptKind { none, open, save_as, go_to_line };

  static void button_activated(void* user_data, plainroot_ui_widget* widget);
  static void text_changed(void* user_data, plainroot_ui_widget* widget);

  bool build(std::string* error);
  bool build_prompt_dialog(std::string* error);
  bool build_find_dialog(std::string* error);
  bool append(plainroot_ui_widget* parent, plainroot_ui_widget* child,
              std::string* error);
  plainroot_ui_widget* make_button(const char* label,
                                   std::string* error);
  void activate_button(plainroot_ui_widget* widget);
  void handle_shortcut(const char* action_id);
  void set_status(const char* message);
  void update_title();
  void update_status_position();
  void sync_text_area();

  void show_prompt(PromptKind kind);
  void accept_prompt();
  void submit_open_path(std::string path);
  void save_to(std::string path, bool overwrite_external);
  void save(bool save_as);
  void report_file_error(plainroot_core_fs_result_v1 result,
                         const char* operation);

  void show_find_dialog();
  void find_next();
  void replace_current();
  void replace_all();
  void go_to_line();

  Document* document_ = nullptr;
  plainroot_toolkit_window* window_ = nullptr;
  plainroot_ui_context* context_ = nullptr;
  plainroot_toolkit_app_bar* app_bar_ = nullptr;
  plainroot_ui_widget* text_area_ = nullptr;
  plainroot_ui_widget* status_label_ = nullptr;
  plainroot_ui_widget* new_button_ = nullptr;
  plainroot_ui_widget* open_button_ = nullptr;
  plainroot_ui_widget* save_button_ = nullptr;
  plainroot_ui_widget* save_as_button_ = nullptr;
  plainroot_ui_widget* undo_button_ = nullptr;
  plainroot_ui_widget* redo_button_ = nullptr;
  plainroot_ui_widget* find_button_ = nullptr;
  plainroot_ui_widget* go_to_line_button_ = nullptr;
  plainroot_ui_widget* revert_button_ = nullptr;

  plainroot_ui_widget* prompt_dialog_ = nullptr;
  plainroot_ui_widget* prompt_title_ = nullptr;
  plainroot_ui_widget* prompt_field_ = nullptr;
  plainroot_ui_widget* prompt_accept_button_ = nullptr;
  plainroot_ui_widget* prompt_cancel_button_ = nullptr;
  PromptKind prompt_kind_ = PromptKind::none;

  plainroot_ui_widget* find_dialog_ = nullptr;
  plainroot_ui_widget* find_field_ = nullptr;
  plainroot_ui_widget* replace_field_ = nullptr;
  plainroot_ui_widget* find_next_button_ = nullptr;
  plainroot_ui_widget* replace_current_button_ = nullptr;
  plainroot_ui_widget* replace_all_button_ = nullptr;
  plainroot_ui_widget* find_close_button_ = nullptr;

  std::uint32_t text_direction_ = PLAINROOT_UI_TEXT_LTR;
  std::string pending_overwrite_path_;
  bool syncing_text_ = false;
};

}  // namespace plainroot::editor
