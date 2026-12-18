#include "testing/check.hpp"
#include "testing/ngx_parameters.hpp"
#include "addon/ngx_bridge.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>

// A test-only NGX backend: the real DlssSwap resolves these allocators from this executable.
// No game runtime, detours or graphics device are required to exercise the real retry/lifetime policy.
namespace {
using namespace nexus;
using nexus::testing::Check;
using Parameters = testing::NgxParameters<NVSDK_NGX_Result_FAIL_MissingInput, NVSDK_NGX_Result_FAIL_MissingInput>;
unsigned attempts = 0u;
unsigned allocated = 0u;
unsigned destroyed = 0u;
unsigned last_preset = 0u;
bool refuse_create = true;
std::unordered_set<NVSDK_NGX_Handle*> live_handles;

struct Routing final : addon::NgxRouting {
  ngx_hooks::SrOverrides sr, rr;
  ngx_hooks::SrOverrides DlssPresetOverrides() override { return sr; }
  ngx_hooks::SrOverrides RrPresetOverrides() override { return rr; }
  std::optional<nr::Controls> NativeNrParameterOverrides() override { return std::nullopt; }
  bool BeforeNativeNrEvaluate(ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override { return false; }
  void OnNativeNrEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override {}
  const void* DeviceOf(ID3D12GraphicsCommandList*) override { return nullptr; }
  nr::Size SwapchainSize(const void*) override { return {}; }
  bool IsOwnCode(const void*) override { return false; }
  void OnMainEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override {}
};

void RetrySelection(bool rr) {
  Routing routing;
  addon::DlssSwap swap(routing);
  auto& desired = rr ? routing.rr : routing.sr;
  const unsigned first = rr ? NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D : NVSDK_NGX_DLSS_Hint_Render_Preset_J;
  const unsigned second = rr ? NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E : NVSDK_NGX_DLSS_Hint_Render_Preset_K;
  const unsigned third = rr ? NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F : NVSDK_NGX_DLSS_Hint_Render_Preset_M;
  ngx_hooks::FeatureRecord record;
  record.feature = rr ? NVSDK_NGX_Feature_RayReconstruction : NVSDK_NGX_Feature_SuperSampling;
  record.snapshot = {.render = {640u, 360u}, .output = {1280u, 720u}, .perf_quality = NVSDK_NGX_PerfQuality_Value_MaxQuality};
  const auto* game = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{1u});
  const auto evaluate = [&] { return swap.BeforeEvaluate(ngx_hooks::NgxApi::D3D12, nullptr, nullptr, nullptr, game, record); };
  const auto start = attempts;
  refuse_create = true;
  desired.presets[2] = first;
  Check(evaluate() == game && attempts == start + 1u && last_preset == first, "initial failure did not fall back to game");
  desired.presets[0] = second;
  Check(evaluate() == game && attempts == start + 1u, "inactive quality edit canceled the active failure cooldown");
  desired.presets[2] = second;
  Check(evaluate() == game && attempts == start + 2u && last_preset == second, "new selected preset waited for old failure cooldown");
  refuse_create = false;
  desired.presets[2] = third;
  const auto* accepted = evaluate();
  Check(accepted != game && attempts == start + 3u && last_preset == third, "new valid selection did not create immediately");
  refuse_create = true;
  desired.presets[2] = first;
  Check(evaluate() == accepted && attempts == start + 4u, "failed new selection discarded the working swap");
  desired.presets[2] = third;
  Check(evaluate() == accepted && attempts == start + 4u, "returning to an existing model recreated it");
  desired.presets[2] = first;
  Check(evaluate() == accepted && attempts == start + 5u, "reselecting after a working model retained stale rejection");
  desired.presets.fill(0u);
  Check(evaluate() == game && live_handles.empty() && attempts == start + 5u, "Game did not release the active swap");
  desired.presets[2] = first;
  Check(evaluate() == game && attempts == start + 6u, "Game did not clear the failed-create cooldown");
  for (unsigned i = 0u; i < 599u; ++i) Check(evaluate() == game, "refused selection replaced the game handle");
  Check(attempts == start + 6u, "identical failed selection retried too early");
  refuse_create = false;
  Check(evaluate() != game && attempts == start + 7u, "failed selection did not recover at the retry deadline");
  swap.BeforeRelease(game);
  Check(live_handles.empty() && allocated == destroyed, "swap or temporary parameter block leaked");
  std::cout << "PASS " << (rr ? "RR" : "SR") << " selection bypasses old cooldown; unchanged failure backs off; working model and Game restore\n";
}

void GameWhileRetiring() {
  Routing routing;
  addon::DlssSwap swap(routing);
  auto& desired = routing.sr.presets[2];
  const auto* game = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{2u});
  ngx_hooks::FeatureRecord record;
  record.feature = NVSDK_NGX_Feature_SuperSampling;
  record.snapshot.perf_quality = NVSDK_NGX_PerfQuality_Value_MaxQuality;
  const auto evaluate = [&] { return swap.BeforeEvaluate(ngx_hooks::NgxApi::D3D12, nullptr, nullptr, nullptr, game, record); };
  refuse_create = false;
  desired = NVSDK_NGX_DLSS_Hint_Render_Preset_J;
  const auto* first = evaluate();
  desired = NVSDK_NGX_DLSS_Hint_Render_Preset_K;
  Check(evaluate() != first && live_handles.size() == 2u, "successful replacement did not defer the old feature release");
  refuse_create = true;
  desired = NVSDK_NGX_DLSS_Hint_Render_Preset_M;
  evaluate();
  desired = 0u;
  Check(evaluate() == game, "Game did not restore while an old feature was retiring");
  desired = NVSDK_NGX_DLSS_Hint_Render_Preset_M;
  const auto before = attempts;
  refuse_create = false;
  Check(evaluate() != game && attempts == before + 1u, "retirement retained rejection across Game selection");
  swap.BeforeRelease(game);
  Check(live_handles.empty(), "retired model did not release after its deadline");
  std::cout << "PASS Game resets cooldown while old model retirement remains pending\n";
}
}  // namespace

