#include "large_document_source_prototype.hpp"

#include <plainroot/render/text.h>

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
#include <vector>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::ParagraphSummaryKind;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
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
    std::unique_ptr<plainroot_render_text_context, RenderContextDeleter>;
using RenderLayout =
    std::unique_ptr<plainroot_render_text_layout, RenderLayoutDeleter>;

bool bounded_carets_match_full_layout(
    const plainroot_render_text_layout *full,
    const plainroot_render_text_layout *window, const ViewLine &line);

std::vector<char> load_font() {
  std::vector<std::string> paths;
  if (const char *configured = std::getenv("PLAINROOT_RENDER_TEST_FONT"))
    paths.emplace_back(configured);
  paths.emplace_back("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
  paths.emplace_back("/usr/share/fonts/TTF/DejaVuSans.ttf");
  for (const auto &path : paths) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
      continue;
    std::vector<char> bytes{std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>()};
    if (!bytes.empty())
      return bytes;
  }
  return {};
}

RenderContext create_render_context(const std::vector<char> &font_bytes) {
  plainroot_render_text_context_options_v1 options{};
  options.struct_size = sizeof(options);
  options.font_data = font_bytes.data();
  options.font_data_size = font_bytes.size();
  return RenderContext(plainroot_render_text_context_create_v1(&options));
}

bool matches_full_paragraph_layout(const std::string &document,
                                   const ViewLine &line,
                                   const plainroot_render_text_context *context,
                                   bool compare_carets = false) {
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
  if (!full)
    return false;

  RenderLayout window;
  if (line.shaping_context_is_complete_paragraph) {
    plainroot_render_text_layout_options_v7 window_options{};
    window_options.struct_size = sizeof(window_options);
    window_options.base = full_options;
    window_options.base.base.utf8 = line.utf8.data();
    window_options.base.base.utf8_length =
        static_cast<std::uint32_t>(line.utf8.size());
    window_options.paragraph_utf8 = line.shaping_context_utf8.data();
    window_options.paragraph_utf8_length =
        static_cast<std::uint32_t>(line.shaping_context_utf8.size());
    window_options.item_offset = line.shaping_context_item_offset;
    window_options.paragraph_direction =
        PLAINROOT_RENDER_TEXT_PARAGRAPH_DIRECTION_AUTO;
    window.reset(
        plainroot_render_text_layout_create_v7(context, &window_options));
  } else {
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
    window.reset(
        plainroot_render_text_layout_create_v5(context, &window_options));
  }
  if (!window)
    return false;

  std::vector<plainroot_render_text_glyph_v1> expected;
  const std::uint64_t window_end = line.window_offset + line.utf8.size();
  for (std::size_t index = 0;
       index < plainroot_render_text_layout_glyph_count(full.get()); ++index) {
    plainroot_render_text_glyph_v1 glyph{};
    glyph.struct_size = sizeof(glyph);
    if (!plainroot_render_text_layout_glyph_v1(full.get(), index, &glyph))
      return false;
    if (glyph.cluster >= line.window_offset && glyph.cluster < window_end)
      expected.push_back(glyph);
  }

  const std::size_t actual_count =
      plainroot_render_text_layout_glyph_count(window.get());
  if (expected.size() != actual_count)
    return false;
  for (std::size_t index = 0; index < actual_count; ++index) {
    plainroot_render_text_glyph_v1 actual{};
    actual.struct_size = sizeof(actual);
    if (!plainroot_render_text_layout_glyph_v1(window.get(), index, &actual) ||
        actual.glyph_id != expected[index].glyph_id ||
        actual.cluster != expected[index].cluster - line.window_offset ||
        std::abs(actual.advance_x - expected[index].advance_x) >= 0.1F)
      return false;
  }
  return !compare_carets ||
         bounded_carets_match_full_layout(full.get(), window.get(), line);
}

