#include "testing/check.hpp"
// Compile the real wrapper in this translation unit so the backend can be replaced without
// installing detours into a process. The static library then supplies only its other objects.
#include "addon/sl_fg_hooks.cpp"
#include <dxgi.h>
#include "addon/fg_preset.cpp"

#include <iostream>
#include <stdexcept>
#include <vector>

#include "addon/streamline_present.hpp"
#include "ipc/settings_text.hpp"
#include "ui/settings_schema.hpp"
#include "ui/status_text.hpp"

namespace nexus::addon::slfg {
namespace {
std::vector<sl::DLSSGOptions> submitted;
sl::Result backend_result = sl::Result::eOk;
uint32_t presented = 1u;
uint32_t backend_max_generated = 5u;
bool reject_extended_state = false;
sl::Boolean backend_dynamic_supported = sl::Boolean::eTrue;
std::vector<size_t> state_query_versions;
sl::BaseStructure* submitted_viewport_next = nullptr;
const sl::DLSSGOptions* submitted_options_address = nullptr;
uint32_t replacement_calls = 0u;
uint32_t resolver_calls = 0u;
bool runtime_initialized = false;
sl::Result fixed_override_result = sl::Result::eErrorInvalidState;
sl::Result fixed_game_result = sl::Result::eOk;
int fixed_failures_remaining = -1;
uint32_t fixed_game_count = 1u;
sl::Result dynamic_result = sl::Result::eOk;
uint32_t dynamic_calls = 0u;
bool native_preset_found = true;
uint32_t native_cached_preset = NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A;
NvAPI_Status native_driver_result = NVAPI_OK;

bool __cdecl NativePresetReader(uint32_t, uint32_t* value) {
  if (native_preset_found && value) *value = native_cached_preset;
  return native_preset_found;
}

NvAPI_Status __cdecl NativeDrsReader(NvDRSSessionHandle, NvDRSProfileHandle, NvU32 id, addon::DrsSetting* setting) {
  setting->settingId = id;
  setting->settingType = NVDRS_DWORD_TYPE;
  setting->u32CurrentValue = NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A;
  return native_driver_result;
}

NvAPI_Status __cdecl PublicDrsReader(NvDRSSessionHandle session, NvDRSProfileHandle profile, NvU32 id, addon::DrsSetting* setting) {
  return addon::InternalGetSettingDetour(session, profile, id, setting);
}

using nexus::testing::Check;

sl::Result Backend(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  submitted_viewport_next = viewport.next;
  submitted_options_address = &options;
  submitted.push_back(options);
  return backend_result;
}
sl::Result FixedBackend(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  Backend(viewport, options);
  if (options.mode == sl::DLSSGMode::eOff || options.numFramesToGenerate == fixed_game_count) return fixed_game_result;
  if (fixed_failures_remaining == 0) return sl::Result::eOk;
  if (fixed_failures_remaining > 0) --fixed_failures_remaining;
  return fixed_override_result;
}
sl::Result DynamicBackend(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  Backend(viewport, options);
  if (options.mode != sl::DLSSGMode::eDynamic) return backend_result;
  ++dynamic_calls;
  return dynamic_result;
}
sl::Result BackendState(const sl::ViewportHandle&, sl::DLSSGState& state, const sl::DLSSGOptions*) {
  state_query_versions.push_back(state.structVersion);
  if (reject_extended_state && state.structVersion >= sl::kStructVersion4) return sl::Result::eErrorUnsupportedInterface;
  state.numFramesActuallyPresented = presented;
  if (state.structVersion >= sl::kStructVersion2) state.numFramesToGenerateMax = backend_max_generated;
  if (state.structVersion >= sl::kStructVersion4) state.bIsDynamicMFGSupported = backend_dynamic_supported;
  return sl::Result::eOk;
}

sl::Result ReplacementBackend(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  ++replacement_calls;
  return Backend(viewport, options);
}

sl::Result FeatureResolver(sl::Feature, const char* name, void*& function) {
  ++resolver_calls;
  function = nullptr;
  if (!runtime_initialized) return sl::Result::eErrorNotInitialized;
  if (strcmp(name, "slDLSSGSetOptions") == 0) function = reinterpret_cast<void*>(&ReplacementBackend);
  else if (strcmp(name, "slDLSSGGetState") == 0) function = reinterpret_cast<void*>(&BackendState);
  ObserveFeatureFunction(sl::kFeatureDLSS_G, name, function);
  return function ? sl::Result::eOk : sl::Result::eErrorFeatureMissing;
}

sl::DLSSGOptions RetainedGameOptions() {
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  game.numFramesToGenerate = 2u;
  game.flags = sl::DLSSGFlags::eRetainResourcesWhenOff | sl::DLSSGFlags::eDynamicResolutionEnabled;
  return game;
}

void Wrappers() {
  Check(!GameRequestsFrameGeneration(), "correction allowed before any original game request");
  g_real_set_options.store(&Backend);
  g_real_get_state.store(&BackendState);
  const sl::ViewportHandle viewport{};
  auto game = RetainedGameOptions();
  game.hudLessBufferFormat = 10u;
  game.uiBufferFormat = 28u;
  game.colorWidth = 2560u;
  game.colorHeight = 1440u;

  SetPanelFgOff(true);
  for (size_t version = 1u; version <= 5u; ++version) {
    game.structVersion = version;
    Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "supported Off request failed");
    const auto& sent = submitted.back();
    Check(sent.mode == sl::DLSSGMode::eOff && sent.numFramesToGenerate == 2u, "Off was emulated with a zero generation count");
    Check(!(sent.flags & sl::DLSSGFlags::eRetainResourcesWhenOff), "Off retained FG resources");
    Check(sent.flags & sl::DLSSGFlags::eDynamicResolutionEnabled, "unrelated flags changed");
    Check(sent.hudLessBufferFormat == 10u && sent.uiBufferFormat == 28u && sent.colorWidth == 2560u, "game input metadata was lost");
    Check(game.mode == sl::DLSSGMode::eOn && game.numFramesToGenerate == 2u
          && (game.flags & sl::DLSSGFlags::eRetainResourcesWhenOff), "game-owned options were changed");
  }
  Check(ReadLiveState().panel_fg_off_active && ReadLiveState().multiplier == 1u, "accepted Off was not reflected in the live state");
  Check(streamline::EffectiveMode(streamline::FgMode::ON, PanelFgOffActive()) == streamline::FgMode::OFF,
        "effective mode still reports FG running");
  std::cout << "PASS supported ABI versions, real backend Off and original request preservation\n";

