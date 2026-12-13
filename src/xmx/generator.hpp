// SPDX-License-Identifier: MIT
#pragma once
// The XMX mode's generator: XeFG's own context replaces NVIDIA's generation inside
// NVSDK_NGX_D3D12_EvaluateFeature, while NGX keeps owning presentation. Off unless the add-on's
// own XMX setting is on (host.hpp's SetEnabled). Ported from MFGAdaUnlock-RenoDx 1.8
// (docs/xmx-runtime.md (porting decisions section)); offsets are libxess_fg.dll 1.3.1.78 and any
// other build is refused by Preflight before a byte is written.
#include <d3d12.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "nr/ngx.hpp"
#include "xmx/host.hpp"
#include "xmx/model.hpp"
#include "xmx/policy.hpp"
#include "xmx/vendor/cuda/cuda_route.h"
#include "embedded_xefg_cuda.generated.h"

namespace uplift::xmx::generator {
using Microsoft::WRL::ComPtr;
constexpr DWORD kKnownTimestamp = 0x69CB0F4D;
constexpr uintptr_t kFactoryRva = 0x1853B0;
constexpr uintptr_t kContextVtableRva = 0xF45D48;
constexpr uintptr_t kInitRva = 0x1871C0;
constexpr uintptr_t kExecuteRva = 0x185800;
constexpr auto kBackbufferState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kInputState = D3D12_RESOURCE_STATE_COPY_DEST;
constexpr auto kOutputState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto kXefgInputState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
// 1.8.3 (upstream 9f0a24e): the states a compute list cannot name. A resource that arrives in one
// of them has to be copied from the non-pixel state instead, or the barrier is a device removal.
constexpr auto kGraphicsOnlyStates = static_cast<D3D12_RESOURCE_STATES>(
    D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_DEPTH_READ |
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

#pragma pack(push, 8)
struct InitParams {
  uint32_t width, height, format, flags, maxFrames, creationMask, visibleMask, reserved;
  void* tempBufferHeap;
  uint64_t bufferOffset;
  void* tempTextureHeap;
  uint64_t textureOffset;
  void* pipelineLibrary;
  uint32_t uiMode, reserved2;
};
struct Input {
  ID3D12Resource* resource;
  uint32_t baseX, baseY, width, height;
};
struct FrameData {
  Input backbuffer, depth, motion, ui, hudless;
  float view[16], projection[16], resolution[2], jitter[2], motionScale[2];
  uint32_t reset;
  float renderTimeMs;
};
struct ExecuteParams {
  FrameData previous, next;
  ID3D12Resource* const* outputs;
  const uint32_t* outputBases;
  uint8_t outputCount;
  uint8_t reserved[3];
  uint32_t networkScales;  // 0: the default
  void* descriptorHeap;    // null: XeFG's own
  uint32_t heapOffset, uiComposition;
  // The per-pair work runs in the call starting at 0; later calls reuse it.
  uint32_t firstFrame, frameCount;
};
#pragma pack(pop)
static_assert(sizeof(InitParams) == 80 && sizeof(Input) == 24 && sizeof(FrameData) == 0x118);
static_assert(offsetof(FrameData, view) == 0x78 && offsetof(FrameData, reset) == 0x110);
static_assert(offsetof(ExecuteParams, next) == 0x118 && offsetof(ExecuteParams, outputs) == 0x230);
static_assert(offsetof(ExecuteParams, outputCount) == 0x240 && offsetof(ExecuteParams, descriptorHeap) == 0x248);
static_assert(offsetof(ExecuteParams, firstFrame) == 0x258 && sizeof(ExecuteParams) == 0x260);
// One constant for the ceiling: the generator's arrays are sized by it and the model publishes it,
// so the two can never disagree. See xmx/model.hpp.
constexpr uint32_t kMaxFrames = model::kGeneratedFrames;
// Sample individual evaluates; provider pacing between separate lists is excluded.
// EvaluateFeature has no queue to wait on, so age stands in
// for a fence here exactly as it does for the retire queue; the margin is the difference between the
// oldest slot read and the slot being rewritten.
constexpr uint32_t kStampSlots = 16;
constexpr uint32_t kStampsPerSlot = 4;
constexpr uint64_t kStampAgePairs = 12;
constexpr uint64_t kStampPeriodPairs = 16;  // sample diagnostics instead of resolving every pair
constexpr uint64_t kStampMaxUs = 100000;  // longer is a pause, or a slot read while it was being written

struct Copies {
  ComPtr<ID3D12Resource> backbuffer, depth, motion, hudless;
  FrameData data{};
  bool valid{};
};
struct CachedContext {
  void* context{};
  ComPtr<ID3D12Device> device;
  policy::ContextShape shape{};
};
struct State {
  ComPtr<ID3D12Device> device;
  void* context{};  // the C functions' handle: { 'DX12', XefgContext* }
  HMODULE fg{};
  uint32_t width{}, height{}, flags{};
  DXGI_FORMAT format{};
  std::array<Copies, 2> frames;
  uint32_t current{};
  std::array<ComPtr<ID3D12Resource>, kMaxFrames> outputs;
  // Resources replaced while earlier commands may still be using them: a resolution change (a window
  // resize, an Alt-Tab out of fullscreen, a quality change) left the old ones unreleased for the
  // process's life, which leaked ~309 MB each. Age, in pairs of real frames, stands in for the fence
  // EvaluateFeature has no queue to wait on.
  policy::RetireQueue<ComPtr<ID3D12Resource>> retired;
  uint64_t pairs{};
  // Resource retirement also advances while NVIDIA owns frame generation.
  uint64_t retirePairs{};
  uint64_t modeGeneration{};
  uint64_t lastCaptureMs{};
  bool lastGenerated{};
  // The pair whose frames one Execute call generated, and how many of them are in outputs: a later
  // evaluate of that pair only copies its own frame out of them (see Generate's batch).
  uint64_t batchPair{};
  uint32_t batchFrames{};
  uint32_t contexts{};
  // Keep verified handles reachable and reuse compatible shapes. Destruction of this private
  // context ABI is not verified; never guess a destructor or free work still on the GPU.
  std::vector<CachedContext> cachedContexts;
  bool contextResetOwed{};
  // What the ported model can produce at all (model::kGeneratedFrames once Publish succeeded, 1 until
  // then): the ceiling Prepare chooses a context's frames from, not the context's own count.
  uint32_t modelFrames{1};
  // How many generated frames this context's model was built for: 1 at 2x, modelFrames otherwise.
  uint32_t maxFrames{1};
  // The list Prepare last made a context on: the same list and shape answers without a driver call
  // (Prepare runs once per evaluate, six times per pair at 6x).
  ID3D12GraphicsCommandList* preparedList{};
  D3D12_RESOURCE_DESC outputDesc{};
  bool failed{};
  // 1.8.3 (upstream 6de60fc): the last ContextShape XeFG's Init refused. Retrying it every frame
  // spends one of the sixteen contexts per frame and gives up on the mode; another shape (a
  // resolution, format or HDR change) is tried again.
  bool refused{};
  policy::ContextShape refusedShape{};
  // Intel's 2x model refused this game's inputs at 2x: every multiplier then runs the five-frame
  // model, at 2x serving its t=1/2 frame exactly as it did before (see policy::ModelFrames).
  bool twoFrameRefused{};
  uint32_t logs{};
  // Sampled input-copy, generation and output-copy timestamps on the game's list.
  ComPtr<ID3D12QueryHeap> stamps;
  ComPtr<ID3D12Resource> stampsReadback;
  uint64_t stampFrequency{};
  uint32_t stampSlot{};
  uint64_t stampPair[kStampSlots]{};
  bool stampExecuted[kStampSlots]{};
  std::array<uint64_t, 3> gpuStageTotalUs{};
  uint64_t gpuStageSamples{};
  uint64_t gpuExecuteSamples{};
  bool stampReady{};
  bool stampFailed{};
};
inline State& Get() {
  static auto* state = new State;
  return *state;
}
inline void Log(const std::string& text) {
  auto& state = Get();
  if (state.logs++ < 48) xess_mod::WriteLog("generator", text);
}
// For the panel: nobody may take NVIDIA's generator for XeFG's, or the reverse.
inline std::atomic<uint64_t> g_last_generated_tick{0};
inline std::mutex g_failure_lock;
inline std::string g_failure;
inline void Fail(const std::string& reason) {
  { std::lock_guard guard(g_failure_lock); g_failure = reason; }
  // Not through Log(): its forty-eight line budget is for per-item chatter, and a failure is the one
  // line a later reader needs -- a start that was refused, a crash inside Execute, a game that resized
  // past the model's contexts.
  xess_mod::WriteLog("failed", reason);
}
// The refusal above is no longer the reason once a shape works: the panel reads g_failure, and a
// stale line there says the mode is broken while it generates (upstream 6de60fc's ClearFailure).
inline void ClearFailure() {
  std::lock_guard guard(g_failure_lock);
  g_failure.clear();
}
inline std::atomic_bool g_preflight_passed{false};
// What the mode actually delivered, per interval. A frame rate alone cannot tell "XeFG generates every
// frame, just slower than NVIDIA's generator" (the wide-budget settings) apart from "XeFG does not
// finish in time and the real frame is presented again" (the same number, and a stutter), and the two
// need opposite fixes. Rates, not totals: only an interval's delta says which one is happening now.
struct Stats {
  std::atomic<uint32_t> asked{0}, generated{0}, repeated{0}, refused{0}, errored{0}, pairs{0};
  // Execute calls, and how many of them asked for more than one frame: with the batch the second
  // number is the pairs and the first is one per pair, not one per frame.
  std::atomic<uint32_t> executes{0}, batched{0};
  std::atomic<uint64_t> gapTotalMs{0}, executeTotalUs{0};
  std::atomic<uint32_t> gapMaxMs{0}, executeMaxUs{0};
  // What the pair's GPU work costs (timestamps), the CPU timer's counterpart: a pair at a time, so
  // this is the number that says whether 2x leaving the model to one frame bought anything.
  std::atomic<uint64_t> gpuTotalUs{0};
  std::atomic<uint32_t> gpuMaxUs{0}, gpuPairs{0};
  std::array<std::atomic<uint32_t>, static_cast<size_t>(policy::Idle::Count)> idle{};
};
inline Stats& Counters() {
  static auto* counters = new Stats;
  return *counters;
}
inline void RaisePeak(std::atomic<uint32_t>& seen, uint32_t value) {
  uint32_t previous = seen.load(std::memory_order_relaxed);
  while (value > previous && !seen.compare_exchange_weak(previous, value, std::memory_order_relaxed)) {
  }
}
inline uint64_t Microseconds() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}
inline std::atomic<uint64_t> g_rates_tick{0};
// Session total for the CUDA diagnostic; ReportRates resets Stats::executes every interval.
inline std::atomic<uint64_t> g_total_executes{0};
// The multiplier the game asks for, for the rates line: it is the game's setting, and a mode that
// serves fewer frames than it is asked for has to say so beside what it did deliver.
inline std::atomic<uint32_t> g_requested{0};
// Set by the evaluate path (src/xmx/hook.cpp) on every call: DLSS-G calling the generator and the
// game simply not calling it are different answers to "why is there no frame", and only the caller
// knows which one it is.
inline std::atomic<uint64_t> g_last_evaluate_tick{0};
// Why the last evaluate produced no frame; one log line per reason, however often the state flips.
inline std::atomic<int> g_idle{0};
inline std::atomic<uint32_t> g_idle_logged{0};
inline std::atomic<uint32_t> g_frames_limit{0};  // the model's limit, once a game asks for more
inline void NoteIdle(policy::Idle idle) {
  g_idle.store(static_cast<int>(idle), std::memory_order_relaxed);
  if (idle == policy::Idle::None) return;
  Counters().idle[static_cast<size_t>(idle)].fetch_add(1, std::memory_order_relaxed);
  const uint32_t bit = 1u << static_cast<int>(idle);
  if ((g_idle_logged.fetch_or(bit, std::memory_order_relaxed) & bit) == 0)
    Log(std::string("not generating: ") + policy::IdleText(idle));
}
// One line every two seconds with the deltas since the last one: fields, not prose, so two runs at
// different upscaler settings can be read side by side. "asked" is the presented frame rate (DLSS-G
// evaluates once per presented frame) and "generated" is how many of those were new; the gap between
// them is the stutter. Everything below the first line is diagnostic detail.
inline void ReportRates() {
  constexpr uint64_t kPeriodMs = 2000;
  const auto now = GetTickCount64();
  const auto start = g_rates_tick.load(std::memory_order_relaxed);
  if (start != 0 && now - start < kPeriodMs) return;
  g_rates_tick.store(now, std::memory_order_relaxed);
  if (start == 0) return;  // the first call only starts the interval
  auto& counters = Counters();
  const auto asked = counters.asked.exchange(0, std::memory_order_relaxed);
  const auto generated = counters.generated.exchange(0, std::memory_order_relaxed);
  const auto repeated = counters.repeated.exchange(0, std::memory_order_relaxed);
  const auto refused = counters.refused.exchange(0, std::memory_order_relaxed);
  const auto errored = counters.errored.exchange(0, std::memory_order_relaxed);
  const auto pairs = counters.pairs.exchange(0, std::memory_order_relaxed);
  const auto gapTotal = counters.gapTotalMs.exchange(0, std::memory_order_relaxed);
  const auto gapMax = counters.gapMaxMs.exchange(0, std::memory_order_relaxed);
  const auto executeTotal = counters.executeTotalUs.exchange(0, std::memory_order_relaxed);
  const auto executeMax = counters.executeMaxUs.exchange(0, std::memory_order_relaxed);
  const auto executes = counters.executes.exchange(0, std::memory_order_relaxed);
  const auto batched = counters.batched.exchange(0, std::memory_order_relaxed);
  const auto gpuTotal = counters.gpuTotalUs.exchange(0, std::memory_order_relaxed);
  const auto gpuMax = counters.gpuMaxUs.exchange(0, std::memory_order_relaxed);
  const auto gpuPairs = counters.gpuPairs.exchange(0, std::memory_order_relaxed);
  const auto span = now - start;
  const auto perSecond = [span](uint64_t count) { return span == 0 ? 0ull : count * 1000ull / span; };
  auto& state = Get();
  std::string text = "over " + std::to_string(span) + "ms asked " + std::to_string(asked) + " (" +
                     std::to_string(perSecond(asked)) + "/s) generated " + std::to_string(generated) + " (" +
                     std::to_string(perSecond(generated)) + "/s) repeated " + std::to_string(repeated) + " refused " +
                     std::to_string(refused) + " errored " + std::to_string(errored);
  text += " | pairs " + std::to_string(pairs) + " (" + std::to_string(perSecond(pairs)) + "/s) every " +
          std::to_string(pairs == 0 ? 0 : gapTotal / pairs) + "ms (max " + std::to_string(gapMax) + "ms)";
  // Per call, not per asked frame: with the batch one call covers a pair, and dividing by the
  // presented frames would report a fifth of what the library actually spent.
  text += " | execute " + std::to_string(executes == 0 ? 0 : executeTotal / executes) + "us avg " +
          std::to_string(executeMax) + "us max over " + std::to_string(executes) + " calls (" +
          std::to_string(batched) + " batched)";
  // The GPU half of the same question, and the only field the CPU timer cannot answer: what the
  // pair's copies and Execute calls cost the GPU. Absent when the device refused the query heap.
  if (gpuPairs != 0)
    text += " | gpu evaluate " + std::to_string(gpuTotal / gpuPairs) + "us avg " + std::to_string(gpuMax) +
            "us max over " + std::to_string(gpuPairs) + " samples (age-based readback)";
  if (state.gpuStageSamples) {
    text += " | gpu input-copy=" + std::to_string(state.gpuStageTotalUs[0] / state.gpuStageSamples) +
            "us generate-per-call=" + std::to_string(state.gpuExecuteSamples ? state.gpuStageTotalUs[1] / state.gpuExecuteSamples : 0) +
            "us output-copy=" + std::to_string(state.gpuStageTotalUs[2] / state.gpuStageSamples) + "us";
    state.gpuStageTotalUs = {};
    state.gpuStageSamples = 0;
    state.gpuExecuteSamples = 0;
  }
  text += " | " + std::to_string(state.width) + "x" + std::to_string(state.height) + " format " +
          std::to_string(static_cast<int>(state.format)) + " model frames " + std::to_string(state.maxFrames) +
          " asked for " + std::to_string(g_requested.load(std::memory_order_relaxed));
  constexpr const char* kIdleNames[] = {"", "missing-inputs", "no-pair", "reset", "hudless-changed",
                                        "input-changed", "execute-error", "no-output", "copy-mismatch"};
  static_assert(sizeof(kIdleNames) / sizeof(kIdleNames[0]) == static_cast<size_t>(policy::Idle::Count),
                "one name per idle reason");
  for (size_t i = 1; i < sizeof(kIdleNames) / sizeof(kIdleNames[0]); ++i) {
    const auto count = counters.idle[i].exchange(0, std::memory_order_relaxed);
    if (count != 0) text += std::string(" | ") + kIdleNames[i] + " " + std::to_string(count);
  }
  xess_mod::WriteLog("rates", text);
}
// hooked: Preflight passed, so the mode can serve this game's DLSS-G (no hook is installed by this
// route; the name is the panel's, from the module-hook design this replaced).
struct Report {
  bool generating{};
  bool hooked{};
  std::string failure;
  bool evaluating{};  // DLSS-G called the generator within the last two seconds
  policy::Idle idle{policy::Idle::None};
};
inline Report Snapshot() {
  const auto now = GetTickCount64();
  const auto tick = g_last_generated_tick.load(std::memory_order_relaxed);
  const auto evaluated = g_last_evaluate_tick.load(std::memory_order_relaxed);
  std::lock_guard guard(g_failure_lock);
  Report report;
  report.generating = tick != 0 && now - tick < 2000;
  report.hooked = g_preflight_passed.load();
  report.evaluating = evaluated != 0 && now - evaluated < 2000;
  report.idle = static_cast<policy::Idle>(g_idle.load(std::memory_order_relaxed));
  report.failure = g_failure;
  return report;
}
inline DWORD FileTimestamp(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  IMAGE_DOS_HEADER dos{};
  IMAGE_NT_HEADERS nt{};
  if (!file.read(reinterpret_cast<char*>(&dos), sizeof(dos)) || !file.seekg(dos.e_lfanew) ||
      !file.read(reinterpret_cast<char*>(&nt), sizeof(nt)))
    return 0;
  return nt.FileHeader.TimeDateStamp;
}
// Before the mode serves a frame: XeFG's offsets are for one exact Intel build, so a mode that cannot
// run must refuse here and let the core generate instead. Reads the files without loading them, which
// also makes it safe under the loader lock. Passed or failed once per process (the files cannot change
// under a running game), so every later call is a load of a const bool.
inline bool Preflight() {
  static const bool passed = [] {
    const auto directory = AddonDirectory();
    std::error_code error;
    if (!std::filesystem::exists(directory / L"libxess_fg.dll", error)) {
      Fail("libxess_fg.dll not found");
      return false;
    }
    if (FileTimestamp(directory / L"libxess_fg.dll") != kKnownTimestamp) {
      Fail("libxess_fg.dll is not the supported 1.3.1.78");
      return false;
    }
    if (!std::filesystem::exists(directory / L"libxell.dll", error)) {
      Fail("libxell.dll not found");
      return false;
    }
    g_preflight_passed = true;
    return true;
  }();
  return passed;
}

inline int Guarded(void* function, void* context, void* a, void* b) noexcept {
  using Call = int(__cdecl*)(void*, void*, void*);
  __try {
    return reinterpret_cast<Call>(function)(context, a, b);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -100000;
  }
}

// The file beside this add-on, or nothing: the RVAs this port carries belong to that exact build,
// and a game that ships its own libxess_fg.dll must not be served instead.
// The file a runtime was actually loaded from (upstream f9ced61): a copy the game already loaded
// wins over ours for libxell.dll, so the log has to name what ran, not what was asked for.
inline std::string RuntimePath(HMODULE module) {
  wchar_t text[MAX_PATH]{};
  return module != nullptr && GetModuleFileNameW(module, text, MAX_PATH) != 0
             ? std::filesystem::path(text).string()
             : std::string("not loaded");
}
inline HMODULE OpenRuntime(const wchar_t* name) {
  const auto local = AddonDirectory() / name;
  std::error_code error;
  if (!std::filesystem::exists(local, error)) return nullptr;
  return LoadLibraryExW(local.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
}

// Loaded modules and patched model code live for the process; only contexts change on resize.
inline bool LoadRuntime(ID3D12Device* device) {
  auto& state = Get();
  if (state.fg != nullptr) return true;
  const auto fg = OpenRuntime(L"libxess_fg.dll");
  if (fg == nullptr) {
    Fail("libxess_fg.dll could not be loaded");
    return false;
  }
  const auto* base = reinterpret_cast<const unsigned char*>(fg);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
  if (nt->FileHeader.TimeDateStamp != kKnownTimestamp) {
    FreeLibrary(fg);
    Fail("unknown libxess_fg.dll build");
    return false;
  }
  state.fg = fg;
  const auto ll = OpenRuntime(L"libxell.dll");
  std::string error;
  if (ll != nullptr && model::Publish(fg, ll, error)) state.modelFrames = kMaxFrames;
  else Log("multi-frame model refused, 2x only: " + (ll == nullptr ? std::string("libxell.dll not found") : error));
  // 1.8.3 (upstream f9ced61): name the files that actually ran -- a libxell the unlock cannot read
  // is what leaves 2x only, and the paths are the only way to tell which copy was loaded.
  Log("runtime " + RuntimePath(fg) + " and " + RuntimePath(ll));
  // The tensor-core route (src/xmx/vendor/cuda/): each recognized int8 conv layer program becomes
  // an NvAPI_D3D12_LaunchCubinShader launch in the provider's own command list, with no CUDA
  // context and no second queue. Must be in before the provider creates its pipeline states, i.e.
  // before the Init below. A refusal is not fatal: the DXIL port runs instead, as it did before.
  // Its own diagnostics go through SetLog; without it every cuda_* line the route emits is lost,
  // and "active" would be the only thing this build ever says about the tensor cores.
  xefg_cuda::SetLog([](const char* stage, const std::string& fields) noexcept { xess_mod::WriteLog(stage, fields); });
  Log(std::string("XeMFG payload ") + xefg_cuda::embedded::releaseTag + "; CUDA fatbin SHA-256 " +
      xefg_cuda::embedded::fatbin.hash);
  if (xefg_cuda::Install(device, fg, xess_payload::Read(xess_mod::Self(), xefg_cuda::embedded::fatbin), error)) {
    const auto route = xefg_cuda::Snapshot();
    Log("tensor-core route active, compute capability " + std::to_string(route.major) + "." + std::to_string(route.minor) +
        "; " + std::to_string(route.counters.layers) + " layer(s) recognized");
  } else {
    Log("tensor-core route refused (" + error + "); the DXIL port runs");
  }
  return true;
}

inline bool LoadContext(ID3D12Device* device) {
  if (!LoadRuntime(device)) return false;
  auto& state = Get();
  auto* base = reinterpret_cast<unsigned char*>(state.fg);
  void** wrapper = nullptr;
  const auto created = Guarded(base + kFactoryRva, device, &wrapper, nullptr);
  if (created != 0 || wrapper == nullptr) {
    Fail("factory returned " + std::to_string(created));
    return false;
  }
  // { 'DX12' magic, XefgContext* }
  if (wrapper[1] == nullptr ||
      reinterpret_cast<uintptr_t>(*static_cast<void***>(wrapper[1])) - reinterpret_cast<uintptr_t>(base) != kContextVtableRva) {
    Fail("unexpected context layout");
    return false;
  }
  state.context = wrapper;
  return true;
}
inline ComPtr<ID3D12Resource> Texture(ID3D12Device* device, D3D12_RESOURCE_DESC desc, D3D12_RESOURCE_STATES initial,
                                      D3D12_RESOURCE_FLAGS flags) {
  D3D12_HEAP_PROPERTIES heap{};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  desc.Flags = flags;
  desc.MipLevels = 1;
  desc.DepthOrArraySize = 1;
  desc.SampleDesc = {1, 0};
  desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  desc.Alignment = 0;
  ComPtr<ID3D12Resource> resource;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial, nullptr, IID_PPV_ARGS(&resource))))
    return nullptr;
  return resource;
}
// 1.8.3 (upstream 9f0a24e, the compute-list half): a compute list cannot name a graphics state, so a
// source in one is copied from the non-pixel state instead. Upstream also reads the state the game
// tagged the resource with for direct lists; Uplift does not hook slSetTag and has no such table, so
// a direct list keeps the state its caller declared.
inline D3D12_RESOURCE_STATES EffectiveSourceState(ID3D12GraphicsCommandList* list, D3D12_RESOURCE_STATES declared) {
  if (list->GetType() != D3D12_COMMAND_LIST_TYPE_COMPUTE) return declared;
  if ((declared & kGraphicsOnlyStates) == 0) return declared;
  return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
}
inline bool CopyCompatible(const D3D12_RESOURCE_DESC& to, const D3D12_RESOURCE_DESC& from) {
  return to.Dimension == from.Dimension && to.DepthOrArraySize == from.DepthOrArraySize &&
         to.MipLevels == from.MipLevels && to.SampleDesc.Count == from.SampleDesc.Count &&
         to.SampleDesc.Quality == from.SampleDesc.Quality &&
         policy::CanCopy(to.Width, to.Height, to.Format, from.Width, from.Height, from.Format);
}
// Preserve atlas coordinates. Depth-stencil and multisampled textures require whole-subresource copies.
inline policy::Area CopyArea(const D3D12_RESOURCE_DESC& desc, policy::Area area) {
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.MipLevels != 1 ||
      desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 ||
      (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0) return {};
  const auto valid = policy::InputArea(static_cast<uint32_t>(desc.Width), desc.Height, area);
  return valid.width == desc.Width && valid.height == desc.Height ? policy::Area{} : valid;
}
inline void RecordCopy(ID3D12GraphicsCommandList* list, ID3D12Resource* target, ID3D12Resource* source,
                       policy::Area area) {
  if (area.width == 0) {
    list->CopyResource(target, source);
    return;
  }
  const D3D12_TEXTURE_COPY_LOCATION to{target, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {0}};
  const D3D12_TEXTURE_COPY_LOCATION from{source, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {0}};
  const D3D12_BOX box{area.x, area.y, 0, area.x + area.width, area.y + area.height, 1};
  list->CopyTextureRegion(&to, area.x, area.y, 0, &from, &box);
}
// Two barrier calls per independent batch. Dependencies flush earlier copies before recording a
// subsequent read/write; shared sources need only one transition. No per-evaluate allocation.
class CopyBatch {
 public:
  explicit CopyBatch(ID3D12GraphicsCommandList* list) : list_(list) {}
  CopyBatch(const CopyBatch&) = delete;
  CopyBatch& operator=(const CopyBatch&) = delete;
  ~CopyBatch() { Flush(); }

