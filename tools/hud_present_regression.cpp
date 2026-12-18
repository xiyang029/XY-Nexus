#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <DirectXPackedVector.h>
#include <sl_core_types.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

#include "addon/hud_present_d3d12.hpp"
#include "addon/hud_copy_scope.hpp"
#include "addon/device_context.hpp"
#include "addon/before_fg_device.hpp"
#include "addon/frame_trigger.hpp"
#include "testing/identity_host.hpp"
#include "testing/hud_gpu_timing.hpp"
#include "native_nr_test_gpu.hpp"

using Microsoft::WRL::ComPtr;
using namespace nexus;

namespace {
using native_nr_test::Check;
using native_nr_test::Hr;
using native_nr_test::Barrier;

void HudSettling() {
  addon::HudSettle settle;
  for (unsigned invalid = static_cast<unsigned>(addon::HudReason::CORRECTION_OFF);
       invalid < static_cast<unsigned>(addon::HudReason::COUNT); ++invalid) {
    for (unsigned frame = 1u; frame <= 100u; ++frame)
      Check(settle.Admit(addon::HudReason::USABLE) == (frame >= addon::HUD_SETTLE_PRESENTS), "HUD eight-frame wait or saturation failed");
    Check(!settle.Admit(static_cast<addon::HudReason>(invalid)), "invalid HUD reason did not restart the wait");
  }
  using R = addon::HudReason;
  for (const auto reason : {R::NOT_TAGGED, R::NO_OPACITY, R::MORE_THAN_ONE_FRAME, R::NO_FREE_IMAGE, R::FORMAT, R::CORRECTION_OFF}) {
    addon::HudSettle gate;
    for (unsigned i = 1; i < 2 * addon::HUD_SETTLE_PRESENTS; ++i) {
      const bool ready = gate.Admit(R::USABLE);
      Check(ready == (i >= addon::HUD_SETTLE_PRESENTS), "initial wait changed");
      gate.Finish(ready ? R::USABLE : R::SETTLING, ready);
    }
    const bool transient = reason != R::FORMAT && reason != R::CORRECTION_OFF;
    Check(!gate.Admit(reason), "invalid input admitted");
    Check(gate.Finish(reason, false) == transient, "incorrect recovery policy");
    Check(gate.Admit(R::USABLE) == transient, "unexpected recovery delay");
    gate.Finish(transient ? R::USABLE : R::SETTLING, transient);
    Check(!gate.Admit(R::NOT_TAGGED) && !gate.Finish(R::NOT_TAGGED, false) && !gate.Admit(R::USABLE),
          "repeated dropouts bypassed settling");
  }
  std::cout << "PASS HUD startup, isolated dropout recovery and repeated dropout protection\n";
}

void Policy() {
  addon::TakeResult taken;
  taken.frame = addon::HudFrame{};
  auto& h = taken.frame->hudless;
  h = {.native = 1u, .state = 0u, .lifecycle = sl::eValidUntilPresent, .described = true,
       .width = 1920u, .height = 1080u, .format = 28u, .layers = 1u, .samples = 1u};
  taken.frame->opacity = h;
  taken.frame->opacity.native = 2u;
  const addon::HudFrameFacts facts = {.width = 1920u, .height = 1080u, .format = 28u, .api = addon::TagApi::D3D12, .early = true};
  Check(addon::DecideHudFrame(true, true, taken, facts) == addon::HudReason::USABLE, "valid Before FG tags rejected");
  Check(addon::DecideHudFrame(true, false, taken, facts) == addon::HudReason::NOT_READ, "HUD-less corrected without an FG read");
  auto inputs_only = facts;
  inputs_only.inputs_only = true;
  Check(addon::DecideHudFrame(true, false, taken, inputs_only) == addon::HudReason::USABLE, "HUD inputs only still required an FG read");
  Check(addon::DecideHudFrame(false, false, taken, inputs_only) == addon::HudReason::CORRECTION_OFF, "HUD inputs only ignored UI correction Off");
  inputs_only.effects_on = true;
  Check(addon::DecideHudFrame(true, false, taken, inputs_only) == addon::HudReason::EFFECTS_ON, "HUD inputs only ignored effect timing");
  inputs_only.early = false;  // Ordinary Present executes at its selected callback, including begin-effects.
  Check(addon::DecideHudFrame(true, false, taken, inputs_only) == addon::HudReason::USABLE, "ordinary begin-effects HUD correction rejected active effects");
  inputs_only.effects_on = false;
  auto vk_taken = taken;
  vk_taken.frame->hudless.format = vk_taken.frame->opacity.format = VK_FORMAT_R8G8B8A8_UNORM;
  vk_taken.frame->hudless.state = vk_taken.frame->opacity.state = VK_IMAGE_LAYOUT_GENERAL;
  vk_taken.frame->hudless.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  vk_taken.frame->opacity.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  auto vk_facts = inputs_only;
  vk_facts.api = addon::TagApi::VULKAN;
  vk_facts.format = VK_FORMAT_R8G8B8A8_UNORM;
  vk_facts.early = false;
  Check(addon::DecideHudFrame(true, false, vk_taken, vk_facts) == addon::HudReason::USABLE, "Vulkan HUD inputs only required FG");
  vk_taken.frame->hudless.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  Check(addon::DecideHudFrame(true, false, vk_taken, vk_facts) == addon::HudReason::USAGE, "Vulkan HUD inputs only bypassed resource usage checks");
  Check(addon::DecideHudFrame(false, true, taken, facts) == addon::HudReason::CORRECTION_OFF, "Off used the HUD-less image");
  auto unsafe = facts;
  unsafe.effects_on = true;
  Check(addon::DecideHudFrame(true, true, taken, unsafe) == addon::HudReason::EFFECTS_ON, "effects after NR admitted");
  unsafe = facts;
  unsafe.technique_expected = true;
  Check(addon::DecideHudFrame(true, true, taken, unsafe) == addon::HudReason::EFFECTS_ON, "technique after NR admitted");
  taken.frame->opacity.native = 0u;
  Check(addon::DecideHudFrame(true, true, taken, facts) == addon::HudReason::NO_OPACITY, "missing opacity was accepted");
  Check(addon::DecideHudFrame(true, false, taken, inputs_only) == addon::HudReason::NO_OPACITY, "HUD inputs only accepted missing opacity");
  taken.frame->opacity = h;
  taken.frame->hudless.lifecycle = sl::eOnlyValidNow;
  Check(addon::DecideHudFrame(true, true, taken, facts) == addon::HudReason::LIFECYCLE, "invalid HUD-less lifecycle admitted");
  taken.frame->hudless.lifecycle = sl::eValidUntilPresent;
  taken.frame->opacity = h;
  taken.frame->opacity.lifecycle = sl::eOnlyValidNow;
  Check(addon::DecideHudFrame(true, true, taken, facts) == addon::HudReason::LIFECYCLE, "expired opacity admitted");
  taken.frame.reset();
  Check(addon::DecideHudFrame(true, true, taken, facts) == addon::HudReason::NOT_TAGGED, "absent tags admitted");
  Check(addon::DecideHudFrame(true, false, taken, inputs_only) == addon::HudReason::NOT_TAGGED, "HUD inputs only accepted absent tags");
  std::cout << "PASS Before FG policy, missing/expired inputs and effect timing\n";
}

void ForcedOffBeforeFgRouting() {
  ui::Settings settings;
  settings.fg_multiplier = ui::FgMultiplierOverride::OFF;
  settings.ui_correction = ui::UiCorrection::ON;
  Check(addon::PanelFgOffBeforeCorrection(settings, true), "FG Off with game FG On did not enable Before FG correction");
  Check(!addon::PanelFgOffBeforeCorrection(settings, false), "FG Off bypassed the game's own FG Off request");
  settings.ui_correction = ui::UiCorrection::OFF;
  Check(!addon::PanelFgOffBeforeCorrection(settings, true), "FG Off bypassed UI correction Off");
  settings.ui_correction = ui::UiCorrection::ON;
  addon::BeforeFgInputs gate{.route = addon::BeforeFgRoute::DX12, .enabled = true, .requested = ui::Settings::FgPresent::BEFORE,
      .mode = addon::streamline::FgMode::OFF, .ngx_live = 1u, .observed_fg_off = true, .outer_matches_primary = true,
      .hooks_installed = true, .motion_source = ui::MotionVectorSource::AUTO,
      .panel_multiplier_off = true, .game_requests_fg = true, .ui_correction = true};
  Check(addon::BeforeFgConfigCount(gate) == 0u, "panel Off reported a live FG detector count");
  Check(!addon::streamline::FrameGenerationActive(gate.mode, true), "backend Off was reported as FG On");
  Check(!addon::streamline::FrameGenerationShown(gate.mode, true, true), "Before FG ownership displayed backend FG On");
  gate.game_requests_fg = false;
  Check(!addon::DecideBeforeFg(gate).active, "game-side FG Off still selected Before FG");
  gate.mode = addon::streamline::FgMode::ON;
  Check(!addon::DecideBeforeFg(gate).active, "stale backend On overrode the game's own FG Off request");
  gate.game_requests_fg = true;
  gate.mode = addon::streamline::FgMode::OFF;
  gate.ui_correction = false;
  Check(!addon::DecideBeforeFg(gate).active, "UI correction Off still selected the forced-Off route");
  gate.ui_correction = true;
  gate.panel_multiplier_off = false;
  Check(!addon::DecideBeforeFg(gate).active, "backend Off without the panel Off choice selected the special route");
  gate.panel_multiplier_off = true;
  gate.enabled = false;
  Check(!addon::DecideBeforeFg(gate).active, "disabled NR retained forced-Off routing");
  gate.enabled = true;
  gate.panel_multiplier_off = false;
  gate.mode = addon::streamline::FgMode::ON;
  Check(addon::DecideBeforeFg(gate).active, "normal FG-On routing changed");
  for (auto route : {addon::BeforeFgRoute::DX12, addon::BeforeFgRoute::VK_NATIVE, addon::BeforeFgRoute::VK_BRIDGE, addon::BeforeFgRoute::VK_HELPER}) {
    addon::BeforeFgInputs inputs{.route = route, .enabled = true, .requested = ui::Settings::FgPresent::BEFORE,
        .mode = addon::streamline::FgMode::OFF, .ngx_live = 1u, .observed_fg_off = true, .outer_matches_primary = true,
        .hooks_installed = true, .motion_source = ui::MotionVectorSource::AUTO,
        .panel_multiplier_off = true, .game_requests_fg = true, .ui_correction = true};
    const auto decision = addon::DecideBeforeFg(inputs);
    Check(decision.active, "game FG On with panel Off did not select Before FG");
    Check(addon::BeforeFgConfigCount(inputs) == 0u, "panel Off reported a live FG detector count");
    Check(!addon::streamline::FrameGenerationActive(inputs.mode, true), "backend Off was reported as FG On");
    Check(!addon::streamline::FrameGenerationShown(inputs.mode, true, true), "Before FG ownership displayed backend FG On");
    addon::BeforeFgDevice device;
    addon::FrameSettings frame_settings;
    addon::FrameFacts facts;
    bool native_present = false;
    addon::SelectBeforeFg(facts, decision.active);
    if (route == addon::BeforeFgRoute::DX12) addon::ApplyBeforeFgDx12(device, frame_settings, facts, decision, true);
    else if (route == addon::BeforeFgRoute::VK_NATIVE) addon::ApplyBeforeFgNative(device, frame_settings, facts, decision, true, true, native_present);
    else if (route == addon::BeforeFgRoute::VK_BRIDGE) addon::ApplyBeforeFgBridge(device, frame_settings, facts, decision);
    else { addon::HelperFrame frame; addon::ApplyBeforeFgHelper(device, frame, decision); }
    if (route == addon::BeforeFgRoute::VK_HELPER)
      Check(device.outer_owns_frame && device.helper_frame.has_value(), "forced Off did not arm the helper Before FG frame");
    else
      Check(addon::IsBeforeFg(facts.fg_present_path), "forced Off did not select the Before FG mounting point");
  }
  addon::FrameTrigger forced_off_trigger;
  Check(forced_off_trigger.OnPresent(false, true, false) == addon::TriggerPoint::PRESENT,
        "first forced-Off Before FG frame did not run at Present");
  Check(forced_off_trigger.OnBeginEffects(true) == addon::TriggerPoint::NONE,
        "forced-Off Before FG recorded twice in its first frame");
  forced_off_trigger.EndFrame();
  Check(forced_off_trigger.OnPresent(false, true, false) == addon::TriggerPoint::NONE,
        "forced-Off Before FG did not defer to ReShade begin-effects after it became usable");
  Check(forced_off_trigger.OnBeginEffects(true) == addon::TriggerPoint::PRESENT,
        "forced-Off Before FG did not record at ReShade begin-effects");
  std::cout << "PASS forced FG Off uses Before FG only with UI correction and the game's own FG On request\n";
}

void PresentTrigger(ID3D12Device* device, ID3D12CommandQueue* queue) {
  std::string error;
  auto context = addon::DeviceContext::Create(device, {}, &error, {.host = std::make_unique<testing::IdentityHost>()});
  Check(context != nullptr, error.c_str());
  addon::FrameSettings settings;
  settings.source = ui::PlacementSource::PRESENT;
  addon::FrameFacts facts;
  facts.effects_on = true;
  const addon::TargetInfo target = {.size = {640u, 360u}, .format = DXGI_FORMAT_R16G16B16A16_FLOAT};
  const auto begin = [&](bool marker) {
    return context->BeginFrame(queue, settings, facts, target, marker, std::chrono::steady_clock::now());
  };
  // First prime the normal route's begin-effects wait, just as an already-running AKLUT preset does.
  Check(begin(false) == addon::TriggerPoint::PRESENT, "initial Present trigger changed");
  static_cast<void>(context->OnBeginEffects(true));
  context->EndFrame();
  Check(begin(false) == addon::TriggerPoint::NONE, "normal effects no longer defer NR");
  Check(context->OnBeginEffects(true) == addon::TriggerPoint::PRESENT, "normal begin-effects trigger lost");
  context->EndFrame();
  Check(begin(true) == addon::TriggerPoint::NONE, "Present did not wait for the technique");
  Check(context->OnTechnique(true) == addon::TriggerPoint::MARKER, "normal technique trigger lost");
  context->EndFrame();
  context->Teardown();
  std::cout << "PASS ordinary Present timing with active effects and marker\n";
}

void TargetHistory() {
  native_nr_test::Gpu gpu;
  auto runtime = std::make_unique<testing::IdentityHost>();
  auto* const identity = runtime.get();
  std::string error;
  auto context = addon::DeviceContext::Create(gpu.device.Get(), {}, &error, {.host = std::move(runtime)});
  Check(context != nullptr, error.c_str());
  std::vector<uint32_t> pixels(640u * 360u, 0xff606060u);
  auto normal = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, pixels.data(), 4u, D3D12_RESOURCE_STATE_PRESENT,
      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
  auto hudless = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, pixels.data(), 4u, D3D12_RESOURCE_STATE_PRESENT,
      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
  gpu.Submit();
  struct Host final : addon::FrameHost {
    native_nr_test::Gpu& gpu;
    ID3D12Resource* target = nullptr;
    explicit Host(native_nr_test::Gpu& value) : gpu(value) {}
    void FlushPending() override {}
    ID3D12GraphicsCommandList* NativeList() override { return gpu.list.Get(); }
    void TargetBarrier(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) override {
      native_nr_test::Barrier(gpu.list.Get(), target, before, after);
    }
  } host(gpu);
  addon::FrameSettings settings;
  settings.session.enabled = true;
  settings.source = ui::PlacementSource::PRESENT;
  settings.encoding = color::Encoding::SRGB;
  const auto begin = [&](bool use_hudless) {
    host.target = use_hudless ? hudless.Get() : normal.Get();
    return context->BeginFrame(gpu.queue.Get(), settings, {}, {.resource = host.target, .hudless = use_hudless},
        false, std::chrono::steady_clock::now());
  };
  for (unsigned attempt = 0u; attempt < 1000u && context->NrState() != nr::SessionState::ACTIVE; ++attempt) { begin(false); Sleep(1u); }
  Check(context->NrState() == nr::SessionState::ACTIVE, "HUD history test runtime did not load");
  const auto run = [&](bool use_hudless, bool reset, bool fail = false) {
    identity->fail_next_evaluate = fail;
    const auto point = begin(false);
    if (use_hudless) {
      host.target = hudless.Get();
      context->UseHudlessPresentTarget(host.target);
    }
    const auto result = context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, point);
    Check(result.nr_applied == !fail, "HUD target history did not exercise the requested evaluation");
    Check(!identity->resets.empty() && identity->resets.back() == reset, "HUD target transition reset was late, missing or repeated");
    if (!fail) Check(result.first_pass_reset == reset, "HUD reset report disagreed with evaluation");
    gpu.Submit();
    context->EndFrame();
  };
  run(false, true);
  run(false, false);
  run(true, true);
  run(true, false);
  run(false, true);
  run(false, false);
  run(true, true, true);
  run(true, true);
  run(true, false);
  run(false, true);
  context->Teardown();
  std::cout << "PASS HUD target history: same-frame On/Off resets, stable targets and failed-evaluate recovery\n";
}