  SetForceMultiplier(4u);
  SetDynamicMfg(true, 144u);
  g_dynamic_d3d12.store(true);
  g_streamline_owner_seen.store(true);
  g_dynamic_support_seen.store(true);
  g_dynamic_supported.store(true);
  g_drain.store(1u);
  for (unsigned i = 0u; i < 4u; ++i) {
    Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "repeated game request was refused");
    Check(submitted.back().mode == sl::DLSSGMode::eOff, "a repeated game request enabled generation");
  }
  Check(!Draining() && !DynamicReady(true) && !ReadLiveState().dynamic, "preset drain or Dynamic MFG overrode HUD-only mode");
  const size_t before_tick = submitted.size();
  FgPresetTick();
  Check(submitted.size() == before_tick, "preset tick restarted frame generation");
  SetForceMultiplier(0u);
  SetDynamicMfg(false, 0u);
  SetPanelFgOff(false);
  RefreshFromPanel();
  Check(submitted.back().mode == sl::DLSSGMode::eOn && submitted.back().numFramesToGenerate == 2u
        && !PanelFgOffActive(), "disabling did not restore the game's request");
  SetPanelFgOff(true);
  RefreshFromPanel();
  Check(submitted.back().mode == sl::DLSSGMode::eOff && PanelFgOffActive(), "live enable waited for a new game call");
  game.mode = sl::DLSSGMode::eOff;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "game Off was refused");
  SetPanelFgOff(false);
  RefreshFromPanel();
  Check(submitted.back().mode == sl::DLSSGMode::eOff && ReadLiveState().multiplier == 1u, "a stale enabled request revived game FG");
  std::cout << "PASS priority, repeated submissions, live restore and game-side Off\n";

  game.mode = sl::DLSSGMode::eOn;
  SetPanelFgOff(true);
  backend_result = sl::Result::eErrorInvalidState;
  const size_t before_refusal = submitted.size();
  Check(HookedSetOptions(viewport, game) == backend_result, "backend refusal was hidden");
  Check(submitted.size() == before_refusal + 1u && submitted.back().mode == sl::DLSSGMode::eOff, "refusal fell back to enabled generation");
  Check(ReadLiveState().panel_fg_off_refused && !PanelFgOffActive(), "refused Off was reported as active");
  backend_result = sl::Result::eOk;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && PanelFgOffActive(), "a game-side retry did not recover");
  SetPanelFgOff(false);
  backend_result = sl::Result::eErrorInvalidState;
  RefreshFromPanel();
  Check(PanelFgOffActive() && ReadLiveState().panel_fg_off_refused, "failed restore forgot that the backend is still Off");
  backend_result = sl::Result::eOk;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && !PanelFgOffActive(), "game-side restore retry did not recover");

  SetPanelFgOff(true);
  game.structVersion = 99u;
  const size_t before_unknown = submitted.size();
  Check(HookedSetOptions(viewport, game) == sl::Result::eErrorUnsupportedInterface, "unknown ABI was guessed");
  Check(submitted.size() == before_unknown && ReadLiveState().panel_fg_off_unsupported, "unknown ABI reached the backend");
  SetPanelFgOff(false);
  RefreshFromPanel();
  Check(submitted.size() == before_unknown, "unknown request replayed older cached options");
  game.structVersion = 5u;
  sl::DLSSGOptions extension{};
  game.next = &extension;
  SetPanelFgOff(true);
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && submitted.back().next == &extension,
        "immediate request lost its extension chain");
  const size_t before_extension_replay = submitted.size();
  SetPanelFgOff(false);
  RefreshFromPanel();
  Check(submitted.size() == before_extension_replay, "cached a caller-owned extension chain");
  game.next = nullptr;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && !PanelFgOffActive(), "extension-chain game could not restore through its next call");
  std::cout << "PASS rejection, restore failure, safe retry and unknown ABI\n";

  game.structVersion = 5u;
  SetPanelFgOff(true);
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "Off setup failed");
  NoteFgEvaluate();
  NoteFgEvaluate();
  presented = 2u;  // Never falsify this even if a transition still presents a generated frame.
  sl::DLSSGState state{};
  Check(HookedGetState(viewport, state, &game) == sl::Result::eOk, "GetState failed");
  Check(state.numFramesActuallyPresented == 2u && ReadLiveState().presented_batch == 2u
        && ReadLiveState().fg_evaluates == 2u, "diagnostics hid real evaluate/presentation counts");
  SetPanelFgOff(false);
  RefreshFromPanel();
  NoteFgEvaluate();
  Check(ReadLiveState().fg_evaluates == 2u, "disabled mode kept collecting evaluate counts");
  std::cout << "PASS observed evaluate counts and unmodified real presentation answers\n";
}

void GameRequestGate() {
  g_real_set_options.store(&Backend);
  SetForceMultiplier(0u);
  SetDynamicMfg(false, 0u);
  SetPanelFgOff(true);
  backend_result = sl::Result::eOk;
  const sl::ViewportHandle viewport{27u};
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk
        && GameRequestsFrameGeneration() && submitted.back().mode == sl::DLSSGMode::eOff,
        "forced backend Off was attributed to the game");
  SetForceMultiplier(3u);
  RefreshFromPanel();
  Check(GameRequestsFrameGeneration() && submitted.back().mode == sl::DLSSGMode::eOff,
        "panel replay changed the original enabled game request");
  game.mode = sl::DLSSGMode::eOff;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk
        && !GameRequestsFrameGeneration() && PanelFgOffActive(),
        "menu-like game Off was not observed before overrides");
  game.mode = sl::DLSSGMode::eOn;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && GameRequestsFrameGeneration(),
        "game On after menu-like Off was not observed");
  for (const auto mode : {sl::DLSSGMode::eAuto, sl::DLSSGMode::eDynamic, sl::DLSSGMode::eOn}) {
    game.mode = mode;
    Check(HookedSetOptions(viewport, game) == sl::Result::eOk && GameRequestsFrameGeneration()
          && submitted.back().mode == sl::DLSSGMode::eOff,
          "enabled original mode did not permit inputs-only correction with backend Off");
  }
  backend_result = sl::Result::eErrorInvalidState;
  Check(HookedSetOptions(viewport, game) == backend_result, "inputs-only mode hid the real backend refusal");
  game.mode = sl::DLSSGMode::eOff;
  Check(HookedSetOptions(viewport, game) == backend_result && !GameRequestsFrameGeneration(),
        "game Off did not stop inputs-only correction when the backend refused");
  SetForceMultiplier(4u);
  RefreshFromPanel();
  Check(!GameRequestsFrameGeneration(), "panel replay revived correction after game Off");
  game.mode = sl::DLSSGMode::eOn;
  Check(HookedSetOptions(viewport, game) == backend_result && GameRequestsFrameGeneration(),
        "raw game On was confused with the backend result");
  const size_t before_unknown = submitted.size();
  game.structVersion = 99u;
  Check(HookedSetOptions(viewport, game) == sl::Result::eErrorUnsupportedInterface
        && !GameRequestsFrameGeneration() && submitted.size() == before_unknown,
        "unsupported ABI permitted correction or reached the backend");
  backend_result = sl::Result::eOk;
  game.structVersion = 5u;
  SetPanelFgOff(false);
  SetForceMultiplier(0u);
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "game request test restore failed");
  RefreshFromPanel();
  std::cout << "PASS original game FG gate: Off/On recovery, Auto/Dynamic, replays, refusal and ABI\n";
}