  ID3D12GraphicsCommandList* List() const { return list_; }

  bool Add(ID3D12Resource* target, D3D12_RESOURCE_STATES targetState, ID3D12Resource* source,
           D3D12_RESOURCE_STATES sourceState, policy::Area area = {}) {
    if (target == nullptr || source == nullptr) return false;
    if (target == source) return true;
    const auto to = target->GetDesc(), from = source->GetDesc();
    if (!CopyCompatible(to, from)) {
      NoteIdle(policy::Idle::CopyMismatch);
      return false;
    }
    const auto* existing = FindSource(source);
    if (count_ >= kMaxBatch || IsTarget(target) || FindSource(target) ||
        IsTarget(source) || (existing && existing->state != sourceState)) {
      Flush();
    }
    copies_[count_++] = {{target, targetState}, {source, sourceState}, CopyArea(from, area)};
    return true;
  }

  void Flush() {
    if (count_ == 0) return;
    D3D12_RESOURCE_BARRIER barriers[kMaxBatch * 2]{};
    UINT count = 0;
    const auto push = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
      if (from == to) return;
      auto& barrier = barriers[count++];
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Transition.pResource = resource;
      barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      barrier.Transition.StateBefore = from;
      barrier.Transition.StateAfter = to;
    };
    for (size_t i = 0; i < count_; ++i) {
      const auto& copy = copies_[i];
      push(copy.target.resource, copy.target.state, D3D12_RESOURCE_STATE_COPY_DEST);
      // Only the first copy sharing this source transitions it.
      if (FindSource(copy.source.resource) == &copy.source)
        push(copy.source.resource, copy.source.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    if (count) list_->ResourceBarrier(count, barriers);
    for (size_t i = 0; i < count_; ++i)
      RecordCopy(list_, copies_[i].target.resource, copies_[i].source.resource, copies_[i].area);
    for (UINT i = 0; i < count; ++i)
      std::swap(barriers[i].Transition.StateBefore, barriers[i].Transition.StateAfter);
    if (count) list_->ResourceBarrier(count, barriers);
    count_ = 0;
  }

 private:
  static constexpr size_t kMaxBatch = 8;
  struct Entry { ID3D12Resource* resource; D3D12_RESOURCE_STATES state; };
  struct Job { Entry target, source; policy::Area area; };
  // True when the resource is already a destination of this batch.
  bool IsTarget(ID3D12Resource* resource) const {
    for (size_t i = 0; i < count_; ++i) {
      if (copies_[i].target.resource == resource) return true;
    }
    return false;
  }
  const Entry* FindSource(ID3D12Resource* resource) const {
    for (size_t i = 0; i < count_; ++i) {
      if (copies_[i].source.resource == resource) return &copies_[i].source;
    }
    return nullptr;
  }
  ID3D12GraphicsCommandList* list_;
  std::array<Job, kMaxBatch> copies_{};
  size_t count_{};
};
inline ID3D12Resource* Resource(const NVSDK_NGX_Parameter* params, const char* name) {
  ID3D12Resource* value = nullptr;
  return params->Get(name, &value) == NVSDK_NGX_Result_Success ? value : nullptr;
}
template <class T>
inline T Value(const NVSDK_NGX_Parameter* params, const char* name, T fallback) {
  T value{};
  return params->Get(name, &value) == NVSDK_NGX_Result_Success ? value : fallback;
}
inline void ResetFrameHistory(State& state) {
  for (auto& frame : state.frames) {
    frame.valid = false;
    frame.data = {};
  }
  state.current = 0;
  state.lastCaptureMs = 0;
  state.lastGenerated = false;
  state.batchPair = 0;
  state.batchFrames = 0;
  for (auto& stamp : state.stampPair) stamp = 0;
  state.gpuStageTotalUs = {};
  state.gpuStageSamples = 0;
  state.gpuExecuteSamples = 0;
}
inline void RetireFrameBuffers(State& state) {
  const auto retire = [&](ComPtr<ID3D12Resource>& resource) {
    if (resource) state.retired.Push(std::move(resource), state.retirePairs);
  };
  for (auto& frame : state.frames) {
    retire(frame.backbuffer);
    retire(frame.depth);
    retire(frame.motion);
    retire(frame.hudless);
  }
  for (auto& output : state.outputs) retire(output);
  ResetFrameHistory(state);
}
inline void ObserveBackend(ModeSnapshot mode, const NVSDK_NGX_Parameter* params) {
  auto& state = Get();
  // The generation also catches an off/on round trip between evaluations.
  if (state.modeGeneration != mode.generation) {
    if (mode.enabled) {
      ResetFrameHistory(state);
      // The retained XeFG context has its own history beyond the input copies.
      state.contextResetOwed = true;
    } else {
      RetireFrameBuffers(state);
    }
    state.modeGeneration = mode.generation;
  }

  // The original NGX evaluation runs immediately after this hook. Counting its first index gives
  // the retired resources the same 16-real-pair safety margin used while XeFG is active.
  if (!mode.enabled && params != nullptr) {
    const uint32_t requested = (std::max)(Value<uint32_t>(params, "DLSSG.MultiFrameCount", 1u), 1u);
    const uint32_t index = std::clamp(Value<uint32_t>(params, "DLSSG.MultiFrameIndex", 1u), 1u, requested);
    if (index == 1u) state.retired.Collect(++state.retirePairs);
  }
}
// Each copy has a shape to follow. The old one may still be in a command list on the GPU (dynamic
// resolution, a DLSS mode change), so it is retired, not released. The copy is recorded into
// `batch`, which the caller flushes once for the frame.
inline bool Capture(ID3D12Device* device, CopyBatch& batch, ComPtr<ID3D12Resource>& copy, ID3D12Resource* source,
                    D3D12_RESOURCE_STATES sourceState, policy::Area area = {}) {
  auto& state = Get();
  if (source == nullptr) {
    if (copy) state.retired.Push(std::move(copy), state.retirePairs);
    return true;
  }
  const auto shape = source->GetDesc();
  // One GetDesc on the copy, not three: it is a virtual call into the driver, and at 6x this runs
  // four times per displayed frame.
  if (copy) {
    const auto existing = copy->GetDesc();
    if (existing.Width != shape.Width || existing.Height != shape.Height || existing.Format != shape.Format)
      state.retired.Push(std::move(copy), state.retirePairs);
  }
  if (!copy) copy = Texture(device, shape, kXefgInputState, D3D12_RESOURCE_FLAG_NONE);
  if (!copy) return false;
  return batch.Add(copy.Get(), kXefgInputState, source, EffectiveSourceState(batch.List(), sourceState), area);
}
inline Input Describe(ID3D12Resource* copy) {
  Input input{};
  input.resource = copy;
  if (copy != nullptr) {
    const auto desc = copy->GetDesc();
    input.width = static_cast<uint32_t>(desc.Width);
    input.height = desc.Height;
  }
  return input;
}
// What the game declares of an input as the part to read; DLSS-G passes the subrect under these names.
inline policy::Area RawArea(const NVSDK_NGX_Parameter* params, const char* name) {
  const std::string prefix(name);
  return {Value<uint32_t>(params, (prefix + "SubrectBaseX").c_str(), 0u),
          Value<uint32_t>(params, (prefix + "SubrectBaseY").c_str(), 0u),
          Value<uint32_t>(params, (prefix + "SubrectWidth").c_str(), 0u),
          Value<uint32_t>(params, (prefix + "SubrectHeight").c_str(), 0u)};
}
// The four numbers as declared, zeros included: DLSS-G passes the keys either way, so a game that
// declares an area has to be told apart from one that declares nothing.
inline std::string AreaText(const policy::Area& area) {
  return std::to_string(area.x) + "," + std::to_string(area.y) + " " + std::to_string(area.width) + "x" +
         std::to_string(area.height);
}
// An absent or out-of-range declaration means the whole texture (policy::InputArea).
inline policy::Area DeclaredArea(const NVSDK_NGX_Parameter* params, const char* name, const Input& input) {
  return policy::InputArea(input.width, input.height, RawArea(params, name));
}
inline void Assign(Input& input, const policy::Area& area) {
  input.baseX = area.x;
  input.baseY = area.y;
  input.width = area.width;
  input.height = area.height;
}
inline bool SameInputLayout(const FrameData& previous, const FrameData& next) {
  const auto same = [](const Input& a, const Input& b) {
    return a.baseX == b.baseX && a.baseY == b.baseY && a.width == b.width && a.height == b.height &&
           a.resource->GetDesc().Format == b.resource->GetDesc().Format;
  };
  return same(previous.depth, next.depth) && same(previous.motion, next.motion);
}
// XeFG takes depth only if it is the motion vectors' own size (developer guide, Inputs: "Buffer size must be the
// same as the motion vectors buffer"), and it compares these fields rather than the textures, so both copies
// keep the shape they were taken at and are handed the area they share. A size further than a percent from the
// other is another picture, not a rounding -- this game's 0.67 setting hands over a 1368x1024 depth with
// 1367x769 motion -- and is left for XeFG to refuse, unless the game declared the areas itself.
inline void MatchDepthAndMotion(const NVSDK_NGX_Parameter* params, FrameData& data) {
  const policy::Area depth = DeclaredArea(params, "DLSSG.Depth", data.depth);
  const policy::Area motion = DeclaredArea(params, "DLSSG.MVecs", data.motion);
  const bool declared = depth.width != data.depth.width || depth.height != data.depth.height ||
                        motion.width != data.motion.width || motion.height != data.motion.height;
  if (!declared && !(policy::SameShapeWithinOnePercent(data.depth.width, data.motion.width) &&
                     policy::SameShapeWithinOnePercent(data.depth.height, data.motion.height))) {
    return;
  }
  const auto [sharedDepth, sharedMotion] = policy::SharedArea(depth, motion);
  if (sharedDepth == policy::Area{0, 0, data.depth.width, data.depth.height} &&
      sharedMotion == policy::Area{0, 0, data.motion.width, data.motion.height}) return;
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) {
    Log("depth " + std::to_string(data.depth.width) + "x" + std::to_string(data.depth.height) + " and motion " +
        std::to_string(data.motion.width) + "x" + std::to_string(data.motion.height) + " differ, using " +
        std::to_string(sharedDepth.width) + "x" + std::to_string(sharedDepth.height) + " at depth " +
        std::to_string(sharedDepth.x) + "," + std::to_string(sharedDepth.y) + " motion " +
        std::to_string(sharedMotion.x) + "," + std::to_string(sharedMotion.y));
  }
  Assign(data.depth, sharedDepth);
  Assign(data.motion, sharedMotion);
}
inline bool CaptureInputs(ID3D12Device* device, CopyBatch& batch, Copies& next,
                          const NVSDK_NGX_Parameter* params, ID3D12Resource* backbuffer,
                          ID3D12Resource* depth, ID3D12Resource* motion, ID3D12Resource* hudless) {
  auto& state = Get();
  // A game that hands the same resource as both backbuffer and HUD-less input has no HUD-less input
  // of its own: the backbuffer copy already is that input, and copying it again would be a second
  // full-resolution copy of the same pixels. The copies alias one texture (refcounted), and the
  // retire queue releases both references.
  const bool sharedHudless = hudless != nullptr && hudless == backbuffer;
  // A previously shared capture must become independent before either destination is written.
  if (!sharedHudless && next.hudless && next.hudless.Get() == next.backbuffer.Get())
    state.retired.Push(std::move(next.hudless), state.retirePairs);
  auto& data = next.data;
  data = {};
  data.depth = Describe(depth);
  data.motion = Describe(motion);
  MatchDepthAndMotion(params, data);
  const policy::Area depthArea{data.depth.baseX, data.depth.baseY, data.depth.width, data.depth.height};
  const policy::Area motionArea{data.motion.baseX, data.motion.baseY, data.motion.width, data.motion.height};
  if (!Capture(device, batch, next.backbuffer, backbuffer, kBackbufferState) ||
      !Capture(device, batch, next.depth, depth, kInputState, depthArea) ||
      !Capture(device, batch, next.motion, motion, kInputState, motionArea) ||
      (!sharedHudless && !Capture(device, batch, next.hudless, hudless, kInputState))) {
    return false;
  }
  if (sharedHudless) {
    if (next.hudless && next.hudless.Get() != next.backbuffer.Get())
      state.retired.Push(std::move(next.hudless), state.retirePairs);
    next.hudless = next.backbuffer;
  }
  data.backbuffer = Describe(next.backbuffer.Get());
  data.depth.resource = next.depth.Get();
  data.motion.resource = next.motion.Get();
  data.hudless = Describe(next.hudless.Get());
  void* projection = nullptr;
  if (params->Get("DLSSG.CameraViewToClip", &projection) == NVSDK_NGX_Result_Success && projection != nullptr)
    std::memcpy(data.projection, projection, sizeof(data.projection));
  data.resolution[0] = static_cast<float>(state.width);
  data.resolution[1] = static_cast<float>(state.height);
  data.jitter[0] = Value<float>(params, "DLSSG.JitterOffsetX", 0.f);
  data.jitter[1] = Value<float>(params, "DLSSG.JitterOffsetY", 0.f);
  data.motionScale[0] = Value<float>(params, "DLSSG.MvecScaleX", 1.f);
  data.motionScale[1] = Value<float>(params, "DLSSG.MvecScaleY", 1.f);
  const bool reset = Value<unsigned int>(params, "DLSSG.Reset", 0) != 0;
  data.reset = reset ? 1 : 0;
  next.valid = true;
  return true;
}
inline std::string Shape(ID3D12Resource* resource) {
  if (resource == nullptr) return "none";
  const auto desc = resource->GetDesc();
  return std::to_string(desc.Width) + "x" + std::to_string(desc.Height) + "/" +
         std::to_string(static_cast<int>(desc.Format));
}
// Depth and motion carry the area XeFG reads as well as the texture they were copied from: these four
// numbers are what it compares, so a refusal has to show them.
inline std::string InputShape(const Input& input) {
  return Shape(input.resource) + " area " + std::to_string(input.baseX) + "," + std::to_string(input.baseY) + " " +
         std::to_string(input.width) + "x" + std::to_string(input.height);
}
inline std::string Number(float value) {
  char buffer[32]{};
  std::snprintf(buffer, sizeof(buffer), "%.4g", value);
  return buffer;
}
// Everything about a frame that XeFG can refuse it for. The jitter is not in here: it moves every
// frame and a log line per frame is noise.
inline std::string Layout(const FrameData& data) {
  return "res " + Number(data.resolution[0]) + "x" + Number(data.resolution[1]) + " mvec " +
         Number(data.motionScale[0]) + "," + Number(data.motionScale[1]) + " reset " + std::to_string(data.reset) +
         " backbuffer " + Shape(data.backbuffer.resource) + " depth " + InputShape(data.depth) + " motion " +
         InputShape(data.motion) + " hudless " + Shape(data.hudless.resource);
}
// Compare shapes, not resource addresses: a driver can reuse a destroyed resource's address.
using ShapeNumbers = std::array<uint32_t, 3>;
inline ShapeNumbers ShapeOf(ID3D12Resource* resource) {
  if (resource == nullptr) return {};
  const auto desc = resource->GetDesc();
  return {static_cast<uint32_t>(desc.Width), desc.Height, static_cast<uint32_t>(desc.Format)};
}
// Every argument the mode hands XeFG, once per distinct combination. A refused mode has to say what it
// was refused for, and the game's own input sizes are the only arguments that move with an upscaler
// setting (the context's shape is fixed at init, and only a resize changes it). The key holds shapes,
// not resources: DLSS-G and the game rotate the buffers they hand over, so a pointer-keyed line would
// print the same numbers once per evaluate. The frame index and DLSSG.OutputReal stay out for the
// same reason: the index walks 1..5 within every pair, and only the first evaluate carries OutputReal.
inline void NoteArguments(const NVSDK_NGX_Parameter* params, ID3D12Resource* backbuffer, ID3D12Resource* depth,
                          ID3D12Resource* motion, ID3D12Resource* hudless, ID3D12Resource* interpolated,
                          uint32_t requested, uint32_t frames) {
  auto& state = Get();
  // Once per real-frame pair, compare numeric shapes and areas before formatting a diagnostic.
  struct Key {
    ShapeNumbers shapes[4];  // backbuffer, depth, motion, hudless
    policy::Area areas[2];
    uint32_t requested, frames, width, height, format, flags;
    bool operator==(const Key&) const = default;
  };
  const policy::Area depthArea = RawArea(params, "DLSSG.Depth");
  const policy::Area motionArea = RawArea(params, "DLSSG.MVecs");
  const Key key{{ShapeOf(backbuffer), ShapeOf(depth), ShapeOf(motion), ShapeOf(hudless)},
                {depthArea, motionArea}, requested, frames, state.width, state.height,
                static_cast<uint32_t>(state.format), state.flags};
  static Key lastKey{};
  static bool seen = false;
  static uint32_t emitted = 0, changed = 0;
  if (seen && key == lastKey) return;
  lastKey = key;
  seen = true;
  // A change on every evaluate is a rotation the shapes did not filter, not a diagnosis: the first
  // thirty-two combinations print, then one line per sixty-four changes, so the log keeps the history
  // without owning the file. No line is ever dropped silently.
  ++changed;
  if (emitted >= 32 && changed < 64) return;
  changed = 0;
  ++emitted;
  const std::string shapes = "backbuffer " + Shape(backbuffer) + " depth " + Shape(depth) + " motion " + Shape(motion) +
                             " hudless " + Shape(hudless) + " interpolated " + Shape(interpolated) +
                             " depth-declared " + AreaText(depthArea) +
                             " mvec-declared " + AreaText(motionArea) + " frames " +
                             std::to_string(frames) + " requested " + std::to_string(requested) + " context " +
                             std::to_string(state.width) + "x" +
                             std::to_string(state.height) + " format " +
                             std::to_string(static_cast<int>(state.format)) + " flags " + std::to_string(state.flags);
  xess_mod::WriteLog("arguments", shapes);
}
// What XeFG was handed when it refused: the frame's own numbers, not just the resources.
inline void NoteRefused(const ExecuteParams& execute) {
  const std::string layout = "frameCount " + std::to_string(execute.frameCount) + " outputs " +
                            std::to_string(execute.outputCount) + " | previous " + Layout(execute.previous) +
                            " | next " + Layout(execute.next);
  static std::string last;
  if (layout == last) return;
  last = layout;
  xess_mod::WriteLog("refused", "execute refused: " + layout + " | firstFrame " +
                                    std::to_string(execute.firstFrame) + " jitter " + Number(execute.next.jitter[0]) +
                                    "," + Number(execute.next.jitter[1]));
}
constexpr uint32_t kFlagDepthInverted = 1u << 0;
constexpr uint32_t kFlagMotionJittered = 1u << 4;
// The pair's GPU time. Everything here is optional: a device that refuses one of the three objects
// leaves the rates line without its gpu field and changes nothing else.
inline bool StampsReady(ID3D12Device* device) {
  auto& state = Get();
  if (state.stampReady) return true;
  if (state.stampFailed || device == nullptr) return false;
  const auto giveUp = [&] {
    state.stampFailed = true;
    return false;
  };
  D3D12_QUERY_HEAP_DESC heap{};
  heap.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  heap.Count = kStampSlots * kStampsPerSlot;
  if (FAILED(device->CreateQueryHeap(&heap, IID_PPV_ARGS(&state.stamps)))) return giveUp();
  D3D12_HEAP_PROPERTIES readback{};
  readback.Type = D3D12_HEAP_TYPE_READBACK;
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = kStampSlots * kStampsPerSlot * sizeof(uint64_t);
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_UNKNOWN;
  desc.SampleDesc = {1, 0};
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                            nullptr, IID_PPV_ARGS(&state.stampsReadback))))
    return giveUp();
  D3D12_COMMAND_QUEUE_DESC queue{};
  queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  // This queue is only needed to read the timestamp frequency.
  ComPtr<ID3D12CommandQueue> clock;
  if (FAILED(device->CreateCommandQueue(&queue, IID_PPV_ARGS(&clock)))) return giveUp();
  if (FAILED(clock->GetTimestampFrequency(&state.stampFrequency)) || state.stampFrequency == 0) return giveUp();
  state.stampReady = true;
  return true;
}
// Read aged slots without waiting. Age is a heuristic, not fence-verified completion; reject torn or
// nonsensical pairs (a pause or debugging stop) rather than folding them into the rates.
inline void ReadStamps(bool fence_completed = false) {
  auto& state = Get();
  if (!state.stampReady) return;
  const D3D12_RANGE all{0, kStampSlots * kStampsPerSlot * sizeof(uint64_t)};
  void* mapped = nullptr;
  if (FAILED(state.stampsReadback->Map(0, &all, &mapped)) || mapped == nullptr) return;
  const auto* values = static_cast<const uint64_t*>(mapped);
  auto& counters = Counters();
  for (uint32_t slot = 0; slot < kStampSlots; ++slot) {
    const auto pair = state.stampPair[slot];
    if (pair == 0 || (!fence_completed && state.pairs < pair + kStampAgePairs)) continue;
    state.stampPair[slot] = 0;
    const auto* times = values + slot * kStampsPerSlot;
    const auto begin = times[0], end = times[3];
    if (times[1] < begin || times[2] < times[1] || end < times[2]) continue;
    if (end <= begin) continue;
    const auto spent = static_cast<uint64_t>((end - begin) * 1000000ull / state.stampFrequency);
    if (spent == 0 || spent > kStampMaxUs) continue;
    counters.gpuTotalUs.fetch_add(spent, std::memory_order_relaxed);
    counters.gpuPairs.fetch_add(1, std::memory_order_relaxed);
    RaisePeak(counters.gpuMaxUs, static_cast<uint32_t>(spent));
    for (uint32_t stage = 0; stage < 3; ++stage)
      if (state.stampExecuted[slot])
        state.gpuStageTotalUs[stage] += (times[stage + 1] - times[stage]) * 1000000ull / state.stampFrequency;
    if (!state.stampExecuted[slot]) state.gpuStageTotalUs[2] += spent;
    ++state.gpuStageSamples;
    if (state.stampExecuted[slot]) ++state.gpuExecuteSamples;
  }
  const D3D12_RANGE none{0, 0};
  state.stampsReadback->Unmap(0, &none);
}
// Each sample stays within a single evaluate/list. This excludes the provider
// pacing and unrelated GPU work between the pair's separate evaluates. No waits.
class EvaluateStamps {
 public:
  EvaluateStamps(ID3D12GraphicsCommandList* list, uint64_t pair, bool first_evaluate) : list_(list), pair_(pair) {
    auto& state = Get();
    if ((pair - 1) % kStampPeriodPairs || !StampsReady(state.device.Get())) return;
    // Collect once per sampled pair, before choosing any of its evaluate slots.
    if (first_evaluate) ReadStamps();
    slot_ = state.stampSlot;
    if (state.stampPair[slot_]) return;
    state.stampSlot = (slot_ + 1) % kStampSlots;
    active_ = true;
    Stamp(0);
  }
  void BeforeExecute() { if (active_) { Stamp(1); execute_ = true; } }
  void AfterExecute() { if (active_) Stamp(2); }
  ~EvaluateStamps() {
    if (!active_) return;
    if (!execute_) { Stamp(1); Stamp(2); }
    Stamp(3);
    auto& state = Get();
    list_->ResolveQueryData(state.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot_ * kStampsPerSlot,
                           kStampsPerSlot, state.stampsReadback.Get(), slot_ * kStampsPerSlot * sizeof(uint64_t));
    state.stampPair[slot_] = pair_;
    state.stampExecuted[slot_] = execute_;
  }
 private:
  void Stamp(uint32_t stage) { list_->EndQuery(Get().stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot_ * kStampsPerSlot + stage); }
  ID3D12GraphicsCommandList* list_;
  uint64_t pair_;
  uint32_t slot_{};
  bool active_{}, execute_{};
};