// Exercise the real Present pipeline, including encode/decode, using a deterministic NR runtime.
// Validate the correction formula and retained H snapshot after the game changes its source.
void DirectHudSnapshot(DXGI_FORMAT source_format, bool reduced) {
  native_nr_test::Gpu gpu;
  constexpr UINT width = 1280u, height = 720u;
  constexpr auto read = color::HudComposerD3D12::N_REST_STATE;
  const auto info = *color::DescribeFormat(source_format);
  const DXGI_FORMAT target_format = info.source_view_format;
  const bool hdr = target_format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const bool bgra = target_format == DXGI_FORMAT_B8G8R8A8_UNORM;
  const UINT pixel_bytes = hdr ? 8u : 4u;
  const auto pack = [&](float r, float g, float b, float a, uint8_t* to) {
    const float values[] = {bgra ? b : r, g, bgra ? r : b, a};
    for (UINT c = 0; c < 4u; ++c) {
      if (hdr) {
        const auto half = DirectX::PackedVector::XMConvertFloatToHalf(values[c]);
        std::memcpy(to + c * 2u, &half, 2u);
      } else to[c] = static_cast<uint8_t>(std::lround(values[c] * 255.f));
    }
  };
  std::vector<uint8_t> h(size_t(width) * height * pixel_bytes), f(h.size()), zero(h.size());
  std::vector<uint8_t> alpha(size_t(width) * height);
  for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
    const size_t offset = (size_t(y) * width + x) * pixel_bytes;
    pack(hdr ? -0.125f : 0.125f, 0.25f + float(x % 17u) / 64.f, hdr ? 3.f : 0.625f, 0.375f, h.data() + offset);
    pack(hdr ? 2.f : 0.75f, 0.5f, hdr ? -0.25f : 0.25f, 0.625f, f.data() + offset);
    alpha[size_t(y) * width + x] = x < width / 3u ? 0u : x < width * 2u / 3u ? 128u : 255u;
  }
  auto original = gpu.Texture(width, height, source_format, h.data(), pixel_bytes, read, D3D12_RESOURCE_FLAG_NONE);
  // H's other mips must keep their original state while mip 0 is snapshotted.
  auto desc = original->GetDesc(); desc.MipLevels = 3u;
  const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  ComPtr<ID3D12Resource> source;
  Hr(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, read, nullptr, IID_PPV_ARGS(&source)));
  const auto copy_mip = [&](ID3D12Resource* to, D3D12_RESOURCE_STATES to_state, ID3D12Resource* from, D3D12_RESOURCE_STATES from_state) {
    Barrier(gpu.list.Get(), from, from_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Barrier(gpu.list.Get(), to, to_state, D3D12_RESOURCE_STATE_COPY_DEST);
    const D3D12_TEXTURE_COPY_LOCATION src = {.pResource = from, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_TEXTURE_COPY_LOCATION dst = {.pResource = to, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    gpu.list->CopyTextureRegion(&dst, 0u, 0u, 0u, &src, nullptr);
    Barrier(gpu.list.Get(), to, D3D12_RESOURCE_STATE_COPY_DEST, to_state);
    Barrier(gpu.list.Get(), from, D3D12_RESOURCE_STATE_COPY_SOURCE, from_state);
  };
  copy_mip(source.Get(), read, original.Get(), read);
  auto final = gpu.Texture(width, height, target_format, f.data(), pixel_bytes, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
  auto poison = gpu.Texture(width, height, target_format, zero.data(), pixel_bytes, read, D3D12_RESOURCE_FLAG_NONE);
  auto opacity = gpu.Texture(width, height, DXGI_FORMAT_R8_UNORM, alpha.data(), 1u, read, D3D12_RESOURCE_FLAG_NONE);
  auto bad_source = gpu.Texture(width - 1u, height, source_format, nullptr, pixel_bytes, read, D3D12_RESOURCE_FLAG_NONE);
  gpu.Submit();
  auto runtime = std::make_unique<testing::IdentityHost>();
  auto* identity = runtime.get();
  std::string error;
  auto context = addon::DeviceContext::Create(gpu.device.Get(), {}, &error, {.host = std::move(runtime)});
  Check(context != nullptr, error.c_str());
  addon::FrameSettings settings;
  settings.session.enabled = true;
  settings.source = ui::PlacementSource::PRESENT;
  settings.encoding = hdr ? color::Encoding::SCRGB : color::Encoding::SRGB;
  if (reduced) {
    settings.resolution = ui::ResolutionMode::CUSTOM;
    settings.resolution_scale = 90.f;
    settings.resolution_asymmetric = true;
    settings.resolution_scale_y = 95.f;
    settings.foveation = true;
    settings.foveation_edge_x = settings.foveation_edge_y = 75u;
  }
  for (unsigned attempt = 0u; attempt < 1000u && context->NrState() != nr::SessionState::ACTIVE; ++attempt) {
    context->BeginFrame(gpu.queue.Get(), settings, {}, {.size = {width, height}, .format = target_format}, false, std::chrono::steady_clock::now());
    context->EndFrame(); Sleep(1u);
  }
  Check(context->NrState() == nr::SessionState::ACTIVE, "direct HUD snapshot runtime did not load");
  color::HudComposerD3D12 composer;
  Check(composer.Initialize(gpu.device.Get(), &error), error.c_str());
  struct Host final : addon::FrameHost {
    native_nr_test::Gpu& gpu; ID3D12Resource* target = nullptr;
    explicit Host(native_nr_test::Gpu& value) : gpu(value) {}
    void FlushPending() override {}
    ID3D12GraphicsCommandList* NativeList() override { return gpu.list.Get(); }
    void TargetBarrier(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) override { Barrier(gpu.list.Get(), target, before, after); }
  } host(gpu);
  const color::HudComposerD3D12::Inputs inputs = {.back_buffer = final.Get(), .hudless = source.Get(), .hudless_state = read,
      .opacity = opacity.Get(), .opacity_state = read};
  std::vector<uint8_t> first_output, first_n;
  const auto bytes = [&](const native_nr_test::Gpu::Read& result) {
    std::vector<uint8_t> data(h.size()); void* mapped = nullptr; Hr(result.buffer->Map(0u, nullptr, &mapped));
    for (UINT y = 0; y < height; ++y) std::memcpy(data.data() + size_t(y) * width * pixel_bytes,
        static_cast<uint8_t*>(mapped) + size_t(y) * result.pitch, size_t(width) * pixel_bytes);
    result.buffer->Unmap(0u, nullptr); return data;
  };
  testing::HudGpuTimingProbe::EveryRecording(composer);
  // Current route: success, evaluate failure, invalid geometry, zero intensity, then recovery.
  for (unsigned frame = 0u; frame < 5u; ++frame) {
    copy_mip(source.Get(), read, original.Get(), read);
    // Restore F exactly between frames.
    auto f_upload = gpu.Texture(width, height, target_format, f.data(), pixel_bytes, read, D3D12_RESOURCE_FLAG_NONE);
    copy_mip(final.Get(), D3D12_RESOURCE_STATE_PRESENT, f_upload.Get(), read);
    auto lease = std::make_shared<int>(0);
    host.target = composer.Begin(gpu.list.Get(), inputs, frame, lease);
    Check(lease.use_count() == 2, "HUD composer released snapshots before submission");
    Check(host.target != nullptr, "direct HUD snapshot ring unexpectedly busy");
    // Rejected preparations must leave this frame untouched for the normal path.
    color::DecodePass incompatible = {.target = host.target, .target_view_format = target_format, .target_view_srgb = true};
    Check(!composer.PrepareFusedDecode(gpu.list.Get(), incompatible), "sRGB decode accepted for fusion");
    incompatible.target_view_srgb = false;
    incompatible.target_view_format = hdr ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
    Check(!composer.PrepareFusedDecode(gpu.list.Get(), incompatible), "incompatible target format accepted for fusion");
    copy_mip(host.target, D3D12_RESOURCE_STATE_PRESENT, poison.Get(), read);
    settings.controls.intensity = frame == 3u ? 0.f : 1.f;
    const auto point = context->BeginFrame(gpu.queue.Get(), settings, {},
        {.resource = host.target, .hudless = true, .source = frame == 2u ? bad_source.Get() : source.Get(), .source_state = read,
         .hud_composer = &composer},
        false, std::chrono::steady_clock::now());
    context->OwePresentReset();
    identity->fail_next_evaluate = frame == 1u;
    const auto result = context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, point);
    if (frame >= 1u && frame <= 3u) {
      Check(!result.nr_applied && !result.source_snapshot, "failed/skipped HUD NR exposed a snapshot");
      Check(!composer.End(gpu.list.Get(), result.source_snapshot), "failed/skipped NR composed stale N");
      composer.Close(gpu.list.Get());
      const auto unchanged = gpu.Readback(final.Get(), D3D12_RESOURCE_STATE_PRESENT);
      gpu.Submit(); composer.Submitted(gpu.queue.Get()); context->EndFrame();
      Check(bytes(unchanged) == f, "failed/skipped NR changed the final frame");
      continue;
    }
    Check(result.nr_applied && result.passes_run != 0u, "direct HUD snapshot NR did not apply");
    Check(result.source_snapshot != nullptr, "successful HUD NR did not return its snapshot");
    ID3D12Resource* snapshot = result.source_snapshot;
    const auto snapshot_pixels = gpu.Readback(snapshot, read);
    const auto nr_pixels = gpu.Readback(host.target, D3D12_RESOURCE_STATE_PRESENT);
    // The compositor must use the captured raw H, even if the game's resource changes afterwards.
    copy_mip(source.Get(), read, poison.Get(), read);
    if (!hdr) Check(!composer.End(gpu.list.Get(), poison.Get()), "typed input accepted as a raw snapshot");
    Check(composer.End(gpu.list.Get(), snapshot), "direct HUD snapshot composition failed");
    composer.Close(gpu.list.Get());
    const auto composed = gpu.Readback(final.Get(), D3D12_RESOURCE_STATE_PRESENT);
    gpu.Submit(); composer.Submitted(gpu.queue.Get()); context->EndFrame();
    Check(bytes(snapshot_pixels) == h, "snapshot changed raw sRGB, HDR or alpha values");
    const auto output = bytes(composed), n = bytes(nr_pixels);
    const auto value = [&](const std::vector<uint8_t>& data, size_t pixel, UINT channel) {
      const size_t offset = pixel * pixel_bytes + channel * (hdr ? 2u : 1u);
      if (!hdr) return float(data[offset]) / 255.f;
      uint16_t half; std::memcpy(&half, data.data() + offset, 2u);
      return DirectX::PackedVector::XMConvertHalfToFloat(half);
    };
    for (UINT y : {0u, height / 2u, height - 1u}) for (UINT x : {0u, width / 2u, width - 1u}) {
      const size_t pixel = size_t(y) * width + x;
      for (UINT c = 0u; c < 4u; ++c) {
        float expected = value(f, pixel, c);
        if (c != 3u) expected += (1.f - float(alpha[pixel]) / 255.f) * (value(n, pixel, c) - value(h, pixel, c));
        if (!hdr) expected = std::clamp(expected, 0.f, 1.f);
        Check(std::abs(value(output, pixel, c) - expected) < (hdr ? 0.004f : 1.1f / 255.f),
            "HUD formula, unclamped HDR or final alpha changed");
      }
    }
    if (frame == 0u) { first_output = output; first_n = n; }
    else {
      Check(n == first_n, "HUD NR output changed after failed/skipped frames");
      Check(output == first_output, "HUD composition changed after failed/skipped frames");
    }
  }
  // Shared owners keep N alive for FG; no slot can be reused until they release it.
  std::vector<std::shared_ptr<const void>> held;
  for (unsigned i = 0; i < color::HUD_COMPOSER_RING_SLOTS; ++i) {
    Check(composer.Begin(gpu.list.Get(), inputs, 10u + i) != nullptr, "free HUD ring slot was lost");
    held.push_back(composer.Owner()); composer.Close(gpu.list.Get()); gpu.Submit(); composer.Submitted(gpu.queue.Get());
  }
  Check(composer.Begin(gpu.list.Get(), inputs, 15u) == nullptr, "HUD ring reused an FG-owned N");
  held.clear();
  Check(composer.Begin(gpu.list.Get(), inputs, 16u) != nullptr, "HUD ring failed to recover after FG released N");
  composer.Close(gpu.list.Get()); gpu.Submit(); composer.Submitted(gpu.queue.Get());
  gpu.Submit();  // offline regression only: wait for the owner fence following the last submit
  const auto timing_samples = testing::HudGpuTimingProbe::Samples(composer);
  for (const auto& sample : timing_samples) {
    const bool actual_fused = hdr;
    Check(sample.fused == actual_fused && sample.width == width && sample.height == height, "GPU timing mislabeled its route or extent");
    const auto has = [&](color::HudGpuStage stage) { return (sample.stages & (1u << static_cast<uint32_t>(stage))) != 0u; };
    Check(has(color::HudGpuStage::TOTAL) && has(color::HudGpuStage::SOURCE_COPY) && has(color::HudGpuStage::ENCODE)
        && has(color::HudGpuStage::NR) && has(color::HudGpuStage::LOOK) && has(color::HudGpuStage::FINAL_COPY), "GPU timing lost a completed stage");
    Check(has(color::HudGpuStage::FUSED_DECODE) == actual_fused && has(color::HudGpuStage::DECODE) == !actual_fused
        && has(color::HudGpuStage::COMPOSE) == !actual_fused, "GPU timing mixed fused and split stages");
    Check(sample.TailMs() >= 0. && sample.TailMs() <= sample.ms[0], "GPU timing total does not cover its tail");
  }
  Check(timing_samples.size() == 2u, "GPU timing included failed frames or lost successful frames");
  context->Teardown();
  std::cout << "PASS direct HUD snapshot format " << source_format << " reduced/foveated " << reduced << " auto-fused " << hdr
      << ": raw pixels, formula, multi-mip states, failure/skip recovery, FG ownership\n";
}

void TimingReadout() {
  color::HudGpuTimingD3D12 timer;
  double nr_ms = 0., total_ms = 0.;
  Check(!timer.Latest(nr_ms, total_ms), "GPU timing appeared before a completed sample");
  color::HudGpuSample sample;
  const auto nr = static_cast<uint32_t>(color::HudGpuStage::NR);
  const auto total = static_cast<uint32_t>(color::HudGpuStage::TOTAL);
  sample.stages = (1u << nr) | (1u << total);
  const auto publish = [&](uint64_t sequence, double inference, double chain) {
    sample.ms[nr] = inference;
    sample.ms[total] = chain;
    testing::HudGpuTimingProbe::Report(timer, sample, sequence);
  };
  publish(1u, 12., 15.);
  Check(timer.Latest(nr_ms, total_ms) && nr_ms == 12. && total_ms == 15., "GPU timing lost the first measurement");
  publish(2u, 2., 3.);
  Check(timer.Latest(nr_ms, total_ms) && nr_ms == 2. && total_ms == 3., "startup GPU spike lingered in the panel readout");
  publish(4u, 9., 11.);
  Check(timer.Latest(nr_ms, total_ms) && nr_ms == 9. && total_ms == 11., "GPU timing smoothed a real workload increase");
  publish(3u, 1., 2.);  // a lower ring slot or another submission can finish out of recording order
  Check(timer.Latest(nr_ms, total_ms) && nr_ms == 9. && total_ms == 11., "older GPU sample replaced the latest recording");
  sample.stages = 1u << total;
  publish(5u, 0., 8.);
  Check(timer.Latest(nr_ms, total_ms) && nr_ms == 9. && total_ms == 11., "incomplete GPU sample replaced a measured NR stage");
  testing::HudGpuTimingProbe::Expire(timer);
  sample.stages |= 1u << nr;
  publish(3u, 1., 2.);
  Check(!timer.Latest(nr_ms, total_ms), "old GPU sample refreshed an expired readout");
  publish(6u, 2., 4.);
  Check(timer.Latest(nr_ms, total_ms) && nr_ms == 2. && total_ms == 4., "GPU readout did not recover after expiry");
  std::cout << "PASS GPU panel readout uses the newest complete measurement without smoothing or stale rollback\n";
}

void TimingIncompletePairs() {
  native_nr_test::Gpu gpu;
  color::HudGpuTimingD3D12 timer;
  Check(timer.Initialize(gpu.device.Get(), gpu.fence.Get()), "GPU timestamp resources unavailable");
  testing::HudGpuTimingProbe::EveryRecording(timer);
  timer.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM);
  timer.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM);
  Check(timer.Dropped() == 1u, "GPU timer overwrote an unsubmitted recording");
  for (const auto stage : {color::HudGpuStage::SOURCE_COPY, color::HudGpuStage::ENCODE, color::HudGpuStage::COMPOSE}) {
    timer.Stamp(gpu.list.Get(), stage, false);
    timer.Stamp(gpu.list.Get(), stage, true);
  }
  timer.Stamp(gpu.list.Get(), color::HudGpuStage::NR, false);  // an interrupted stage: do not resolve its unwritten end
  timer.Finish(gpu.list.Get(), true);
  gpu.Submit(); timer.Submitted(gpu.queue.Get(), gpu.serial);
  auto samples = testing::HudGpuTimingProbe::Samples(timer);
  Check(samples.size() == 1u && samples[0].stages == 135u && samples[0].ms[0] >= 0., "GPU timer lost a resolve run or included an incomplete pair");
  timer.Begin(gpu.list.Get(), true, 640u, 360u, DXGI_FORMAT_R16G16B16A16_FLOAT);
  timer.Finish(gpu.list.Get(), false);
  gpu.Submit(); timer.Submitted(gpu.queue.Get(), gpu.serial);
  Check(testing::HudGpuTimingProbe::Samples(timer).size() == 1u, "GPU timer published a failed frame");
  color::HudGpuTimingD3D12 present;
  Check(present.Initialize(gpu.device.Get()), "Present timestamp resources unavailable");
  testing::HudGpuTimingProbe::EveryRecording(present);
  uint64_t completed = 0u;
  nr::Timeline timeline([&] { return completed; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  timeline.BeginFrame(gpu.queue.Get());
  for (unsigned i = 0u; i < 16u; ++i) {
    Check(present.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, false), "Present timer ring lost a free slot");
    present.Finish(gpu.list.Get(), true);
    present.TrackPresent(timeline, timeline.MarkNow(), gpu.queue.Get());
  }
  Check(!present.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, false), "Present timer reused queries before timeline completion");
  gpu.Submit();
  Check(testing::HudGpuTimingProbe::Samples(present).empty(), "Present timer read before the existing frame completion");
  completed = timeline.CurrentFrame();
  samples = testing::HudGpuTimingProbe::Samples(present);
  for (const auto& sample : samples) {
    Check(!sample.hud && !sample.fused && sample.stages == 1u && sample.ms[0] >= 0., "Present timer mislabeled ordinary NR");
  }
  Check(samples.size() == 16u, "Present timer lost completed ring samples");
  Check(present.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, false), "Present timer did not release completed slots");
  present.Finish(gpu.list.Get(), true);
  present.TrackPresent(timeline, timeline.MarkNow(), gpu.queue.Get());
  gpu.Submit();
  completed = UINT64_MAX;  // D3D12 device removal sentinel is not completion proof
  Check(testing::HudGpuTimingProbe::Samples(present).size() == 16u, "Present timer read timestamps on device removal");
  completed = timeline.CurrentFrame();
  Check(testing::HudGpuTimingProbe::Samples(present).size() == 17u, "Present timer lost queries after deferred completion");
  std::cout << "PASS GPU timing drops overlapping recordings, skips incomplete pairs and filters failed frames\n";
  std::cout << "PASS ordinary Present timing uses existing completion, drops a full ring, rejects device removal and resumes without waiting\n";

  ComPtr<ID3D12Fence> completion;
  Hr(gpu.device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&completion)));
  color::HudGpuTimingD3D12 shared;
  Check(shared.Initialize(gpu.device.Get(), completion.Get()), "shared GPU timer resources unavailable");
  testing::HudGpuTimingProbe::EveryRecording(shared);
  for (unsigned i = 0u; i < 16u; ++i) {
    Check(shared.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM), "shared timer lost a free slot");
    shared.Finish(gpu.list.Get(), true);
    gpu.Submit();
    shared.Submitted(gpu.queue.Get(), i == 0u ? 0u : 7u);  // one failed owner signal must remain quarantined
  }
  Check(completion->GetCompletedValue() == 0u && testing::HudGpuTimingProbe::Samples(shared).empty(), "timer signalled or read the owner's fence itself");
  Check(!shared.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM), "shared timer reused unsignalled storage");
  Hr(gpu.queue->Signal(completion.Get(), 7u));
  gpu.Submit();
  Check(testing::HudGpuTimingProbe::Samples(shared).size() == 15u, "shared timer lost completed samples or released its quarantined slot");
  std::cout << "PASS HUD timing shares owner completion without another signal, waits for proof and quarantines failed submissions\n";

  color::HudGpuTimingD3D12 recorded;
  Check(recorded.Initialize(gpu.device.Get()), "recorded GPU timer resources unavailable");
  auto real_timeline = nr::Timeline::CreateD3D12(gpu.device.Get());
  Check(real_timeline != nullptr, "recorded timing timeline unavailable");
  real_timeline->BeginFrame(gpu.queue.Get());
  const auto token = real_timeline->IssueToken();
  const auto mark = real_timeline->MarkNow(true);
  Check(recorded.Begin(gpu.list.Get(), false, 640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, false), "recorded timing did not begin");
  recorded.Finish(gpu.list.Get(), true);
  recorded.TrackPresent(*real_timeline, mark, nullptr);
  const std::array tokens{token};
  real_timeline->Submit(tokens, gpu.queue.Get(), GetCurrentThreadId(), std::chrono::steady_clock::now());
  gpu.Submit();
  real_timeline->StampThread(GetCurrentThreadId());
  gpu.Submit();
  real_timeline->ReleaseRecordings(tokens);
  real_timeline->BeginFrame(gpu.queue.Get()); gpu.Submit();
  real_timeline->Poll();  // prune the token before the timer consumes its captured frequency
  Check(testing::HudGpuTimingProbe::Samples(recorded).size() == 1u, "recorded timing lost its real queue frequency after token pruning");
  std::cout << "PASS recorded GPU timing retains the submission queue frequency after token pruning\n";

}