void FixedMultiplierRetry() {
  using namespace std::chrono_literals;
  g_real_set_options.store(&FixedBackend);
  SetPanelFgOff(false);
  SetDynamicMfg(false, 0u);
  SetForceMultiplier(4u);
  g_drain.store(0u);
  g_fixed_refusals.clear();
  const sl::ViewportHandle viewport{7u};
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  game.numFramesToGenerate = fixed_game_count;
  const auto now = FixedRetryClock::time_point{};
  const auto expect = [&](const sl::ViewportHandle& view, FixedRetryClock::time_point time, size_t calls, sl::Result result) {
    const auto before = submitted.size();
    Check(SetOptionsAt(view, game, time) == result && submitted.size() == before + calls,
          "fixed multiplier submitted an unexpected retry count or hid the game result");
  };
  expect(viewport, now, 3u, sl::Result::eOk);  // Transient: one immediate retry, then the original packet.
  Check(submitted.back().numFramesToGenerate == fixed_game_count && submitted_options_address == &game
        && ReadLiveState().multiplier == 2u && !ReadLiveState().panel_multiplier,
        "fixed rejection did not restore the original game packet and accepted live state");
  fixed_game_result = sl::Result::eErrorNGXFailed;
  expect(viewport, now + 100ms, 1u, fixed_game_result);
  fixed_game_result = sl::Result::eOk;
  expect(viewport, now + 999ms, 1u, sl::Result::eOk);
  expect(viewport, now + 1s, 3u, sl::Result::eOk);
  game.colorWidth = 1920u;
  expect(viewport, now + 1100ms, 3u, sl::Result::eOk);
  expect(sl::ViewportHandle{8u}, now + 1200ms, 3u, sl::Result::eOk);
  expect(viewport, now + 1200ms, 1u, sl::Result::eOk);
  SetForceMultiplier(5u);
  expect(viewport, now + 1300ms, 3u, sl::Result::eOk);
  SetForceMultiplier(4u);
  expect(viewport, now + 1400ms, 3u, sl::Result::eOk);
  game.mode = sl::DLSSGMode::eOff;
  expect(viewport, now + 1500ms, 1u, sl::Result::eOk);
  game.mode = sl::DLSSGMode::eOn;
  expect(viewport, now + 1501ms, 3u, sl::Result::eOk);

  fixed_override_result = sl::Result::eErrorUnsupportedInterface;
  ++game.colorWidth;
  expect(viewport, now + 1600ms, 2u, sl::Result::eOk);  // Permanent error: no immediate retry.
  expect(viewport, now + 1601ms, 1u, sl::Result::eOk);
  sl::DLSSGOptions extension{};
  game.next = &extension;
  expect(viewport, now + 1700ms, 2u, sl::Result::eOk);
  expect(viewport, now + 1701ms, 2u, sl::Result::eOk);
  game.next = nullptr;
  sl::ViewportHandle chained = viewport;
  chained.next = &extension;
  expect(chained, now + 1800ms, 2u, sl::Result::eOk);
  expect(chained, now + 1801ms, 2u, sl::Result::eOk);

  fixed_override_result = sl::Result::eErrorInvalidState;
  fixed_failures_remaining = 1;
  expect(viewport, now + 1900ms, 2u, sl::Result::eOk);
  Check(ReadLiveState().multiplier == 4u && ReadLiveState().panel_multiplier && g_fixed_refusals.empty(),
        "successful immediate retry left a refusal cache or failed to publish the accepted multiplier");
  expect(viewport, now + 1901ms, 1u, sl::Result::eOk);
  fixed_failures_remaining = -1;
  expect(viewport, now + 2000ms, 3u, sl::Result::eOk);
  BeforeShutdown();
  Check(g_fixed_refusals.empty(), "shutdown kept fixed-multiplier refusal state");
  AfterShutdown();
  g_real_set_options.store(&FixedBackend);
  expect(viewport, now + 2001ms, 3u, sl::Result::eOk);
  SetForceMultiplier(0u);
  g_real_set_options.store(&Backend);
  std::cout << "PASS fixed multiplier backoff, real fallback results, changed packets/viewports/choices, Off/On, chains and shutdown\n";
}

void ReplayAndDrain() {
  sl::ViewportHandle viewport{7u};
  auto game = RetainedGameOptions();
  sl::DLSSGOptions extension{};

  // A borrowed viewport chain must invalidate an older, otherwise replayable request too.
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && g_replay_valid, "replay setup failed");
  viewport.next = &extension;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && submitted_viewport_next == &extension,
        "immediate viewport extension was lost");
  const size_t before_replay = submitted.size();
  SetForceMultiplier(4u);
  RefreshFromPanel();
  FgPresetTick();
  Check(submitted.size() == before_replay && !g_replay_valid && g_replay_viewport.next == nullptr
        && g_replay_options.next == nullptr, "borrowed viewport extension survived in replay storage");
  viewport.next = nullptr;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && submitted.back().numFramesToGenerate == 3u,
        "next real game call did not apply the pending panel choice");
  SetForceMultiplier(0u);
  RefreshFromPanel();

  g_drain.store(1u);
  for (unsigned i = 0u; i < 3u; ++i) {
    game.colorWidth = 1920u + i;
    const size_t before = submitted.size();
    Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "drain Off failed");
    Check(submitted.size() == before + 1u && submitted.back().mode == sl::DLSSGMode::eOff
          && !(submitted.back().flags & sl::DLSSGFlags::eRetainResourcesWhenOff)
          && (submitted.back().flags & sl::DLSSGFlags::eDynamicResolutionEnabled)
          && submitted.back().colorWidth == game.colorWidth, "drain success did not submit real Off");
    Check(game.mode == sl::DLSSGMode::eOn && (game.flags & sl::DLSSGFlags::eRetainResourcesWhenOff),
          "drain modified caller options");
  }
  Check(ReadLiveState().multiplier == 1u && Draining(), "accepted drain Off was not recorded");
  backend_result = sl::Result::eErrorInvalidState;
  const size_t before_refusal = submitted.size();
  Check(HookedSetOptions(viewport, game) == backend_result && submitted.size() == before_refusal + 1u,
        "drain fabricated success or skipped a refused backend call");
  backend_result = sl::Result::eOk;
  game.structVersion = 99u;
  const size_t before_unknown = submitted.size();
  Check(HookedSetOptions(viewport, game) == sl::Result::eErrorUnsupportedInterface
        && submitted.size() == before_unknown, "drain guessed an unknown ABI or manufactured success");
  game.structVersion = 5u;
  game.colorWidth = 2560u;
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "drain retry failed");
  // Exercise the real tick completion path: timeout must restore the newest game request.
  g_drain_started_ms.store(GetTickCount64() - kDrainTimeoutMs);
  g_drain_resets.store(addon::FgPresetResets());
  const bool game_requested = GameRequestsFrameGeneration();
  FgPresetTick();
  Check(!Draining() && submitted.back().mode == sl::DLSSGMode::eOn && submitted.back().colorWidth == 2560u,
        "drain did not restore the latest game request");
  Check(GameRequestsFrameGeneration() == game_requested, "preset restore changed the original game request");
  std::cout << "PASS viewport extension lifetime, real drain submissions, refusal and live resume\n";
}

