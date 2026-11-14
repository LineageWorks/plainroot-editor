#include "large_document_session_prototype.hpp"
#include "large_document_grapheme.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::DocumentSelection;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SessionUpdate;
using plainroot::editor::prototype::ViewLine;

struct RemoveFixture final {
  explicit RemoveFixture(std::filesystem::path value)
      : path(std::move(value)) {}
  ~RemoveFixture() {
    std::error_code error;
    std::filesystem::remove(path, error);
  }

  std::filesystem::path path;
};

bool check(bool condition, std::string_view message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool wait_for(LargeDocumentSession &session,
              const std::function<bool()> &predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    while (session.take_update(&update)) {
      if (update.source_failed)
        return false;
    }
    if (predicate())
      return true;
    (void)session.wait_for_update(10ms);
  }
  return predicate();
}

bool write_fixture(const std::filesystem::path &path,
                   std::string_view contents) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
  output.close();
  return output.good();
}

bool run_case(const std::filesystem::path &directory, std::string_view name,
              std::string_view contents, bool paragraph_rtl,
              bool expected_forward_key_right, bool expected_backward_key_right,
              bool expected_same_parity_at_forward_edge,
              bool expected_same_parity_at_backward_edge) {
  const std::filesystem::path path = directory / (std::string(name) + ".txt");
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path, contents), "writes the bidi window fixture"))
    return false;

  LargeDocumentSession session(path.string(), nullptr, nullptr);
  if (!check(session.start(), "starts the large-document source") ||
      !check(wait_for(session,
                      [&] {
                        return session.viewport_ready() &&
                               !session.viewport_pending() &&
                               session.progress().index_complete;
                      }),
             "indexes the bidi fixture")) {
    session.stop();
    return false;
  }

  session.set_selection({0, 0});
  if (!check(session.navigate_line_window(0, 0) == RequestStatus::queued,
             "requests the first source window") ||
      !wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() && lines.size() == 1 &&
               lines[0].windowed && lines[0].source_bidi_window_resolved;
      })) {
    const auto &lines = session.viewport_lines();
    std::cerr << "first window state: pending=" << session.viewport_pending()
              << " bidi_pending=" << session.source_bidi_refinement_pending()
              << " lines=" << lines.size();
    if (!lines.empty())
      std::cerr << " windowed=" << lines[0].windowed
                << " byte_length=" << lines[0].byte_length
                << " window_offset=" << lines[0].window_offset
                << " complete_context="
                << lines[0].shaping_context_is_complete_paragraph << " summary="
                << static_cast<int>(lines[0].paragraph_summary.kind)
                << " bidi_resolved=" << lines[0].source_bidi_window_resolved
                << " bidi_cancelled="
                << lines[0].source_bidi_analysis_cancelled;
    std::cerr << '\n';
    if (session.progress().failed)
      std::cerr << "source failed: error="
                << static_cast<int>(session.progress().error) << '\n';
    std::cerr << "FAIL: loads resolved bidi data for the first window\n";
    session.stop();
    return false;
  }

  const ViewLine first = session.viewport_lines()[0];
  const auto first_last_run =
      std::max_element(first.source_bidi_visual_runs.begin(),
                       first.source_bidi_visual_runs.end(),
                       [](const auto &left, const auto &right) {
                         return left.byte_end < right.byte_end;
                       });
  bool ok = check(session.paragraph_is_rtl_at(0, false) == paragraph_rtl,
                  "uses the indexed paragraph base direction") &&
            check(!first.source_bidi_visual_runs.empty() &&
                      first.source_bidi_has_following_level &&
                      first_last_run->byte_end ==
                          first.window_offset + first.utf8.size(),
                  "resolves the logical end run and its hidden neighbor");
  if (ok) {
    const bool same_parity = ((first_last_run->resolved_level ^
                               first.source_bidi_following_resolved_level) &
                              1U) == 0;
    ok = check(same_parity == expected_same_parity_at_forward_edge,
               "fixture has the expected direction relation at its end");
  }
  if (!ok) {
    session.stop();
    return false;
  }

  const std::size_t first_window_end = session.viewport_text().size();
  const std::uint64_t first_offset = first.window_offset;
  const std::uint64_t boundary_document_offset =
      first.document_byte_offset + first.window_offset + first.utf8.size();
  session.set_selection({first_window_end, first_window_end});
  DocumentSelection selection_before_crossing{};
  ok = check(session.document_selection(&selection_before_crossing) &&
                 selection_before_crossing.anchor ==
                     boundary_document_offset &&
                 selection_before_crossing.cursor ==
                     boundary_document_offset,
             "maps the long-line window edge to its document byte offset") &&
       ok;
  if (!ok) {
    session.stop();
    return false;
  }
  if (boundary_document_offset >= contents.size()) {
    session.stop();
    (void)check(false, "the bidi window edge has a following grapheme");
    return false;
  }
  const bool edge_rtl = expected_same_parity_at_forward_edge
      ? (first_last_run->resolved_level & 1U) != 0
      : paragraph_rtl;
  const int logical_step = expected_forward_key_right != edge_rtl ? 1 : -1;
  ok = check(logical_step == 1,
             "fixture crosses the forward window edge in logical order") &&
       ok;
  std::size_t expected_cursor_offset = 0;
  ok = check(plainroot::editor::prototype::detail::adjacent_grapheme_boundary(
                 contents, static_cast<std::size_t>(boundary_document_offset),
                 logical_step, &expected_cursor_offset),
             "finds the next complete grapheme in the full fixture") && ok;
  if (!ok) {
    session.stop();
    return false;
  }
  if (!check(session.navigate_line_window_horizontal(
                 first_window_end, expected_forward_key_right, paragraph_rtl,
                 true) == RequestStatus::queued,
             "Shift plus horizontal navigation requests the next window") ||
      !check(wait_for(session,
                      [&] {
                        const auto &lines = session.viewport_lines();
                        return !session.viewport_pending() &&
                               lines.size() == 1 && lines[0].windowed &&
                               lines[0].window_offset > first_offset &&
                               lines[0].source_bidi_window_resolved;
                      }),
             "loads the next resolved bidi window")) {
    session.stop();
    return false;
  }

  DocumentSelection selection_after_crossing{};
  ok = check(session.document_selection(&selection_after_crossing) &&
                 selection_after_crossing.anchor ==
                     boundary_document_offset &&
                 selection_after_crossing.cursor ==
                     expected_cursor_offset,
             "extends the document selection by one grapheme across the "
             "bidi window boundary") &&
       ok;

  const ViewLine second = session.viewport_lines()[0];
  const auto second_first_run =
      std::min_element(second.source_bidi_visual_runs.begin(),
                       second.source_bidi_visual_runs.end(),
                       [](const auto &left, const auto &right) {
                         return left.byte_start < right.byte_start;
                       });
  ok = check(!second.source_bidi_visual_runs.empty() &&
                 second.source_bidi_has_preceding_level &&
                 second_first_run->byte_start == second.window_offset,
             "resolves the logical start run and its hidden neighbor");
  if (ok) {
    const bool same_parity = ((second_first_run->resolved_level ^
                               second.source_bidi_preceding_resolved_level) &
                              1U) == 0;
    ok = check(same_parity == expected_same_parity_at_backward_edge,
               "fixture has the expected direction relation at its start");
  }

  const std::uint64_t second_offset = second.window_offset;
  session.set_selection({0, 0});
  const bool previous_requested =
      session.navigate_line_window_horizontal(
          0, expected_backward_key_right, paragraph_rtl) ==
      RequestStatus::queued;
  const bool previous_loaded = previous_requested && wait_for(session, [&] {
    const auto &lines = session.viewport_lines();
    return !session.viewport_pending() && lines.size() == 1 &&
           lines[0].windowed && lines[0].window_offset < second_offset &&
           lines[0].source_bidi_window_resolved;
  });
  if (!previous_loaded) {
    const auto &lines = session.viewport_lines();
    std::cerr << "previous window state: requested=" << previous_requested
              << " pending=" << session.viewport_pending()
              << " lines=" << lines.size();
    if (!lines.empty())
      std::cerr << " windowed=" << lines[0].windowed
                << " byte_length=" << lines[0].byte_length
                << " window_offset=" << lines[0].window_offset
                << " bidi_resolved="
                << lines[0].source_bidi_window_resolved
                << " global_navigation="
                << lines[0].source_bidi_global_navigation_resolved;
    std::cerr << '\n';
  }
  ok = check(ok && previous_requested,
             "physical key at the start requests the previous logical window") &&
       check(previous_loaded, "loads the previous resolved bidi window");
  session.stop();
  return ok;
}

