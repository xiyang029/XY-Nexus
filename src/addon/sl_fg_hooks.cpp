#include "addon/sl_fg_hooks.hpp"
#include "addon/sl_nr_hooks.hpp"
#include "addon/streamline_present.hpp"
#include "fg_host/streamline_sr.hpp"

#include <sl_core_api.h>
#include <sl_dlss_g.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "addon/fg_preset.hpp"
#include "addon/frame_rate.hpp"
#include "nr/log.hpp"

namespace nexus::addon::slfg {
namespace {

// ---- The Streamline ABI this file speaks (sl_dlss_g.h, the pinned SDK's own headers) ----
// The structures, enums, GUIDs and signatures below are the SDK's, not copies of it: the game's
// own sl::DLSSGOptions/sl::DLSSGState/sl::ViewportHandle are read and rebuilt exactly as NVIDIA
// declares them, including DLSSGOptions' own field defaults (bReserved15 = eInvalid). Every
// unknown structVersion is refused (forwarded unchanged), never guessed at.

using SetOptionsFn = PFun_slDLSSGSetOptions*;
using GetStateFn = PFun_slDLSSGGetState*;
using GetFeatureFunctionFn = PFun_slGetFeatureFunction*;
// ---- The panel's choices ----

std::atomic<uint32_t> g_force_multiplier{0u};   // 0 = follow the game; 2..kMaxMultiplier = force
std::atomic<bool> g_panel_fg_off_wanted{false};
std::atomic<bool> g_panel_fg_off_active{false};
std::atomic<bool> g_game_fg_requested{false};
enum class PanelFgOffError { NONE, REFUSED, UNSUPPORTED };
std::atomic<PanelFgOffError> g_panel_fg_off_error{PanelFgOffError::NONE};
std::atomic<uint64_t> g_hud_fg_evaluates{0u};
std::atomic<uint32_t> g_hud_presented_batch{0u};
// The provider reports numFramesToGenerateMax 5 (6x) on this stack; the panel offers up to 6x.
constexpr uint32_t kMaxMultiplier = 6u;
std::atomic<bool> g_dynamic_enabled{false};
// XMX owns the multiplier through its own model: every NVIDIA-only DLSS-G option below stands down.
std::atomic<bool> g_xmx_blocked{false};
std::atomic<uint32_t> g_dynamic_target_fps{0u};  // 0 = the display's refresh rate
std::atomic<bool> g_dynamic_d3d12{false};
// ---- Retry latches ----

std::atomic<uint32_t> g_force_failed_for{UINT32_MAX};
std::atomic<bool> g_dynamic_support_seen{false};
std::atomic<bool> g_dynamic_supported{false};
std::atomic<bool> g_dynamic_applied{false};
std::atomic<bool> g_dynamic_declined{false};
std::atomic<bool> g_dynamic_fell_back{false};
std::atomic<uint32_t> g_dynamic_set_failures{0u};
std::atomic<uint32_t> g_dynamic_probe_failures{0u};
std::atomic<uint32_t> g_state_logs{0u};

// ---- The Streamline owner gate (Dynamic MFG) ----
// Dynamic MFG is driven only when the module that owns the real slDLSSGSetOptions points at
// NVIDIA's own Streamline tree: a second hooking add-on sitting in between must not have Dynamic
// MFG driven through it. The capability gate itself stays the provider's own
// bIsDynamicMFGSupported (g_dynamic_support_seen / g_dynamic_supported).
std::atomic<bool> g_streamline_owner_seen{false};

void ObserveStreamlineFunctionOwner(const void* function) {
  HMODULE owner = nullptr;
  if (function == nullptr
      || GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(function), &owner) == FALSE
      || owner == nullptr) {
    nr::Logf(nr::LogLevel::INFO, "sl-fg: the wrapped function's owning module could not be resolved");
    return;
  }
  char path_utf8[MAX_PATH * 4] = {};
  wchar_t path[MAX_PATH * 4] = {};
  const DWORD length = GetModuleFileNameW(owner, path, static_cast<DWORD>(std::size(path)));
  if (length == 0 || length >= std::size(path)) return;
  WideCharToMultiByte(CP_UTF8, 0, path, -1, path_utf8, sizeof(path_utf8), nullptr, nullptr);
  _wcslwr_s(path, std::size(path));
  // "sl_dlss_g" covers sl.dlss_g.dll, the \models\sl_dlss_g_0\ tree and the OTA
  // \models\sl_dlss_g_override_*\ tree the driver swaps in (seen in the wild, 2026-10).
  const bool streamline_owner = wcsstr(path, L"sl.dlss_g") != nullptr
                                || wcsstr(path, L"sl_dlss_g") != nullptr
                                || wcsstr(path, L"sl.interposer") != nullptr;
  static std::atomic<bool> owner_logged{false};
  if (!owner_logged.exchange(true, std::memory_order_relaxed)) {
    // Named with the full path: this is where an OptiScaler-style shim (its own sl.interposer)
    // or another add-on in the chain becomes visible as the owner.
    nr::Logf(nr::LogLevel::INFO, "sl-fg: the wrapped function's owner is {} ({} a Streamline owner)", path_utf8,
             streamline_owner ? "is" : "is NOT");
  }
  if (!streamline_owner) return;
  g_streamline_owner_seen.store(true, std::memory_order_release);
}

bool IsTransientDynamicFailure(sl::Result result) {
  switch (result) {
    case sl::Result::eErrorDeviceNotCreated:
    case sl::Result::eErrorNGXFailed:
    case sl::Result::eErrorNotInitialized:
    case sl::Result::eErrorInitNotCalled:
    case sl::Result::eErrorFeatureManagerInvalidState:
    case sl::Result::eErrorInvalidState:
      return true;
    default:
      return false;
  }
}

// ---- The addon-owned options copy (hdr_compat.hpp's BuildAdvancedOptions) ----

bool KnownMode(sl::DLSSGMode mode) {
  switch (mode) {
    case sl::DLSSGMode::eOff:
    case sl::DLSSGMode::eOn:
    case sl::DLSSGMode::eAuto:
    case sl::DLSSGMode::eDynamic:
      return true;
    default:
      return false;
  }
}

bool BuildForwardedOptions(const sl::DLSSGOptions& source, sl::DLSSGOptions& destination,
                           uint32_t generated_frames, bool override_generated, bool enable_dynamic,
                           float dynamicTargetFrameRate) {
  const size_t version = source.structVersion;
  if (version < sl::kStructVersion1 || version > sl::kStructVersion5 || !KnownMode(source.mode)) return false;
  if (dynamicTargetFrameRate < 0.0f || dynamicTargetFrameRate > 1000.0f) return false;

  destination = sl::DLSSGOptions{};
  destination.next = source.next;
  // The interposer validates the structure GUID on entry: a zeroed structType is refused with
  // eErrorMissingInputParameter no matter what else the copy says. Always carry the game's own.
  destination.structType = source.structType;
  // Generating more than one frame needs the newer options fields (the OTA override provider
  // refuses a v2 request with eErrorMissingInputParameter for 3x/4x): promote to v5 whenever the
  // request is modified, with the added fields at their defaults. eDynamic needs v5 anyway.
  const bool modified = enable_dynamic || (override_generated && generated_frames > 0u);
  const size_t required_version = modified ? sl::kStructVersion5 : sl::kStructVersion1;
  destination.structVersion = version > required_version ? version : required_version;

  destination.mode = enable_dynamic && source.mode != sl::DLSSGMode::eOff ? sl::DLSSGMode::eDynamic : source.mode;
  destination.numFramesToGenerate = override_generated ? generated_frames : source.numFramesToGenerate;
  destination.flags = source.flags;
  destination.dynamicResWidth = source.dynamicResWidth;
  destination.dynamicResHeight = source.dynamicResHeight;
  destination.numBackBuffers = source.numBackBuffers;
  destination.mvecDepthWidth = source.mvecDepthWidth;
  destination.mvecDepthHeight = source.mvecDepthHeight;
  destination.colorWidth = source.colorWidth;
  destination.colorHeight = source.colorHeight;
  destination.colorBufferFormat = source.colorBufferFormat;
  destination.mvecBufferFormat = source.mvecBufferFormat;
  destination.depthBufferFormat = source.depthBufferFormat;
  destination.hudLessBufferFormat = source.hudLessBufferFormat;
  destination.uiBufferFormat = source.uiBufferFormat;
  destination.onErrorCallback = source.onErrorCallback;
  if (version >= sl::kStructVersion2) destination.bReserved15 = source.bReserved15;
  if (version >= sl::kStructVersion3) destination.queueParallelismMode = source.queueParallelismMode;
  destination.enableUserInterfaceRecomposition =
      version >= sl::kStructVersion4 ? source.enableUserInterfaceRecomposition : sl::Boolean::eFalse;
  if (version >= sl::kStructVersion5) destination.dynamicTargetFrameRate = source.dynamicTargetFrameRate;
  if (enable_dynamic) destination.dynamicTargetFrameRate = dynamicTargetFrameRate;
  return true;
}

bool BuildOffOptions(const sl::DLSSGOptions& source, sl::DLSSGOptions& destination) {
  if (!BuildForwardedOptions(source, destination, 0u, false, false, 0.f)) return false;
  destination.mode = sl::DLSSGMode::eOff;
  destination.flags = static_cast<sl::DLSSGFlags>(static_cast<uint32_t>(destination.flags)
      & ~static_cast<uint32_t>(sl::DLSSGFlags::eRetainResourcesWhenOff));
  return true;
}

// ---- Diagnostics ----
// Every wrapper decision logs once per distinct shape: these lines are how a live test says WHY
// an override did or did not land (called at all? which ABI? which branch? what result?).

void LogSlResult(const char* what, sl::Result result) {
  // Edge log: one line per distinct (tag, result) pair, for the process's life. `what` is always a
  // literal here, so its address identifies the branch and a user-space pointer leaves the top bits
  // free.
  //
  // A single "last key" is not enough: two branches that alternate -- Dynamic MFG submits eDynamic
  // and the priority passthrough on every frame -- keep replacing each other's key, so every call
  // looks new when the game submits options every frame.
  const uint64_t key = reinterpret_cast<uint64_t>(what) | (static_cast<uint64_t>(static_cast<uint32_t>(result)) << 48);
  static std::atomic<uint64_t> seen[64]{};
  for (auto& slot : seen) {
    uint64_t known = slot.load(std::memory_order_relaxed);
    if (known == key) return;
    if (known == 0u && slot.compare_exchange_strong(known, key, std::memory_order_relaxed)) {
      nr::Logf(nr::LogLevel::INFO, "sl-fg: {} -> sl result {}", what, static_cast<uint32_t>(result));
      return;
    }
  }
  // 64 distinct pairs: the table is full, so say nothing rather than log every frame.
}

// ---- The wrappers ----

std::atomic<SetOptionsFn> g_real_set_options{nullptr};
std::atomic<GetStateFn> g_real_get_state{nullptr};
std::atomic<void*> g_real_get_feature_function{nullptr};
std::atomic<bool> g_override_applied_logged{false};
// Serialize addon replays and provider calls with shutdown invalidation. The interposer export
// stays pinned, but the feature functions it returns belong to unloadable plugins.
std::recursive_mutex g_lifecycle_mutex;
bool g_shutting_down = false;
std::atomic<uint32_t> g_active_probes{0u};

using FixedRetryClock = std::chrono::steady_clock;
struct FixedRefusal {
  sl::DLSSGOptions options;
  uint32_t desired;
  FixedRetryClock::time_point until;
};
// Owned scalar snapshots only; never retain caller-owned extension chains. Guarded by lifecycle_mutex.
std::unordered_map<uint32_t, FixedRefusal> g_fixed_refusals;

bool SameFixedOptions(const sl::DLSSGOptions& a, const sl::DLSSGOptions& b) {
  const auto fields = [](const sl::DLSSGOptions& o) {
    return std::tie(o.structType, o.structVersion, o.mode, o.numFramesToGenerate, o.flags,
                    o.dynamicResWidth, o.dynamicResHeight, o.numBackBuffers, o.mvecDepthWidth, o.mvecDepthHeight,
                    o.colorWidth, o.colorHeight, o.colorBufferFormat, o.mvecBufferFormat, o.depthBufferFormat,
                    o.hudLessBufferFormat, o.uiBufferFormat, o.onErrorCallback, o.bReserved15,
                    o.queueParallelismMode, o.enableUserInterfaceRecomposition, o.dynamicTargetFrameRate);
  };
  return fields(a) == fields(b);
}

thread_local bool submitting_options = false;
sl::Result SubmitSetOptions(SetOptionsFn real, const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options,
                            bool panel_fg_off = false) {
  struct Scope {
    bool previous = std::exchange(submitting_options, true);
    ~Scope() { submitting_options = previous; }
  } scope;
  const sl::Result result = real(viewport, options);
  if (result == sl::Result::eOk) {
    g_panel_fg_off_active.store(panel_fg_off, std::memory_order_release);
  } else if (!panel_fg_off && g_panel_fg_off_active.load(std::memory_order_acquire)) {
    g_panel_fg_off_error.store(PanelFgOffError::REFUSED, std::memory_order_release);
  }
  return result;
}

// What the runtime last accepted, for the panel's live row (addon/sl_fg_hooks.hpp's LiveState):
// presented frames per real frame, whether the panel's multiplier is the one in force, and whether
// Dynamic MFG owns the choice instead.
std::atomic<uint32_t> g_live_multiplier{1u};
std::atomic<bool> g_live_panel_multiplier{false};  // the accepted count is the panel's, not the game's
std::atomic<bool> g_live_dynamic{false};

void RecordAccepted(uint32_t generated_frames, bool panel_chosen, bool dynamic = false) {
  g_live_dynamic.store(dynamic, std::memory_order_relaxed);
  g_live_multiplier.store(generated_frames + 1u, std::memory_order_relaxed);
  g_live_panel_multiplier.store(panel_chosen, std::memory_order_relaxed);
}

// ---- The live replay ----
// A panel change would otherwise wait for the game's own next slDLSSGSetOptions call, which many
// games only make from their settings menu. The latest replayable game request is cached and
// re-submitted from the add-on's Present poll (the game's present thread), once per change; a
// refused replay fails safe back to waiting for the game's own next call.
// Replay data is protected by g_lifecycle_mutex, including shutdown invalidation.
sl::ViewportHandle g_replay_viewport{};
sl::DLSSGOptions g_replay_options{};
bool g_replay_valid = false;
std::atomic<bool> g_replay_pending{false};

// ---- The FG model preset's live switch (addon/fg_preset.hpp) ----
// The provider builds its frame-generation model from a configuration it caches at the first FG create,
// and only rebuilds it when that cache is empty -- which the add-on can only empty while no FG feature
// lives (NotifyFgQuiescent). A game that keeps frame generation on therefore never reaches the new
// preset by itself. This controller drives it there: submit Off (without eRetainResourcesWhenOff, so the
// feature is really released), wait for the release to empty the provider's cache, then submit the
// game's own options again -- the create that follows reads the panel's preset. A drain that does not
// land within kDrainTimeoutMs gives up and restores the game's request, so the player never loses frame
// generation to a refused switch.
constexpr uint64_t kDrainTimeoutMs = 4000u;
std::atomic<uint32_t> g_drain{0u};  // 0 = idle, 1 = draining
std::atomic<uint64_t> g_drain_started_ms{0u};
std::atomic<uint64_t> g_drain_resets{0u};  // the provider's reset count when this drain began

bool Draining() {
  return g_drain.load(std::memory_order_acquire) != 0u;
}

// A latest request that still asks for FG, for the preset switch: a later game-side Off
// means nothing may drain or resume an older enabled request.
bool LastEnabledRequest(sl::ViewportHandle& viewport, sl::DLSSGOptions& options) {
  if (!g_replay_valid || g_replay_options.mode == sl::DLSSGMode::eOff) return false;
  viewport = g_replay_viewport;
  options = g_replay_options;
  return true;
}

// The drain's Off submission: the game's own last enabled request with mode Off and the resource
// retention bit cleared, so the provider releases the feature instead of keeping it alive.
bool SubmitDrainOff(SetOptionsFn real, const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  sl::DLSSGOptions off{};
  if (!BuildOffOptions(options, off)) return false;
  const sl::Result result = SubmitSetOptions(real, viewport, off);
  LogSlResult("submitted Off for the FG preset switch (resources not retained)", result);
  // Stop reporting the old model immediately. Resource release is confirmed separately.
  if (result == sl::Result::eOk) NoteFgPresetEvaluate(false);
  return result == sl::Result::eOk;
}

// Puts the game's own request back, which is what resumes frame generation after the drain. It goes
// through the panel's wrapper, not the raw function: the multiplier and option rows a player set must
// still stand after the switch -- the drain only borrows the submission to release the model.
sl::Result SetOptionsAt(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options, FixedRetryClock::time_point now,
                       bool game_request = true);

void ResumeGameRequest() {
  sl::ViewportHandle viewport{};
  sl::DLSSGOptions options{};
  if (!LastEnabledRequest(viewport, options)) return;
  LogSlResult("resubmitted the game's own frame-generation options after the FG preset switch",
              SetOptionsAt(viewport, options, FixedRetryClock::now(), false));
}

void CacheReplaySubmission(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  sl::DLSSGOptions copy{};
  const bool valid = options.next == nullptr && viewport.next == nullptr
                     && BuildForwardedOptions(options, copy, 0u, false, false, 0.f);
  g_replay_valid = valid;  // Never replay an older request or retain a caller-owned extension chain.
  if (!valid) {
    g_replay_viewport = sl::ViewportHandle{};
    g_replay_options = sl::DLSSGOptions{};
    return;
  }
  g_replay_viewport = viewport;
  // Cache Off too: disabling the experiment must never revive an older enabled game request.
  g_replay_options = copy;
}

bool DynamicReady(bool game_enabled) {
  // XMX: NVIDIA's Dynamic MFG asks the provider to own the multiplier, but in this mode XeFG owns
  // the generation and its count comes from the ported model, so the row stands down.
  if (g_xmx_blocked.load(std::memory_order_relaxed) || g_panel_fg_off_wanted.load(std::memory_order_relaxed)) return false;
  return game_enabled && g_dynamic_enabled.load(std::memory_order_relaxed) && g_dynamic_d3d12.load(std::memory_order_relaxed)
         && g_streamline_owner_seen.load(std::memory_order_acquire) && g_dynamic_support_seen.load(std::memory_order_acquire)
         && g_dynamic_supported.load(std::memory_order_relaxed)
         && !g_dynamic_declined.load(std::memory_order_relaxed);
}

// Forwards the game's own request unchanged, keeping the panel's live row honest: the panel's own
// count is not in force here, so the row must not keep showing a number nothing applied.
sl::Result ForwardGameRequest(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options, SetOptionsFn real) {
  const sl::Result result = SubmitSetOptions(real, viewport, options);
  if (result == sl::Result::eOk) RecordAccepted(options.mode == sl::DLSSGMode::eOff ? 0u : options.numFramesToGenerate, false);
  return result;
}

// Called only after SetOptionsAt selected Dynamic MFG. Fixed-multiplier submissions
// have their own retry policy and never enter the Dynamic fallback ladder.
sl::Result CallDynamicOptions(SetOptionsFn real, const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  const float target = static_cast<float>(g_dynamic_target_fps.load(std::memory_order_relaxed));
  sl::DLSSGOptions forwarded{};
  if (!BuildForwardedOptions(options, forwarded, 0u, false, true, target)) {
    g_dynamic_applied.store(false, std::memory_order_relaxed);
    g_dynamic_declined.store(true, std::memory_order_release);
    if (!g_dynamic_fell_back.exchange(true, std::memory_order_relaxed)) {
      nr::Logf(nr::LogLevel::WARN, "Dynamic MFG was not submitted: the game supplied an unknown DLSSGOptions ABI; fixed mode remains active");
    }
    return SubmitSetOptions(real, viewport, options);
  }

  const sl::Result result = SubmitSetOptions(real, viewport, forwarded);
  LogSlResult("dynamic submission (eDynamic)", result);
  if (result == sl::Result::eOk) {
    RecordAccepted(0u, false, true);  // The provider owns the multiplier; no fixed count is claimed.
    g_dynamic_set_failures.store(0u, std::memory_order_relaxed);
    g_dynamic_fell_back.store(false, std::memory_order_relaxed);
    if (!g_dynamic_applied.exchange(true, std::memory_order_acq_rel)) {
      nr::Logf(nr::LogLevel::INFO, "NVIDIA Dynamic MFG accepted (target {}); multiplier selection and pacing remain provider-controlled",
               target == 0.0f ? "active-display refresh" : std::to_string(static_cast<unsigned>(target)) + " FPS");
    }
    return result;
  }

  // A successful fixed fallback still counts as a Dynamic rejection. Bound transient retries.
  constexpr uint32_t kMaxTransientDynamicFailures = 4u;
  const uint32_t failures = g_dynamic_set_failures.fetch_add(1u, std::memory_order_relaxed) + 1u;
  const bool retry_later = IsTransientDynamicFailure(result) && failures < kMaxTransientDynamicFailures;
  g_dynamic_declined.store(!retry_later, std::memory_order_release);
  g_dynamic_applied.store(false, std::memory_order_release);
  sl::DLSSGOptions plain{};
  if (BuildForwardedOptions(options, plain, 0u, false, false, 0.f)) {
    const sl::Result retry = SubmitSetOptions(real, viewport, plain);
    if (retry == sl::Result::eOk) {
      RecordAccepted(plain.numFramesToGenerate, false);
      if (!g_dynamic_fell_back.exchange(true, std::memory_order_relaxed)) {
        nr::Logf(nr::LogLevel::WARN, "NVIDIA Dynamic MFG was rejected with sl result {}; fixed mode was restored and accepted",
                 static_cast<uint32_t>(result));
      }
      return retry;
    }
  }
  if (!g_dynamic_fell_back.exchange(true, std::memory_order_relaxed)) {
    nr::Logf(nr::LogLevel::WARN, "NVIDIA Dynamic MFG was rejected with sl result {}; restoring the game's fixed mode. {}",
             static_cast<uint32_t>(result),
             retry_later ? "The next game-side SetOptions call will retry because this result can be transient."
                         : "Toggle frame generation or the addon option to retry.");
  }
  return ForwardGameRequest(viewport, options, real);
}

sl::Result CallFixedOptions(SetOptionsFn real, const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options,
                            uint32_t generated_frames) {
  sl::DLSSGOptions forwarded{};
  if (!BuildForwardedOptions(options, forwarded, generated_frames, true, false, 0.f)) {
    return SubmitSetOptions(real, viewport, options);
  }
  const sl::Result result = SubmitSetOptions(real, viewport, forwarded);
  if (result == sl::Result::eOk) RecordAccepted(generated_frames, true);
  return result;
}

sl::Result SetOptionsAt(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options, FixedRetryClock::time_point now, bool game_request) {
  const std::lock_guard guard(g_lifecycle_mutex);
  const auto real = g_real_set_options.load(std::memory_order_acquire);
  if (real == nullptr) return sl::Result::eErrorNotInitialized;
  if (game_request) {
    g_game_fg_requested.store(options.structType == sl::DLSSGOptions::s_structType
        && options.structVersion >= sl::kStructVersion1 && options.structVersion <= sl::kStructVersion5
        && KnownMode(options.mode) && options.mode != sl::DLSSGMode::eOff, std::memory_order_release);
  }
  CacheReplaySubmission(viewport, options);
  if (!KnownMode(options.mode)) {
    g_fixed_refusals.clear();
    // CacheReplaySubmission invalidated the previous request. An unknown mode must not enter
    // multiplier, Dynamic, HUD-only or preset-drain policy, nor resume an older cached request.
    g_drain.store(0u, std::memory_order_release);
    const sl::Result result = SubmitSetOptions(real, viewport, options);
    LogSlResult("unknown DLSSGMode; forwarded unchanged", result);
    return result;
  }
  // This wins over Dynamic MFG, forced multipliers and a preset drain. Never fall back to an
  // enabled request on rejection: that would silently start generating frames against this choice.
  if (g_panel_fg_off_wanted.load(std::memory_order_acquire)) {
    g_fixed_refusals.erase(static_cast<uint32_t>(viewport));
    g_drain.store(0u, std::memory_order_release);
    sl::DLSSGOptions off{};
    if (!BuildOffOptions(options, off)) {
      g_panel_fg_off_error.store(PanelFgOffError::UNSUPPORTED, std::memory_order_release);
      LogSlResult("FG Off: unsupported options ABI; no request submitted", sl::Result::eErrorUnsupportedInterface);
      return sl::Result::eErrorUnsupportedInterface;
    }
    const sl::Result result = SubmitSetOptions(real, viewport, off, true);
    g_panel_fg_off_error.store(result == sl::Result::eOk ? PanelFgOffError::NONE : PanelFgOffError::REFUSED, std::memory_order_release);
    if (result == sl::Result::eOk) RecordAccepted(0u, false);
    LogSlResult("FG multiplier Off: submitted backend Off without resource retention", result);
    return result;
  }

  const bool game_enabled = options.mode != sl::DLSSGMode::eOff;
  // Keep FG off throughout the drain even if the game submits On every frame.
  // Restore the latest replayable request once the provider releases the cached model.
  if (game_enabled && Draining()) {
    g_fixed_refusals.erase(static_cast<uint32_t>(viewport));
    sl::DLSSGOptions off{};
    if (!BuildOffOptions(options, off)) return sl::Result::eErrorUnsupportedInterface;
    const sl::Result result = SubmitSetOptions(real, viewport, off);
    if (result == sl::Result::eOk) RecordAccepted(0u, false);
    LogSlResult("submitted backend Off for a game request during the FG preset drain", result);
    return result;
  }
  if (!game_enabled) {
    // A game-side off/on cycle is a safe retry boundary after a rejection.
    g_dynamic_declined.store(false, std::memory_order_release);
    g_dynamic_applied.store(false, std::memory_order_relaxed);
  }

  const bool dynamic_ready = DynamicReady(game_enabled);
  const uint32_t multiplier = g_force_multiplier.load(std::memory_order_relaxed);
  const uint32_t requested = options.numFramesToGenerate;
  // The request line is an edge log too: The Witcher 3 submits the same off shape every frame, and a
  // line per frame buried a session in 21k copies of it. Every field the line prints is in the key.
  const uint64_t shape = (static_cast<uint64_t>(static_cast<uint32_t>(options.mode) & 0xffu))
                         | (static_cast<uint64_t>(options.structVersion & 0xffu) << 8)
                         | (static_cast<uint64_t>(requested & 0xffu) << 16)
                         | (static_cast<uint64_t>(static_cast<uint32_t>(options.hudLessBufferFormat) & 0xffu) << 24)
                         | (static_cast<uint64_t>(static_cast<uint32_t>(options.uiBufferFormat) & 0xffu) << 32)
                         | (static_cast<uint64_t>(multiplier & 0xffu) << 40)
                         | (static_cast<uint64_t>(g_dynamic_enabled.load(std::memory_order_relaxed) ? 1u : 0u) << 48)
                         | (static_cast<uint64_t>(dynamic_ready ? 1u : 0u) << 49);
  // Every shape seen, not just the last one: the off/on shapes a menu toggle alternates between would
  // otherwise each count as a change on every submit, which is the same spam the last-key scheme let
  // through in LogSlResult.
  static std::atomic<uint64_t> known_shapes[16]{};
  bool shape_changed = false;
  for (auto& slot : known_shapes) {
    uint64_t known = slot.load(std::memory_order_relaxed);
    if (known == shape) break;
    if (known == 0u && slot.compare_exchange_strong(known, shape, std::memory_order_relaxed)) {
      shape_changed = true;
      break;
    }
  }
  if (shape_changed) {
    nr::Logf(nr::LogLevel::INFO,
             "sl-fg: slDLSSGSetOptions(mode {}, v{}, numFramesToGenerate {} = {}x, hudless fmt {}, ui fmt {}); panel: multiplier {}, dynamic {} -> {}",
             static_cast<uint32_t>(options.mode), options.structVersion, requested, requested + 1u,
             options.hudLessBufferFormat, options.uiBufferFormat, multiplier,
             g_dynamic_enabled.load(std::memory_order_relaxed) ? "on" : "off",
             dynamic_ready ? "eligible" : "not eligible");
    if (!dynamic_ready && g_dynamic_enabled.load(std::memory_order_relaxed)) {
      // Which gate held it back: exactly what a live test needs to know.
      nr::Logf(nr::LogLevel::INFO,
               "sl-fg: dynamic gates: game_enabled={} enabled={} d3d12={} sl_owner={} support_seen={} supported={} declined={}",
               game_enabled, g_dynamic_enabled.load(std::memory_order_relaxed),
               g_dynamic_d3d12.load(std::memory_order_relaxed),
               g_streamline_owner_seen.load(std::memory_order_acquire),
               g_dynamic_support_seen.load(std::memory_order_acquire), g_dynamic_supported.load(std::memory_order_relaxed),
               g_dynamic_declined.load(std::memory_order_relaxed));
    }
  }

  // Fixed-multiplier force policy (force_policy.hpp): Off is never rewritten; Dynamic owns the
  // selection while it is eligible; otherwise 2..6 replaces the game's count with multiplier-1.
  if (!game_enabled || dynamic_ready) {
    g_fixed_refusals.erase(static_cast<uint32_t>(viewport));
    const sl::Result result = !game_enabled ? ForwardGameRequest(viewport, options, real) : CallDynamicOptions(real, viewport, options);
    LogSlResult(!game_enabled ? "forwarded the game's Off request unchanged" : "dynamic-priority passthrough", result);
    return result;
  }

  if (multiplier < 2u || multiplier > kMaxMultiplier) {
    g_fixed_refusals.erase(static_cast<uint32_t>(viewport));
    const sl::Result result = ForwardGameRequest(viewport, options, real);
    LogSlResult("no panel multiplier selected; forwarded unchanged", result);
    return result;
  }

  const uint32_t desired = multiplier - 1u;
  if (desired == requested) {
    g_fixed_refusals.erase(static_cast<uint32_t>(viewport));
    const sl::Result result = ForwardGameRequest(viewport, options, real);
    LogSlResult("the game's request already equals the panel's multiplier; forwarded", result);
    return result;
  }

  if (options.structVersion < sl::kStructVersion1 || options.structVersion > sl::kStructVersion5) {
    g_fixed_refusals.erase(static_cast<uint32_t>(viewport));
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true, std::memory_order_relaxed)) {
      nr::Logf(nr::LogLevel::WARN, "the FG multiplier override refuses an unknown DLSSGOptions ABI; forwarding the game's request unchanged");
    }
    const sl::Result result = SubmitSetOptions(real, viewport, options);
    LogSlResult("unknown DLSSGOptions ABI; forwarded unchanged", result);
    return result;
  }

  sl::DLSSGOptions snapshot{};
  const bool cacheable = options.next == nullptr && viewport.next == nullptr
      && viewport.structVersion == sl::kStructVersion1 && viewport.structType == sl::ViewportHandle::s_structType
      && BuildForwardedOptions(options, snapshot, 0u, false, false, 0.f);
  const uint32_t viewport_id = static_cast<uint32_t>(viewport);
  if (cacheable) {
    const auto refused = g_fixed_refusals.find(viewport_id);
    if (refused != g_fixed_refusals.end() && now < refused->second.until
        && desired == refused->second.desired && SameFixedOptions(snapshot, refused->second.options)) {
      // Still submit the game packet and return its real result on every call during backoff.
      return ForwardGameRequest(viewport, options, real);
    }
  }
  g_fixed_refusals.erase(viewport_id);

  sl::Result result = CallFixedOptions(real, viewport, options, desired);
  LogSlResult("override submission (attempt 1)", result);
  if (result != sl::Result::eOk && IsTransientDynamicFailure(result)) {
    // eErrorFeatureManagerInvalidState can simply mean DLSS-G was not ready yet. Retry once
    // with the SAME overridden count before giving the count up as refused (MFGAdaUnlock's
    // lesson: dropping straight back would silently discard a working 4x).
    const sl::Result retry = CallFixedOptions(real, viewport, options, desired);
    LogSlResult("override submission (retry)", retry);
    if (retry == sl::Result::eOk) {
      nr::Logf(nr::LogLevel::INFO, "slDLSSGSetOptions returned {} on the first attempt but accepted the override on retry; that first failure was feature-manager state",
               static_cast<uint32_t>(result));
    }
    result = retry;
  }
  if (result != sl::Result::eOk) {
    if (cacheable) g_fixed_refusals.insert_or_assign(viewport_id, FixedRefusal{snapshot, desired, now + std::chrono::seconds(1)});
    if (g_force_failed_for.exchange(desired, std::memory_order_relaxed) != desired) {
      nr::Logf(nr::LogLevel::WARN, "slDLSSGSetOptions refused numFramesToGenerate={} (result {}); falling back to the game's request of {}",
               desired, static_cast<uint32_t>(result), requested);
    }
    const sl::Result fallback = ForwardGameRequest(viewport, options, real);
    LogSlResult("fallback to the game's own request after a refused override", fallback);
    return fallback;
  }

  if (!g_override_applied_logged.exchange(true, std::memory_order_relaxed)) {
    nr::Logf(nr::LogLevel::INFO, "overriding DLSS-G numFramesToGenerate from {} ({}x) to {} ({}x); accepted",
             requested, requested + 1u, desired, multiplier);
  }
  return result;
}