void ShutdownAndReinitialize() {
  SetForceMultiplier(4u);
  SetDynamicMfg(true, 144u);
  SetPanelFgOff(true);
  g_active_probes.store(8u);
  g_dynamic_probe_failures.store(8u);
  g_dynamic_declined.store(true);
  g_dynamic_fell_back.store(true);
  g_dynamic_set_failures.store(8u);
  g_force_failed_for.store(3u);
  g_drain.store(1u);
  g_drain_started_ms.store(123u);
  g_drain_resets.store(42u);
  g_real_get_feature_function.store(reinterpret_cast<void*>(&FeatureResolver));
  BeforeShutdown();
  Check(!GameRequestsFrameGeneration(), "shutdown retained an enabled game request");
  Check(g_real_set_options.load() == nullptr && g_real_get_state.load() == nullptr,
        "shutdown retained plugin function addresses");
  Check(!g_replay_valid && !g_replay_pending.load()
        && static_cast<uint32_t>(g_replay_viewport) == static_cast<uint32_t>(sl::ViewportHandle{})
        && g_replay_options.mode == sl::DLSSGMode::eOff, "shutdown retained replay data");
  Check(!Draining() && g_drain_started_ms.load() == 0u && g_drain_resets.load() == 0u,
        "shutdown retained a preset drain");
  const auto live = ReadLiveState();
  Check(!live.streamline && live.multiplier == 1u && !live.panel_multiplier && !live.dynamic && !live.panel_fg_off_active
        && !live.dynamic_support_known && !live.dynamic_supported && !live.dynamic_declined && !live.d3d12
        && live.fg_evaluates == 0u && live.presented_batch == 0u, "shutdown retained live state or capabilities");
  Check(!g_streamline_owner_seen.load() && !g_dynamic_applied.load()
        && !g_dynamic_fell_back.load() && g_dynamic_set_failures.load() == 0u && g_dynamic_probe_failures.load() == 0u
        && g_active_probes.load() == 0u && g_force_failed_for.load() == UINT32_MAX, "shutdown retained retry latches");
  Check(g_force_multiplier.load() == 4u && g_dynamic_enabled.load() && g_dynamic_target_fps.load() == 144u
        && PanelFgOffWanted(), "shutdown erased panel choices");
  const sl::ViewportHandle viewport{9u};
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  sl::DLSSGState state{};
  const size_t before = submitted.size();
  Check(HookedSetOptions(viewport, game) == sl::Result::eErrorNotInitialized
        && HookedGetState(viewport, state, nullptr) == sl::Result::eErrorNotInitialized,
        "stale wrappers called a plugin after shutdown invalidation");
  void* function = reinterpret_cast<void*>(&Backend);
  const uint32_t before_resolve = resolver_calls;
  Check(!RequestAddedFrameGeneration(viewport, true) && resolver_calls == before_resolve,
        "shutdown allowed a plugin pointer to be reacquired");
  RefreshFromPanel();
  FgPresetTick();
  Check(submitted.size() == before, "shutdown replayed into an old plugin");
  Check(!GameRequestsFrameGeneration(), "stale wrappers revived correction after shutdown");
  AfterShutdown();
  Check(FeatureResolver(sl::kFeatureDLSS_G, "slDLSSGSetOptions", function) == sl::Result::eErrorNotInitialized && !function,
        "uninitialized runtime query fabricated a plugin address");
  runtime_initialized = true;
  Check(FeatureResolver(sl::kFeatureDLSS_G, "slDLSSGSetOptions", function) == sl::Result::eOk
        && function == reinterpret_cast<void*>(&HookedSetOptions) && g_real_set_options.load() == &ReplacementBackend,
        "reinitialization did not acquire the replacement plugin");
  Check(FeatureResolver(sl::kFeatureDLSS_G, "slDLSSGGetState", function) == sl::Result::eOk
        && function == reinterpret_cast<void*>(&HookedGetState), "reinitialization did not reacquire GetState");
  g_replay_pending.store(true);
  RefreshFromPanel();
  Check(submitted.size() == before, "new plugin inherited the old instance's replay");
  Check(!GameRequestsFrameGeneration(), "new plugin inherited an enabled game request");
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && replacement_calls == 1u
        && submitted.back().mode == sl::DLSSGMode::eOff, "replacement plugin did not receive the preserved panel choice");
  SetPanelFgOff(false);
  SetDynamicMfg(false, 0u);
  SetForceMultiplier(0u);
  RefreshFromPanel();
  Check(replacement_calls == 2u && submitted.back().mode == sl::DLSSGMode::eOn,
        "live replay failed after reinitialization");
  std::cout << "PASS shutdown invalidation, blocked stale calls, fresh plugin acquisition and live replay\n";
}

void ReportDynamicSupport() {
  NotifyDynamicD3D12(true);
  g_streamline_owner_seen.store(true);
  g_dynamic_support_seen.store(true);
  g_dynamic_supported.store(true);
}

void SetupDynamicMfgSupported() {
  SetDynamicMfg(true, 144u);
  ReportDynamicSupport();
}

void UnknownModes() {
  g_real_set_options.store(&Backend);
  const sl::ViewportHandle viewport{7u};
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  game.numFramesToGenerate = 2u;
  SetForceMultiplier(4u);
  SetupDynamicMfgSupported();
  for (const auto mode : {sl::DLSSGMode::eCount, static_cast<sl::DLSSGMode>(99u), static_cast<sl::DLSSGMode>(UINT32_MAX)}) {
    for (const unsigned policy : {0u, 1u, 2u}) {
      for (const auto result : {sl::Result::eOk, sl::Result::eErrorInvalidState}) {
        backend_result = sl::Result::eOk;
        SetPanelFgOff(false);
        g_drain.store(0u);
        Check(HookedSetOptions(viewport, game) == sl::Result::eOk && g_replay_valid, "known mode did not seed replay");
        if (policy == 1u) SetPanelFgOff(true);
        if (policy == 2u) g_drain.store(1u);
        sl::DLSSGOptions unknown = game;
        unknown.mode = mode;
        backend_result = result;
        const size_t before = submitted.size();
        Check(HookedSetOptions(viewport, unknown) == result && submitted.size() == before + 1u
              && submitted_options_address == &unknown && submitted.back().mode == mode
              && submitted.back().numFramesToGenerate == game.numFramesToGenerate,
              "unknown mode was copied, rewritten, retried or its backend result was replaced");
        Check(!g_replay_valid && !Draining(), "unknown mode retained an older replay or preset drain");
        SetPanelFgOff(false);
        SetForceMultiplier(5u);
        RefreshFromPanel();
        ResumeGameRequest();
        Check(submitted.size() == before + 1u, "unknown mode replayed an older enabled request");
      }
    }
  }
  backend_result = sl::Result::eOk;
  SetForceMultiplier(0u);
  SetDynamicMfg(false, 0u);
  std::cout << "PASS unknown FG modes: unchanged backend calls/results, no overrides, retries, drain or stale replay\n";
}

