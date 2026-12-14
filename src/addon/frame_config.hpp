#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

#include "color/encoding.hpp"
#include "nr/types.hpp"
#include "sources/look_plan.hpp"
#include "state/compute_shadow.hpp"
#include "ui/settings.hpp"

namespace nexus::addon {

// A route's drain at once (NR's owner moved away from it): its Session goes to OFF with no grace.
inline constexpr std::chrono::milliseconds NO_GRACE{0};

enum class FgPresentPath {
  NORMAL,  // Ordinary frame-generation blocking and placement rules.
  ALL_PRESENTS,  // Allow frame-generation presentations without selecting Before FG.
  BEFORE_PENDING,  // Keep the Before FG stage selected while its Present recording is blocked.
  BEFORE_READY,  // Keep the Before FG stage selected and allow its Present recording.
};

[[nodiscard]] constexpr bool AllowsFrameGeneration(FgPresentPath path) {
  return path == FgPresentPath::ALL_PRESENTS || path == FgPresentPath::BEFORE_READY;
}

[[nodiscard]] constexpr bool IsBeforeFg(FgPresentPath path) {
  return path == FgPresentPath::BEFORE_PENDING || path == FgPresentPath::BEFORE_READY;
}

// Select Before FG without changing permission to record with frame generation.
[[nodiscard]] constexpr FgPresentPath WithBeforeFg(FgPresentPath path) {
  return AllowsFrameGeneration(path) ? FgPresentPath::BEFORE_READY : FgPresentPath::BEFORE_PENDING;
}

// Change recording permission without changing whether Before FG is selected.
[[nodiscard]] constexpr FgPresentPath WithFrameGeneration(FgPresentPath path, bool allowed) {
  if (IsBeforeFg(path)) return allowed ? FgPresentPath::BEFORE_READY : FgPresentPath::BEFORE_PENDING;
  return allowed ? FgPresentPath::ALL_PRESENTS : FgPresentPath::NORMAL;
}

// HUD-less: whether NR may run on the game's HUD-less image at Present. Only UICorrection On uses it.
enum class HudlessUse : uint8_t { NEVER, USE };

[[nodiscard]] inline bool PanelFgOff(const ui::Settings& settings) {
  return settings.fg_multiplier == ui::FgMultiplierOverride::OFF;
}

[[nodiscard]] inline bool PanelFgOffBeforeCorrection(const ui::Settings& settings, bool game_requests_fg) {
  return PanelFgOff(settings) && settings.ui_correction == ui::UiCorrection::ON && game_requests_fg;
}

// The settings one frame runs with on its route: BuildFrameSettings's output (the settings committed by the panel), which a route adjusts on its own copy only to drain at once (NO_GRACE), to run at Present (`source`, `pre_upscale`) or for
// Before FG's outer inputs (ApplyOuterInputs: the three motion fields). Used by the evaluates until the next present.
struct FrameSettings {
  ui::SessionOptions session;
  nr::Controls controls;
  color::Encoding encoding = color::Encoding::AUTO;
  float diffuse_white_nits = 0.f;  // 0 = automatic for the resolved encoding
  ui::PlacementSource source = ui::PlacementSource::AUTO;
  bool allow_cross_queue_passes = false;
  HudlessUse hudless_use = HudlessUse::NEVER;  // UICorrection On
  bool hide_hudless = true;                     // HideHudless
  bool motion_vectors = true;           // MotionVectors is not None, or must act like it is (MotionVectors ==
                                         // Launchpad while placement is inside the game's frame)
  bool motion_vectors_want_launchpad = false;  // MotionVectors == Launchpad (or Lumenite), for the motion
                                                // readout's "Launchpad feeds the presented image only" reason
  float motion_scale_x = 1.f;           // MotionScaleX/Y
  float motion_scale_y = 1.f;
  std::optional<bool> depth_inverted;                        // DepthDirection; nullopt = Game
  bool chained_history = true;                               // ChainedHistory
  state::RestoreMode restore = state::RestoreMode::FULL;     // StateRestore
  ui::ResolutionMode resolution = ui::ResolutionMode::FULL;
  float resolution_scale = 100.f;                            // Resolution = Custom: % of the output
  // Custom width and height scale independently when enabled; otherwise height follows width.
  // A height scale of 100 means the full output height.
  bool resolution_asymmetric = false;
  float resolution_scale_y = 100.f;                          // Resolution = Custom: % of the output's height
  color::Upsampling upsampling = color::Upsampling::EDGE_AWARE;
  // Foveated edge scaling: NR works a grid that keeps the output's centre at full density and thins toward the edges, so the edges cost fewer
  // NR pixels. FoveatedWorkPlan carries these output percentages onto each stage's working grid.
  bool foveation = false;
  uint32_t foveation_width = 55;      // the full-density centre's width, % of the output's width
  uint32_t foveation_height = 55;     // and its height, % of the output's height
  uint32_t foveation_falloff_x = 28;  // fall-off on the left/right sides, % of the output's height
  uint32_t foveation_falloff_y = 15;  // fall-off on the top/bottom sides: short enough that the vertical ramp reaches the edge density
  uint32_t foveation_edge_x = 50;     // density at the left/right edges, in percent (25 to 100, where 100 is off)
  uint32_t foveation_edge_y = 50;     // density at the top/bottom edges
  bool pre_upscale = false;  // NR before DLSS-SR upscales
  ui::NativeNrMode native_nr_mode = ui::NativeNrMode::OFF;
  sources::LookConfig look;  // the look stage, the colour fixes, UI correction, passes 2..10
  bool launchpad_motion = true;       // MotionVectors Auto, Launchpad or Lumenite: the Present path may bind NEXUS_MV
  uint64_t settings_generation = 0u;  // changes with every saved settings change; restarts the retry backoff
  // Passes 2..10's stored "Runs at" (Pass{n}Stage). Without FrameFacts::split_capable every pass runs at pass 1's stage.
  std::array<ui::PassStage, ui::MAX_PASSES - 1u> pass_stages = {};
  // Split chain: a later stage group's own Resolution and "Keep faces here", at [0] After DLSS and [1] Present. Pass 1's group
  // uses `resolution` and Keep faces itself.
  struct StageResolution {
    ui::ResolutionMode mode = ui::ResolutionMode::FULL;
    float scale = 100.f;  // Custom: % of the output
    friend bool operator==(const StageResolution&, const StageResolution&) = default;
  };
  std::array<StageResolution, 2> stage_resolution = {};
  std::array<bool, 2> stage_keep_faces = {};
  friend bool operator==(const FrameSettings&, const FrameSettings&) = default;
};

// What the add-on observed at this present, or decided for it (the route, Before FG, the claims), for the evaluates until the next one.
struct FrameFacts {
  FgPresentPath fg_present_path = FgPresentPath::NORMAL;
  bool game_facing_present = false;  // Observed execution fact, independent of the Present policy.
  std::optional<bool> motion_at_dlss_stage;  // Preserve the game-stage choice when Before FG overrides only Present.
  uint32_t ngx_frame_generation = 0u;                        // live NGX FrameGeneration features (FeatureRegistry)
  bool nr_allowed = true;                                    // NrClaim lets this device load NR
  bool nexus_mv_lumenite = false;    // NEXUS_MV holds Lumenite's vectors (Nexus.fx compiled with NEXUS_USE_LUMENITE): the readouts name it
  bool present_motion_copy = false;   // A native Vulkan context copies DLSS's motion vectors for the Present path (set by the add-on only)
  bool vulkan = false;                // a Vulkan device's bridged context, whose motion line must not name Direct3D 12 or Launchpad (set by the add-on only)
  uint64_t upscaler_creates = 0u;     // the game's DLSS creates on this device so far (FeatureRegistry::UpscalerCreates; set by the add-on only)
  // DLSS was seen on this device and no DLSS feature of its API is live there now (addon::DlssReleased; set by the add-on only): the game
  // released it, or on Direct3D 11 shut NGX down. The context's DlssOffLatch decides from it when the game switched its DLSS off.
  bool dlss_released = false;
  bool marker_rendered_early = false;
  nr::Size early_motion_extent{};
  bool effects_on = false;  // ReShade's effects are on, so NR before effects may wait for their begin-effects event (set by the add-on only)
  // ReShade's RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN is set: the game's camera images, DLSS's among them, are upside down against the back buffer
  // (Unity, for one), so DLSS's motion vectors are flipped for the Present path (set by the add-on only).
  bool dlss_motion_upside_down = false;
  // NR at Present runs natively on this Vulkan device, in the native context (the route the add-on chose; set by the add-on only).
  bool vk_native_present = false;
  // The game created no DLSS on this Vulkan device, so the native context's NR load initialises an NGX core already loaded in the process for the
  // device too (SnippetConfig::initialize_core_for_device; set by the add-on only).
  bool vk_initialize_core = false;
  // This route runs passes at more than one stage (set by the add-on: Direct3D 12 native and the Direct3D 11 DLSS bridge, SplitCapable).
  bool split_capable = false;
  friend bool operator==(const FrameFacts&, const FrameFacts&) = default;
};

// The name of what NEXUS_MV holds, and why none arrived, for the motion readouts.
inline std::string_view NexusMvName(const FrameFacts& facts) { return (facts.nexus_mv_lumenite ? "Lumenite" : "Launchpad"); }
inline std::string_view NoNexusMvReason(const FrameFacts& facts) {
  return (facts.nexus_mv_lumenite ? "no NEXUS_MV this frame (Nexus.fx below Lumenite's Kernel)" : "no NEXUS_MV this frame (Nexus.fx below Launchpad)");
}

// The committed settings for a Present, shared by the add-on and helper.
struct FrameSettingsInputs {
  const ui::Settings* settings = nullptr;
  uint64_t settings_generation = 0u;
};
[[nodiscard]] FrameSettings BuildFrameSettings(const FrameSettingsInputs& inputs);
// The FrameFacts a present starts from: the facts the caller observed, and the Present path the FgPresent setting asks for. The add-on and the helper set
// the rest as they observe or decide it.
struct FrameFactsInputs {
  uint32_t ngx_frame_generation = 0u;
  bool nr_allowed = true;
  bool nexus_mv_lumenite = false;  // Nexus.fx writes Lumenite's vectors into NEXUS_MV (the host's link knows)
};
[[nodiscard]] FrameFacts BuildFrameFacts(const ui::Settings& settings, const FrameFactsInputs& inputs);
// The game-facing present the helper records for Before FG: it is game-facing and BEFORE_READY, effects are off, and Before FG's outer motion
// inputs (BeforeFgMotion) apply.
void ApplyGameFacingPresent(FrameSettings& frame_settings, FrameFacts& facts, const ui::Settings& settings);

}  // namespace nexus::addon
