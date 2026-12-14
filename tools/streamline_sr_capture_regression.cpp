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
bool expected_frame_tags = false, late_game_tag = false, invalidate = false;
sl::Result evaluate_result = sl::Result::eOk, tag_result = sl::Result::eOk;
ID3D12Resource* expected_output = nullptr;
unsigned restores = 0;
sl::Result fg_result = sl::Result::eOk;
unsigned fg_off_calls = 0;
TestToken ngx_token;
bool expect_ngx = false;
unsigned ngx_constants = 0, ngx_tags = 0;
sl::Result ngx_color_result = sl::Result::eOk;
unsigned sleep_calls = 0;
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
  Check(own_tag && command && uint32_t(viewport) == 0, "capture lost command list, viewport or tag scope");
  if (count == 1) {
    Check(tags->type == sl::kBufferTypeHUDLessColor && tags->lifecycle == sl::eOnlyValidNow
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
sl::Result SubmitFg(const sl::ViewportHandle&, const sl::DLSSGOptions& options) {
  if (options.mode == sl::DLSSGMode::eOff) ++fg_off_calls;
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
void Run() {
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
    Setup(true); driving = true; streamline_inputs_seen = test.game_inputs; explicit_tokens = test.token_style;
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
  Setup(true); sleep_calls = 0;
  void* sleep_function = reinterpret_cast<void*>(&Sleep);
  ObserveFunction(sl::kFeatureReflex, "slReflexSleep", sleep_function);
  Check(sleep_function == reinterpret_cast<void*>(&GameSleep), "native Reflex sleep was not observed");
  Check(reinterpret_cast<PFun_slReflexSleep*>(sleep_function)(ngx_token) == sl::Result::eOk
      && sleep_calls == 1 && game_sleep_seen, "native Reflex sleep was not forwarded exactly once");
  Setup(true); driving = true; streamline_inputs_seen = true; explicit_tokens = 1;
  runtime.get_token = &NgxToken; marker = &Marker; reflex_sleep = &Sleep;
  during_sleep = [] { ClearFrames(); };
  presentation = {7, epoch, true}; AfterPresent(true);
  Check(!slept, "reset during Reflex wait marked an obsolete frame");
  during_sleep = {};
  for (bool game_wait : {false, true}) {
    Setup(true); driving = true; streamline_inputs_seen = true; explicit_tokens = 1;
    runtime.get_token = &NgxToken; marker = game_marker = &Marker; reflex_sleep = game_sleep = &Sleep;
    std::promise<void> entered, release, closing;
    auto released = release.get_future().share();
    during_sleep = [&] { entered.set_value(); released.wait(); };
    auto sleeping = std::async(std::launch::async, [&] {
      if (game_wait) GameSleep(ngx_token);
      else { presentation = {7, epoch, true}; AfterPresent(true); }
    });
    entered.get_future().wait();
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
  fg_result = sl::Result::eOk;
  restores = 0;
  addon::slfg::BeforeShutdown(); addon::slfg::AfterShutdown();
  Setup(true);
  auto* old_chain = reinterpret_cast<IDXGISwapChain*>(uintptr_t{1});
  presentation_chain = old_chain; presentation_device = reinterpret_cast<ID3D12Device*>(uintptr_t{2});
  pending.push_back({7, 0}); viewport_id = 0; blocked = true;
  ForgetSwapchain(reinterpret_cast<IDXGISwapChain*>(uintptr_t{3}));
  Check(presentation_chain == old_chain && !pending.empty(), "unrelated chain destruction reset primary");
  ForgetSwapchain(old_chain);
  Check(!presentation_chain && !presentation_device && pending.empty() && tagged.empty() && !viewport_id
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
  Setup(true);
  driving = true;
  reflex_options = &RestoreOptions;
  last_game_options = sl::ReflexOptions{};
  last_game_options->mode = sl::ReflexMode::eLowLatencyWithBoost;
  restores = 0;
  MissingNgxInputs("missing test inputs");
  Check(restores == 1 && !driving, "missing NGX inputs retained the host Reflex override");
  driving = true;
  pending_disable = 0;
  MissingNgxInputs("pending FG disable");
  Check(restores == 1 && driving, "Reflex restored before pending FG disable was accepted");
  restores = 0;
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
      auto color_desc = desc;
      color_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      ComPtr<ID3D12Resource> color;
      Check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color_desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&color))), "NGX output texture");
      expected_output = frame.output = color.Get();
      frame.output_region = {0, 0, 64, 64};
      for (bool per_frame : {false, true}) {
        setup(per_frame); bridge();
        Check(captures == 1 && pending.size() == 1 && !previous_ngx_camera->approximate, "NGX RR output missing");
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
      Check(captures == 1 && ngx_tags == 1 && pending.size() == 1 && previous_ngx_camera->approximate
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
        bridge(); Check(blocked && pending.empty(), "unsafe queue did not stop once");
        Check(!pending_disable, "queue overflow submitted Off without an active FG request");
        Configure(false, {}); Configure(true, {});
        bridge(); Check(!blocked && pending.size() == 1, "live re-enable retained the queue failure latch");
      } else {
        bridge(); Check(blocked && pending.empty(), "legacy global tags allowed overlapping frames");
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
    Check(ngx_constants == 1 && pending.size() == 1 && previous_ngx_camera->approximate
        && last_ngx_constants.cameraUp.y == 0 && last_ngx_constants.cameraFwd.z == 0, "matrix-free compatibility mode missing or scene-cut heuristic enabled");
    pending.clear(); bridge();
    Check(last_ngx_constants.reset == sl::eFalse, "compatibility camera reset every frame");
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
    setup(); auto saved_projection = projection; projection = {}; bridge();
    Check(!ngx_constants && pending.empty(), "singular projection accepted"); projection = saved_projection;
    setup(); frame.motion_region.width = 65; bridge(); Check(pending.empty(), "out-of-range motion subrect accepted"); frame.motion_region.width = 64;
    setup(); ngx_constants_result = sl::Result::eErrorInvalidState; bridge();
    Check(!ngx_tags && pending.empty(), "refused constants queued a frame");
    setup(); frame.feature = NVSDK_NGX_Feature_FrameGeneration; bridge(); Check(!ngx_constants, "FG evaluate recursively fed NGX bridge");
  }
  const auto evaluate = [&] { return Evaluate(&EvaluateBackend, sl::kFeatureDLSS, token, inputs, 1, command); };
  fg_submit = reinterpret_cast<void*>(&SubmitFg);
  addon::slfg::ObserveFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fg_submit);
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
  TestToken third; third.index = 9;
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, third, inputs, 1, command) == sl::Result::eOk, "third evaluate failed");
  Check(pending.size() == 3 && !blocked, "Streamline frame-based queue rejected safe render-ahead");
  third.index = 10;
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS, third, inputs, 1, command) == sl::Result::eOk, "fourth evaluate failed");
  Check(blocked && pending.empty(), "Streamline frame-based queue ignored unsafe render-ahead");
  Setup(true);
  Check(Evaluate(&EvaluateBackend, sl::kFeatureDLSS_G, token, inputs, 1, command) == sl::Result::eOk
      && pending.empty(), "FG evaluation was mistaken for a rendered upscale frame");
  Setup(true); ObserveTags(&other, viewport, &output, 1);
  Check(evaluate() == sl::Result::eOk && !captures, "different frame output captured");
  Setup(true); ObserveTags(nullptr, viewport, &output, 1);
  auto removed = output;
  removed.resource = nullptr;
  ObserveTags(&token, viewport, &removed, 1);
  Check(evaluate() == sl::Result::eOk && !captures, "cleared frame output fell back to a stale global texture");
  Setup(true); ObserveTags(&token, viewport, &output, 1);
  ObserveTags(&token, sl::ViewportHandle{1}, &output, 1);
  Check(blocked && evaluate() == sl::Result::eOk && !captures, "multiple viewports did not pause FG");
  Check(!AddedFrameGeneration(), "blocked route allowed provider adoption");
  Setup(true);
  driving = true;
  reflex_options = &RestoreOptions;
  last_game_options = sl::ReflexOptions{};
  last_game_options->mode = sl::ReflexMode::eLowLatencyWithBoost;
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
