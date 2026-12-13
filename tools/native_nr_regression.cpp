#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include <DirectXPackedVector.h>
#include "native_nr_test_gpu.hpp"
#include "addon/device_context.hpp"
#include "addon/native_color_allocation.hpp"
#include "addon/frame_config.hpp"
#include "addon/ngx_bridge.hpp"
#include "addon/sl_nr_viewports.hpp"
#include "ngx_hooks/dlss_capture.hpp"
#include "nr/host.hpp"
#include "nr/keys.hpp"
#include "nr/log.hpp"
#include "sources/after_dlss_source.hpp"
#include "sources/work_size.hpp"
#include "sources/native_color_allocation.hpp"
#include "ui/settings_schema.hpp"
#include "xmx/generator.hpp"
#include "xmx/vendor/runtime_layout.h"
// Exercise the real evaluate wrapper with a fake original, without installing process detours.
#include "ngx_hooks/hook_installer.cpp"

using Microsoft::WRL::ComPtr;
using namespace uplift;
using namespace uplift::native_nr_test;
namespace {
struct XmxResetProbe {
  int result = -4;
  uint32_t calls{}, previousReset{}, nextReset{};
};
int XmxResetExecute(void* context, void*, void* arguments) {
  auto& probe = *static_cast<XmxResetProbe*>(context);
  const auto& execute = *static_cast<const xmx::generator::ExecuteParams*>(arguments);
  ++probe.calls;
  probe.previousReset = execute.previous.reset;
  probe.nextReset = execute.next.reset;
  return probe.result;
}

void XmxBackendSwitch(Gpu& gpu) {
  namespace generator = uplift::xmx::generator;
  auto& state = generator::Get();
  auto saved = std::move(state);
  state = {};
  const bool enabled = uplift::xmx::Enabled();
  Parameters params;
  uplift::xmx::SetEnabled(true);
  generator::ObserveBackend(uplift::xmx::ReadMode(), &params);
  state.frames[0].backbuffer = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, nullptr, 0u);
  state.outputs[0] = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, nullptr, 0u);
  state.frames[0].valid = true;
  state.frames[0].data.reset = 1u;
  state.current = 1u;
  state.lastCaptureMs = 123u;
  state.lastGenerated = true;
  state.batchPair = 7u;
  state.batchFrames = 3u;
  state.stampPair[0] = 6u;
  state.contextResetOwed = false;  // the previous successful Execute consumed its reset
  uplift::xmx::SetEnabled(false);
  uplift::xmx::SetEnabled(true);
  generator::ObserveBackend(uplift::xmx::ReadMode(), &params);
  Check(state.contextResetOwed, "XMX re-enable did not reset the retained XeFG context");
  Check(!state.frames[0].valid && state.frames[0].data.reset == 0u && state.current == 0u &&
            state.lastCaptureMs == 0u && !state.lastGenerated && state.batchPair == 0u &&
            state.batchFrames == 0u && state.stampPair[0] == 0u,
        "XMX re-enable retained the previous frame or timing history");

  Check(state.frames[0].backbuffer && state.outputs[0] && state.retired.Size() == 0u,
        "XMX off/on round trip unnecessarily retired reusable buffers");
  uplift::xmx::SetEnabled(false);
  generator::ObserveBackend(uplift::xmx::ReadMode(), &params);
  Check(!state.frames[0].backbuffer && !state.outputs[0] && state.retired.Size() == 2u,
        "XMX disable did not move its frame buffers into deferred retirement");
  params.Set("DLSSG.MultiFrameCount", 2u);
  params.Set("DLSSG.MultiFrameIndex", 2u);
  generator::ObserveBackend(uplift::xmx::ReadMode(), &params);
  Check(state.retirePairs == 1u, "XMX retirement counted a generated frame as a real pair");
  params.Set("DLSSG.MultiFrameIndex", 1u);
  for (uint64_t pair = 1; pair < xmx::policy::kRetireAfterPairs - 1u; ++pair)
    generator::ObserveBackend(uplift::xmx::ReadMode(), &params);
  Check(state.retired.Size() == 2u, "XMX switch released buffers before the in-flight margin");
  generator::ObserveBackend(uplift::xmx::ReadMode(), &params);
  Check(state.retired.Size() == 0u, "XMX switch kept buffers after the in-flight margin");
  // Reuse the prepared context and inspect production Execute arguments without loading XeFG.
  // A refusal must retain the reset until a successful generation consumes it.
  XmxResetProbe probe;
  state.device = gpu.device;
  state.context = &probe;
  state.fg = reinterpret_cast<HMODULE>(reinterpret_cast<uintptr_t>(&XmxResetExecute) - generator::kExecuteRva);
  state.preparedList = gpu.list.Get();
  state.width = state.height = 2u;
  state.format = DXGI_FORMAT_R32_UINT;
  state.stampFailed = true;
  const std::array<uint32_t, 4> pixels{1, 2, 3, 4};
  auto color = gpu.Texture(2, 2, state.format, pixels.data(), 4);
  auto depth = gpu.Texture(2, 2, state.format, pixels.data(), 4, generator::kInputState);
  auto motion = gpu.Texture(2, 2, state.format, pixels.data(), 4, generator::kInputState);
  auto output = gpu.Texture(2, 2, state.format, pixels.data(), 4, UAV);
  state.outputDesc = output->GetDesc();
  params.Set("DLSSG.Backbuffer", color.Get());
  params.Set("DLSSG.Depth", depth.Get());
  params.Set("DLSSG.MVecs", motion.Get());
  params.Set("DLSSG.OutputInterpolated", output.Get());
  params.Set("DLSSG.MultiFrameCount", 1u);
  uplift::xmx::SetEnabled(true);
  generator::ObserveBackend(uplift::xmx::ReadMode(), &params);
  const auto generate = [&] {
    bool written = false;
    Check(generator::Generate(gpu.list.Get(), &params, written), "XMX reset probe generation failed");
  };
  generate();
  Check(probe.calls == 0u && state.contextResetOwed, "XMX warmup consumed the context reset");
  generate();
  Check(probe.calls == 1u && probe.previousReset == 1u && probe.nextReset == 1u && state.contextResetOwed,
        "XMX refused Execute lost its context reset");
  probe.result = 0;
  generate();
  Check(probe.calls == 2u && probe.previousReset == 1u && probe.nextReset == 1u && !state.contextResetOwed,
        "XMX successful Execute did not consume its context reset");
  generate();
  Check(probe.calls == 3u && probe.previousReset == 0u && probe.nextReset == 0u,
        "XMX kept resetting after successful generation");
  gpu.Submit();  // finish commands before restoring the saved resources
  uplift::xmx::SetEnabled(enabled);
  state = std::move(saved);
  std::cout << "PASS XMX backend switch, deferred retirement and Execute history reset/retry\n";
}

void XmxReuse(Gpu& gpu) {
  namespace generator = uplift::xmx::generator;
  auto& state = generator::Get();
  const auto saved = state.fg;
  // A validated runtime must survive context rebuilds without another DLL load or model install.
  state.fg = GetModuleHandleW(nullptr);
  for (unsigned i = 0; i < 3; ++i) Check(generator::LoadRuntime(nullptr), "XMX reinitialized a retained runtime");
  Check(state.fg == GetModuleHandleW(nullptr) && !state.context, "XMX runtime reuse changed the context");
  state.fg = saved;

  const std::array<uint32_t, 4> pixels{1, 2, 3, 4}, other{9, 8, 7, 6}, empty{};
  auto source = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, pixels.data(), 4);
  auto changed = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, other.data(), 4);
  auto first = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, empty.data(), 4);
  auto second = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, empty.data(), 4);
  {
    generator::CopyBatch copies(gpu.list.Get());
    copies.Add(first.Get(), READ, source.Get(), READ);
    copies.Add(second.Get(), READ, first.Get(), READ); // must see the preceding write
    copies.Add(first.Get(), READ, changed.Get(), READ); // must follow the preceding read
    copies.Add(first.Get(), READ, first.Get(), READ); // no self-copy or barriers
  }
  const auto a = gpu.Readback(first.Get(), READ), b = gpu.Readback(second.Get(), READ);
  {
    generator::CopyBatch copies(gpu.list.Get());
    copies.Add(first.Get(), READ, source.Get(), READ);
    copies.Add(second.Get(), READ, source.Get(), READ); // one source transition
  }
  const auto sharedA = gpu.Readback(first.Get(), READ), sharedB = gpu.Readback(second.Get(), READ);
  gpu.Submit();
  for (unsigned y = 0; y < 2; ++y) for (unsigned x = 0; x < 2; ++x) {
    Check(a.At<uint32_t>(x, y) == other[y * 2 + x] && b.At<uint32_t>(x, y) == pixels[y * 2 + x],
          "XMX dependent copies executed out of order");
    Check(sharedA.At<uint32_t>(x, y) == pixels[y * 2 + x] && sharedB.At<uint32_t>(x, y) == pixels[y * 2 + x],
          "XMX shared-source copies changed pixels");
  }
  std::cout << "PASS XMX runtime reuse, ordered dependencies, self-copy and shared sources\n";
}

void XmxRefusedContext(Gpu& gpu) {
  namespace generator = uplift::xmx::generator;
  auto& state = generator::Get();
  auto saved = std::move(state);
  state = {};
  // Minimal x64 factory/Init stubs exercise Prepare's real failure and reuse paths without Intel DLLs.
  const auto bytes = generator::kInitRva + 4096;
  auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  Check(image != nullptr, "XMX fake runtime allocation failed");
  void* object = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(image) + generator::kContextVtableRva);
  void* wrapper[2]{nullptr, &object};
  const auto handle = reinterpret_cast<uintptr_t>(wrapper);
  unsigned char factory[]{0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0x48, 0x89, 0x02, 0x31, 0xc0, 0xc3};
  std::memcpy(factory + 2, &handle, sizeof(handle));
  std::memcpy(image + generator::kFactoryRva, factory, sizeof(factory));
  const unsigned char init[]{0xb8, 0xfc, 0xff, 0xff, 0xff, 0xc3}; // return -4
  std::memcpy(image + generator::kInitRva, init, sizeof(init));
  DWORD protection{};
  Check(VirtualProtect(image, bytes, PAGE_EXECUTE_READ, &protection) && FlushInstructionCache(GetCurrentProcess(), image, bytes),
        "XMX fake runtime protection failed");
  state.fg = reinterpret_cast<HMODULE>(image); state.device = gpu.device;
  state.context = wrapper; state.preparedList = gpu.list.Get();
  state.width = state.height = 2; state.format = DXGI_FORMAT_R32_UINT;
  Parameters params;
  D3D12_RESOURCE_DESC output{}; output.Width = 3; output.Height = 2; output.Format = state.format;
  Check(!generator::Prepare(gpu.list.Get(), &params, output, 1), "XMX accepted a refused context");
  output.Width = 2; // the last successfully initialized shape
  Check(generator::Prepare(gpu.list.Get(), &params, output, 1), "XMX lost the previously successful context after a refused resize");
  Check(state.context == wrapper && state.contexts == 1 && !state.refused, "XMX did not restore the cached successful context");
  output.Width = 3;
  Check(!generator::Prepare(gpu.list.Get(), &params, output, 1) && state.contexts == 2,
        "XMX failed to retry after recovering the previous size");
  Check(!generator::Prepare(gpu.list.Get(), &params, output, 1) && state.contexts == 2,
        "XMX repeatedly initialized a cached refused shape");
  state = std::move(saved);
  Check(VirtualFree(image, 0, MEM_RELEASE) != 0, "XMX fake runtime cleanup failed");
  generator::ClearFailure();
  std::cout << "PASS XMX refused context invalidation, successful context recovery and refusal cache\n";
}

void XmxCachedShapes(Gpu& gpu) {
  namespace generator = uplift::xmx::generator;
  auto& state = generator::Get();
  auto saved = std::move(state); state = {};
  state.device = gpu.device; state.context = reinterpret_cast<void*>(1);
  state.width = state.height = 2; state.format = DXGI_FORMAT_R32_UINT;
  state.preparedList = gpu.list.Get(); state.contexts = xmx::policy::kMaxContexts;
  state.cachedContexts.push_back({reinterpret_cast<void*>(2), gpu.device, {gpu.device.Get(), 3, 2, DXGI_FORMAT_R32_UINT, 0, 1}});
  Parameters params; D3D12_RESOURCE_DESC output{}; output.Height = 2; output.Format = state.format;
  for (unsigned i = 0; i < 64; ++i) {
    output.Width = i % 2u ? 2u : 3u;
    Check(generator::Prepare(gpu.list.Get(), &params, output, 1), "XMX cached shape refused at retention limit");
    Check(state.contexts == xmx::policy::kMaxContexts && state.cachedContexts.size() == 1u && state.contextResetOwed
          && state.batchFrames == 0 && !state.frames[0].valid && !state.frames[1].valid, "XMX reuse allocated a context or retained stale pair history");
  }
  output.Width = 4;
  Check(!generator::Prepare(gpu.list.Get(), &params, output, 1) && !state.failed, "unseen size permanently disabled XMX at retention limit");
  output.Width = 2;
  Check(generator::Prepare(gpu.list.Get(), &params, output, 1) && !state.refused, "return to active shape did not clear retention refusal");
  output.Width = 4;
  Check(!generator::Prepare(gpu.list.Get(), &params, output, 1), "unseen shape bypassed retention bound");
  output.Width = 3;
  Check(generator::Prepare(gpu.list.Get(), &params, output, 1) && !state.refused, "return to cached shape did not recover after retention refusal");
  state = std::move(saved); generator::ClearFailure();
  std::cout << "PASS XMX 64 size switches without allocation, history reset and recovery at retention limit\n";
}

