#include "large_document_edit_demo.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <utility>

namespace plainroot::editor::prototype {
namespace {

bool wait_for_request(LargeDocumentSource &source, std::uint64_t request_id,
                      ViewCompletion *completion) {
  if (completion == nullptr)
    return false;
  while (source.wait_for_completion(std::chrono::seconds(30))) {
    ViewCompletion candidate;
    if (!source.take_completion(&candidate))
      continue;
    if (candidate.request_id != request_id)
      continue;
    *completion = std::move(candidate);
    return true;
  }
  return false;
}

bool await_edit(LargeDocumentSource &source, std::uint64_t request_id,
                ViewCompletion *completion) {
  if (!wait_for_request(source, request_id, completion)) {
    std::cerr << "edit demo timed out waiting for request " << request_id
              << '\n';
    return false;
  }
  if (completion->error != SourceError::none ||
      completion->edit.result != EditResult::applied) {
    std::cerr << "edit demo request " << request_id << " failed: "
              << edit_result_name(completion->edit.result) << '\n';
    return false;
  }
  std::cout << "edit request=" << request_id
            << " revision=" << completion->edit.document_revision
            << " bytes=" << completion->edit.document_bytes
            << " lines=" << completion->edit.line_count
            << " exact=" << (completion->edit.line_count_exact ? "yes" : "no")
            << " undoable=" << (completion->edit.undoable ? "yes" : "no")
            << '\n';
  return true;
}

} // namespace

bool run_edit_demo(LargeDocumentSource &source,
                   std::uint64_t initial_revision) {
  std::uint64_t request_id = 0;
  if (source.request_replace(0, 0, "probe\n", initial_revision,
                             &request_id) != RequestStatus::queued) {
    std::cerr << "edit demo could not queue replacement\n";
    return false;
  }
  ViewCompletion completion;
  if (!await_edit(source, request_id, &completion))
    return false;
  std::uint64_t revision = completion.edit.document_revision;

  if (source.request_undo(revision, &request_id) != RequestStatus::queued) {
    std::cerr << "edit demo could not queue undo\n";
    return false;
  }
  if (!await_edit(source, request_id, &completion))
    return false;
  revision = completion.edit.document_revision;

  if (source.request_redo(revision, &request_id) != RequestStatus::queued) {
    std::cerr << "edit demo could not queue redo\n";
    return false;
  }
  if (!await_edit(source, request_id, &completion))
    return false;
  revision = completion.edit.document_revision;

  const std::uint64_t end_offset = completion.edit.document_bytes;
  if (source.request_replace(end_offset, 0, "tail\n", revision,
                             &request_id) != RequestStatus::queued) {
    std::cerr << "edit demo could not queue end insertion\n";
    return false;
  }
  if (!await_edit(source, request_id, &completion))
    return false;
  revision = completion.edit.document_revision;

  if (source.request_undo(revision, &request_id) != RequestStatus::queued) {
    std::cerr << "edit demo could not queue end insertion undo\n";
    return false;
  }
  if (!await_edit(source, request_id, &completion))
    return false;
  revision = completion.edit.document_revision;

  if (source.request_redo(revision, &request_id) != RequestStatus::queued) {
    std::cerr << "edit demo could not queue end insertion redo\n";
    return false;
  }
  if (!await_edit(source, request_id, &completion))
    return false;
  revision = completion.edit.document_revision;

  const SourceProgress progress = source.progress();
  const std::uint64_t line_count = std::max<std::uint64_t>(1,
                                                           progress.known_line_starts);
  const std::uint32_t requested_lines = static_cast<std::uint32_t>(
      std::min<std::uint64_t>(8, line_count));
  if (source.request_lines(1, requested_lines, revision, &request_id) !=
      RequestStatus::queued) {
    std::cerr << "edit demo could not queue edited viewport\n";
    return false;
  }
  if (!wait_for_request(source, request_id, &completion) ||
      completion.error != SourceError::none) {
    std::cerr << "edit demo could not read the edited viewport\n";
    return false;
  }
  std::cout << "edited viewport revision=" << completion.document_revision
            << " lines=" << completion.lines.size()
            << " line-count=" << completion.known_line_starts
            << " exact=" << (completion.line_count_exact ? "yes" : "no")
            << " first-line-bytes="
            << (completion.lines.empty() ? 0 : completion.lines.front().byte_length)
            << '\n';
  for (const auto &line : completion.lines)
    std::cout << "  line=" << line.line_number
              << " document-byte-offset=" << line.document_byte_offset
              << " utf8-bytes=" << line.byte_length
              << " oversized=" << (line.oversized ? "yes" : "no")
              << (line.oversized ? " (metadata only)" : "") << '\n';
  return true;
}

} // namespace plainroot::editor::prototype
