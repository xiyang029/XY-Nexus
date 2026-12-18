// Exercise real capture code with a D3D12 resource and fake SL calls.
#include "fg_host/streamline_sr.cpp"
#include <iostream>
#include "testing/check.hpp"
#include <functional>
#include <thread>
#include <future>
#include "ngx_hooks/frame_generation.hpp"
#include "testing/ngx_parameters.hpp"
#include <DirectXMath.h>

namespace nexus::fg_host {
namespace {
using nexus::testing::Check;
struct TestToken : sl::FrameToken {
  uint32_t index = 7;
  operator uint32_t() const override { return index; }
};
unsigned captures = 0;
sl::ResourceLifecycle expected_color_lifetime = sl::eOnlyValidNow;
bool expected_frame_tags = false, late_game_tag = false, invalidate = false;
sl::Result evaluate_result = sl::Result::eOk, tag_result = sl::Result::eOk;
ID3D12Resource* expected_output = nullptr;
unsigned restores = 0;
sl::Result fg_result = sl::Result::eOk;
unsigned fg_off_calls = 0;
unsigned retained_calls = 0;
TestToken ngx_token;
bool expect_ngx = false;
unsigned ngx_constants = 0, ngx_tags = 0;
sl::Result ngx_color_result = sl::Result::eOk;
unsigned sleep_calls = 0;
std::vector<sl::ReflexOptions> options_log;
sl::Result SaveOptions(const sl::ReflexOptions& options) { options_log.push_back(options); return sl::Result::eOk; }
void ObserveSequence() {
  const uint32_t previous = 6, current = 7;
  NewToken(&previous);
  NewToken(&current);
}
std::function<void()> during_sleep;
sl::Result Sleep(const sl::FrameToken&) { ++sleep_calls; if (during_sleep) during_sleep(); return sl::Result::eOk; }
std::vector<sl::PCLMarker> submitted_markers;
sl::Result Marker(sl::PCLMarker which, const sl::FrameToken&) { submitted_markers.push_back(which); return sl::Result::eOk; }
sl::Result ngx_constants_result = sl::Result::eOk;
sl::Constants last_ngx_constants;
std::function<void()> nested_upscale;
sl::Result NgxToken(sl::FrameToken*& token, const uint32_t* index) {
  if (index) ngx_token.index = *index; else ++ngx_token.index;
  token = &ngx_token; return sl::Result::eOk;
}
sl::Result NgxConstants(const sl::Constants& c, const sl::FrameToken&, const sl::ViewportHandle&) {
  last_ngx_constants = c; ++ngx_constants; return ngx_constants_result;
}
sl::Result Capture(const sl::ViewportHandle& viewport, const sl::ResourceTag* tags, uint32_t count, sl::CommandBuffer* command) {
  Check(own_tag && (command || (count == 1 && tags->lifecycle == sl::eValidUntilPresent))
        && uint32_t(viewport) == 0, "capture lost command list, viewport or tag scope");
  if (count == 1) {
    Check(tags->type == sl::kBufferTypeHUDLessColor && tags->lifecycle == expected_color_lifetime
          && tags->resource->native == expected_output
          && !tags->extent.left && !tags->extent.top && tags->extent.width == 64 && tags->extent.height == 64,
          "HUD-less resource, extent or lifetime changed");
    ++captures;
    if (!expect_ngx) return tag_result;
    Check(ngx_tags && tags->resource->state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
          "NGX HUD-less tag preceded depth and motion or lost UAV state");
    return ngx_color_result;
  }
  Check(expect_ngx && count == 2, "unexpected input tags");
  Check(tags[0].resource->state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
      && tags[1].resource->state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, "NGX input state changed");
  Check(tags[0].type == sl::kBufferTypeDepth && tags[1].type == sl::kBufferTypeMotionVectors
      && tags[0].lifecycle == sl::eOnlyValidNow && tags[1].lifecycle == sl::eOnlyValidNow, "NGX inputs retained instead of copied");
  ++ngx_tags; return tag_result;
}
bool take_over_during_off = false;
sl::Result SubmitFg(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  if (options.mode == sl::DLSSGMode::eOff && take_over_during_off) {
    sl::DLSSGOptions game{};
    game.mode = sl::DLSSGMode::eOn;
    ObserveGameFgOptions(viewport, game, sl::Result::eOk);
  }
  if (options.mode == sl::DLSSGMode::eOff) ++fg_off_calls;
  if (options.mode == sl::DLSSGMode::eOff && options.flags == sl::DLSSGFlags::eRetainResourcesWhenOff) ++retained_calls;
  return fg_result;
}
sl::Result RestoreOptions(const sl::ReflexOptions& options) {
  Check(options.mode == sl::ReflexMode::eLowLatencyWithBoost, "native Reflex boost was not restored");
  ++restores;
  return sl::Result::eOk;
}
sl::Result LegacyCapture(const sl::ViewportHandle& viewport, const sl::ResourceTag* tags, uint32_t count, sl::CommandBuffer* command) {
  Check(!expected_frame_tags, "legacy API used in frame tagging mode");
  return Capture(viewport, tags, count, command);
}
sl::Result FrameCapture(const sl::FrameToken& token, const sl::ViewportHandle& viewport, const sl::ResourceTag* tags, uint32_t count, sl::CommandBuffer* command) {
  Check(expected_frame_tags && uint32_t(token) == (expect_ngx ? ngx_token.index : 7u), "frame tagging mode or identity lost");
  return Capture(viewport, tags, count, command);
}
sl::Result EvaluateBackend(sl::Feature, const sl::FrameToken& token, const sl::BaseStructure**, uint32_t, sl::CommandBuffer*) {
  Check(!captures, "HUD-less output copied before SR evaluation");
  if (nested_upscale) nested_upscale();
  if (late_game_tag) {
    sl::Resource resource{sl::ResourceType::eTex2d, expected_output, D3D12_RESOURCE_STATE_COMMON};
    sl::ResourceTag tag{&resource, sl::kBufferTypeHUDLessColor, sl::eOnlyValidNow};
    ObserveTags(&token, sl::ViewportHandle{0}, &tag, 1);
  }
  if (invalidate) ClearFrames();
  return evaluate_result;
}
void Setup(bool per_frame) {
  Reset();
  wanted = added = true;
  active_route = true;
  shutting_down = false;
  frame_tags = expected_frame_tags = per_frame;
  expected_color_lifetime = sl::eOnlyValidNow;
  expect_ngx = false;
  output_width = output_height = 64;
  output_format = DXGI_FORMAT_R8G8B8A8_UNORM;
  runtime.set_tag = &LegacyCapture;
  runtime.set_tag_for_frame = &FrameCapture;
  captures = 0;
  late_game_tag = invalidate = false;
  nested_upscale = {};
  evaluate_result = tag_result = sl::Result::eOk;
}
void SetupDrivingWithReflexBoost() {
  Setup(true);
  driving = true;
  reflex_options = &RestoreOptions;
  last_game_options = sl::ReflexOptions{};
  last_game_options->mode = sl::ReflexMode::eLowLatencyWithBoost;
  restores = 0;
}

void Run() {
  {
    Samples samples;
    Check(samples.P99() == 0, "empty timing window had nonzero latency");
    for (unsigned i = 1; i <= 100; ++i) samples.Add(i);
    Check(samples.P99() == 99, "incorrect nearest-rank P99");
    for (unsigned i = 0; i < 1024; ++i) samples.Add(3);
    Check(samples.P99() == 3, "expired samples survived timing ring wrap");
  }
  Setup(true);
  viewport_id = 0;
  void* fg_submit = reinterpret_cast<void*>(&SubmitFg);
  addon::slfg::ObserveFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fg_submit);
  host_fg_enabled = true;
  fg_result = sl::Result::eErrorNotInitialized;
  MissingFrame(); MissingFrame(); MissingFrame();
  Check(host_fg_enabled && pending_disable == 0 && fg_off_calls == 1, "refused Off packet did not schedule a retry");
  fg_result = sl::Result::eOk;
  BeforePresent(nullptr);
  MissingFrame(); MissingFrame(); MissingFrame();
  Check(!host_fg_enabled && !pending_disable && pending.empty() && fg_off_calls == 2,
        "missing inputs did not stop after one successful retry");
  struct SleepCase { bool game_inputs; int token_style; bool native_wait; unsigned expected_calls; };
  for (const auto test : {SleepCase{false, 1, false, 0}, SleepCase{true, -1, false, 0},
                          SleepCase{true, 0, false, 0}, SleepCase{true, 1, false, 1}, SleepCase{true, 1, true, 0}}) {
    Setup(true); driving = true; streamline_inputs_seen = test.game_inputs;
    if (test.token_style >= 0) ObserveSequence();
    if (!test.token_style) NewToken(nullptr);
    runtime.get_token = &NgxToken; marker = &Marker; reflex_sleep = &Sleep;
    game_sleep_seen = test.native_wait; sleep_calls = 0;
    during_sleep = [] {
      bool unlocked = false;
      std::thread worker([&] { unlocked = mutex.try_lock(); if (unlocked) mutex.unlock(); });
      worker.join();
      Check(unlocked, "Reflex wait retained frame mutex");
    };
    presentation = {7, epoch, true}; AfterPresent(true);
    Check(sleep_calls == test.expected_calls && !presentation.active, "incorrect Reflex wait or presentation lifetime");
  }
  during_sleep = {};
  for (auto mode : {sl::ReflexMode::eOff, sl::ReflexMode::eLowLatency, sl::ReflexMode::eLowLatencyWithBoost}) {
    Setup(true);
    options_log.clear();
    game_options = reflex_options = &SaveOptions; marker = game_marker = &Marker;
    runtime.get_token = &NgxToken;
    sl::ReflexOptions options{};
    options.mode = mode; options.frameLimitUs = 12500; options.virtualKey = VK_F14; options.idThread = 57;
    Check(ReflexOptions(options) == sl::Result::eOk, "game options refused");
    TestToken current;
    GameMarker(sl::PCLMarker::eSimulationStart, current);
    const bool marked = BeginReflexPresentation({7, 0});
    Check(marked && options_log.size() == (mode == sl::ReflexMode::eOff ? 2u : 1u)
          && options_log.back().mode == (mode == sl::ReflexMode::eOff ? sl::ReflexMode::eLowLatency : mode)
          && options_log.back().frameLimitUs == 12500 && options_log.back().virtualKey == VK_F14
          && options_log.back().idThread == 57, "partial PCL changed native Reflex options or cap");
    AfterPresent(marked);
    RestoreReflex();
    Check(options_log.size() == (mode == sl::ReflexMode::eOff ? 3u : 1u) && options_log.back().mode == mode
          && options_log.back().frameLimitUs == 12500, "restoration changed native Reflex options or cap");
  }
  const auto setup_wait = [] {
    Setup(true); driving = streamline_inputs_seen = true; ObserveSequence();
    runtime.get_token = &NgxToken; marker = &Marker; reflex_sleep = &Sleep;
    sleep_calls = 0; submitted_markers.clear();
    presentation = {7, epoch, true};
  };
  const auto no_wait = [](HRESULT result = S_OK, UINT flags = 0) {
    AfterPresent(true, result, flags);
    Check(!sleep_calls && !slept && submitted_markers.size() == 1 && submitted_markers.front() == sl::PCLMarker::ePresentEnd,
          "unsafe next-frame wait or unpaired Present marker");
  };
  setup_wait(); no_wait(DXGI_STATUS_OCCLUDED);
  setup_wait(); no_wait(DXGI_ERROR_WAS_STILL_DRAWING);
  setup_wait(); pending.push_back({8, 0}); tagged.push_back({0, 8}); no_wait(E_FAIL);
  Check(pending.empty() && tagged.empty() && !game_tokens.index && drain_presents == 2,
        "failed Present left tokens or render-ahead tags active");
  AfterPresent(BeginQueuedPresent(), DXGI_STATUS_OCCLUDED);
  Check(drain_presents == 2 && !CanCapture(), "occluded Present advanced recovery");
  AfterPresent(BeginQueuedPresent());
  AfterPresent(BeginQueuedPresent());
  Check(CanCapture() && !slept, "successful Presents failed to resume capture");
  setup_wait(); game_marker = &Marker; game_reflex_enabled = true; viewport_id = 0;
  TestToken native_token;
  GameMarker(sl::PCLMarker::ePresentStart, native_token);
  pending.push_back({7, 0}); pending.push_back({8, 0});
  AfterPresent(BeginQueuedPresent(), DXGI_ERROR_WAS_STILL_DRAWING, DXGI_PRESENT_DO_NOT_WAIT);
  Check(submitted_markers.size() == 1 && pending.empty() && drain_presents == 2 && !host_fg_enabled,
        "game-owned Present markers suppressed failure recovery");
  setup_wait(); no_wait(S_OK, DXGI_PRESENT_DO_NOT_WAIT);
  setup_wait(); pending.push_back({8, 0}); no_wait();
  setup_wait(); game_simulation_seen = true; no_wait();
  setup_wait(); const uint32_t future = 8; NewToken(&future); no_wait();
  setup_wait(); const uint32_t skipped = 5, current = 7; NewToken(&skipped); NewToken(&current); no_wait();
  setup_wait(); std::thread(ObserveSequence).join(); no_wait();
  setup_wait(); during_sleep = [&] { NewToken(&future); }; AfterPresent(true); during_sleep = {};
  Check(sleep_calls == 1 && !slept && submitted_markers.size() == 1, "advanced token received a stale simulation start");
  setup_wait(); NewToken(&current); AfterPresent(true);
  Check(sleep_calls == 1 && slept == 8, "repeated query broke sequential frame prediction");
  setup_wait(); game_sleep = &Sleep; game_marker = &Marker;
  game_options = reflex_options = &SaveOptions;
  sl::ReflexOptions off{};
  off.frameLimitUs = 12500;
  GameSleep(native_token);
  GameMarker(sl::PCLMarker::eSimulationStart, native_token);
  ReflexOptions(off);
  const auto step = [&](uint32_t i, UINT flags = 0) {
    NewToken(&i);
    pending.push_back({i, 0});
    AfterPresent(BeginQueuedPresent(), S_OK, flags);
  };
  step(7);
  for (uint32_t i = 8; i < 12; ++i) step(i);
  step(12, DXGI_PRESENT_DO_NOT_WAIT);
  for (uint32_t i = 13; i < 20; ++i) step(i);
  Check(sleep_calls == 1 && quiet_frames == 7, "native Off resumed pacing without a continuous quiet window");
  step(20);
  Check(sleep_calls == 2 && slept == 21, "host did not resume pacing after native Off");
  native_token.index = 21;
  NewToken(&native_token.index);
  const auto before_native = submitted_markers.size();
  GameSleep(native_token); GameMarker(sl::PCLMarker::eSimulationStart, native_token);
  Check(sleep_calls == 2 && submitted_markers.size() == before_native, "duplicate sleep or simulation marker after handoff");
  step(21);
  Check(!slept && game_sleep_seen, "game resuming Reflex did not take back pacing");
  off.mode = sl::ReflexMode::eLowLatencyWithBoost;
  ReflexOptions(off);
  for (uint32_t i = 22; i < 36; ++i) step(i);
  Check(sleep_calls == 2 && !slept, "native Boost lost pacing ownership during silence");
  Setup(true); sleep_calls = 0;
  void* sleep_function = reinterpret_cast<void*>(&Sleep);
  ObserveFunction(sl::kFeatureReflex, "slReflexSleep", sleep_function);
  Check(sleep_function == reinterpret_cast<void*>(&GameSleep), "native Reflex sleep was not observed");
  Check(reinterpret_cast<PFun_slReflexSleep*>(sleep_function)(ngx_token) == sl::Result::eOk
      && sleep_calls == 1 && game_sleep_seen, "native Reflex sleep was not forwarded exactly once");
  Setup(true); driving = true; streamline_inputs_seen = true; ObserveSequence();
  runtime.get_token = &NgxToken; marker = &Marker; reflex_sleep = &Sleep;
  during_sleep = [] { ClearFrames(); };
  presentation = {7, epoch, true}; AfterPresent(true);
  Check(!slept, "reset during Reflex wait marked an obsolete frame");
  during_sleep = {};
  for (bool game_wait : {false, true}) {
    Setup(true); driving = true; streamline_inputs_seen = true;
    runtime.get_token = &NgxToken; marker = game_marker = &Marker; reflex_sleep = game_sleep = &Sleep;
    std::promise<void> entered, release, closing;
    auto released = release.get_future().share();
    during_sleep = [&] { entered.set_value(); released.wait(); };
    auto sleeping = std::async(std::launch::async, [&] {
      if (game_wait) GameSleep(ngx_token);
      else { ObserveSequence(); presentation = {7, epoch, true}; AfterPresent(true); }
    });
    if (entered.get_future().wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
      release.set_value();
      Check(false, "Reflex wait was not admitted");
    }
    auto shutdown = std::async(std::launch::async, [&] { closing.set_value(); Shutdown(); });
    closing.get_future().wait();
    const bool waited = shutdown.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    bool draining_markers = false;
    {
      const std::lock_guard guard(mutex);
      draining_markers = shutting_down && runtime_calls == 1
          && GameMarker(sl::PCLMarker::eRenderSubmitEnd, ngx_token) == sl::Result::eOk;
    }
    release.set_value();
    sleeping.get(); shutdown.get();
    Check(waited && draining_markers && !runtime_calls && !game_sleep && !reflex_sleep && !slept,
          "shutdown failed to drain runtime wait before resetting tokens/functions");
    Check(GameSleep(ngx_token) == sl::Result::eErrorNotInitialized, "shutdown admitted a new runtime wait");
    during_sleep = {};
  }
  for (bool panel_off : {false, true}) {
    Setup(true); driving = true;
    runtime.get_token = &NgxToken; marker = &Marker;
    addon::slfg::SetPanelFgOff(panel_off);
    fg_result = panel_off ? sl::Result::eOk : sl::Result::eErrorInvalidState;
    submitted_markers.clear();
    const bool marked = BeginReflexPresentation({7, 0});
    Check(!marked && !presentation.active && submitted_markers.empty(),
          "refused FG opened a Reflex presentation scope");
    addon::slfg::SetPanelFgOff(false);
  }
  const auto refuse_disable = [] {
    Setup(true); viewport_id = 0; host_fg_enabled = driving = true; reflex_options = &RestoreOptions;
    last_game_options = sl::ReflexOptions{};
    last_game_options->mode = sl::ReflexMode::eLowLatencyWithBoost;
    fg_result = sl::Result::eErrorInvalidState;
    Configure(false, {});
  };
  refuse_disable();
  Check(!wanted && pending_disable && driving && !restores && Status() == "waiting for FG Off acceptance; retrying",
        "disable refusal was reported as off");
  BeforePresent(nullptr);
  Check(pending_disable.has_value(), "failed disable retry was forgotten");
  fg_result = sl::Result::eOk; BeforePresent(nullptr);
  Check(!pending_disable && !driving && restores == 1 && Status() == "off", "disabled route failed to retry Off/restore Reflex");
  refuse_disable();
  sl::DLSSGOptions game_off{};
  game_off.mode = sl::DLSSGMode::eOff;
  ObserveGameFgOptions(sl::ViewportHandle{1}, game_off, sl::Result::eOk);
  Check(pending_disable == 0 && driving, "unrelated game Off cancelled the pending viewport");
  ObserveGameFgOptions(sl::ViewportHandle{0}, game_off, sl::Result::eOk);
  Check(!pending_disable && !host_fg_enabled && !driving && restores == 2 && Status() == "off",
        "accepted game Off failed to complete the pending disable");
  take_over_during_off = true;
  refuse_disable();
  take_over_during_off = false;
  Check(game_fg && pending_disable == 0 && !driving, "reentrant takeover during rejected Off was lost");
  const auto before_retry = fg_off_calls;
  BeforePresent(nullptr);
  Check(game_fg && !pending_disable && fg_off_calls == before_retry, "retry disabled game-owned FG");
  fg_result = sl::Result::eOk;
  addon::slfg::BeforeShutdown(); addon::slfg::AfterShutdown();
  Setup(true);
  auto* old_chain = reinterpret_cast<IDXGISwapChain*>(uintptr_t{1});
  presentation_chain = old_chain; presentation_device = reinterpret_cast<ID3D12Device*>(uintptr_t{2});
  presentation_method = reinterpret_cast<void*>(uintptr_t{4});
  wanted = false;
  BeforeResize(old_chain);
  Check(!output_width && !output_height && output_format == DXGI_FORMAT_UNKNOWN, "inactive resize retained stale dimensions");
  wanted = true;
  pending.push_back({7, 0}); viewport_id = 0; blocked = true;
  ForgetSwapchain(reinterpret_cast<IDXGISwapChain*>(uintptr_t{3}));
  Check(presentation_chain == old_chain && !pending.empty(), "unrelated chain destruction reset primary");
  ForgetSwapchain(old_chain);
  Check(!presentation_chain && !presentation_device && !presentation_method && pending.empty() && tagged.empty() && !viewport_id
      && !blocked && added && active_route && output_format == DXGI_FORMAT_UNKNOWN,
      "destroyed chain retained state or destroyed the live host");
  ComPtr<ID3D12Device> device;
  Check(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "D3D12 device");
  D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = desc.Height = 64; desc.DepthOrArraySize = desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1;
  ComPtr<ID3D12Resource> texture;
  Check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture))), "capture resource");
  expected_output = texture.Get();
  sl::Resource resource{sl::ResourceType::eTex2d, texture.Get(), D3D12_RESOURCE_STATE_COMMON};
  sl::ResourceTag output{&resource, sl::kBufferTypeScalingOutputColor, sl::eValidUntilEvaluate};
  sl::ResourceTag hudless{&resource, sl::kBufferTypeHUDLessColor, sl::eOnlyValidNow};
  TestToken token, other; other.index = 8;
  const sl::ViewportHandle viewport{0};
  const sl::BaseStructure* inputs[] = {&viewport};
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  Check(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))), "capture allocator");
  Check(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))), "capture list");
  auto* command = reinterpret_cast<sl::CommandBuffer*>(list.Get());
  for (bool frame_first : {false, true}) {
    Setup(true);
    auto smaller_desc = desc;
    smaller_desc.Width = 32;
    ComPtr<ID3D12Resource> smaller;
    Check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &smaller_desc,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&smaller))), "global tag resource");
    sl::Resource global_resource{sl::ResourceType::eTex2d, smaller.Get(), D3D12_RESOURCE_STATE_COMMON};
    sl::ResourceTag global_output{&global_resource, sl::kBufferTypeScalingOutputColor, sl::eValidUntilEvaluate};
    if (frame_first) ObserveTags(&token, viewport, &output, 1);
    ObserveTags(nullptr, viewport, &global_output, 1);
    if (!frame_first) ObserveTags(&token, viewport, &output, 1);
    Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, token, inputs, 1, command) == sl::Result::eOk
        && captures == 1, "global tag replaced the current frame output");
  }
  SetupDrivingWithReflexBoost();
  MissingNgxInputs("missing test inputs");
  Check(restores == 1 && !driving, "missing NGX inputs retained the host Reflex override");
  driving = true;
  pending_disable = 0;
  MissingNgxInputs("pending FG disable");
  Check(restores == 1 && driving, "Reflex restored before pending FG disable was accepted");
  {
    testing::NgxParameters<> parameters;
    DirectX::XMFLOAT4X4 view{}, projection{};
    DirectX::XMStoreFloat4x4(&view, DirectX::XMMatrixIdentity());
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixPerspectiveFovLH(1.0471976f, 1.f, .1f, 1000.f));
    parameters.Set(NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX, static_cast<void*>(&view));
    parameters.Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(&projection));
    ngx_hooks::DlssFrame frame;
    frame.feature = NVSDK_NGX_Feature_RayReconstruction; frame.serial = 3;
    frame.snapshot.output = frame.render = {64, 64};
    frame.depth = frame.motion_vectors = texture.Get();
    frame.depth_region = frame.motion_region = {0, 0, 64, 64};
    const auto setup = [&](bool per_frame = true) {
      Setup(per_frame); ngx_constants = ngx_tags = 0; ngx_constants_result = sl::Result::eOk;
      expect_ngx = true;
      runtime.get_token = &NgxToken; runtime.set_constants = &NgxConstants;
    };
    const auto bridge = [&] { NgxEvaluate(list.Get(), frame, parameters); };
    {
      fg_submit = reinterpret_cast<void*>(&SubmitFg);
      addon::slfg::ObserveFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fg_submit);
      setup(); bridge(); pending.clear(); host_fg_enabled = driving = true;
      runtime.get_token = &NgxToken; marker = &Marker;
      const auto bad_depth = [&] { frame.depth = nullptr; bridge(); frame.depth = texture.Get(); };
      const auto start_off = fg_off_calls, start_retain = retained_calls;
      bad_depth(); bridge();
      Check(pending.size() == 2 && pending.front().gap && !pending.back().gap && last_ngx_constants.reset == sl::eTrue,
            "invalid NGX slot shifted render-ahead or reused camera history");
      AfterPresent(BeginQueuedPresent());
      Check(retaining_fg && !host_fg_enabled && driving && retained_calls == start_retain + 1,
            "transient NGX failure released resources or interpolated a bad frame");
      AfterPresent(BeginQueuedPresent());
      Check(host_fg_enabled && !retaining_fg && !empty_presents, "NGX did not resume on fresh inputs");
      for (int i = 0; i < 3; ++i) { bad_depth(); AfterPresent(BeginQueuedPresent()); }
      Check(!host_fg_enabled && !retaining_fg && !driving && fg_off_calls == start_off + 3
            && retained_calls == start_retain + 2, "persistent NGX gaps did not fully release retained resources");
      addon::slfg::BeforeShutdown(); addon::slfg::AfterShutdown();
    }
    {
      const auto original = frame;
      ngx_hooks::FeatureRecord record{};
      record.feature = NVSDK_NGX_Feature_SuperSampling;
      record.snapshot.render = {32, 16}; record.snapshot.output = {64, 64};
      record.snapshot.flags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
      testing::NgxParameters<> motion;
      motion.Set(NVSDK_NGX_Parameter_Depth, texture.Get());
      motion.Set(NVSDK_NGX_Parameter_MotionVectors, texture.Get());
      motion.Set(NVSDK_NGX_Parameter_MV_Scale_X, -32.f);
      motion.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 0.f);
      motion.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, .25f);
      motion.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, -.375f);
      const auto capture_motion = [&] {
        frame = ngx_hooks::CaptureDlssFrame(motion, nullptr, record);
        pending.clear(); bridge();
      };
      setup(); capture_motion();
      Check(ngx_tags == 1 && last_ngx_constants.mvecScale.x == -1.f && last_ngx_constants.mvecScale.y == 1.f / 16
          && last_ngx_constants.motionVectorsJittered == sl::eTrue && last_ngx_constants.jitterOffset.x == .25f
          && last_ngx_constants.jitterOffset.y == -.375f, "render MV scale, zero default or jitter convention changed");
      record.snapshot.render = {16, 16}; capture_motion();
      Check(ngx_tags == 2 && last_ngx_constants.reset == sl::eFalse && last_ngx_constants.mvecScale.x == -2.f,
            "dynamic resolution incorrectly reset history or used allocation width");
      record.snapshot.flags = 0; capture_motion();
      Check(ngx_tags == 3 && last_ngx_constants.reset == sl::eTrue && last_ngx_constants.mvecScale.x == -.5f
          && last_ngx_constants.motionVectorsJittered == sl::eFalse && last_ngx_constants.jitterOffset.y == -.375f,
          "display MV convention changed without reset or scaled render jitter");
      motion.Set(NVSDK_NGX_Parameter_MV_Scale_X, 32.f); capture_motion();
      Check(ngx_tags == 4 && last_ngx_constants.reset == sl::eTrue, "MV sign flip reused old motion");
      motion.Set(NVSDK_NGX_Parameter_MV_Scale_X, NAN); capture_motion();
      Check(frame.mv_scale_x == 1.f && pending.empty() && ngx_constants == 4 && ngx_tags == 4,
            "NR default hid invalid NGX motion scale from FG");
      motion.values.erase(NVSDK_NGX_Parameter_MV_Scale_X);
      motion.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, INFINITY); capture_motion();
      Check(ngx_constants == 4 && pending.empty(), "invalid jitter reached SL");
      motion.values.erase(NVSDK_NGX_Parameter_Jitter_Offset_Y); capture_motion();
      Check(ngx_constants == 5 && last_ngx_constants.reset == sl::eTrue, "bad motion left stale history");
      pending.clear(); frame.motion_region.width = 32; bridge();
      Check(ngx_constants == 5 && pending.empty(), "MV region disagreed with display-resolution flag");
      frame = original;
    }
    setup(); bridge(); pending.clear(); MissingFrame(); bridge();
    Check(ngx_constants == 2 && last_ngx_constants.reset == sl::eTrue, "one missing render carried menu history");
    pending.clear(); bridge();
    Check(ngx_constants == 3 && last_ngx_constants.reset == sl::eFalse, "menu history reset persisted");
    pending.clear(); view._41 = 500.f; bridge();
    Check(ngx_constants == 4 && last_ngx_constants.reset == sl::eTrue && last_ngx_constants.clipToPrevClip[2].x == 0,
          "teleport reused old camera");
    pending.clear(); bridge();
    Check(ngx_constants == 5 && last_ngx_constants.reset == sl::eFalse, "teleport permanently reset history");
    DirectX::XMStoreFloat4x4(&view, DirectX::XMMatrixIdentity());
    setup(); bridge(); pending.clear();
    DirectX::XMStoreFloat4x4(&view, DirectX::XMMatrixRotationY(DirectX::XM_PI)); bridge();
    Check(ngx_constants == 2 && last_ngx_constants.reset == sl::eTrue, "camera reversal reused history");
    DirectX::XMStoreFloat4x4(&view, DirectX::XMMatrixIdentity());
    {
      auto color_desc = desc;
      color_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      ComPtr<ID3D12Resource> color;
      Check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color_desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&color))), "NGX output texture");
      expected_output = frame.output = color.Get();
      frame.output_region = {0, 0, 64, 64};
      for (bool per_frame : {false, true}) {
        setup(per_frame); bridge();
        Check(captures == 1 && pending.size() == 1 && previous_ngx_camera->supplied_projection
            && previous_ngx_camera->has_view, "NGX RR output missing");
        setup(per_frame); addon::slfg::SetPanelFgOff(true); bridge();
        Check(!ngx_constants && !ngx_tags && !captures && pending.empty(), "panel Off still copied NGX inputs");
        addon::slfg::SetPanelFgOff(false); bridge();
        Check(captures == 1 && last_ngx_constants.reset == sl::eTrue, "NGX did not restart after panel Off");
        setup(per_frame); ObserveTags(nullptr, viewport, &hudless, 1); bridge();
        Check(!captures && pending.size() == 1, "NGX replaced a game HUD-less tag");
        setup(per_frame); output_format = DXGI_FORMAT_R16G16B16A16_FLOAT; bridge();
        Check(!captures && pending.size() == 1, "NGX accepted mismatched presentation format");
        setup(per_frame); frame.output_region.x = 1; bridge(); frame.output_region.x = 0;
        Check(!captures && pending.size() == 1, "NGX accepted an offset color region");
        setup(per_frame); frame.output_region.width = 32; bridge(); frame.output_region.width = 64;
        Check(!captures && pending.size() == 1, "NGX accepted a partial color region");
        setup(per_frame); ngx_color_result = sl::Result::eErrorInvalidState; bridge(); ngx_color_result = sl::Result::eOk;
        Check(captures == 1 && pending.size() == 1 && !blocked, "optional NGX color failure dropped FG");
        setup(per_frame); tag_result = sl::Result::eErrorInvalidState; bridge();
        Check(!captures && pending.empty(), "NGX color copied despite refused depth and motion");
      }
      frame.feature = NVSDK_NGX_Feature_SuperSampling;
      parameters.values.erase(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX);
      setup(); bridge();
      Check(captures == 1 && ngx_tags == 1 && pending.size() == 1 && !previous_ngx_camera->used_projection
            && last_ngx_constants.cameraMotionIncluded == sl::eTrue,
            "NGX SR color capture broke the matrix-free path");
      parameters.Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(&projection));
      frame.feature = NVSDK_NGX_Feature_RayReconstruction;
      setup(); frame.output = texture.Get(); bridge();
      Check(!captures && pending.size() == 1, "NGX assumed UAV state for an incompatible texture");
      frame.output = nullptr;
      expected_output = texture.Get();
    }
    {
      setup();
      Report("waiting for Reflex and PCL functions");
      bridge();
      Check(Status() == "waiting for Reflex and PCL functions", "capture success hid runtime waiting status");
      const std::string running = "FG options accepted; driving Reflex on the game's frame tokens";
      Report(running);
      pending.clear(); bridge(); Configure(true, {});
      Check(Status() == running && pending.size() == 1, "capture or unchanged settings reset the running route");
      pending.clear(); frame.depth = nullptr; bridge(); frame.depth = texture.Get();
      const auto failure = Status();
      Check(failure != running && pending.empty(), "missing depth did not pause the running route");
      bridge();
      Check(Status() == failure, "capture success cleared failure before runtime recovery");
      Report(running);
      Check(Status() == running, "runtime recovery retained stale failure");
      Configure(false, {}); Configure(true, {});
      const auto restarting = Status();
      bridge();
      Check(restarting != running && Status() == restarting, "capture success replaced restart status");
    }
    for (bool per_frame : {false, true}) {
      setup(per_frame); bridge();
      Check(ngx_constants == 1 && ngx_tags == 1 && pending.size() == 1 && queued_frames == 1, "direct NGX upscale never reached FG");
      Check(!streamline_inputs_seen && last_ngx_constants.reset == sl::eTrue, "NGX frame contaminated game input detection or history reset");
      Check(std::abs(last_ngx_constants.cameraNear - .1f) < .001f && std::abs(last_ngx_constants.cameraFar - 1000.f) < 2.f
          && std::abs(last_ngx_constants.mvecScale.x - 1.f/64) < .00001f, "NGX camera planes or motion scale wrong");
      pending.clear(); bridge();
      Check(pending.size() == 1 && last_ngx_constants.reset == sl::eFalse, "NGX next-frame history missing");
      if (per_frame) {
        const auto first = pending.front().index;
        bridge(); bridge();
        Check(pending.size() == 3 && pending.front().index == first && !blocked,
            "render-ahead NGX frames toggled FG or evicted the oldest token");
        Check(pending[1].index == first + 1 && pending[2].index == first + 2,
            "render-ahead NGX tokens were not ordered");
        pending.pop_front(); bridge();
        Check(pending.size() == 3 && pending.front().index == first + 1,
            "presentation did not free render-ahead capacity");
        bridge(); Check(!blocked && drain_presents == 4 && pending.empty(), "unsafe queue did not enter recovery");
        Check(!pending_disable, "queue overflow submitted Off without an active FG request");
        for (int i = 0; i < 4; ++i) {
          bridge(); Check(pending.empty(), "capture resumed during queue drain");
          AfterPresent(BeginQueuedPresent());
        }
        bridge(); Check(pending.size() == 1 && last_ngx_constants.reset == sl::eTrue,
                        "NGX overflow failed to recover cleanly");
      } else {
        bridge(); Check(drain_presents == 2 && pending.empty(), "legacy global tags allowed overlapping frames");
        AfterPresent(BeginQueuedPresent()); AfterPresent(BeginQueuedPresent());
        bridge(); Check(pending.size() == 1, "legacy global tags failed to recover");
      }
    }
    for (const auto feature : {sl::kFeatureDLSS, sl::kFeatureDLSS_RR}) {
      setup();
      nested_upscale = [&] { bridge(); };
      Check(Evaluate(&EvaluateBackend, feature, token, inputs, 1, command) == sl::Result::eOk
          && !ngx_constants && streamline_inputs_seen && pending.size() == 1,
          "successful SL upscale lost its token or duplicated nested NGX");
      bridge(); Check(!ngx_constants, "direct NGX duplicated an established SL route");
      setup(); nested_upscale = [&] { bridge(); }; evaluate_result = sl::Result::eErrorInvalidState;
      Check(Evaluate(&EvaluateBackend, feature, token, inputs, 1, command) == evaluate_result
          && !ngx_constants && !streamline_inputs_seen && pending.empty(), "failed SL evaluation claimed the input route");
      bridge(); Check(ngx_constants == 1 && pending.size() == 1, "failed SL evaluation blocked later direct NGX");
    }
    for (const auto feature : {NVSDK_NGX_Feature_SuperSampling, NVSDK_NGX_Feature_RayReconstruction}) {
      frame.feature = feature;
      setup(); bridge();
      sl::DLSSGOptions native_fg{}; native_fg.mode = sl::DLSSGMode::eOn;
      ObserveGameFgOptions(viewport, native_fg, sl::Result::eOk);
      bridge();
      Check(game_fg && ngx_constants == 1 && !streamline_inputs_seen && pending.empty(), "NGX bridge claimed native FG inputs");
      Configure(false, {});
      native_fg.mode = sl::DLSSGMode::eOff;
      ObserveGameFgOptions(viewport, native_fg, sl::Result::eOk);
      bridge(); Check(ngx_constants == 1 && pending.empty(), "disabled NGX bridge ran");
      Configure(true, {}); bridge();
      Check(!game_fg && !streamline_inputs_seen && pending.size() == 1 && ngx_constants == 2,
          "native FG on/off left added FG waiting without NGX inputs");
    }
    setup(); parameters.values.erase(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX); bridge();
    Check(ngx_constants == 1 && pending.size() == 1 && !previous_ngx_camera->used_projection
        && last_ngx_constants.cameraUp.y == 0 && last_ngx_constants.cameraFwd.z == 0, "matrix-free compatibility mode missing or scene-cut heuristic enabled");
    pending.clear(); bridge();
    Check(last_ngx_constants.reset == sl::eFalse, "compatibility camera reset every frame");
    pending.clear(); view._41 = 5.f; bridge();
    Check(last_ngx_constants.cameraPos.x == -5.f, "view-only position discarded");
    view._41 = 0;
    parameters.values.erase(NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(&projection));
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixPerspectiveFovLH(.72f, 1.f, .3f, 500.f));
    setup(); bridge();
    Check(ngx_constants == 1 && std::abs(last_ngx_constants.cameraFOV - .72f) < .001f
          && last_ngx_constants.cameraFwd.z == 0, "projection-only FOV lost");
    parameters.values.erase(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX);
    pending.clear(); bridge();
    Check(ngx_constants == 2 && std::abs(last_ngx_constants.cameraFOV - .72f) < .001f
          && last_ngx_constants.reset == sl::eFalse, "single projection dropout changed FOV");
    pending.clear(); bridge();
    Check(ngx_constants == 3 && last_ngx_constants.cameraFOV > 1.f && last_ngx_constants.reset == sl::eTrue,
          "stale projection reused indefinitely");
    parameters.Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(&projection));
    pending.clear(); bridge();
    parameters.values.erase(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX);
    pending.clear(); frame.reset = true; bridge(); frame.reset = false;
    Check(ngx_constants == 5 && last_ngx_constants.cameraFOV > 1.f, "projection leaked across a camera cut");
    parameters.Set(NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX, static_cast<void*>(&view));
    parameters.Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(&projection));
    setup();
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixPerspectiveFovRH(1.0471976f, 1.f, 1000.f, .1f));
    frame.snapshot.flags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    bridge();
    Check(pending.size() == 1 && last_ngx_constants.depthInverted == sl::eTrue
        && last_ngx_constants.cameraFwd.z == -1.f && std::abs(last_ngx_constants.cameraNear - .1f) < .001f,
        "right-handed reversed-depth projection decoded incorrectly");
    frame.snapshot.flags = 0;
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixPerspectiveFovLH(1.0471976f, 1.f, .1f, 1000.f));
    setup(); bridge();
    pending.clear();
    frame.reset = true;
    view._41 = 123.5f;
    bridge();
    Check(ngx_constants == 2 && last_ngx_constants.reset == sl::eTrue
        && last_ngx_constants.clipToPrevClip[3].x == 0 && last_ngx_constants.prevClipToClip[3].x == 0
        && last_ngx_constants.clipToPrevClip[0].x == 1 && last_ngx_constants.prevClipToClip[0].x == 1,
        "reset carried previous camera motion");
    view._41 = 0;
    frame.reset = false;
    // A quarter-unit pan must reproject identically near and far from the origin.
    for (float origin : {0.f, 1000000.f}) {
      setup();
      view._41 = origin; view._43 = -origin; bridge();
      pending.clear(); view._41 += .25f; bridge();
      const float offset = -.25f * projection._11 / projection._43;
      Check(ngx_constants == 2 && last_ngx_constants.reset == sl::eFalse
          && std::abs(last_ngx_constants.clipToPrevClip[2].x - offset) < .0001f
          && std::abs(last_ngx_constants.prevClipToClip[2].x + offset) < .0001f,
          "world translation corrupted small camera motion");
    }
    view._41 = view._43 = 0;
    setup(); bridge(); pending.clear();
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixPerspectiveFovRH(1.0471976f, 1.f, .1f, 1000.f));
    bridge();
    Check(ngx_constants == 2 && last_ngx_constants.reset == sl::eTrue && last_ngx_constants.cameraFwd.z == -1.f,
          "projection handedness change reused history");
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixPerspectiveFovLH(1.0471976f, 1.f, .1f, 1000.f));
    setup(); view._41 = NAN; bridge(); view._41 = 0;
    Check(!ngx_constants && pending.empty(), "invalid view position accepted");
    setup(); auto saved_projection = projection; projection = {}; bridge();
    Check(!ngx_constants && pending.empty(), "singular projection accepted"); projection = saved_projection;
    setup(); frame.motion_region.width = 65; bridge(); Check(pending.empty(), "out-of-range motion subrect accepted"); frame.motion_region.width = 64;
    setup(); ngx_constants_result = sl::Result::eErrorInvalidState; bridge();
    Check(!ngx_tags && pending.empty(), "refused constants queued a frame");
    setup(); frame.feature = NVSDK_NGX_Feature_FrameGeneration; bridge(); Check(!ngx_constants, "FG evaluate recursively fed NGX bridge");
  }
  const auto evaluate = [&] { return Evaluate(&EvaluateBackend, sl::kFeatureDLSS, token, inputs, 1, command); };
  {
    sl::ResourceTag post{&resource, sl::kBufferTypeColorAfterDepthOfField, sl::eOnlyValidNow};
    const auto upgrade = [&] { ObserveTags(&token, viewport, &post, 1, command); };
    Setup(true); upgrade();
    Check(!captures && !viewport_id, "pre-SR post effect claimed viewport");
    ObserveTags(&token, viewport, &output, 1);
    Check(evaluate() == sl::Result::eOk && captures == 1, "missing fallback");
    ObserveTags(&other, viewport, &post, 1, command);
    ObserveTags(&token, viewport, &post, 1);
    post.extent = {0,0,32,64}; upgrade(); post.extent = {};
    Check(captures == 1, "invalid post effect replaced SR");
    upgrade(); upgrade();
    Check(captures == 2 && pending.size() == 1, "late post effect not captured exactly once");
    Setup(true); evaluate();
    auto stable = post;
    stable.lifecycle = expected_color_lifetime = sl::eValidUntilPresent;
    ObserveTags(&token, viewport, &stable, 1);
    Check(captures == 1 && pending.front().color == SceneColor::Final, "persistent post-DOF color required a copy list");
    Setup(true);
    const sl::BaseStructure* native[] = {&viewport, &hudless};
    Evaluate(&EvaluateBackend, sl::kFeatureDLSS, token, native, 2, command);
    upgrade(); Check(!captures, "post effect replaced native per-call color");
    Setup(true); evaluate(); ObserveTags(&token, viewport, &hudless, 1); upgrade();
    Check(!captures, "post effect replaced late native color");
    Setup(false); evaluate(); upgrade();
    Check(!captures, "legacy post effect captured without frame identity");
    sl::ResourceTag mixed[] = {{&resource, sl::kBufferTypeColorAfterFog, sl::eOnlyValidNow},
                               {nullptr, sl::kBufferTypeColorAfterParticles, sl::eOnlyValidNow}};
    Setup(true); evaluate(); ObserveTags(&token, viewport, mixed, 2, command);
    Check(captures == 1 && pending.front().color == SceneColor::Fallback, "particle clear discarded valid fog");
    mixed[1].type = sl::kBufferTypeColorAfterFog;
    Setup(true); evaluate(); ObserveTags(&token, viewport, mixed, 2, command);
    Check(!captures, "fog clear resurrected earlier fog");
    for (auto type : {sl::kBufferTypeColorAfterFog, sl::kBufferTypeColorAfterParticles, sl::kBufferTypeColorAfterTransparency}) {
      sl::ResourceTag scene{&resource, type, sl::eOnlyValidNow};
      const auto fill = [&] { ObserveTags(&token, viewport, &scene, 1, command); };
      Setup(true); fill(); evaluate(); fill(); fill();
      Check(captures == 1 && pending.front().color == SceneColor::Fallback, "missing or duplicate fallback scene");
      upgrade(); fill();
      Check(captures == 2 && pending.front().color == SceneColor::Final, "post-DOF did not take priority");
      Setup(true); ObserveTags(&token, viewport, &output, 1); evaluate(); fill();
      Check(captures == 1 && pending.front().color == SceneColor::Fallback, "scene displaced valid SR output");
      Setup(true); ObserveTags(&token, viewport, &hudless, 1); evaluate(); fill();
      Check(!captures, "scene replaced native HUD-less input");
      Setup(true); evaluate(); tag_result = sl::Result::eErrorInvalidState; upgrade();
      tag_result = sl::Result::eOk; fill();
      Check(captures == 2 && pending.front().color == SceneColor::Fallback, "rejected upgrade locked missing color");
    }
    Setup(true); evaluate();
    sl::ResourceTag backbuffer{&resource, sl::kBufferTypeBackbuffer, sl::eValidUntilPresent};
    ObserveTags(&token, viewport, &backbuffer, 1, command);
    Check(!captures, "backbuffer with potential UI became HUD-less input");
  }
  fg_submit = reinterpret_cast<void*>(&SubmitFg);
  addon::slfg::ObserveFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fg_submit);
  Setup(true); game_reflex_enabled = true; game_marker = marker = &Marker;
  submitted_markers.clear();
  GameMarker(sl::PCLMarker::ePresentStart, token);
  Check(!BeginReflexPresentation({7, 0}) && host_fg_enabled && !presentation.active && submitted_markers.size() == 1,
        "late synthetic markers were inserted inside a native Present pair");
  GameMarker(sl::PCLMarker::ePresentEnd, token);
  Check(submitted_markers.size() == 2, "native Present pair was duplicated");
  Setup(true); game_marker = &Marker;
  TestToken ahead;
  for (uint32_t id = 1; id <= 9; ++id) {
    ahead.index = id;
    GameMarker(sl::PCLMarker::eSimulationStart, ahead);
  }
  Check(!FindMarkers(1) && FindMarkers(8) && FindMarkers(9), "marker history overflow lost recent frames");
  Setup(true); runtime.get_token = &NgxToken; driving = true; game_marker = marker = &Marker;
  submitted_markers.clear();
  // A later native marker cannot be followed by a synthetic earlier marker.
  GameMarker(sl::PCLMarker::eRenderSubmitEnd, token);
  Check(BeginReflexPresentation({7, 0}) && host_fg_enabled && submitted_markers.size() == 2
        && submitted_markers.back() == sl::PCLMarker::ePresentStart,
        "incomplete native marker prefix was backfilled out of order");
  AfterPresent(true);
  Check(submitted_markers.size() == 3 && submitted_markers.back() == sl::PCLMarker::ePresentEnd,
        "host did not close Present after native render submit");
  for (unsigned game_markers_sent : {0u, 2u, 5u}) {
    Setup(true);
    runtime.get_token = &NgxToken;
    driving = true;
    game_reflex_enabled = game_markers_sent != 0;
    const bool complete = game_markers_sent == 5;
    game_marker = marker = &Marker;
    submitted_markers.clear();
    if (game_reflex_enabled) GameMarker(sl::PCLMarker::eSimulationStart, token);
    Check(evaluate() == sl::Result::eOk && pending.size() == 1 && submitted_markers.size() == unsigned(game_reflex_enabled),
          "Evaluate submitted markers before the game finished the frame");
    if (game_reflex_enabled) GameMarker(sl::PCLMarker::eSimulationEnd, token);
    if (complete) {
      GameMarker(sl::PCLMarker::eRenderSubmitStart, token);
      GameMarker(sl::PCLMarker::eRenderSubmitEnd, token);
      GameMarker(sl::PCLMarker::ePresentStart, token);
    }
    const bool marked = BeginReflexPresentation(pending.front());
    Check(host_fg_enabled && marked == !complete && driving == !complete && presentation.active == marked,
          "first frame ignored the game's actual Reflex coverage");
    Check(submitted_markers.size() == 5 && submitted_markers.back() == sl::PCLMarker::ePresentStart,
          "Reflex markers were duplicated or skipped");
    AfterPresent(marked);
    Check(!presentation.active && submitted_markers.size() == (complete ? 5u : 6u)
          && (complete || submitted_markers.back() == sl::PCLMarker::ePresentEnd), "incorrect PresentEnd ownership");
  }
  addon::slfg::BeforeShutdown(); addon::slfg::AfterShutdown();
  for (bool per_frame : {false, true}) {
    const auto observe = [&](const sl::ResourceTag& tag) { ObserveTags(per_frame ? &token : nullptr, viewport, &tag, 1); };
    Setup(per_frame); addon::slfg::SetPanelFgOff(true); observe(output);
    Check(evaluate() == sl::Result::eOk && !captures && pending.empty() && tagged.empty(), "panel Off still captured SR");
    addon::slfg::SetPanelFgOff(false);
    auto stable = output;
    stable.lifecycle = expected_color_lifetime = sl::eValidUntilPresent;
    observe(stable);
    Check(evaluate() == sl::Result::eOk && captures == 1, "persistent SR output copied or skipped");
    Setup(per_frame); observe(stable);
    const sl::BaseStructure* temporary[] = {&viewport, &output};
    Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, token, temporary, 2, command) == sl::Result::eOk
          && captures == 1, "per-call temporary output inherited global lifetime");
    Setup(per_frame); Configure(false, {}); observe(output);
    Check(tagged.empty() && !viewport_id, "disabled route retained game textures or selected a viewport");
    Configure(true, {});
    Check(evaluate() == sl::Result::eOk && !captures, "live enable reused a disabled frame's output");
    Setup(per_frame); observe(output);
    Check(evaluate() == sl::Result::eOk && captures == 1, "valid SR output was not captured");
    Check(pending.size() == 1 && pending.front().index == 7 && queued_frames == 1, "incorrect upscale frame identity or count");
    captures = 0;
    Check(evaluate() == sl::Result::eOk && !captures, "expired evaluate-lifetime output reused");
    Check(pending.size() == 1 && queued_frames == 1, "repeated successful evaluate duplicated a token");
    Setup(per_frame); observe(output); observe(hudless);
    Check(evaluate() == sl::Result::eOk && !captures, "game HUD-less tag overwritten");
    Setup(per_frame); observe(output); observe(hudless);
    auto clear_hud = hudless;
    clear_hud.resource = nullptr;
    ObserveTags(&token, viewport, &clear_hud, 1);
    Check(evaluate() == sl::Result::eOk && captures == 1, "frame HUD-less clear ignored");
    Setup(per_frame); observe(output); observe(hudless);
    const sl::BaseStructure* cleared_inputs[] = {&viewport, &clear_hud};
    Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, token, cleared_inputs, 2, command) == sl::Result::eOk
        && captures == 1, "per-call HUD-less clear ignored");
    Setup(per_frame); observe(output); observe(hudless);
    nested_upscale = [&] { observe(clear_hud); };
    Check(evaluate() == sl::Result::eOk && captures == 1, "late HUD-less clear ignored");
    Setup(per_frame);
    auto partial = output; partial.extent.width = 64;
    observe(partial);
    Check(evaluate() == sl::Result::eOk && !captures, "partial extent treated as a full texture");
    Setup(per_frame);
    sl::ResourceTag unrelated{&resource, sl::kBufferTypeDepth, sl::eOnlyValidNow};
    ObserveTags(nullptr, sl::ViewportHandle{1}, &unrelated, 1);
    Check(!viewport_id && tagged.empty(), "unrelated tag claimed the SR viewport");
    observe(output);
    Check(evaluate() == sl::Result::eOk && captures == 1 && !blocked, "unrelated tag blocked SR");
    Setup(per_frame); observe(output); late_game_tag = true;
    Check(evaluate() == sl::Result::eOk && !captures, "late game HUD-less tag overwritten");
    Setup(per_frame); observe(output); evaluate_result = sl::Result::eErrorInvalidState;
    Check(evaluate() == evaluate_result && !captures && pending.empty(), "failed SR evaluation captured, queued or error changed");
    Setup(per_frame); observe(output); tag_result = sl::Result::eErrorInvalidState;
    Check(evaluate() == sl::Result::eOk && captures == 1, "optional tagging failure changed SR result");
    Check(Status() == "HUD-less capture failed: Streamline rejected the color tag", "HUD-less capture failure hidden");
    Setup(per_frame); observe(output); invalidate = true;
    Check(evaluate() == sl::Result::eOk && !captures, "capture survived a generation change");
    Setup(per_frame); observe(output); output_width = 32;
    Check(evaluate() == sl::Result::eOk && !captures, "incompatible presentation captured");
    Check(Status() == "SR output does not match presentation; game-provided HUD-less tags required",
          "incompatible HUD-less output warning hidden");
    Setup(per_frame); auto transient = output; transient.lifecycle = sl::eOnlyValidNow; observe(transient);
    Check(evaluate() == sl::Result::eOk && !captures, "transient game resource retained");
    Setup(per_frame); resource.state = UINT32_MAX; observe(output); resource.state = D3D12_RESOURCE_STATE_COMMON;
    Check(evaluate() == sl::Result::eOk && !captures, "unknown resource state accepted");
    Setup(per_frame); observe(output);
    Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS_RR, token, inputs, 1, command) == sl::Result::eOk
        && captures == 1 && pending.size() == 1, "RR output/frame identity did not enter FG path");
  }
  Setup(true);
  Check(evaluate() == sl::Result::eOk, "SL route setup failed");

  captures = 0;
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, other, inputs, 1, command) == sl::Result::eOk, "render ahead evaluate failed");
  Check(pending.size() == 2 && pending.front().index == 7, "Streamline render-ahead discarded oldest frame");
  Check(evaluate() == sl::Result::eOk && pending.size() == 2 && queued_frames == 2 && !blocked,
        "interleaved duplicate token consumed render-ahead capacity");
  TestToken third; third.index = 9;
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, third, inputs, 1, command) == sl::Result::eOk, "third evaluate failed");
  Check(pending.size() == 3 && !blocked, "Streamline frame-based queue rejected safe render-ahead");
  third.index = 10;
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, third, inputs, 1, command) == sl::Result::eOk, "fourth evaluate failed");
  Check(!blocked && drain_presents == 4 && pending.empty(), "Streamline frame-based queue ignored unsafe render-ahead");
  for (int i = 0; i < 4; ++i) AfterPresent(BeginQueuedPresent());
  Check(CanCapture() && streamline_inputs_seen && evaluate() == sl::Result::eOk && pending.size() == 1,
        "SL overflow failed to resume on a fresh evaluation");
  Setup(true);
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS_G, token, inputs, 1, command) == sl::Result::eOk
      && pending.empty(), "FG evaluation was mistaken for a rendered upscale frame");
  Setup(true); ObserveTags(&other, viewport, &output, 1);
  Check(evaluate() == sl::Result::eOk && !captures, "different frame output captured");
  Setup(true); ObserveTags(nullptr, viewport, &output, 1);
  ObserveTags(&other, viewport, &hudless, 1);
  MissingFrame();
  Check(tagged.size() == 1 && tagged.front().frame == other.index && evaluate() == sl::Result::eOk && !captures,
        "empty Present retained global output or discarded a future frame tag");
  Setup(true); ObserveTags(nullptr, viewport, &output, 1);
  auto removed = output;
  removed.resource = nullptr;
  ObserveTags(&token, viewport, &removed, 1);
  Check(evaluate() == sl::Result::eOk && !captures, "cleared frame output fell back to a stale global texture");
  Setup(true); ObserveTags(&token, viewport, &output, 1);
  ObserveTags(&token, sl::ViewportHandle{1}, &output, 1);
  Check(blocked && evaluate() == sl::Result::eOk && !captures, "multiple viewports did not pause FG");
  Check(!AddedFrameGeneration(), "blocked route allowed provider adoption");
  SetupDrivingWithReflexBoost();
  sl::DLSSGOptions fg{};
  fg.mode = sl::DLSSGMode::eOn;
  fg_result = sl::Result::eErrorInvalidState;
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(!game_fg && driving && !restores, "refused game FG took ownership");
  fg_result = sl::Result::eOk;
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(game_fg && !driving && restores == 1, "native FG takeover retained synthetic Reflex settings");

  Check(evaluate() == sl::Result::eOk && pending.empty(), "host queued frames while native FG was on");
  fg.mode = sl::DLSSGMode::eOff;
  GameFgOptions(sl::ViewportHandle{1}, fg, &SubmitFg);
  Check(game_fg, "another viewport's Off released active game FG");
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(!game_fg, "accepted game Off did not release ownership");
  Check(evaluate() == sl::Result::eOk, "SL did not resume after native FG Off");
  Check(pending.size() == 1, "host did not resume after game Off");
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(pending.size() == 1, "repeated game Off cleared pending host frames");
  fg.mode = sl::DLSSGMode::eAuto;
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(game_fg && pending.empty(), "game Auto did not reclaim ownership");
  fg.mode = sl::DLSSGMode::eOff;
  fg.structVersion = 99;
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(game_fg, "unknown options ABI released ownership");
  fg.structVersion = sl::kStructVersion1;
  Shutdown();
  fg.mode = sl::DLSSGMode::eOn;
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(!game_fg, "stale FG wrapper reclaimed ownership after shutdown");
  Setup(true);
  waiting_game_fg = true;

  Check(evaluate() == sl::Result::eOk && pending.empty(), "host ran before the game's initial FG state was known");
  fg.mode = sl::DLSSGMode::eOff;
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(evaluate() == sl::Result::eOk, "SL did not resume after initial FG Off");
  Check(!waiting_game_fg && pending.size() == 1, "initial accepted Off did not enable host route");
  fg.mode = static_cast<sl::DLSSGMode>(99);
  GameFgOptions(viewport, fg, &SubmitFg);

  Check(waiting_game_fg && pending.empty(), "unknown accepted mode did not pause host FG");
  fg.mode = sl::DLSSGMode::eOff;
  GameFgOptions(viewport, fg, &SubmitFg);
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, other, inputs, 1, command) == sl::Result::eOk,
      "SL did not resume after unknown FG mode followed by Off");
  Check(!waiting_game_fg && pending.size() == 1, "valid Off did not recover from unknown mode");
  Setup(true);
  detect_game_fg = waiting_game_fg = true;
  const auto now = std::chrono::steady_clock::now();
  ngx_hooks::FrameGenDetector detector;
  Check(!detector.HasRecentSamples(), "empty cadence detector provided inactive evidence");
  for (unsigned i = 0; i < 24; ++i) {
    const auto time = now + std::chrono::milliseconds(16 * i);
    detector.OnMainEvaluate(time);
    detector.OnPresent(time);
    detector.Update(time, 0);
  }
  Check(detector.HasRecentSamples() && !detector.ObservedState().active,
        "panel detector did not establish real single-frame samples");
  detector.Update(now + std::chrono::seconds(2), 0);
  Check(!detector.HasRecentSamples(), "stale cadence samples remained reliable");
  ObserveFrameGeneration(false, false, now);
  ObserveFrameGeneration(false, false, now + std::chrono::seconds(10));
  Check(waiting_game_fg, "missing detector evidence enabled host FG");
  ObserveFrameGeneration(false, true, now + std::chrono::seconds(11));
  ObserveFrameGeneration(false, true, now + std::chrono::seconds(13));
  Check(waiting_game_fg, "inactive detector released before settling");
  ObserveFrameGeneration(true, true, now + std::chrono::seconds(14));
  Check(game_fg && !waiting_game_fg, "panel detector missed native active FG");
  ObserveFrameGeneration(false, true, now + std::chrono::seconds(15));
  ObserveFrameGeneration(false, true, now + std::chrono::seconds(18));
  Check(!game_fg && !waiting_game_fg, "stable panel Off did not unblock missing game packet");
  fg_submit = reinterpret_cast<void*>(&SubmitFg);
  addon::slfg::ObserveFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fg_submit);
  Check(RequestFg(viewport, true), "could not activate FG for detector regression");
  ObserveFrameGeneration(true, true, now + std::chrono::seconds(19));
  Check(host_fg_enabled && !game_fg, "host-generated NGX/cadence evidence was mistaken for game FG");
  Check(RequestFg(viewport, false), "host Off failed");
  ObserveFrameGeneration(true, true, now + std::chrono::seconds(19));
  Check(!GameOwnsFrameGeneration(), "residual host cadence disabled the panel");
  Check(RequestFg(viewport, true), "host restart failed");
  fg.mode = sl::DLSSGMode::eOn;
  ObserveGameFgOptions(viewport, fg, sl::Result::eWarnOutOfVRAM);
  Check(game_fg, "direct provider accepted warning did not reclaim game ownership");
  fg.mode = sl::DLSSGMode::eOff;
  ObserveGameFgOptions(viewport, fg, sl::Result::eOk);
  Check(!game_fg, "direct provider Off did not release ownership");
  ObserveFrameGeneration(true, true, now + std::chrono::seconds(20));
  Check(!game_fg, "detector overrode an explicit game Off");
  ObserveFrameGeneration(true, true, now + std::chrono::seconds(24));
  Check(GameOwnsFrameGeneration() && !CanDrive(), "sustained native FG after Off failed to block added FG");
  Setup(true);
  wanted = added = active_route = false;
  ObserveFrameGeneration(true, true, now);
  Check(GameOwnsFrameGeneration(), "inactive added route missed native FG");
  ObserveFrameGeneration(false, true, now + std::chrono::seconds(1));
  ObserveFrameGeneration(false, true, now + std::chrono::seconds(4));
  Check(!GameOwnsFrameGeneration(), "stable inactive samples did not unlock added FG");
  fg.mode = sl::DLSSGMode::eOn;
  ObserveGameFgOptions(viewport, fg, sl::Result::eOk);
  Check(GameOwnsFrameGeneration(), "inactive route missed accepted game On");
  fg.mode = sl::DLSSGMode::eOff;
  ObserveGameFgOptions(viewport, fg, sl::Result::eOk);
  Check(!GameOwnsFrameGeneration(), "inactive route missed accepted game Off");
  Setup(true);
  viewport_id = 0;
  last_queued = 6;
  slept = 7;
  BeforeResize();
  Check(evaluate() == sl::Result::eOk, "SL evaluation failed after resize");
  Check(pending.empty(), "resize reenabled FG on its Off token");
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, other, inputs, 1, command) == sl::Result::eOk,
      "SL evaluation failed on the next resize frame");
  Check(pending.size() == 1 && pending.front().index == 8, "resize did not resume on the next distinct frame");
  Shutdown();
  std::cout << "PASS SR capture: both tagging APIs, ownership, lifetime, frame/viewport isolation, errors and invalidation\n";
}
}  // namespace
}  // namespace nexus::fg_host
int main() {
  try { nexus::fg_host::Run(); return 0; }
  catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << "\n"; return 1; }
}
