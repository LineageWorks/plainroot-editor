#include "large_document_session_prototype.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SessionUpdate;

bool wait_for(LargeDocumentSession& session, const std::string& expected) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.source_failed) return false;
    if (!session.operation_pending() && !session.viewport_pending() &&
        session.viewport_text() == expected)
      return true;
    (void)session.wait_for_update(10ms);
  }
  return !session.operation_pending() && !session.viewport_pending() &&
         session.viewport_text() == expected;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::filesystem::path path =
      std::filesystem::path(argv[1]) / "large-document-burst.txt";
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    for (int line = 0; line < 80; ++line)
      output << "row " << line << " burst input remains ordered\n";
    if (!output.good()) return 1;
  }

  LargeDocumentSession session(path.string(), nullptr, nullptr);
  if (!session.start()) return 1;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline &&
         !session.viewport_ready()) {
    SessionUpdate update;
    if (session.take_update(&update) && update.source_failed) return 1;
    (void)session.wait_for_update(10ms);
  }
  if (!session.viewport_ready()) {
    std::cerr << "initial viewport did not load\n";
    return 1;
  }

  const std::string original = session.viewport_text();
  std::string first = original;
  first[0] = 'R';
  std::string second = first;
  second[1] = 'O';
  std::string final = second;
  final[2] = 'W';
  constexpr plainroot::editor::Selection selection{3, 3};

  if (session.replace_view(first, {1, 1}) != RequestStatus::queued ||
      !session.operation_pending() || !session.can_accept_view_edits()) {
    std::cerr << "first viewport edit was not accepted\n";
    return 1;
  }
  if (session.replace_view(second, {2, 2}) != RequestStatus::queued ||
      session.replace_view(final, selection) != RequestStatus::queued) {
    std::cerr << "rapid viewport edits were not coalesced\n";
    return 1;
  }
  if (!session.operation_pending() || !session.can_accept_view_edits() ||
      session.navigate_lines(1) != RequestStatus::queue_full) {
    std::cerr << "pending edit did not preserve its input viewport\n";
    return 1;
  }

  const auto memory = session.memory_profile();
  if (memory.pending_edit_text_capacity_bytes < final.size()) {
    std::cerr << "deferred viewport text is missing from memory accounting\n";
    return 1;
  }

  if (!wait_for(session, final) || !session.dirty() ||
      session.selection().anchor != selection.anchor ||
      session.selection().cursor != selection.cursor) {
    std::cerr << "coalesced rapid edits were lost or applied out of order\n";
    return 1;
  }

  session.stop();
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  std::cout << "large-document burst edit contract passed\n";
  return 0;
}
