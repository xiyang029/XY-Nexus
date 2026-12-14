#pragma once

#include "ngx_hooks/dlss_overrides.hpp"
#include "ui/settings.hpp"

namespace nexus::addon {

// The panel's DLSSPreset<Mode> choices as the preset swap reads them (addon/dlss_swap.hpp): one J-M
// render preset value (10-13) per DLSS mode, 0 where the choice is Game.
[[nodiscard]] ngx_hooks::SrOverrides ToPresetOverrides(const ui::Settings& settings);
// The panel's single RayReconstructionPreset choice, expanded to every quality mode (0 = Game).
[[nodiscard]] ngx_hooks::SrOverrides ToRrPresetOverrides(const ui::Settings& settings);

}  // namespace nexus::addon
