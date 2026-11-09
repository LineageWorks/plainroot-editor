#pragma once

#include <plainroot/toolkit/toolkit.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

namespace plainroot::editor {

struct LargeDocumentSaveProbeState;

class LargeDocumentSaveResponsivenessProbe final {
 public:
  struct Stats {
    std::size_t samples = 0;
    std::size_t pending_samples = 0;
    bool failed = false;
    double p50_ms = 0.0;
    double p95_ms = 0.0;
    double p99_ms = 0.0;
    double max_ms = 0.0;
    std::vector<double> sample_delays_ms;
  };

  using CompletionFn = void (*)(void* user_data, const Stats& stats);

  LargeDocumentSaveResponsivenessProbe() = default;
  ~LargeDocumentSaveResponsivenessProbe();
  LargeDocumentSaveResponsivenessProbe(
      const LargeDocumentSaveResponsivenessProbe&) = delete;
  LargeDocumentSaveResponsivenessProbe& operator=(
      const LargeDocumentSaveResponsivenessProbe&) = delete;

  bool start(plainroot_toolkit_application* application,
             std::chrono::milliseconds interval =
                 std::chrono::milliseconds(250));
  bool stop_and_report(CompletionFn completion, void* user_data);
  void stop() noexcept;

 private:
  std::shared_ptr<LargeDocumentSaveProbeState> state_;
  std::thread worker_;
};

}  // namespace plainroot::editor