bool run_global_visual_jump_case(const std::filesystem::path &directory,
                                 std::string_view hebrew_letter) {
  constexpr std::size_t kWindowBytes = LargeDocumentSource::kMaximumLineBytes;
  std::string contents = "ab";
  contents.reserve(kWindowBytes + 4 + 280000);
  const std::size_t rtl_letters =
      (kWindowBytes - contents.size()) / hebrew_letter.size();
  for (std::size_t index = 0; index < rtl_letters; ++index)
    contents.append(hebrew_letter);
  contents += "tail";
  contents.append(280000, 'x');

  const std::filesystem::path path = directory / "global-visual-jump.txt";
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path, contents),
             "writes the global visual-order fixture"))
    return false;

  LargeDocumentSession session(path.string(), nullptr, nullptr);
  if (!check(session.start(), "starts the global visual-order source") ||
      !check(wait_for(session, [&] {
        return session.viewport_ready() && !session.viewport_pending() &&
               session.progress().index_complete;
      }), "indexes the global visual-order fixture")) {
    session.stop();
    return false;
  }

  session.set_selection({0, 0});
  if (!check(session.navigate_line_window(0, 0) == RequestStatus::queued,
             "requests the first global visual-order window") ||
      !check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() && lines.size() == 1 &&
               lines[0].windowed && lines[0].source_bidi_window_resolved;
      }), "loads resolved bidi runs for the first window")) {
    session.stop();
    return false;
  }

  if (!check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return lines.size() == 1 &&
               lines[0].source_bidi_global_navigation_resolved;
      }), "builds global visual-order links in the worker")) {
    session.stop();
    return false;
  }

  const ViewLine &first = session.viewport_lines()[0];
  const auto hebrew_run = std::find_if(
      first.source_bidi_navigation_runs.begin(),
      first.source_bidi_navigation_runs.end(),
      [](const auto &run) { return run.window_byte_start == 2; });
  bool ok = check(first.window_offset == 0 &&
                      first.utf8.size() == kWindowBytes,
                  "the first window ends at the RTL-to-LTR source boundary") &&
            check(hebrew_run != first.source_bidi_navigation_runs.end() &&
                      hebrew_run->current.direction ==
                          PLAINROOT_RENDER_TEXT_RTL &&
                      hebrew_run->has_next &&
                      hebrew_run->next.byte_start == kWindowBytes &&
                      hebrew_run->next.direction ==
                          PLAINROOT_RENDER_TEXT_LTR,
                  "the RTL run links to its visually adjacent LTR run");
  if (!ok) {
    session.stop();
    return false;
  }

  session.set_selection({2, 2},
                        PLAINROOT_RENDER_TEXT_CARET_AFFINITY_LEADING,
                        PLAINROOT_RENDER_TEXT_CARET_AFFINITY_LEADING);
  if (!check(session.navigate_line_window_horizontal(2, true, false) ==
                 RequestStatus::queued,
             "right-arrow navigation requests the off-window visual run") ||
      !check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() && lines.size() == 1 &&
               lines[0].windowed &&
               lines[0].window_offset <= kWindowBytes &&
               kWindowBytes <= lines[0].window_offset + lines[0].utf8.size();
      }), "loads the visually adjacent source window")) {
    session.stop();
    return false;
  }

  DocumentSelection selection{};
  ok = check(session.document_selection(&selection) &&
                 selection.anchor == kWindowBytes &&
                 selection.cursor == kWindowBytes,
             "places the caret at the neighboring LTR run's entry edge");
  session.stop();
  return ok;
}