void Composer(bool inputs_only, bool deferred = false, bool difference = false) {
  const D3D12_RESOURCE_STATES back_buffer_state = deferred ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_PRESENT;
  ComPtr<ID3D12Device> device;
  Hr(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
  ComPtr<ID3D12CommandQueue> queue;
  const D3D12_COMMAND_QUEUE_DESC queue_desc = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  Hr(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
  if (!inputs_only) PresentTrigger(device.Get(), queue.Get());
  std::array<ComPtr<ID3D12CommandAllocator>, 2> allocators;
  std::array<ComPtr<ID3D12GraphicsCommandList>, 2> lists;
  for (size_t i = 0; i < lists.size(); ++i) {
    Hr(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[i])));
    Hr(device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[i].Get(), nullptr, IID_PPV_ARGS(&lists[i])));
  }
  ComPtr<ID3D12Fence> fence;
  Hr(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
  uint64_t progress = 0u;
  const auto wait = [&] {
    Hr(queue->Signal(fence.Get(), ++progress));
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Check(event != nullptr, "no fence event");
    const HRESULT armed = fence->SetEventOnCompletion(progress, event);
    const DWORD waited = SUCCEEDED(armed) ? WaitForSingleObject(event, 10000u) : WAIT_FAILED;
    CloseHandle(event);
    Hr(armed);
    Check(waited == WAIT_OBJECT_0, "GPU fence timed out");
  };
  const auto execute = [&](size_t index) {
    Hr(lists[index]->Close());
    ID3D12CommandList* commands[] = {lists[index].Get()};
    queue->ExecuteCommandLists(1u, commands);
  };
  const auto buffer = [&](D3D12_HEAP_TYPE heap_type, D3D12_RESOURCE_STATES state) {
    const D3D12_HEAP_PROPERTIES heap = {.Type = heap_type};
    const D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 1536u, .Height = 1u, .DepthOrArraySize = 1u,
        .MipLevels = 1u, .SampleDesc = {1u, 0u}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    ComPtr<ID3D12Resource> resource;
    Hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource)));
    return resource;
  };
  auto upload = buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
  auto readback = buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
  uint8_t* bytes = nullptr;
  Hr(upload->Map(0u, nullptr, reinterpret_cast<void**>(&bytes)));
  // F = H = 0.2 except for one HUD pixel; N after the simulated NR pass = 0.6.
  for (size_t row = 0; row < 3u; ++row) {
    for (size_t pixel = 0; pixel < 3u; ++pixel) {
      for (size_t channel = 0; channel < 4u; ++channel) {
        bytes[row * 512u + pixel * 4u + channel] = (row == 2u ? static_cast<uint8_t>(pixel == 0u ? 0u : pixel == 1u ? 128u : 255u)
            : row == 0u && pixel == 2u && channel < 3u ? 204u : (channel == 3u ? 255u : 51u));
      }
    }
  }
  upload->Unmap(0u, nullptr);
  std::array<ComPtr<ID3D12Resource>, 3> images;
  for (size_t i = 0; i < images.size(); ++i) {
    const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = 3u, .Height = 1u, .DepthOrArraySize = 1u,
        .MipLevels = 1u, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1u, 0u}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    Hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&images[i])));
    const D3D12_TEXTURE_COPY_LOCATION to = {.pResource = images[i].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_TEXTURE_COPY_LOCATION from = {.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = {.Offset = i * 512u, .Footprint = {.Format = desc.Format, .Width = 3u, .Height = 1u, .Depth = 1u, .RowPitch = 256u}}};
    lists[0]->CopyTextureRegion(&to, 0u, 0u, 0u, &from, nullptr);
    Barrier(lists[0].Get(), images[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, i == 0u ? back_buffer_state : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  }
  execute(0u);
  wait();
  Hr(allocators[0]->Reset());
  Hr(lists[0]->Reset(allocators[0].Get(), nullptr));
  color::HudComposerD3D12 composer;
  std::string error;
  Check(composer.Initialize(device.Get(), &error), error.c_str());
  addon::HudTags tags;
  tags.SetApi(addon::TagApi::D3D12);
  tags.SetStoring(true);
  addon::FgInput input;
  const auto now = std::chrono::steady_clock::now();
  Check(!input.FrameGenerationReads(now), "test unexpectedly has FG reads");
  addon::HudSettle settle;
  const addon::HudPresentD3D12 present = {.composer = &composer, .input = &input, .settle = &settle, .use_wanted = true, .early = !inputs_only,
      .effects_on = deferred, .inputs_only = inputs_only, .back_buffer_state = back_buffer_state};
  std::array tagged = {
      sl::Resource{sl::ResourceType::eTex2d, images[1].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE},
      sl::Resource{sl::ResourceType::eTex2d, images[2].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE},
  };
  const std::array resource_tags = {
      sl::ResourceTag{&tagged[0], sl::kBufferTypeHUDLessColor, sl::eValidUntilPresent},
      sl::ResourceTag{&tagged[1], sl::kBufferTypeUIAlpha, sl::eValidUntilPresent},
  };
  addon::HudBegun begun;
  const sl::ViewportHandle viewport{42u};
  struct TestFrameToken final : sl::FrameToken {
    uint32_t index = 1u;
    operator uint32_t() const override { return index; }
  };
  const TestFrameToken frame_token;
  if (!inputs_only) {
    for (bool correction : {false, true}) {
      for (bool will_record : {false, true}) {
        tags.RecordForFrame(&frame_token, &viewport, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
        const auto outer = tags.TakeForBeforeFg(correction, will_record);
        const bool outer_consumes = !correction || will_record;
        Check(outer.frame.has_value() == outer_consumes, "outer callback consumed ordinary inputs-only tags or lost its own tags");
        const auto ordinary = tags.Take();
        Check(ordinary.frame.has_value() != outer_consumes, "HUD tag ownership lost inputs or allowed a second consumer");
        if (ordinary.frame) {
          Check(ordinary.frame->hudless.native == reinterpret_cast<uint64_t>(images[1].Get())
              && ordinary.frame->opacity.native == reinterpret_cast<uint64_t>(images[2].Get()), "outer callback changed ordinary HUD resources");
        }
        Check(!tags.Take().frame, "HUD tags survived their owning callback");
      }
    }
    std::cout << "PASS outer Before FG preserves ordinary inputs-only tags and retains exclusive consumption in other modes\n";
  }
  tags.RecordForFrame(nullptr, &viewport, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
  Check(!tags.Take().frame, "a null frame token recorded HUD tags");
  tags.RecordForFrame(&frame_token, &viewport, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
  {
    const auto typed = tags.Take();
    Check(typed.frame && typed.frame->opacity.native != 0u,
          "SDK viewport, frame token, or resource tag was not read correctly");
  }
  const sl::ViewportHandle other_viewport{43u};
  TestFrameToken alias;
  tags.RecordForFrame(&frame_token, &viewport, resource_tags.data(), 1u);
  tags.RecordForFrame(&alias, &viewport, &resource_tags[1], 1u);
  const auto paired = tags.Take();
  Check(paired.frame && paired.frame->opacity.native, "same-index HUD tags from different token objects were split");
  tags.RecordForFrame(&alias, &viewport, resource_tags.data(), 1u);
  alias.index = 2u;
  tags.RecordForFrame(&alias, &viewport, &resource_tags[1], 1u);
  const auto separate = tags.Take();
  Check(separate.frame && !separate.frame->opacity.native, "a recycled frame token mixed HUD frames");
  alias.index = 0u;
  tags.RecordForFrame(&alias, &viewport, resource_tags.data(), 1u);
  tags.Record(&viewport, &resource_tags[1], 1u);
  tags.RecordForFrame(&alias, &other_viewport, &resource_tags[1], 1u);
  const auto zero = tags.Take();
  Check(zero.frame && !zero.frame->opacity.native, "frame zero consumed legacy or foreign viewport opacity");
  auto cleared = resource_tags[1];
  cleared.resource = nullptr;
  tags.Record(&viewport, resource_tags.data(), 2u);
  tags.Record(&viewport, &cleared, 1u);
  const auto empty = tags.Take();
  Check(empty.frame && !empty.frame->opacity.native, "explicitly cleared opacity was reused");
  auto expired = resource_tags[1];
  expired.lifecycle = sl::eOnlyValidNow;
  auto colour = resource_tags[1];
  colour.type = sl::kBufferTypeUIColorAndAlpha;
  tags.Record(&viewport, resource_tags.data(), 1u);
  tags.Record(&viewport, &expired, 1u);
  tags.Record(&viewport, &colour, 1u);
  const auto fallback = tags.Take();
  Check(fallback.frame && fallback.frame->opacity_is_ui_colour && fallback.frame->opacity.native,
        "expired mask hid valid same-frame colour alpha");
  tags.RecordForFrame(&frame_token, &viewport, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
  tags.RecordForFrame(&frame_token, &other_viewport, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
  const auto ambiguous = tags.Take();
  Check(!ambiguous.frame && ambiguous.reason == addon::HudReason::MORE_THAN_ONE_FRAME,
        "distinct viewports sharing a frame token were merged");
  tags.Record(nullptr, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
  const auto counted = tags.Totals();
  Check(counted.last_hudless_ms != 0u && counted.last_opacity_ms != 0u, "non-empty tags were not marked recent");
  auto without_mode = present;
  without_mode.inputs_only = false;
  begun = addon::BeginHudD3D12(without_mode, lists[0].Get(), images[0].Get(), 0u, now, tags.Take());
  Check(begun.n == nullptr && begun.reason == addon::HudReason::NOT_READ, "captured tags triggered correction without FG");
  const auto consumed_without_fg = tags.Totals();
  Check(consumed_without_fg.last_hudless_ms == counted.last_hudless_ms && consumed_without_fg.last_opacity_ms == counted.last_opacity_ms,
        "HUD inputs lost freshness when correction did not run");
  tags.Clear();
  Check(tags.Totals().last_hudless_ms == 0u && tags.Totals().last_opacity_ms == 0u
        && tags.Totals().hudless == counted.hudless, "clearing tags retained freshness or lost lifetime counts");
  const uint64_t back_buffer = reinterpret_cast<uint64_t>(images[0].Get());
  {
    auto brief = resource_tags;
    brief[0].lifecycle = sl::eOnlyValidNow;
    brief[1].lifecycle = sl::eValidUntilEvaluate;
    const std::array duplicate{brief[1], brief[0], brief[0], brief[1]};
    const auto before = tags.Totals();
    tags.Record(nullptr, duplicate.data(), 4u, lists[0].Get());
    Check(tags.Totals().hudless == before.hudless + 1 && tags.Totals().opacity == before.opacity + 1,
          "duplicate tags captured more than once");
    const auto saved = tags.Take();
    Check(saved.frame && saved.frame->hudless.original == reinterpret_cast<uint64_t>(images[1].Get())
          && saved.frame->opacity.original == reinterpret_cast<uint64_t>(images[2].Get())
          && saved.frame->hudless.lifecycle == sl::eValidUntilPresent && saved.frame->opacity.lifecycle == sl::eValidUntilPresent,
          "short-lived HUD tags were not copied");
    tags.RecordForFrame(&frame_token, &viewport, brief.data(), 2u, lists[0].Get());
    const auto next = tags.Take();
    Check(next.frame && next.frame->hudless.native != saved.frame->hudless.native
          && next.frame->opacity.native != saved.frame->opacity.native, "live HUD snapshots were overwritten");
  }
  if (!inputs_only) {
    input.Note(back_buffer, now);
    static_cast<void>(input.Decide(back_buffer, reinterpret_cast<uint64_t>(images[1].Get()), reinterpret_cast<uint64_t>(images[2].Get()), true, now));
  }
  Check(input.FrameGenerationReads(now) == !inputs_only, "FG read evidence disagreed with the tested mode");
  tags.Record(nullptr, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
  if (inputs_only) {
    // The game's outer Present hook runs before the forwarded ReShade Present/begin-effects.
    Check(!tags.TakeForBeforeFg(true, false).frame, "inactive Before FG stole ordinary Present HUD inputs");
  }
  if (deferred) {
    addon::FrameTrigger trigger;
    static_cast<void>(trigger.OnPresent(false, true));
    static_cast<void>(trigger.OnBeginEffects(true));
    trigger.EndFrame();
    Check(trigger.OnPresent(false, true) == addon::TriggerPoint::NONE, "effects did not defer ordinary Present");
    Check(trigger.OnBeginEffects(true) == addon::TriggerPoint::PRESENT, "deferred HUD correction lost the NR trigger");
  }
  for (uint64_t frame = 1u; frame < addon::HUD_SETTLE_PRESENTS; ++frame) {
    begun = addon::BeginHudD3D12(present, lists[0].Get(), images[0].Get(), frame, now, tags.Take());
    Check(begun.n == nullptr && begun.reason == addon::HudReason::SETTLING, "HUD correction started before eight usable frames");
    auto current = resource_tags;
    addon::HudCopyScope copies;
    copies.Add(reinterpret_cast<uint64_t>(images[1].Get()), 101);
    copies.Add(reinterpret_cast<uint64_t>(images[2].Get()), 102);
    copies.Add(200, 201);
    copies.Add(200, 202);
    copies.recording = false;
    Check(!copies.Find(200), "ambiguous copy accepted");
    if (!inputs_only) {
      current[0].lifecycle = sl::eOnlyValidNow;
      current[1].lifecycle = sl::eValidUntilEvaluate;
    }
    tags.Record(nullptr, current.data(), difference ? 1u : static_cast<uint32_t>(current.size()), lists[0].Get());
  }
  begun = addon::BeginHudD3D12(present, lists[0].Get(), images[0].Get(), addon::HUD_SETTLE_PRESENTS, now, tags.Take());
  Check(begun.n != nullptr, "valid HUD tags did not run on the eighth Present");
  const auto consumed = tags.Totals();
  Check(consumed.last_hudless_ms != 0u && consumed.last_opacity_ms != 0u, "consuming valid HUD inputs erased their arrival timestamps");
  Check(inputs_only ? begun.source == images[1].Get() && begun.source_state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                    : begun.source != images[1].Get() && begun.source_state == D3D12_RESOURCE_STATE_COPY_DEST,
      "HUD source was not passed to NR");
  execute(0u);  // N's preparation is flushed before NR, which records on another native list.
  ComPtr<ID3D12Resource> snapshot;
  auto snapshot_desc = images[1]->GetDesc();
  snapshot_desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
  snapshot_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
  const D3D12_HEAP_PROPERTIES snapshot_heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  Hr(device->CreateCommittedResource(&snapshot_heap, D3D12_HEAP_FLAG_NONE, &snapshot_desc,
      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&snapshot)));
  Barrier(lists[1].Get(), begun.source, begun.source_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
  lists[1]->CopyResource(snapshot.Get(), begun.source);
  Barrier(lists[1].Get(), begun.source, D3D12_RESOURCE_STATE_COPY_SOURCE, begun.source_state);
  Barrier(lists[1].Get(), snapshot.Get(), D3D12_RESOURCE_STATE_COPY_DEST, color::HudComposerD3D12::N_REST_STATE);
  ComPtr<ID3D12DescriptorHeap> rtv_heap;
  const D3D12_DESCRIPTOR_HEAP_DESC rtv_desc = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1u};
  Hr(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)));
  const auto rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
  device->CreateRenderTargetView(begun.n, nullptr, rtv);
  Barrier(lists[1].Get(), begun.n, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
  const float corrected[] = {0.6f, 0.6f, 0.6f, 1.f};
  lists[1]->ClearRenderTargetView(rtv, corrected, 0u, nullptr);
  Barrier(lists[1].Get(), begun.n, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
  Check(!composer.End(lists[1].Get(), nullptr), "missing NR snapshot composed stale N");
  Check(composer.End(lists[1].Get(), snapshot.Get()), "valid NR snapshot did not compose");
  composer.Close(lists[1].Get());
  Barrier(lists[1].Get(), images[0].Get(), back_buffer_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
  const D3D12_TEXTURE_COPY_LOCATION destination = {.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
      .PlacedFootprint = {.Footprint = {.Format = DXGI_FORMAT_R8G8B8A8_UNORM, .Width = 3u, .Height = 1u, .Depth = 1u, .RowPitch = 256u}}};
  const D3D12_TEXTURE_COPY_LOCATION source = {.pResource = images[0].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  lists[1]->CopyTextureRegion(&destination, 0u, 0u, 0u, &source, nullptr);
  Barrier(lists[1].Get(), images[0].Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, back_buffer_state);
  execute(1u);
  composer.Submitted(queue.Get());
  wait();
  if (!inputs_only) {
    const uint64_t hudless = reinterpret_cast<uint64_t>(images[1].Get());
    const uint64_t opacity = reinterpret_cast<uint64_t>(images[2].Get());
    input.Note(back_buffer, now, {.owner = composer.Owner(), .native = begun.n}, begun.inputs);
    const auto matched = input.Decide(back_buffer, hudless, opacity, true, now);
    Check(matched.action == addon::HudlessAction::USE && matched.replacement.native == begun.n, "FG did not use the matching HUD-less replacement");
    Check(input.Decide(back_buffer, 101, 102, false, now).action == addon::HudlessAction::USE, "FG missed verified copies");
    if (!difference) Check(input.Decide(back_buffer, 101, 103, false, now).action == addon::HudlessAction::LEAVE, "FG accepted unrelated opacity");
    Check(input.Decide(back_buffer, hudless + 1u, opacity, true, now).action == addon::HudlessAction::HIDE, "FG used another frame's HUD-less image");
    if (!difference) Check(input.Decide(back_buffer, hudless, opacity + 1u, false, now).action == addon::HudlessAction::LEAVE, "FG opacity mismatch ignored hiding Off");
    input.Drop(back_buffer);
    Check(input.Decide(back_buffer, hudless, opacity, true, now).action == addon::HudlessAction::HIDE, "a new Present retained the old replacement");
    input.Note(back_buffer, now, {.owner = composer.Owner(), .native = begun.n}, begun.inputs);
    input.DropAll(false);
    Check(input.Decide(back_buffer, hudless, opacity, true, now).action == addon::HudlessAction::HIDE,
          "unnamed Present retained the old replacement");
  }
  Hr(readback->Map(0u, nullptr, reinterpret_cast<void**>(&bytes)));
  const std::array<int, 3> expected = {153, difference ? 153 : 102, 204};
  bool matches = true;
  for (size_t pixel = 0; pixel < expected.size(); ++pixel) {
    for (size_t channel = 0; channel < 3u; ++channel) matches = matches && std::abs(static_cast<int>(bytes[pixel * 4u + channel]) - expected[pixel]) <= 1;
  }
  readback->Unmap(0u, nullptr);
  Check(matches, "HUD opacity composition changed clear, partial or opaque pixels");
  ComPtr<ID3D12InfoQueue> debug_messages;
  if (SUCCEEDED(device.As(&debug_messages))) {
    for (UINT64 i = 0u; i < debug_messages->GetNumStoredMessages(); ++i) {
      SIZE_T size = 0u;
      Hr(debug_messages->GetMessage(i, nullptr, &size));
      std::vector<uint8_t> storage(size);
      auto* const message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
      Hr(debug_messages->GetMessage(i, message, &size));
      Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION,
          message->pDescription);
    }
  }
  if (deferred) std::cout << "PASS deferred begin-effects HUD composition restores RENDER_TARGET and preserves clear/partial/opaque pixels\n";
  if (inputs_only) Check(!input.FrameGenerationReads(now), "HUD inputs only manufactured an FG read");

  Hr(allocators[0]->Reset());
  Hr(lists[0]->Reset(allocators[0].Get(), nullptr));
  for (uint64_t frame = 2u; frame <= 4u; ++frame) {
    tags.Clear();
    tags.Record(nullptr, resource_tags.data(), 1u);
    Check(tags.Totals().last_hudless_ms != 0u && tags.Totals().last_opacity_ms == 0u, "HUD-less-only tag accounting retained opacity freshness");
    begun = addon::BeginHudD3D12(present, lists[0].Get(), images[0].Get(), frame, now, tags.Take());
    Check(begun.n == nullptr && begun.reason == addon::HudReason::NO_OPACITY, "D3D12 composer accepted missing opacity");
    for (uint32_t usable = 1u; usable <= addon::HUD_SETTLE_PRESENTS; ++usable) {
      tags.Record(nullptr, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
      begun = addon::BeginHudD3D12(present, lists[0].Get(), images[0].Get(), frame * 10u + usable, now, tags.Take());
      Check(usable < addon::HUD_SETTLE_PRESENTS
          ? begun.n == nullptr && begun.reason == addon::HudReason::SETTLING : begun.n != nullptr,
          "HUD correction did not restart its eight-frame wait after missing opacity");
    }
    Check(tags.Totals().last_hudless_ms != 0u && tags.Totals().last_opacity_ms != 0u, "recovering correction lost tag freshness");
    composer.Close(lists[0].Get());  // No NR pass: still restore N and submit its initial copy.
    execute(0u);
    composer.Submitted(queue.Get());
    wait();
    Hr(allocators[0]->Reset());
    Hr(lists[0]->Reset(allocators[0].Get(), nullptr));
  }
  Hr(lists[0]->Close());
  tags.Record(nullptr, resource_tags.data(), static_cast<uint32_t>(resource_tags.size()));
  tags.SetStoring(false);
  Check(!tags.Take().frame, "turning correction off retained tags");
  std::cout << (inputs_only ? "PASS D3D12 HUD inputs only without FG reads: clear/partial/opaque HUD pixels and missing-input recovery\n"
                           : "PASS D3D12 tag freshness without FG, Before FG opacity composition and missing-opacity rejection\n");

  // Native NR diagnostics do not depend on the HUD mode; run this shared regression once.
  if (inputs_only) return;

  // The overlay reads Status after BeginFrame, following the native-NR evaluate on the game list.
  for (const auto placement_source : {ui::PlacementSource::AUTO, ui::PlacementSource::DLSS, ui::PlacementSource::PRESENT}) {
  for (const bool replacing : {true, false}) {
    auto context = addon::DeviceContext::Create(device.Get(), {}, &error, {.host = std::make_unique<testing::IdentityHost>()});
    Check(context != nullptr, error.c_str());
    addon::FrameSettings settings;
    settings.source = ui::PlacementSource::PRESENT;
    settings.session.enabled = true;
    settings.encoding = color::Encoding::LINEAR_BT709;
    settings.native_nr_mode = replacing ? ui::NativeNrMode::REPLACE : ui::NativeNrMode::AFTER;
    settings.resolution = ui::ResolutionMode::CUSTOM;
    settings.resolution_scale = 50;
    settings.resolution_asymmetric = true;
    settings.resolution_scale_y = 60;
    settings.foveation = true;
    settings.foveation_width = settings.foveation_height = 55;
    settings.foveation_falloff_x = 28;
    settings.foveation_falloff_y = 15;
    settings.foveation_edge_x = 25;
    settings.foveation_edge_y = 50;
    settings.stage_resolution[addon::LATER_AFTER_DLSS_SLOT].mode = ui::ResolutionMode::FULL;
    const addon::TargetInfo target = {.size = {2560u, 1440u}, .format = DXGI_FORMAT_R16G16B16A16_FLOAT};
    const auto begin = [&] { context->BeginFrame(queue.Get(), settings, {}, target, false, std::chrono::steady_clock::now()); };
    for (unsigned attempt = 0u; attempt < 1000u; ++attempt) {
      begin();
      if (context->Status().session.state == nr::SessionState::ACTIVE) break;
      Sleep(1u);
    }
    Check(context->Status().session.state == nr::SessionState::ACTIVE, "native NR test runtime did not load");
    const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = target.size.width, .Height = target.size.height,
        .DepthOrArraySize = 1u, .MipLevels = 1u, .Format = target.format, .SampleDesc = {1u, 0u},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ComPtr<ID3D12Resource> image;
    Hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&image)));
    Hr(allocators[0]->Reset());
    Hr(lists[0]->Reset(allocators[0].Get(), nullptr));
    struct Host final : sources::DlssFrameHost {
      ID3D12GraphicsCommandList* list = nullptr;
      bool known = true;
      std::vector<uint64_t> tokens;
      ID3D12GraphicsCommandList* NativeList() override { return list; }
      bool StateKnown() override { return known; }
      void ReplayState(state::RestoreMode) override {}
      void AttachToken(uint64_t token) override { tokens.push_back(token); }
    } host;
    host.list = lists[0].Get();
    const ngx_hooks::DlssFrame frame = {.color = image.Get(), .output = image.Get(),
        .color_region = {0u, 0u, target.size.width, target.size.height}, .output_region = {0u, 0u, target.size.width, target.size.height}, .native_nr = ngx_hooks::NativeNrInputs{}};
    static_cast<void>(context->OnDlssEvaluate(frame, host, std::chrono::steady_clock::now()));
    settings.source = placement_source;
    begin();
    const auto recorded = context->OnNativeNrEvaluate(frame, host, std::chrono::steady_clock::now(),
        replacing ? ui::NativeNrMode::REPLACE : ui::NativeNrMode::AFTER);
    Check(recorded.nr_applied && recorded.passes_run == 1u, "native NR test did not record a frame");
    execute(0u);
    context->SubmitTokens(host.tokens, queue.Get(), GetCurrentThreadId(), std::chrono::steady_clock::now());
    wait();
    context->StampThread(GetCurrentThreadId());
    begin();
    const auto status = context->Status();
    const auto card = ui::BuildStatusCard({.enabled = true, .session = status.session, .nr_applied = status.nr_applied,
        .passes_run = status.passes_run, .skip_reason = status.skip_reason});
    Check(status.nr_applied && card.working, "Present cleared a successful native NR recording before the overlay read it");
    Check(status.group_count == 1u && status.groups[0].stage == addon::Stage::AFTER_DLSS && status.groups[0].nr_applied
          && status.groups[0].passes_run == 1u && status.groups[0].work == nr::Size{998u, 734u},
          "native NR details read the stored Source instead of the actual execution stage");
    Check(status.session.group_count == 1u && status.session.groups[0].stage == static_cast<uint8_t>(addon::Stage::AFTER_DLSS),
          "native NR runtime stage differs from the reported execution stage");
    begin();
    // Ordinary DLSS placements retain their last evaluate; Present reports each frame afresh.
    if (placement_source == ui::PlacementSource::PRESENT) {
      Check(!context->Status().nr_applied, "native NR stayed live after a Present frame with no evaluate");
    }
    host.known = false;
    const auto skipped = context->OnNativeNrEvaluate(frame, host, std::chrono::steady_clock::now(),
        replacing ? ui::NativeNrMode::REPLACE : ui::NativeNrMode::AFTER);
    Check(!skipped.nr_applied && skipped.reason == nr::SkipReason::LIST_STATE_UNKNOWN, "native NR skip was not exercised");
    begin();
    Check(!context->Status().nr_applied && context->Status().skip_reason == nr::SkipReason::LIST_STATE_UNKNOWN,
          "Present discarded the native NR skip reason");
    settings.native_nr_mode = ui::NativeNrMode::OFF;
    settings.source = ui::PlacementSource::PRESENT;
    begin();
    Check(context->Status().groups[0].stage == addon::Stage::PRESENT, "normal execution stage was not restored");
    context->Teardown();
  }
  }
  std::cout << "PASS native NR replacement/follow-up resolution across Sources, activity, details, skips and mode changes\n";
}
}  // namespace

int main() {
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
  try {
    HudSettling(); Policy(); ForcedOffBeforeFgRouting(); TargetHistory(); TimingReadout(); TimingIncompletePairs(); Composer(false); Composer(false, false, true); Composer(true); Composer(true, true);
    for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R16G16B16A16_FLOAT})
      for (bool reduced : {false, true}) DirectHudSnapshot(format, reduced);
    return 0;
  }
  catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