sl::Result SubmitGameOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  return SetOptionsAt(viewport, options, FixedRetryClock::now());
}
sl::Result HookedSetOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  return fg_host::GameFgOptions(viewport, options, &SubmitGameOptions);
}

sl::Result HookedGetState(const sl::ViewportHandle& viewport, sl::DLSSGState& state, const sl::DLSSGOptions* options) {
  const std::lock_guard guard(g_lifecycle_mutex);
  // Another addon or a reloaded wrapper can hand out a pointer that calls back into this
  // wrapper; re-entering would overflow the stack.
  thread_local bool call_active = false;
  if (call_active) return sl::Result::eErrorInvalidState;

  const auto real = g_real_get_state.load(std::memory_order_acquire);
  if (real == nullptr) return sl::Result::eErrorNotInitialized;

  const size_t caller_version = state.structVersion;
  sl::Result result;
  sl::DLSSGState extended{};
  constexpr uint32_t kMaxDynamicProbeFailures = 8u;
  // Probe only when Dynamic MFG needs an unknown capability. Older games cannot see the v4
  // flag: query into addon-owned storage and copy back only what the caller's ABI guarantees.
  const bool probe_dynamic_state =
      g_dynamic_enabled.load(std::memory_order_relaxed)
      && !g_dynamic_support_seen.load(std::memory_order_acquire)
      && caller_version >= sl::kStructVersion1 && caller_version < sl::kStructVersion4
      && g_dynamic_probe_failures.load(std::memory_order_relaxed) < kMaxDynamicProbeFailures;
  // Some games poll GetState every frame: log the first few calls only.
  const uint32_t logged = g_state_logs.fetch_add(1u, std::memory_order_relaxed);
  if (logged < 10u) {
    nr::Logf(nr::LogLevel::INFO, "sl-fg: slDLSSGGetState(v{}), probing v4 for Dynamic support: {}", caller_version,
             probe_dynamic_state ? "yes" : "no");
  }
  const sl::DLSSGState* observed = &state;
  if (probe_dynamic_state) {
    // Query v4 into addon-owned storage: the header must name the v4 ABI (a zero-initialized
    // structVersion would query nothing and no dynamic flag would ever come back).
    extended.next = state.next;
    extended.structType = state.structType;
    extended.structVersion = sl::kStructVersion4;
    call_active = true;
    result = real(viewport, extended, options);
    call_active = false;
    if (result == sl::Result::eOk) {
      g_dynamic_probe_failures.store(0u, std::memory_order_relaxed);
      observed = &extended;
      state.estimatedVRAMUsageInBytes = extended.estimatedVRAMUsageInBytes;
      state.status = extended.status;
      state.minWidthOrHeight = extended.minWidthOrHeight;
      state.numFramesActuallyPresented = extended.numFramesActuallyPresented;
      if (caller_version >= sl::kStructVersion2) {
        state.numFramesToGenerateMax = extended.numFramesToGenerateMax;
        state.bReserved4 = extended.bReserved4;
        state.bIsVsyncSupportAvailable = extended.bIsVsyncSupportAvailable;
        state.inputsProcessingCompletionFence = extended.inputsProcessingCompletionFence;
        state.lastPresentInputsProcessingCompletionFenceValue = extended.lastPresentInputsProcessingCompletionFenceValue;
      }
    } else {
      const bool structurally_unsupported = result == sl::Result::eErrorInvalidParameter
                                            || result == sl::Result::eErrorUnsupportedInterface
                                            || result == sl::Result::eErrorFeatureNotSupported;
      g_dynamic_probe_failures.store(structurally_unsupported ? kMaxDynamicProbeFailures : g_dynamic_probe_failures.load(std::memory_order_relaxed) + 1u,
                                     std::memory_order_relaxed);
      call_active = true;
      result = real(viewport, state, options);
      call_active = false;
    }
  } else {
    call_active = true;
    result = real(viewport, state, options);
    call_active = false;
  }

  if (logged < 10u) {
    const int dynamic_flag = observed->structVersion >= sl::kStructVersion4 ? static_cast<int>(observed->bIsDynamicMFGSupported) : -1;
    nr::Logf(nr::LogLevel::INFO, "sl-fg: slDLSSGGetState -> result {}, max generated {}, dynamic flag {} (state v{})",
             static_cast<uint32_t>(result), observed->numFramesToGenerateMax, dynamic_flag, observed->structVersion);
  }
  // The presented batch, for the frame-rate row: one sample per real frame, the last one of the frame
  // winning (several GetState calls read the same batch).
  if (result == sl::Result::eOk && observed->structVersion >= sl::kStructVersion1) {
    framerate::OnPresentedBatch(observed->numFramesActuallyPresented);
    g_hud_presented_batch.store(observed->numFramesActuallyPresented, std::memory_order_relaxed);
  }
  if (result == sl::Result::eOk) {
    if (observed->structVersion >= sl::kStructVersion4
        && (observed->bIsDynamicMFGSupported == sl::Boolean::eTrue || observed->bIsDynamicMFGSupported == sl::Boolean::eFalse)) {
      const bool supported = observed->bIsDynamicMFGSupported == sl::Boolean::eTrue;
      const bool previous = g_dynamic_supported.exchange(supported, std::memory_order_acq_rel);
      const bool was_seen = g_dynamic_support_seen.exchange(true, std::memory_order_release);
      if (!was_seen || previous != supported) {
        nr::Logf(nr::LogLevel::INFO, "slDLSSGGetState {} NVIDIA Dynamic MFG support",
                 supported ? "confirms" : "reports no");
      }
    }
  }

  // Report this query's backend ceiling unchanged, even when panel overrides are active.
  return result;
}