bool bounded_carets_match_full_layout(
    const plainroot_render_text_layout *full,
    const plainroot_render_text_layout *window, const ViewLine &line) {
  if (full == nullptr || window == nullptr) return false;
  std::vector<plainroot_render_text_caret_stop_v1> expected;
  const std::uint64_t window_end = line.window_offset + line.utf8.size();
  const std::size_t full_count =
      plainroot_render_text_layout_caret_stop_count_v1(full);
  for (std::size_t index = 0; index < full_count; ++index) {
    plainroot_render_text_caret_stop_v1 stop{};
    stop.struct_size = sizeof(stop);
    if (!plainroot_render_text_layout_caret_stop_v1(full, index, &stop))
      return false;
    // Compare interior stops. A clipped range synthesizes its two edge stops;
    // their affinities belong to adjacent offscreen text and are a separate
    // cross-window continuity requirement.
    if (stop.utf8_offset > line.window_offset && stop.utf8_offset < window_end)
      expected.push_back(stop);
  }

  const std::size_t actual_stop_count =
      plainroot_render_text_layout_caret_stop_count_v1(window);
  std::vector<plainroot_render_text_caret_stop_v1> actual_stops;
  for (std::size_t index = 0; index < actual_stop_count; ++index) {
    plainroot_render_text_caret_stop_v1 stop{};
    stop.struct_size = sizeof(stop);
    if (!plainroot_render_text_layout_caret_stop_v1(window, index, &stop))
      return false;
    if (stop.utf8_offset > 0 && stop.utf8_offset < line.utf8.size())
      actual_stops.push_back(stop);
  }
  if (expected.size() != actual_stops.size() || expected.empty()) {
    std::cerr << "caret counts differ: expected=" << expected.size()
              << " actual=" << actual_stops.size() << "\n";
    return false;
  }
  for (std::size_t index = 0; index < actual_stops.size(); ++index) {
    const auto &actual = actual_stops[index];
    // Full-paragraph x coordinates are large here, so float precision is
    // coarser than the small-range reference coordinates.
    if (actual.utf8_offset !=
            expected[index].utf8_offset - line.window_offset ||
        actual.affinity != expected[index].affinity ||
        std::abs((actual.x - actual_stops.front().x) -
                 (expected[index].x - expected.front().x)) >= 0.5F) {
      std::cerr << "caret mismatch at " << index << ": offset="
                << actual.utf8_offset << "/"
                << expected[index].utf8_offset - line.window_offset
                << " affinity=" << actual.affinity << "/"
                << expected[index].affinity << " relative-x="
                << actual.x - actual_stops.front().x << "/"
                << expected[index].x - expected.front().x << "\n";
      std::cerr << "window offset=" << line.window_offset
                << " text-prefix=" << line.utf8.substr(0, 24) << "\n";
      return false;
    }
  }
  return true;
}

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

bool check_arabic_joining_context(
    const std::filesystem::path &path,
    const plainroot_render_text_context *render_context) {
  constexpr std::string_view beh = "\xd8\xa8";
  constexpr std::size_t first_word_bytes = 160 * 1024;
  constexpr std::size_t second_word_bytes = 160 * 1024;
  constexpr std::uint64_t requested_offset = 220 * 1024;

  std::string document;
  document.reserve(first_word_bytes + second_word_bytes + 1);
  for (std::size_t index = 0; index < first_word_bytes / beh.size(); ++index)
    document.append(beh);
  document.push_back(' ');
  for (std::size_t index = 0; index < second_word_bytes / beh.size(); ++index)
    document.append(beh);
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(document.data(),
                      static_cast<std::streamsize>(document.size()))) {
      std::cerr << "could not write the Arabic joining-context fixture\n";
      return false;
    }
  }

  LargeDocumentSource source(path.string());
  if (!source.start() || !source.wait_for_index(15s) ||
      !source.progress().index_complete) {
    std::cerr << "could not index the Arabic joining-context fixture\n";
    source.stop();
    return false;
  }
  std::uint64_t request_id = 0;
  if (source.request_line_window(1, 1, 1, requested_offset, 1,
                                 &request_id) != RequestStatus::queued) {
    std::cerr << "could not request the Arabic joining-context window\n";
    source.stop();
    return false;
  }
  ViewCompletion completion;
  const bool completed = wait_for_request(source, request_id, &completion);
  source.stop();
  if (!completed || completion.error != SourceError::none ||
      completion.lines.size() != 1) {
    std::cerr << "could not read the Arabic joining-context window\n";
    return false;
  }

  const auto &line = completion.lines.front();
  const bool context_covers_item =
      line.shaping_context_item_offset <= line.shaping_context_utf8.size() &&
      line.utf8.size() <= line.shaping_context_utf8.size() -
                              line.shaping_context_item_offset &&
      line.shaping_context_utf8.size() <= 160 * 1024 &&
      line.shaping_context_utf8.compare(line.shaping_context_item_offset,
                                        line.utf8.size(), line.utf8) == 0 &&
      line.paragraph_summary.kind == ParagraphSummaryKind::uniform_unicode &&
      line.window_offset >= requested_offset - 1 &&
      line.window_offset <= requested_offset;
  if (!context_covers_item) {
    std::cerr << "Arabic shaping context does not contain its requested "
                 "window\n";
    return false;
  }
  if (!matches_full_paragraph_layout(document, line, render_context, true)) {
    std::cerr << "Arabic window glyphs or caret stops differ from full-line "
                 "shaping\n";
    return false;
  }
  return true;
}

