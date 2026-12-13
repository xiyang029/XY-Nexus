#include "testing/check.hpp"
#include "testing/ngx_parameters.hpp"
#include "addon/dlss_ratio.hpp"
#include "addon/dlss_settings.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace uplift;
using Callback = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Parameter*);

using uplift::testing::Check;

using Parameters = testing::NgxParameters<>;

unsigned native_calls = 0u;
unsigned native_width = 1706u, native_height = 960u;
bool write_bounds = true;
NVSDK_NGX_Result native_result = NVSDK_NGX_Result_Success;

NVSDK_NGX_Result NVSDK_CONV NativeQuery(NVSDK_NGX_Parameter* block) {
  ++native_calls;
  if (NVSDK_NGX_FAILED(native_result)) return native_result;
  block->Set(NVSDK_NGX_Parameter_OutWidth, native_width);
  if (native_height != 0u) block->Set(NVSDK_NGX_Parameter_OutHeight, native_height);
  if (write_bounds) {
    block->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, 1000u);
    block->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, 600u);
    block->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, 2560u);
    block->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, 1440u);
  }
  return native_result;
}

void Inputs(Parameters& block, int quality = NVSDK_NGX_PerfQuality_Value_MaxQuality) {
  block.Reset();
  block.Set(NVSDK_NGX_Parameter_Width, 2560u);
  block.Set(NVSDK_NGX_Parameter_Height, 1440u);
  block.Set(NVSDK_NGX_Parameter_PerfQualityValue, quality);
  block.Set(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, reinterpret_cast<void*>(&NativeQuery));
  addon::PlantDlssRatio(ngx_hooks::NgxApi::D3D12, &block);
}

NVSDK_NGX_Result Query(Parameters& block) {
  void* callback = nullptr;
  Check(block.Get(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &callback) == NVSDK_NGX_Result_Success && callback,
        "native callback was lost");
  return reinterpret_cast<Callback>(callback)(&block);
}

unsigned Dimension(const Parameters& block, const char* key) {
  unsigned value = 0u;
  Check(block.Get(key, &value) == NVSDK_NGX_Result_Success, "expected dimension is missing");
  return value;
}

void NativeAnswers() {
  Parameters block;
  addon::SetDlssRenderScales({50u, 50u, 50u, 50u, 50u, 50u});
  block.Set(NVSDK_NGX_Parameter_Width, 2560u);
  const auto missing = block.values;
  const unsigned writes = block.writes;
  addon::PlantDlssRatio(ngx_hooks::NgxApi::D3D12, &block);
  Check(block.values == missing && block.writes == writes, "missing native callback was fabricated");
  block.Set(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, static_cast<void*>(nullptr));
  const auto null_callback = block.values;
  addon::PlantDlssRatio(ngx_hooks::NgxApi::D3D11, &block);
  Check(block.values == null_callback, "null native callback was replaced");

  addon::SetDlssRenderScales({100u, 100u, 100u, 100u, 100u, 100u});
  Inputs(block);
  Check(Query(block) == native_result && Dimension(block, NVSDK_NGX_Parameter_OutWidth) == native_width
        && Dimension(block, NVSDK_NGX_Parameter_OutHeight) == native_height, "Game changed native dimensions");
  addon::SetDlssRenderScales({50u, 50u, 50u, 50u, 50u, 50u});
  for (const bool missing_mode : {false, true}) {
    Inputs(block, 99);
    if (missing_mode) block.values.erase(NVSDK_NGX_Parameter_PerfQualityValue);
    Check(Query(block) == native_result && Dimension(block, NVSDK_NGX_Parameter_OutWidth) == native_width,
          "unknown or missing quality was treated as Performance");
  }
  native_result = NVSDK_NGX_Result_FAIL_FeatureNotSupported;
  Inputs(block);
  const auto before_failure = block.values;
  Check(Query(block) == native_result && block.values == before_failure, "native failure was replaced by a guessed answer");
  native_result = NVSDK_NGX_Result_Success;
  native_height = 0u;
  Inputs(block);
  Check(Query(block) == native_result && Dimension(block, NVSDK_NGX_Parameter_OutWidth) == native_width
        && !block.values.contains(NVSDK_NGX_Parameter_OutHeight), "incomplete native dimensions were filled in");
  addon::SetDlssRenderScales({100u, 100u, 100u, 100u, 100u, 100u});
  Inputs(block);
  Check(Query(block) == native_result && !block.values.contains(NVSDK_NGX_Parameter_OutHeight),
        "Game filled in a missing native dimension");
  native_height = 960u;
  std::cout << "PASS missing/null callbacks, Game, unknown modes, native failure and incomplete dimensions\n";
}

