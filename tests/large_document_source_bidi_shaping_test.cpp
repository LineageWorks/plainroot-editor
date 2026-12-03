#include "large_document_source_prototype.hpp"
#include "large_document_shaping_window.hpp"

#include <plainroot/render/render.h>
#include <plainroot/render/text.h>
#include <plainroot/render/text_bidi_source_prototype.h>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::CompletionKind;
using plainroot::editor::prototype::LargeDocumentSource;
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

struct UiContextDeleter final {
  void operator()(plainroot_ui_context *context) const {
    plainroot_ui_context_destroy(context);
  }
};

struct CommandListDeleter final {
  void operator()(plainroot_render_command_list_v2 *commands) const {
    plainroot_render_command_list_v2_destroy(commands);
  }
};

using RenderContext = std::shared_ptr<plainroot_render_text_context>;
using RenderLayout =
    std::unique_ptr<plainroot_render_text_layout, RenderLayoutDeleter>;
using UiContext = std::unique_ptr<plainroot_ui_context, UiContextDeleter>;
using CommandList =
    std::unique_ptr<plainroot_render_command_list_v2, CommandListDeleter>;

struct LayoutSnapshot final {
  std::vector<plainroot_render_text_glyph_v1> glyphs;
  std::vector<plainroot_render_text_caret_stop_v1> carets;
  float advance_x = 0.0F;
  std::size_t pointer_target_offset = 0;
  std::uint32_t pointer_target_affinity = 0;
  std::size_t pointer_hit_offset = 0;
  std::uint32_t pointer_hit_affinity = 0;
  bool pointer_event_dispatched = false;
};

bool check(bool condition, std::string_view message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool verify_glyph_cluster_window_edges(const RenderContext &context) {
  constexpr std::string_view text = "office ffi";
  std::size_t start = 0;
  std::size_t end = 8;
  auto result = plainroot::editor::prototype::detail::align_shaping_window(
      context.get(), text, PLAINROOT_RENDER_TEXT_LTR, "en", 6, 8, &start, &end);
  if (!check(result == plainroot::editor::prototype::detail::
                           ShapingWindowResult::aligned &&
                 start == 0 && end == 7,
             "trims a window end before a split ffi glyph cluster"))
    return false;

  start = 8;
  end = 9;
  result = plainroot::editor::prototype::detail::align_shaping_window(
      context.get(), text, PLAINROOT_RENDER_TEXT_LTR, "en", 8, 8, &start, &end);
  if (!check(result == plainroot::editor::prototype::detail::
                           ShapingWindowResult::aligned &&
                 start == 7 && end == text.size(),
             "expands a window start and end around the complete ffi cluster"))
    return false;

  constexpr std::string_view tab_text = "office\tffi";
  start = 8;
  end = 9;
  result = plainroot::editor::prototype::detail::align_shaping_window(
      context.get(), tab_text, PLAINROOT_RENDER_TEXT_LTR, "en", 8, 8, &start,
      &end);
  if (!check(
      result == plainroot::editor::prototype::detail::ShapingWindowResult::
                    aligned &&
          start == 7 && end == tab_text.size(),
      "aligns glyph clusters around a tab without shaping the control"))
    return false;

  std::string tab_heavy_text;
  for (std::size_t index = 0; index < 700; ++index)
    tab_heavy_text.append("x\t");
  const std::size_t cluster_start = tab_heavy_text.size() + 7;
  tab_heavy_text.append("office\tffi\t");
  for (std::size_t index = 0; index < 700; ++index)
    tab_heavy_text.append("y\t");
  start = cluster_start + 1;
  end = cluster_start + 2;
  result = plainroot::editor::prototype::detail::align_shaping_window(
      context.get(), tab_heavy_text, PLAINROOT_RENDER_TEXT_LTR, "en",
      cluster_start + 1, 8, &start, &end);
  if (!check(
      result == plainroot::editor::prototype::detail::ShapingWindowResult::
                    aligned &&
          start == cluster_start && end == cluster_start + 3,
      "aligns a ligature in a long tab-separated probe context"))
    return false;

  const std::size_t first_ligature_start = tab_heavy_text.size();
  tab_heavy_text.append("office\tffi\t");
  start = first_ligature_start + 2;
  end = first_ligature_start + 8;
  result = plainroot::editor::prototype::detail::align_shaping_window(
      context.get(), tab_heavy_text, PLAINROOT_RENDER_TEXT_LTR, "en",
      first_ligature_start + 4, 8, &start, &end);
  return check(
      result == plainroot::editor::prototype::detail::ShapingWindowResult::
                    aligned &&
          start == first_ligature_start + 1 &&
          end == first_ligature_start + 7,
      "aligns both cluster edges across a control-separated run");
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
  return RenderContext(plainroot_render_text_context_create_v1(&options),
                       RenderContextDeleter{});
}

bool write_fixture(const std::filesystem::path &path) {
  constexpr std::size_t requested_bytes = 264 * 1024;
  constexpr std::size_t requested_chunk_bytes = 64 * 1024;
  constexpr std::string_view mixed_script_unit =
      "\xd8\xa8\xd9\x91"  // Arabic beh + shadda
      "\xd7\x91\xd6\xb8"  // Hebrew bet + qamats
      "(office ffi)"
      "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb"  // woman technologist
      " ";
  static_assert(mixed_script_unit.size() == 32);
  const std::size_t content_bytes =
      requested_bytes - requested_bytes % mixed_script_unit.size();
  const std::size_t chunk_bytes =
      requested_chunk_bytes -
      requested_chunk_bytes % mixed_script_unit.size();

  std::string chunk;
  try {
    chunk.reserve(chunk_bytes);
    while (chunk.size() < chunk_bytes)
      chunk.append(mixed_script_unit);
  } catch (...) {
    return false;
  }

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output)
    return false;
  std::array<char, 32> leading{};
  leading.fill(' ');
  std::copy_n("abc ", 4, leading.begin());
  output.write(leading.data(), static_cast<std::streamsize>(leading.size()));
  for (std::size_t written = 0; written < content_bytes;
       written += chunk.size()) {
    const std::size_t bytes = std::min(chunk.size(), content_bytes - written);
    output.write(chunk.data(), static_cast<std::streamsize>(bytes));
    if (!output)
      return false;
  }
  output.write(" xyz 123", 8);
  output.close();
  return static_cast<bool>(output);
}