// Exercise the production Generate path without running a model: a prepared synthetic context
// reuses already-generated outputs. This checks multi-evaluate timing and capacity fallback.
void XmxPairCopies(Gpu& gpu) {
  namespace generator = uplift::xmx::generator;
  auto& state = generator::Get();
  auto saved = std::move(state);
  state = {};
  const std::array<uint32_t, 4> pixels{1, 2, 3, 4}, zeros{};
  auto color = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, pixels.data(), 4);
  auto depth = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, pixels.data(), 4, generator::kInputState);
  auto motion = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, pixels.data(), 4, generator::kInputState);
  auto output = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, zeros.data(), 4, UAV);
  auto real = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, zeros.data(), 4, UAV);
  state.device = gpu.device; state.context = reinterpret_cast<void*>(1); state.preparedList = gpu.list.Get();
  state.width = state.height = 2; state.format = DXGI_FORMAT_R32_UINT; state.maxFrames = state.modelFrames = 5;
  state.batchPair = 1; state.batchFrames = 5;
  for (auto& image : state.outputs) image = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, pixels.data(), 4, UAV);
  auto& previous = state.frames[0]; previous.valid = true; previous.depth = depth; previous.motion = motion;
  previous.data.depth = generator::Describe(depth.Get()); previous.data.motion = generator::Describe(motion.Get());
  Parameters params; params.Set("DLSSG.Backbuffer", color.Get()); params.Set("DLSSG.Depth", depth.Get());
  params.Set("DLSSG.MVecs", motion.Get()); params.Set("DLSSG.OutputInterpolated", output.Get());
  params.Set("DLSSG.MultiFrameCount", 5u);
  for (unsigned index = 1; index <= 5; ++index) {
    params.Set("DLSSG.MultiFrameIndex", index); bool written = false;
    Check(generator::Generate(gpu.list.Get(), &params, written), "XMX cached output copy failed");
    Check(state.stampSlot == index && state.stampPair[index - 1] == 1,
          "XMX evaluate timing crossed a provider scheduling boundary");
  }
  const auto result = gpu.Readback(output.Get(), UAV);
  // A one-output fallback at a higher multiplier maps every index to frame 1. The real
  // output must still only be copied on requested index 1, not on each repeated frame.
  state.maxFrames = state.modelFrames = 1; state.lastGenerated = true;
  params.Set("DLSSG.OutputReal", real.Get()); params.Set("DLSSG.MultiFrameIndex", 2u);
  bool written = false;
  Check(generator::Generate(gpu.list.Get(), &params, written) && !written, "XMX repeated a real-frame output copy");
  const auto untouched = gpu.Readback(real.Get(), UAV);
  gpu.Submit();
  generator::ReadStamps(true);
  Check(state.gpuStageSamples == 6 && state.gpuStageTotalUs[1] == 0,
        "XMX copy-only samples reported generator work or lost an evaluate");
  for (unsigned y = 0; y < 2; ++y) for (unsigned x = 0; x < 2; ++x)
    Check(result.At<uint32_t>(x, y) == pixels[y * 2 + x] && untouched.At<uint32_t>(x, y) == 0,
          "XMX cached/repeated outputs changed pixels");
  state = std::move(saved);
  std::cout << "PASS XMX per-evaluate timestamps, copy-only stages and no repeated real-output copy at capacity fallback\n";
}

void XmxInputs(Gpu& gpu) {
  namespace generator = uplift::xmx::generator;
  namespace policy = uplift::xmx::policy;
  Parameters params;
  const auto setArea = [&](const char* prefix, policy::Area area) {
    const std::string key(prefix);
    params.Set((key + "SubrectBaseX").c_str(), area.x);
    params.Set((key + "SubrectBaseY").c_str(), area.y);
    params.Set((key + "SubrectWidth").c_str(), area.width);
    params.Set((key + "SubrectHeight").c_str(), area.height);
  };
  setArea("DLSSG.Depth", {2, 1, 4, 2});
  setArea("DLSSG.MVecs", {1, 0, 4, 2});
  generator::FrameData frame{};
  frame.depth.width = frame.motion.width = 8;
  frame.depth.height = frame.motion.height = 4;
  generator::MatchDepthAndMotion(&params, frame);
  Check(frame.depth.baseX == 2 && frame.depth.baseY == 1 && frame.motion.baseX == 1 &&
        frame.depth.width == 4 && frame.motion.height == 2, "XMX ignored declared areas on equal-sized textures");
  setArea("DLSSG.Depth", {7, 3, 4, 2});
  setArea("DLSSG.MVecs", {});
  frame = {}; frame.depth.width = frame.motion.width = 8; frame.depth.height = frame.motion.height = 4;
  generator::MatchDepthAndMotion(&params, frame);
  Check(frame.depth.width == 8 && frame.depth.baseX == 0, "XMX invalid area did not fall back to full texture");
  setArea("DLSSG.Depth", {});
  frame = {}; frame.depth.width = 1368; frame.depth.height = 1024; frame.motion.width = 1367; frame.motion.height = 769;
  generator::MatchDepthAndMotion(&params, frame);
  Check(frame.depth.height == 1024, "XMX silently cropped unrelated inputs");

  std::array<uint32_t, 32> pixels{}, zeros{};
  for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<uint32_t>(i + 1);
  auto source = gpu.Texture(8, 4, DXGI_FORMAT_R32_UINT, pixels.data(), 4);
  auto target = gpu.Texture(8, 4, DXGI_FORMAT_R32_UINT, zeros.data(), 4);
  auto full = gpu.Texture(8, 4, DXGI_FORMAT_R32_UINT, zeros.data(), 4);
  auto mismatch = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, zeros.data(), 4);
  {
    generator::CopyBatch copies(gpu.list.Get());
    Check(copies.Add(target.Get(), READ, source.Get(), READ, {2, 1, 4, 2}), "XMX area copy refused");
    Check(copies.Add(full.Get(), READ, source.Get(), READ, {7, 3, 4, 2}), "XMX invalid area fallback refused");
    Check(!copies.Add(mismatch.Get(), READ, source.Get(), READ), "XMX accepted incompatible copy shapes");
  }
  const auto clipped = gpu.Readback(target.Get(), READ), unclipped = gpu.Readback(full.Get(), READ);
  auto desc = source->GetDesc();
  auto changed = desc; changed.MipLevels = 2;
  Check(!generator::CopyCompatible(desc, changed), "XMX ignored copy mip counts");
  changed = desc; changed.DepthOrArraySize = 2;
  Check(!generator::CopyCompatible(desc, changed), "XMX ignored copy array counts");
  changed = desc; changed.SampleDesc.Count = 2;
  Check(!generator::CopyCompatible(desc, changed), "XMX ignored copy sample counts");
  Check(generator::CopyArea(changed, {2, 1, 4, 2}) == policy::Area{}, "XMX cropped MSAA texture");
  changed = desc; changed.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  Check(generator::CopyArea(changed, {2, 1, 4, 2}) == policy::Area{}, "XMX cropped depth-stencil texture");
  gpu.Submit();
  for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 8; ++x) {
    const bool inside = x >= 2 && x < 6 && y >= 1 && y < 3;
    Check(clipped.At<uint32_t>(x, y) == (inside ? pixels[y * 8 + x] : 0), "XMX cropped copy lost atlas coordinates");
    Check(unclipped.At<uint32_t>(x, y) == pixels[y * 8 + x], "XMX full-copy fallback changed pixels");
  }

  const std::array<uint32_t, 4> colorPixels{1, 2, 3, 4}, hudPixels{9, 8, 7, 6};
  auto color = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, colorPixels.data(), 4);
  auto hud = gpu.Texture(2, 2, DXGI_FORMAT_R32_UINT, hudPixels.data(), 4, generator::kInputState);
  auto depth = gpu.Texture(8, 4, DXGI_FORMAT_R32_UINT, pixels.data(), 4, generator::kInputState);
  auto motion = gpu.Texture(8, 4, DXGI_FORMAT_R32_UINT, pixels.data(), 4, generator::kInputState);
  setArea("DLSSG.Depth", {2, 1, 4, 2}); setArea("DLSSG.MVecs", {1, 0, 4, 2});
  generator::Copies capture;
  {
    generator::CopyBatch copies(gpu.list.Get());
    Check(generator::CaptureInputs(gpu.device.Get(), copies, capture, &params, color.Get(), depth.Get(), motion.Get(), color.Get()),
          "XMX shared HUD-less capture failed");
  }
  Check(capture.hudless.Get() == capture.backbuffer.Get(), "XMX failed to share identical color/HUD-less input");
  const auto previous = capture.data;
  {
    generator::CopyBatch copies(gpu.list.Get());
    Check(generator::CaptureInputs(gpu.device.Get(), copies, capture, &params, color.Get(), depth.Get(), motion.Get(), hud.Get()),
          "XMX independent HUD-less capture failed");
  }
  Check(capture.hudless.Get() != capture.backbuffer.Get(), "XMX kept stale color/HUD-less alias");
  Check(generator::SameInputLayout(previous, capture.data), "XMX reset unchanged input layout");
  auto shifted = capture.data; shifted.motion.baseX++;
  Check(!generator::SameInputLayout(previous, shifted), "XMX retained history after atlas movement");
  shifted = capture.data; shifted.depth.width--;
  Check(!generator::SameInputLayout(previous, shifted), "XMX retained history after render-size change");
  const auto capturedColor = gpu.Readback(capture.backbuffer.Get(), READ), capturedHud = gpu.Readback(capture.hudless.Get(), READ);
  const auto capturedDepth = gpu.Readback(capture.depth.Get(), READ), capturedMotion = gpu.Readback(capture.motion.Get(), READ);
  gpu.Submit();
  for (unsigned y = 0; y < 2; ++y) for (unsigned x = 0; x < 2; ++x) {
    Check(capturedColor.At<uint32_t>(x, y) == colorPixels[y * 2 + x] && capturedHud.At<uint32_t>(x, y) == hudPixels[y * 2 + x],
          "XMX HUD-less transition overwrote color capture");
  }
  for (unsigned y = 0; y < 2; ++y) for (unsigned x = 0; x < 4; ++x) {
    Check(capturedDepth.At<uint32_t>(x + 2, y + 1) == pixels[(y + 1) * 8 + x + 2] &&
          capturedMotion.At<uint32_t>(x + 1, y) == pixels[y * 8 + x + 1], "XMX capture copied wrong active pixels");
  }
  std::cout << "PASS XMX declared atlas areas, crop pixels, copy validation, history and HUD-less alias transitions\n";
}

void XmxCopyBenchmark(Gpu& gpu) {
  namespace generator = uplift::xmx::generator;
  constexpr UINT pairs = 7, repeats = 32, queries = pairs * 4;
  auto source = gpu.Texture(2560, 1440, DXGI_FORMAT_R32G32_FLOAT, nullptr, 8);
  auto target = gpu.Texture(2560, 1440, DXGI_FORMAT_R32G32_FLOAT, nullptr, 8);
  ComPtr<ID3D12QueryHeap> heap;
  D3D12_QUERY_HEAP_DESC desc{}; desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; desc.Count = queries;
  Hr(gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap)));
  auto readback = gpu.Buffer(queries * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK);
  uint64_t frequency{}; Hr(gpu.queue->GetTimestampFrequency(&frequency));
  for (UINT pair = 0; pair < pairs; ++pair) for (UINT order = 0; order < 2; ++order) {
    const UINT mode = order ^ (pair & 1u), slot = pair * 4 + mode * 2;
    gpu.list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot);
    for (UINT i = 0; i < repeats; ++i) {
      generator::CopyBatch copies(gpu.list.Get());
      copies.Add(target.Get(), READ, source.Get(), READ, mode ? uplift::xmx::policy::Area{320, 180, 1920, 1080}
                                                           : uplift::xmx::policy::Area{});
    }
    gpu.list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot + 1);
  }
  gpu.list->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, queries, readback.Get(), 0);
  gpu.Submit();
  void* mapped{}; const D3D12_RANGE range{0, queries * sizeof(uint64_t)};
  Hr(readback->Map(0, &range, &mapped));
  const auto* stamps = static_cast<const uint64_t*>(mapped);
  std::array<double, pairs - 1> full{}, cropped{};
  for (UINT pair = 1; pair < pairs; ++pair) for (UINT mode = 0; mode < 2; ++mode) {
    const UINT slot = pair * 4 + mode * 2;
    Check(stamps[slot + 1] > stamps[slot], "invalid XMX copy benchmark timestamps");
    (mode ? cropped : full)[pair - 1] = double(stamps[slot + 1] - stamps[slot]) * 1e6 / frequency / repeats;
  }
  const D3D12_RANGE none{}; readback->Unmap(0, &none);
  std::sort(full.begin(), full.end()); std::sort(cropped.begin(), cropped.end());
  const double fullUs = (full[2] + full[3]) / 2, croppedUs = (cropped[2] + cropped[3]) / 2;
  std::cout << "XMX copy benchmark: 2560x1440 RG32F full " << fullUs << " us, 1920x1080 area "
            << croppedUs << " us (" << (1 - croppedUs / fullUs) * 100 << "% less GPU time); "
            << repeats << " copies/sample, 6 alternating-order samples after warmup; excludes XeFG kernels\n";
}