bool run_latest_window_visual_index_case(
    const std::filesystem::path &directory, std::string_view hebrew_letter) {
  constexpr std::size_t kWindowBytes = LargeDocumentSource::kMaximumLineBytes;
  constexpr std::size_t kBidiTransitions = 90000;
  constexpr std::uint64_t kLongLtrTailBytes = 2ULL * 1024ULL * 1024ULL;
  constexpr std::uint64_t kNextWindowOffset = 700ULL * 1024ULL;
  std::string contents;
  contents.reserve(kWindowBytes + kBidiTransitions * 3 +
                   static_cast<std::size_t>(kLongLtrTailBytes));
  contents.append(kWindowBytes, 'x');
  for (std::size_t index = 0; index < kBidiTransitions; ++index) {
    contents.append(hebrew_letter);
    contents.push_back('x');
  }
  contents.append(static_cast<std::size_t>(kLongLtrTailBytes), 'x');

  const std::filesystem::path path =
      directory / "latest-window-visual-index.txt";
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path, contents),
             "writes the latest-window visual-index fixture"))
    return false;

  LargeDocumentSession session(path.string(), nullptr, nullptr);
  if (!check(session.start(), "starts the latest-window visual-index source") ||
      !check(wait_for(session, [&] {
        return session.viewport_ready() && !session.viewport_pending() &&
               session.progress().index_complete;
      }), "indexes the latest-window visual-index fixture")) {
    session.stop();
    return false;
  }

  session.set_selection({0, 0});
  if (!check(session.navigate_line_window(0, 0) == RequestStatus::queued,
             "requests the first window before global bidi indexing") ||
      !check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() && lines.size() == 1 &&
               lines[0].windowed && lines[0].source_bidi_window_resolved;
      }), "resolves local bidi data for the first window")) {
    session.stop();
    return false;
  }

  const auto &first_lines = session.viewport_lines();
  if (!check(!first_lines[0].source_bidi_global_navigation_resolved,
             "the global visual index is still building before window change")) {
    session.stop();
    return false;
  }

  if (!check(session.seek_line_window(1, kNextWindowOffset) ==
                 RequestStatus::queued,
             "moves to a newer window while global bidi indexing runs") ||
      !check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() && lines.size() == 1 &&
               lines[0].windowed &&
               lines[0].window_offset <= kNextWindowOffset &&
               kNextWindowOffset <=
                   lines[0].window_offset + lines[0].utf8.size() &&
               lines[0].source_bidi_window_resolved;
      }), "loads local bidi data for the newer window")) {
    session.stop();
    return false;
  }

  const bool resolved = wait_for(session, [&] {
    const auto &lines = session.viewport_lines();
    return lines.size() == 1 && lines[0].windowed &&
           lines[0].window_offset <= kNextWindowOffset &&
           kNextWindowOffset <=
               lines[0].window_offset + lines[0].utf8.size() &&
           lines[0].source_bidi_global_navigation_resolved;
  });
  const auto &latest_lines = session.viewport_lines();
  const bool ok =
      check(resolved,
            "attaches global visual links to the most recently requested window") &&
      check(latest_lines.size() == 1 && latest_lines[0].windowed &&
                latest_lines[0].window_offset <= kNextWindowOffset &&
                kNextWindowOffset <=
                    latest_lines[0].window_offset +
                        latest_lines[0].utf8.size(),
            "keeps the newer window visible when the global index completes");
  session.stop();
  return ok;
}

