#include "addon/reflex_override.hpp"

#include <d3d11.h>
#include <d3d12.h>
#include <MinHook.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "addon/reflex_limiter.hpp"
#include "ngx_hooks/minhook_once.hpp"
#include "nr/log.hpp"

namespace nexus::addon::reflex {
namespace {

using SetSleepModeFn = decltype(&NvAPI_D3D_SetSleepMode);
using Microsoft::WRL::ComPtr;

std::atomic<uint32_t> g_choices{0u};  // mode in low 2 bits, cap above; publish the pair together
std::atomic<SetSleepModeFn> g_original{nullptr};
std::atomic<uint32_t> g_install{0u};  // not started, hooking, hooked, failed

// Serialize native calls with replay so a panel refresh cannot undo a newer game request.
std::mutex g_device_mutex;
struct NativeTrace {
  struct Attempt {
    uint32_t mode = 0u;
    uint32_t boost = 0u;
    uint32_t interval = 0u;
    nvapi::Status result = nvapi::kOk;
  };
  using Refusal = std::array<std::optional<nvapi::Status>, 3>;
  std::array<Attempt, 3> attempts{};
  size_t count = 0u;

  nvapi::Status Submit(SetSleepModeFn original, IUnknown* device, nvapi::SleepModeParams* params) {
    auto& attempt = attempts[count++];  // override, mode only, then game packet
    attempt = {params->bLowLatencyMode, params->bLowLatencyBoost, params->minimumIntervalUs};
    return attempt.result = original ? original(device, params) : nvapi::kUnavailable;
  }

  bool RefusalChanged(std::optional<Refusal>& previous) const {
    if (attempts[0].result == nvapi::kOk) return std::exchange(previous, std::nullopt).has_value();
    // A game may change its interval every frame without changing the driver outcome.
    Refusal outcome{};
    for (size_t i = 0; i < count; ++i) outcome[i] = attempts[i].result;
    if (previous == outcome) return false;
    previous = outcome;
    return true;
  }

  void LogFallbacks(IUnknown* identity) const {
    for (size_t i = 1; i < count; ++i) {
      const auto& attempt = attempts[i];
      nr::Logf(nr::LogLevel::INFO, "reflex: SetSleepMode fallback #{} on device {}: mode {} boost {} interval {} us -> {}",
               i, static_cast<void*>(identity), attempt.mode, attempt.boost, attempt.interval, static_cast<int32_t>(attempt.result));
    }
  }
};

struct DeviceState {
  DeviceLimiter limiter;
  std::optional<NativeTrace::Refusal> game_refusal;
  std::optional<NativeTrace::Refusal> replay_refusal;
  bool logged_native = false;
};
constexpr GUID REFLEX_STATE_ID = {0x71839410,0x24ef,0x4d2d,{0xb4,0x55,0xf9,0x82,0xfc,0x33,0xc0,0x09}};

class DeviceAttachment final : public IUnknown {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid != __uuidof(IUnknown)) return E_NOINTERFACE;
    *out = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG refs = --refs_;
    if (refs == 0u) delete this;
    return refs;
  }
  const std::shared_ptr<DeviceState> state = std::make_shared<DeviceState>();
 private:
  std::atomic<ULONG> refs_{1u};
};

template<class D3DDevice>
std::shared_ptr<DeviceState> AttachedState(D3DDevice& device, bool create) {
  ComPtr<IUnknown> existing;
  UINT size = sizeof(IUnknown*);
  if (SUCCEEDED(device.GetPrivateData(REFLEX_STATE_ID, &size, existing.GetAddressOf())) && existing) {
    return static_cast<DeviceAttachment&>(*existing.Get()).state;
  }
  if (!create) return {};
  ComPtr<DeviceAttachment> attachment;
  attachment.Attach(new DeviceAttachment());
  if (FAILED(device.SetPrivateDataInterface(REFLEX_STATE_ID, attachment.Get()))) return {};
  return attachment->state;
}