void XmxLayout(const std::filesystem::path& fgPath, const std::filesystem::path& llPath) {
  constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
  const HMODULE fg = LoadLibraryExW(fgPath.c_str(), nullptr, flags);
  const HMODULE ll = LoadLibraryExW(llPath.c_str(), nullptr, flags);
  Check(fg && ll, "XMX layout test could not load the supplied runtime pair");
  const auto frame = xess_layout::Discover(fg, true), latency = xess_layout::Discover(ll, false);
  Check(frame.addresses.contains(0x19fda0) &&
        (latency.addresses.contains(0xD1B0) || latency.addresses.contains(0xD1C9)), "XMX layout bindings incomplete");
  std::cout << "PASS read-only real XeFG/XeLL layout witnesses: " << frame.addresses.size() << "/"
            << latency.addresses.size() << " bindings, override offset " << frame.overrideCount << '\n';
  FreeLibrary(ll); FreeLibrary(fg);
}

void NativeModes() {
  constexpr std::array modes = {ui::NativeNrMode::OFF, ui::NativeNrMode::PARAMETERS, ui::NativeNrMode::AFTER, ui::NativeNrMode::REPLACE};
  const auto* descriptor = ui::FindSetting("NativeNrMode");
  Check(descriptor && descriptor->kind == ui::SettingKind::CHOICE && descriptor->choices.size() == modes.size(),
        "native NR mode choice not found");
  for (const bool enabled : {false, true}) for (const auto mode : modes) {
    ui::Settings settings; settings.enabled = enabled; settings.native_nr_mode = mode;
    settings.style = 2u; settings.intensity = .4f; settings.local_tone = .3f; settings.local_structure = .2f;
    settings.skin_structure = .1f; settings.auto_mask = false; settings.mask_blend_mode = 3u;
    const auto controls = ui::NativeNrParameterOverrides(settings);
    Check(controls.has_value() == (enabled && mode == ui::NativeNrMode::PARAMETERS), "native parameter override ignored the mode or master switch");
    if (controls) Check(*controls == nr::Controls{.intensity = .4f, .local_tone = .3f, .local_structure = .2f,
        .auto_mask = false, .skin_structure = .1f, .style = 2u}, "native parameter controls changed");
    Check(ui::ToSessionOptions(settings).enabled == enabled, "native mode overrode the master switch for fallback");
    const auto frame = addon::BuildFrameSettings({.settings = &settings});
    Check(frame.native_nr_mode == settings.native_nr_mode, "frame settings lost the selected native NR mode");
    Check(frame.session.enabled == enabled, "frame settings lost the ordinary fallback session");
  }
  struct Store final : ui::ConfigStore {
    std::unordered_map<std::string, std::string> values;
    std::optional<std::string> Get(std::string_view key) const override {
      const auto found = values.find(std::string(key));
      return found == values.end() ? std::nullopt : std::optional(found->second);
    }
    void Set(std::string_view key, std::string_view value) override {
      values[std::string(key)] = value;
    }
  } store;
  constexpr std::array<std::string_view, 3> old_keys = {"OverrideNativeNrParameters", "UpliftAfterNativeNr", "ReplaceNativeNr"};
  for (size_t index = 0u; index < modes.size(); ++index) {
    ui::Settings settings; settings.enabled = true;
    Check(ui::ApplySettingText(settings, *descriptor, std::to_string(index)) == std::errc{}
        && settings.native_nr_mode == modes[index], "native NR mode index changed");
    ui::SaveSettings(settings, &store);
    Check(store.Get("NativeNrMode") == std::to_string(index), "native NR mode was not saved under its single key");
    std::vector<std::string> warnings;
    const auto loaded = ui::LoadSettings(store, &warnings);
    Check(warnings.empty() && loaded.native_nr_mode == modes[index] && loaded.enabled, "native NR mode did not round-trip");
    for (const auto key : old_keys) {
      Check(!ui::FindSetting(key) && !store.Get(key), "obsolete native NR switch is still in the schema");
    }
    ui::ResetSetting(&settings, *descriptor);
    Check(settings.native_nr_mode == ui::NativeNrMode::OFF && settings.enabled, "native NR mode reset changed Enable");
    settings.native_nr_mode = modes[index];
    ui::ResetSection(&settings, ui::SettingSection::ADVANCED);
    Check(settings.native_nr_mode == ui::NativeNrMode::OFF && settings.enabled, "advanced reset did not reset native NR mode");
  }
  for (const auto text : {"-1", "4", "255", "1.5", "garbage"}) {
    ui::Settings settings; settings.native_nr_mode = ui::NativeNrMode::REPLACE;
    Check(ui::ApplySettingText(settings, *descriptor, text) != std::errc{}
        && settings.native_nr_mode == ui::NativeNrMode::REPLACE, "invalid native NR mode changed the current choice");
    store.Set("NativeNrMode", text);
    std::vector<std::string> warnings;
    Check(ui::LoadSettings(store, &warnings).native_nr_mode == ui::NativeNrMode::OFF && warnings.size() == 1u,
          "invalid saved native NR mode did not fall back to Off");
  }
  ui::Settings invalid; invalid.native_nr_mode = static_cast<ui::NativeNrMode>(255u);
  Check(ui::Sanitized(invalid).native_nr_mode == ui::NativeNrMode::OFF, "invalid in-memory native NR mode was not sanitized");
  store.values.clear();
  for (const auto key : old_keys) store.Set(key, "1");
  Check(ui::LoadSettings(store, nullptr).native_nr_mode == ui::NativeNrMode::OFF, "obsolete native NR switches were migrated");
  std::cout << "PASS native NR mode choice, master switch, config round-trip, validation and resets\n";
}
void OrdinaryDepthDirection() {
  const std::array<std::optional<bool>, 3> choices = {std::nullopt, false, true};
  for (const bool inverted : {false, true}) for (const auto override_depth : choices) {
    ngx_hooks::DlssFrame frame;
    frame.snapshot.flags = inverted ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0;
    sources::AfterDlssConfig config;
    config.depth_inverted = override_depth;
    const auto game = sources::ReadGameFrame(frame, nullptr, {}, false, config);
    Check(game.inputs.depth_inverted == int(override_depth.value_or(inverted)), "ordinary DLSS depth direction changed");
  }
  std::cout << "PASS ordinary DLSS depth direction and panel override\n";
}

struct Runtime final : nr::Host {
  nr::EvaluateInputs last; bool fail = false, shift_color = false;
  nr::CreateInfo last_create;
  nr::Controls last_controls;
  struct Feature final : nr::FeatureInterface {
    Runtime& host; nr::Size size; bool created = false;
    explicit Feature(Runtime& value) : host(value) {}
    NVSDK_NGX_Result Create(ID3D12GraphicsCommandList*, const nr::CreateInfo& info) override { host.last_create = info; size = info.capacity; created = true; return NVSDK_NGX_Result_Success; }
    NVSDK_NGX_Result Evaluate(ID3D12GraphicsCommandList* list, const nr::EvaluateInputs& inputs, const nr::Controls& controls) override {
      host.last = inputs; host.last_controls = controls; if (host.fail) return NVSDK_NGX_Result_Fail;
      Barrier(list, inputs.color, READ, D3D12_RESOURCE_STATE_COPY_SOURCE); Barrier(list, inputs.output, UAV, D3D12_RESOURCE_STATE_COPY_DEST);
      if (host.shift_color) {
        const auto desc = inputs.color->GetDesc(); const UINT half = static_cast<UINT>(desc.Width) / 2u;
        const D3D12_TEXTURE_COPY_LOCATION from{.pResource = inputs.color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        const D3D12_TEXTURE_COPY_LOCATION to{.pResource = inputs.output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_BOX box{half, 0u, 0u, static_cast<UINT>(desc.Width), desc.Height, 1u};
        list->CopyTextureRegion(&to, 0u, 0u, 0u, &from, &box);
        box.left = 0u; box.right = half; list->CopyTextureRegion(&to, half, 0u, 0u, &from, &box);
      } else list->CopyResource(inputs.output, inputs.color);
      Barrier(list, inputs.color, D3D12_RESOURCE_STATE_COPY_SOURCE, READ);
      Barrier(list, inputs.output, D3D12_RESOURCE_STATE_COPY_DEST, UAV); return NVSDK_NGX_Result_Success;
    }
    NVSDK_NGX_Result Release() override { created = false; return NVSDK_NGX_Result_Success; }
    void Abandon() override { created = false; }
    bool Created() const override { return created; } nr::Size Capacity() const override { return size; }
  };
  NVSDK_NGX_Result LoadRuntime() override { return NVSDK_NGX_Result_Success; }
  void UnloadRuntime() override {} void AbandonRuntime() override {}
  std::unique_ptr<nr::FeatureInterface> NewFeature() override { return std::make_unique<Feature>(*this); }
  nr::MemoryInfo QueryMemory() override { return {32ull << 30u, 0u}; }
  std::optional<uint64_t> QueryRuntimeBytes() override { return std::nullopt; }
  std::chrono::steady_clock::time_point Now() override { return std::chrono::steady_clock::now(); }
  void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) override { Barrier(list, image, before, after); }
};
void CaptureAndPolicy(Gpu& gpu) {
  struct StrictParameters : Parameters {
    void CheckRead(const char* key) const {
      const std::string_view name(key);
      if (name == nr::keys::ENABLED || name == nr::keys::DEPTH_INVERTED) return;
      for (const auto& input : {nr::keys::COLOR, nr::keys::OUTPUT, nr::keys::DEPTH, nr::keys::MVEC}) {
        if (name == input.resource || name == input.subrect.base_x || name == input.subrect.base_y
            || name == input.subrect.width || name == input.subrect.height) return;
      }
      throw std::runtime_error("forbidden native parameter read: " + std::string(key));
    }
#define STRICT_GET(Type) NVSDK_NGX_Result Get(const char* key, Type* value) const override { CheckRead(key); return Parameters::Get(key, value); }
    STRICT_GET(unsigned long long) STRICT_GET(float) STRICT_GET(double) STRICT_GET(unsigned int) STRICT_GET(int)
    STRICT_GET(ID3D11Resource*) STRICT_GET(ID3D12Resource*) STRICT_GET(void*)
#undef STRICT_GET
  } parameters;
  auto color = gpu.Texture(672u, 384u, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4u);
  auto output = gpu.Texture(672u, 384u, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4u, UAV);
  parameters.Set(nr::keys::COLOR.resource, color.Get());
  parameters.Set(nr::keys::OUTPUT.resource, output.Get());
  parameters.Set(nr::keys::DEPTH.resource, color.Get());
  parameters.Set(nr::keys::MVEC.resource, color.Get());
  for (const auto& input : {nr::keys::COLOR, nr::keys::OUTPUT, nr::keys::DEPTH, nr::keys::MVEC}) {
    parameters.Set(input.subrect.base_x, 32u); parameters.Set(input.subrect.base_y, 24u);
  }
  ngx_hooks::FeatureRecord record;
  record.snapshot.flags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
  record.snapshot.render = {13u, 17u};
  auto frame = ngx_hooks::CaptureNativeNrFrame(parameters, nullptr, record);
  Check(frame.color == color.Get() && frame.output == output.Get() && frame.depth == color.Get()
      && frame.motion_vectors == color.Get() && frame.color_region.x == 32u
      && frame.output_region.width == 640u && frame.output_region.height == 360u,
      "three input/destination capture or atlas geometry changed");
  Check(frame.snapshot.flags == 0 && !frame.reset && !frame.exposure_texture && frame.mv_scale_x == 1.f
      && frame.mv_scale_y == 1.f && frame.pre_exposure == 1.f && frame.exposure_scale == 1.f
      && frame.jitter_x == 0.f && frame.render == nr::Size{640u, 360u}, "native processing metadata leaked through capture");
  Check(ngx_hooks::NativeNrEnabled(frame), "absent Enabled should default on");
  Check(!frame.native_nr->depth_inverted, "absent native DepthInverted should default off");
  for (const bool enabled : {false, true}) {
    parameters.Set(nr::keys::ENABLED, int(enabled));
    Check(ngx_hooks::NativeNrEnabled(ngx_hooks::CaptureNativeNrFrame(parameters, nullptr, {})) == enabled, "signed Enabled lost");
    parameters.Set(nr::keys::ENABLED, unsigned(enabled));
    Check(ngx_hooks::NativeNrEnabled(ngx_hooks::CaptureNativeNrFrame(parameters, nullptr, {})) == enabled, "unsigned Enabled lost");
  }
  for (const bool unsigned_flag : {false, true}) {
    for (const auto inverted : std::array<std::optional<bool>, 4>{true, false, true, std::nullopt}) {
      if (!inverted) parameters.values.erase(nr::keys::DEPTH_INVERTED);
      else if (unsigned_flag) parameters.Set(nr::keys::DEPTH_INVERTED, unsigned(*inverted));
      else parameters.Set(nr::keys::DEPTH_INVERTED, int(*inverted));
      auto captured = ngx_hooks::CaptureNativeNrFrame(parameters, nullptr, record);
      Check(captured.native_nr->depth_inverted == inverted.value_or(false), "native DepthInverted capture or missing-field fallback failed");
      captured.snapshot = record.snapshot;  // unrelated create flags must not replace native depth metadata
      for (const auto direction : std::array<std::optional<bool>, 3>{std::nullopt, false, true}) {
        sources::AfterDlssConfig config;
        config.depth_inverted = direction;
        const auto game = sources::ReadGameFrame(captured, output.Get(), captured.output_region, false, config);
        Check(game.inputs.depth.resource == color.Get() && game.inputs.depth.rect.x == 32u && game.inputs.depth.rect.y == 24u
            && game.inputs.depth_inverted == int(direction.value_or(inverted.value_or(false))),
            "native depth and direction did not stay paired or ignored the explicit override");
      }
    }
  }
  // Even an unsanitized caller cannot forward native controls into Uplift.
  frame.snapshot = record.snapshot; frame.reset = true;
  frame.exposure_texture = color.Get(); frame.pre_exposure = .01f; frame.exposure_scale = 20.f;
  frame.mv_scale_x = 17.f; frame.mv_scale_y = -13.f;
  for (const auto direction : std::array<std::optional<bool>, 3>{std::nullopt, false, true}) {
    sources::AfterDlssConfig config;
    config.motion_scale_x = .75f; config.motion_scale_y = -1.25f; config.depth_inverted = direction;
    config.encoding = color::Encoding::SRGB; config.diffuse_white_nits = 200.f;
    config.transfer_strength = .4f; config.color_strength = .3f;
    const auto game = sources::ReadGameFrame(frame, output.Get(), frame.output_region, false, config);
    Check(game.target.source.resource == color.Get() && game.target.source.rect.x == 32u
        && game.target.source_state == READ && game.inputs.depth.resource == color.Get()
        && game.inputs.motion.resource == color.Get(), "Color/Depth/Motion bindings lost");
    Check(!game.target.exposure && game.target.exposure_factor == 1.f && game.target.encoding == color::Encoding::SRGB
        && game.target.diffuse_white_nits == 200.f && game.target.transfer_strength == .4f && game.target.color_strength == .3f
        && game.inputs.motion_scale_x == .75f && game.inputs.motion_scale_y == -1.25f
        && game.inputs.depth_inverted == int(direction.value_or(false)) && !game.inputs.reset_hint,
        "native settings overrode Uplift processing parameters");
    Check(!game.inputs.control_mask.resource && !game.inputs.backbuffer.resource && !game.inputs.ui.resource
        && !game.inputs.ui_alpha.resource && !game.inputs.ui_correction, "forbidden native auxiliary input forwarded");
    config.motion_vectors = false;
    Check(!sources::ReadGameFrame(frame, output.Get(), frame.output_region, false, config).inputs.motion.resource, "panel motion None ignored");
  }
  constexpr std::array encodings = {color::Encoding::AUTO, color::Encoding::LINEAR_BT709, color::Encoding::SRGB,
                                    color::Encoding::PQ_BT2100, color::Encoding::SCRGB, color::Encoding::SCRGB_NL};
  for (const auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}) {
    const bool fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    auto input = gpu.Texture(16u, 16u, format, nullptr, fp16 ? 8u : 4u);
    auto native = frame; native.color = input.Get();
    for (const auto encoding : encodings) {
      sources::AfterDlssConfig config; config.encoding = encoding;
      const auto expected = encoding == color::Encoding::AUTO
          ? (fp16 ? color::Encoding::SCRGB : color::Encoding::SRGB) : encoding;
      Check(sources::ReadGameFrame(native, nullptr, {}, false, config).target.encoding == expected,
            "native explicit encoding or automatic UNORM/FP16 fallback changed");
    }
  }
  for (const bool native : {false, true}) for (const bool hdr : {false, true}) for (const auto encoding : encodings) {
    ngx_hooks::DlssFrame input;
    if (native) input.native_nr.emplace();
    input.snapshot.flags = hdr ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR : 0;
    sources::AfterDlssConfig config; config.encoding = encoding;
    const auto expected = encoding == color::Encoding::AUTO
        ? (!native && hdr ? color::Encoding::LINEAR_BT709 : color::Encoding::SRGB) : encoding;
    Check(sources::ReadGameFrame(input, nullptr, {}, false, config).target.encoding == expected,
          "explicit encoding, ordinary HDR inference or missing native Color fallback changed");
  }
  gpu.Submit();
  std::cout << "PASS strict native read allowlist, three visual inputs, signed/unsigned depth direction, missing-field fallback and explicit overrides\n";
  std::cout << "PASS explicit SDR/HDR encodings, native UNORM/FP16/missing-Color fallback and ordinary HDR inference\n";
}
void ViewportLifetime() {
  addon::slnr::ViewportOptions<uint32_t> options;
  for (uint32_t id = 0u; id < 8u; ++id) {
    const auto entry = options.GetOrInsert(id);
    Check(entry != nullptr, "viewport slot rejected before cap");
    *entry = id + 1u;
  }
  Check(!options.GetOrInsert(8u), "viewport cap not enforced");
  sl::ViewportHandle freed(3u);
  sl::ViewportHandle kept(4u);
  sl::BaseStructure chain({}, sl::kStructVersion1);
  chain.next = &freed;
  const sl::BaseStructure* inputs[] = {nullptr, &chain};
  const auto current = [&] { return addon::slnr::FindEvaluateViewport(inputs, 2u); };
  Check(current() == &freed && *options.Find(*current()) == 4u, "NR evaluate did not find its own viewport's options");
  const auto on_free = [&](sl::Feature feature, sl::Result result) {
    if (addon::slnr::FreedNrViewport(feature, freed, result)) options.Erase(freed);
  };
  on_free(sl::kFeatureDLSS_NR, sl::Result::eErrorInvalidParameter);
  on_free(sl::kFeatureDLSS, sl::Result::eOk);
  Check(options.Find(*current()) && !options.GetOrInsert(8u), "failed/other-feature release invalidated NR options");
  Check(!addon::slnr::FreedNrViewport(sl::kFeatureDLSS_NR, chain, sl::Result::eOk), "non-viewport free was accepted");
  on_free(sl::kFeatureDLSS_NR, sl::Result::eOk);
  Check(!options.Find(*current()) && options.GetOrInsert(8u), "freed options still replayable or viewport slot not reclaimed");
  chain.next = &kept;
  Check(current() == &kept && *options.Find(*current()) == 5u, "free evicted another viewport's options");
  inputs[1] = nullptr;
  Check(!current(), "missing NR viewport selected an unrelated cache entry");
  std::cout << "PASS Streamline NR viewport selection, free success/failure isolation and cache reuse\n";
}