void ExplicitRatios() {
  Parameters block;
  constexpr int quality_modes[] = {NVSDK_NGX_PerfQuality_Value_DLAA, NVSDK_NGX_PerfQuality_Value_UltraQuality,
      NVSDK_NGX_PerfQuality_Value_MaxQuality, NVSDK_NGX_PerfQuality_Value_Balanced,
      NVSDK_NGX_PerfQuality_Value_MaxPerf, NVSDK_NGX_PerfQuality_Value_UltraPerformance};
  for (size_t mode = 0u; mode < std::size(quality_modes); ++mode) {
    std::array<uint32_t, 6> scales{100u, 100u, 100u, 100u, 100u, 100u};
    scales[mode] = 50u;
    addon::SetDlssRenderScales(scales);
    Inputs(block, quality_modes[mode]);
    const unsigned calls = native_calls;
    addon::PlantDlssRatio(ngx_hooks::NgxApi::D3D12, &block);  // Idempotent: do not chain our wrapper to itself.
    Check(Query(block) == native_result && native_calls == calls + 1u
          && Dimension(block, NVSDK_NGX_Parameter_OutWidth) == 1280u
          && Dimension(block, NVSDK_NGX_Parameter_OutHeight) == 720u, "explicit per-mode render scale stopped working");
    Check(Dimension(block, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width)
          == static_cast<unsigned>(std::llround(1000.0 * 1280.0 / native_width)), "native DRS bounds were not rescaled");
    Check(Dimension(block, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height) == 450u
          && Dimension(block, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height) == 1080u,
          "native DRS height bounds used the width factor");
  }
  native_width = 1600u;
  native_height = 1000u;  // Different alignment/aspect from the requested 1280x720.
  Check(Query(block) == native_result
        && Dimension(block, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width) == 800u
        && Dimension(block, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width) == 2048u
        && Dimension(block, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height) == 432u
        && Dimension(block, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height) == 1037u,
        "nonuniform native dimensions did not rescale both DRS axes independently");
  write_bounds = false;
  addon::SetDlssRenderScales({50u, 50u, 50u, 50u, 50u, 50u});
  Inputs(block);
  block.Set(NVSDK_NGX_Parameter_Sharpness, .75f);
  Check(Query(block) == native_result && Dimension(block, NVSDK_NGX_Parameter_OutWidth) == 1280u
        && !block.values.contains(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width)
        && !block.values.contains(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height), "missing DRS bounds were fabricated");
  float sharpness = 0.f;
  Check(block.Get(NVSDK_NGX_Parameter_Sharpness, &sharpness) == NVSDK_NGX_Result_Success && sharpness == .75f,
        "explicit scale changed unrelated sharpness");
  std::cout << "PASS six explicit render scales, idempotent wrapping, native bounds and untouched sharpness\n";
}

void OfficialPresets() {
  ui::Settings settings;
  constexpr std::pair<ui::DlssPresetOverride, unsigned> sr[] = {
      {ui::DlssPresetOverride::GAME, NVSDK_NGX_DLSS_Hint_Render_Preset_Default},
      {ui::DlssPresetOverride::J, NVSDK_NGX_DLSS_Hint_Render_Preset_J},
      {ui::DlssPresetOverride::K, NVSDK_NGX_DLSS_Hint_Render_Preset_K},
      {ui::DlssPresetOverride::L, NVSDK_NGX_DLSS_Hint_Render_Preset_L},
      {ui::DlssPresetOverride::M, NVSDK_NGX_DLSS_Hint_Render_Preset_M},
      {static_cast<ui::DlssPresetOverride>(99u), NVSDK_NGX_DLSS_Hint_Render_Preset_Default}};
  for (const auto [choice, expected] : sr) {
    for (size_t mode = 0u; mode < settings.dlss_presets.size(); ++mode) {
      settings.dlss_presets.fill(ui::DlssPresetOverride::GAME);
      settings.dlss_presets[mode] = choice;
      const auto values = addon::ToPresetOverrides(settings);
      for (size_t i = 0u; i < values.presets.size(); ++i)
        Check(values.presets[i] == (i == mode ? expected : 0u), "SR preset mapped to an unofficial or wrong mode value");
    }
  }
  constexpr std::pair<ui::RrPresetOverride, unsigned> rr[] = {
      {ui::RrPresetOverride::GAME, NVSDK_NGX_RayReconstruction_Hint_Render_Preset_Default},
      {ui::RrPresetOverride::D, NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D},
      {ui::RrPresetOverride::E, NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E},
      {ui::RrPresetOverride::F, NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F},
      {static_cast<ui::RrPresetOverride>(99u), NVSDK_NGX_RayReconstruction_Hint_Render_Preset_Default}};
  for (const auto [choice, expected] : rr) {
    settings.rr_preset = choice;
    for (const unsigned value : addon::ToRrPresetOverrides(settings).presets)
      Check(value == expected, "RR preset mapped to an unofficial value");
  }
  std::cout << "PASS explicit official SR/RR presets, Game and invalid choices\n";
}
}  // namespace

int main() try {
  NativeAnswers();
  ExplicitRatios();
  OfficialPresets();
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL " << error.what() << '\n';
  return 1;
}