void DynamicFallback() {
  const sl::ViewportHandle viewport{9u};
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  game.numFramesToGenerate = 2u;
  g_real_set_options.store(&DynamicBackend);
  SetForceMultiplier(0u);
  SetPanelFgOff(false);
  ReportDynamicSupport();
  for (const auto failure : {sl::Result::eErrorUnsupportedInterface, sl::Result::eErrorInvalidState}) {
    SetDynamicMfg(false, 0u);
    SetDynamicMfg(true, 144u);
    dynamic_result = sl::Result::eOk;
    backend_result = sl::Result::eOk;
    Check(HookedSetOptions(viewport, game) == sl::Result::eOk && ReadLiveState().dynamic,
          "initial Dynamic MFG acceptance was not recorded");
    dynamic_result = failure;
    const uint32_t before = dynamic_calls;
    const uint32_t allowed = IsTransientDynamicFailure(failure) ? 4u : 1u;
    for (uint32_t i = 0u; i < 10u; ++i) {
      const size_t submissions = submitted.size();
      Check(HookedSetOptions(viewport, game) == sl::Result::eOk,
            "successful fixed fallback did not return its backend result");
      const auto live = ReadLiveState();
      Check(!live.dynamic && !live.panel_multiplier && live.multiplier == 3u && !g_dynamic_applied.load()
            && submitted.back().mode == sl::DLSSGMode::eOn && game.mode == sl::DLSSGMode::eOn,
            "fixed fallback retained Dynamic state or changed the game request");
      Check(submitted.size() == submissions + (i < allowed ? 2u : 1u),
            "Dynamic fallback submitted an unexpected retry or skipped the game request");
    }
    Check(dynamic_calls == before + allowed && g_dynamic_declined.load()
          && g_dynamic_set_failures.load() == allowed, "successful fallback bypassed the Dynamic failure limit");
    // Game Off/On remains a retry boundary; failed fixed submissions must not manufacture success.
    game.mode = sl::DLSSGMode::eOff;
    Check(HookedSetOptions(viewport, game) == sl::Result::eOk, "game Off failed after Dynamic rejection");
    game.mode = sl::DLSSGMode::eOn;
    dynamic_result = sl::Result::eOk;
    Check(HookedSetOptions(viewport, game) == sl::Result::eOk && ReadLiveState().dynamic
          && g_dynamic_set_failures.load() == 0u, "game Off/On did not recover Dynamic MFG");
    dynamic_result = failure;
    backend_result = sl::Result::eErrorNGXFailed;
    Check(HookedSetOptions(viewport, game) == backend_result && ReadLiveState().dynamic,
          "a refused fallback replaced the real error or overwrote the last accepted state");
  }
  backend_result = sl::Result::eOk;
  SetDynamicMfg(false, 0u);
  g_real_set_options.store(&Backend);
  std::cout << "PASS Dynamic rejection: accepted fixed state, bounded retries, actual errors and Off/On recovery\n";
}

void XmxPriority() {
  const sl::ViewportHandle viewport{19u};
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  game.numFramesToGenerate = 1u;
  g_real_set_options.store(&DynamicBackend);
  backend_result = dynamic_result = sl::Result::eOk;
  SetPanelFgOff(false);
  SetXmxMode(false);
  SetForceMultiplier(4u);
  SetDynamicMfg(false, 0u);
  SetupDynamicMfgSupported();
  Check(HookedSetOptions(viewport, game) == sl::Result::eOk && ReadLiveState().dynamic, "Dynamic setup failed");
  const auto before = dynamic_calls;
  SetXmxMode(true);
  RefreshFromPanel();
  Check(dynamic_calls == before && !ReadLiveState().dynamic && ReadLiveState().multiplier == 4u
        && submitted.back().numFramesToGenerate == 3u && submitted.back().mode == sl::DLSSGMode::eOn,
        "XMX did not suspend Dynamic MFG and retain the requested fixed multiplier");
  SetPanelFgOff(true);
  RefreshFromPanel();
  Check(PanelFgOffActive() && submitted.back().mode == sl::DLSSGMode::eOff && dynamic_calls == before,
        "FG Off lost priority over XMX and Dynamic MFG");
  SetPanelFgOff(false);
  RefreshFromPanel();
  Check(!PanelFgOffActive() && ReadLiveState().multiplier == 4u && !ReadLiveState().dynamic,
        "leaving FG Off did not restore XMX's fixed multiplier");
  SetXmxMode(false);
  RefreshFromPanel();
  Check(ReadLiveState().dynamic && dynamic_calls == before + 1u
        && game.mode == sl::DLSSGMode::eOn && game.numFramesToGenerate == 1u,
        "leaving XMX did not restore Dynamic MFG or modified the game request");
  SetDynamicMfg(false, 0u);
  SetForceMultiplier(0u);
  RefreshFromPanel();
  std::cout << "PASS XMX/Dynamic/FG Off priority and live restoration of the original game request\n";
}

