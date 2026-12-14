#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <vector>

#include "nr/timeline.hpp"

namespace nexus::testing { struct HudGpuTimingProbe; }

namespace nexus::color {

enum class HudGpuStage : uint32_t { TOTAL, SOURCE_COPY, ENCODE, NR, LOOK, FINAL_COPY, DECODE, COMPOSE, FUSED_DECODE, COUNT };
inline constexpr uint32_t HUD_GPU_STAGES = static_cast<uint32_t>(HudGpuStage::COUNT);

struct HudGpuSample {
  bool fused = false;
  bool hud = true;  // false: ordinary Present without HUD composition
  uint32_t width = 0u, height = 0u;
  uint32_t stage = 2u;  // Before upscaling, After DLSS, Present
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  std::array<double, HUD_GPU_STAGES> ms{};
  uint32_t stages = 0u;  // completed pairs only; an absent stage is not a zero-time measurement
  [[nodiscard]] double TailMs() const {
    return ms[static_cast<uint32_t>(HudGpuStage::FINAL_COPY)] + ms[static_cast<uint32_t>(HudGpuStage::DECODE)]
        + ms[static_cast<uint32_t>(HudGpuStage::COMPOSE)] + ms[static_cast<uint32_t>(HudGpuStage::FUSED_DECODE)];
  }
};

namespace detail {
// Bounded, non-overlapping windows; discarded windows require no percentile work.
struct HudGpuReportWindow {
  using Clock = std::chrono::steady_clock;
  static constexpr size_t SAMPLES = 120u;
  std::vector<HudGpuSample> samples;
  Clock::time_point last_report = Clock::now();
  bool Push(const HudGpuSample& sample, Clock::time_point now);
};
}  // namespace detail

// Timestamp/readback slots are reused after the owner fence or the existing Present timeline.
// Poll never waits, and a full ring simply drops a timing sample rather than slowing the game.
class HudGpuTimingD3D12 {
 public:
  explicit HudGpuTimingD3D12(uint32_t stage = 2u) : stage_(stage) {}
  bool Initialize(ID3D12Device* device, ID3D12Fence* completion_fence = nullptr);
  bool Begin(ID3D12GraphicsCommandList* list, bool fused, uint32_t width, uint32_t height, DXGI_FORMAT format, bool hud = true);
  void Stamp(ID3D12GraphicsCommandList* list, HudGpuStage stage, bool end);
  void SetFused(bool fused);
  void Finish(ID3D12GraphicsCommandList* list, bool applied);
  // Pass the value already signalled by the owner; 0 quarantines the slot. Never signals a queue.
  void Submitted(ID3D12CommandQueue* queue, uint64_t completion_value);
  // One-shot ordinary Present recording: use its existing frame completion, without another queue signal.
  void TrackPresent(nr::Timeline& timeline, const nr::Mark& mark, ID3D12CommandQueue* queue);
  void Poll();
  [[nodiscard]] uint64_t Dropped() const { return dropped_; }
  [[nodiscard]] uint32_t Stage() const { return stage_; }
  // The newest completed sample's stage times, without smoothing: the NR stage (the model evaluates)
  // and the whole recording (TOTAL). False until both stamps are read back, or after two seconds without a new sample.
  [[nodiscard]] bool Latest(double& nr_ms, double& total_ms) const {
    if (latest_sequence_ == 0u || detail::HudGpuReportWindow::Clock::now() - latest_time_ > std::chrono::seconds(2)) return false;
    nr_ms = latest_nr_ms_;
    total_ms = latest_total_ms_;
    return true;
  }

 private:
  friend struct nexus::testing::HudGpuTimingProbe;
  static constexpr uint32_t RING = 16u, QUERIES = HUD_GPU_STAGES * 2u;
  struct Slot {
    HudGpuSample sample;
    uint32_t starts = 0u, ends = 0u;
    uint64_t fence = 0u, frequency = 0u, sequence = 0u;
    nr::Timeline* timeline = nullptr;
    nr::Mark mark;
    std::shared_ptr<nr::Timeline::SubmissionProof> submission;
    bool pending = false, resolved = false, applied = false;
  };
  void Report(const HudGpuSample& sample, uint64_t sequence);
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  std::array<Slot, RING> slots_{};
  std::array<detail::HudGpuReportWindow, 3> report_;  // HUD split, HUD fused, ordinary Present
  double latest_nr_ms_ = 0.0, latest_total_ms_ = 0.0;
  uint64_t sample_sequence_ = 0u, latest_sequence_ = 0u;
  detail::HudGpuReportWindow::Clock::time_point latest_time_{};
  int current_ = -1;
  uint32_t next_ = 0u;
  uint32_t stage_ = 2u;
  uint32_t sample_period_ = 16u, recordings_until_sample_ = 0u;  // first recording, then one in sixteen
  uint64_t dropped_ = 0u;
};

}  // namespace nexus::color
