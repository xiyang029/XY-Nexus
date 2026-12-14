#include "addon/dlss_settings.hpp"

namespace nexus::addon {

ngx_hooks::SrOverrides ToPresetOverrides(const ui::Settings& settings) {
  ngx_hooks::SrOverrides overrides;
  for (size_t mode = 0u; mode < overrides.presets.size(); ++mode) {
    switch (settings.dlss_presets[mode]) {
      case ui::DlssPresetOverride::J: overrides.presets[mode] = NVSDK_NGX_DLSS_Hint_Render_Preset_J; break;
      case ui::DlssPresetOverride::K: overrides.presets[mode] = NVSDK_NGX_DLSS_Hint_Render_Preset_K; break;
      case ui::DlssPresetOverride::L: overrides.presets[mode] = NVSDK_NGX_DLSS_Hint_Render_Preset_L; break;
      case ui::DlssPresetOverride::M: overrides.presets[mode] = NVSDK_NGX_DLSS_Hint_Render_Preset_M; break;
      default: overrides.presets[mode] = NVSDK_NGX_DLSS_Hint_Render_Preset_Default; break;
    }
  }
  return overrides;
}

ngx_hooks::SrOverrides ToRrPresetOverrides(const ui::Settings& settings) {
  ngx_hooks::SrOverrides overrides;
  uint32_t value = NVSDK_NGX_RayReconstruction_Hint_Render_Preset_Default;
  switch (settings.rr_preset) {
    case ui::RrPresetOverride::D: value = NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D; break;
    case ui::RrPresetOverride::E: value = NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E; break;
    case ui::RrPresetOverride::F: value = NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F; break;
    default: break;
  }
  overrides.presets.fill(value);  // one choice for every mode: RR's default does not vary by mode
  return overrides;
}
}  // namespace nexus::addon
