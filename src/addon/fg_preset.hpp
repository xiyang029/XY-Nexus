#pragma once

#include <cstdint>
#include <string_view>

namespace nexus::addon {

// The DLSS-FG model preset switch (2026-10-25, after dashdogy/MFG-Unlocker's findings): DLSS Frame
// Generation's A/B/C model presets are not NGX hint keys -- the FG provider reads a driver setting
// (NVAPI DRS, NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_ID) once, at its first feature create,
// and caches it. The panel's choice is
// applied by hooking NvAPI's DRS GetSetting (the public export and the internal dispatcher
// implementation, both) and rewriting the answer for that one id after the driver responded -- which
// also beats a NVIDIA App frame-generation override, for the same reason. Live switching hooks the
// provider's cached reader and resets its configuration while no FG feature lives (MFG-Unlocker, MIT).
//
// The driver setting is NVDRS_SETTING_V1, NVIDIA's own structure from nvapi.h (nothing hand-copied);
// the setting IDs and preset values come from the pinned official NvApiDriverSettings.h.
// Returning to Game rebuilds the model configuration and restores the original DRS answer
// (including setting-not-found) if the provider had cached an earlier forced answer.
//
// The DLSS-SR and Ray Reconstruction preset settings, read by their provider once at initialization
// exactly like the FG one, with the same consequence: a driver or NVIDIA App value there outranks the
// per-create hint keys the live SR/RR swap writes, for the rest of the session. That read is always
// answered "not set" (fg_preset.cpp's SR/RR suppression): the read happens once and cannot be undone,
// so letting the driver's value through would pin the model until the game restarted -- the panel's
// choice could never land mid-session. The hints the live swap writes decide instead. The cost is that
// an NVIDIA App DLSS preset override no longer reaches Super Resolution or Ray Reconstruction.

// Accepts the UI's FgPresetOverride choice and maps it explicitly to the official NVAPI FG enum:
// Game follows the game/driver; A/B/C select their corresponding presets (C is DLSS-G 310.9.16+'s
// "performance mode"; older providers ignore it). Pushed by the add-on at init and on SaveAndApply.
void SetFgPresetDesired(uint32_t preset);

// Only report a known provider read followed by a recent successful native DLSS-G evaluate.
void NoteFgPresetEvaluate(bool native);
[[nodiscard]] bool NativeFgActive(uint64_t now_ms);
[[nodiscard]] std::string_view LiveFgPreset(uint64_t now_ms);

// Installs the DRS read hooks when nvapi64.dll is in the process (cheap once-flagged polls; call
// from the add-on's PollHooks). Never throws; a failed install latches and is logged once.
void EnsureFgPresetHook();

// The last frame-generation feature just went away (the registry's FG count is zero): if the panel's
// choice differs from what the provider's configuration holds, clear the provider's cached
// configuration slot so its next create rebuilds it with the panel's choice -- the live switch.
void NotifyFgQuiescent();

// Whether a live A/B/C switch or return to Game is possible (the configuration slot is known) and still
// to be done (the panel's choice differs from what the provider last served). True once per distinct
// panel choice: the caller turns frame generation off for a drain, then NotifyFgQuiescent.
bool FgPresetSwitchPending();

// The provider's reset count, for a caller waiting on the drain to land.
uint64_t FgPresetResets();

}  // namespace nexus::addon