void WrapFeature(sl::Feature feature, const char* function_name, void*& function) {
  slnr::ObserveFunction(function_name, function);
  if (feature == sl::kFeatureDLSS_G && strcmp(function_name, "slDLSSGSetOptions") == 0
      && function != reinterpret_cast<void*>(&HookedSetOptions)) {
    ObserveStreamlineFunctionOwner(function);
    g_real_set_options.store(reinterpret_cast<SetOptionsFn>(function), std::memory_order_release);
    function = reinterpret_cast<void*>(&HookedSetOptions);
    nr::Logf(nr::LogLevel::INFO, "wrapped slDLSSGSetOptions; the FG multiplier override is live");
  } else if (feature == sl::kFeatureDLSS_G && strcmp(function_name, "slDLSSGGetState") == 0
             && function != reinterpret_cast<void*>(&HookedGetState)) {
    ObserveStreamlineFunctionOwner(function);
    g_real_get_state.store(reinterpret_cast<GetStateFn>(function), std::memory_order_release);
    function = reinterpret_cast<void*>(&HookedGetState);
    nr::Logf(nr::LogLevel::INFO, "wrapped slDLSSGGetState; Dynamic MFG probing is live");
  }
}

// Probes the provider's Dynamic-MFG support flag directly: many games call GetState once, before
// enabling FG, so the wrapper's in-transit probe alone never sees the flag. Bounded to a handful
// of attempts; called from the Present poll while Dynamic is wanted but unsupported-unseen.
void ProbeDynamicSupport(const sl::ViewportHandle& viewport) {
  if (g_active_probes.load(std::memory_order_relaxed) >= 8u) return;
  const auto real = g_real_get_state.load(std::memory_order_acquire);
  if (real == nullptr) return;
  sl::DLSSGState probe{};
  probe.structType = sl::DLSSGState::s_structType;
  probe.structVersion = sl::kStructVersion4;
  thread_local bool call_active = false;
  if (call_active) return;
  call_active = true;
  const sl::Result result = real(viewport, probe, nullptr);
  call_active = false;
  g_active_probes.fetch_add(1u, std::memory_order_relaxed);
  const bool flag_valid = probe.structVersion >= sl::kStructVersion4
                          && (probe.bIsDynamicMFGSupported == sl::Boolean::eTrue
                              || probe.bIsDynamicMFGSupported == sl::Boolean::eFalse);
  if (result == sl::Result::eOk && flag_valid) {
    const bool supported = probe.bIsDynamicMFGSupported == sl::Boolean::eTrue;
    g_dynamic_supported.store(supported, std::memory_order_release);
    g_dynamic_support_seen.store(true, std::memory_order_release);
    nr::Logf(nr::LogLevel::INFO, "sl-fg: active Dynamic support probe: {} (provider max generated {})",
             supported ? "supported" : "not supported", probe.numFramesToGenerateMax);
  } else {
    nr::Logf(nr::LogLevel::INFO, "sl-fg: active Dynamic support probe: result {}, state v{}, flag {}",
             static_cast<uint32_t>(result), probe.structVersion, static_cast<int>(probe.bIsDynamicMFGSupported));
  }
}

}  // namespace

