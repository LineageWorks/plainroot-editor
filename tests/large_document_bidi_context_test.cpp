#include "large_document_source_prototype.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::ParagraphSummaryKind;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

bool wait_for_request(LargeDocumentSource &source, std::uint64_t request_id,
                      ViewCompletion *result) {
  if (result == nullptr)
    return false;
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion)) {
      if (completion.request_id == request_id) {
        *result = std::move(completion);
        return true;
      }
    }
  }
  return false;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "expected a scratch directory\n";
    return 1;
  }
  const std::filesystem::path path =
      std::filesystem::path(argv[1]) / "large-document-bidi-context.txt";
  constexpr std::string_view alef = "\xd8\xa7";
  constexpr std::string_view target_prefix = "\xd8\xa8 12.";
  constexpr std::string_view repeated_paragraph =
      "\xd8\xa8 12.3% \xd8\xaa 45, \xd8\xab - 67! \xd9\xa6\xd9\xa7 ";
  const std::size_t filler_bytes =
      LargeDocumentSource::kMaximumLineBytes - target_prefix.size();
  if (filler_bytes % alef.size() != 0) {
    std::cerr << "window byte limit does not align with the fixture prefix\n";
    return 1;
  }

  std::string document;
  document.reserve(220 * 1024);
  for (std::size_t index = 0; index < filler_bytes / alef.size(); ++index)
    document.append(alef);
  document.append(target_prefix);
  document.append("3% \xd8\xaa 45, \xd8\xab - 67! \xd9\xa6\xd9\xa7 ");
  while (document.size() < 220 * 1024)
    document.append(repeated_paragraph);
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(document.data(), static_cast<std::streamsize>(document.size()));
    if (!output.good()) {
      std::cerr << "could not write bidi context fixture\n";
      return 1;
    }
  }

  LargeDocumentSource source(path.string());
  if (!source.start() || !source.wait_for_index(15s) ||
      !source.progress().index_complete) {
    std::cerr << "could not index bidi context fixture\n";
    source.stop();
    return 1;
  }
  std::uint64_t request_id = 0;
  if (source.request_line_window(1, 1, 1, 0, 1, &request_id) !=
          RequestStatus::queued) {
    std::cerr << "could not request first bidi context window\n";
    source.stop();
    return 1;
  }
  ViewCompletion completion;
  const bool completed = wait_for_request(source, request_id, &completion);
  source.stop();
  if (!completed || completion.error != SourceError::none ||
      completion.lines.size() != 1) {
    std::cerr << "could not read first bidi context window\n";
    return 1;
  }

  const auto &line = completion.lines.front();
  const std::size_t item_end = line.shaping_context_item_offset +
                               line.utf8.size();
  const bool carries_following_digit =
      item_end < line.shaping_context_utf8.size() &&
      line.shaping_context_utf8[item_end] == '3';
  const bool ok =
      line.windowed && line.window_offset == 0 &&
      line.utf8.size() == LargeDocumentSource::kMaximumLineBytes &&
      line.utf8.ends_with('.') &&
      line.paragraph_summary.kind == ParagraphSummaryKind::uniform_unicode &&
      !line.shaping_context_is_complete_paragraph &&
      line.shaping_context_utf8.size() <= 160 * 1024 &&
      item_end <= line.shaping_context_utf8.size() &&
      std::string_view(line.shaping_context_utf8)
              .substr(line.shaping_context_item_offset, line.utf8.size()) ==
          line.utf8 &&
      carries_following_digit;
  if (!ok)
    std::cerr << "bounded editor context did not retain the full decimal "
                 "separator sequence across the viewport boundary\n";
  return ok ? 0 : 1;
}
