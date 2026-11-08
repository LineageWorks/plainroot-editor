#pragma once

#include <cstdint>
#include <string_view>

namespace plainroot::editor::prototype {

struct LargeDocumentMemoryProfile;

void report_large_document_memory_profile(
    std::string_view stage, const LargeDocumentMemoryProfile &profile);
bool run_large_document_benchmark(std::string_view path);
bool run_large_document_search_benchmark(std::string_view path,
                                        std::uint32_t samples);
bool run_large_document_save_benchmark(std::string_view source_path,
                                       std::string_view target_path);

}  // namespace plainroot::editor::prototype