void PresetRestoreRetry() {
  addon::slnr::PresetSubmission state;
  const auto now = addon::slnr::PresetSubmission::Clock::now();
  const auto error = sl::Result::eErrorInvalidParameter;
  using namespace std::chrono_literals;
  Check(state.ShouldReplay(2u, now), "initial panel choice was not pending");
  state.Complete(2u, 0x80000002u, false, sl::Result::eOk, now);
  Check(!state.ShouldReplay(2u, now), "accepted choice remained pending");
  state.Complete(0u, 0x80000001u, false, error, now);
  Check(state.accepted == 2u && state.effective == 0x80000002u && !state.ShouldReplay(0u, now + 999ms),
        "failed restore changed the effective preset or ignored backoff");
  Check(state.ShouldReplay(0u, now + 1s) && state.ShouldReplay(2u, now), "failed restore was abandoned or blocked a new choice");
  state.Complete(0u, 0x80000001u, false, sl::Result::eOk, now + 1s);
  Check(!state.ShouldReplay(0u, now + 2s) && state.effective == 0x80000001u, "successful restore was not committed");
  state.Complete(2u, 0x80000001u, true, error, now + 2s);
  Check(!state.refused && state.ShouldReplay(2u, now + 3s), "failed fallback was treated as an accepted refusal");
  state.Complete(2u, 0x80000001u, true, sl::Result::eOk, now + 3s);
  Check(state.refused == 2u && !state.ShouldReplay(2u, now + 4s), "successful fallback kept retrying a rejected override");
  std::cout << "PASS Streamline NR preset restore failure, backoff and successful retry\n";
}

void FrameReservation() {
  addon::NativeNrFrame frame;
  Check(!frame.ReservesGameListRoute(), "idle native NR reserved an ordinary DLSS frame");
  frame.native_site = true;
  Check(frame.ReservesGameListRoute() && !frame.NativeOwns(),
        "an actual enabled native site failed to reserve its frame");
  Check(frame.Close().ReservesGameListRoute() && !frame.ReservesGameListRoute(),
        "a native reservation leaked past its Present boundary");
  frame.ordinary_dlss_applied = true;
  int first_output = 0, second_output = 0;
  Check(!frame.CanApplyNative(&first_output),
        "a late native handle could run NR again after ordinary DLSS had applied it");
  (void)frame.Close();
  for (const bool reverse : {false, true}) {
    const void* other = reverse ? &first_output : &second_output;
    const void* main = reverse ? &second_output : &first_output;
    frame.MarkGameOutput(other);
    Check(frame.CanApplyNative(main) && !frame.CanApplyNative(other), "successful original call claimed another output");
    frame.MarkGameOutput(main);
    Check(frame.ReservesGameListRoute(), "a native game output did not reserve the DLSS route");
    Check(!frame.CanApplyNative(main) && frame.Close().GameOwns(main), "same-output duplicate escaped ownership");
  }
}

