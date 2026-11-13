#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::DocumentSelection;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::LineWindowSeekInfo;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SessionUpdate;

struct RemoveFileOnExit final {
  std::filesystem::path path;
  ~RemoveFileOnExit() {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
  }
};

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool wait_for(LargeDocumentSession &session,
              const std::function<bool()> &predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) &&
        (update.source_failed || update.viewport_failed))
      return false;
    if (predicate()) return true;
    (void)session.wait_for_update(10ms);
  }
  return predicate();
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto path = std::filesystem::path(argv[1]) /
                    "large-document-line-seek.txt";
  const RemoveFileOnExit cleanup{path};
  std::string line(280 * 1024, 'a');
  const std::size_t combining_cluster_offset = line.size();
  line.append("e\xcc\x81");
  line.append(280 * 1024, 'b');
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(line.data(), static_cast<std::streamsize>(line.size()));
    output.put('\n');
    output << "following line\n";
    if (!output.good()) return 1;
  }

  LargeDocumentSession session(path.string(), nullptr, nullptr);
  if (!check(session.start(), "start the long-line session") ||
      !check(wait_for(session, [&] {
               const auto progress = session.progress();
               return session.viewport_ready() && progress.index_complete &&
                      progress.line_count_exact;
             }),
             "load the initial viewport and finish line indexing"))
    return 1;

  if (!check(session.viewport_lines().size() == 1 &&
                 session.viewport_lines().front().oversized &&
                 session.viewport_lines().front().byte_length == 0,
             "keep the initial oversized-line placeholder lightweight") ||
      !check(session.navigate_line_window(0, 0) == RequestStatus::queued &&
                 session.viewport_pending(),
             "load the first bounded window when entering a long line") ||
      !check(wait_for(session, [&] {
               const auto &lines = session.viewport_lines();
               return !session.viewport_pending() && !lines.empty() &&
                      lines.front().windowed;
             }),
             "load the first bounded window for the long line"))
    return 1;

  LineWindowSeekInfo info;
  if (!session.line_window_seek_info(&info)) {
    const auto progress = session.progress();
    std::cerr << "  indexed=" << progress.index_complete
              << " exact=" << progress.line_count_exact
              << " line_count=" << progress.known_line_starts
              << " viewport_lines=" << session.viewport_lines().size()
              << '\n';
    for (const auto &view_line : session.viewport_lines())
      std::cerr << "  line=" << view_line.line_number
                << " bytes=" << view_line.byte_length
                << " oversized=" << view_line.oversized
                << " windowed=" << view_line.windowed << '\n';
    return check(false,
                 "expose position metadata for the selected oversized line")
               ? 0
               : 1;
  }
  if (!check(info.line_number == 1 && info.byte_length == line.size(),
             "report the indexed line identity and exact byte length"))
    return 1;

  const std::uint64_t inside_combining_mark =
      combining_cluster_offset + 2;
  if (!check(session.seek_line_window(1, inside_combining_mark) ==
                 RequestStatus::queued &&
                 session.viewport_pending(),
             "queue a bounded read for an off-window seek"))
    return 1;
  if (!check(wait_for(session, [&] {
               DocumentSelection selection;
               return !session.viewport_pending() &&
                      session.document_selection(&selection) &&
                      selection.anchor == selection.cursor;
             }),
             "complete the off-window grapheme-safe seek"))
    return 1;

  DocumentSelection selection;
  if (!check(session.document_selection(&selection) &&
                 selection.cursor == combining_cluster_offset + 3,
             "snap a target inside a combining cluster to its nearest edge"))
    return 1;
  const auto &lines = session.viewport_lines();
  const auto line_window = std::find_if(
      lines.begin(), lines.end(), [](const auto &candidate) {
        return candidate.line_number == 1;
      });
  if (!check(line_window != lines.end() && line_window->windowed &&
                 line_window->utf8.size() <=
                     LargeDocumentSession::kMaximumEditableLineBytes,
             "keep the displayed line window bounded"))
    return 1;

  const std::uint64_t local_target = inside_combining_mark;
  if (!check(session.seek_line_window(1, local_target) ==
                 RequestStatus::queued &&
                 !session.viewport_pending(),
             "seek locally when the target is already in the loaded window") ||
      !check(session.document_selection(&selection) &&
                 selection.anchor == combining_cluster_offset + 3 &&
                 selection.cursor == combining_cluster_offset + 3,
             "snap a local seek inside a combining cluster without another read"))
    return 1;

  const std::uint64_t tail_target = line.size() - 2;
  if (!check(session.seek_line_window(1, tail_target) ==
                 RequestStatus::queued &&
                 session.viewport_pending(),
             "queue a seek near the end of the long line"))
    return 1;
  LineWindowSeekInfo pending_info;
  if (!check(session.line_window_seek_info(&pending_info) &&
                 pending_info.cursor_offset == tail_target,
             "report the requested position while its window loads") ||
      !check(wait_for(session, [&] {
               DocumentSelection current;
               return !session.viewport_pending() &&
                      session.document_selection(&current) &&
                      current.anchor == tail_target &&
                      current.cursor == tail_target;
             }),
             "load and select the requested tail position"))
    return 1;

  if (!check(session.line_window_seek_info(&info) &&
                 info.line_number == 1 && info.cursor_offset == tail_target,
             "report the active line position after seeking") ||
      !check(session.seek_line_window(1, line.size()) ==
                 RequestStatus::invalid_argument,
             "reject an offset at the line end") ||
      !check(session.seek_line_window(10000, 0) ==
                 RequestStatus::invalid_argument,
             "reject a line outside the current viewport"))
    return 1;

  session.stop();
  std::cout << "large-document line seek contract passed\n";
  return 0;
}