bool await_source_window(LargeDocumentSource &source, std::uint64_t offset,
                         ViewLine *line) {
  if (line == nullptr)
    return false;
  std::uint64_t request_id = 0;
  const RequestStatus status = source.request_line_window(
      1, 1, 1, offset, source.progress().document_revision, &request_id);
  if (status != RequestStatus::queued) {
    std::cerr << "FAIL: source window request at " << offset
              << " was not queued (status=" << static_cast<int>(status)
              << ")\n";
    return false;
  }

  const auto deadline = std::chrono::steady_clock::now() + 30s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion)) {
      if (completion.request_id != request_id)
        continue;
      if (completion.kind == CompletionKind::view) {
        if (completion.error !=
                plainroot::editor::prototype::SourceError::none ||
            completion.lines.size() != 1) {
          std::cerr << "FAIL: source window completion error="
                    << static_cast<int>(completion.error)
                    << " lines=" << completion.lines.size() << '\n';
          return false;
        }
        if (completion.source_bidi_refinement_pending)
          continue;
        if (completion.lines[0].source_bidi_window_resolved) {
          *line = std::move(completion.lines[0]);
          return true;
        }
        std::cerr << "FAIL: source window did not resolve bidi; summary="
                  << static_cast<int>(completion.lines[0].paragraph_summary.kind)
                  << " bidi_runs="
                  << completion.lines[0].source_bidi_visual_runs.size()
                  << '\n';
        return false;
      }
      if (completion.kind != CompletionKind::source_bidi_refinement) {
        continue;
      }
      if (completion.error != plainroot::editor::prototype::SourceError::none ||
          completion.lines.size() != 1 ||
          !completion.lines[0].source_bidi_window_resolved) {
        std::cerr << "FAIL: source bidi refinement error="
                  << static_cast<int>(completion.error)
                  << " lines=" << completion.lines.size() << '\n';
        return false;
      }
      *line = std::move(completion.lines[0]);
      return true;
    }
  }
  return false;
}

bool create_full_layout(const std::string &document,
                        const plainroot_render_text_context *context,
                        RenderLayout *layout,
                        plainroot_render_text_direction_v1 direction =
                            PLAINROOT_RENDER_TEXT_LTR) {
  if (layout == nullptr || document.size() > UINT32_MAX)
    return false;
  plainroot_render_text_layout_options_v2 options{};
  options.struct_size = sizeof(options);
  options.base.struct_size = sizeof(options.base);
  options.base.utf8 = document.data();
  options.base.utf8_length = static_cast<std::uint32_t>(document.size());
  options.base.font_size = 16.0F;
  options.base.direction = direction;
  options.base.script_tag = 0;
  options.base.language = "ar";
  options.font_weight = 400.0F;
  layout->reset(plainroot_render_text_layout_create_v2(context, &options));
  return static_cast<bool>(*layout);
}

