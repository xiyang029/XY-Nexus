#include "addon/dlss_ratio.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <utility>
#include <unordered_map>

#include "ngx_hooks/dlss_overrides.hpp"
#include "nr/log.hpp"

namespace nexus::addon {
namespace {

using OptimalSettingsFn = PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback;

// The panel's per-mode render scales, whole percent (100 = follow the game), indexed by ui::DlssPresetMode
// (DLAA, Ultra Quality, Quality, Balanced, Performance, Ultra Performance). Stored as ratios.
std::atomic<float> g_scales[6] = {1.f, 1.f, 1.f, 1.f, 1.f, 1.f};
// The callback the block carried before the plant (the snippet's): the planted callback
// rescales its answer. The capability blocks live for the process, so the pointers stay valid.
std::mutex g_mutex;
std::unordered_map<const NVSDK_NGX_Parameter*, OptimalSettingsFn> g_originals;

// Rescales one dynamic-resolution bound the snippet answered, by how far the override moved the optimal
// size; untouched when the snippet never set it (a game then applies its own bounds).
void RescaleBound(NVSDK_NGX_Parameter* block, const char* key, double factor) {
  unsigned bound = 0u;
  if (block->Get(key, &bound) != NVSDK_NGX_Result_Success || bound == 0u) return;
  block->Set(key, (unsigned)std::llround((double)bound * factor));
}

// The callback the game's OptimalSettings helper lands in. The helper has already written the game's
// selected (output) size into Width/Height and its quality mode into PerfQualityValue; the answer goes
// back in OutWidth/OutHeight (the recommended render size) and the dynamic-resolution bounds.
NVSDK_NGX_Result NVSDK_CONV OptimalSettingsCallback(NVSDK_NGX_Parameter* block) {
  if (block == nullptr) return NVSDK_NGX_Result_FAIL_InvalidParameter;
  OptimalSettingsFn original = nullptr;
  {
    const std::lock_guard lock(g_mutex);
    const auto found = g_originals.find(block);
    if (found != g_originals.end()) original = found->second;
  }
  if (original == nullptr) return NVSDK_NGX_Result_FAIL_MissingInput;
  const NVSDK_NGX_Result result = original(block);
  if (NVSDK_NGX_FAILED(result)) return result;
  unsigned width = 0u, height = 0u;
  int perf_quality = -1;
  if (block->Get(NVSDK_NGX_Parameter_Width, &width) != NVSDK_NGX_Result_Success
      || block->Get(NVSDK_NGX_Parameter_Height, &height) != NVSDK_NGX_Result_Success
      || block->Get(NVSDK_NGX_Parameter_PerfQualityValue, &perf_quality) != NVSDK_NGX_Result_Success
      || width == 0u || height == 0u) return result;
  const unsigned mode = ngx_hooks::PresetSlotOf(perf_quality);
  if (mode >= std::size(g_scales)) return result;  // Unknown modes keep the native answer.
  const float scale = g_scales[mode].load(std::memory_order_relaxed);
  if (scale >= 0.995f) return result;  // Game: preserve the complete native answer, including missing fields.
  unsigned snippet_w = 0u, snippet_h = 0u;
  if (block->Get(NVSDK_NGX_Parameter_OutWidth, &snippet_w) != NVSDK_NGX_Result_Success
      || block->Get(NVSDK_NGX_Parameter_OutHeight, &snippet_h) != NVSDK_NGX_Result_Success
      || snippet_w == 0u || snippet_h == 0u) return result;
  // The override's answer: the game's selected size times the render scale.
  const unsigned optimal_w = (unsigned)(width * scale);
  const unsigned optimal_h = (unsigned)(height * scale);
  const double factor_x = (double)optimal_w / (double)snippet_w;
  const double factor_y = (double)optimal_h / (double)snippet_h;
  const std::array bounds = {
      std::pair{NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, factor_x},
      std::pair{NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, factor_y},
      std::pair{NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, factor_x},
      std::pair{NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, factor_y},
  };
  for (const auto& [key, factor] : bounds) RescaleBound(block, key, factor);
  block->Set(NVSDK_NGX_Parameter_OutWidth, optimal_w);
  block->Set(NVSDK_NGX_Parameter_OutHeight, optimal_h);
  // The Scale keys stay untouched: their direction flipped across SDK versions (render/output once,
  // output/render later), and a game reading the one we did not write computes a quarter- or fourfold
  // texture and samples out of bounds. The pixels in Out* are unambiguous either way.
  // The first answer that carries the panel's ratio is the evidence that the override reached the game;
  // a runtime rebuild asks again with the same sizes, so later answers add nothing.
  static std::atomic<bool> answered_logged{false};
  if (!answered_logged.exchange(true, std::memory_order_relaxed)) {
    nr::Logf(nr::LogLevel::INFO, "the DLSS render scale override answered: {}x{} -> {}x{} (scale {:.2f}, rescaled the snippet's answer)",
             width, height, optimal_w, optimal_h, scale);
  }
  return result;
}

}  // namespace

void SetDlssRenderScales(const std::array<uint32_t, 6>& scales_percent) {
  for (size_t mode = 0u; mode < 6u; ++mode) {
    g_scales[mode].store(scales_percent[mode] / 100.f, std::memory_order_relaxed);
  }
}

void PlantDlssRatio(ngx_hooks::NgxApi api, NVSDK_NGX_Parameter* block) {
  if (block == nullptr) return;
  void* current = nullptr;
  if (block->Get(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &current) != NVSDK_NGX_Result_Success
      || current == nullptr) return;  // No native callback: leave the capability block unchanged.
  {
    const std::lock_guard lock(g_mutex);
    if (current == reinterpret_cast<void*>(&OptimalSettingsCallback)) return;  // this block is ours already
    g_originals.insert_or_assign(block, reinterpret_cast<OptimalSettingsFn>(current));
    block->Set(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, reinterpret_cast<void*>(&OptimalSettingsCallback));
  }
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) {
    nr::Logf(nr::LogLevel::INFO, "the DLSS render scale override wrapped the snippet's OptimalSettings callback ({})",
             (api == ngx_hooks::NgxApi::D3D12 ? "Direct3D 12" : api == ngx_hooks::NgxApi::D3D11 ? "Direct3D 11" : "Vulkan"));
  }
}

}  // namespace nexus::addon
