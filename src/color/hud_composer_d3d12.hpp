#pragma once
#include "color/snapshot_timing.hpp"

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "color/color_pipeline.hpp"
#include "color/hud_gpu_timing_d3d12.hpp"

namespace nexus::color {

// HUD-less (design §4): the Direct3D 12 composer. Begin reserves N. NR snapshots the game's H directly, then decodes into N.
// End reuses that snapshot to put the HUD back: back buffer = F + (1 - A) * (N - H), F the frame NR left untouched; Close always
// follows and leaves N where DLSS-G reads it (N_REST_STATE, measured 23 November). Every game resource goes back to the state its
// tag gave. Descriptors, images and pipelines come from the native device. Not thread-safe: the caller's lock.
class HudComposerD3D12 {
 public:
  static constexpr uint32_t RING = 4u;  // HUD_RING 3 plus one: frame generation keeps up to three frames in flight
  static constexpr uint64_t RETIRE_PRESENTS = 16u;  // HUD_RETIRE_PRESENTS: presents a retired ring waits before it is freed
  static constexpr D3D12_RESOURCE_STATES N_REST_STATE = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

  HudComposerD3D12() = default;
  HudComposerD3D12(const HudComposerD3D12&) = delete;
  HudComposerD3D12& operator=(const HudComposerD3D12&) = delete;
  ~HudComposerD3D12();

  bool Initialize(ID3D12Device* native_device, std::string* error);

  struct Inputs {
    ID3D12Resource* back_buffer = nullptr;
    D3D12_RESOURCE_STATES back_buffer_state = D3D12_RESOURCE_STATE_PRESENT;
    ID3D12Resource* hudless = nullptr;
    D3D12_RESOURCE_STATES hudless_state = D3D12_RESOURCE_STATE_COMMON;
    ID3D12Resource* opacity = nullptr;
    D3D12_RESOURCE_STATES opacity_state = D3D12_RESOURCE_STATE_COMMON;
    bool opacity_from_ui_colour = false;
    bool owned_hudless = false;
    std::array<std::shared_ptr<SnapshotTiming>, 2> capture{};
  };
  // Reserve N and leave it in PRESENT for NR, without copying H. Null, recording nothing, when no pass or slot is free (its N
  // is still held, or its last submission has not finished) or an image could not be made: the frame is hidden.
  ID3D12Resource* Begin(ID3D12GraphicsCommandList* list, const Inputs& inputs, uint64_t present_number,
                       std::shared_ptr<const void> snapshots = {});
  // After NR applied into N: reuse its raw H snapshot (both shader-read states), copy F and compose.
  // False records nothing: never publish N without a successful composition.
  bool End(ID3D12GraphicsCommandList* list, ID3D12Resource* source_snapshot);
  bool ReadSnapshot(ID3D12GraphicsCommandList* list, ID3D12Resource* source, DXGI_FORMAT view);
  // Fuse compatible FP16 or RGB10 decode/composition. Prepare after checking the pipeline, then always Complete.
  bool PrepareFusedDecode(ID3D12GraphicsCommandList* list, DecodePass& pass);
  void CompleteFusedDecode(ID3D12GraphicsCommandList* list, bool decoded);
  void BeginTiming(ID3D12GraphicsCommandList* list);
  void Timing(ID3D12GraphicsCommandList* list, HudGpuStage stage, bool end);
  [[nodiscard]] std::weak_ptr<const HudGpuTimingD3D12> TimingSource() const { return timing_; }
  // Always after Begin: N to N_REST_STATE.
  void Close(ID3D12GraphicsCommandList* list);
  // After the list with this frame's commands was executed on `queue`: the slot is busy until this signal.
  void Submitted(ID3D12CommandQueue* queue);
  // Keeps the current slot's N alive (FgInput's entry and the evaluate hold it).
  [[nodiscard]] std::shared_ptr<const void> Owner() const;
  // Frees retired rings whose presents have passed, whose work finished and whose N nobody holds.
  void Retire(uint64_t present_number);
  // No longer wanted (UICorrection left On, or DLSS-G stopped reading Nexus's output): the ring retires as on a size change.
  void Release(uint64_t present_number);
  void Destroy();

 private:
  friend struct nexus::testing::HudGpuTimingProbe;
  struct Image {
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
  };
  struct Slot {
    std::shared_ptr<Image> n;
    std::shared_ptr<const void> snapshots;  // Keep pooled copies out of circulation until the reader fence passes.
    std::array<std::shared_ptr<SnapshotTiming>, 2> capture{};
    uint64_t frequency = 0;
    uint64_t fence_value = 0u;  // signalled when the slot's last frame finished
    bool pending = false;       // begun, not yet submitted
  };
  struct Ring {
    uint32_t width = 0u, height = 0u;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::array<Slot, RING> slots;
    Microsoft::WRL::ComPtr<ID3D12Resource> final_copy;    // F, typeless
    uint64_t retired_at = 0u;
  };
  bool EnsureRing(ID3D12Resource* back_buffer, uint64_t present_number);
  ID3D12PipelineState* PipelineFor(DXGI_FORMAT target_format);
  void CopyFinal(ID3D12GraphicsCommandList* list, ID3D12Resource* decoded = nullptr);
  void RestoreFinal(ID3D12GraphicsCommandList* list);

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_;
  std::unordered_map<DXGI_FORMAT, Microsoft::WRL::ComPtr<ID3D12PipelineState>> pipelines_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srv_heap_;  // shader-visible, four per slot
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_heap_;  // one per slot
  uint32_t srv_size_ = 0u, rtv_size_ = 0u;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  uint64_t fence_value_ = 0u;
  std::unique_ptr<Ring> ring_;
  std::vector<std::unique_ptr<Ring>> retiring_;
  bool allocation_warned_ = false;  // diagnostics only; failed allocations never block retries
  // The frame in progress.
  std::array<double, 2> capture_ms_{};
  std::array<unsigned, 2> capture_count_{};
  Inputs frame_;
  uint32_t slot_ = 0u;
  bool reading_snapshot_ = false;
  bool begun_ = false;
  bool ended_ = false;
  bool fused_ = false, preparing_fused_ = false;
  std::shared_ptr<HudGpuTimingD3D12> timing_;
  uint32_t next_slot_ = 0u;
  uint32_t composed_ = 0, difference_ = 0, switches_ = 0;
  std::optional<bool> last_difference_;
};

}  // namespace nexus::color