void NativeRoutingAndOwnership(Gpu& gpu) {
  auto fake = std::make_unique<Runtime>();
  Runtime* const runtime = fake.get();
  std::string error;
  auto context = addon::DeviceContext::Create(gpu.device.Get(), {}, &error, {.host = std::move(fake)});
  Check(context != nullptr, error.c_str());
  constexpr UINT width = 672u, height = 384u;
  std::vector<uint32_t> source(size_t(width) * height, 0xff303030u), sentinel(size_t(width) * height, 0xffb0b0b0u);
  for (UINT y = 12u; y < 372u; ++y) for (UINT x = 16u; x < 656u; ++x) source[size_t(y) * width + x] = 0xff606060u;
  auto color = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, source.data(), 4u);
  auto output = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, sentinel.data(), 4u, UAV);
  auto alias = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, source.data(), 4u, UAV);
  auto backbuffer = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, sentinel.data(), 4u, D3D12_RESOURCE_STATE_PRESENT,
      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
  struct Host final : sources::DlssFrameHost, addon::FrameHost {
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Resource* target = nullptr;
    std::vector<uint64_t> tokens;
    ID3D12GraphicsCommandList* NativeList() override { return list; }
    bool StateKnown() override { return true; }
    void ReplayState(state::RestoreMode) override {}
    void AttachToken(uint64_t token) override { tokens.push_back(token); }
    void FlushPending() override {}
    void TargetBarrier(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) override { Barrier(list, target, before, after); }
  } host;
  host.list = gpu.list.Get();
  host.target = backbuffer.Get();
  addon::FrameSettings settings;
  settings.session.enabled = true;
  settings.session.pass_count = 2u;
  settings.session.performance = 5u;
  settings.controls.mask_blend_mode = 2u;
  settings.source = ui::PlacementSource::PRESENT;
  settings.native_nr_mode = ui::NativeNrMode::REPLACE;
  settings.encoding = color::Encoding::SRGB;
  const addon::FrameFacts facts = {.game_facing_present = true, .effects_on = true, .split_capable = true};
  const auto now = [] { return std::chrono::steady_clock::now(); };
  const auto begin = [&](bool marker = false) { return context->BeginFrame(gpu.queue.Get(), settings, facts, {.resource = backbuffer.Get()}, marker, now()); };
  const auto submit = [&] {
    gpu.Submit();
    context->SubmitTokens(host.tokens, gpu.queue.Get(), GetCurrentThreadId(), now());
    context->StampThread(GetCurrentThreadId());
    context->DropTokens(host.tokens);  // Gpu::Submit also resets the list; mirror the add-on's reset notification.
    host.tokens.clear();
  };
  const auto check_present = [&] {
    const auto point = begin();
    Check(point == addon::TriggerPoint::PRESENT && context->FrameReady(), "inactive native NR did not restore Source = Present");
    const auto status = context->Status();
    Check(status.group_count == 1u && status.groups[0].stage == addon::Stage::PRESENT && status.groups[0].count == 2u,
          "ordinary Present did not configure the full Session chain");
    Check(context->OnBeginEffects(false) == addon::TriggerPoint::NONE && context->OnTechnique(true) == addon::TriggerPoint::NONE,
          "ordinary Present also armed an effects trigger");
    return point;
  };
  for (unsigned i = 0u; i < 1000u && context->NrState() != nr::SessionState::ACTIVE; ++i) { begin(); Sleep(1u); }
  Check(context->NrState() == nr::SessionState::ACTIVE, "native routing runtime did not load");
  ngx_hooks::DlssFrame frame = {.color = color.Get(), .output = output.Get(), .color_region = {16u, 12u, 640u, 360u},
                                .output_region = {8u, 4u, 640u, 360u}};
  frame.native_nr.emplace().enabled = false;
  for (const auto mode : {ui::NativeNrMode::PARAMETERS, ui::NativeNrMode::AFTER, ui::NativeNrMode::REPLACE}) {
    settings.native_nr_mode = mode;
    begin();
    context->MarkNativeNrPassthrough(frame);
    const auto idle = context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, check_present());
    Check(idle.nr_applied && idle.passes_run == 2u, "disabled native call blocked ordinary Uplift NR");
    Check(runtime->last_create.performance == 5u && runtime->last_controls.mask_blend_mode == 2u,
          "restored NR options did not reach Session creation and evaluation");
    submit();
    frame.native_nr->enabled = true;
    context->MarkNativeNrPassthrough(frame);
    Check(begin() == addon::TriggerPoint::NONE && !context->FrameReady(), "ordinary NR stacked on an active native frame");
    check_present();
    frame.native_nr->enabled = false;
  }
  frame.native_nr->enabled = true;
  const auto replace = [&](ngx_hooks::DlssFrame input) {
    return context->OnNativeNrEvaluate(input, host, now(), ui::NativeNrMode::REPLACE);
  };
  const auto check_no_retry = [&] {
    const auto point = begin(true);
    Check(point == addon::TriggerPoint::NONE && !context->FrameReady(), "failed native NR armed a Present retry");
    Check(!context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, addon::TriggerPoint::PRESENT).nr_applied,
          "failed native NR ran through a stale Present callback");
    Check(context->OnBeginEffects(true) == addon::TriggerPoint::NONE && context->OnTechnique(true) == addon::TriggerPoint::NONE,
          "failed native NR armed a delayed effects retry");
  };
  auto invalid = frame;
  invalid.color = nullptr;
  Check(replace(invalid).reason == nr::SkipReason::INVALID_INPUT, "replacement treated missing Color as the output image");
  check_no_retry();
  invalid = frame; invalid.color_region.width = 639u;
  Check(replace(invalid).reason == nr::SkipReason::INVALID_INPUT, "pipeline admitted mismatched native colour/output extents");
  check_no_retry();
  invalid = frame; invalid.output = backbuffer.Get(); invalid.output_region = {0u, 0u, 640u, 360u};
  Check(replace(invalid).reason == nr::SkipReason::INVALID_INPUT, "pipeline admitted an output without UAV capability");
  check_no_retry();
  runtime->fail = true;
  Check(!replace(frame).nr_applied, "failed replacement would skip the original call");
  auto read = gpu.Readback(output.Get(), UAV); submit();
  Check(read.At<uint32_t>(8u, 4u) == 0xffb0b0b0u, "failed replacement modified Output");
  runtime->fail = false;
  // Even when the original produces no output, a failed replacement never moves the chain to Present.
  check_no_retry();
  read = gpu.Readback(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT); submit();
  Check(read.At<uint32_t>(0u, 0u) == 0xffb0b0b0u, "failed replacement changed the presented image");
  const auto ran = replace(frame);
  Check(ran.nr_applied && ran.passes_run == 2u, "distinct Color/Output replacement did not apply the full native slice");
  read = gpu.Readback(output.Get(), UAV); submit();
  Check(read.At<uint32_t>(8u, 4u) == 0xff606060u && read.At<uint32_t>(0u, 0u) == 0xffb0b0b0u,
        "replacement read stale Output or wrote outside the active region");
  Check(!replace(frame).nr_applied, "second evaluate replaced an already claimed frame");
  Check(begin() == addon::TriggerPoint::NONE && !context->FrameReady(), "Present reprocessed a replaced native frame");
  check_present();  // ownership did not leak through a Present which did not call Run
  // After uses Color too, even when the successful original left a different Output.
  auto after_output = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, sentinel.data(), 4u, UAV);
  auto after_frame = frame;
  after_frame.output = after_output.Get();
  after_frame.snapshot.flags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
  after_frame.exposure_texture = color.Get(); after_frame.pre_exposure = .01f; after_frame.exposure_scale = 20.f;
  after_frame.mv_scale_x = 17.f; after_frame.mv_scale_y = -13.f; after_frame.reset = true;
  settings.native_nr_mode = ui::NativeNrMode::AFTER;
  begin();
  const auto followed = context->OnNativeNrEvaluate(after_frame, host, now(), ui::NativeNrMode::AFTER);
  Check(followed.nr_applied && followed.passes_run == 2u && runtime->last_controls == settings.controls
        && runtime->last_create.performance == settings.session.performance,
        "After did not use Uplift's full chain, model options and controls");
  read = gpu.Readback(after_output.Get(), UAV); submit();
  Check(read.At<uint32_t>(8u, 4u) == 0xff606060u && read.At<uint32_t>(0u, 0u) == 0xffb0b0b0u,
        "After read native Output/exposure instead of Color with Uplift settings");
  Check(begin() == addon::TriggerPoint::NONE, "After did not own Present");
  settings.native_nr_mode = ui::NativeNrMode::REPLACE;
  check_present();
  frame.color = frame.output = alias.Get();
  Check(replace(frame).nr_applied, "aliased Color/Output replacement did not apply");
  read = gpu.Readback(alias.Get(), UAV); submit();
  Check(read.At<uint32_t>(8u, 4u) == 0xff606060u, "aliased replacement ignored the input origin");
  Check(begin() == addon::TriggerPoint::NONE, "aliased replacement did not claim the frame");
  context->MarkNativeNrPassthrough(frame);  // The enabled original succeeded; no Uplift host was needed.
  Check(!replace(frame).nr_applied, "replacement overwrote an earlier native success");
  Check(begin() == addon::TriggerPoint::NONE && !context->FrameReady(), "successful native frame ownership was lost");
  check_present();
  context->MarkNativeNrPassthrough(frame);
  context->CloseNativeNrFrame();  // outer Present rejected before BeginFrame
  check_present();
  auto auxiliary = frame;
  auxiliary.output = output.Get();
  auxiliary.color_region.width = auxiliary.output_region.width = 320u;
  auxiliary.color_region.height = auxiliary.output_region.height = 240u;
  for (const bool auxiliary_first : {false, true}) {
    const auto offer_auxiliary = [&] {
      Check(!context->IsNativeNrPresentCandidate(auxiliary) && !context->OnNativeNrEvaluate(auxiliary, host, now(), ui::NativeNrMode::REPLACE).nr_applied,
            "auxiliary DLSS-NR output entered the primary temporal chain");
      context->MarkNativeNrPassthrough(auxiliary);
    };
    if (auxiliary_first) offer_auxiliary();
    Check(replace(frame).nr_applied, "auxiliary evaluation prevented the primary DLSS-NR replacement");
    if (!auxiliary_first) offer_auxiliary();
    submit();
    Check(begin() == addon::TriggerPoint::NONE, "primary recording did not own Present");
  }
  context->MarkNativeNrPassthrough(auxiliary);
  check_present();  // a successful auxiliary evaluate does not own the primary image
  context->MarkNativeNrPassthrough(frame);
  Check(begin() == addon::TriggerPoint::NONE, "full-frame passthrough without a tracked host armed Present fallback");
  Check(begin(true) == addon::TriggerPoint::NONE && context->FrameReady(), "ordinary Present did not arm its marker");
  context->NoteNativeNrSite();  // a new handle appeared after the ordinary effects trigger was armed
  context->MarkNativeNrPassthrough(frame);
  const auto marker = context->OnTechnique(true);
  Check(marker == addon::TriggerPoint::MARKER && !context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, marker).nr_applied,
        "a delayed effects trigger applied NR after a successful native evaluate");
  Check(begin() == addon::TriggerPoint::NONE && !context->FrameReady(), "effects trigger discarded ownership before Present");
  Check(begin(true) == addon::TriggerPoint::NONE && context->FrameReady(), "ordinary Present did not restore its marker");
  runtime->fail = true;
  Check(!replace(frame).nr_applied, "late native failure unexpectedly completed");
  runtime->fail = false;
  frame.native_nr->enabled = false;
  context->MarkNativeNrPassthrough(frame);
  frame.native_nr->enabled = true;
  const auto failed_marker = context->OnTechnique(true);
  Check(failed_marker == addon::TriggerPoint::MARKER
        && !context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, failed_marker).nr_applied,
        "a delayed effects trigger retried a failed native replacement");
  submit();
  check_no_retry();

  settings.native_nr_mode = ui::NativeNrMode::REPLACE;
  begin();
  frame.serial = 17u;
  frame.native_nr->enabled = true;
  frame.reset = true;
  const auto replaced = context->OnNativeNrEvaluate(frame, host, now(), ui::NativeNrMode::REPLACE);
  Check(replaced.nr_applied && replaced.first_pass_reset, "native replacement did not report the actual first-pass reset");
  const auto duplicate = context->OnNativeNrEvaluate(frame, host, now(), ui::NativeNrMode::REPLACE);
  Check(!duplicate.nr_applied && !duplicate.recorded && duplicate.reason == nr::SkipReason::INACTIVE,
        "a duplicate replacement recorded a second NR chain");
  submit();
  Check(begin() == addon::TriggerPoint::NONE, "recovered replacement armed Present");
  frame.reset = true;  // The game may request resets every frame; Uplift owns its history.

  std::vector<float> depth_pixels(size_t(width) * height, .5f);
  auto depth = gpu.Texture(width, height, DXGI_FORMAT_R32_FLOAT, depth_pixels.data(), sizeof(float));
  auto depth_frame = frame;
  depth_frame.depth = depth.Get();
  depth_frame.depth_region = frame.output_region;
  settings.pre_upscale = false;
  const std::array<std::optional<bool>, 3> depth_choices = {std::nullopt, false, true};
  for (const auto mode : {ui::NativeNrMode::AFTER, ui::NativeNrMode::REPLACE}) {
    settings.native_nr_mode = mode;
    for (const bool create_inverted : {false, true}) for (const bool native_depth : {false, true}) {
      depth_frame.snapshot.flags = create_inverted ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0;
      depth_frame.native_nr->depth_inverted = native_depth;
      depth_frame.reset = native_depth;  // native reset is deliberately ignored
      for (const auto override_depth : depth_choices) {
        settings.depth_inverted = override_depth;
        begin();
        const auto result = context->OnNativeNrEvaluate(depth_frame, host, now(), mode);
        Check(result.nr_applied && result.passes_run == 2u, "native depth-direction check did not run the chain");
        const bool expected = override_depth.value_or(native_depth);
        Check(runtime->last.depth_inverted == int(expected) && runtime->last.depth.resource == depth.Get(),
              "native After/Replace lost depth direction or binding before runtime evaluation");
        submit();
      }
    }
  }
  settings.depth_inverted.reset();
  std::cout << "PASS native After/Replace depth direction reaches runtime with bound depth and two passes\n";

  auto dlss = frame;
  dlss.native_nr.reset();
  dlss.feature = NVSDK_NGX_Feature_SuperSampling;
  dlss.serial = 41u;  // Ordinary DLSS must not reset the native feature's continuous history.
  dlss.snapshot.render = dlss.snapshot.output = {640u, 360u};
  (void)context->OnDlssEvaluate(dlss, host, now());  // first main DLSS sighting
  submit();
  const auto ordinary = [&] {
    const bool before = context->BeforeDlssEvaluate(dlss, host, now()) != nullptr;
    const bool after = context->OnDlssEvaluate(dlss, host, now()).nr_applied;
    return before || after;
  };
  for (const auto source_mode : {ui::PlacementSource::AUTO, ui::PlacementSource::DLSS, ui::PlacementSource::PRESENT})
  for (const auto mode : {ui::NativeNrMode::PARAMETERS, ui::NativeNrMode::AFTER, ui::NativeNrMode::REPLACE}) {
    settings.source = source_mode;
    settings.native_nr_mode = mode;
    for (const bool pre_upscale : {false, true}) {
      settings.pre_upscale = pre_upscale;
      context->CloseNativeNrFrame();
      begin();
      frame.native_nr->enabled = true;
      context->MarkNativeNrPassthrough(frame);
      Check(begin() == addon::TriggerPoint::NONE && !context->FrameReady(), "active native NR did not own the frame");
      const auto ordinary_call = [&] {
        Check(!ordinary(), "ordinary DLSS stole an expected native NR frame");
      };
      for (const bool native_first : {false, true}) {
        if (!native_first) ordinary_call();
        context->NoteNativeNrSite();
        if (mode != ui::NativeNrMode::PARAMETERS) {
          const auto result = context->OnNativeNrEvaluate(frame, host, now(), mode);
          Check(result.nr_applied && result.passes_run == 2u, "active native NR lost priority to ordinary Source");
          if (native_first) Check(!result.first_pass_reset, "ordinary DLSS reset continuous native NR history");
          Check(!context->OnNativeNrEvaluate(frame, host, now(), mode).nr_applied, "native NR ran twice in one frame");
        }
        if (mode != ui::NativeNrMode::REPLACE) context->MarkNativeNrPassthrough(frame);
        if (native_first) ordinary_call();
        frame.native_nr->enabled = false;
        context->MarkNativeNrPassthrough(frame);
        ordinary_call();  // A later disabled call cannot undo this interval's ownership.
        frame.native_nr->enabled = true;
        submit();
        Check(begin() == addon::TriggerPoint::NONE && !context->FrameReady(), "native NR armed a Present retry");
      }
      // Neither a disabled primary call nor an enabled auxiliary view can renew the route.
      frame.native_nr->enabled = false;
      if (mode != ui::NativeNrMode::PARAMETERS) Check(!context->OnNativeNrEvaluate(frame, host, now(), mode).nr_applied,
          "disabled native NR ran Uplift");
      context->MarkNativeNrPassthrough(frame);
      context->MarkNativeNrPassthrough(auxiliary);  // Auxiliary views cannot renew primary-native activity.
      ordinary_call();
      submit();
      const auto point = begin();
      if (source_mode == ui::PlacementSource::PRESENT) {
        Check(context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, point).nr_applied, "absent native NR did not restore Source = Present");
      } else if (pre_upscale) {
        Check(context->BeforeDlssEvaluate(dlss, host, now()) != nullptr, "absent native NR did not restore Source before upscaling");
        Check(!context->OnDlssEvaluate(dlss, host, now()).nr_applied, "pre-upscale Source ran a second NR after DLSS");
      } else {
        const auto fallback = context->OnDlssEvaluate(dlss, host, now());
        Check(fallback.nr_applied, "inactive native NR did not restore Source after DLSS");
      }
      submit();
    }
  }
  struct TriggerLog {
    std::string last;
    ~TriggerLog() { nr::SetLogSink(nullptr, nullptr, nr::LogLevel::INFO); }
  } trigger_log;
  nr::SetLogSink([](nr::LogLevel, std::string_view line, void* user) {
    if (line.starts_with("NR trigger: ")) static_cast<TriggerLog*>(user)->last = line;
  }, &trigger_log, nr::LogLevel::INFO);
  for (const auto mode : {ui::NativeNrMode::AFTER, ui::NativeNrMode::REPLACE}) for (const bool pre_upscale : {false, true}) {
    trigger_log.last = {};
    settings.source = ui::PlacementSource::AUTO;
    settings.pre_upscale = pre_upscale;
    settings.native_nr_mode = mode;
    context->CloseNativeNrFrame();
    begin();
    Check(ordinary() && trigger_log.last == (pre_upscale ? "NR trigger: before upscaling" : "NR trigger: after DLSS"),
          "Auto did not run ordinary NR before the first native sighting");
    frame.native_nr->enabled = true;
    context->NoteNativeNrSite();
    const auto late = context->OnNativeNrEvaluate(frame, host, now(), mode);
    Check(!late.recorded && !late.nr_applied && late.reason == nr::SkipReason::INACTIVE,
          "first late native call ran a second NR chain");
    context->MarkNativeNrPassthrough(frame);
    submit();
    begin();
    Check(!ordinary(), "Auto kept stealing frames after the first native sighting");
    Check(context->OnNativeNrEvaluate(frame, host, now(), mode).nr_applied, "native NR did not take over on the next interval");
    Check(trigger_log.last == (mode == ui::NativeNrMode::REPLACE ? "NR trigger: replaced native DLSS-NR" : "NR trigger: after native DLSS-NR"),
          "native takeover retained the ordinary trigger log or logged the wrong native mode");
    submit();
    begin();
    runtime->fail = true;
    Check(!context->OnNativeNrEvaluate(frame, host, now(), mode).nr_applied, "failed native Uplift pass reported success");
    context->MarkNativeNrPassthrough(frame);
    Check(!ordinary(), "failed native Uplift pass retried through ordinary Source");
    runtime->fail = false;
    submit();
    begin();
    Check(!ordinary() && context->OnNativeNrEvaluate(frame, host, now(), mode).nr_applied, "native NR did not recover its priority after failure");
    submit();
    settings.native_nr_mode = ui::NativeNrMode::OFF;
    begin();
    Check(ordinary(), "turning native mode Off did not immediately restore Source");
    submit();
  }
  settings.native_nr_mode = ui::NativeNrMode::REPLACE;
  settings.source = ui::PlacementSource::PRESENT;
  settings.pre_upscale = false;
  settings.session.enabled = false;
  begin();
  frame.native_nr->enabled = true;
  context->MarkNativeNrPassthrough(frame);  // The game kept evaluating while Uplift was off.
  settings.session.enabled = true;
  Check(begin() == addon::TriggerPoint::NONE && !context->FrameReady(),
        "enabling with active native NR armed the ordinary Present fallback");
  Check(replace(frame).nr_applied, "re-enabled Replace did not take over the native output");
  submit();
  begin();
  const auto fallback = check_present();  // The game stopped evaluating its native NR.
  Check(context->Run(&host, D3D12_RESOURCE_STATE_PRESENT, fallback).nr_applied, "Present fallback did not record");
  const auto waiting = replace(frame);  // The game resumed before the Present work completed.
  Check(!waiting.recorded && waiting.reason == nr::SkipReason::WAITING_EARLIER_STAGES,
        "Replace reused buffers while Present work was pending");
  context->MarkNativeNrPassthrough(frame);
  submit();
  Check(begin() == addon::TriggerPoint::NONE, "waiting Replace armed another Present fallback");
  gpu.Submit();  // Wait for the frame fence signalled by BeginFrame.
  Check(replace(frame).nr_applied, "Replace did not resume once the Present work finished");
  submit();
  context->Teardown();
  std::cout << "PASS ordinary Source routing, no native failure retries, replacement pixels/failure/alias and one-frame ownership\n";
  std::cout << "PASS native ownership across enable and Present-to-Replace GPU handoff\n";
  std::cout << "PASS native route priority, continuous history and expiry: three Sources/modes, pre/post-SR and both call orders\n";
  std::cout << "PASS first native sighting takeover, trigger logs, failure recovery and mode-Off fallback with Auto pre/post-SR\n";
}