// Called under g_device_mutex. Only the installed, pinned detour creates these COM objects.
std::shared_ptr<DeviceState> NativeState(IUnknown* device, bool create = false) {
  ComPtr<ID3D11Device> d3d11;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&d3d11)))) return AttachedState(*d3d11.Get(), create);
  ComPtr<ID3D12Device> d3d12;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&d3d12)))) return AttachedState(*d3d12.Get(), create);
  return {};
}

// Use COM identity, not the particular interface pointer passed to SetSleepMode. The caller keeps
// the device alive; the identity is used only for logging.
IUnknown* Identity(IUnknown* device) {
  IUnknown* identity = nullptr;
  if (device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&identity))) && identity) {
    identity->Release();
    return identity;
  }
  return device;
}

void LogGameRequest(IUnknown* identity, const nvapi::SleepModeParams& params, const NativeTrace& trace, DeviceState& state) {
  // Always identify new devices and refusal/recovery transitions, plus early calls and new request shapes.
  static uint32_t calls = 0u;
  static uint64_t shapes[16]{};
  const uint64_t shape = (static_cast<uint64_t>(params.minimumIntervalUs) << 3u)
                       | (params.bLowLatencyBoost ? 4u : 0u) | (params.bLowLatencyMode ? 2u : 0u) | 1u;
  const bool refusal_changed = (trace.attempts[0].result != nvapi::kOk || !state.limiter.State().rejected)
      && trace.RefusalChanged(state.game_refusal);
  const bool first_on_device = !std::exchange(state.logged_native, true);
  bool log = (++calls <= 5u) || first_on_device || refusal_changed;
  for (auto& seen : shapes) {
    if (seen == shape) break;
    if (seen == 0u) {
      seen = shape;
      log = true;
      break;
    }
  }
  if (log) {
    const auto& first = trace.attempts[0];
    nr::Logf(nr::LogLevel::INFO,
             "reflex: SetSleepMode call #{} on device {}: version {:#x}, game mode {} boost {} interval {} us; submitted mode {} boost {} interval {} us -> {}",
             calls, static_cast<void*>(identity), params.version, static_cast<uint32_t>(params.bLowLatencyMode),
             static_cast<uint32_t>(params.bLowLatencyBoost), params.minimumIntervalUs,
             first.mode, first.boost, first.interval, static_cast<int32_t>(first.result));
    trace.LogFallbacks(identity);
  }
}

nvapi::Status __cdecl SetSleepModeDetour(IUnknown* device, nvapi::SleepModeParams* params) {
  const auto original = g_original.load(std::memory_order_acquire);
  if (original == nullptr) return nvapi::kUnavailable;
  if (device == nullptr) return original(device, params);

  const auto identity = Identity(device);
  const std::lock_guard lock(g_device_mutex);
  const bool known = params && params->version == NV_SET_SLEEP_MODE_PARAMS_VER;
  std::shared_ptr<DeviceState> state;
  try {
    state = NativeState(device, known);
  } catch (...) {
  }
  if (!state) return original(device, params);
  const auto game = known ? *params : nvapi::SleepModeParams{};
  NativeTrace trace;
  const auto result = state->limiter.OnNative(params, Desired(), [&](auto* options) {
    return known ? trace.Submit(original, device, options) : original(device, options);
  });
  if (known) LogGameRequest(identity, game, trace, *state);
  else if (result == nvapi::kOk) {
    state->game_refusal.reset();
    state->replay_refusal.reset();
  }
  return result;
}

