#include "color/hud_gpu_timing_d3d12.hpp"

#include <algorithm>
#include <cstring>

#include "nr/log.hpp"

namespace nexus::color {

bool HudGpuTimingD3D12::Initialize(ID3D12Device* device, ID3D12Fence* completion_fence) {
  const D3D12_QUERY_HEAP_DESC query = {.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = RING * QUERIES};
  const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = uint64_t{RING} * QUERIES * sizeof(uint64_t), .Height = 1u, .DepthOrArraySize = 1u,
      .MipLevels = 1u, .SampleDesc = {1u, 0u}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  fence_ = completion_fence;
  return SUCCEEDED(device->CreateQueryHeap(&query, IID_PPV_ARGS(&heap_)))
      && SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
          nullptr, IID_PPV_ARGS(&readback_)));
}

bool HudGpuTimingD3D12::Begin(ID3D12GraphicsCommandList* list, bool fused, uint32_t width, uint32_t height, DXGI_FORMAT format, bool hud) {
  Poll();
  if (!list || !heap_ || !readback_ || (hud && !fence_) || current_ >= 0) { ++dropped_; return false; }
  if (recordings_until_sample_ != 0u) { --recordings_until_sample_; return false; }
  recordings_until_sample_ = sample_period_ - 1u;
  for (uint32_t step = 0u; step < RING; ++step) {
    const uint32_t index = (next_ + step) % RING;
    if (slots_[index].pending) continue;
    slots_[index] = {.sample = {.fused = fused, .hud = hud, .width = width, .height = height, .stage = stage_, .format = format},
                    .sequence = ++sample_sequence_, .pending = true};
    current_ = static_cast<int>(index);
    next_ = (index + 1u) % RING;
    Stamp(list, HudGpuStage::TOTAL, false);
    return true;
  }
  ++dropped_;
  return false;
}

void HudGpuTimingD3D12::Stamp(ID3D12GraphicsCommandList* list, HudGpuStage stage, bool end) {
  if (current_ < 0 || !list) return;
  auto& slot = slots_[current_];
  const auto index = static_cast<uint32_t>(stage);
  if (index >= HUD_GPU_STAGES || slot.resolved) return;
  uint32_t& written = end ? slot.ends : slot.starts;
  const uint32_t bit = 1u << index;
  if ((written & bit) != 0u || (end && (slot.starts & bit) == 0u)) return;
  list->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(current_) * QUERIES + index * 2u + (end ? 1u : 0u));
  written |= bit;
}

void HudGpuTimingD3D12::SetFused(bool fused) {
  if (current_ >= 0) slots_[current_].sample.fused = fused;
}

void HudGpuTimingD3D12::Finish(ID3D12GraphicsCommandList* list, bool applied) {
  if (current_ < 0 || slots_[current_].resolved) return;
  if (applied) Stamp(list, HudGpuStage::TOTAL, true);
  auto& slot = slots_[current_];
  // Failed/skipped frames need no readback, but their queries stay reserved until owner completion.
  slot.sample.stages = applied ? slot.starts & slot.ends : 0u;
  slot.applied = applied;
  for (uint32_t i = 0u; i < HUD_GPU_STAGES;) {
    if ((slot.sample.stages & (1u << i)) == 0u) { ++i; continue; }
    const uint32_t first = i++;
    while (i < HUD_GPU_STAGES && (slot.sample.stages & (1u << i)) != 0u) ++i;
    // Resolve only contiguous completed pairs, never an absent/interrupted query.
    const UINT query = static_cast<UINT>(current_) * QUERIES + first * 2u;
    list->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query, (i - first) * 2u,
        readback_.Get(), uint64_t{query} * sizeof(uint64_t));
  }
  slot.resolved = true;
}

void HudGpuTimingD3D12::Submitted(ID3D12CommandQueue* queue, uint64_t completion_value) {
  if (current_ < 0) return;
  auto& slot = slots_[current_];
  // A failed signal quarantines this slot. Never reuse query storage without completion proof.
  slot.fence = completion_value != 0u ? completion_value : UINT64_MAX;
  if (queue) queue->GetTimestampFrequency(&slot.frequency);
  current_ = -1;
}

void HudGpuTimingD3D12::TrackPresent(nr::Timeline& timeline, const nr::Mark& mark, ID3D12CommandQueue* queue) {
  if (current_ < 0) return;
  auto& slot = slots_[current_];
  slot.timeline = &timeline;
  slot.mark = mark;
  if (queue) queue->GetTimestampFrequency(&slot.frequency);
  else slot.submission = timeline.TrackSubmission(mark.recording_token, true);
  current_ = -1;
}

