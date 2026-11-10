#pragma once

#include <plainroot/toolkit/toolkit.h>

#include <memory>
#include <string>

namespace plainroot::editor {

class EditorUi;

class EditorInitialOpen final {
 public:
  EditorInitialOpen(EditorUi& ui,
                    plainroot_toolkit_application* application,
                    std::string path);
  ~EditorInitialOpen();

  EditorInitialOpen(const EditorInitialOpen&) = delete;
  EditorInitialOpen& operator=(const EditorInitialOpen&) = delete;

  plainroot_toolkit_result_v1 configure(plainroot_toolkit_window* window);
  void open_before_run();
  void join();

 private:
  struct State;
  static void window_ready(void* user_data,
                           plainroot_toolkit_window* window);
  static void perform_open(State& state);
  static void open_on_application_thread(void* user_data);
  static void presentation_feedback(
      void* user_data, plainroot_toolkit_window* window,
      const plainroot_toolkit_presentation_feedback_v1* feedback);

  std::unique_ptr<State> state_;
};

}  // namespace plainroot::editor