void FgPresetRestore() {
  // Only test-owned memory is exposed to the real private adapter. Match the layout and module
  // ownership that NotifyFgQuiescent validates, without loading or modifying a game provider.
  struct Configuration {
    const void* vtable;
    uint32_t strong;
    uint32_t weak;
    uint64_t object;
  };
  const auto free = [](Configuration* value) { if (value) VirtualFree(value, 0u, MEM_RELEASE); };
  std::unique_ptr<Configuration, decltype(free)> configuration(
      static_cast<Configuration*>(VirtualAlloc(nullptr, sizeof(Configuration), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), free);
  Check(configuration != nullptr, "could not allocate test configuration");
  static const uintptr_t vtable[] = {1u};
  *configuration = {vtable, 1u, 1u, 0u};
  void* slot[2]{&configuration->object, configuration.get()};
  addon::g_config_slot.store(slot);
  addon::g_hooked_modules[0].store(GetModuleHandleW(nullptr));
  addon::g_reader_original.store(reinterpret_cast<void*>(&NativePresetReader));
  addon::g_reader_target.store(reinterpret_cast<void*>(&NativePresetReader));
  addon::g_internal_original.store(&NativeDrsReader);
  addon::g_public_original.store(&PublicDrsReader);
  addon::g_last_served.store(NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_OFF);
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
  Check(!FgPresetSwitchPending(), "initial Game choice requested an unnecessary drain");
  g_real_set_options.store(&Backend);
  sl::DLSSGOptions game{};
  game.mode = sl::DLSSGMode::eOn;
  game.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
  Check(HookedSetOptions(sl::ViewportHandle{9u}, game) == sl::Result::eOk, "preset replay setup failed");

  // B can first be accepted at provider initialization, before any drain has ever been requested.
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::B));
  addon::DrsSetting setting{};
  setting.version = NVDRS_SETTING_VER;
  Check(addon::PublicGetSettingDetour(nullptr, nullptr, addon::FG_PRESET_ID, &setting) == NVAPI_OK,
        "forced driver-setting query failed");
  native_cached_preset = setting.u32CurrentValue;  // The provider caches the rewritten answer.
  Check(native_cached_preset == NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_B,
        "driver-setting setup did not reproduce the provider's forced cache");
  const auto initial_requests = submitted.size();
  FgPresetTick();
  Check(!Draining() && submitted.size() == initial_requests,
        "FG startup was interrupted before the first model was created");
  uint32_t value = 0u;
  Check(addon::CachedReaderDetour(addon::FG_PRESET_ID, &value)
        && value == NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_B,
        "forced preset was not served by the real reader wrapper");
  Check(ui::FormatMultiplierLive(false, 4u, true, 4u, "C")
        == "Frame generation: 4x (DLSS-G model C)",
        "FG preset was not shown alongside the multiplier");
  Check(!NativeFgActive(GetTickCount64()), "model creation was counted as an FG evaluate");
  NoteFgPresetEvaluate(true);
  const auto active_time = GetTickCount64();
  Check(NativeFgActive(active_time) && !NativeFgActive(active_time + 1001u) &&
        LiveFgPreset(active_time + 1001u).empty(), "idle timeout retained stale FG activity");
  NoteFgPresetEvaluate(false);
  Check(!NativeFgActive(GetTickCount64()) && LiveFgPreset(GetTickCount64()).empty(),
        "replacement FG was counted as native DLSS-G");
  NoteFgPresetEvaluate(true);
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
  Check(LiveFgPreset(GetTickCount64()) == "B", "panel change replaced the running preset");
  const auto resets = FgPresetResets();
  const auto before = submitted.size();
  FgPresetTick();
  Check(Draining() && submitted.size() == before + 1u && submitted.back().mode == sl::DLSSGMode::eOff
        && !(submitted.back().flags & sl::DLSSGFlags::eRetainResourcesWhenOff),
        "B to Game did not submit real Off for model recreation");
  Check(!NativeFgActive(GetTickCount64()), "FG Off retained the previous model's activity");
  NotifyFgQuiescent();
  Check(LiveFgPreset(GetTickCount64()).empty(), "released FG retained a preset");
  Check(slot[0] == nullptr && slot[1] == configuration.get() && FgPresetResets() == resets + 1u,
        "Game restoration did not reset the validated provider configuration");
  FgPresetTick();
  Check(!Draining() && submitted.back().mode == sl::DLSSGMode::eOn,
        "Game restoration did not resume the game's request");
  Check(addon::CachedReaderDetour(addon::FG_PRESET_ID, &value)
        && value == NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A,
        "Game restoration did not preserve the original provider preset");
  NoteFgPresetEvaluate(true);
  Check(LiveFgPreset(GetTickCount64()) == "A", "driver preset was lost in Game mode");
  native_preset_found = false;
  Check(!addon::CachedReaderDetour(addon::FG_PRESET_ID, &value), "failed preset read reported success");
  native_preset_found = true;
  NoteFgPresetEvaluate(true);
  Check(NativeFgActive(GetTickCount64()) && LiveFgPreset(GetTickCount64()).empty(),
        "a missing preset hid native FG activity or retained the previous preset");
  const auto after = submitted.size();
  for (unsigned i = 0u; i < 3u; ++i) FgPresetTick();
  Check(submitted.size() == after, "completed Game restoration kept draining every Present");

  // Switch forward again, then reject a reset. Timeout must resume FG and avoid a drain loop.
  slot[0] = &configuration->object;
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::C));
  Check(ui::FormatMultiplierLive(false, 4u, true, 4u, LiveFgPreset(GetTickCount64())).find("model") == std::string::npos,
        "idle FG displayed a stale DLSS-G model");
  FgPresetTick();
  Check(Draining(), "Game to C did not request model recreation");
  NotifyFgQuiescent();
  FgPresetTick();
  Check(addon::CachedReaderDetour(addon::FG_PRESET_ID, &value)
        && value == NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_C,
        "live forced switching stopped working after Game restoration");
  slot[0] = &configuration->object;
  configuration->strong = 2u;
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
  FgPresetTick();
  Check(!Draining(), "a switch interrupted the first evaluate of the recreated model");
  NoteFgPresetEvaluate(true);
  FgPresetTick();
  Check(Draining(), "C to Game did not start its drain");
  const auto before_refused = FgPresetResets();
  slot[1] = nullptr;
  NotifyFgQuiescent();
  slot[1] = configuration.get();
  configuration->strong = 1u;
  configuration->weak = 2u;
  NotifyFgQuiescent();
  configuration->weak = 1u;
  slot[0] = configuration.get();
  NotifyFgQuiescent();
  Check(slot[0] == configuration.get() && FgPresetResets() == before_refused,
        "incompatible provider configuration was reset");
  slot[0] = &configuration->object;
  configuration->strong = 2u;
  NotifyFgQuiescent();
  Check(slot[0] == &configuration->object && FgPresetResets() == before_refused,
        "Game restoration bypassed shared-configuration lifetime validation");
  g_drain_started_ms.store(GetTickCount64() - kDrainTimeoutMs);
  FgPresetTick();
  Check(!Draining() && submitted.back().mode == sl::DLSSGMode::eOn,
        "refused Game reset did not resume FG on timeout");
  const auto after_refused = submitted.size();
  for (unsigned i = 0u; i < 3u; ++i) {
    SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
    FgPresetTick();
  }
  Check(submitted.size() == after_refused, "repeated identical Game choices restarted a refused drain");

  // A genuine choice change rearms a failed restoration; repeating the same choice does not.
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::C));
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
  configuration->strong = 1u;
  NoteFgPresetEvaluate(true);
  FgPresetTick();
  Check(Draining(), "a new Game selection did not rearm restoration after refusal");
  NotifyFgQuiescent();
  FgPresetTick();
  native_preset_found = false;
  value = 99u;
  Check(!addon::CachedReaderDetour(addon::FG_PRESET_ID, &value) && value == 99u,
        "Game fabricated an original preset when the provider had none");
  native_preset_found = true;
  // A missing original driver setting is also genuine data. Even if the provider cached our
  // forced DWORD as found, Game must restore not-found instead of fabricating a default preset.
  addon::g_original_settings.clear();
  native_driver_result = NVAPI_SETTING_NOT_FOUND;
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::B));
  Check(addon::PublicGetSettingDetour(nullptr, nullptr, addon::FG_PRESET_ID, &setting) == NVAPI_OK,
        "missing native driver setting did not accept the forced override");
  native_cached_preset = setting.u32CurrentValue;
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
  Check(!addon::CachedReaderDetour(addon::FG_PRESET_ID, &value),
        "Game kept the forced cache when the real driver setting had been absent");
  native_driver_result = NVAPI_OK;
  native_cached_preset = NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A;
  addon::g_original_settings.clear();
  addon::g_config_slot.store(nullptr);
  addon::g_hooked_modules[0].store(nullptr);
  addon::g_reader_original.store(nullptr);
  addon::g_reader_target.store(nullptr);
  addon::g_internal_original.store(nullptr);
  addon::g_public_original.store(nullptr);
  std::cout << "PASS FG B/C to Game: real drain, validated reset, native DRS found/not-found, nested hooks, timeout and rearm\n";
}

