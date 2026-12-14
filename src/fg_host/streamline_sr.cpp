#include "fg_host/streamline_sr.hpp"

#include <sl_pcl.h>
#include <sl_reflex.h>
#include <sl_matrix_helpers.h>
#include <cmath>
#include <cfloat>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <unordered_map>

#include "addon/sl_fg_hooks.hpp"
#include "nr/log.hpp"
#include "ngx_hooks/dlss_capture.hpp"
#include "nvsdk_ngx_defs_dlssd.h"

namespace nexus::fg_host {
namespace {
using Microsoft::WRL::ComPtr;
std::recursive_mutex mutex;
bool wanted = false, added = false, driving = false, shutting_down = false;
bool frame_tags = false, blocked = false;
bool waiting_game_fg = false;
bool detect_game_fg = true, host_fg_enabled = false;
bool settling_after_off = false;
std::optional<std::chrono::steady_clock::time_point> inactive_since, active_since;
std::unordered_map<uint32_t, bool> game_fg_modes;
std::filesystem::path addon_directory;
std::string status = "off";
std::string last_runtime_report, last_capture_report;
std::atomic<bool> game_fg{false}, active_route{false};
Runtime runtime;
PFun_slReflexSetOptions* reflex_options = nullptr;
PFun_slReflexSetOptions* game_options = nullptr;
PFun_slPCLSetMarker* marker = nullptr;
PFun_slPCLSetMarker* game_marker = nullptr;
PFun_slReflexSleep* reflex_sleep = nullptr;
PFun_slReflexSleep* game_sleep = nullptr;
bool game_sleep_seen = false, sleep_in_flight = false;
std::condition_variable_any calls_finished;
uint32_t runtime_calls = 0;
// Declared under mutex; held across unlocked runtime calls and token use.
struct RuntimeCall {
  RuntimeCall() { ++runtime_calls; }
  ~RuntimeCall() {
    const std::lock_guard guard(mutex);
    if (--runtime_calls == 0) calls_finished.notify_all();
  }
};
std::optional<uint32_t> pending_disable;
std::optional<sl::ReflexOptions> last_game_options;
bool game_reflex_enabled = false;
std::unordered_map<uint32_t, uint32_t> game_markers;
constexpr uint32_t kCompleteMarkers = 31;
uint64_t epoch = 0;
uint32_t queued_frames = 0, empty_presents = 0;
uint32_t primary_presents = 0, outer_presents = 0;
uint32_t last_outer_presents = 0;
int explicit_tokens = -1;
struct Frame { uint32_t index, viewport; };
std::deque<Frame> pending;
std::optional<uint32_t> viewport_id, last_queued, slept, resize_frame;
struct Presentation { uint32_t index = 0; uint64_t epoch = 0; bool active = false; };
thread_local Presentation presentation;
thread_local bool own_query = false, own_tag = false;
thread_local bool evaluating_upscale = false;
bool streamline_inputs_seen = false;
thread_local bool initializing_host = false;
std::atomic<bool> hosted{false};
bool host_attempted = false;
HMODULE host_module = nullptr;  // Pinned by the shared export hooks; retained for process lifetime.
ComPtr<ID3D12Device> host_device;
ComPtr<ID3D12CommandQueue> host_queue;
struct NgxCamera {
  sl::float4x4 view_projection;
  uint64_t serial;
  std::chrono::steady_clock::time_point time;
  bool approximate;
};
std::optional<NgxCamera> previous_ngx_camera;
IDXGISwapChain* presentation_chain = nullptr;  // identity only; never dereferenced after the callback
ID3D12Device* presentation_device = nullptr;
uint32_t output_width = 0, output_height = 0;
DXGI_FORMAT output_format = DXGI_FORMAT_UNKNOWN;

using Clock = std::chrono::steady_clock;
double Milliseconds(Clock::duration duration) { return std::chrono::duration<double, std::milli>(duration).count(); }
struct Timings {
  uint32_t presents = 0, captures = 0;
  double before = 0, present = 0, after = 0, capture = 0, lock = 0, constants = 0, tags = 0, max_present = 0;
  double after_lock = 0, end_marker = 0, sleep = 0;
  uint32_t sleeps = 0;
  Clock::time_point start = Clock::now();
  bool enabled = false;
} timings;
Clock::time_point last_callback_log{};

// No draw heuristics or private texture ring: Streamline copies a known SR output on its
// evaluation command list. It owns the copy and its GPU completion/lifetime tracking.
struct Image {
  sl::Resource resource{};
  sl::Extent extent{};
  ComPtr<ID3D12Resource> hold;
};
struct Tags {
  uint32_t viewport = 0;
  std::optional<uint32_t> frame;
  bool game_hudless = false;
  std::optional<Image> output;
  bool output_specified = false;  // Explicit clears and unusable outputs override older tags too.
};
std::deque<Tags> tagged;
struct FlagScope {
  bool& flag;
  bool previous;
  explicit FlagScope(bool& value) : flag(value), previous(value) { flag = true; }
  ~FlagScope() { flag = previous; }
};

// Called under mutex. A loaded native plugin still needs mode observation while disabled.
bool CanDrive() {
  return wanted && added && !shutting_down && !blocked && !game_fg && !waiting_game_fg && !pending_disable;
}
void Report(std::string message, bool diagnostic = false) {
  // Per-frame capture success is diagnostic only: it must not replace the
  // runtime's activation, waiting or failure status shown in the panel.
  if (!diagnostic) status = message;
  auto& previous = diagnostic ? last_capture_report : last_runtime_report;
  if (previous == message) return;
  previous = std::move(message);
  nr::Logf(nr::LogLevel::INFO, "Add frame generation: {}", previous);
}
void ClearFrames() {
  timings = {};
  last_callback_log = {};
  streamline_inputs_seen = false;
  ++epoch;
  pending.clear();
  tagged.clear();
  game_markers.clear();
  last_queued.reset();
  slept.reset();
  presentation = {};
  empty_presents = 0;
  previous_ngx_camera.reset();
}
void Reset() {
  ClearFrames();
  added = driving = frame_tags = blocked = false;
  last_runtime_report.clear();
  last_capture_report.clear();
  active_route = false;
  game_fg = false;
  waiting_game_fg = false;
  game_fg_modes.clear();
  detect_game_fg = true;
  settling_after_off = false;
  host_fg_enabled = false;
  active_since.reset();
  inactive_since.reset();
  runtime = {};
  pending_disable.reset();
  hosted = false;
  host_device.Reset();
  host_queue.Reset();
  reflex_options = game_options = nullptr;
  marker = game_marker = nullptr;
  reflex_sleep = nullptr;
  game_sleep = nullptr;
  game_sleep_seen = false;
  last_game_options.reset();
  game_reflex_enabled = false;
  viewport_id.reset();
  resize_frame.reset();
  primary_presents = outer_presents = queued_frames = last_outer_presents = 0;
  explicit_tokens = -1;
  presentation_chain = nullptr;
  presentation_device = nullptr;
  output_width = output_height = 0;
  output_format = DXGI_FORMAT_UNKNOWN;
}
void RestoreReflex() {
  if (driving && reflex_options) {
    const sl::ReflexOptions options = last_game_options.value_or(sl::ReflexOptions{});
    if (reflex_options(options) != sl::Result::eOk) Report("could not restore Reflex options after disabling added FG");
  }
  driving = false;
}
bool RequestFg(const sl::ViewportHandle& viewport, bool enabled) {
  const bool accepted = addon::slfg::RequestAddedFrameGeneration(viewport, enabled);
  if (!enabled) {
    if (accepted) pending_disable.reset();
    else pending_disable = static_cast<uint32_t>(viewport);
  }
  if (accepted) {
    host_fg_enabled = enabled;
    detect_game_fg = !enabled;
    settling_after_off = !enabled;
    active_since.reset();
    inactive_since.reset();
  }
  return accepted;
}
bool RetryDisable() {
  if (!pending_disable) return true;
  if (game_fg) { pending_disable.reset(); return true; }
  if (!RequestFg(sl::ViewportHandle{*pending_disable}, false)) return false;
  RestoreReflex();
  if (!wanted) Report("off");
  else if (CanDrive()) Report("waiting for a successful DLSS SR/RR evaluation");
  return true;
}
// Observing a viewport alone does not mean we ever enabled FG on it. An Off
// submitted before the provider is ready can leave a spurious retry pending.
void ReleaseFrameGeneration() {
  if (!shutting_down && host_fg_enabled && !game_fg && viewport_id && !pending_disable)
    RequestFg(sl::ViewportHandle{*viewport_id}, false);
  if (!pending_disable) RestoreReflex();
}
void MissingFrame() {
  if (empty_presents < 3) ++empty_presents;
  if (empty_presents < 3 || (!host_fg_enabled && !driving)) return;
  ReleaseFrameGeneration();
  ClearFrames();
  Report(pending_disable ? "waiting for FG Off acceptance; retrying" : "paused: no valid upscale inputs for the presented frame");
}
void Stop(std::string message) {
  ReleaseFrameGeneration();
  ClearFrames();
  blocked = true;
  Report(std::move(message));
}
bool SelectViewport(const sl::ViewportHandle& viewport) {
  if (viewport.structType != sl::ViewportHandle::s_structType || viewport.structVersion != sl::kStructVersion1 || viewport.next) {
    Stop("unsupported viewport layout; added FG paused");
    return false;
  }
  const uint32_t id = static_cast<uint32_t>(viewport);
  if (viewport_id && *viewport_id != id) {
    Stop("multiple SR viewports; added FG paused");
    return false;
  }
  viewport_id = id;
  return true;
}
bool FrameCapacity() {
  if (pending.size() < (frame_tags ? 3u : 1u)) return true;
  Stop("render queue exceeds safe frame-tag capacity; added FG paused");
  return false;
}
struct Version { DWORD major, minor; };
std::optional<Version> FileVersion(const std::filesystem::path& path) {
  DWORD unused = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &unused);
  if (!size) return {};
  std::vector<unsigned char> bytes(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, bytes.data())) return {};
  VS_FIXEDFILEINFO* info = nullptr;
  UINT length = 0;
  if (!VerQueryValueW(bytes.data(), L"\\", reinterpret_cast<void**>(&info), &length)
      || length < sizeof(*info) || info->dwSignature != 0xfeef04bd) return {};
  return Version{HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS)};
}
std::filesystem::path ModulePath(HMODULE module) {
  wchar_t buffer[32768]{};
  const DWORD n = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
  return n && n < std::size(buffer) ? std::filesystem::path(buffer) : std::filesystem::path{};
}
bool Same(const std::optional<Version>& a, const std::optional<Version>& b) {
  return a && b && a->major == b->major && a->minor == b->minor;
}
template<class Function>
Function Resolve(sl::Feature feature, const char* name) {
  void* function = nullptr;
  const FlagScope scope(own_query);
  const auto result = runtime.get_feature ? runtime.get_feature(feature, name, function) : sl::Result::eErrorNotInitialized;
  return result == sl::Result::eOk ? reinterpret_cast<Function>(function) : nullptr;
}
uint32_t MarkerBit(sl::PCLMarker which) {
  switch (which) {
    case sl::PCLMarker::eSimulationStart: return 1;
    case sl::PCLMarker::eSimulationEnd: return 2;
    case sl::PCLMarker::eRenderSubmitStart: return 4;
    case sl::PCLMarker::eRenderSubmitEnd: return 8;
    case sl::PCLMarker::ePresentStart: return 16;
    default: return 0;
  }
}
sl::Result GameMarker(sl::PCLMarker which, const sl::FrameToken& token) {
  const std::lock_guard guard(mutex);
  // An admitted Sleep can depend on another thread's final markers while shutdown drains it.
  if (!game_marker || (shutting_down && !runtime_calls)) return sl::Result::eErrorNotInitialized;
  const auto result = game_marker(which, token);
  const auto bit = MarkerBit(which);
  if (result == sl::Result::eOk && active_route && bit) {
    const uint32_t index = static_cast<uint32_t>(token);
    if (game_markers.size() >= 8 && !game_markers.contains(index)) game_markers.clear();
    game_markers[index] |= bit;
  }
  return result;
}
sl::Result ReflexOptions(const sl::ReflexOptions& options) {
  const std::lock_guard guard(mutex);
  if (!game_options || shutting_down) return sl::Result::eErrorNotInitialized;
  const auto result = game_options(options);
  if (result == sl::Result::eOk) {
    // Accepting an Off packet or a mode alone does not prove that the game emits markers.
    last_game_options = options;
    game_reflex_enabled = options.mode == sl::ReflexMode::eLowLatency || options.mode == sl::ReflexMode::eLowLatencyWithBoost;
    driving = false;  // The successful game packet replaced our mode; reassert it only if needed.
  }
  return result;
}
sl::Result GameSleep(const sl::FrameToken& token) {
  std::unique_lock guard(mutex);
  if (shutting_down || !game_sleep) return sl::Result::eErrorNotInitialized;
  game_sleep_seen = true;
  const auto submit = game_sleep;
  RuntimeCall call;
  guard.unlock();
  // The runtime may need markers from another thread before returning.
  return submit(token);
}
bool Mark(sl::PCLMarker which, const sl::FrameToken& token) {
  const auto found = game_markers.find(static_cast<uint32_t>(token));
  if (found != game_markers.end() && (found->second & MarkerBit(which))) return true;
  return marker && marker(which, token) == sl::Result::eOk;
}
bool ActivateReflex() {
  if (driving) return true;
  if (!reflex_options) reflex_options = Resolve<PFun_slReflexSetOptions*>(sl::kFeatureReflex, "slReflexSetOptions");
  if (!marker) marker = Resolve<PFun_slPCLSetMarker*>(sl::kFeaturePCL, "slPCLSetMarker");
  if (!reflex_sleep) reflex_sleep = Resolve<PFun_slReflexSleep*>(sl::kFeatureReflex, "slReflexSleep");
  if (!reflex_options || !marker) { Report("waiting for Reflex and PCL functions"); return false; }
  sl::ReflexOptions options{};
  options.mode = sl::ReflexMode::eLowLatency;
  if (reflex_options(options) != sl::Result::eOk) { Report("Reflex activation was refused"); return false; }
  driving = true;
  return true;
}
sl::FrameToken* Token(uint32_t index) {
  sl::FrameToken* token = nullptr;
  const FlagScope scope(own_query);
  // Store frame numbers, never borrowed token pointers. An explicit query does not advance
  // Streamline's implicit frame counter (also exercised by the implicit-token smoke run).
  if (!runtime.get_token || runtime.get_token(token, &index) != sl::Result::eOk || !token
      || static_cast<uint32_t>(*token) != index) return nullptr;
  return token;
}
bool BeginReflexPresentation(const Frame& frame) {
  // The game can finish its marker sequence after Evaluate. Decide once at
  // Present, when we know which markers this particular frame still needs.
  const auto found = game_markers.find(frame.index);
  if (game_reflex_enabled && found != game_markers.end() && found->second == kCompleteMarkers) {
    game_markers.erase(found);
    RestoreReflex();
    if (RequestFg(sl::ViewportHandle{frame.viewport}, true)) Report("FG options accepted; using the game's Reflex");
    else Report("FG options were refused; skipping added FG frame");
    return false;
  }
  if (!ActivateReflex()) return false;
  auto* token = Token(frame.index);
  if (!token) { Report("could not resolve the presented frame token; skipping FG frame"); return false; }
  // Refused FG must not open a Reflex presentation scope.
  if (!RequestFg(sl::ViewportHandle{frame.viewport}, true)) {
    Report("FG options were refused; skipping added FG frame");
    return false;
  }
  bool marked = true;
  if (slept != frame.index) marked &= Mark(sl::PCLMarker::eSimulationStart, *token);
  marked &= Mark(sl::PCLMarker::eSimulationEnd, *token);
  marked &= Mark(sl::PCLMarker::eRenderSubmitStart, *token);
  marked &= Mark(sl::PCLMarker::eRenderSubmitEnd, *token);
  marked &= Mark(sl::PCLMarker::ePresentStart, *token);
  if (!marked) {
    RequestFg(sl::ViewportHandle{frame.viewport}, false);
    Report("Reflex markers were refused; skipping added FG frame"); return false;
  }
  presentation = {frame.index, epoch, true};
  Report("FG options accepted; driving Reflex on the game's frame tokens");
  return true;
}
bool SingleImage(const D3D12_RESOURCE_DESC& desc) {
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
      && desc.MipLevels == 1 && desc.SampleDesc.Count == 1;
}
// Size and format exclude many intermediates, but cannot prove that post-processing is complete.
bool MatchesPresentation(const D3D12_RESOURCE_DESC& desc, const sl::Extent& extent) {
  return output_width && output_height && desc.Width == output_width && desc.Height == output_height
      && desc.Format == output_format && !extent.left && !extent.top
      && extent.width == output_width && extent.height == output_height;
}
bool GameHasHudless(uint32_t viewport, uint32_t index) {
  for (const auto& state : tagged)
    if (state.viewport == viewport && (!state.frame || *state.frame == index) && state.game_hudless) return true;
  return false;
}
sl::Result SubmitTags(const sl::FrameToken& token, const sl::ViewportHandle& viewport,
                      const sl::ResourceTag* tags, uint32_t count, sl::CommandBuffer* commands) {
  const FlagScope scope(own_tag);
  if (frame_tags)
    return runtime.set_tag_for_frame ? runtime.set_tag_for_frame(token, viewport, tags, count, commands) : sl::Result::eErrorMissingOrInvalidAPI;
  return runtime.set_tag ? runtime.set_tag(viewport, tags, count, commands) : sl::Result::eErrorMissingOrInvalidAPI;
}
sl::Result SubmitHudless(const sl::FrameToken& token, const sl::ViewportHandle& viewport, sl::Resource& color,
                         const sl::Extent& extent, sl::CommandBuffer* commands) {
  const sl::ResourceTag tag(&color, sl::kBufferTypeHUDLessColor, sl::eOnlyValidNow, &extent);
  return SubmitTags(token, viewport, &tag, 1, commands);
}
std::optional<Image> Snapshot(const sl::ResourceTag& tag) {
  if (!tag.resource || !tag.resource->native
      || (tag.lifecycle != sl::eValidUntilEvaluate && tag.lifecycle != sl::eValidUntilPresent)
      || tag.resource->structType != sl::Resource::s_structType || tag.resource->structVersion != sl::kStructVersion1
      || tag.resource->next || tag.resource->state == UINT32_MAX || tag.resource->type != sl::ResourceType::eTex2d) return {};
  Image image;
  image.resource = *tag.resource;
  image.hold = static_cast<ID3D12Resource*>(tag.resource->native);
  const auto desc = image.hold->GetDesc();
  if (!SingleImage(desc)) return {};
  image.extent = tag.extent ? tag.extent : sl::Extent{0, 0, static_cast<uint32_t>(desc.Width), desc.Height};
  if (!image.extent.width || !image.extent.height || uint64_t(image.extent.left) + image.extent.width > desc.Width
      || uint64_t(image.extent.top) + image.extent.height > desc.Height) return {};
  return image;
}
void Record(Tags& state, const sl::ResourceTag& tag) {
  if (tag.type == sl::kBufferTypeHUDLessColor) state.game_hudless = tag.resource && tag.resource->native;
  else if (tag.type == sl::kBufferTypeScalingOutputColor) {
    state.output_specified = true;
    state.output = Snapshot(tag);
  }
}
const sl::ViewportHandle* EvaluateViewport(const sl::BaseStructure** inputs, uint32_t count) {
  const sl::ViewportHandle* viewport = nullptr;
  if (!inputs || count > 256) return nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t depth = 0;
    for (auto* input = inputs[i]; input && depth++ < 16; input = input->next) {
      if (input->structType != sl::ViewportHandle::s_structType) continue;
      if (input->structVersion != sl::kStructVersion1 || (viewport && static_cast<uint32_t>(*viewport) != static_cast<uint32_t>(*static_cast<const sl::ViewportHandle*>(input)))) return nullptr;
      viewport = static_cast<const sl::ViewportHandle*>(input);
    }
  }
  return viewport;
}
}  // namespace

