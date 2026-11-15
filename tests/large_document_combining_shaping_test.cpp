#include "large_document_source_prototype.hpp"

#include <plainroot/render/text.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::ParagraphSummaryKind;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::ViewCompletion;
using plainroot::editor::prototype::ViewLine;

struct RenderContextDeleter final {
  void operator()(plainroot_render_text_context *context) const {
    plainroot_render_text_context_destroy(context);
  }
};

struct RenderLayoutDeleter final {
  void operator()(plainroot_render_text_layout *layout) const {
    plainroot_render_text_layout_destroy(layout);
  }
};

using RenderContext =
    std::shared_ptr<plainroot_render_text_context>;
using RenderLayout =
    std::unique_ptr<plainroot_render_text_layout, RenderLayoutDeleter>;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

struct RemoveFixture final {
  explicit RemoveFixture(std::filesystem::path value)
      : path(std::move(value)) {}
  ~RemoveFixture() {
    std::error_code error;
    std::filesystem::remove(path, error);
  }

  std::filesystem::path path;
};

std::vector<char> load_font() {
  std::vector<std::string> paths;
  if (const char *configured = std::getenv("PLAINROOT_RENDER_TEST_FONT"))
    paths.emplace_back(configured);
  paths.emplace_back("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
  paths.emplace_back("/usr/share/fonts/TTF/DejaVuSans.ttf");
  for (const auto &path : paths) {
    std::ifstream input(path, std::ios::binary);
    if (!input) continue;
    std::vector<char> bytes{std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>()};
    if (!bytes.empty()) return bytes;
  }
  return {};
}

RenderContext create_render_context(const std::vector<char> &font_bytes) {
  plainroot_render_text_context_options_v1 options{};
  options.struct_size = sizeof(options);
  options.font_data = font_bytes.data();
  options.font_data_size = font_bytes.size();
  return RenderContext(plainroot_render_text_context_create_v1(&options),
                       RenderContextDeleter{});
}

bool write_fixture(const std::filesystem::path &path,
                   std::string_view repeated_text) {
  constexpr std::size_t target_bytes = 320 * 1024;
  constexpr std::size_t chunk_bytes = 64 * 1024;
  if (repeated_text.empty() || repeated_text.size() > chunk_bytes)
    return false;

  std::string chunk;
  try {
    chunk.reserve(chunk_bytes);
    while (repeated_text.size() <= chunk_bytes - chunk.size())
      chunk.append(repeated_text);
  } catch (...) {
    return false;
  }
  if (chunk.empty()) return false;

  const std::size_t complete_target_bytes =
      target_bytes - target_bytes % repeated_text.size();

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  for (std::size_t written = 0; written < complete_target_bytes;
       written += chunk.size()) {
    const std::size_t bytes =
        std::min(chunk.size(), complete_target_bytes - written);
    output.write(chunk.data(), static_cast<std::streamsize>(bytes));
    if (!output) return false;
  }
  output.close();
  return static_cast<bool>(output);
}

bool wait_for_completion(LargeDocumentSource &source, std::uint64_t request_id,
                         ViewCompletion *result) {
  if (result == nullptr) return false;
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

bool matches_full_paragraph(const std::string &document, const ViewLine &line,
                            const plainroot_render_text_context *context) {
  if (document.size() > UINT32_MAX || line.utf8.size() > UINT32_MAX ||
      line.shaping_context_utf8.size() > UINT32_MAX)
    return false;

  plainroot_render_text_layout_options_v2 full_options{};
  full_options.struct_size = sizeof(full_options);
  full_options.base.struct_size = sizeof(full_options.base);
  full_options.base.utf8 = document.data();
  full_options.base.utf8_length = static_cast<std::uint32_t>(document.size());
  full_options.base.font_size = 18.0F;
  full_options.base.direction = PLAINROOT_RENDER_TEXT_RTL;
  full_options.base.script_tag = PLAINROOT_RENDER_TEXT_TAG('A', 'r', 'a', 'b');
  full_options.base.language = "ar";
  full_options.font_weight = 400.0F;
  RenderLayout full(
      plainroot_render_text_layout_create_v2(context, &full_options));
  if (!full) return false;

  plainroot_render_text_layout_options_v5 window_options{};
  window_options.struct_size = sizeof(window_options);
  window_options.base.struct_size = sizeof(window_options.base);
  window_options.base.base = full_options;
  window_options.base.base.base.utf8 = line.utf8.data();
  window_options.base.base.base.utf8_length =
      static_cast<std::uint32_t>(line.utf8.size());
  auto &summary = window_options.base.paragraph_summary;
  summary.struct_size = sizeof(summary);
  summary.kind = PLAINROOT_RENDER_TEXT_UNIFORM_PARAGRAPH_SUMMARY_V1;
  summary.direction = line.paragraph_summary.direction;
  summary.script_tag = line.paragraph_summary.script_tag;
  summary.paragraph_byte_length = line.byte_length;
  summary.source_slice_byte_offset = line.window_offset;
  summary.codepoints = line.paragraph_summary.codepoints.data();
  summary.codepoint_count = line.paragraph_summary.codepoint_count;
  window_options.shaping_context_utf8 = line.shaping_context_utf8.data();
  window_options.shaping_context_utf8_length =
      static_cast<std::uint32_t>(line.shaping_context_utf8.size());
  window_options.shaping_context_item_offset =
      line.shaping_context_item_offset;
  RenderLayout window(
      plainroot_render_text_layout_create_v5(context, &window_options));
  if (!window) return false;

  std::vector<plainroot_render_text_glyph_v1> expected_glyphs;
  const std::uint64_t window_end = line.window_offset + line.utf8.size();
  for (std::size_t index = 0;
       index < plainroot_render_text_layout_glyph_count(full.get()); ++index) {
    plainroot_render_text_glyph_v1 glyph{};
    glyph.struct_size = sizeof(glyph);
    if (!plainroot_render_text_layout_glyph_v1(full.get(), index, &glyph))
      return false;
    if (glyph.cluster >= line.window_offset && glyph.cluster < window_end)
      expected_glyphs.push_back(glyph);
  }

  const std::size_t actual_glyph_count =
      plainroot_render_text_layout_glyph_count(window.get());
  if (!check(expected_glyphs.size() == actual_glyph_count,
             "bounded and full layouts have equal visible glyph counts"))
    return false;
  for (std::size_t index = 0; index < actual_glyph_count; ++index) {
    plainroot_render_text_glyph_v1 actual{};
    actual.struct_size = sizeof(actual);
    if (!plainroot_render_text_layout_glyph_v1(window.get(), index, &actual) ||
        actual.glyph_id != expected_glyphs[index].glyph_id ||
        actual.cluster != expected_glyphs[index].cluster - line.window_offset ||
        std::abs(actual.advance_x - expected_glyphs[index].advance_x) >= 0.1F ||
        std::abs(actual.advance_y - expected_glyphs[index].advance_y) >= 0.1F) {
      std::cerr << "FAIL: bounded glyph differs from full layout at " << index
                << '\n';
      return false;
    }
  }

  std::vector<plainroot_render_text_caret_stop_v1> expected_stops;
  for (std::size_t index = 0;
       index < plainroot_render_text_layout_caret_stop_count_v1(full.get());
       ++index) {
    plainroot_render_text_caret_stop_v1 stop{};
    stop.struct_size = sizeof(stop);
    if (!plainroot_render_text_layout_caret_stop_v1(full.get(), index, &stop))
      return false;
    if (stop.utf8_offset > line.window_offset && stop.utf8_offset < window_end)
      expected_stops.push_back(stop);
  }

  std::vector<plainroot_render_text_caret_stop_v1> actual_stops;
  for (std::size_t index = 0;
       index < plainroot_render_text_layout_caret_stop_count_v1(window.get());
       ++index) {
    plainroot_render_text_caret_stop_v1 stop{};
    stop.struct_size = sizeof(stop);
    if (!plainroot_render_text_layout_caret_stop_v1(window.get(), index, &stop))
      return false;
    if (stop.utf8_offset > 0 && stop.utf8_offset < line.utf8.size())
      actual_stops.push_back(stop);
  }

  if (!check(!expected_stops.empty() &&
                 expected_stops.size() == actual_stops.size(),
             "bounded and full layouts have equal interior caret counts"))
    return false;
  for (std::size_t index = 0; index < actual_stops.size(); ++index) {
    if (actual_stops[index].utf8_offset !=
            expected_stops[index].utf8_offset - line.window_offset ||
        actual_stops[index].affinity != expected_stops[index].affinity ||
        std::abs((actual_stops[index].x - actual_stops.front().x) -
                 (expected_stops[index].x - expected_stops.front().x)) >=
            0.5F) {
      std::cerr << "FAIL: bounded caret differs from full layout at " << index
                << '\n';
      return false;
    }
  }
  return true;
}

bool run_case(const std::filesystem::path &path,
              std::string_view repeated_text, bool combining_fixture,
              const RenderContext &context) {
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path, repeated_text),
             combining_fixture
                 ? "writes continuous Arabic letters with combining marks"
                 : "writes varied Arabic words with joining boundaries"))
    return false;

  std::string document;
  {
    std::ifstream input(path, std::ios::binary);
    if (!check(static_cast<bool>(input), "opens the fixture for reference layout"))
      return false;
    document.assign(std::istreambuf_iterator<char>(input),
                    std::istreambuf_iterator<char>());
  }

  LargeDocumentSource source(
      path.string(), nullptr, nullptr,
      LargeDocumentSource::kDefaultBidiVisualIndexLimitBytes, context, "ar");
  if (!check(source.start(), "starts the file-backed source") ||
      !check(source.wait_for_index(15s) && source.progress().index_complete,
             combining_fixture ? "indexes the continuous combining paragraph"
                               : "indexes the varied Arabic paragraph"))
    return false;

  constexpr std::uint64_t requested_offset = 270 * 1024 + 2;
  std::uint64_t request_id = 0;
  if (!check(source.request_line_window(
                 1, 1, 1, requested_offset,
                 source.progress().document_revision, &request_id) ==
                 RequestStatus::queued,
                 combining_fixture
                     ? "queues a distant viewport inside a combining grapheme"
                     : "queues a distant viewport inside varied Arabic text"))
    return false;

  ViewCompletion completion;
  if (!check(wait_for_completion(source, request_id, &completion),
             "receives the bounded viewport") ||
      !check(completion.error == plainroot::editor::prototype::SourceError::none &&
                 completion.lines.size() == 1,
             "reads the viewport without rejecting the bounded context"))
    return false;
  source.stop();

  const ViewLine &line = completion.lines.front();
  if (!check(line.windowed &&
                 (combining_fixture
                      ? line.window_offset == requested_offset - 2
                      : line.window_offset <= requested_offset &&
                            requested_offset - line.window_offset <= 8) &&
                 line.paragraph_summary.kind ==
                     ParagraphSummaryKind::uniform_unicode &&
                 line.utf8.size() <= LargeDocumentSource::kMaximumLineBytes,
             "snaps to a grapheme boundary with a uniform Unicode summary") ||
      !check(!line.shaping_context_is_complete_paragraph &&
                 line.shaping_context_utf8.size() <= 160 * 1024 &&
                 line.shaping_context_item_offset <=
                     line.shaping_context_utf8.size(),
             "keeps the distant shaping context bounded") ||
      !check(line.utf8.size() <= line.shaping_context_utf8.size() -
                                         line.shaping_context_item_offset &&
                 std::string_view(line.shaping_context_utf8)
                         .substr(line.shaping_context_item_offset,
                                 line.utf8.size()) == line.utf8,
             "maps visible text into the shaping context"))
    return false;

  if (!check(matches_full_paragraph(document, line, context.get()),
             combining_fixture
                 ? "bounded glyphs and carets match continuous Arabic layout"
                 : "bounded glyphs and carets match varied Arabic layout"))
    return false;
  return true;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const std::vector<char> font = load_font();
  if (!check(!font.empty(), "loads a test font with Arabic coverage"))
    return 1;
  const RenderContext context = create_render_context(font);
  if (!check(static_cast<bool>(context), "creates a text render context"))
    return 1;

  constexpr std::string_view arabic_letter_with_mark =
      "\xd8\xa8\xd9\x91";
  constexpr std::string_view varied_arabic_words =
      "لا مرحبًا بكم في عالم النص العربي ";
  const std::filesystem::path directory(argv[1]);
  const bool combining_ok = run_case(
      directory / "large-document-combining-shaping.txt",
      arabic_letter_with_mark, true, context);
  const bool varied_ok = run_case(
      directory / "large-document-varied-arabic-shaping.txt",
      varied_arabic_words, false, context);
  return combining_ok && varied_ok ? 0 : 1;
}
