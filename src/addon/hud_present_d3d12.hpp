#pragma once

#include <d3d12.h>

#include <chrono>
#include <cstdint>
#include <memory>

#include "addon/fg_input.hpp"
#include "addon/hud_frame.hpp"
#include "addon/hud_tags.hpp"
#include "color/hud_composer_d3d12.hpp"

namespace nexus::addon {

// HUD-less (design §3, §5): what one Direct3D 12 Present needs to use the game's HUD-less image. Both routes (outer, and ReShade
// before frame generation at the present point) call BeginHudD3D12 once, at the point where NR's target is chosen.
struct HudPresentD3D12 {
  color::HudComposerD3D12* composer = nullptr;
  FgInput* input = nullptr;
  HudSettle* settle = nullptr;
  bool use_wanted = false;          // UICorrection On
  bool early = false;               // ReShade sits before frame generation
  bool effects_on = false;          // ReShade's effects (read before BeginFrame)
  bool technique_expected = false;  // a Nexus technique is expected this frame
  bool inputs_only = false;  // Forced FG Off can use tagged inputs without an FG read.
  D3D12_RESOURCE_STATES back_buffer_state = D3D12_RESOURCE_STATE_PRESENT;
};

struct HudBegun {
  ID3D12Resource* n = nullptr;  // non-null: NR records into N, then the composer's End (if NR applied) and Close follow
  HudReason reason = HudReason::CORRECTION_OFF;
  HudInputs inputs;              // the game's images N was made from, for FgInput::Note
  std::shared_ptr<const void> hold;  // the taken images' references, until the Present's list is submitted
  ID3D12Resource* source = nullptr;
  D3D12_RESOURCE_STATES source_state = D3D12_RESOURCE_STATE_COMMON;
};

// The caller consumes this Present's tags before validation; decides and begins the composer when the frame is usable.
// Records nothing when it returns no N.
HudBegun BeginHudD3D12(const HudPresentD3D12& present, ID3D12GraphicsCommandList* list, ID3D12Resource* back_buffer, uint64_t present_number,
                       std::chrono::steady_clock::time_point now, TakeResult taken);

}  // namespace nexus::addon