#pragma comment(linker, "/EXPORT:NVSDK_NGX_D3D12_AllocateParameters=TestAllocateParameters")
#pragma comment(linker, "/EXPORT:NVSDK_NGX_D3D12_DestroyParameters=TestDestroyParameters")
extern "C" NVSDK_NGX_Result NVSDK_CONV TestAllocateParameters(NVSDK_NGX_Parameter** out) {
  *out = new Parameters;
  ++allocated;
  return NVSDK_NGX_Result_Success;
}
extern "C" NVSDK_NGX_Result NVSDK_CONV TestDestroyParameters(NVSDK_NGX_Parameter* parameters) {
  delete static_cast<Parameters*>(parameters);
  ++destroyed;
  return NVSDK_NGX_Result_Success;
}
namespace nexus::ngx_hooks {
HMODULE CurrentNgxCore() { return GetModuleHandleW(nullptr); }
NVSDK_NGX_Result OwnCreate(NgxApi, ID3D12GraphicsCommandList*, NVSDK_NGX_Feature feature,
                          NVSDK_NGX_Parameter* params, NVSDK_NGX_Handle** out) {
  ++attempts;
  const bool rr = feature == NVSDK_NGX_Feature_RayReconstruction;
  const char* sr_key = NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality;
  const char* rr_key = NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality;
  Check(params->Get(rr ? rr_key : sr_key, &last_preset) == NVSDK_NGX_Result_Success, "missing Quality preset");
  unsigned unexpected = 0u;
  Check(params->Get(rr ? sr_key : rr_key, &unexpected) == NVSDK_NGX_Result_FAIL_MissingInput,
        "Quality preset leaked into the other feature");
  *out = nullptr;
  if (refuse_create) return NVSDK_NGX_Result_FAIL_FeatureNotSupported;
  *out = reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{100u} + attempts);
  live_handles.insert(*out);
  return NVSDK_NGX_Result_Success;
}
NVSDK_NGX_Result OwnRelease(NgxApi, NVSDK_NGX_Handle* handle) {
  Check(live_handles.erase(handle) == 1u, "feature released twice or through the wrong core");
  return NVSDK_NGX_Result_Success;
}
}  // namespace nexus::ngx_hooks

int main() try {
  RetrySelection(false);
  RetrySelection(true);
  GameWhileRetiring();
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL " << error.what() << '\n';
  return 1;
}