Plan PlanFeatures(const sl::Preferences& p, bool enabled) {
  Plan plan;
  if (p.structType != sl::Preferences::s_structType || p.structVersion != sl::kStructVersion1 || p.next) {
    plan.decision = enabled ? Decision::UNKNOWN_ABI : Decision::OFF; return plan;
  }
  if (p.renderAPI != sl::RenderAPI::eD3D12) {
    plan.decision = enabled ? Decision::UNSUPPORTED_API : Decision::OFF; return plan;
  }
  if (!p.featuresToLoad || !p.numFeaturesToLoad || p.numFeaturesToLoad > 256) {
    plan.decision = enabled ? Decision::EMPTY_FEATURES : Decision::OFF; return plan;
  }
  const auto has = [&](sl::Feature f) { return std::find(p.featuresToLoad, p.featuresToLoad + p.numFeaturesToLoad, f) != p.featuresToLoad + p.numFeaturesToLoad; };
  plan.game_fg = has(sl::kFeatureDLSS_G);
  if (!enabled) return plan;
  if (plan.game_fg) { plan.decision = Decision::GAME_FG; return plan; }
  if (!has(sl::kFeatureDLSS) && !has(sl::kFeatureDLSS_RR)) { plan.decision = Decision::NO_SR; return plan; }
  plan.features.assign(p.featuresToLoad, p.featuresToLoad + p.numFeaturesToLoad);
  plan.features.push_back(sl::kFeatureDLSS_G);
  for (const auto f : {sl::kFeatureReflex, sl::kFeaturePCL})
    if (!has(f)) plan.features.push_back(f);
  plan.decision = Decision::ADDED;
  return plan;
}
void Configure(bool enabled, const std::filesystem::path& addon) {
  const std::lock_guard guard(mutex);
  const bool changed = wanted != enabled;
  addon_directory = addon;
  if (!shutting_down) RetryDisable();
  if (!changed && (added || blocked)) return;
  if (wanted && !enabled) ReleaseFrameGeneration();
  if (changed) ClearFrames();
  if (!wanted && enabled) {
    blocked = false;
    viewport_id.reset();
    primary_presents = outer_presents = queued_frames = last_outer_presents = 0;
  }
  wanted = enabled;
  if (pending_disable) { Report("waiting for FG Off acceptance; retrying"); return; }
  if (game_fg) { Report("the game already requests FG; game controls retained"); return; }
  if (waiting_game_fg) { Report("waiting for the game's current FG mode"); return; }
  if (added) { Report(enabled ? "DLSS-G, Reflex and PCL added; waiting for DLSS SR/RR and presentation" : "off"); return; }
  Report(enabled ? "waiting for the game's slInit; early addon loading is required if initialization was missed" : "off");
}
sl::Result Init(PFun_slInit* real, HMODULE interposer, const sl::Preferences& preferences, uint64_t sdk_version, const Runtime* supplied) {
  const std::lock_guard guard(mutex);
  // A second initialization must not erase the state of a live hosted swapchain.
  if ((hosted && !initializing_host) || runtime_calls) return sl::Result::eErrorInvalidState;
  Reset();
  shutting_down = false;
  auto plan = PlanFeatures(preferences, wanted);
  if (initializing_host) {
    plan.decision = Decision::ADDED;
    plan.game_fg = false;
    plan.features = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
  }
  Runtime functions;
  if (supplied) functions = *supplied;
  else {
    functions.shutdown = reinterpret_cast<PFun_slShutdown*>(GetProcAddress(interposer, "slShutdown"));
    functions.get_feature = reinterpret_cast<PFun_slGetFeatureFunction*>(GetProcAddress(interposer, "slGetFeatureFunction"));
    functions.get_token = reinterpret_cast<PFun_slGetNewFrameToken*>(GetProcAddress(interposer, "slGetNewFrameToken"));
    functions.set_constants = reinterpret_cast<PFun_slSetConstants*>(GetProcAddress(interposer, "slSetConstants"));
    functions.set_tag = reinterpret_cast<Runtime::LegacyTag>(GetProcAddress(interposer, "slSetTag"));
    functions.set_tag_for_frame = reinterpret_cast<PFun_slSetTagForFrame*>(GetProcAddress(interposer, "slSetTagForFrame"));
  }
  if (plan.game_fg) {
    // A loaded plugin is capability, not an enabled game option. Keep the original
    // initialization, then wait for an accepted game Off packet before taking over.
    waiting_game_fg = true;
    active_route = true;
    const auto result = real(preferences, sdk_version);
    added = result == sl::Result::eOk;
    active_route = added;
    runtime = functions;
    frame_tags = (preferences.flags & sl::PreferenceFlags::eUseFrameBasedResourceTagging) != 0;
    if (!added) {
      Reset();
      Report("original Streamline initialization failed");
    } else {
      Report("waiting for the game's current FG mode");
    }
    return result;
  }
  if (plan.decision != Decision::ADDED) {
    if (wanted) Report(plan.decision == Decision::UNSUPPORTED_API ? "added FG requires D3D12"
        : plan.decision == Decision::NO_SR ? "the game does not request DLSS SR"
        : plan.decision == Decision::EMPTY_FEATURES ? "no explicit SR-only feature list; initialization unchanged"
        : "unsupported Preferences layout; initialization unchanged");
    return real(preferences, sdk_version);
  }
  const auto version = FileVersion(ModulePath(interposer));
  std::vector<std::wstring> storage;
  if (preferences.numPathsToPlugins > 64 || (preferences.numPathsToPlugins && !preferences.pathsToPlugins)) {
    Report("invalid plugin search paths; initialization unchanged"); return real(preferences, sdk_version);
  }
  for (uint32_t i = 0; i < preferences.numPathsToPlugins; ++i)
    if (preferences.pathsToPlugins[i]) storage.emplace_back(preferences.pathsToPlugins[i]);
  if (storage.empty()) storage.push_back(ModulePath(nullptr).parent_path().wstring());
  std::filesystem::path plugin;
  std::error_code ec;
  for (const auto& dir : storage) {
    auto candidate = std::filesystem::path(dir) / L"sl.dlss_g.dll";
    if (std::filesystem::is_regular_file(candidate, ec)) { plugin = candidate; break; }
  }
  if (plugin.empty()) {
    const auto source = addon_directory / L"Streamline" / L"sl.dlss_g.dll";
    if (!Same(version, FileVersion(source))) {
      Report("no matching sl.dlss_g.dll in the Streamline folder beside the addon"); return real(preferences, sdk_version);
    }
    const auto isolated = addon_directory / L"XY-Nexus" / (L"Streamline-FG-" + std::to_wstring(version->major) + L"." + std::to_wstring(version->minor));
    ec.clear();
    std::filesystem::create_directories(isolated, ec);
    if (!ec) std::filesystem::copy_file(source, isolated / L"sl.dlss_g.dll", std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) { Report("could not prepare the isolated FG plugin directory"); return real(preferences, sdk_version); }
    plugin = isolated / L"sl.dlss_g.dll";
    storage.push_back(isolated.wstring());
  }
  if (!Same(version, FileVersion(plugin))) {
    Report("sl.dlss_g.dll and sl.interposer.dll versions do not match; initialization unchanged"); return real(preferences, sdk_version);
  }
  if (!functions.shutdown) {
    Report("no Streamline shutdown entry; initialization unchanged"); return real(preferences, sdk_version);
  }
  std::vector<const wchar_t*> paths;
  for (const auto& path : storage) paths.push_back(path.c_str());
  sl::Preferences copy = preferences;
  copy.featuresToLoad = plan.features.data();
  copy.numFeaturesToLoad = static_cast<uint32_t>(plan.features.size());
  copy.pathsToPlugins = paths.data();
  copy.numPathsToPlugins = static_cast<uint32_t>(paths.size());
  active_route = true;
  const auto result = real(copy, sdk_version);
  added = result == sl::Result::eOk;
  active_route = added;
  if (!added) {
    const auto cleaned = functions.shutdown();
    // eErrorNotInitialized does not prove partial plugin state was cleaned up. Do not
    // blindly run a second slInit on it; only a completed shutdown permits retry.
    if (cleaned != sl::Result::eOk) {
      Reset();
      Report("extended slInit failed and cleanup was refused; see Streamline logs");
      return result;
    }
    Reset();
    shutting_down = false;
    if (initializing_host) {
      Report("NGX host initialization failed; see Streamline logs");
      return result;
    }
    const auto fallback = real(preferences, sdk_version);
    Report(fallback == sl::Result::eOk ? "added FG unavailable; original SR initialization restored" : "original SR initialization failed after FG cleanup");
    return fallback;
  }
  runtime = functions;
  hosted = initializing_host;
  frame_tags = (preferences.flags & sl::PreferenceFlags::eUseFrameBasedResourceTagging) != 0;
  Report("DLSS-G, Reflex and PCL added; waiting for DLSS SR/RR and presentation");
  return result;
}
void PrepareHost() {
  const std::lock_guard guard(mutex);
  if (!wanted || added || host_attempted || GetModuleHandleW(L"sl.common.dll")) return;
  host_attempted = true;
  const auto folder = addon_directory / L"Streamline";
  const auto path = folder / L"sl.interposer.dll";
  // An already mapped interposer may be waiting for the game to initialize it.
  // Preserve that integration; hosting is reserved for games without an interposer.
  const HMODULE existing = GetModuleHandleW(L"sl.interposer.dll");
  if (existing && existing != host_module) return;
  if (!Same(FileVersion(path), FileVersion(folder / L"sl.dlss_g.dll"))) {
    Report("NGX host requires matching Streamline interposer and DLSS-G plugins beside the addon"); return;
  }
  if (!host_module) host_module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!host_module) { Report("NGX host could not load sl.interposer.dll"); return; }
  const auto init = reinterpret_cast<PFun_slInit*>(GetProcAddress(host_module, "slInit"));
  if (!init || !GetProcAddress(host_module, "slSetD3DDevice") || !GetProcAddress(host_module, "slUpgradeInterface")) {
    Report("NGX host requires Streamline 2 device and factory entry points"); return;
  }
  const auto folder_text = folder.wstring(), logs = addon_directory.wstring();
  const wchar_t* paths[] = {folder_text.c_str()};
  const sl::Feature features[] = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
  sl::Preferences p{};
  p.pathsToPlugins = paths; p.numPathsToPlugins = 1;
  p.pathToLogsAndData = logs.c_str();
  p.featuresToLoad = features; p.numFeaturesToLoad = 3;
  p.flags = sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eDisableCLStateTracking
      | sl::PreferenceFlags::eUseFrameBasedResourceTagging | sl::PreferenceFlags::eUseDXGIFactoryProxy;
  p.engine = sl::EngineType::eCustom; p.engineVersion = "1.0";
  p.projectId = "6c4b60e1-1181-4af0-96ad-e6678c5a42c0";
  p.renderAPI = sl::RenderAPI::eD3D12;
  const FlagScope scope(initializing_host);
  // GetProcAddress is intercepted by the shared export owner, so Init runs once.
  if (init(p, sl::kSDKVersion) != sl::Result::eOk) Report("NGX host initialization failed; see Streamline logs");
}
IDXGIFactory* HostFactory(IDXGIFactory* factory, IUnknown* queue) {
  const std::lock_guard guard(mutex);
  if (!hosted || !CanDrive() || !factory || !queue) return nullptr;
  ComPtr<ID3D12CommandQueue> d3d12;
  ComPtr<ID3D12Device> device;
  if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&d3d12))) || FAILED(d3d12->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
  if (!host_device) {
    constexpr GUID reshade_device = {0x2523aff4, 0x978b, 0x4939, {0xba, 0x16, 0x8e, 0xe8, 0x76, 0xa4, 0xcb, 0x2a}};
    ID3D12Device* proxy = nullptr; UINT size = sizeof(proxy);
    if (SUCCEEDED(device->GetPrivateData(reshade_device, &size, &proxy)) && size == sizeof(proxy) && proxy) device = proxy;
    const auto set_device = reinterpret_cast<PFun_slSetD3DDevice*>(GetProcAddress(host_module, "slSetD3DDevice"));
    if (!set_device || set_device(device.Get()) != sl::Result::eOk) { Stop("NGX host could not attach the presentation device"); return nullptr; }
    host_device = device; host_queue = d3d12;
  } else if (d3d12.Get() != host_queue.Get()) return nullptr;
  ComPtr<IDXGIFactory> base = factory;
  void* upgraded = base.Get();
  const auto upgrade = reinterpret_cast<PFun_slUpgradeInterface*>(GetProcAddress(host_module, "slUpgradeInterface"));
  if (!upgrade || upgrade(&upgraded) != sl::Result::eOk || !upgraded) { Stop("NGX host could not upgrade the DXGI factory"); return nullptr; }
  // An unchanged pointer means Streamline made no proxy and returned no new reference;
  // handing it back as owned would release the game's own factory reference.
  if (upgraded == factory) { Stop("NGX host could not obtain a DXGI factory proxy"); return nullptr; }
  base.Detach();
  return static_cast<IDXGIFactory*>(upgraded);
}
bool Hosting() { return hosted.load(std::memory_order_acquire); }
static bool QueueEvaluatedFrame(const sl::FrameToken& token, uint32_t viewport) {
  const uint32_t index = static_cast<uint32_t>(token);
  if (last_queued == index) return false;
  if (resize_frame) {
    if (index == *resize_frame) return false;
    resize_frame.reset();
  }
  if (!FrameCapacity()) return false;
  pending.push_back({index, viewport});
  last_queued = index;
  ++queued_frames;
  return true;
}
void ObserveTags(const sl::FrameToken* token, const sl::ViewportHandle& viewport, const sl::ResourceTag* tags, uint32_t count) {
  if (!active_route || own_tag || !tags || count > 256) return;
  const std::lock_guard guard(mutex);
  if (!CanDrive() || !SelectViewport(viewport)) return;
  const std::optional<uint32_t> index = token ? std::optional<uint32_t>(static_cast<uint32_t>(*token)) : std::nullopt;
  auto found = std::find_if(tagged.begin(), tagged.end(), [&](const Tags& item) { return item.viewport == static_cast<uint32_t>(viewport) && item.frame == index; });
  if (found == tagged.end()) {
    if (tagged.size() == 8) tagged.pop_front();
    tagged.push_back({static_cast<uint32_t>(viewport), index});
    found = std::prev(tagged.end());
  }
  for (uint32_t i = 0; i < count; ++i) Record(*found, tags[i]);
}
sl::Result Evaluate(PFun_slEvaluateFeature* real, sl::Feature feature, const sl::FrameToken& token,
                    const sl::BaseStructure** inputs, uint32_t count, sl::CommandBuffer* command_buffer) {
  std::optional<Image> output;
  uint64_t generation = 0;
  bool game_hudless = false;
  const bool upscaler = feature == sl::kFeatureDLSS || feature == sl::kFeatureDLSS_RR;
  if (!upscaler || !active_route) return real(feature, token, inputs, count, command_buffer);
  std::optional<uint32_t> selected;
  {
    const std::lock_guard guard(mutex);
    const auto* viewport = command_buffer && CanDrive() ? EvaluateViewport(inputs, count) : nullptr;
    if (viewport && SelectViewport(*viewport)) {
      const uint32_t id = static_cast<uint32_t>(*viewport);
      selected = id;
      generation = epoch;
      const uint32_t index = static_cast<uint32_t>(token);
      // Global updates cannot replace a frame's authoritative resource.
      for (bool per_frame : {false, true}) {
        for (const auto& state : tagged) {
          if (state.viewport != id || state.frame.has_value() != per_frame
              || (state.frame && *state.frame != index)) continue;
          game_hudless |= state.game_hudless;
          if (state.output_specified) output = state.output;
        }
      }
      // Per-call tags have precedence over global tags. Their storage stays alive throughout evaluate.
      Tags local{id, index, game_hudless, output};
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t depth = 0;
        for (auto* input = inputs[i]; input && depth++ < 16; input = input->next)
          if (input->structType == sl::ResourceTag::s_structType && input->structVersion == sl::kStructVersion1)
            Record(local, *static_cast<const sl::ResourceTag*>(input));
      }
      game_hudless = local.game_hudless;
      output = std::move(local.output);
      // eValidUntilEvaluate is not permission to keep reusing the old output next frame.
      for (auto& state : tagged) if (state.viewport == id && (!state.frame || *state.frame == index)) state.output.reset();
    }
  }
  // Suppress nested NGX only during this call, including failed evaluations.
  // Do not let a failed SL call permanently disable later direct NGX captures.
  const FlagScope evaluation(evaluating_upscale);
  const auto result = real(feature, token, inputs, count, command_buffer);
  if (result != sl::Result::eOk || !selected) return result;
  const std::lock_guard guard(mutex);
  if (generation != epoch || !CanDrive()) return result;
  if (!streamline_inputs_seen) {
    if (previous_ngx_camera) ClearFrames();
    streamline_inputs_seen = true;
  }
  // Keep the validated viewport ID across the game call, never the borrowed input chain.
  if (!QueueEvaluatedFrame(token, *selected) || !output || game_hudless) return result;
  // A later game submission during evaluate takes precedence too.
  if (GameHasHudless(*selected, static_cast<uint32_t>(token))) return result;
  if (!MatchesPresentation(output->hold->GetDesc(), output->extent)) {
    Report("SR output does not match presentation; game-provided HUD-less tags required"); return result;
  }
  const auto tagged_result = SubmitHudless(token, sl::ViewportHandle{*selected}, output->resource, output->extent, command_buffer);
  if (tagged_result == sl::Result::eOk) Report("SR output copied and tagged HUD-less for DLSS-G", true);
  else Report("HUD-less capture failed: Streamline rejected the color tag");
  return result;  // An optional HUD fallback never changes the game's SR result.
}
namespace {
bool FiniteMatrix(const sl::float4x4& matrix) {
  for (unsigned i = 0; i < 4; ++i) {
    const auto& r = matrix[i];
    if (!std::isfinite(r.x) || !std::isfinite(r.y) || !std::isfinite(r.z) || !std::isfinite(r.w)) return false;
  }
  return true;
}
bool InvertMatrix(const sl::float4x4& matrix, sl::float4x4& inverse) {
  if (!FiniteMatrix(matrix)) return false;
  sl::matrixFullInvert(inverse, matrix);
  if (!FiniteMatrix(inverse)) return false;
  // The SDK helper leaves cofactors on a singular input, rather than reporting failure.
  sl::float4x4 product;
  sl::matrixMul(product, matrix, inverse);
  for (unsigned i = 0; i < 4; ++i) {
    const float values[] = {product[i].x, product[i].y, product[i].z, product[i].w};
    for (unsigned j = 0; j < 4; ++j)
      if (!std::isfinite(values[j]) || std::abs(values[j] - (i == j ? 1.f : 0.f)) > .01f) return false;
  }
  return true;
}
sl::Boolean Boolean(bool value) { return value ? sl::Boolean::eTrue : sl::Boolean::eFalse; }
void MissingNgxInputs(const char* reason) {
  ReleaseFrameGeneration();
  ClearFrames();
  Report(reason);
}
bool NgxImage(ID3D12Resource* image, const nr::Rect& region) {
  if (!image || !region.width || !region.height) return false;
  const auto desc = image->GetDesc();
  return SingleImage(desc) && uint64_t(region.x) + region.width <= desc.Width && uint64_t(region.y) + region.height <= desc.Height;
}
}
void NgxEvaluate(ID3D12GraphicsCommandList* list, const ngx_hooks::DlssFrame& frame,
                 const NVSDK_NGX_Parameter& parameters) {
  if (!active_route || evaluating_upscale) return;
  const auto capture_start = Clock::now();
  const std::lock_guard guard(mutex);
  const auto locked = Clock::now();
  if (!CanDrive() || streamline_inputs_seen || !list) return;
  if (ngx_hooks::KindOf(frame.feature) != ngx_hooks::FeatureKind::UPSCALER) return;
  // Rendering can run ahead of presentation. A completed main NGX upscale owns
  // a distinct token and per-frame copies; do not toggle FG for normal pipelining.
  if (!FrameCapacity()) return;
  if (!runtime.get_token || !runtime.set_constants || (frame_tags ? !runtime.set_tag_for_frame : !runtime.set_tag)) {
    MissingNgxInputs("NGX FG bridge requires Streamline constants, token and tag entry points"); return;
  }
  if (!output_width || frame.snapshot.output.width != output_width || frame.snapshot.output.height != output_height
      || frame.render.Empty() || !NgxImage(frame.depth, frame.depth_region) || !NgxImage(frame.motion_vectors, frame.motion_region)) {
    MissingNgxInputs("NGX FG bridge waiting for matching main-view depth and motion vectors"); return;
  }
  sl::Constants c{};
  sl::float4x4 view, camera_to_world, view_projection, inverse_view_projection;
  void* view_data = nullptr; void* projection_data = nullptr;
  const bool approximate = NVSDK_NGX_FAILED(parameters.Get(NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX, &view_data)) || !view_data
      || NVSDK_NGX_FAILED(parameters.Get(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, &projection_data)) || !projection_data;
  const sl::float4x4 identity{{{1,0,0,0}, {0,1,0,0}, {0,0,1,0}, {0,0,0,1}}};
  const auto now = std::chrono::steady_clock::now();
  const bool reset = frame.reset || !previous_ngx_camera || previous_ngx_camera->serial != frame.serial
      || previous_ngx_camera->approximate != approximate || now - previous_ngx_camera->time > ngx_hooks::DLSS_IDLE_MINIMUM;
  c.clipToLensClip = identity;
  if (approximate) {
    // NGX SR does not require camera matrices. Depth and camera-inclusive motion
    // remain authoritative; projection and clipping planes are an approximation.
    c.cameraFOV = 1.0471976f; c.cameraAspectRatio = float(output_width) / output_height;
    c.cameraNear = .1f; c.cameraFar = 10000.f;
    const float n = frame.snapshot.DepthInverted() ? c.cameraFar : c.cameraNear;
    const float f = frame.snapshot.DepthInverted() ? c.cameraNear : c.cameraFar;
    const float y = 1.f / std::tan(c.cameraFOV * .5f);
    c.cameraViewToClip = {{{y / c.cameraAspectRatio,0,0,0}, {0,y,0,0}, {0,0,f/(f-n),1}, {0,0,-n*f/(f-n),0}}};
    if (!InvertMatrix(c.cameraViewToClip, c.clipToCameraView)) return;
    view_projection = c.cameraViewToClip;
    c.clipToPrevClip = c.prevClipToClip = identity;
    // Zero orientation disables camera-based scene-cut heuristics. A fabricated
    // stationary orthonormal camera causes repeated model resets in moving scenes.
    c.cameraPos = c.cameraRight = c.cameraUp = c.cameraFwd = {0,0,0};
  } else {
    // NGX owns these borrowed pointers only for the duration of EvaluateFeature.
    std::memcpy(&view, view_data, sizeof(view));
    std::memcpy(&c.cameraViewToClip, projection_data, sizeof(c.cameraViewToClip));
    if (!InvertMatrix(view, camera_to_world) || !InvertMatrix(c.cameraViewToClip, c.clipToCameraView)) {
      MissingNgxInputs("NGX FG bridge needs valid WorldToViewMatrix and ViewToClipMatrix from the game"); return;
    }
    const auto& projection = c.cameraViewToClip;
    // Conventional D3D perspective, including right-handed and reversed/infinite depth.
    // Reject malformed supplied matrices instead of hiding them with the fallback.
    if (std::abs(std::abs(projection[2].w) - 1.f) > .001f || std::abs(projection[3].w) > .001f
        || std::abs(projection[0].x) < 1e-6f || std::abs(projection[1].y) < 1e-6f) {
      MissingNgxInputs("NGX FG bridge does not support this projection layout"); return;
    }
    const auto distance = [&](float z) {
      const float denominator = z * projection[2].w - projection[2].z;
      return std::abs(denominator) < 1e-8f ? FLT_MAX : std::abs(projection[3].z / denominator);
    };
    c.cameraNear = std::min(distance(0), distance(1));
    c.cameraFar = std::max(distance(0), distance(1));
    if (!std::isfinite(c.cameraNear) || c.cameraNear <= 0 || c.cameraFar <= c.cameraNear) {
      MissingNgxInputs("NGX FG bridge could not recover camera depth planes"); return;
    }
    sl::matrixMul(view_projection, view, projection);
    if (!InvertMatrix(view_projection, inverse_view_projection)) {
      MissingNgxInputs("NGX FG bridge received a singular view-projection matrix"); return;
    }
    sl::matrixMul(c.clipToPrevClip, inverse_view_projection, reset ? view_projection : previous_ngx_camera->view_projection);
    if (!InvertMatrix(c.clipToPrevClip, c.prevClipToClip)) {
      MissingNgxInputs("NGX FG bridge received an invalid camera history"); return;
    }
    c.cameraPos = {camera_to_world[3].x, camera_to_world[3].y, camera_to_world[3].z};
    c.cameraRight = {camera_to_world[0].x, camera_to_world[0].y, camera_to_world[0].z};
    c.cameraUp = {camera_to_world[1].x, camera_to_world[1].y, camera_to_world[1].z};
    const float forward = projection[2].w;
    c.cameraFwd = {forward * camera_to_world[2].x, forward * camera_to_world[2].y, forward * camera_to_world[2].z};
    c.cameraFOV = 2.f * std::atan(1.f / std::abs(projection[1].y));
    c.cameraAspectRatio = std::abs(projection[1].y / projection[0].x);
  }
  c.jitterOffset = {frame.jitter_x, frame.jitter_y};
  c.mvecScale = {frame.mv_scale_x / frame.motion_region.width, frame.mv_scale_y / frame.motion_region.height};
  if (!std::isfinite(c.jitterOffset.x) || !std::isfinite(c.jitterOffset.y)
      || !std::isfinite(c.mvecScale.x) || !std::isfinite(c.mvecScale.y)) {
    MissingNgxInputs("NGX FG bridge received invalid jitter or motion scaling"); return;
  }
  c.cameraPinholeOffset = {0, 0};
  c.depthInverted = Boolean(frame.snapshot.DepthInverted());
  c.cameraMotionIncluded = sl::Boolean::eTrue;
  c.motionVectors3D = sl::Boolean::eFalse;
  c.motionVectorsJittered = Boolean(frame.snapshot.MvJittered());
  c.reset = Boolean(reset);
  const sl::ViewportHandle viewport{viewport_id.value_or(0)};
  if (!SelectViewport(viewport)) return;
  sl::FrameToken* token = nullptr;
  const FlagScope query(own_query);
  const auto constants_start = Clock::now();
  if (runtime.get_token(token, nullptr) != sl::Result::eOk || !token
      || runtime.set_constants(c, *token, viewport) != sl::Result::eOk) {
    MissingNgxInputs("NGX FG bridge: Streamline rejected frame token or camera constants"); return;
  }
  // NGX's D3D12 contract uses readable inputs. Streamline copies both now, restores
  // their states, and owns the copies until Present; no game resource is retained.
  sl::Resource depth{sl::ResourceType::eTex2d, frame.depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
  sl::Resource motion{sl::ResourceType::eTex2d, frame.motion_vectors, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
  const sl::Extent depth_extent{frame.depth_region.y, frame.depth_region.x, frame.depth_region.width, frame.depth_region.height};
  const sl::Extent motion_extent{frame.motion_region.y, frame.motion_region.x, frame.motion_region.width, frame.motion_region.height};
  const sl::ResourceTag tags[] = {
    {&depth, sl::kBufferTypeDepth, sl::eOnlyValidNow, &depth_extent},
    {&motion, sl::kBufferTypeMotionVectors, sl::eOnlyValidNow, &motion_extent}};
  const auto tags_start = Clock::now();
  auto* commands = reinterpret_cast<sl::CommandBuffer*>(list);
  const auto result = SubmitTags(*token, viewport, tags, 2, commands);
  if (result != sl::Result::eOk) { MissingNgxInputs("NGX FG bridge: Streamline rejected depth or motion tags"); return; }
  if (!QueueEvaluatedFrame(*token, static_cast<uint32_t>(viewport))) return;
  // NGX leaves its output in UAV state. Copy it now, before the game can draw UI
  // or recycle the texture. A rejected optional color must not drop this frame.
  const char* capture = approximate ? "NGX FG compatibility mode: approximate camera; game depth and motion"
                                    : "NGX upscale supplies camera constants, depth and motion for added FG";
  if (frame.output && !GameHasHudless(static_cast<uint32_t>(viewport), static_cast<uint32_t>(*token))) {
    const auto desc = frame.output->GetDesc();
    const auto& region = frame.output_region;
    const sl::Extent extent{region.y, region.x, region.width, region.height};
    if (SingleImage(desc) && (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) && MatchesPresentation(desc, extent)) {
      sl::Resource color{sl::ResourceType::eTex2d, frame.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
      capture = SubmitHudless(*token, viewport, color, extent, commands) == sl::Result::eOk
          ? "NGX output copied and tagged HUD-less for DLSS-G" : "HUD-less capture failed: Streamline rejected the color tag";
    }
  }
  const auto tags_end = Clock::now();
  ++timings.captures;
  timings.lock += Milliseconds(locked - capture_start);
  timings.capture += Milliseconds(tags_end - capture_start);
  timings.constants += Milliseconds(tags_start - constants_start);
  timings.tags += Milliseconds(tags_end - tags_start);
  previous_ngx_camera = NgxCamera{view_projection, frame.serial, now, approximate};
  Report(capture, true);
}
void ForgetSwapchain(IDXGISwapChain* chain) {
  const std::lock_guard guard(mutex);
  if (chain && chain != presentation_chain) return;
  ReleaseFrameGeneration();
  ClearFrames();
  presentation_chain = nullptr;
  presentation_device = nullptr;
  viewport_id.reset();
  output_width = output_height = 0;
  output_format = DXGI_FORMAT_UNKNOWN;
  resize_frame.reset();
  blocked = false;
}
void ForgetDevice(ID3D12Device* device) {
  const std::lock_guard guard(mutex);
  if (device != presentation_device) return;
  ForgetSwapchain();
}
void NewToken(const uint32_t* index) {
  if (own_query) return;
  const std::lock_guard guard(mutex);
  if (explicit_tokens < 0) explicit_tokens = index ? 1 : 0;
}
void ObserveFunction(sl::Feature feature, const char* name, void*& function) {
  if (!active_route || own_query || !name || !function) return;
  if (feature != sl::kFeatureReflex && feature != sl::kFeaturePCL) return;
  const std::lock_guard guard(mutex);
  if (feature == sl::kFeatureReflex && !std::strcmp(name, "slReflexSetOptions") && function != reinterpret_cast<void*>(&ReflexOptions)) {
    game_options = reinterpret_cast<PFun_slReflexSetOptions*>(function);
    function = reinterpret_cast<void*>(&ReflexOptions);
  } else if (feature == sl::kFeatureReflex && !std::strcmp(name, "slReflexSleep") && function != reinterpret_cast<void*>(&GameSleep)) {
    game_sleep = reinterpret_cast<PFun_slReflexSleep*>(function);
    function = reinterpret_cast<void*>(&GameSleep);
  } else if (feature == sl::kFeaturePCL && !std::strcmp(name, "slPCLSetMarker") && function != reinterpret_cast<void*>(&GameMarker)) {
    game_marker = reinterpret_cast<PFun_slPCLSetMarker*>(function);
    function = reinterpret_cast<void*>(&GameMarker);
  }
}
sl::Result GameFgOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options,
                         PFun_slDLSSGSetOptions* submit) {
  const std::lock_guard guard(mutex);
  const auto result = submit(viewport, options);
  ObserveGameFgOptions(viewport, options, result);
  return result;
}
void ObserveGameFgOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options, sl::Result result) {
  const std::lock_guard guard(mutex);
  if ((result != sl::Result::eOk && result != sl::Result::eWarnOutOfVRAM) || shutting_down) return;
  const auto unknown = [&] {
    detect_game_fg = false;
    active_since.reset();
    inactive_since.reset();
    waiting_game_fg = true;
    host_fg_enabled = false;
    pending_disable.reset();
    RestoreReflex();
    ClearFrames();
    Report("waiting for the game's current FG mode");
  };
  if (options.structType != sl::DLSSGOptions::s_structType
      || options.structVersion < sl::kStructVersion1 || options.structVersion > sl::kStructVersion5
      || options.next
      || viewport.structType != sl::ViewportHandle::s_structType || viewport.structVersion != sl::kStructVersion1
      || viewport.next) return unknown();
  switch (options.mode) {
    case sl::DLSSGMode::eOff: case sl::DLSSGMode::eOn:
    case sl::DLSSGMode::eAuto: case sl::DLSSGMode::eDynamic: break;
    default: return unknown();
  }
  const bool first_mode = game_fg_modes.empty();
  game_fg_modes[static_cast<uint32_t>(viewport)] = options.mode != sl::DLSSGMode::eOff;
  const bool enabled = std::any_of(game_fg_modes.begin(), game_fg_modes.end(), [](const auto& item) { return item.second; });
  const bool completed_disable = pending_disable == static_cast<uint32_t>(viewport);
  const bool changed = waiting_game_fg || game_fg != enabled || completed_disable;
  if (enabled || completed_disable || viewport_id == static_cast<uint32_t>(viewport)) host_fg_enabled = false;
  if (enabled || completed_disable) pending_disable.reset();
  waiting_game_fg = false;
  game_fg.store(enabled, std::memory_order_release);
  detect_game_fg = !enabled && !host_fg_enabled;
  if (changed || first_mode) {
    settling_after_off = !enabled;
    active_since.reset();
    inactive_since.reset();
  }
  if (changed) {
    RestoreReflex();
    ClearFrames();
    Report(enabled ? "the game already requests FG; game controls retained"
                   : wanted ? "game FG is off; added FG may take over" : "off");
  }
}
void ObserveFrameGeneration(bool active, bool reliable, std::chrono::steady_clock::time_point now) {
  const std::lock_guard guard(mutex);
  // Observe even without an added route. Our own frames cannot establish game ownership.
  if (!detect_game_fg || shutting_down || host_fg_enabled || pending_disable) return;
  if (!reliable) { inactive_since.reset(); active_since.reset(); return; }
  if (active) {
    inactive_since.reset();
    // Both host and game Off leave up to one sample window plus detector hysteresis.
    if (settling_after_off) {
      if (!active_since) active_since = now;
      if (now - *active_since < std::chrono::seconds(4)) return;
      settling_after_off = false;
    }
    if (!game_fg || waiting_game_fg) {
      game_fg = true;
      waiting_game_fg = false;
      RestoreReflex();
      ClearFrames();
      Report("the game already requests FG; game controls retained");
    }
    return;
  }
  settling_after_off = false;
  active_since.reset();
  if (!inactive_since) inactive_since = now;
  if (now - *inactive_since < std::chrono::seconds(3)) return;
  if (!waiting_game_fg && !game_fg) return;
  waiting_game_fg = false;
  game_fg = false;
  RestoreReflex();
  ClearFrames();
  Report(wanted ? "panel detector confirms game FG inactive; added FG may take over" : "off");
}
void Shutdown() {
  std::unique_lock guard(mutex);
  shutting_down = true;
  calls_finished.wait(guard, [] { return runtime_calls == 0; });
  if (hosted) host_attempted = false;
  Reset();
  Report(wanted ? "Streamline shut down; waiting for reinitialization" : "off");
}
void ObservePrimaryPresent(bool diagnostics) {
  const std::lock_guard guard(mutex);
  if (!CanDrive()) return;
  if (++primary_presents % 120 != 0) return;
  const auto now = Clock::now();
  if (diagnostics && (last_callback_log == Clock::time_point{} || now - last_callback_log >= std::chrono::seconds(5))) {
    last_callback_log = now;
    nr::Logf(nr::LogLevel::INFO,
        "Add frame generation callbacks: primary={} outer={} queued={} pending={}",
        primary_presents, outer_presents, queued_frames, pending.size());
  }
  if (outer_presents == last_outer_presents) {
    Report("no outer Streamline Present observed; added FG cannot run");
  } else if (!queued_frames) {
    Report("no DLSS SR/RR frame queued for added FG");
  }
  last_outer_presents = outer_presents;
}
bool BeforePresent(IDXGISwapChain* chain) {
  const std::lock_guard guard(mutex);
  if (shutting_down || !RetryDisable()) return false;
  if (!CanDrive() || !chain) return false;
  ++outer_presents;
  ComPtr<ID3D12Device> device;
  if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))) return false;
  HMODULE owner = nullptr;
  void* method = (*reinterpret_cast<void***>(chain))[8];
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(method), &owner);
  if (owner != GetModuleHandleW(L"sl.interposer.dll")) { Report("game Present does not reach a Streamline proxy"); return false; }
  if (presentation_chain && presentation_chain != chain) { Stop("multiple presentation swapchains; added FG paused"); return false; }
  presentation_chain = chain;
  presentation_device = device.Get();
  // Some games never query the Streamline proxy themselves (DLSS-G status 0x10).
  ComPtr<IDXGISwapChain3> chain3;
  if (SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&chain3)))) chain3->GetCurrentBackBufferIndex();
  DXGI_SWAP_CHAIN_DESC desc{};
  if (SUCCEEDED(chain->GetDesc(&desc))) {
    output_width = desc.BufferDesc.Width;
    output_height = desc.BufferDesc.Height;
    output_format = desc.BufferDesc.Format;
  }
  if (pending.empty()) {
    if (!queued_frames) Report("waiting for a successful DLSS SR/RR evaluation");
    MissingFrame();
    return false;
  }
  empty_presents = 0;
  // Frame-based resource tags support render-ahead for both SL and NGX. Legacy
  // global tagging is restricted to one pending frame at submission time.
  const Frame frame = pending.front();
  pending.pop_front();
  // Legacy tags have no frame identity. Their resource guarantees end at this
  // presentation; retaining them would reuse an old SR output or HUD-less flag.
  std::erase_if(tagged, [&](const Tags& tags) { return !tags.frame || *tags.frame == frame.index; });
  return BeginReflexPresentation(frame);
}
void AfterPresent(bool marked) {
  if (!marked) return;
  const auto started = Clock::now();
  std::unique_lock guard(mutex);
  const auto locked = Clock::now();
  const auto submitted = presentation;
  presentation = {};
  if (!submitted.active || submitted.epoch != epoch || shutting_down || !driving || game_fg) return;
  if (auto* token = Token(submitted.index)) {
    if (!Mark(sl::PCLMarker::ePresentEnd, *token)) Report("Reflex PresentEnd marker was refused");
  }
  const auto ended = Clock::now();
  timings.after_lock += Milliseconds(locked - started);
  timings.end_marker += Milliseconds(ended - locked);
  game_markers.erase(submitted.index);
  if (!wanted) return;
  // Only game SL evaluations establish the game's token sequence. Direct NGX uses
  // our implicit tokens; an unrelated explicit query must not schedule a sleep
  // for a manufactured next token in that sequence.
  if (streamline_inputs_seen && explicit_tokens == 1 && runtime.get_token && reflex_sleep && pending.empty()
      && !game_sleep_seen && !game_reflex_enabled && !sleep_in_flight) {
    const auto sleep_start = Clock::now();
    const uint32_t next = submitted.index + 1;
    if (auto* token = Token(next)) {
      const auto submit = reflex_sleep;
      RuntimeCall call;
      sleep_in_flight = true;
      guard.unlock();
      const auto result = submit(*token);
      guard.lock();
      sleep_in_flight = false;
      // A disable, resize or shutdown during the wait invalidates the next frame.
      if (submitted.epoch != epoch || shutting_down || !wanted || !driving || game_fg
          || game_sleep_seen || !pending.empty()) return;
      if (result == sl::Result::eOk && Mark(sl::PCLMarker::eSimulationStart, *token)) slept = next;
      else Report("Reflex sleep or SimulationStart marker was refused");
    }
    ++timings.sleeps;
    timings.sleep += Milliseconds(Clock::now() - sleep_start);
  }
}
void PresentTiming(double before_ms, double present_ms, double after_ms, UINT interval, UINT flags) {
  const std::lock_guard guard(mutex);
  if (!CanDrive()) {
    if (timings.enabled) timings = {};
    return;
  }
  if (!timings.enabled) {
    timings = {};
    timings.enabled = true;
  }
  timings.before += before_ms;
  timings.present += present_ms;
  timings.after += after_ms;
  timings.max_present = std::max(timings.max_present, present_ms);
  if (++timings.presents < 120) return;
  const auto now = Clock::now();
  if (now - timings.start < std::chrono::seconds(5)) return;
  const double elapsed = Milliseconds(now - timings.start);
  const double count = timings.presents;
  const double captures = timings.captures ? timings.captures : 1;
  nr::Logf(nr::LogLevel::INFO,
      "FG CPU timing: bridge=on outer-fps={:.1f} frame={:.2f}ms before={:.3f}ms Present={:.3f}ms after={:.3f}ms max-Present={:.3f}ms; NGX samples={} bridge={:.3f}ms lock={:.3f}ms constants={:.3f}ms tags={:.3f}ms; sync={} flags=0x{:x}; after-lock={:.3f}ms end-marker={:.3f}ms sleep={:.3f}ms sleep-calls={} input={} explicit={}",
      count * 1000 / elapsed, elapsed / count,
      timings.before / count, timings.present / count, timings.after / count, timings.max_present,
      timings.captures, timings.capture / captures, timings.lock / captures, timings.constants / captures,
      timings.tags / captures, interval, flags, timings.after_lock / count, timings.end_marker / count,
      timings.sleep / count, timings.sleeps, streamline_inputs_seen ? "SL" : "NGX", explicit_tokens);
  timings = {};
  timings.enabled = true;
  timings.start = now;
}
void BeforeResize(IDXGISwapChain* chain) {
  const std::lock_guard guard(mutex);
  if (chain && presentation_chain && chain != presentation_chain) return;
  if (!wanted || !added || game_fg || !viewport_id) return;
  if (!resize_frame && host_fg_enabled && !pending_disable) RequestFg(sl::ViewportHandle{*viewport_id}, false);
  // Sleep may already have selected the next token. Do not send Off and On for that
  // same token around resize; resume only after a different frame arrives.
  if (slept) resize_frame = slept;
  else if (last_queued) resize_frame = last_queued;
  ClearFrames();
  output_width = output_height = 0;
}
std::string Status() {
  const std::lock_guard guard(mutex);
  return game_fg ? "the game already requests FG; game controls retained" : status;
}
bool GameOwnsFrameGeneration() { return game_fg.load(std::memory_order_acquire); }
bool AddedFrameGeneration() {
  if (!active_route) return false;
  const std::lock_guard guard(mutex);
  return CanDrive();
}
}  // namespace nexus::fg_host