bool InstallReflexHook(const std::function<bool()>& pin_host) {
  const auto target = nvapi::Interface<SetSleepModeFn>(nvapi::SetSleepModeId());
  if (!target) return false;

  HMODULE pinned = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                     reinterpret_cast<LPCWSTR>(target), &pinned);
  if (const auto status = hooks::EnsureMinHook(); status != MH_OK) {
    nr::Logf(nr::LogLevel::WARN, "the Reflex override could not start MinHook: {}", MH_StatusToString(status));
    return false;
  }
  void* original = nullptr;
  if (MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&SetSleepModeDetour), &original) != MH_OK) {
    nr::Log(nr::LogLevel::WARN, "the Reflex override could not hook NvAPI_D3D_SetSleepMode");
    return false;
  }
  // NVAPI may be the only hook installed; keep its detour alive independently of NGX and Streamline.
  if (!pin_host() || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                        reinterpret_cast<LPCWSTR>(&SetSleepModeDetour), &pinned)) {
    MH_RemoveHook(reinterpret_cast<void*>(target));
    return false;
  }
  g_original.store(reinterpret_cast<SetSleepModeFn>(original), std::memory_order_release);
  if (MH_EnableHook(reinterpret_cast<void*>(target)) != MH_OK) {
    g_original.store(nullptr, std::memory_order_release);
    MH_RemoveHook(reinterpret_cast<void*>(target));
    nr::Log(nr::LogLevel::WARN, "the Reflex override could not enable the NvAPI_D3D_SetSleepMode hook");
    return false;
  }
  hooks::HoldMinHook();
  nr::Logf(nr::LogLevel::INFO, "the Reflex override hooked NvAPI_D3D_SetSleepMode at {}", reinterpret_cast<void*>(target));
  return true;
}

}  // namespace

void SetDesired(ReflexModeOverride mode, uint32_t fps_cap) {
  g_choices.store(((fps_cap > 1000u ? 0u : fps_cap) << 2u) | static_cast<uint32_t>(mode), std::memory_order_relaxed);
}

Choices Desired() noexcept {
  const uint32_t packed = g_choices.load(std::memory_order_relaxed);
  return {static_cast<ReflexModeOverride>(packed & 3u), packed >> 2u};
}

void EnsureReflexHook(const std::function<bool()>& pin_host) {
  uint32_t expected = 0u;
  if (!g_install.compare_exchange_strong(expected, 1u, std::memory_order_relaxed)) return;
  g_install.store(InstallReflexHook(pin_host) ? 2u : 3u, std::memory_order_release);
}

bool HookInstalled() noexcept { return g_original.load(std::memory_order_acquire) != nullptr; }

void OnPresent(IUnknown* device, Choices choices) noexcept try {
  if (!device) return;
  const auto original = g_original.load(std::memory_order_acquire);
  if (!original) return;
  const std::lock_guard lock(g_device_mutex);
  // A panel change while this Present was in flight takes effect on the next Present.
  if (choices != Desired()) return;
  const auto state = NativeState(device);
  if (!state) return;
  // GetSleepStatus does not expose the submitted minimumIntervalUs. Without an observed packet,
  // even a device reporting "Reflex off" may already have a game-set cap. Never write over it.
  NativeTrace trace;
  state->limiter.OnPresent(choices, DeviceLimiter::Clock::now(), [&](auto* options) {
    return trace.Submit(original, device, options);
  });
  if (trace.count != 0u) {
    const auto live = state->limiter.State();
    const bool refusal_changed = (trace.attempts[0].result != nvapi::kOk || !live.rejected)
        && trace.RefusalChanged(state->replay_refusal);
    const auto& first = trace.attempts[0];
    if (!live.rejected || refusal_changed) {
      const auto identity = Identity(device);
      nr::Logf(live.rejected ? nr::LogLevel::WARN : nr::LogLevel::INFO,
               "reflex: native settings refresh on primary Present device {}: requested {} FPS, submitted mode {} boost {} interval {} us -> {}; last accepted cap {} FPS",
               static_cast<void*>(identity), choices.fps, first.mode, first.boost, first.interval, static_cast<int32_t>(first.result), live.fps_cap);
      trace.LogFallbacks(identity);
    }
  }
} catch (...) {
}

LiveState ReadLiveState(IUnknown* device) noexcept try {
  if (!device) return {.unavailable = true};
  const std::lock_guard lock(g_device_mutex);
  const auto native = HookInstalled() ? NativeState(device) : nullptr;
  auto state = native ? native->limiter.State() : LiveState{};
  if (!state.known && !state.rejected) {
    state.unavailable = g_install.load(std::memory_order_acquire) == 3u;
  }
  return state;
} catch (...) {
  return {};
}

}  // namespace nexus::addon::reflex