void ObserveFeatureFunction(uint32_t feature, const char* name, void*& function) {
  const std::lock_guard guard(g_lifecycle_mutex);
  if (!g_shutting_down && name && function) WrapFeature(static_cast<sl::Feature>(feature), name, function);
}
void BindFeatureResolver(void* resolver) {
  const std::lock_guard guard(g_lifecycle_mutex);
  g_real_get_feature_function.store(resolver, std::memory_order_release);
}
bool SubmittingOptions() { return submitting_options; }

bool RequestAddedFrameGeneration(const sl::ViewportHandle& viewport, bool enabled, bool retain_resources) {
  const std::lock_guard guard(g_lifecycle_mutex);
  if (g_shutting_down) return false;
  // The panel's Off wins over an enabled request. Submit Off so the backend cannot keep
  // generating, but report the request as unfulfilled: SetOptionsAt forwards the backend's
  // eOk for the forced Off packet, which must not be read as "On accepted".
  if (enabled && g_panel_fg_off_wanted.load(std::memory_order_acquire)) {
    sl::DLSSGOptions off{};
    off.mode = sl::DLSSGMode::eOff;
    SetOptionsAt(viewport, off, FixedRetryClock::now(), false);
    return false;
  }
  if (!g_real_set_options.load(std::memory_order_acquire)) {
    void* function = nullptr;
    const auto resolve = reinterpret_cast<GetFeatureFunctionFn>(g_real_get_feature_function.load(std::memory_order_acquire));
    if (!resolve || resolve(sl::kFeatureDLSS_G, "slDLSSGSetOptions", function) != sl::Result::eOk || !function
        || !g_real_set_options.load(std::memory_order_acquire)) return false;
  }
  sl::DLSSGOptions options{};
  options.mode = enabled ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
  if (!enabled && retain_resources && !Draining()) options.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
  options.numFramesToGenerate = 1;
  return SetOptionsAt(viewport, options, FixedRetryClock::now(), false) == sl::Result::eOk;
}