void HudGpuTimingD3D12::Poll() {
  if (!readback_) return;
  const uint64_t completed = fence_ ? fence_->GetCompletedValue() : 0u;
  if (completed == UINT64_MAX) return;  // device removed, not completion proof
  for (uint32_t index = 0u; index < RING; ++index) {
    auto& slot = slots_[index];
    if (!slot.pending) continue;
    if (slot.timeline) {
      if (slot.timeline->CompletedFrame() == UINT64_MAX || !slot.timeline->IsReusable(slot.mark)) continue;
    } else if (!fence_ || slot.fence == 0u || slot.fence > completed) continue;
    if (slot.submission) slot.frequency = slot.timeline->TimestampFrequency(slot.submission.get());
    if (slot.applied && slot.resolved && slot.frequency != 0u) {
      const SIZE_T offset = static_cast<SIZE_T>(index) * QUERIES * sizeof(uint64_t);
      const D3D12_RANGE range = {offset, offset + QUERIES * sizeof(uint64_t)};
      void* mapped = nullptr;
      if (SUCCEEDED(readback_->Map(0u, &range, &mapped))) {
        bool valid = true;
        for (uint32_t i = 0u; i < HUD_GPU_STAGES; ++i) {
          if ((slot.sample.stages & (1u << i)) == 0u) continue;
          uint64_t stamps[2];
          std::memcpy(stamps, static_cast<const uint8_t*>(mapped) + offset + size_t(i) * 2u * sizeof(uint64_t), sizeof(stamps));
          if (stamps[1] < stamps[0]) { valid = false; break; }
          slot.sample.ms[i] = double(stamps[1] - stamps[0]) * 1000. / double(slot.frequency);
        }
        const D3D12_RANGE no_writes{};
        readback_->Unmap(0u, &no_writes);
        if (valid) Report(slot.sample, slot.sequence);
      }
    }
    slot.submission.reset();
    slot.pending = false;
  }
}

bool detail::HudGpuReportWindow::Push(const HudGpuSample& sample, Clock::time_point now) {
  if (samples.size() == SAMPLES || (!samples.empty() && (samples.front().width != sample.width
      || samples.front().height != sample.height || samples.front().format != sample.format))) samples.clear();
  samples.push_back(sample);
  if (samples.size() < SAMPLES || now - last_report < std::chrono::seconds(10)) return false;
  last_report = now;
  return true;
}

void HudGpuTimingD3D12::Report(const HudGpuSample& sample, uint64_t sequence) {
  const auto now = detail::HudGpuReportWindow::Clock::now();
  // Publish the actual latest measurement. Averaging lets a startup spike linger for seconds at the
  // sparse sampling cadence. Ring-slot order and delayed completions must not roll the readout back.
  if (sequence > latest_sequence_ && (sample.stages & (1u << static_cast<uint32_t>(HudGpuStage::NR))) != 0u
      && (sample.stages & (1u << static_cast<uint32_t>(HudGpuStage::TOTAL))) != 0u) {
    latest_nr_ms_ = sample.ms[static_cast<uint32_t>(HudGpuStage::NR)];
    latest_total_ms_ = sample.ms[static_cast<uint32_t>(HudGpuStage::TOTAL)];
    latest_sequence_ = sequence;
    latest_time_ = now;
  }
  auto& report = report_[sample.hud ? (sample.fused ? 1u : 0u) : 2u];
  if (!report.Push(sample, now)) return;
  const auto& window = report.samples;
  std::array<double, HUD_GPU_STAGES> mean{};
  std::array<double, detail::HudGpuReportWindow::SAMPLES> totals{}, tails{};
  double tail = 0.;
  for (size_t index = 0u; index < window.size(); ++index) {
    const auto& value = window[index];
    for (uint32_t i = 0; i < HUD_GPU_STAGES; ++i) mean[i] += value.ms[i] / double(window.size());
    tail += value.TailMs() / double(window.size());
    totals[index] = value.ms[static_cast<uint32_t>(HudGpuStage::TOTAL)];
    tails[index] = value.TailMs();
  }
  std::sort(totals.begin(), totals.end());
  std::sort(tails.begin(), tails.end());
  const size_t p50 = (totals.size() - 1u) / 2u, p95 = (totals.size() * 95u - 1u) / 100u;
  if (!sample.hud && sample.stage >= 3u) {
    nr::Logf(nr::LogLevel::INFO, "Capture GPU {} {}x{} format={} n={} (ms): mean={:.4f} p50={:.4f} p95={:.4f} dropped={}",
             sample.stage == 3u ? "MV+projection" : "depth", sample.width, sample.height, static_cast<int>(sample.format),
             window.size(), mean[0], totals[p50], totals[p95], dropped_);
    return;
  }
  if (!sample.hud && sample.stage < 2u) {
    constexpr const char* names[] = {"before-upscaling", "after-DLSS"};
    nr::Logf(nr::LogLevel::INFO,
        "NR GPU {} {}x{} format={} n={} (ms): NR={:.4f} total={:.4f} total-p50={:.4f} total-p95={:.4f}; dropped={}",
        names[sample.stage], sample.width, sample.height, static_cast<int>(sample.format), window.size(),
        mean[3], mean[0], totals[p50], totals[p95], dropped_);
    return;
  }
  nr::Logf(nr::LogLevel::INFO,
      "{} {} {}x{} format={} n={} (ms): {}={:.4f} encode={:.4f} NR={:.4f} look={:.4f} F-copy={:.4f} decode={:.4f} compose={:.4f} fused={:.4f} tail={:.4f} tail-p50={:.4f} tail-p95={:.4f} total={:.4f} total-p50={:.4f} total-p95={:.4f}; dropped={}",
      sample.hud ? "HUD GPU" : "NR GPU", sample.hud ? (sample.fused ? "fused" : "split") : "present",
      sample.width, sample.height, static_cast<int>(sample.format), window.size(), sample.hud ? "H-copy" : "source-copy",
      mean[1], mean[2], mean[3], mean[4], mean[5], mean[6], mean[7], mean[8], tail, tails[p50], tails[p95], mean[0], totals[p50], totals[p95], dropped_);
}

}  // namespace nexus::color