void NativeBridgeDispatch(Gpu& gpu) {
  struct ControlParameters final : Parameters {
    using Parameters::Get;
    mutable unsigned signed_mask_reads = 0u, unsigned_mask_reads = 0u;
    NVSDK_NGX_Result Get(const char* key, int* value) const override {
      if (std::string_view(key) == nr::keys::USE_AUTO_MASK) ++signed_mask_reads;
      return Parameters::Get(key, value);
    }
    NVSDK_NGX_Result Get(const char* key, unsigned int* value) const override {
      if (std::string_view(key) == nr::keys::USE_AUTO_MASK) ++unsigned_mask_reads;
      return Parameters::Get(key, value);
    }
  };
  struct Routing final : addon::NgxRouting {
    unsigned calls = 0u, overrides = 0u, after = 0u;
    bool enabled = false;
    const void* device = nullptr;
    nr::Controls controls{.intensity = .4f, .local_tone = .3f, .local_structure = .2f,
                          .auto_mask = false, .skin_structure = .1f, .style = 2u, .mask_blend_mode = 1u};
    ngx_hooks::SrOverrides DlssPresetOverrides() override { return {}; }
    ngx_hooks::SrOverrides RrPresetOverrides() override { return {}; }
    std::optional<nr::Controls> NativeNrParameterOverrides() override { ++overrides; return controls; }
    bool BeforeNativeNrEvaluate(ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame& frame) override {
      ++calls; enabled = ngx_hooks::NativeNrEnabled(frame);
      return false;
    }
    void OnNativeNrEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override { ++after; }
    const void* DeviceOf(ID3D12GraphicsCommandList*) override { return device; }
    nr::Size SwapchainSize(const void*) override { return {640u, 360u}; }
    bool IsOwnCode(const void*) override { return false; }
    void OnMainEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override {}
  } routing;
  routing.device = gpu.device.Get();
  addon::NgxBridge bridge(routing);
  ControlParameters parameters;
  int handle_identity = 0;
  auto* const handle = reinterpret_cast<NVSDK_NGX_Handle*>(&handle_identity);
  const ngx_hooks::CreateCall create{.list = gpu.list.Get(), .feature = NVSDK_NGX_Feature_Reserved18, .parameters = &parameters};
  bridge.AfterCreate(create, handle, NVSDK_NGX_Result_Success);
  struct ObserverScope {
    ngx_hooks::NgxObserver* previous;
    ~ObserverScope() { ngx_hooks::g_observer.store(previous); }
  } observer{ngx_hooks::g_observer.exchange(&bridge)};
  for (const bool success : {false, true}) for (const bool no_list : {false, true})
  for (const bool enabled : {true, false}) for (const bool unsigned_flag : {false, true})
  for (const bool missing_tone : {false, true}) {
    parameters.Reset();
    if (unsigned_flag) parameters.Set(nr::keys::ENABLED, static_cast<unsigned>(enabled));
    else parameters.Set(nr::keys::ENABLED, static_cast<int>(enabled));
    parameters.Set(nr::keys::INTENSITY, .9f);
    if (!missing_tone) parameters.Set(nr::keys::LOCAL_TONE, .8f);
    parameters.Set(nr::keys::LOCAL_STRUCTURE, .7f);
    parameters.Set(nr::keys::SKIN_STRUCTURE, .6f);
    parameters.Set(nr::keys::STYLE, 0u);
    if (unsigned_flag) {
      parameters.Set(nr::keys::USE_AUTO_MASK, 1u);
      parameters.Set(nr::keys::MASK_BLEND_MODE, 3u);
    } else {
      parameters.Set(nr::keys::USE_AUTO_MASK, 1);
      parameters.Set(nr::keys::MASK_BLEND_MODE, 3);
    }
    parameters.Set(nr::keys::COLOR.resource, static_cast<ID3D12Resource*>(nullptr));
    parameters.Set(nr::keys::OUTPUT.resource, static_cast<ID3D12Resource*>(nullptr));
    parameters.Set(nr::keys::DEPTH_INVERTED, 1);
    parameters.Set(nr::keys::UI_CORRECTION, 1);
    parameters.Set(nr::keys::RESET, 1);
    const unsigned before = routing.calls, overrides = routing.overrides;
    const auto original = parameters.values;
    auto expected = original;
    if (enabled) {
      expected[nr::keys::INTENSITY] = routing.controls.intensity;
      if (!missing_tone) expected[nr::keys::LOCAL_TONE] = routing.controls.local_tone;
      expected[nr::keys::LOCAL_STRUCTURE] = routing.controls.local_structure;
      expected[nr::keys::SKIN_STRUCTURE] = routing.controls.skin_structure;
      expected[nr::keys::STYLE] = routing.controls.style;
      expected[nr::keys::USE_AUTO_MASK] = unsigned_flag ? Parameters::Value{0u} : Parameters::Value{0};
    }
    unsigned original_calls = 0u;
    const unsigned writes = parameters.writes;
    const unsigned signed_mask_reads = parameters.signed_mask_reads, unsigned_mask_reads = parameters.unsigned_mask_reads;
    const auto wanted_result = success ? NVSDK_NGX_Result_Success : NVSDK_NGX_Result_Fail;
    const auto result = ngx_hooks::RunEvaluate(0u, ngx_hooks::NgxApi::D3D12, no_list ? nullptr : gpu.list.Get(), handle, &parameters,
        [&](const NVSDK_NGX_Handle* actual_handle) {
          ++original_calls;
          Check(actual_handle == handle, "native NR replaced the game's handle");
          Check(parameters.values == expected, "native NR did not limit its override to six existing controls");
          return wanted_result;
        });
    const bool dispatched = enabled && !no_list;
    Check(routing.calls == before + unsigned(dispatched) && (!dispatched || routing.enabled),
          "disabled or list-less native call entered observation routing");
    Check(routing.overrides == overrides + unsigned(enabled),
          "disabled native state received parameter overrides");
    Check(original_calls == 1u && result == wanted_result, "native NR skipped the original call or changed its result");
    Check(parameters.values == original, "native controls were not restored after success/failure");
    Check(parameters.writes == writes + (enabled ? 2u * (missing_tone ? 5u : 6u) : 0u),
          "native NR wrote an extra parameter");
    Check(parameters.signed_mask_reads == signed_mask_reads + unsigned(enabled)
        && parameters.unsigned_mask_reads == unsigned_mask_reads + unsigned(enabled && unsigned_flag),
          "native Auto Mask repeated a typed read or lost its unsigned fallback");
  }
  Check(routing.after == 8u, "native success observation lost enabled calls");
  bridge.BeforeRelease(handle);
  std::cout << "PASS real native evaluate wrapper: six controls only, single typed Auto Mask reads, missing keys, original handle/result and restore on success/failure\n";
}