bool check_mixed_direction_bounded_context(
    const std::filesystem::path &path,
    const plainroot_render_text_context *render_context) {
  constexpr std::string_view alef = "\xd7\x90";
  constexpr std::string_view bet = "\xd7\x91";
  std::string document(70 * 1024, 'x');
  document.append(alef);
  document.append(80 * 1024, '1');
  document += "123.45% (" + std::string(bet) + std::string(alef) + ") ";
  document.resize(320 * 1024, 'x');
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(document.data(),
                      static_cast<std::streamsize>(document.size()))) {
      std::cerr << "could not write the mixed-direction context fixture\n";
      return false;
    }
  }

  LargeDocumentSource source(path.string());
  if (!source.start() || !source.wait_for_index(15s) ||
      !source.progress().index_complete) {
    std::cerr << "could not index the mixed-direction context fixture\n";
    source.stop();
    return false;
  }
  std::uint64_t request_id = 0;
  constexpr std::uint64_t requested_offset = 140 * 1024;
  if (source.request_line_window(1, 1, 1, requested_offset, 1,
                                 &request_id) != RequestStatus::queued) {
    std::cerr << "could not request the mixed-direction context window\n";
    source.stop();
    return false;
  }
  ViewCompletion completion;
  const bool completed = wait_for_request(source, request_id, &completion);
  source.stop();
  if (!completed || completion.error != SourceError::none ||
      completion.lines.size() != 1) {
    std::cerr << "could not read the mixed-direction context window\n";
    return false;
  }

  const auto &line = completion.lines.front();
  const std::size_t prior_strong = line.shaping_context_utf8.find(alef);
  if (!line.windowed || line.window_offset > requested_offset ||
      requested_offset - line.window_offset > 1 ||
      line.shaping_context_is_complete_paragraph ||
      line.paragraph_summary.kind != ParagraphSummaryKind::unsupported ||
      line.paragraph_summary.base_direction != 1 ||
      line.shaping_context_utf8.size() >
          PLAINROOT_RENDER_TEXT_BIDI_CONTEXT_MAX_BYTES_V1 ||
      prior_strong == std::string::npos ||
      prior_strong >= line.shaping_context_item_offset ||
      line.shaping_context_item_offset > line.shaping_context_utf8.size() ||
      line.utf8.size() > line.shaping_context_utf8.size() -
                             line.shaping_context_item_offset ||
      line.shaping_context_utf8.compare(line.shaping_context_item_offset,
                                        line.utf8.size(), line.utf8) != 0) {
    std::cerr << "mixed-direction source window lost its preceding strong "
                 "bidi context\n";
    return false;
  }

  plainroot_render_text_layout_options_v2 full_options{};
  full_options.struct_size = sizeof(full_options);
  full_options.base.struct_size = sizeof(full_options.base);
  full_options.base.utf8 = document.data();
  full_options.base.utf8_length = static_cast<std::uint32_t>(document.size());
  full_options.base.font_size = 18.0F;
  full_options.base.direction = PLAINROOT_RENDER_TEXT_LTR;
  full_options.base.language = "en";
  full_options.font_weight = 400.0F;
  RenderLayout full(plainroot_render_text_layout_create_v2(
      render_context, &full_options));

  plainroot_render_text_layout_options_v8 window_options{};
  window_options.struct_size = sizeof(window_options);
  window_options.base = full_options;
  window_options.base.base.utf8 = line.utf8.data();
  window_options.base.base.utf8_length =
      static_cast<std::uint32_t>(line.utf8.size());
  window_options.bidi_context_utf8 = line.shaping_context_utf8.data();
  window_options.bidi_context_utf8_length =
      static_cast<std::uint32_t>(line.shaping_context_utf8.size());
  window_options.item_offset = line.shaping_context_item_offset;
  window_options.paragraph_direction =
      PLAINROOT_RENDER_TEXT_PARAGRAPH_DIRECTION_LTR;
  RenderLayout window(plainroot_render_text_layout_create_v8(
      render_context, &window_options));
  if (!full || !window) {
    std::cerr << "could not resolve the mixed-direction bounded layout\n";
    return false;
  }

  std::vector<plainroot_render_text_glyph_v1> expected;
  for (std::size_t index = 0;
       index < plainroot_render_text_layout_glyph_count(full.get()); ++index) {
    plainroot_render_text_glyph_v1 glyph{};
    glyph.struct_size = sizeof(glyph);
    if (!plainroot_render_text_layout_glyph_v1(full.get(), index, &glyph))
      return false;
    if (glyph.cluster >= line.window_offset && glyph.cluster <
            line.window_offset + line.utf8.size())
      expected.push_back(glyph);
  }

  if (expected.size() !=
      plainroot_render_text_layout_glyph_count(window.get())) {
    std::cerr << "mixed-direction bounded glyph count differs from full text\n";
    return false;
  }
  for (std::size_t index = 0; index < expected.size(); ++index) {
    plainroot_render_text_glyph_v1 actual{};
    actual.struct_size = sizeof(actual);
    if (!plainroot_render_text_layout_glyph_v1(window.get(), index, &actual) ||
        actual.glyph_id != expected[index].glyph_id ||
        actual.cluster != expected[index].cluster - line.window_offset ||
        std::abs(actual.y - expected[index].y) >= 0.1F ||
        std::abs(actual.advance_x - expected[index].advance_x) >= 0.1F ||
        std::abs(actual.advance_y - expected[index].advance_y) >= 0.1F) {
      std::cerr << "mixed-direction bounded glyph differs at index " << index
                << ": cluster=" << actual.cluster << "/"
                << expected[index].cluster - line.window_offset
                << " glyph=" << actual.glyph_id << "/"
                << expected[index].glyph_id << " y=" << actual.y << "/"
                << expected[index].y << " advance="
                << actual.advance_x << "/" << expected[index].advance_x
                << "\n";
      return false;
    }
  }
  if (!bounded_carets_match_full_layout(full.get(), window.get(), line)) {
    std::cerr << "mixed-direction bounded caret map differs from full text\n";
    return false;
  }
  return true;
}