RenderLayout
create_source_window_layout(const ViewLine &line,
                            const plainroot_render_text_context *context) {
  if (line.utf8.empty() || line.utf8.size() > UINT32_MAX ||
      line.shaping_context_utf8.size() > UINT32_MAX ||
      line.source_bidi_visual_runs.empty())
    return {};

  plainroot_render_text_bidi_source_layout_options_v2 options{};
  options.struct_size = sizeof(options);
  auto &source = options.base;
  source.struct_size = sizeof(source);
  source.base.struct_size = sizeof(source.base);
  source.base.base.struct_size = sizeof(source.base.base);
  source.base.base.utf8 = line.utf8.data();
  source.base.base.utf8_length = static_cast<std::uint32_t>(line.utf8.size());
  source.base.base.font_size = 16.0F;
  source.base.base.direction = line.source_bidi_paragraph_level % 2 == 0
                                   ? PLAINROOT_RENDER_TEXT_LTR
                                   : PLAINROOT_RENDER_TEXT_RTL;
  source.base.base.script_tag = 0;
  source.base.base.language = "ar";
  source.base.font_weight = 400.0F;
  source.source_window_byte_offset = line.window_offset;
  source.visual_runs = line.source_bidi_visual_runs.data();
  source.visual_run_count = line.source_bidi_visual_runs.size();
  source.shaping_context_utf8 = line.shaping_context_utf8.data();
  source.shaping_context_utf8_length =
      static_cast<std::uint32_t>(line.shaping_context_utf8.size());
  source.shaping_context_item_offset = line.shaping_context_item_offset;
  source.output_budget_bytes = 8 * 1024 * 1024;
  options.has_preceding_level = line.source_bidi_has_preceding_level ? 1U : 0U;
  options.preceding_resolved_level = line.source_bidi_preceding_resolved_level;
  options.has_following_level = line.source_bidi_has_following_level ? 1U : 0U;
  options.following_resolved_level = line.source_bidi_following_resolved_level;
  return RenderLayout(plainroot_render_text_layout_create_bidi_source_window_v2(
      context, &options));
}

