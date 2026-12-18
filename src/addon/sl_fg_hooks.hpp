#pragma once

// The Streamline frame-generation hooks (addon/sl_fg_hooks.{hpp,cpp}).
//
// The live FG multiplier and Dynamic MFG overrides, ported from MFGAdaUnlock-RenoDx's
// framecount.hpp. Streamline games obtain slDLSSGSetOptions/slDLSSGGetState through
// sl.interposer.dll's slGetFeatureFunction, once, during DLSS-G setup -- so that export is
// hooked and the game is handed wrappers. The wrappers rewrite numFramesToGenerate
// (generated frames: 2x -> 1, 3x -> 2, 4x -> 3) in an addon-owned copy and submit NVIDIA's
// eDynamic mode for Dynamic MFG; the game's own structures are never written. Normal multiplier
// overrides leave Off alone and fall back to the game's request on rejection. The Off multiplier
// submits real Off, reports rejection, and never falls back to On.

#include <cstdint>
#include <string_view>
namespace sl { struct ViewportHandle; }

namespace nexus::addon::slfg {

// 0 = leave the game's request alone; 2..6 = force that exact multiplier. Applied on the
// game's next enabled slDLSSGSetOptions call (no restart, no config reload).
void SetForceMultiplier(uint32_t multiplier);

// FG multiplier Off: keep the game's request for restoration, but submit real Off to Streamline.
// This does not manufacture HUD inputs or skip/fake a successful NGX evaluate.
void SetPanelFgOff(bool enabled);
[[nodiscard]] bool PanelFgOffWanted();
[[nodiscard]] bool PanelFgOffActive();  // true only after the backend accepted this mode's Off
// Original game request, before addon overrides. False before a supported enabled request or after shutdown.
// Panel/preset replays and the panel's FG Off request do not change it.
[[nodiscard]] bool GameRequestsFrameGeneration();
void NoteFgEvaluate();
// Dynamic MFG: submit DLSSGMode::eDynamic and let NVIDIA's provider own multiplier selection
// and pacing. `target_fps` 0 = follow the active display refresh rate.
void SetDynamicMfg(bool enabled, uint32_t target_fps);

// XMX owns the multiplier through its own ported model (src/xmx/), so the provider is never asked
// for NVIDIA's Dynamic MFG: that row stands down while this is on.
void SetXmxMode(bool xmx);

// The game's graphics API, observed by the add-on at Present; Dynamic MFG is D3D12-only.
void NotifyDynamicD3D12(bool d3d12);

// Installs the slGetFeatureFunction hook once sl.interposer.dll is mapped. Must land before
// the game asks for the function pointer (it asks once); call from every poll.
void EnsureSlFgHooks();

// Route A requests use the same Off/multiplier/preset policy without impersonating the game.
bool RequestAddedFrameGeneration(const sl::ViewportHandle& viewport, bool enabled, bool retain_resources = false);
// Provider detours must not interpret addon policy submissions as native game mode changes.
bool SubmittingOptions();
void ObserveFeatureFunction(uint32_t feature, const char* name, void*& function);
void BindFeatureResolver(void* resolver);

// Bracket slShutdown: invalidate plugin-owned addresses and runtime caches before unloading,
// then allow fresh slGetFeatureFunction queries. Panel choices and the interposer hook survive.
void BeforeShutdown();
void AfterShutdown();

// Re-submits a pending panel change through the cached last enabled submission, so the multiplier
// and Dynamic MFG land without the game's own next call. Called from the add-on's Present poll.
void RefreshFromPanel();

// The DLSS Frame Generation model preset's live switch (addon/fg_preset.hpp): the provider caches its
// model configuration at the first FG create, so a new preset only lands while no FG feature lives.
// While a panel choice is pending this submits Off for one drain (without resource retention), lets the
// release empty the provider's cache, then resubmits the game's own request. Called from the add-on's
// Present poll; a no-op in a game without Streamline.
void FgPresetTick();

// What the DLSS-G runtime last accepted, for the panel's live row: the presented frames per real frame
// (1 when frame generation is off), whether that count is the panel's own rather than the game's, and
// whether Dynamic MFG owns the selection (its multiplier belongs to the provider, so multiplier is then
// 1 and dynamic says why). Before any submission: 1, false, false.
struct LiveState {
  uint32_t multiplier = 1u;
  bool panel_multiplier = false;
  bool dynamic = false;
  bool streamline = false;  // the game's frame generation goes through Streamline (a live preset switch is possible)
  bool switching = false;   // the FG preset's drain is in progress right now
  bool panel_fg_off_wanted = false;
  bool panel_fg_off_active = false;
  bool panel_fg_off_refused = false;
  bool panel_fg_off_unsupported = false;
  uint64_t fg_evaluates = 0u;  // calls observed since enabling panel Off, not GPU dispatches
  uint32_t presented_batch = 0u;  // last real GetState answer, 0 when none was observed
  // Dynamic MFG's own gates, for its row: what the panel asked for, whether every gate allows it right
  // now, and which one refused when it does not (support not yet reported, or reported unsupported;
  // declined after the runtime refused a submission).
  bool dynamic_wanted = false;
  bool dynamic_ready = false;
  bool dynamic_supported = false;
  bool dynamic_support_known = false;
  bool dynamic_declined = false;
  bool d3d12 = false;
};
[[nodiscard]] LiveState ReadLiveState();

}  // namespace nexus::addon::slfg
