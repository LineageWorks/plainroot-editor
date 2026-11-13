#include "large_document_source_prototype.hpp"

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

using RenderContext =
    std::unique_ptr<plainroot_render_text_context, RenderContextDeleter>;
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
  return RenderContext(plainroot_render_text_context_create_v1(&options));
}

bool write_fixture(const std::filesystem::path &path) {
  constexpr std::size_t arabic_bytes = 320 * 1024;
  constexpr std::size_t chunk_bytes = 64 * 1024;
  constexpr std::string_view arabic_letter_with_mark = "\xd8\xa8\xd9\x91";
  static_assert(arabic_bytes % arabic_letter_with_mark.size() == 0);
  static_assert(chunk_bytes % arabic_letter_with_mark.size() == 0);

  std::string chunk;
  try {
    chunk.reserve(chunk_bytes);
    while (chunk.size() < chunk_bytes)
      chunk.append(arabic_letter_with_mark);
  } catch (...) {
    return false;
  }

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output)
    return false;
  output.write("abc ", 4);
  for (std::size_t written = 0; written < arabic_bytes;
       written += chunk.size()) {
    output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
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
  if (source.request_line_window(1, 1, 1, offset,
                                 source.progress().document_revision,
                                 &request_id) != RequestStatus::queued)
    return false;

  const auto deadline = std::chrono::steady_clock::now() + 30s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion)) {
      if (completion.request_id != request_id ||
          completion.kind != CompletionKind::source_bidi_refinement)
        continue;
      if (completion.error != plainroot::editor::prototype::SourceError::none ||
          completion.lines.size() != 1 ||
          !completion.lines[0].source_bidi_window_resolved)
        return false;
      *line = std::move(completion.lines[0]);
      return true;
    }
  }
  return false;
}

bool create_full_layout(const std::string &document,
                        const plainroot_render_text_context *context,
                        RenderLayout *layout) {
  if (layout == nullptr || document.size() > UINT32_MAX)
    return false;
  plainroot_render_text_layout_options_v2 options{};
  options.struct_size = sizeof(options);
  options.base.struct_size = sizeof(options.base);
  options.base.utf8 = document.data();
  options.base.utf8_length = static_cast<std::uint32_t>(document.size());
  options.base.font_size = 16.0F;
  options.base.direction = PLAINROOT_RENDER_TEXT_LTR;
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
  bounds.width = 800.0F;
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

float actual_glyph_origin(const plainroot_render_text_layout *layout) {
  plainroot_render_text_glyph_v1 glyph{};
  glyph.struct_size = sizeof(glyph);
  if (plainroot_render_text_layout_glyph_count(layout) == 0 ||
      !plainroot_render_text_layout_glyph_v1(layout, 0, &glyph))
    return 0.0F;
  return glyph.x;
}

bool layout_matches_full_paragraph(const ViewLine &line,
                                   const plainroot_render_text_context *context,
                                   const plainroot_render_text_layout *full,
                                   const std::vector<char> &font_bytes) {
  RenderLayout window = create_source_window_layout(line, context);
  if (!check(static_cast<bool>(window),
             "shapes the source-resolved mixed-direction window"))
    return false;

  LayoutSnapshot ui;
  if (!check(capture_ui_window_layout(line, font_bytes, &ui),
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
             "full and source-window layouts contain the same visible glyphs"))
    return false;
  const float actual_origin = actual_glyph_origin(window.get());
  plainroot_render_text_metrics_v1 window_metrics{};
  window_metrics.struct_size = sizeof(window_metrics);
  if (!plainroot_render_text_layout_metrics_v1(window.get(), &window_metrics))
    return false;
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
        std::abs(actual.advance_y - expected_glyphs[index].advance_y) >= 0.1F ||
        std::abs((actual.x - actual_origin) -
                 (expected_glyphs[index].x - expected_glyphs.front().x)) >=
            0.5F) {
      std::cerr << "FAIL: source-window glyph differs from full layout at "
                << index << " (source byte "
                << (line.window_offset + actual.cluster) << ")\n";
      return false;
    }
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

  for (std::size_t index = 0; index < actual_stops.size(); ++index) {
    if (actual_stops[index].utf8_offset !=
            expected_stops[index].utf8_offset - line.window_offset ||
        actual_stops[index].affinity != expected_stops[index].affinity ||
        std::abs((actual_stops[index].x - actual_stops.front().x) -
                 (expected_stops[index].x - expected_stops.front().x)) >=
            0.5F) {
      std::cerr << "FAIL: source-window caret differs from full layout at "
                << index << " (local byte " << actual_stops[index].utf8_offset
                << ")\n";
      return false;
    }
  }
  return true;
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
             "writes one mixed-direction Arabic combining paragraph"))
    return 1;

  const std::vector<char> font = load_font();
  if (!check(!font.empty(), "loads a font with Arabic coverage"))
    return 1;
  const RenderContext context = create_render_context(font);
  if (!check(static_cast<bool>(context), "creates the text render context"))
    return 1;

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

  LargeDocumentSource source(path.string());
  if (!check(source.start(), "starts the file-backed source") ||
      !check(source.wait_for_index(15s) && source.progress().index_complete,
             "indexes the oversized mixed-direction paragraph"))
    return 1;

  ViewLine first;
  ViewLine second;
  const bool windows_resolved =
      await_source_window(source, 48 * 1024, &first) &&
      await_source_window(source, 240 * 1024, &second);
  source.stop();
  if (!check(windows_resolved,
             "resolves two distant bounded source-bidi windows"))
    return 1;

  for (const ViewLine *line : {&first, &second}) {
    const bool contains_rtl_run =
        std::any_of(line->source_bidi_visual_runs.begin(),
                    line->source_bidi_visual_runs.end(), [](const auto &run) {
                      return run.direction == PLAINROOT_RENDER_TEXT_RTL;
                    });
    if (!check(line->windowed && line->byte_length == document.size() &&
                   line->window_offset > 0 &&
                   line->utf8.size() <= LargeDocumentSource::kMaximumLineBytes,
               "keeps each viewport within its bounded byte budget") ||
        !check(
            line->paragraph_summary.kind ==
                plainroot::editor::prototype::ParagraphSummaryKind::unsupported,
            "uses source bidi for the mixed-script paragraph") ||
        !check(line->source_bidi_window_resolved &&
                   !line->source_bidi_visual_runs.empty(),
               "returns paragraph-resolved visual runs") ||
        !check(line->source_bidi_paragraph_level == 0 && contains_rtl_run,
               "retains the LTR base while resolving the visible Arabic run as "
               "RTL") ||
        !check(line->shaping_context_utf8.size() >= line->utf8.size() &&
                   line->shaping_context_item_offset <=
                       line->shaping_context_utf8.size() - line->utf8.size() &&
                   std::string_view(line->shaping_context_utf8)
                           .substr(line->shaping_context_item_offset,
                                   line->utf8.size()) == line->utf8,
               "keeps the visible bytes inside their same-revision shaping "
               "context"))
      return 1;

    if (!check(
            layout_matches_full_paragraph(*line, context.get(), full.get(),
                                          font),
            "editor UI source windows match full-paragraph glyphs and carets"))
      return 1;
  }
  return 0;
}