void BeforeShutdown() {
  const std::lock_guard guard(g_lifecycle_mutex);
  g_game_fg_requested.store(false, std::memory_order_release);
  g_shutting_down = true;
  g_real_set_options.store(nullptr, std::memory_order_release);
  g_real_get_state.store(nullptr, std::memory_order_release);
  // Keep the pinned interposer's shared slGetFeatureFunction export and detour:
  // the next successful game query after reinitialization supplies fresh plugin addresses.
  g_replay_valid = false;
  g_replay_viewport = sl::ViewportHandle{};
  g_replay_options = sl::DLSSGOptions{};
  g_replay_pending.store(false, std::memory_order_release);
  g_drain.store(0u, std::memory_order_release);
  g_drain_started_ms.store(0u, std::memory_order_relaxed);
  g_drain_resets.store(0u, std::memory_order_relaxed);
  g_streamline_owner_seen.store(false, std::memory_order_release);
  g_dynamic_d3d12.store(false, std::memory_order_relaxed);
  g_dynamic_support_seen.store(false, std::memory_order_release);
  g_dynamic_supported.store(false, std::memory_order_relaxed);
  g_dynamic_applied.store(false, std::memory_order_relaxed);
  g_dynamic_declined.store(false, std::memory_order_relaxed);
  g_dynamic_fell_back.store(false, std::memory_order_relaxed);
  g_dynamic_set_failures.store(0u, std::memory_order_relaxed);
  g_dynamic_probe_failures.store(0u, std::memory_order_relaxed);
  g_active_probes.store(0u, std::memory_order_relaxed);
  g_state_logs.store(0u, std::memory_order_relaxed);
  g_force_failed_for.store(UINT32_MAX, std::memory_order_relaxed);
  g_fixed_refusals.clear();
  g_override_applied_logged.store(false, std::memory_order_relaxed);
  g_live_multiplier.store(1u, std::memory_order_relaxed);
  g_live_panel_multiplier.store(false, std::memory_order_relaxed);
  g_live_dynamic.store(false, std::memory_order_relaxed);
  g_panel_fg_off_active.store(false, std::memory_order_release);
  g_panel_fg_off_error.store(PanelFgOffError::NONE, std::memory_order_release);
  g_hud_fg_evaluates.store(0u, std::memory_order_relaxed);
  g_hud_presented_batch.store(0u, std::memory_order_relaxed);
}