void FgPresetCrossModuleRestore() {
  const auto host = reinterpret_cast<const void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTickCount64"));
  const auto reader = reinterpret_cast<void*>(&NativePresetReader);
  Check(host && addon::ModuleAt(host) != addon::ModuleAt(reader), "cross-module test did not use separate modules");
  addon::g_reader_original.store(reader);
  addon::g_reader_target.store(reader);
  native_preset_found = true;

  for (const auto result : {NVAPI_OK, NVAPI_SETTING_NOT_FOUND}) {
    addon::g_original_settings.clear();
    SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::B));
    addon::DrsSetting setting{};
    setting.version = NVDRS_SETTING_VER;
    setting.settingId = addon::FG_PRESET_ID;
    setting.settingType = NVDRS_DWORD_TYPE;
    setting.u32CurrentValue = NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A;
    // The provider has already been discovered; exercise a host read during the scan throttle.
    addon::g_last_scan.store(GetTickCount64());
    Check(addon::FilterRead(host, addon::FG_PRESET_ID, result, &setting) == NVAPI_OK,
          "cross-module DRS override failed");
    native_cached_preset = setting.u32CurrentValue;
    uint32_t value = 0u;
    Check(addon::CachedReaderDetour(addon::FG_PRESET_ID, &value)
          && value == NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_B,
          "cross-module forced preset did not reach the reader");
    // A later read must not replace the first genuine snapshot with the forced value.
    addon::g_last_scan.store(GetTickCount64());
    Check(addon::FilterRead(host, addon::FG_PRESET_ID, NVAPI_OK, &setting) == NVAPI_OK,
          "repeated cross-module DRS override failed");
    SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
    const bool found = addon::CachedReaderDetour(addon::FG_PRESET_ID, &value);
    Check(found == (result == NVAPI_OK), "cross-module Game restore lost original found/not-found");
    if (found) Check(value == NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A,
                     "cross-module Game restore kept the forced preset instead of native A");
  }
  // A loaded reader candidate outside this DRS call stack must not inherit the host's value.
  const auto release = [](HINSTANCE__* module) { if (module) FreeLibrary(module); };
  std::unique_ptr<HINSTANCE__, decltype(release)> unrelated(LoadLibraryW(L"version.dll"), release);
  Check(unrelated != nullptr, "could not load the unrelated module for the isolation test");
  const auto other_reader = reinterpret_cast<void*>(GetProcAddress(unrelated.get(), "GetFileVersionInfoSizeW"));
  Check(other_reader != nullptr, "could not resolve the unrelated module address");
  addon::g_original_settings.clear();
  addon::g_reader_target.store(other_reader);
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::B));
  addon::DrsSetting unrelated_setting{};
  unrelated_setting.version = NVDRS_SETTING_VER;
  unrelated_setting.settingType = NVDRS_DWORD_TYPE;
  unrelated_setting.u32CurrentValue = NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A;
  addon::g_last_scan.store(GetTickCount64());
  Check(addon::FilterRead(host, addon::FG_PRESET_ID, NVAPI_OK, &unrelated_setting) == NVAPI_OK,
        "unrelated module isolation setup failed");
  Check(!addon::OriginalSetting(other_reader), "unrelated provider inherited a host's native DRS snapshot");
  native_cached_preset = NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_C;
  SetFgPresetDesired(static_cast<uint32_t>(ui::FgPresetOverride::GAME));
  uint32_t value = 0u;
  Check(addon::CachedReaderDetour(addon::FG_PRESET_ID, &value)
        && value == NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_C,
        "Game replaced an unrelated provider's own value with a host snapshot");
  addon::g_original_settings.clear();
  addon::g_reader_original.store(nullptr);
  addon::g_reader_target.store(nullptr);
  native_cached_preset = NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_RENDER_PRESET_A;
  std::cout << "PASS cross-module FG Game restore: native DRS found/not-found, scan throttle, first snapshot and provider isolation\n";
}

void DynamicProbePolicy() {
  const sl::ViewportHandle viewport{9u};
  SetDynamicMfg(false, 0u);
  g_dynamic_support_seen.store(false);
  g_dynamic_probe_failures.store(0u);
  for (size_t version = sl::kStructVersion1; version < sl::kStructVersion4; ++version) {
    sl::DLSSGState state{};
    state.structVersion = version;
    state_query_versions.clear();
    Check(HookedGetState(viewport, state, nullptr) == sl::Result::eOk
          && state_query_versions == std::vector<size_t>{version} && !g_dynamic_support_seen.load(),
          "disabled Dynamic MFG upgraded an old state query or invented a capability");
  }
  SetDynamicMfg(true, 144u);
  for (const auto supported : {sl::Boolean::eTrue, sl::Boolean::eFalse}) {
    backend_dynamic_supported = supported;
    for (size_t version = sl::kStructVersion1; version < sl::kStructVersion4; ++version) {
      g_dynamic_support_seen.store(false);
      sl::DLSSGState state{};
      state.structVersion = version;
      state.numFramesToGenerateMax = 99u;
      state.bIsDynamicMFGSupported = sl::Boolean::eInvalid;
      sl::DLSSGOptions extension{};
      state.next = &extension;
      const auto type = state.structType;
      state_query_versions.clear();
      Check(HookedGetState(viewport, state, nullptr) == sl::Result::eOk
            && state_query_versions == std::vector<size_t>{sl::kStructVersion4}
            && g_dynamic_support_seen.load() && g_dynamic_supported.load() == (supported == sl::Boolean::eTrue),
            "enabled Dynamic MFG did not acquire the unknown capability with one v4 query");
      Check(state.structVersion == version && state.structType == type && state.next == &extension
            && state.numFramesActuallyPresented == presented
            && state.numFramesToGenerateMax == (version >= sl::kStructVersion2 ? backend_max_generated : 99u)
            && state.bIsDynamicMFGSupported == sl::Boolean::eInvalid,
            "capability probing changed the caller's header or wrote fields outside its ABI");
      state_query_versions.clear();
      Check(HookedGetState(viewport, state, nullptr) == sl::Result::eOk
            && state_query_versions == std::vector<size_t>{version},
            "known Dynamic MFG capability caused another upgraded state query");
    }
  }
  SetDynamicMfg(false, 0u);
  g_dynamic_support_seen.store(false);
  backend_dynamic_supported = sl::Boolean::eTrue;
  sl::DLSSGState state{};
  state_query_versions.clear();
  Check(HookedGetState(viewport, state, nullptr) == sl::Result::eOk
        && state_query_versions == std::vector<size_t>{sl::kStructVersion4}
        && g_dynamic_support_seen.load() && g_dynamic_supported.load(),
        "a native v4 query stopped observing capabilities while Dynamic MFG was disabled");
  std::cout << "PASS Dynamic capability probes only when enabled and unknown; old ABI fields preserved\n";
}

void BackendCeilingUnchanged() {
  const sl::ViewportHandle viewport{9u};
  SetForceMultiplier(6u);
  SetDynamicMfg(true, 144u);
  g_dynamic_support_seen.store(false);
  // A high answer followed by a lower one must not keep the old ceiling in game menus.
  // Cover both the direct v4 query and the v4-to-older-state copy used for capability probing.
  for (size_t version = sl::kStructVersion2; version <= sl::kStructVersion4; ++version) {
    for (const uint32_t maximum : {5u, 1u, 0u, 3u}) {
      backend_max_generated = maximum;
      sl::DLSSGState state{};
      state.structVersion = version;
      Check(HookedGetState(viewport, state, nullptr) == sl::Result::eOk
            && state.numFramesToGenerateMax == maximum && state.numFramesActuallyPresented == presented,
            "panel overrides or a previous query changed the backend's real ceiling");
    }
  }
  reject_extended_state = true;
  backend_max_generated = 1u;
  g_dynamic_support_seen.store(false);
  g_dynamic_probe_failures.store(0u);
  state_query_versions.clear();
  sl::DLSSGState state{};
  state.structVersion = sl::kStructVersion2;
  Check(HookedGetState(viewport, state, nullptr) == sl::Result::eOk && state.numFramesToGenerateMax == 1u
        && state_query_versions == std::vector<size_t>{sl::kStructVersion4, sl::kStructVersion2},
        "fallback to the game's state ABI changed its real ceiling");
  state_query_versions.clear();
  Check(HookedGetState(viewport, state, nullptr) == sl::Result::eOk && state.numFramesToGenerateMax == 1u
        && state_query_versions == std::vector<size_t>{sl::kStructVersion2},
        "structurally unsupported state ABI was repeatedly probed");
  reject_extended_state = false;
  backend_max_generated = 5u;
  SetForceMultiplier(0u);
  SetDynamicMfg(false, 0u);
  std::cout << "PASS unchanged backend FG ceilings across ABI versions, panel overrides and query fallback\n";
}