bool capture_ui_window_layout(const ViewLine &line,
                              const std::vector<char> &font_bytes,
                              float shaped_width,
                              LayoutSnapshot *snapshot) {
  if (snapshot == nullptr || line.utf8.empty() ||
      line.utf8.size() > UINT32_MAX ||
      line.shaping_context_utf8.size() > UINT32_MAX ||
      line.source_bidi_visual_runs.empty())
    return false;

  plainroot_ui_context_options_v1 context_options{};
  context_options.struct_size = sizeof(context_options);
  context_options.font_data = font_bytes.data();
  context_options.font_data_size = font_bytes.size();
  context_options.text_direction = PLAINROOT_UI_TEXT_LTR;
  context_options.language = "ar";
  UiContext context(plainroot_ui_context_create_v1(&context_options));
  if (context == nullptr)
    return false;

  auto *root = plainroot_ui_box_create_v1(
      context.get(), PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 0.0F);
  auto *area = plainroot_ui_text_area_create_v1(context.get(), "", 0, "", 0, 0,
                                                1, 1.0F, nullptr, nullptr);
  if (root == nullptr || area == nullptr ||
      plainroot_ui_widget_add_child_v1(root, area) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_context_set_root_v1(context.get(), root) !=
          PLAINROOT_UI_RESULT_OK)
    return false;

  plainroot_ui_text_area_paragraph_summary_v5 summary{};
  summary.struct_size = sizeof(summary);
  summary.base.struct_size = sizeof(summary.base);
  summary.base.base.struct_size = sizeof(summary.base.base);
  summary.base.base.base.struct_size = sizeof(summary.base.base.base);
  auto &paragraph = summary.base.base.base;
  paragraph.summary.struct_size = sizeof(paragraph.summary);
  paragraph.summary.kind =
      PLAINROOT_UI_TEXT_AREA_PARAGRAPH_SUMMARY_BIDI_SOURCE_WINDOW_V1;
  auto &direction = paragraph.summary.paragraph.direction;
  direction.struct_size = sizeof(direction);
  direction.direction = line.source_bidi_paragraph_level % 2 == 0
                            ? PLAINROOT_UI_TEXT_LTR
                            : PLAINROOT_UI_TEXT_RTL;
  direction.paragraph_byte_length = line.byte_length;
  direction.source_slice_byte_offset = line.window_offset;
  paragraph.shaping_context_utf8 = line.shaping_context_utf8.data();
  paragraph.shaping_context_utf8_length =
      static_cast<std::uint32_t>(line.shaping_context_utf8.size());
  paragraph.shaping_context_item_offset = line.shaping_context_item_offset;
  auto &identity = summary.base.base;
  identity.document_id = 1;
  identity.document_revision = 1;
  identity.paragraph_document_byte_base = line.document_byte_offset;
  summary.base.source_window_byte_offset = line.window_offset;
  summary.base.visual_runs = line.source_bidi_visual_runs.data();
  summary.base.visual_run_count = line.source_bidi_visual_runs.size();
  summary.base.output_budget_bytes = 8 * 1024 * 1024;
  summary.has_preceding_level = line.source_bidi_has_preceding_level ? 1U : 0U;
  summary.preceding_resolved_level = line.source_bidi_preceding_resolved_level;
  summary.has_following_level = line.source_bidi_has_following_level ? 1U : 0U;
  summary.following_resolved_level = line.source_bidi_following_resolved_level;
  if (plainroot_ui_text_area_set_text_with_paragraph_summaries_v5(
          area, line.utf8.data(), static_cast<std::uint32_t>(line.utf8.size()),
          &summary, 1) != PLAINROOT_UI_RESULT_OK)
    return false;

  plainroot_ui_rect_v1 bounds{};
  bounds.struct_size = sizeof(bounds);
  // Give this source-window equivalence probe enough room for the entire
  // shaped slice. Soft-wrap behavior is covered separately at constrained widths.
  bounds.width = std::max(800.0F, shaped_width + 64.0F);
  bounds.height = 64.0F;
  if (plainroot_ui_context_layout_v1(context.get(), &bounds) !=
      PLAINROOT_UI_RESULT_OK)
    return false;

  CommandList commands(plainroot_render_command_list_v2_create());
  if (commands == nullptr ||
      plainroot_ui_context_emit_v1(context.get(), commands.get()) !=
          PLAINROOT_UI_RESULT_OK)
    return false;

  snapshot->glyphs.clear();
  snapshot->carets.clear();
  snapshot->advance_x = 0.0F;
  float text_origin_x = 0.0F;
  std::size_t text_layout_count = 0;
  for (std::size_t index = 0;
       index < plainroot_render_command_list_v2_count(commands.get());
       ++index) {
    plainroot_render_command_v2 command{};
    command.struct_size = sizeof(command);
    if (!plainroot_render_command_list_v2_get(commands.get(), index, &command))
      return false;
    if (command.base.type != PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT ||
        command.layout == nullptr)
      continue;
    ++text_layout_count;
    text_origin_x = command.base.x;
    plainroot_render_text_metrics_v1 metrics{};
    metrics.struct_size = sizeof(metrics);
    if (!plainroot_render_text_layout_metrics_v1(command.layout, &metrics))
      return false;
    snapshot->advance_x = metrics.advance_x;
    for (std::size_t glyph_index = 0;
         glyph_index < plainroot_render_text_layout_glyph_count(command.layout);
         ++glyph_index) {
      plainroot_render_text_glyph_v1 glyph{};
      glyph.struct_size = sizeof(glyph);
      if (!plainroot_render_text_layout_glyph_v1(command.layout, glyph_index,
                                                 &glyph))
        return false;
      snapshot->glyphs.push_back(glyph);
    }
    for (std::size_t caret_index = 0;
         caret_index <
         plainroot_render_text_layout_caret_stop_count_v1(command.layout);
         ++caret_index) {
      plainroot_render_text_caret_stop_v1 caret{};
      caret.struct_size = sizeof(caret);
      if (!plainroot_render_text_layout_caret_stop_v1(command.layout,
                                                      caret_index, &caret))
        return false;
      snapshot->carets.push_back(caret);
    }
  }
  if (text_layout_count != 1 || snapshot->glyphs.empty() ||
      snapshot->carets.empty())
    return false;

  plainroot_ui_rect_v1 area_bounds{};
  area_bounds.struct_size = sizeof(area_bounds);
  if (plainroot_ui_widget_bounds_v1(area, &area_bounds) !=
          PLAINROOT_UI_RESULT_OK ||
      area_bounds.width <= 0.0F || area_bounds.height <= 0.0F)
    return false;

  const plainroot_render_text_caret_stop_v1 *target = nullptr;
  float target_x = 0.0F;
  for (const auto &candidate : snapshot->carets) {
    if (candidate.utf8_offset == 0 ||
        candidate.utf8_offset >= line.utf8.size())
      continue;
    const float x = text_origin_x + candidate.x;
    if (x <= area_bounds.x + 2.0F ||
        x >= area_bounds.x + area_bounds.width - 2.0F)
      continue;
    const bool duplicate_x = std::any_of(
        snapshot->carets.begin(), snapshot->carets.end(),
        [&candidate](const auto &other) {
          return (other.utf8_offset != candidate.utf8_offset ||
                  other.affinity != candidate.affinity) &&
                 std::abs(other.x - candidate.x) < 0.001F;
        });
    if (duplicate_x)
      continue;
    target = &candidate;
    target_x = x;
    break;
  }
  if (target == nullptr)
    return false;

  snapshot->pointer_target_offset = target->utf8_offset;
  snapshot->pointer_target_affinity = target->affinity;
  const float target_y = area_bounds.y + area_bounds.height * 0.5F;
  const auto dispatch_pointer = [&](std::uint32_t type) {
    plainroot_ui_event_v1 event{};
    event.struct_size = sizeof(event);
    event.type = type;
    event.x = target_x;
    event.y = target_y;
    std::uint8_t handled = 0;
    return plainroot_ui_context_handle_event_v2(context.get(), &event,
                                               &handled) ==
           PLAINROOT_UI_RESULT_OK;
  };
  if (!dispatch_pointer(PLAINROOT_UI_EVENT_POINTER_DOWN) ||
      !dispatch_pointer(PLAINROOT_UI_EVENT_POINTER_UP))
    return false;

  std::size_t anchor = 0;
  std::size_t cursor = 0;
  std::uint32_t anchor_affinity = 0;
  std::uint32_t cursor_affinity = 0;
  if (plainroot_ui_text_area_get_selection_v2(
          area, &anchor, &cursor, &anchor_affinity, &cursor_affinity) !=
      PLAINROOT_UI_RESULT_OK ||
      anchor != cursor || anchor_affinity != cursor_affinity)
    return false;
  snapshot->pointer_hit_offset = cursor;
  snapshot->pointer_hit_affinity = cursor_affinity;
  snapshot->pointer_event_dispatched = true;
  return true;
}

