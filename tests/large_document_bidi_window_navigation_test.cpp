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
  ok =
      check(ok && session.navigate_line_window_horizontal(
                      0, expected_backward_key_right, paragraph_rtl) ==
                      RequestStatus::queued,
            "physical key at the start requests the previous logical window") &&
      check(wait_for(session,
                     [&] {
                       const auto &lines = session.viewport_lines();
                       return !session.viewport_pending() &&
                              lines.size() == 1 && lines[0].windowed &&
                              lines[0].window_offset < second_offset &&
                              lines[0].source_bidi_window_resolved;
                     }),
            "loads the previous resolved bidi window");
  session.stop();
  return ok;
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
  std::string ltr_with_rtl_run = "ab";
  ltr_with_rtl_run.reserve(2 + 2 * 140000);
  for (std::size_t index = 0; index < 140000; ++index)
    ltr_with_rtl_run.append(hebrew_letter);

  std::string rtl_with_ltr_run = "\xd7\x90\xd7\x91";
  rtl_with_ltr_run.append(280000, 'a');

  std::string ltr_transition = "ab";
  for (std::size_t index = 0; index < 3071; ++index)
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
  return ltr_rtl_ok && rtl_ltr_ok && transition_ok ? 0 : 1;
}