void NativeReplacementBridgeDispatch(Gpu& gpu) {
  struct Routing final : addon::NgxRouting {
    unsigned calls = 0u, overrides = 0u, after = 0u;
    bool enabled = false;
    const void* device = nullptr;
    ngx_hooks::SrOverrides DlssPresetOverrides() override { return {}; }
    ngx_hooks::SrOverrides RrPresetOverrides() override { return {}; }
    std::optional<nr::Controls> NativeNrParameterOverrides() override { ++overrides; return nr::Controls{}; }
    bool BeforeNativeNrEvaluate(ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame& frame) override {
      ++calls; enabled = ngx_hooks::NativeNrEnabled(frame);
      return true;
    }
    void OnNativeNrEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override { ++after; }
    const void* DeviceOf(ID3D12GraphicsCommandList*) override { return device; }
    nr::Size SwapchainSize(const void*) override { return {640u, 360u}; }
    bool IsOwnCode(const void*) override { return false; }
    void OnMainEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override {}
  } routing;
  routing.device = gpu.device.Get();
  addon::NgxBridge bridge(routing);
  Parameters parameters;
  int handle_identity = 0;
  auto* const handle = reinterpret_cast<NVSDK_NGX_Handle*>(&handle_identity);
  const ngx_hooks::CreateCall create{.list = gpu.list.Get(), .feature = NVSDK_NGX_Feature_Reserved18, .parameters = &parameters};
  bridge.AfterCreate(create, handle, NVSDK_NGX_Result_Success);
  for (const bool no_list : {false, true}) for (const bool enabled : {true, false}) for (const bool unsigned_flag : {false, true}) {
    if (unsigned_flag) parameters.Set(nr::keys::ENABLED, static_cast<unsigned>(enabled));
    else parameters.Set(nr::keys::ENABLED, static_cast<int>(enabled));
    const unsigned before = routing.calls, overrides = routing.overrides;
    const auto original = parameters.values;
    ngx_hooks::EvaluateCall call{.list = no_list ? nullptr : gpu.list.Get(), .handle = handle, .parameters = &parameters};
    bridge.BeforeEvaluate(&call);
    const bool dispatched = enabled && !no_list;
    Check(routing.calls == before + unsigned(dispatched) && (!dispatched || routing.enabled),
          "disabled or list-less native call entered replacement routing");
    Check(call.native_nr_controls.has_value() == enabled && routing.overrides == overrides + unsigned(enabled),
          "disabled native state received parameter overrides");
    Check(call.skip_original == (enabled && !no_list), "disabled or list-less native call skipped its original evaluate");
    bridge.AfterEvaluate(ngx_hooks::NgxApi::D3D12, call.list, handle, &parameters, NVSDK_NGX_Result_Success, !call.skip_original);
    Check(parameters.values == original, "native state dispatch changed the game's Enabled parameter");
  }
  Check(routing.after == 2u, "disabled native state entered the enabled After path");
  bridge.BeforeRelease(handle);
  std::cout << "PASS native bridge dispatch: signed/unsigned Enabled, enabled-only routing and original passthrough\n";
}
double WarpAxis(double n, const nr::foveation::Axis& axis) {
  if (axis.packed == 0u) return n;
  const double t = 2.0 * n - 1.0;
  return .5 + .5 * (t < 0.0 ? -1.0 : 1.0) * nr::foveation::G(std::abs(t), nr::foveation::Decode(axis.packed)) / axis.gmax;
}
double UnwarpAxis(double v, const nr::foveation::Axis& axis) {
  if (axis.packed == 0u) return v;
  const double target = std::abs(2.0 * v - 1.0) * axis.gmax;
  const auto decoded = nr::foveation::Decode(axis.packed);
  double lo = 0.0, hi = 8.0;
  for (unsigned i = 0u; i < 64u; ++i) {
    const double mid = (lo + hi) * .5;
    if (nr::foveation::G(mid, decoded) < target) lo = mid; else hi = mid;
  }
  return .5 + .5 * (v < .5 ? -1.0 : 1.0) * ((lo + hi) * .5);
}
void AllocationMetadata(Gpu& gpu) {
  namespace allocation = sources::native_color;
  auto unknown = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4u);
  auto unknown2 = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4u);
  Check(!allocation::Disjoint(unknown.Get(), unknown2.Get()), "unknown pointers treated as independent allocations");
  addon::ObserveNativeColorAllocations(gpu.device.Get());
  auto known = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4u);
  const auto tag = allocation::ReadAllocation(known.Get());
  Check(tag.heap && tag.committed && allocation::Disjoint(known.Get(), unknown.Get())
      && !allocation::Disjoint(known.Get(), known.Get()), "private committed creation tracking failed");
  // Real placed resources sharing a heap: non-overlapping ranges are eligible;
  // two different resources at the same offset must keep the snapshot.
  auto desc = known->GetDesc(); desc.Flags = D3D12_RESOURCE_FLAG_NONE;
  const auto info = gpu.device->GetResourceAllocationInfo(0u, 1u, &desc);
  D3D12_HEAP_DESC heap_desc{}; heap_desc.SizeInBytes = info.SizeInBytes * 2u;
  heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT; heap_desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
  ComPtr<ID3D12Heap> heap; Hr(gpu.device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)));
  ComPtr<ID3D12Resource> a, b, alias;
  Hr(gpu.device->CreatePlacedResource(heap.Get(), 0u, &desc, READ, nullptr, IID_PPV_ARGS(&a)));
  Hr(gpu.device->CreatePlacedResource(heap.Get(), info.SizeInBytes, &desc, READ, nullptr, IID_PPV_ARGS(&b)));
  Hr(gpu.device->CreatePlacedResource(heap.Get(), 0u, &desc, READ, nullptr, IID_PPV_ARGS(&alias)));
  Check(allocation::Disjoint(a.Get(), b.Get()) && !allocation::Disjoint(a.Get(), alias.Get()), "placed allocation range tracking failed");
  D3D12_HEAP_PROPERTIES properties{}; properties.Type = D3D12_HEAP_TYPE_DEFAULT;
  ComPtr<ID3D12Resource> shared;
  Hr(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_SHARED, &desc, READ, nullptr, IID_PPV_ARGS(&shared)));
  Check(!allocation::ReadAllocation(shared.Get()).heap && !allocation::Disjoint(shared.Get(), unknown.Get()), "shared allocation got a private tag");
  ComPtr<ID3D12Device4> device4; ComPtr<ID3D12Device8> device8; ComPtr<ID3D12Device10> device10;
  unsigned variants = 2u;
  if (SUCCEEDED(gpu.device.As(&device4))) {
    ComPtr<ID3D12Resource> image;
    Hr(device4->CreateCommittedResource1(&properties, D3D12_HEAP_FLAG_NONE, &desc, READ, nullptr, nullptr, IID_PPV_ARGS(&image)));
    Check(allocation::ReadAllocation(image.Get()).committed, "CreateCommittedResource1 metadata missing"); ++variants;
  }
  D3D12_RESOURCE_DESC1 desc1{};
  desc1.Dimension = desc.Dimension; desc1.Width = desc.Width; desc1.Height = desc.Height;
  desc1.DepthOrArraySize = desc.DepthOrArraySize; desc1.MipLevels = desc.MipLevels;
  desc1.Format = desc.Format; desc1.SampleDesc = desc.SampleDesc;
  if (SUCCEEDED(gpu.device.As(&device8))) {
    ComPtr<ID3D12Resource> image, placed;
    Hr(device8->CreateCommittedResource2(&properties, D3D12_HEAP_FLAG_NONE, &desc1, READ, nullptr, nullptr, IID_PPV_ARGS(&image)));
    Hr(device8->CreatePlacedResource1(heap.Get(), 0u, &desc1, READ, nullptr, IID_PPV_ARGS(&placed)));
    Check(allocation::ReadAllocation(image.Get()).committed && !allocation::Disjoint(a.Get(), placed.Get())
        && allocation::Disjoint(b.Get(), placed.Get()), "Device8 metadata failed"); variants += 2u;
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
  if (SUCCEEDED(gpu.device.As(&device10))
      && SUCCEEDED(gpu.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options))) && options.EnhancedBarriersSupported) {
    ComPtr<ID3D12Resource> image, placed;
    Hr(device10->CreateCommittedResource3(&properties, D3D12_HEAP_FLAG_NONE, &desc1, D3D12_BARRIER_LAYOUT_COMMON,
        nullptr, nullptr, 0u, nullptr, IID_PPV_ARGS(&image)));
    Hr(device10->CreatePlacedResource2(heap.Get(), 0u, &desc1, D3D12_BARRIER_LAYOUT_COMMON, nullptr, 0u, nullptr, IID_PPV_ARGS(&placed)));
    Check(allocation::ReadAllocation(image.Get()).committed && !allocation::ReadAllocation(placed.Get()).heap,
        "Device10 conservative allocation tracking failed"); variants += 2u;
  }
  gpu.Submit();
  std::cout << "PASS allocation creation hooks: " << variants << " variants; private/shared/unknown/placed overlap policy\n";
}