bool layout_matches_full_paragraph(const ViewLine &line,
                                   const plainroot_render_text_context *context,
                                   const plainroot_render_text_layout *full,
                                   const std::vector<char> &font_bytes) {
  RenderLayout window = create_source_window_layout(line, context);
  if (!check(static_cast<bool>(window),
             "shapes the source-resolved mixed-direction window"))
    return false;

  plainroot_render_text_metrics_v1 window_metrics{};
  window_metrics.struct_size = sizeof(window_metrics);
  if (!plainroot_render_text_layout_metrics_v1(window.get(), &window_metrics))
    return false;
  LayoutSnapshot ui;
  if (!check(capture_ui_window_layout(line, font_bytes, window_metrics.advance_x, &ui),
             "passes the editor source window through plainroot-ui"))
    return false;

  const std::uint64_t window_end = line.window_offset + line.utf8.size();
  std::vector<plainroot_render_text_glyph_v1> expected_glyphs;
  for (std::size_t index = 0;
       index < plainroot_render_text_layout_glyph_count(full); ++index) {
    plainroot_render_text_glyph_v1 glyph{};
    glyph.struct_size = sizeof(glyph);
    if (!plainroot_render_text_layout_glyph_v1(full, index, &glyph))
      return false;
    if (glyph.cluster >= line.window_offset && glyph.cluster < window_end)
      expected_glyphs.push_back(glyph);
  }

  const std::size_t actual_glyph_count =
      plainroot_render_text_layout_glyph_count(window.get());
  if (!check(!expected_glyphs.empty() &&
                 expected_glyphs.size() == actual_glyph_count,
             "full and source-window layouts contain the same visible glyphs")) {
    std::cerr << "  window offset=" << line.window_offset
              << " bytes=" << line.utf8.size()
              << " expected glyphs=" << expected_glyphs.size()
              << " actual glyphs=" << actual_glyph_count << '\n';
    std::cerr << "  expected first clusters:";
    for (std::size_t index = 0;
         index < std::min<std::size_t>(12, expected_glyphs.size()); ++index)
      std::cerr << ' ' << expected_glyphs[index].cluster - line.window_offset
                << ':' << expected_glyphs[index].glyph_id;
    std::cerr << "\n  actual first clusters:";
    for (std::size_t index = 0;
         index < std::min<std::size_t>(12, actual_glyph_count); ++index) {
      plainroot_render_text_glyph_v1 glyph{};
      glyph.struct_size = sizeof(glyph);
      if (!plainroot_render_text_layout_glyph_v1(window.get(), index, &glyph))
        break;
      std::cerr << ' ' << glyph.cluster << ':' << glyph.glyph_id;
    }
    std::cerr << "\n  expected last clusters:";
    for (std::size_t index = expected_glyphs.size() > 12
                                 ? expected_glyphs.size() - 12
                                 : 0;
         index < expected_glyphs.size(); ++index)
      std::cerr << ' '
                << expected_glyphs[index].cluster - line.window_offset << ':'
                << expected_glyphs[index].glyph_id;
    std::cerr << "\n  actual last clusters:";
    for (std::size_t index = actual_glyph_count > 12
                                 ? actual_glyph_count - 12
                                 : 0;
         index < actual_glyph_count; ++index) {
      plainroot_render_text_glyph_v1 glyph{};
      glyph.struct_size = sizeof(glyph);
      if (!plainroot_render_text_layout_glyph_v1(window.get(), index, &glyph))
        break;
      std::cerr << ' ' << glyph.cluster << ':' << glyph.glyph_id;
    }
    std::cerr << "\n  source bidi runs:";
    for (const auto &run : line.source_bidi_visual_runs)
      std::cerr << ' ' << run.byte_start << ".." << run.byte_end << ':'
                << run.direction << '/' << run.resolved_level;
    std::cerr << '\n';
    return false;
  }

  std::vector<std::size_t> logical_run_order(
      line.source_bidi_visual_runs.size());
  for (std::size_t index = 0; index < logical_run_order.size(); ++index)
    logical_run_order[index] = index;
  std::sort(logical_run_order.begin(), logical_run_order.end(),
            [&line](std::size_t left, std::size_t right) {
              return line.source_bidi_visual_runs[left].byte_start <
                     line.source_bidi_visual_runs[right].byte_start;
            });
  const auto run_for_byte = [&line, &logical_run_order](std::uint64_t byte) {
    const auto after = std::upper_bound(
        logical_run_order.begin(), logical_run_order.end(), byte,
        [&line](std::uint64_t value, std::size_t index) {
          return value < line.source_bidi_visual_runs[index].byte_start;
        });
    if (after == logical_run_order.begin())
      return line.source_bidi_visual_runs.size();
    const std::size_t index = *std::prev(after);
    return byte < line.source_bidi_visual_runs[index].byte_end
               ? index
               : line.source_bidi_visual_runs.size();
  };
  const float no_run_origin = std::numeric_limits<float>::quiet_NaN();
  std::vector<float> expected_run_origins(logical_run_order.size(),
                                          no_run_origin);
  std::vector<float> actual_run_origins(logical_run_order.size(),
                                        no_run_origin);
  if (!check(
          ui.glyphs.size() == actual_glyph_count &&
              std::abs(ui.advance_x - window_metrics.advance_x) < 0.1F,
          "UI and renderer keep the same source-window glyph count and width"))
    return false;
  for (std::size_t index = 0; index < actual_glyph_count; ++index) {
    plainroot_render_text_glyph_v1 actual{};
    actual.struct_size = sizeof(actual);
    if (!plainroot_render_text_layout_glyph_v1(window.get(), index, &actual) ||
        ui.glyphs[index].glyph_id != actual.glyph_id ||
        ui.glyphs[index].cluster != actual.cluster ||
        std::abs(ui.glyphs[index].x - actual.x) >= 0.1F ||
        actual.glyph_id != expected_glyphs[index].glyph_id ||
        actual.cluster != expected_glyphs[index].cluster - line.window_offset ||
        std::abs(actual.advance_x - expected_glyphs[index].advance_x) >= 0.1F ||
        std::abs(actual.advance_y - expected_glyphs[index].advance_y) >= 0.1F) {
      std::cerr << "FAIL: source-window glyph differs from full layout at "
                << index << " (window offset " << line.window_offset
                << ", window bytes " << line.utf8.size()
                << ", local cluster " << actual.cluster << ", source byte "
                << (line.window_offset + actual.cluster) << ", glyph "
                << actual.glyph_id << " vs " << expected_glyphs[index].glyph_id
                << ", expected cluster " << expected_glyphs[index].cluster
                << ", advance " << actual.advance_x << " vs "
                << expected_glyphs[index].advance_x << ")\n";
      return false;
    }

    const std::uint64_t paragraph_byte =
        expected_glyphs[index].cluster - line.document_byte_offset;
    const std::size_t run_index = run_for_byte(paragraph_byte);
    if (run_index == line.source_bidi_visual_runs.size())
      return check(false, "maps each glyph into its resolved bidi run");
    if (std::isnan(actual_run_origins[run_index])) {
      actual_run_origins[run_index] = actual.x;
      expected_run_origins[run_index] = expected_glyphs[index].x;
    }
    if (!check(std::abs((actual.x - actual_run_origins[run_index]) -
                        (expected_glyphs[index].x -
                         expected_run_origins[run_index])) < 0.5F,
               "matches glyph positions within each resolved bidi run"))
      return false;
  }

  std::vector<plainroot_render_text_caret_stop_v1> expected_stops;
  for (std::size_t index = 0;
       index < plainroot_render_text_layout_caret_stop_count_v1(full);
       ++index) {
    plainroot_render_text_caret_stop_v1 stop{};
    stop.struct_size = sizeof(stop);
    if (!plainroot_render_text_layout_caret_stop_v1(full, index, &stop))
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
             "full and source-window layouts contain the same interior carets"))
    return false;
  if (!check(ui.carets.size() ==
                 plainroot_render_text_layout_caret_stop_count_v1(window.get()),
             "UI preserves all source-window caret stops"))
    return false;
  /* The bounded layout rebases visual runs locally. Whole-paragraph x values
   * include accumulated float error and glyphs outside the window, so compare
   * the stable logical caret order and affinity here. */
  for (std::size_t index = 0; index < actual_stops.size(); ++index) {
    if (actual_stops[index].utf8_offset !=
            expected_stops[index].utf8_offset - line.window_offset ||
        actual_stops[index].affinity != expected_stops[index].affinity)
      return check(false,
                   "source-window caret order matches the full paragraph");
  }
  if (!check(ui.pointer_event_dispatched &&
                 ui.pointer_hit_offset == ui.pointer_target_offset &&
                 ui.pointer_hit_affinity == ui.pointer_target_affinity,
             "pointer hit-testing selects the clicked caret in a nonzero "
             "source window"))
    return false;
  const std::uint64_t pointer_document_offset =
      line.document_byte_offset + line.window_offset + ui.pointer_hit_offset;
  const bool pointer_matches_full_layout = std::any_of(
      expected_stops.begin(), expected_stops.end(),
      [pointer_document_offset, &ui](const auto &stop) {
        return stop.utf8_offset == pointer_document_offset &&
               stop.affinity == ui.pointer_hit_affinity;
      });
  if (!check(pointer_matches_full_layout,
             "pointer result maps to the same document caret as the complete "
             "paragraph layout"))
    return false;
  for (std::size_t index = 0; index < ui.carets.size(); ++index) {
    plainroot_render_text_caret_stop_v1 renderer_stop{};
    renderer_stop.struct_size = sizeof(renderer_stop);
    if (!plainroot_render_text_layout_caret_stop_v1(window.get(), index,
                                                    &renderer_stop) ||
        ui.carets[index].utf8_offset != renderer_stop.utf8_offset ||
        ui.carets[index].affinity != renderer_stop.affinity ||
        std::abs(ui.carets[index].x - renderer_stop.x) >= 0.1F) {
      std::cerr << "FAIL: UI caret differs from renderer at " << index << '\n';
      return false;
    }
  }

  return true;
}

