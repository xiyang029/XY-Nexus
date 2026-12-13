#include "testing/check.hpp"
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "addon/reflex_limiter.hpp"

using namespace uplift::addon;
using Microsoft::WRL::ComPtr;

namespace {

using uplift::testing::Check;

void Restore177FpsCap() {
  using namespace std::chrono_literals;
  const auto now = reflex::DeviceLimiter::Clock::time_point{};
  const reflex::Choices cap177{reflex::ReflexModeOverride::ON, 177u};
  const reflex::Choices cap150{reflex::ReflexModeOverride::ON, 150u};
  const reflex::Choices off{reflex::ReflexModeOverride::ON, 0u};
  reflex::DeviceLimiter native, present;
  nvapi::SleepModeParams game{.version = NV_SET_SLEEP_MODE_PARAMS_VER, .bLowLatencyMode = 1u};
  std::vector<uint32_t> intervals;
  const auto submit = [&](const auto* params) { intervals.push_back(params->minimumIntervalUs); return nvapi::kOk; };
  Check(native.OnNative(&game, cap177, submit) == nvapi::kOk && intervals == std::vector<uint32_t>{0u},
        "an unpaired SetSleepMode call installed a persistent 177 FPS cap");
  present.OnPresent(cap177, now, submit);
  present.OnPresent(cap177, now + 1ms, submit);
  present.OnPresent(cap150, now + 6ms, submit);
  present.OnPresent(off, now + 7ms, submit);
  Check(!present.State().known && present.State().fps_cap == 0u && intervals == std::vector<uint32_t>{0u},
        "an unmatched Present device applied a cap or wrote native settings");

  native.OnPresent(cap177, now, submit);
  native.OnNative(&game, cap177, submit);
  native.OnPresent(cap150, now + 1ms, submit);
  native.OnPresent(off, now + 2ms, submit);
  Check(intervals == std::vector<uint32_t>{0u, 5650u, 5650u, 6667u, 0u}
        && native.State().known && native.State().mode == 1u && native.State().fps_cap == 0u,
        "matched Present did not change or clear the native cap while preserving Reflex mode");
  std::cout << "PASS 177 FPS cap changes and clears with matching or unmatched device identities\n";
}

void BoostToOnAndRestore() {
  using reflex::ReflexModeOverride;
  reflex::DeviceLimiter limiter;
  nvapi::SleepModeParams game{.version = NV_SET_SLEEP_MODE_PARAMS_VER, .bLowLatencyMode = 1u,
      .bLowLatencyBoost = 1u, .minimumIntervalUs = 2000u, .bUseMarkersToOptimize = 1u};
  std::vector<nvapi::SleepModeParams> requests;
  const auto accept = [&](const auto* params) { requests.push_back(*params); return nvapi::kOk; };
  const auto now = reflex::DeviceLimiter::Clock::time_point{};
  Check(limiter.OnNative(&game, {ReflexModeOverride::ON, 0u}, accept, now) == nvapi::kOk
        && requests.size() == 1u && requests.back().bLowLatencyMode && !requests.back().bLowLatencyBoost
        && requests.back().minimumIntervalUs == 2000u && requests.back().bUseMarkersToOptimize
        && game.bLowLatencyBoost && limiter.State().mode == 1u,
        "On retained the game's Boost or changed the original packet/cap/markers");
  limiter.OnPresent({ReflexModeOverride::BOOST, 0u}, now, accept);
  Check(requests.size() == 2u && requests.back().bLowLatencyBoost && limiter.State().mode == 2u,
        "live Boost did not restore maximum-clock mode");
  limiter.OnPresent({ReflexModeOverride::ON, 0u}, now, accept);
  Check(requests.size() == 3u && !requests.back().bLowLatencyBoost && limiter.State().mode == 1u,
        "live On did not clear Boost");
  limiter.OnPresent({ReflexModeOverride::OFF, 0u}, now, accept);
  Check(requests.size() == 4u && !requests.back().bLowLatencyMode && !requests.back().bLowLatencyBoost,
        "Off retained low latency or Boost");
  limiter.OnPresent({ReflexModeOverride::GAME, 0u}, now, accept);
  Check(requests.size() == 5u && requests.back().bLowLatencyMode && requests.back().bLowLatencyBoost
        && requests.back().minimumIntervalUs == game.minimumIntervalUs && limiter.State().mode == 2u,
        "Game failed to restore the game's original Boost and cap");
  std::cout << "PASS native and live Boost-to-On changes, Off and original Boost restoration\n";
}

void NativeModeAndRetry() {
  using namespace std::chrono_literals;
  using reflex::ReflexModeOverride;
  const auto now = reflex::DeviceLimiter::Clock::time_point{};
  const reflex::Choices cap{ReflexModeOverride::BOOST, 177u};
  reflex::DeviceLimiter limiter;
  nvapi::SleepModeParams game{.version = NV_SET_SLEEP_MODE_PARAMS_VER, .bLowLatencyMode = 1u,
                              .minimumIntervalUs = 2000u, .bUseMarkersToOptimize = 1u};
  std::vector<nvapi::SleepModeParams> requests;
  const auto accept = [&](const auto* params) { requests.push_back(*params); return nvapi::kOk; };
  limiter.OnNative(&game, {ReflexModeOverride::OFF, 0u}, accept, now);
  Check(requests.size() == 1 && !requests.back().bLowLatencyMode && requests.back().minimumIntervalUs == 2000u,
        "mode-only override did not apply before any Present replay");
  Check(limiter.State().known && limiter.State().mode == 0u, "accepted native Off was not recorded");
  limiter.OnNative(&game, cap, accept, now);
  Check(requests.size() == 2 && requests.back().bLowLatencyBoost && requests.back().minimumIntervalUs == 2000u
        && requests.back().bUseMarkersToOptimize && !game.bLowLatencyBoost && limiter.State().mode == 2u,
        "unmatched device lost mode override or received an Uplift driver cap");

  limiter.OnPresent(cap, now, accept);
  Check(requests.size() == 3 && requests.back().minimumIntervalUs == 5650u && limiter.State().fps_cap == 177u,
        "matching Present did not take over from the mode-only packet");
  const auto refuse_cap = [&](const auto* params) {
    requests.push_back(*params);
    return params->minimumIntervalUs == 5650u ? NVAPI_ERROR : nvapi::kOk;
  };
  Check(limiter.OnNative(&game, cap, refuse_cap, now + 1ms) == nvapi::kOk && requests.size() == 5
        && limiter.State().rejected && requests[3].minimumIntervalUs == 5650u && requests.back().minimumIntervalUs == 2000u
        && requests.back().bLowLatencyBoost && requests.back().bUseMarkersToOptimize && limiter.State().mode == 2u,
        "rejected game-thread cap did not keep the requested mode and original game interval");
  limiter.OnNative(&game, cap, refuse_cap, now + 400ms);
  limiter.OnPresent(cap, now + 500ms, accept);
  Check(requests.size() == 6 && limiter.State().fps_cap == 500u && limiter.State().rejected
        && limiter.State().known && limiter.State().mode == 2u,
        "fallback retried too soon or replaced the accepted game cap");
  limiter.OnPresent(cap, now + 1001ms, accept);
  Check(requests.size() == 7 && requests.back().minimumIntervalUs == 5650u && limiter.State().mode == 2u
        && limiter.State().fps_cap == 177u && !limiter.State().rejected,
        "game-thread fallback canceled or repeatedly postponed the Present retry");
  const auto refuse_boost = [&](const auto* params) {
    requests.push_back(*params);
    return params->bLowLatencyBoost ? NVAPI_ERROR : nvapi::kOk;
  };
  limiter.OnNative(&game, cap, refuse_boost, now + 1100ms);
  Check(requests.size() == 10, "the cap and mode-only fallback were not both tried");
  limiter.OnNative(&game, cap, refuse_boost, now + 1200ms);
  Check(requests.size() == 11 && !requests.back().bLowLatencyBoost && requests.back().minimumIntervalUs == 2000u,
        "identical refused overrides were re-submitted, or the original game packet was not forwarded");
  game.bUseMarkersToOptimize = 0u;
  limiter.OnNative(&game, cap, refuse_boost, now + 1300ms);
  Check(requests.size() == 14 && !requests[11].bUseMarkersToOptimize && !requests[12].bUseMarkersToOptimize,
        "a changed native packet did not bypass the refusal cache");
  std::cout << "PASS pending native Reflex mode, mode-only fallback, and identical-packet retry backoff\n";
}

void RefusedCapKeepsNativeMode() {
  using namespace std::chrono_literals;
  using reflex::ReflexModeOverride;
  const auto now = reflex::DeviceLimiter::Clock::time_point{};
  for (uint32_t mode = 0u; mode <= 2u; ++mode) {
    reflex::DeviceLimiter limiter;
    nvapi::SleepModeParams game{.version = NV_SET_SLEEP_MODE_PARAMS_VER,
        .bLowLatencyMode = mode != 0u, .bLowLatencyBoost = mode == 2u};
    const auto refuse_cap = [](const auto* params) { return params->minimumIntervalUs ? NVAPI_ERROR : nvapi::kOk; };
    Check(limiter.OnNative(&game, {}, refuse_cap, now) == nvapi::kOk, "native mode was not accepted");
    limiter.OnPresent({ReflexModeOverride::GAME, 60u}, now, refuse_cap);
    limiter.OnPresent({ReflexModeOverride::GAME, 60u}, now + 1ms, refuse_cap);
    const auto state = limiter.State();
    Check(state.known && state.mode == mode && state.fps_cap == 0u && state.rejected,
          "refused cap changed the accepted native mode or reported an active cap");
    limiter.OnPresent({}, now + 2ms, refuse_cap);
    Check(limiter.State().known && limiter.State().mode == mode && limiter.State().fps_cap == 0u && !limiter.State().rejected,
          "clearing a refused cap lost the native mode or retained the rejection");
  }
  std::cout << "PASS refused caps keep accepted native Off/On/Boost without software pacing\n";
}

void Policy() {
  using namespace std::chrono_literals;
  const auto now = reflex::DeviceLimiter::Clock::time_point{};
  reflex::DeviceLimiter limiter, other;
  std::vector<nvapi::SleepModeParams> requests;
  const auto accept = [&](const auto* params) { requests.push_back(*params); return nvapi::kOk; };
  const auto refuse = [&](const auto* params) { requests.push_back(*params); return NVAPI_ERROR; };
  const reflex::Choices cap{reflex::ReflexModeOverride::BOOST, 60u};
  limiter.OnPresent({}, now, accept);
  limiter.OnPresent(cap, now, accept);
  limiter.OnPresent(cap, now + 1ms, accept);
  limiter.OnPresent({{}, 90u}, now + 17ms, accept);
  limiter.OnPresent({}, now + 52ms, accept);
  Check(requests.empty() && !limiter.State().known && limiter.State().fps_cap == 0u && !other.State().known,
        "a device without native Reflex settings received a cap or affected another device");

  nvapi::SleepModeParams game{.version = NV_SET_SLEEP_MODE_PARAMS_VER};
  game.minimumIntervalUs = 20000u;  // A stricter 50 FPS native cap, even with Reflex off.
  game.bUseMarkersToOptimize = 1u;
  limiter.OnNative(&game, cap, accept, now + 53ms);
  limiter.OnPresent(cap, now + 53ms, accept);
  Check(limiter.State().known && limiter.State().fps_cap == 50u && game.bLowLatencyMode == 0u
        && requests.back().bLowLatencyBoost && requests.back().bUseMarkersToOptimize,
        "native cap changed the game packet or discarded its settings");
  limiter.OnPresent({}, now + 54ms, accept);
  Check(requests.back().minimumIntervalUs == 20000u && !requests.back().bLowLatencyMode,
        "clearing Uplift's settings also cleared the game's cap");
  game.version = 0u;
  const auto count = requests.size();
  other.OnNative(&game, cap, accept);
  other.OnPresent({{}, 90u}, now, accept);
  Check(requests.size() == count + 1 && other.State().fps_cap == 0u && !other.State().known && requests.back().version == 0u,
        "unknown game ABI was rewritten or used to apply a cap");
  // An accepted unknown packet also invalidates previously captured native settings.
  limiter.OnNative(&game, cap, accept, now + 55ms);
  const auto unknown_count = requests.size();
  limiter.OnPresent(cap, now + 56ms, accept);
  Check(requests.size() == unknown_count && !limiter.State().known && limiter.State().fps_cap == 0u,
        "unknown ABI retained a stale native cap or replayed old settings");

  reflex::DeviceLimiter failed_native;
  game = {.version = NV_SET_SLEEP_MODE_PARAMS_VER};
  const size_t before_fallback = requests.size();
  const auto refuse_rewrite = [&](const auto* params) {
    requests.push_back(*params);
    return params->minimumIntervalUs ? NVAPI_ERROR : nvapi::kOk;
  };
  Check(failed_native.OnNative(&game, cap, refuse_rewrite, now) == nvapi::kOk && requests.size() == before_fallback + 1,
        "native override was attempted before verifying the Present device");
  failed_native.OnPresent(cap, now, refuse_rewrite);
  Check(requests.size() == before_fallback + 3 && failed_native.State().rejected && failed_native.State().fps_cap == 0u
        && requests.back().minimumIntervalUs == 0u && requests.back().bLowLatencyBoost,
        "rejected native cap did not preserve the requested mode without adding a cap");
  failed_native.OnNative(&game, cap, refuse_rewrite, now + 1ms);
  failed_native.OnPresent(cap, now + 1ms, refuse_rewrite);
  failed_native.OnPresent(cap, now + 20ms, refuse_rewrite);
  Check(failed_native.State().rejected && failed_native.State().fps_cap == 0u,
        "repeated native refusal reported a cap that was never accepted");
  failed_native.OnPresent(cap, now + 1s, accept);
  Check(!failed_native.State().rejected && failed_native.State().fps_cap == 60u,
        "an accepted native retry did not apply the cap");
  const auto before_restore = requests.size();
  failed_native.OnPresent({}, now + 1010ms, refuse);
  Check(requests.size() == before_restore + 1 && failed_native.State().rejected && failed_native.State().fps_cap == 60u,
        "a failed restore was not reported or replaced the last accepted cap");
  failed_native.OnPresent({}, now + 1500ms, accept);
  Check(requests.size() == before_restore + 1, "a failed restore retried too soon");
  failed_native.OnPresent({}, now + 2010ms, accept);
  Check(requests.size() == before_restore + 2 && !failed_native.State().rejected && failed_native.State().fps_cap == 0u,
        "a failed restore was not retried or did not clear the cap after success");

  failed_native.OnPresent(cap, now + 3s, refuse_rewrite);
  failed_native.OnPresent(cap, now + 3s + 1ms, refuse_rewrite);
  Check(failed_native.State().rejected && failed_native.State().fps_cap == 0u,
        "a new refusal unexpectedly activated a cap");
  game.minimumIntervalUs = 20000u;
  const auto refuse_boost = [&](const auto* params) { requests.push_back(*params); return params->bLowLatencyBoost ? NVAPI_ERROR : nvapi::kOk; };
  const auto before_boost_refusal = requests.size();
  const reflex::Choices stricter{cap.mode, 30u};
  failed_native.OnNative(&game, stricter, refuse_boost, now + 3s + 2ms);
  Check(requests.size() == before_boost_refusal + 3 && requests[before_boost_refusal].minimumIntervalUs == 33333u
        && requests[before_boost_refusal + 1].minimumIntervalUs == 20000u && requests[before_boost_refusal + 1].bLowLatencyBoost
        && !requests.back().bLowLatencyBoost && requests.back().minimumIntervalUs == 20000u,
        "after refusing both overrides, driver did not receive the unmodified game packet");
  failed_native.OnPresent(cap, now + 3s + 3ms, refuse_boost);
  Check(failed_native.State().rejected && failed_native.State().fps_cap == 50u,
        "a refused mode changed the stricter native cap");
  std::cout << "PASS missing/unknown Reflex, rejected caps, native retry and restoration\n";
}

void Hardware(IUnknown* device, const char* api) {
  reflex::SetDesired(reflex::ReflexModeOverride::BOOST, 1u);
  for (int frame = 0; frame < 3; ++frame) reflex::OnPresent(device, reflex::Desired());
  auto live = reflex::ReadLiveState(device);
  Check(!live.known && !live.rejected && live.fps_cap == 0u, "a cap was applied without a native request");
  reflex::SetDesired({}, 90u);
  reflex::OnPresent(device, reflex::Desired());
  live = reflex::ReadLiveState(device);
  Check(!live.known && live.fps_cap == 0u, "changing the requested cap activated a cap without Reflex");
  reflex::SetDesired({}, 0u);
  reflex::OnPresent(device, reflex::Desired());
  live = reflex::ReadLiveState(device);
  Check(!live.known && !live.rejected && live.fps_cap == 0u, "clearing the request changed unknown native settings");
  std::cout << "PASS " << api << " Present remains uncapped without native Reflex calls\n";
}

template<class Device>
void HardwareNative(ComPtr<Device>& device, IUnknown* other, const char* api) {
  const auto set_sleep_mode = nvapi::Interface<decltype(&NvAPI_D3D_SetSleepMode)>(nvapi::SetSleepModeId());
  const auto init = nvapi::Interface<decltype(&NvAPI_Initialize)>(nvapi::InterfaceId("NvAPI_Initialize"));
  if (!set_sleep_mode || !init || init() != nvapi::kOk) {
    std::cout << "SKIP " << api << " native Reflex: NVAPI is unavailable\n";
    return;
  }
  reflex::EnsureReflexHook([] { return true; });  // the test executable remains loaded until process exit
  Check(reflex::HookInstalled(), "the native Reflex detour did not install");
  reflex::SetDesired({}, 0u);
  nvapi::SleepModeParams game{.version = NV_SET_SLEEP_MODE_PARAMS_VER};
  const auto status = set_sleep_mode(device.Get(), &game);
  if (status != nvapi::kOk) {
    std::cout << "SKIP " << api << " native Reflex lifecycle: the driver declined a test device (" << status << ")\n";
    return;
  }
  Check(reflex::ReadLiveState(device.Get()).known && reflex::ReadLiveState(device.Get()).known,
        "native settings did not stay attached across reads of the same device");
  reflex::SetDesired(reflex::ReflexModeOverride::ON, 0u);
  Check(!reflex::ReadLiveState(other).known, "an unmatched Present device inherited another device's Reflex state");
  Hardware(other, api);  // Also check an unmatched device while the real NVAPI hook is installed.
  Check(reflex::ReadLiveState(device.Get()).known, "an unmatched Present erased another device's native settings");
  device.Reset();
  Check(!reflex::ReadLiveState(other).known, "released native device left behind state on another device");
  reflex::SetDesired({}, 0u);
  std::cout << "PASS " << api << " native Reflex capture and device-owned lifetime\n";
}

}  // namespace

int main(int argc, char** argv) try {
  Restore177FpsCap();
  BoostToOnAndRestore();
  NativeModeAndRetry();
  RefusedCapKeepsNativeMode();
  Policy();
  if (argc == 2 && std::string_view(argv[1]) == "--hardware") {
    ComPtr<ID3D11Device> dx11;
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0u, nullptr, 0u, D3D11_SDK_VERSION,
                                      &dx11, nullptr, nullptr)), "could not make hardware D3D11 device");
    Hardware(dx11.Get(), "D3D11");
    ComPtr<ID3D12Device> dx12;
    Check(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dx12))), "could not make hardware D3D12 device");
    Hardware(dx12.Get(), "D3D12");
    HardwareNative(dx11, dx12.Get(), "D3D11");
    // Create an unmatched probe for D3D12 even if the D3D11 lifecycle test released its device.
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0u, nullptr, 0u, D3D11_SDK_VERSION,
                                      dx11.ReleaseAndGetAddressOf(), nullptr, nullptr)), "could not make a D3D11 probe device");
    HardwareNative(dx12, dx11.Get(), "D3D12");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