void DlssReflexSettings() {
  auto store = ipc::TextConfigStore::Parse(
      "DLSSPresetDLAA=1\nDLSSPresetUltraQuality=2\nDLSSPresetQuality=3\n"
      "DLSSPresetBalanced=4\nDLSSPresetPerformance=0\nDLSSPresetUltraPerformance=1\n"
      "DLSSRenderScaleDLAA=99\nDLSSRenderScaleUltraQuality=85\nDLSSRenderScaleQuality=67\n"
      "DLSSRenderScaleBalanced=58\nDLSSRenderScalePerformance=50\nDLSSRenderScaleUltraPerformance=33\n"
      "DLSSFGPreset=3\nFGMultiplier=5\nDynamicMFG=1\nDynamicMFGTargetFps=165\nXmxGenerator=1\n"
      "ReflexMode=2\nReflexFpsCapEnabled=0\nReflexFpsCap=177\nRayReconstructionPreset=3\n");
  std::vector<std::string> warnings;
  const auto loaded = ui::LoadSettings(store, &warnings);
  ui::Settings expected;
  expected.dlss_presets = {ui::DlssPresetOverride::J, ui::DlssPresetOverride::K, ui::DlssPresetOverride::L,
      ui::DlssPresetOverride::M, ui::DlssPresetOverride::GAME, ui::DlssPresetOverride::J};
  expected.dlss_render_scale = {99u, 85u, 67u, 58u, 50u, 33u};
  expected.fg_preset = ui::FgPresetOverride::C;
  expected.fg_multiplier = ui::FgMultiplierOverride::X6;
  expected.dynamic_mfg = true;
  expected.dynamic_mfg_target_fps = 165u;
  expected.xmx_generator = true;
  expected.reflex_mode = ui::ReflexOverride::BOOST;
  expected.reflex_fps_cap_enabled = false;
  expected.reflex_fps_cap = 177u;
  expected.rr_preset = ui::RrPresetOverride::F;
  Check(warnings.empty() && loaded == expected, "DLSS / Reflex INI keys changed or quality slots crossed");
  Check(loaded.EffectiveReflexFpsCap() == 0u, "disabled Reflex cap lost its separate target");
  ipc::TextConfigStore saved;
  ui::SaveSettings(loaded, &saved);
  Check(ui::LoadSettings(saved, &warnings) == expected, "DLSS / Reflex settings did not round-trip");

  size_t rows = 0u;
  for (const auto& descriptor : ui::SettingsSchema()) {
    if (descriptor.section != ui::SettingSection::DLSS_REFLEX) continue;
    ++rows;
    auto settings = loaded;
    Check(ui::ApplySettingText(settings, descriptor, "-1") != std::errc{} && settings == loaded,
          "negative tab value changed settings");
    const auto above_max = std::to_string(static_cast<uint32_t>(ui::DescriptorMax(descriptor)) + 1u);
    Check(ui::ApplySettingText(settings, descriptor, above_max) != std::errc{} && settings == loaded,
          "out-of-range tab value changed settings");
    // Every choice, and both endpoints of each numeric control, use the real load/save path.
    const auto max = static_cast<uint32_t>(ui::DescriptorMax(descriptor));
    for (uint32_t value = static_cast<uint32_t>(descriptor.min);;
         value = descriptor.kind == ui::SettingKind::UINT ? max : value + 1u) {
      auto input = store;
      input.Set(descriptor.key, std::to_string(value));
      const auto choice = ui::LoadSettings(input, &warnings);
      Check(descriptor.get(choice) == value, "valid tab value did not reach settings");
      ui::SaveSettings(choice, &saved);
      Check(ui::LoadSettings(saved, &warnings) == choice, "tab choice did not survive saving and loading");
      if (value == max) break;
    }
    if (descriptor.key.starts_with("DLSSRenderScale")) {
      Check((descriptor.flags & ui::setting_flags::APPLY_ON_RELEASE) != 0u, "render scale lost release-only commits");
    }
  }
  Check(rows == 23u && warnings.empty(), "DLSS / Reflex controls disappeared or valid values produced warnings");
  auto reset = loaded;
  reset.enabled = true;
  ui::ResetSection(&reset, ui::SettingSection::DLSS_REFLEX);
  ui::Settings defaults;
  defaults.enabled = true;
  Check(reset == defaults, "tab reset missed a value or changed another section");
  std::cout << "PASS all 23 DLSS / Reflex settings: legacy keys, quality slots, choices, bounds, persistence and reset\n";
}

void SettingsAndDiagnostics() {
  std::vector<std::string> warnings;
  auto legacy_store = ipc::TextConfigStore::Parse("FGHudInputsOnly=1\n");
  Check(ui::LoadSettings(legacy_store, &warnings).fg_multiplier == ui::FgMultiplierOverride::GAME,
        "removed standalone FGHudInputsOnly setting was migrated");
  auto store = ipc::TextConfigStore::Parse("FGMultiplier=6\nUICorrection=1\n");
  auto settings = ui::LoadSettings(store, &warnings);
  Check(warnings.empty() && settings.fg_multiplier == ui::FgMultiplierOverride::OFF && settings.ui_correction == ui::UiCorrection::ON,
        "FG multiplier Off with UI correction On was not loaded");
  ipc::TextConfigStore saved;
  ui::SaveSettings(settings, &saved);
  Check(ui::LoadSettings(saved, &warnings).fg_multiplier == ui::FgMultiplierOverride::OFF, "FG multiplier Off did not round-trip");
  ui::HudInputsFacts facts = {.wanted = true, .streamline = true, .off_applied = true};
  facts.refused = true;
  Check(ui::FormatHudInputsLive(facts).find("refused") != std::string::npos, "failure hidden by an earlier accepted Off");
  facts.wanted = false;
  Check(ui::FormatHudInputsLive(facts).find("restore") != std::string::npos || ui::FormatHudInputsLive(facts).find("restoring") != std::string::npos, "failed restore state is missing");
  facts.off_applied = false;
  Check(ui::FormatHudInputsLive(facts).empty() && ui::FormatHudInputsTags(facts).empty(), "disabled experiment still adds UI lines");
  std::cout << "PASS settings persistence, refusal/restore diagnostics and hidden disabled state\n";
}
}  // namespace
}  // namespace nexus::addon::slfg

int main() {
  try {
    nexus::addon::slfg::Wrappers();
    nexus::addon::slfg::GameRequestGate();
    nexus::addon::slfg::FixedMultiplierRetry();
    nexus::addon::slfg::ReplayAndDrain();
    nexus::addon::slfg::ShutdownAndReinitialize();
    nexus::addon::slfg::UnknownModes();
    nexus::addon::slfg::DynamicFallback();
    nexus::addon::slfg::XmxPriority();
    nexus::addon::slfg::FgPresetRestore();
    nexus::addon::slfg::FgPresetCrossModuleRestore();
    nexus::addon::slfg::DynamicProbePolicy();
    nexus::addon::slfg::BackendCeilingUnchanged();
    nexus::addon::slfg::DlssReflexSettings();
    nexus::addon::slfg::SettingsAndDiagnostics();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