bool verify_rtl_paragraph_window(
    const std::filesystem::path &directory,
    const std::vector<char> &font_bytes,
    const RenderContext &context) {
  const auto path = directory / "large-document-rtl-paragraph.txt";
  const RemoveFixture remove_fixture(path);

  std::string document = "\xd8\xa7";
  document.append(128 * 1024, '.');
  document.append(" (office ffi 123) \xd8\xb3 ");
  document.append(128 * 1024, '.');
  document.append(" \xd7\x90\xd7\x91\xd7\x92");
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!check(static_cast<bool>(output),
               "creates the RTL paragraph seam fixture") ||
        !check(static_cast<bool>(output.write(
                   document.data(),
                   static_cast<std::streamsize>(document.size()))),
               "writes the RTL paragraph seam fixture"))
      return false;
  }

  RenderLayout full;
  if (!check(create_full_layout(document, context.get(), &full,
                                PLAINROOT_RENDER_TEXT_RTL),
             "shapes the complete RTL-base paragraph"))
    return false;

  LargeDocumentSource source(
      path.string(), nullptr, nullptr,
      LargeDocumentSource::kDefaultBidiVisualIndexLimitBytes, context, "ar");
  if (!check(source.start(), "starts the RTL paragraph source") ||
      !check(source.wait_for_index(15s) && source.progress().index_complete,
             "indexes the RTL paragraph")) {
    source.stop();
    return false;
  }

  ViewLine line;
  const std::size_t office_offset = document.find("office");
  if (!check(office_offset != std::string::npos,
             "places the bidi seam inside the ffi ligature"))
    return false;
  const std::uint64_t remote_offset = office_offset + 3;
  const bool loaded = await_source_window(source, remote_offset, &line);
  source.stop();
  if (!check(loaded, "loads a distant RTL paragraph window")) return false;

  if (!check(line.window_offset == office_offset + 1,
             "aligns the source window to the start of the ffi glyph cluster"))
    return false;

  const bool has_rtl_run = std::any_of(
      line.source_bidi_visual_runs.begin(), line.source_bidi_visual_runs.end(),
      [](const auto &run) {
        return run.direction == PLAINROOT_RENDER_TEXT_RTL;
      });
  const bool has_ltr_run = std::any_of(
      line.source_bidi_visual_runs.begin(), line.source_bidi_visual_runs.end(),
      [](const auto &run) {
        return run.direction == PLAINROOT_RENDER_TEXT_LTR;
      });
  if (line.source_bidi_paragraph_level != 1 || !has_rtl_run || !has_ltr_run) {
    std::cerr << "  paragraph level=" << line.source_bidi_paragraph_level
              << " runs=" << line.source_bidi_visual_runs.size()
              << " has_rtl=" << has_rtl_run << " has_ltr=" << has_ltr_run
              << " window=" << line.window_offset << "+" << line.utf8.size()
              << '\n';
    for (const auto &run : line.source_bidi_visual_runs)
      std::cerr << "  run=" << run.byte_start << ".." << run.byte_end
                << " direction=" << run.direction
                << " level=" << run.resolved_level << '\n';
  }
  if (!check(line.source_bidi_paragraph_level == 1 && has_rtl_run &&
                 has_ltr_run,
             "keeps the RTL paragraph base and both resolved run directions"))
    return false;
  return layout_matches_full_paragraph(line, context.get(), full.get(),
                                       font_bytes);
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  const std::filesystem::path directory(argv[1]);
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (!check(!error, "creates the build-local fixture directory"))
    return 1;

  const std::filesystem::path path =
      directory / "large-document-source-bidi-shaping.txt";
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path),
             "writes a long mixed-script bidi and grapheme fixture"))
    return 1;

  const std::vector<char> font = load_font();
  if (!check(!font.empty(), "loads a font with Arabic coverage"))
    return 1;
  const RenderContext context = create_render_context(font);
  if (!check(static_cast<bool>(context), "creates the text render context"))
    return 1;
  if (!verify_glyph_cluster_window_edges(context)) return 1;

  std::string document;
  {
    std::ifstream input(path, std::ios::binary);
    if (!check(static_cast<bool>(input), "opens the fixture for reference"))
      return 1;
    document.assign(std::istreambuf_iterator<char>(input),
                    std::istreambuf_iterator<char>());
  }

  RenderLayout full;
  if (!check(create_full_layout(document, context.get(), &full),
             "shapes the complete mixed-direction reference paragraph"))
    return 1;

  LargeDocumentSource source(
      path.string(), nullptr, nullptr,
      LargeDocumentSource::kDefaultBidiVisualIndexLimitBytes, context, "ar");
  if (!check(source.start(), "starts the file-backed source") ||
      !check(source.wait_for_index(15s) && source.progress().index_complete,
             "indexes the oversized mixed-script paragraph"))
    return 1;

  std::uint64_t next_window_offset = 0;
  std::size_t window_count = 0;
  bool windows_resolved = true;
  while (next_window_offset < document.size()) {
    ViewLine line;
    if (!check(await_source_window(source, next_window_offset, &line),
               "resolves the next bounded source-bidi window")) {
      windows_resolved = false;
      break;
    }

    const bool contains_rtl_run =
        std::any_of(line.source_bidi_visual_runs.begin(),
                    line.source_bidi_visual_runs.end(), [](const auto &run) {
                      return run.direction == PLAINROOT_RENDER_TEXT_RTL;
                    });
    if (!check(line.windowed && line.byte_length == document.size() &&
                   line.window_offset == next_window_offset &&
                   !line.utf8.empty() &&
                   line.utf8.size() <= LargeDocumentSource::kMaximumLineBytes,
               "returns contiguous viewport bytes within the window budget") ||
        !check(line.paragraph_summary.kind ==
                   plainroot::editor::prototype::ParagraphSummaryKind::unsupported,
               "uses source bidi for the mixed-script paragraph") ||
        !check(line.source_bidi_window_resolved &&
                   !line.source_bidi_visual_runs.empty(),
               "returns paragraph-resolved visual runs") ||
        !check(line.source_bidi_paragraph_level == 0 && contains_rtl_run,
               "retains the LTR base and resolves visible RTL runs") ||
        !check(line.shaping_context_utf8.size() >= line.utf8.size() &&
                   line.shaping_context_item_offset <=
                       line.shaping_context_utf8.size() - line.utf8.size() &&
                   std::string_view(line.shaping_context_utf8)
                           .substr(line.shaping_context_item_offset,
                                   line.utf8.size()) == line.utf8,
               "keeps visible bytes inside their same-revision shaping context")) {
      windows_resolved = false;
      break;
    }

    if (!check(layout_matches_full_paragraph(line, context.get(), full.get(),
                                             font),
               "UI glyphs, carets, and pointer hits match the full paragraph")) {
      windows_resolved = false;
      break;
    }

    const std::uint64_t window_end = line.window_offset + line.utf8.size();
    if (!check(window_end > next_window_offset &&
                   window_end <= document.size(),
               "advances to the next contiguous UTF-8 window boundary")) {
      windows_resolved = false;
      break;
    }
    next_window_offset = window_end;
    ++window_count;
  }

  bool targeted_seams_resolved = windows_resolved;
  const auto verify_targeted_seam = [&](std::string_view label,
                                        std::string_view token,
                                        std::size_t request_delta,
                                        std::size_t expected_start_delta) {
    const std::size_t token_start = document.find(token);
    if (!check(token_start != std::string::npos,
               std::string(label) + " occurs in the fixture"))
      return false;

    const std::size_t requested_offset = token_start + request_delta;
    ViewLine line;
    if (!check(await_source_window(source, requested_offset, &line),
               std::string(label) + " resolves at a targeted source offset"))
      return false;

    std::cerr << "Checking " << label << " at source byte "
              << requested_offset << " (window starts " << line.window_offset
              << ")\n";

    if (!check(line.window_offset == token_start + expected_start_delta,
               std::string(label) + " starts at the expected glyph-cluster edge") ||
        !check(requested_offset >= line.window_offset &&
                   requested_offset < line.window_offset + line.utf8.size(),
               std::string(label) + " target remains inside its source window"))
      return false;

    return layout_matches_full_paragraph(line, context.get(), full.get(), font) &&
           check(true, std::string(label) +
                           " glyphs, caret stops, and pointer hits match the full paragraph");
  };

  if (targeted_seams_resolved) {
    targeted_seams_resolved =
        verify_targeted_seam("Arabic base-plus-mark cluster",
                             "\xd8\xa8\xd9\x91", 3, 0) &&
        verify_targeted_seam("Hebrew base-plus-mark cluster",
                             "\xd7\x91\xd6\xb8", 3, 0) &&
        verify_targeted_seam("emoji ZWJ cluster",
                             "\xf0\x9f\x91\xa9\xe2\x80\x8d"
                             "\xf0\x9f\x92\xbb",
                             5, 0) &&
        verify_targeted_seam("Latin ffi ligature context", "ffi", 2, 0) &&
        verify_targeted_seam("paired-bracket context", "(office ffi)", 1, 1);
  }

  source.stop();
  if (!check(targeted_seams_resolved &&
                 next_window_offset == document.size() &&
                 window_count >= 2,
             "shapes sequential and targeted mixed-script windows across the oversized line"))
    return 1;
  if (!verify_rtl_paragraph_window(directory, font, context)) return 1;
  return 0;
}