bool check_far_prior_strong_context(
    const std::filesystem::path &path,
    const plainroot_render_text_context *render_context) {
  constexpr std::string_view alef = "\xd8\xa7";
  constexpr std::string_view weak_sequence = "12,345.67% / ";
  std::string document(alef);
  document.reserve(320 * 1024);
  while (document.size() < 320 * 1024)
    document.append(weak_sequence);
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(document.data(),
                      static_cast<std::streamsize>(document.size()))) {
      std::cerr << "could not write the far-prior-strong bidi fixture\n";
      return false;
    }
  }

  LargeDocumentSource source(path.string());
  if (!source.start() || !source.wait_for_index(15s) ||
      !source.progress().index_complete) {
    std::cerr << "could not index the far-prior-strong bidi fixture\n";
    source.stop();
    return false;
  }
  constexpr std::uint64_t requested_offset = 240 * 1024;
  std::uint64_t request_id = 0;
  if (source.request_line_window(1, 1, 1, requested_offset, 1,
                                 &request_id) != RequestStatus::queued) {
    std::cerr << "could not request the far-prior-strong bidi window\n";
    source.stop();
    return false;
  }
  ViewCompletion completion;
  const bool completed = wait_for_request(source, request_id, &completion);
  source.stop();
  if (!completed || completion.error != SourceError::none ||
      completion.lines.size() != 1) {
    std::cerr << "could not read the far-prior-strong bidi window\n";
    return false;
  }

  const auto &line = completion.lines.front();
  if (line.paragraph_summary.kind != ParagraphSummaryKind::uniform_unicode ||
      line.paragraph_summary.last_strong_byte_offset != 0 ||
      !line.paragraph_summary.last_strong_context_known ||
      !line.shaping_context_utf8.starts_with(alef) ||
      line.shaping_context_item_offset < alef.size()) {
    std::cerr << "the far strong character was not carried into the bounded "
                 "bidi context\n";
    return false;
  }
  if (!matches_full_paragraph_layout(document, line, render_context)) {
    std::cerr << "far-prior-strong bounded glyphs differ from full-line "
                 "shaping\n";
    return false;
  }
  return true;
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
      line.shaping_context_is_complete_paragraph &&
      line.shaping_context_utf8 == document &&
      line.shaping_context_item_offset == 0 &&
      item_end <= line.shaping_context_utf8.size() &&
      std::string_view(line.shaping_context_utf8)
              .substr(line.shaping_context_item_offset, line.utf8.size()) ==
          line.utf8 &&
      carries_following_digit;
  const auto font = load_font();
  const auto render_context =
      font.empty() ? RenderContext{} : create_render_context(font);
  const bool rendered_like_full_paragraph =
      ok && render_context &&
      matches_full_paragraph_layout(document, line, render_context.get());
  const bool arabic_joining_context_is_preserved =
      render_context && check_arabic_joining_context(path.string() + ".joining",
                                                     render_context.get());
  const bool mixed_direction_bounded_context_matches =
      render_context && check_mixed_direction_bounded_context(
                            path.string() + ".mixed", render_context.get());
  const bool far_prior_strong_context_matches =
      render_context && check_far_prior_strong_context(
                            path.string() + ".far", render_context.get());
  if (!ok)
    std::cerr << "bounded editor context did not retain the full decimal "
                 "separator sequence across the viewport boundary\n";
  if (!rendered_like_full_paragraph)
    std::cerr << "editor viewport rendering differs from full-paragraph "
                 "glyph order, clusters, or advances\n";
  return ok && rendered_like_full_paragraph &&
                 arabic_joining_context_is_preserved &&
                 mixed_direction_bounded_context_matches &&
                 far_prior_strong_context_matches
             ? 0
             : 1;
}
