#pragma once

#include "color/hud_composer_d3d12.hpp"
#include "sources/nr_pipeline.hpp"

namespace nexus::testing {

// Observe the real report windows without consuming samples or adding a runtime queue/callback.
struct HudGpuTimingProbe {
  // Exercise ring exhaustion/failure paths densely; production keeps its one-in-sixteen cadence.
  static void EveryRecording(color::HudGpuTimingD3D12& timer) { timer.sample_period_ = 1u; }
  static void EveryRecording(color::HudComposerD3D12& composer) { EveryRecording(*composer.timing_); }
  static void Expire(color::HudGpuTimingD3D12& timer) { timer.latest_time_ -= std::chrono::seconds(3); }
  static void Report(color::HudGpuTimingD3D12& timer, const color::HudGpuSample& sample, uint64_t sequence) {
    timer.Report(sample, sequence);
  }
  static std::vector<color::HudGpuSample> Samples(color::HudGpuTimingD3D12& timer) {
    timer.Poll();
    std::vector<color::HudGpuSample> samples;
    for (const auto& window : timer.report_) samples.insert(samples.end(), window.samples.begin(), window.samples.end());
    return samples;
  }
  static std::vector<color::HudGpuSample> Samples(color::HudComposerD3D12& composer) {
    return composer.timing_ ? Samples(*composer.timing_) : std::vector<color::HudGpuSample>{};
  }
  static std::vector<color::HudGpuSample> Samples(sources::NrPipeline& pipeline, uint32_t stage = 2u) {
    const auto& timer = pipeline.stage_timing_[stage];
    return timer ? Samples(*timer) : std::vector<color::HudGpuSample>{};
  }
};

}  // namespace nexus::testing