void AfterShutdown() {
  const std::lock_guard guard(g_lifecycle_mutex);
  g_shutting_down = false;
}

void SetForceMultiplier(uint32_t multiplier) {
  const std::lock_guard guard(g_lifecycle_mutex);
  const uint32_t clamped = multiplier >= 2u && multiplier <= kMaxMultiplier ? multiplier : 0u;
  const uint32_t previous = g_force_multiplier.exchange(clamped, std::memory_order_relaxed);
  if (previous == clamped) return;  // the choice is already in force: re-selecting it is not a change
  g_fixed_refusals.clear();
  g_force_failed_for.store(UINT32_MAX, std::memory_order_relaxed);
  g_replay_pending.store(true, std::memory_order_release);  // the Present poll re-submits it live
}

void SetPanelFgOff(bool enabled) {
  if (g_panel_fg_off_wanted.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
  g_panel_fg_off_error.store(PanelFgOffError::NONE, std::memory_order_release);
  if (enabled) {
    g_hud_fg_evaluates.store(0u, std::memory_order_relaxed);
    g_hud_presented_batch.store(0u, std::memory_order_relaxed);
  }
  g_replay_pending.store(true, std::memory_order_release);
  nr::Logf(nr::LogLevel::INFO, "sl-fg: FG multiplier Off {}; {}", enabled ? "on" : "off",
           enabled ? "submitting real backend Off; the game must still provide HUD-less/opacity tags"
                   : "restoring the game's latest request");
}

bool PanelFgOffWanted() { return g_panel_fg_off_wanted.load(std::memory_order_acquire); }
bool PanelFgOffActive() { return g_panel_fg_off_active.load(std::memory_order_acquire); }
bool GameRequestsFrameGeneration() { return g_game_fg_requested.load(std::memory_order_acquire); }

void NoteFgEvaluate() {
  if (PanelFgOffWanted() || PanelFgOffActive()) g_hud_fg_evaluates.fetch_add(1u, std::memory_order_relaxed);
}

void SetDynamicMfg(bool enabled, uint32_t target_fps) {
  const uint32_t clamped_target = target_fps > 600u ? 0u : target_fps;
  const bool was = g_dynamic_enabled.exchange(enabled, std::memory_order_relaxed);
  const uint32_t previous_target = g_dynamic_target_fps.exchange(clamped_target, std::memory_order_relaxed);
  // A new target only matters while Dynamic MFG is on: with it off the replay would re-submit the
  // game's own request unchanged.
  if (was == enabled && (previous_target == clamped_target || !enabled)) return;
  g_replay_pending.store(true, std::memory_order_release);
  if (was != enabled) {
    // A toggle is a safe retry boundary: clear every declined/fallback latch.
    g_dynamic_applied.store(false, std::memory_order_relaxed);
    g_dynamic_fell_back.store(false, std::memory_order_relaxed);
    g_dynamic_declined.store(false, std::memory_order_release);
    g_dynamic_set_failures.store(0u, std::memory_order_relaxed);
    g_dynamic_probe_failures.store(0u, std::memory_order_relaxed);
  }
}

void SetXmxMode(bool xmx) {
  const bool was = g_xmx_blocked.exchange(xmx, std::memory_order_relaxed);
  if (was == xmx) return;
  g_replay_pending.store(true, std::memory_order_release);
  nr::Logf(nr::LogLevel::INFO, "sl-fg: XMX mode {}; NVIDIA's Dynamic MFG stands down", xmx ? "on" : "off");
}

void NotifyDynamicD3D12(bool d3d12) {
  g_dynamic_d3d12.store(d3d12, std::memory_order_relaxed);
}

// ---- The FG model preset's live switch, driven from the Present poll ----
// Called every present (cheap: two relaxed loads while nothing is wanted). It starts a drain when the
// panel's FG preset differs from what the provider last served, and ends it once the provider's cache
// was reset (the next create rebuilds the model) or the deadline passes.
void FgPresetTick() {
  const std::lock_guard guard(g_lifecycle_mutex);
  if (PanelFgOffWanted()) {
    g_drain.store(0u, std::memory_order_release);
    return;
  }
  const auto real = g_real_set_options.load(std::memory_order_acquire);
  if (real == nullptr) return;  // no Streamline: the FG preset lands at the next start, as before
  const uint64_t now = GetTickCount64();
  if (Draining()) {
    const bool reset = addon::FgPresetResets() != g_drain_resets.load(std::memory_order_relaxed);
    if (reset || (now - g_drain_started_ms.load(std::memory_order_relaxed)) >= kDrainTimeoutMs) {
      // Either the reset landed (the provider's next create reads the panel's preset) or it did not in
      // time: both end the same way, with the game's own frame generation back on.
      g_drain.store(0u, std::memory_order_release);
      ResumeGameRequest();
    }
    return;
  }
  // Only ask while a drain is possible at all: the pending query consumes the request, and a game that
  // never enabled frame generation has nothing to submit Off from.
  sl::ViewportHandle viewport{};
  sl::DLSSGOptions options{};
  if (!LastEnabledRequest(viewport, options)) return;
  if (!addon::FgPresetSwitchPending()) return;
  if (!SubmitDrainOff(real, viewport, options)) {
    // Off could not be submitted: the preset lands at the next start.
    ResumeGameRequest();
    return;
  }
  g_drain_started_ms.store(now, std::memory_order_relaxed);
  g_drain_resets.store(addon::FgPresetResets(), std::memory_order_relaxed);
  g_drain.store(1u, std::memory_order_release);
  nr::Logf(nr::LogLevel::INFO,
           "the FG preset switch turned frame generation off for one drain; it resumes as soon as the provider has released its cached model");
}

LiveState ReadLiveState() {
  const auto off_error = g_panel_fg_off_error.load(std::memory_order_acquire);
  return {
      .multiplier = g_live_multiplier.load(std::memory_order_relaxed),
      .panel_multiplier = g_live_panel_multiplier.load(std::memory_order_relaxed),
      .dynamic = g_live_dynamic.load(std::memory_order_relaxed),
      .streamline = (g_real_set_options.load(std::memory_order_acquire) != nullptr),
      .switching = Draining(),
      .panel_fg_off_wanted = PanelFgOffWanted(),
      .panel_fg_off_active = PanelFgOffActive(),
      .panel_fg_off_refused = off_error == PanelFgOffError::REFUSED,
      .panel_fg_off_unsupported = off_error == PanelFgOffError::UNSUPPORTED,
      .fg_evaluates = g_hud_fg_evaluates.load(std::memory_order_relaxed),
      .presented_batch = g_hud_presented_batch.load(std::memory_order_relaxed),
      .dynamic_wanted = g_dynamic_enabled.load(std::memory_order_relaxed),
      .dynamic_ready = DynamicReady(true),
      .dynamic_supported = g_dynamic_supported.load(std::memory_order_relaxed),
      .dynamic_support_known = g_dynamic_support_seen.load(std::memory_order_acquire),
      .dynamic_declined = g_dynamic_declined.load(std::memory_order_relaxed),
      .d3d12 = g_dynamic_d3d12.load(std::memory_order_relaxed),
  };
}

void EnsureSlFgHooks() { streamline::EnsureFeatureHooks(); }

// Re-submits the latest cached game request through the full wrapper logic so a panel change lands
// without the game's own next call. Called from the add-on's Present poll (the game's present
// thread). A refusal inside the wrapper fails safe exactly as a game-side call would.
void RefreshFromPanel() {
  const std::lock_guard guard(g_lifecycle_mutex);
  if (!g_replay_pending.exchange(false, std::memory_order_acq_rel)) return;
  if (!g_replay_valid) return;  // no replayable request: the change applies at the game's next call
  const auto viewport = g_replay_viewport;
  const auto options = g_replay_options;
  const bool dynamic = g_dynamic_enabled.load(std::memory_order_relaxed);
  // Replaying also on the way back to Game: the wrapper forwards the game's own cached request
  // unchanged, which is what restores its multiplier after a forced value stood in.
  if (dynamic && !PanelFgOffWanted() && !g_dynamic_support_seen.load(std::memory_order_acquire)) {
    ProbeDynamicSupport(viewport);  // the game's own GetState may predate FG being enabled
  }
  const sl::Result result = SetOptionsAt(viewport, options, FixedRetryClock::now(), false);
  LogSlResult(PanelFgOffWanted() ? "FG multiplier Off: live replay" : "live game-request replay", result);
}

}  // namespace nexus::addon::slfg