inline bool Prepare(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* params, const D3D12_RESOURCE_DESC& output,
                    uint32_t requested) {
  auto& state = Get();
  const auto ready = [&] {
    if (state.refused) { state.refused = false; ClearFailure(); }
    return true;
  };
  uint32_t flags = 0;
  if (Value<int>(params, "DLSSG.DepthInverted", 0) != 0) flags |= kFlagDepthInverted;
  if (Value<int>(params, "DLSSG.MvecJittered", 0) != 0) flags |= kFlagMotionJittered;
  const auto width = static_cast<uint32_t>(output.Width);
  // 2x asks for one generated frame and gets Intel's two-frame model (policy::ModelFrames); every
  // other multiplier gets the ported five-frame model. On the first call modelFrames is still 1 --
  // Publish runs inside LoadContext below -- so this is recomputed after it.
  const bool twoFrameModel = !state.twoFrameRefused;
  uint32_t frames = policy::ModelFrames(requested, state.modelFrames, twoFrameModel);
  // The common call costs no driver work: every evaluate of every pair asks for the same shape on the
  // same list, and list->GetDevice is an AddRef/Release round trip into the runtime -- six of them per
  // pair at 6x. A command list never changes devices, so a different list takes the full path below,
  // and that is what notices a device replaced with one of the same shape.
  if (state.context != nullptr && list == state.preparedList && width == state.width &&
      output.Height == state.height && output.Format == state.format && flags == state.flags &&
      frames <= state.maxFrames) {
    return ready();
  }
  ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return false;
  // A new device needs a new context even with the same shape, and so does a capacity that cannot serve
  // the request: a five-frame context serves 2x, a one-frame context does not serve 3x.
  policy::ContextShape wanted{device.Get(), width, output.Height, static_cast<uint32_t>(output.Format), flags, frames};
  if (state.context != nullptr &&
      policy::Serves({state.device.Get(), state.width, state.height, static_cast<uint32_t>(state.format), state.flags,
                      state.maxFrames},
                     wanted)) {
    state.preparedList = list;
    return ready();
  }
  // A shape XeFG already refused is not retried every frame; one whose shape changed is.
  if (state.refused && wanted == state.refusedShape) return false;
  const auto cached = std::find_if(state.cachedContexts.begin(), state.cachedContexts.end(),
      [&](const CachedContext& context) { return policy::Serves(context.shape, wanted); });
  const bool reuse = cached != state.cachedContexts.end();
  // An unseen shape at the retention limit is refused without poisoning existing contexts.
  // Returning to a cached size must still work, even after many resolution switches.
  if (!reuse && state.contexts >= policy::kMaxContexts) {
    Fail("XMX context retention limit reached for this output shape; return to a previously used size or restart the game");
    state.refusedShape = wanted;
    state.refused = true;
    return false;
  }
  CachedContext restored;
  if (reuse) {
    restored = std::move(*cached);
    state.cachedContexts.erase(cached);
  }
  if (state.context != nullptr) {
    state.cachedContexts.push_back({state.context, state.device,
        {state.device.Get(), state.width, state.height, static_cast<uint32_t>(state.format), state.flags, state.maxFrames}});
    RetireFrameBuffers(state);
    state.context = nullptr;
  }
  state.device = device;
  state.preparedList = list;
  state.contextResetOwed = true;
  const auto use_shape = [&](uint32_t capacity) {
    state.width = width;
    state.height = output.Height;
    state.format = output.Format;
    state.flags = flags;
    state.maxFrames = capacity;
    state.outputDesc = output;
    return ready();
  };
  if (reuse) {
    state.context = restored.context;
    Log("reused context " + std::to_string(width) + "x" + std::to_string(output.Height) +
        "; retained contexts " + std::to_string(state.contexts));
    return use_shape(restored.shape.frames);
  }
  ++state.contexts;
  if (!LoadContext(state.device.Get())) {
    state.failed = true;
    return false;
  }
  // Publish just ran, so the ceiling the model can serve is only known now (and on a 2x-only title it
  // is all this asks for).
  frames = policy::ModelFrames(requested, state.modelFrames, twoFrameModel);
  wanted.frames = frames;
  InitParams init{};
  init.width = width;
  init.height = output.Height;
  init.format = output.Format;
  const bool strip = (flags & kFlagMotionJittered) != 0 && frames > 1 && uplift::xmx::JitterStrip();
  init.flags = strip ? flags & ~kFlagMotionJittered : flags;
  init.maxFrames = frames;
  init.creationMask = 1;
  init.visibleMask = 1;
  // Upstream 1.8.3 also starts Intel's own 2x model when the ported multi-frame model throws inside
  // Init (-1000) on inputs Intel's model takes (HZD Remastered's jittered motion vectors, flags 17):
  // that retry runs on a second context, with the game's real flags and maxFrames 1. The log names
  // both attempts, so a game left at 2x says whether it was asked for 2x or fell back to it.
  const auto initialize = [&] {
    const auto result = Guarded(reinterpret_cast<unsigned char*>(state.fg) + kInitRva, state.context, &init, nullptr);
    Log("init " + std::to_string(width) + "x" + std::to_string(output.Height) + " format " +
        std::to_string(static_cast<int>(output.Format)) + " flags " + std::to_string(init.flags) + " frames " +
        std::to_string(init.maxFrames) + " result " + std::to_string(result));
    return result;
  };
  auto result = initialize();
  if (strip && result == 0)
    Log("the multi-frame model runs without the jittered-motion flag (XmxJitter=0 under [Uplift] restores Intel's 2x model)");
  // Either model can refuse a game's inputs, and each has the other as its fallback: the ported
  // multi-frame model falls back to Intel's 2x model (upstream 1.8.3), and 2x's own model falls back
  // to the five-frame model's t=1/2 frame, which is what every multiplier ran before ModelFrames.
  uint32_t fallbackFrames = 0;
  if (frames > 1) fallbackFrames = 1;
  else if (twoFrameModel && state.modelFrames > 1) fallbackFrames = state.modelFrames;
  if (result != 0 && fallbackFrames != 0 && state.contexts < policy::kMaxContexts) {
    ++state.contexts;
    if (LoadContext(state.device.Get())) {
      const bool fallbackStrip = (flags & kFlagMotionJittered) != 0 && fallbackFrames > 1 && uplift::xmx::JitterStrip();
      init.flags = fallbackStrip ? flags & ~kFlagMotionJittered : flags;
      init.maxFrames = fallbackFrames;
      result = initialize();
      if (result == 0) {
        if (fallbackFrames == 1) {
          // The ceiling itself drops: every later call computes frames from it, so leaving it at
          // five would rebuild a context per evaluate instead of settling on what works.
          state.modelFrames = 1;
          Log("the multi-frame model refused these inputs; Intel's 2x model runs instead");
        } else {
          state.twoFrameRefused = true;
          Log("Intel's 2x model refused these inputs; the multi-frame model's t=1/2 frame runs instead");
        }
        frames = fallbackFrames;
      }
    }
  }
  if (result != 0) {
    // Init failed on this handle. The old shape still describes the previous context, so keeping
    // a non-null handle would let the same-list fast path reuse this failed one after a resize back.
    state.context = nullptr;
    state.preparedList = nullptr;
    // Found out only here: the hook into NVIDIA's generation is gone long before this, so a game
    // whose output format XeFG cannot take has to be told what to change.
    Fail(output.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
             ? "XMX cannot use this game's scRGB HDR output (result " + std::to_string(result) + "); turn HDR off or use XeMFG"
             : "XeFG initialization returned " + std::to_string(result));
    state.maxFrames = 1;
    state.refusedShape = wanted;
    state.refused = true;
    return false;
  }
  return use_shape(frames);
}
// True when this call produced what NGX expects.
inline bool Generate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* params, bool& realWritten) {
  auto& state = Get();
  if (state.failed) return false;
  auto* backbuffer = Resource(params, "DLSSG.Backbuffer");
  auto* interpolated = Resource(params, "DLSSG.OutputInterpolated");
  auto* real = Resource(params, "DLSSG.OutputReal");
  auto* depth = Resource(params, "DLSSG.Depth");
  auto* motion = Resource(params, "DLSSG.MVecs");
  auto* hudless = Resource(params, "DLSSG.HUDLess");
  if (backbuffer == nullptr || interpolated == nullptr || depth == nullptr || motion == nullptr) {
    NoteIdle(policy::Idle::MissingInputs);
    return false;
  }
  const auto requested = (std::max)(Value<unsigned int>(params, "DLSSG.MultiFrameCount", 1), 1u);
  const auto requestedIndex = std::clamp(Value<unsigned int>(params, "DLSSG.MultiFrameIndex", 1), 1u, requested);
  // Prepare sets `failed` itself when retrying cannot help.
  if (!Prepare(list, params, interpolated->GetDesc(), requested)) return false;
  // Frames past the model's limit repeat the last one it produced rather than failing the mode: the
  // multiplier is the game's setting, and refusing it left the picture on NVIDIA's frames mid-game.
  const auto plan = policy::PlanFrames(requested, requestedIndex, state.maxFrames);
  g_requested.store(requested, std::memory_order_relaxed);
  const auto frameCount = plan.count;
  const auto frameIndex = plan.index;
  if (requestedIndex == 1)
    NoteArguments(params, backbuffer, depth, motion, hudless, interpolated, requested, frameCount);
  if (plan.limited && g_frames_limit.exchange(state.maxFrames) == 0)
    Log(std::to_string(requested) + " generated frames asked for, this model produces " + std::to_string(state.maxFrames));
  // One batch for every copy this evaluate makes. It is flushed before Execute, which reads these
  // inputs; the output copy below is recorded after that and goes out with the batch's own flush.
  EvaluateStamps stamps(list, state.pairs + (requestedIndex == 1 ? 1 : 0), requestedIndex == 1);
  CopyBatch batch(list);
  // The real frame's output only changes once per pair: frameIndex 1 is the pair's first evaluate, and
  // the four that follow (5x/6x) would copy the same backbuffer into it four more times. Copying it
  // on the pair's first evaluate only is what "the real frame is captured once per pair" already
  // means for the inputs below.
  if (real != nullptr && requestedIndex == 1) {
    realWritten = batch.Add(real, kOutputState, backbuffer, kBackbufferState);
    if (!realWritten) return false;
  }
  // Past the model's limit: the last generated frame again, no new work.
  if (plan.repeat) {
    Counters().repeated.fetch_add(1, std::memory_order_relaxed);
    ID3D12Resource* source =
        (state.lastGenerated && state.outputs[frameIndex - 1]) ? state.outputs[frameIndex - 1].Get() : backbuffer;
    const bool copied = batch.Add(interpolated, kOutputState, source, source == backbuffer ? kBackbufferState : kOutputState);
    return copied;
  }
  auto* device = state.device.Get();
  // The real frame is captured once per pair; each generated frame only reads it.
  if (requestedIndex == 1) {
    ++state.pairs;
    state.retired.Collect(++state.retirePairs);
    const auto now = GetTickCount64();
    // How far apart the real frames are: this is the budget every generated frame of the pair has to fit
    // in, and the one number that separates the settings that work from the ones that stutter.
    if (state.lastCaptureMs != 0) {
      auto& counters = Counters();
      const auto gap = static_cast<uint32_t>(now - state.lastCaptureMs);
      counters.pairs.fetch_add(1, std::memory_order_relaxed);
      counters.gapTotalMs.fetch_add(gap, std::memory_order_relaxed);
      RaisePeak(counters.gapMaxMs, gap);
    }
    // After a pause the two real frames show unrelated moments.
    if (policy::PairIsStale(state.lastCaptureMs, now)) state.frames[state.current].valid = false;
    state.lastCaptureMs = now;
    state.current ^= 1;
    auto& next = state.frames[state.current];
    if (!CaptureInputs(device, batch, next, params, backbuffer, depth, motion, hudless)) {
      Fail("input copies");
      state.failed = true;
      return false;
    }
  }
  auto& next = state.frames[state.current];
  auto& previous = state.frames[state.current ^ 1];
  // Without a pair the real frame is shown again.
  bool generated = false;
  // This pair's frames were all generated by one call already (see the batch below): this evaluate
  // only copies the frame it was asked for. A refused batch leaves this false, and the frames are
  // generated one call at a time exactly as before.
  const bool reuse = state.batchPair == state.pairs && state.batchFrames >= frameIndex &&
                     state.outputs[frameIndex - 1] != nullptr;
  // One reason, not a chain of conditions: the panel and the log say which wait this is.
  auto idle = policy::Idle::None;
  if (!previous.valid) idle = policy::Idle::NoPair;
  else if (next.data.reset != 0) idle = policy::Idle::GameReset;
  else if (!SameInputLayout(previous.data, next.data)) idle = policy::Idle::InputChanged;
  else if ((next.hudless != nullptr) != (previous.hudless != nullptr)) idle = policy::Idle::HudlessChanged;
  else if (reuse) {
    // Already in outputs[frameIndex - 1]; counted like any other generated frame so that the rates
    // line keeps meaning "of the frames the game presented, this many were new".
    generated = true;
    Counters().generated.fetch_add(1, std::memory_order_relaxed);
    g_last_generated_tick.store(GetTickCount64(), std::memory_order_relaxed);
  } else {
    ExecuteParams execute{};
    execute.previous = previous.data;
    execute.next = next.data;
    if (state.contextResetOwed) execute.previous.reset = execute.next.reset = 1;
    ID3D12Resource* outputs[kMaxFrames]{};
    // Generate into owned UAV textures, then copy into the NGX outputs. Their state during XeFG
    // Execute is not part of the caller contract, so directly substituting them is unsafe.
    for (uint32_t i = 0; i < frameCount; ++i) {
      if (!state.outputs[i])
        state.outputs[i] = Texture(device, state.outputDesc, kOutputState, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
      if (!state.outputs[i]) {
        Fail("output texture");
        state.failed = true;
        return false;
      }
      outputs[i] = state.outputs[i].Get();
    }
    const uint32_t bases[kMaxFrames * 2]{};
    execute.outputs = outputs;
    execute.outputBases = bases;
    execute.outputCount = static_cast<uint8_t>(frameCount);
    // One call per pair instead of one per frame: the call starting at frame 0 does the pair-level
    // work (optical flow, the network's first half) and then each frame's own pass, so asking for
    // all the pair's frames at once saves the extra call shells, flushes and gaps that 5x/6x
    // otherwise place on the pair's critical path. firstFrame still says where this call's frames
    // go in outputs.
    const bool makeBatch = frameIndex == 1 && frameCount > 1;
    execute.firstFrame = makeBatch ? 0 : frameIndex - 1;
    execute.frameCount = makeBatch ? frameCount : 1;
    // Execute reads the captured inputs: they must be barriered and copied before it records.
    batch.Flush();
    stamps.BeforeExecute();

    const auto executeStarted = Microseconds();
    xefg_cuda::Adopt(list);
    const auto result = Guarded(reinterpret_cast<unsigned char*>(state.fg) + kExecuteRva, state.context, list, &execute);
    stamps.AfterExecute();
    g_total_executes.fetch_add(1, std::memory_order_relaxed);
    {
      auto& counters = Counters();
      counters.executes.fetch_add(1, std::memory_order_relaxed);
      if (makeBatch) counters.batched.fetch_add(1, std::memory_order_relaxed);
      const auto spent = static_cast<uint32_t>(Microseconds() - executeStarted);
      counters.executeTotalUs.fetch_add(spent, std::memory_order_relaxed);
      RaisePeak(counters.executeMaxUs, spent);
    }
    if (result < 0) {
      idle = policy::Idle::ExecuteError;
      // -4 is XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT. A scene change or a mode switch refuses a
      // single evaluate and the next one succeeds, so the transition in and out is not worth a line per
      // hiccup: NoteRefused says what was refused, and the rates line counts them per interval.
      if (result == -4) {
        Counters().refused.fetch_add(1, std::memory_order_relaxed);
        NoteRefused(execute);
      } else {
        Counters().errored.fetch_add(1, std::memory_order_relaxed);
        Log("execute failed: " + std::to_string(result));
      }
      if (result == -100000) {
        Fail("XeFG crashed while generating a frame");
        state.failed = true;
      }
    } else {
      generated = result == 0;
      if (!generated) {
        idle = policy::Idle::NoOutput;
      } else {
        state.contextResetOwed = false;
        Counters().generated.fetch_add(1, std::memory_order_relaxed);
        g_last_generated_tick.store(GetTickCount64(), std::memory_order_relaxed);
        if (makeBatch) {
          // The pair's remaining evaluates copy out of outputs; this is set only on success, so a
          // refused batch is retried one frame at a time.
          state.batchPair = state.pairs;
          state.batchFrames = frameCount;
        }
      }
    }
  }
  state.lastGenerated = generated;
  NoteIdle(idle);
  // The real-frame copy recorded above (if any) is still pending; add the output and let the
  // batch's destructor flush them together as one barrier pair.
  const D3D12_RESOURCE_STATES sourceState = generated ? kOutputState : kBackbufferState;
  ID3D12Resource* const source = generated ? state.outputs[frameIndex - 1].Get() : backbuffer;
  if (!batch.Add(interpolated, kOutputState, source, sourceState)) return false;
  // Close on the last requested evaluate, including copies of every batched/repeated output.
  return true;
}
// Repeats the real frame into every output NGX asked for: what a disabled mode and a failed
// generation both hand back. Less smooth, never black.
inline bool RepeatRealFrame(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* params, bool realWritten) {
  auto* backbuffer = Resource(params, "DLSSG.Backbuffer");
  auto* interpolated = Resource(params, "DLSSG.OutputInterpolated");
  if (backbuffer == nullptr || interpolated == nullptr) return false;
  CopyBatch batch(list);
  // A generation that failed after recording its real-frame copy already had that copy flushed by the
  // batch, so the same backbuffer is there: copying it again would write the same pixels twice.
  if (!realWritten) {
    if (auto* real = Resource(params, "DLSSG.OutputReal"))
      if (!batch.Add(real, kOutputState, backbuffer, kBackbufferState)) return false;
  }
  return batch.Add(interpolated, kOutputState, backbuffer, kBackbufferState);
}
// A generation that fails repeats the real frame rather than handing the evaluate back: the frame
// is already half-copied by then, so the core must not also write these buffers (hook.cpp's caller
// treats true as "the outputs are mine"). Less smooth, never black.
inline bool Evaluate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* params) {
  if (list == nullptr || params == nullptr) return false;
  Counters().asked.fetch_add(1, std::memory_order_relaxed);
  bool realWritten = false;
  const bool handled = Generate(list, params, realWritten) || RepeatRealFrame(list, params, realWritten);
  ReportRates();
  return handled;
}
}  // namespace uplift::xmx::generator