void DirectPixels(Gpu& gpu) {
  Runtime runtime; runtime.shift_color = true;
  nr::Timeline timeline([] { return UINT64_MAX; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  nr::Session session(runtime, timeline); session.SetEnabled(true); session.NoteFrameSize({1280u, 720u});
  for (unsigned i = 0u; i < 1000u && session.State() != nr::SessionState::ACTIVE; ++i) { session.Tick(); Sleep(1u); }
  Check(session.State() == nr::SessionState::ACTIVE, "direct pixel identity NR did not load");
  constexpr UINT width = 1312u, height = 744u;
  unsigned cases = 0u;
  for (const auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
      DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R10G10B10A2_UNORM,
      DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT}) {
    const bool fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT, fp32 = format == DXGI_FORMAT_R32G32B32A32_FLOAT;
    const UINT bpp = fp16 ? 8u : fp32 ? 16u : 4u;
    std::vector<uint8_t> pixels(size_t(width) * height * bpp);
    for (UINT y = 0u; y < height; ++y) for (UINT x = 0u; x < width; ++x) {
      const size_t offset = (size_t(y) * width + x) * bpp;
      for (UINT c = 0u; c < (fp16 || fp32 ? 4u : bpp); ++c) {
        const uint8_t value = static_cast<uint8_t>(19u + (x * (c + 3u) + y * (c + 7u)) % 207u);
        if (fp16 || fp32) {
          const float f = float(value) / (c == 3u ? 255.f : 32.f) - (c == 3u ? 0.f : .5f);
          if (fp16) { const auto half = DirectX::PackedVector::XMConvertFloatToHalf(f); std::memcpy(pixels.data() + offset + c * 2u, &half, 2u); }
          else std::memcpy(pixels.data() + offset + c * 4u, &f, 4u);
        } else pixels[offset + c] = value;
      }
    }
    auto source = gpu.Texture(width, height, format, pixels.data(), bpp, READ, D3D12_RESOURCE_FLAG_NONE);
    auto direct = gpu.Texture(width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 16u, UAV);
    auto snapshot = gpu.Texture(width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 16u, UAV);
    const auto source_tag = sources::native_color::ReadAllocation(source.Get());
    const auto output_tag = sources::native_color::ReadAllocation(snapshot.Get());
    for (const bool reduced : {false, true}) {
      session.SetPassCount(reduced ? 2u : 1u);
      // Fresh pipeline state for both recordings makes meter/history equivalent.
      sources::NrPipeline first(gpu.device.Get(), session, timeline), second(gpu.device.Get(), session, timeline);
      std::string error; Check(first.Initialize(&error) && second.Initialize(&error), error.c_str());
      sources::LookConfig config; config.fixes.smooth_adapt = false;
      if (reduced) { config.look.enabled = true; config.look.shape.shadows = .7f; }
      first.SetLookConfig(config); second.SetLookConfig(config);
      sources::UavTarget target{.resource = direct.Get(), .region = {8u, 4u, 1280u, 720u},
          .encoding = fp16 || fp32 ? color::Encoding::SCRGB : color::Encoding::SRGB,
          .source = {source.Get(), {16u, 12u, 1280u, 720u}}};
      const sources::WorkLayout layout{.image = reduced ? nr::Size{640u, 360u} : nr::Size{}};
      const auto record = [&](sources::NrPipeline& pipeline) {
        sources::PipelineResult result;
        for (unsigned retry = 0u; retry < 8u; ++retry) {
          result = pipeline.RecordUav(gpu.list.Get(), target, {}, {}, layout);
          if (result.reason != nr::SkipReason::RESIZING) break;
          gpu.Submit(); session.Tick();
        }
        return result;
      };
      const auto actual = record(first);
      const bool srgb = format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
      if (!actual.nr_applied || actual.direct_color != !srgb || actual.passes_run != (reduced ? 2u : 1u))
        throw std::runtime_error("direct Color route failed: format=" + std::to_string(format) + " reduced=" + std::to_string(reduced)
            + " applied=" + std::to_string(actual.nr_applied) + " direct=" + std::to_string(actual.direct_color)
            + " passes=" + std::to_string(actual.passes_run) + " reason=" + std::to_string(static_cast<int>(actual.reason)));
      // Force the old path by making provenance unknown, without a production switch.
      Hr(source->SetPrivateData(sources::native_color::ALLOCATION_ID, 0u, nullptr));
      Hr(snapshot->SetPrivateData(sources::native_color::ALLOCATION_ID, 0u, nullptr));
      target.resource = snapshot.Get();
      const auto expected = record(second);
      Check(expected.nr_applied && !expected.direct_color, "unknown allocation did not keep snapshot");
      Hr(source->SetPrivateData(sources::native_color::ALLOCATION_ID, sizeof(source_tag), &source_tag));
      Hr(snapshot->SetPrivateData(sources::native_color::ALLOCATION_ID, sizeof(output_tag), &output_tag));
      const auto input_read = gpu.Readback(source.Get(), READ), direct_read = gpu.Readback(direct.Get(), UAV), snapshot_read = gpu.Readback(snapshot.Get(), UAV);
      gpu.Submit();
      void *a = nullptr, *b = nullptr, *s = nullptr;
      Hr(direct_read.buffer->Map(0u, nullptr, &a)); Hr(snapshot_read.buffer->Map(0u, nullptr, &b)); Hr(input_read.buffer->Map(0u, nullptr, &s));
      for (UINT y = 0u; y < height; ++y)
        Check(!std::memcmp(static_cast<uint8_t*>(s) + size_t(y) * input_read.pitch, pixels.data() + size_t(y) * width * bpp, size_t(width) * bpp), "direct NR modified Color");
      for (UINT y = 4u; y < 724u; ++y)
        Check(!std::memcmp(static_cast<uint8_t*>(a) + size_t(y) * direct_read.pitch + 8u * 16u,
            static_cast<uint8_t*>(b) + size_t(y) * snapshot_read.pitch + 8u * 16u, 1280u * 16u), "direct/snapshot pixels differ");
      direct_read.buffer->Unmap(0u, nullptr); snapshot_read.buffer->Unmap(0u, nullptr); input_read.buffer->Unmap(0u, nullptr);
      ++cases;
    }
  }
  session.OnDeviceDestroyed();
  std::cout << "PASS direct/snapshot bit-exact pixels: " << cases << " SDR/HDR/typeless/sRGB cases, atlas origins and alpha\n";
}

void Pixels(Gpu& gpu) {
  Runtime runtime; nr::Timeline timeline([] { return UINT64_MAX; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  nr::Session session(runtime, timeline); session.SetEnabled(true); session.NoteFrameSize({640u, 360u});
  for (unsigned i = 0u; i < 1000u && session.State() != nr::SessionState::ACTIVE; ++i) { session.Tick(); Sleep(1u); }
  Check(session.State() == nr::SessionState::ACTIVE, "identity NR did not load");
  {
    sources::NrPipeline pipeline(gpu.device.Get(), session, timeline); std::string error; Check(pipeline.Initialize(&error), error.c_str());
    constexpr UINT width = 672u, height = 384u;
    std::vector<uint32_t> color_pixels(size_t(width) * height, 0x7f303030u), output_pixels(size_t(width) * height, 0xffb0b0b0u);
    for (UINT y = 12u; y < 372u; ++y) for (UINT x = 16u; x < 656u; ++x) color_pixels[size_t(y) * width + x] = 0x7f606060u;
    auto color = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, color_pixels.data(), 4u);
    auto output = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, output_pixels.data(), 4u, UAV);
    sources::UavTarget target{.resource = output.Get(), .region = {8u, 4u, 640u, 360u}, .encoding = color::Encoding::SRGB,
        .source = {color.Get(), {16u, 12u, 640u, 360u}}};
    const auto direct = pipeline.RecordUav(gpu.list.Get(), target, {}, {});
    Check(direct.nr_applied && direct.direct_color, "separate Color/Output did not read directly");
    auto input_read = gpu.Readback(color.Get(), READ), output_read = gpu.Readback(output.Get(), UAV); gpu.Submit();
    Check(output_read.At<uint32_t>(8u, 4u) == 0x7f606060u && output_read.At<uint32_t>(647u, 363u) == 0x7f606060u, "replacement read stale Output or lost source alpha/origin");
    Check(output_read.At<uint32_t>(0u, 0u) == 0xffb0b0b0u && input_read.At<uint32_t>(16u, 12u) == 0x7f606060u, "replacement modified source or pixels outside Output region");
    // Mip 0 is UAV while mip 1 deliberately has a different state. Both success
    // and an early evaluate failure must restore only the source mip they touched.
    {
      auto desc = color->GetDesc(); desc.MipLevels = 3u;
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      ComPtr<ID3D12Resource> multi;
      Hr(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, READ, nullptr, IID_PPV_ARGS(&multi)));
      const auto mip = [&](ID3D12Resource* resource, UINT index, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
        barrier.Transition = {resource, index, before, after}; gpu.list->ResourceBarrier(1u, &barrier);
      };
      mip(color.Get(), 0u, READ, D3D12_RESOURCE_STATE_COPY_SOURCE); mip(multi.Get(), 0u, READ, D3D12_RESOURCE_STATE_COPY_DEST);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = multi.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      gpu.list->CopyTextureRegion(&to, 0u, 0u, 0u, &from, nullptr);
      mip(color.Get(), 0u, D3D12_RESOURCE_STATE_COPY_SOURCE, READ); mip(multi.Get(), 0u, D3D12_RESOURCE_STATE_COPY_DEST, UAV);
      mip(multi.Get(), 1u, READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
      auto multi_target = target; multi_target.source.resource = multi.Get(); multi_target.source_state = UAV;
      const auto multi_result = pipeline.RecordUav(gpu.list.Get(), multi_target, {}, {});
      Check(multi_result.nr_applied && multi_result.direct_color, "multi-mip Color did not use direct path");
      runtime.fail = true;
      Check(!pipeline.RecordUav(gpu.list.Get(), multi_target, {}, {}).nr_applied, "failed multi-mip evaluate reported success");
      runtime.fail = false;
      mip(multi.Get(), 0u, UAV, READ); mip(multi.Get(), 1u, D3D12_RESOURCE_STATE_COPY_SOURCE, READ);
      const auto multi_read = gpu.Readback(multi.Get(), READ); gpu.Submit();
      Check(multi_read.At<uint32_t>(16u, 12u) == 0x7f606060u, "multi-mip direct Color pixels changed");
      std::cout << "PASS direct native Color multi-mip success/failure state restoration\n";
    }
    Barrier(gpu.list.Get(), color.Get(), READ, UAV); target.source_state = UAV;
    Check(pipeline.RecordUav(gpu.list.Get(), target, {}, {}).nr_applied, "separate UAV Color did not run");
    input_read = gpu.Readback(color.Get(), UAV); gpu.Submit(); // validation verifies Color returned to UAV
    runtime.fail = true; Check(!pipeline.RecordUav(gpu.list.Get(), target, {}, {}).nr_applied, "failed NR reported replacement success");
    output_read = gpu.Readback(output.Get(), UAV); input_read = gpu.Readback(color.Get(), UAV); gpu.Submit();
    Check(output_read.At<uint32_t>(8u, 4u) == 0x7f606060u, "failed replacement wrote Output"); runtime.fail = false;
    // Same texture, different regions: copying the source first is required for overlapping areas.
    sources::UavTarget alias{.resource = color.Get(), .region = {0u, 0u, 640u, 360u}, .encoding = color::Encoding::SRGB,
        .source = {color.Get(), {16u, 12u, 640u, 360u}}, .source_state = UAV};
    const auto aliased = pipeline.RecordUav(gpu.list.Get(), alias, {}, {});
    Check(aliased.nr_applied && !aliased.direct_color, "aliased atlas replacement failed or omitted snapshot");
    input_read = gpu.Readback(color.Get(), UAV); gpu.Submit(); Check(input_read.At<uint32_t>(0u, 0u) == 0x7f606060u, "aliased source origin lost");
    // Original RGBA32F UAV support must survive the split source/target refactor.
    std::vector<float> float_pixels(size_t(640u) * 360u * 4u, .25f);
    auto float_image = gpu.Texture(640u, 360u, DXGI_FORMAT_R32G32B32A32_FLOAT, float_pixels.data(), 16u, UAV);
    Check(pipeline.RecordUav(gpu.list.Get(), {.resource = float_image.Get(), .encoding = color::Encoding::SRGB}, {}, {}).nr_applied, "RGBA32F UAV support regressed");
    gpu.Submit();
    // Native depth and motion must share the warped colour coordinates.
    std::vector<float> depth_pixels(size_t(width) * height), motion_pixels(size_t(width) * height * 2u);
    for (UINT y = 0u; y < height; ++y) for (UINT x = 0u; x < width; ++x) {
      const size_t i = size_t(y) * width + x;
      depth_pixels[i] = .1f + .007f * ((7u * x + 13u * y) % 101u);
      motion_pixels[2u * i] = float(int((x / 73u) % 3u) - 1) * 140.f + float(y % 7u) * .2f;
      motion_pixels[2u * i + 1u] = float(int((y / 47u) % 3u) - 1) * 90.f + float(x % 5u) * .3f;
    }
    auto motion = gpu.Texture(width, height, DXGI_FORMAT_R32G32_FLOAT, motion_pixels.data(), 8u);
    auto depth = gpu.Texture(width, height, DXGI_FORMAT_R32_FLOAT, depth_pixels.data(), 4u);
    const auto plan = sources::FoveatedWorkPlan(true, {55u, 55u, 28u, 15u, 50u, 50u}, {1280u, 720u}, {1024u, 576u});
    Check(plan.grid.active(), "test must exercise FOV"); session.NoteFrameSize({plan.width, plan.height});
    const nr::Rect region{16u, 12u, 640u, 360u};
    nr::FrameInputs inputs;
    inputs.native_nr = true; inputs.depth = {depth.Get(), region}; inputs.motion = {motion.Get(), region};
    inputs.motion_scale_x = .75f; inputs.motion_scale_y = -1.25f;
    std::vector<uint32_t> large_pixels(size_t(1280u) * 720u, 0x7f606060u);
    auto large_color = gpu.Texture(1280u, 720u, DXGI_FORMAT_R8G8B8A8_UNORM, large_pixels.data(), 4u);
    auto large_output = gpu.Texture(1280u, 720u, DXGI_FORMAT_R8G8B8A8_UNORM, large_pixels.data(), 4u, UAV);
    sources::UavTarget large_target{.resource = large_output.Get(), .encoding = color::Encoding::SRGB,
        .source = {large_color.Get(), {0u, 0u, 1280u, 720u}}};
    sources::PipelineResult result;
    for (unsigned retry = 0u; retry < 8u; ++retry) {
      result = pipeline.RecordUav(gpu.list.Get(), large_target, inputs, {}, {.image = {plan.width, plan.height}, .foveation = plan.grid});
      if (result.reason != nr::SkipReason::RESIZING) break;
      gpu.Submit(); session.Tick();
    }
    Check(result.nr_applied, "foveated three-input native NR did not run");
    const auto forwarded = runtime.last;
    Check(forwarded.depth.resource && forwarded.depth.resource != depth.Get() && forwarded.depth.rect.width == plan.width
        && forwarded.motion.resource && forwarded.motion.resource != motion.Get() && forwarded.motion_scale_x == 1.f
        && forwarded.motion_scale_y == 1.f && !forwarded.control_mask.resource && !forwarded.backbuffer.resource
        && !forwarded.ui.resource && !forwarded.ui_alpha.resource && !forwarded.ui_correction, "native FOV inputs/settings leaked or lost");
    auto depth_read = gpu.Readback(forwarded.depth.resource, READ);
    auto motion_read = gpu.Readback(forwarded.motion.resource, READ); gpu.Submit();
    unsigned checked = 0u, offscreen = 0u;
    for (UINT y = 0u; y < plan.height; y += 29u) for (UINT x = 0u; x < plan.width; x += 37u) {
      const double vx = (x + .5) / plan.width, vy = (y + .5) / plan.height;
      const double nx = UnwarpAxis(vx, plan.grid.x), ny = UnwarpAxis(vy, plan.grid.y);
      const double px = nx * region.width, py = ny * region.height;
      if (std::abs(px - std::round(px)) < .02 || std::abs(py - std::round(py)) < .02) continue;
      const UINT sx = region.x + std::min<UINT>(region.width - 1u, static_cast<UINT>(px));
      const UINT sy = region.y + std::min<UINT>(region.height - 1u, static_cast<UINT>(py));
      const size_t index = size_t(sy) * width + sx;
      Check(std::abs(depth_read.At<float>(x, y) - depth_pixels[index]) < 1e-6f, "native depth FOV coordinate mismatch");
      const double prev_x = nx + motion_pixels[2u * index] * .75 / region.width;
      const double prev_y = ny + motion_pixels[2u * index + 1u] * -1.25 / region.height;
      const std::array expected = {(WarpAxis(prev_x, plan.grid.x) - vx) * plan.width, (WarpAxis(prev_y, plan.grid.y) - vy) * plan.height};
      for (UINT c = 0u; c < 2u; ++c) {
        const float actual = DirectX::PackedVector::XMConvertHalfToFloat(motion_read.At<uint16_t>(x,y,2u,c));
        Check(std::abs(actual - expected[c]) <= .03 + std::abs(expected[c]) * .001, "native motion FOV endpoint/scale mismatch");
      }
      ++checked; if (prev_x < 0.0 || prev_x > 1.0 || prev_y < 0.0 || prev_y > 1.0) ++offscreen;
    }
    Check(checked > 150u && offscreen > 0u, "insufficient FOV oracle coverage");
    std::cout << "PASS native depth/motion FOV pixel oracle: " << checked << " samples\n";
  }
  session.OnDeviceDestroyed();
  std::cout << "PASS separate/aliased Color-Output pixels, atlas regions, UAV restoration, failed evaluate, RGBA32F and foveated auxiliary inputs\n";
}
}
int main(int argc, char** argv) { try {
  if (argc == 2 && std::string_view(argv[1]) == "--xmx-copy-bench") { Gpu gpu(true); XmxCopyBenchmark(gpu); return 0; }
  if (argc == 4 && std::string_view(argv[1]) == "--xmx-layout") { XmxLayout(argv[2], argv[3]); return 0; }
  NativeModes(); OrdinaryDepthDirection(); ViewportLifetime(); PresetRestoreRetry(); FrameReservation(); Gpu gpu; XmxBackendSwitch(gpu); XmxReuse(gpu); XmxRefusedContext(gpu); XmxCachedShapes(gpu); XmxInputs(gpu); XmxPairCopies(gpu); CaptureAndPolicy(gpu); NativeRoutingAndOwnership(gpu); NativeBridgeDispatch(gpu); NativeReplacementBridgeDispatch(gpu); AllocationMetadata(gpu); DirectPixels(gpu); Pixels(gpu); std::cout << "PASS native NR strict three-input regression\n"; return 0; }
  catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; } }
