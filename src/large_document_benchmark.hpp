#pragma once

#include <string_view>

namespace plainroot::editor::prototype {

bool run_large_document_benchmark(std::string_view path);
bool run_large_document_save_benchmark(std::string_view source_path,
                                       std::string_view target_path);

}  // namespace plainroot::editor::prototype