bool run_terminal_visual_index_case(
    const std::filesystem::path &directory, std::string_view hebrew_letter) {
  constexpr std::size_t kBidiPairs = 100000;
  constexpr std::size_t kVisualIndexLimitBytes = 64;
  std::string contents;
  contents.reserve(kBidiPairs * (1 + hebrew_letter.size()));
  for (std::size_t index = 0; index < kBidiPairs; ++index) {
    contents.push_back('a');
    contents.append(hebrew_letter);
  }

  const std::filesystem::path path =
      directory / "terminal-visual-index.txt";
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path, contents),
             "writes the terminal visual-index fixture"))
    return false;

  LargeDocumentSession session(path.string(), nullptr, nullptr,
                               kVisualIndexLimitBytes);
  if (!check(session.start(), "starts the terminal visual-index source") ||
      !check(wait_for(session, [&] {
        return session.viewport_ready() && !session.viewport_pending() &&
               session.progress().index_complete;
      }), "indexes the terminal visual-index fixture")) {
    session.stop();
    return false;
  }

  session.set_selection({0, 0});
  if (!check(session.navigate_line_window(0, 0) == RequestStatus::queued,
             "requests a local window before global-index exhaustion") ||
      !check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() &&
               !session.source_bidi_refinement_pending() &&
               lines.size() == 1 &&
               lines[0].windowed && lines[0].source_bidi_window_resolved &&
               lines[0].source_bidi_global_navigation_terminal();
      }), "settles the global index failure while preserving local bidi")) {
    session.stop();
    return false;
  }

  const auto &first_lines = session.viewport_lines();
  if (!check(first_lines[0].source_bidi_global_navigation_status ==
                 PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_RESOURCE_LIMIT,
             "reports the visual-index resource limit") ||
      !check(!first_lines[0].source_bidi_visual_runs.empty(),
             "keeps local visual runs after global-index exhaustion")) {
    session.stop();
    return false;
  }

  const std::size_t first_window_end = first_lines[0].utf8.size();
  session.set_selection({first_window_end, first_window_end},
                        PLAINROOT_RENDER_TEXT_CARET_AFFINITY_TRAILING,
                        PLAINROOT_RENDER_TEXT_CARET_AFFINITY_TRAILING);
  if (!check(session.navigate_line_window_horizontal(first_window_end, true,
                                                     false) ==
                 RequestStatus::queued,
             "crosses the mixed-direction window edge without global links") ||
      !check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() &&
               !session.source_bidi_refinement_pending() &&
               lines.size() == 1 && lines[0].windowed &&
               lines[0].window_offset >= first_window_end &&
               lines[0].source_bidi_window_resolved &&
               lines[0].source_bidi_global_navigation_terminal();
      }), "uses the local edge context and settles the next window")) {
    session.stop();
    return false;
  }

  constexpr std::uint64_t kNextWindowOffset = 64ULL * 1024ULL;
  if (!check(session.seek_line_window(1, kNextWindowOffset) ==
                 RequestStatus::queued,
             "requests another window after terminal index exhaustion") ||
      !check(wait_for(session, [&] {
        const auto &lines = session.viewport_lines();
        return !session.viewport_pending() &&
               !session.source_bidi_refinement_pending() &&
               lines.size() == 1 &&
               lines[0].windowed &&
               lines[0].window_offset <= kNextWindowOffset &&
               kNextWindowOffset <=
                   lines[0].window_offset + lines[0].utf8.size() &&
               lines[0].source_bidi_window_resolved &&
               lines[0].source_bidi_global_navigation_terminal();
      }), "uses local bidi fallback for later windows without requeue loops")) {
    session.stop();
    return false;
  }

  session.stop();
  return true;
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  const std::filesystem::path directory(argv[1]);
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    std::cerr << "FAIL: create the fixture directory: " << error.message()
              << '\n';
    return 1;
  }

  constexpr std::string_view hebrew_letter = "\xd7\x90";
  constexpr std::size_t kWindowBytes = LargeDocumentSource::kMaximumLineBytes;
  std::string ltr_with_rtl_run = "ab";
  ltr_with_rtl_run.reserve(2 + 2 * 140000);
  for (std::size_t index = 0; index < 140000; ++index)
    ltr_with_rtl_run.append(hebrew_letter);

  std::string rtl_with_ltr_run = "\xd7\x90\xd7\x91";
  rtl_with_ltr_run.append(280000, 'a');

  std::string ltr_transition = "ab";
  const std::size_t transition_rtl_letters =
      (kWindowBytes - ltr_transition.size()) / hebrew_letter.size();
  for (std::size_t index = 0; index < transition_rtl_letters; ++index)
    ltr_transition.append(hebrew_letter);
  ltr_transition += "tail";
  ltr_transition.append(280000, 'x');

  const bool ltr_rtl_ok =
      run_case(directory, "ltr-base-rtl-run", ltr_with_rtl_run, false, false,
               true, true, true);
  const bool rtl_ltr_ok =
      run_case(directory, "rtl-base-ltr-run", rtl_with_ltr_run, true, true,
               false, true, true);
  const bool transition_ok =
      run_case(directory, "ltr-rtl-to-ltr-transition", ltr_transition, false,
               true, false, false, false);
  const bool global_visual_jump_ok =
      run_global_visual_jump_case(directory, hebrew_letter);
  const bool latest_window_visual_index_ok =
      run_latest_window_visual_index_case(directory, hebrew_letter);
  const bool terminal_visual_index_ok =
      run_terminal_visual_index_case(directory, hebrew_letter);
  return ltr_rtl_ok && rtl_ltr_ok && transition_ok && global_visual_jump_ok
                 && latest_window_visual_index_ok && terminal_visual_index_ok
             ? 0
             : 1;
}
