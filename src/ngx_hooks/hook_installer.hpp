#pragma once

#include <Windows.h>

#include <vulkan/vulkan.h>

#include <atomic>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ngx_hooks/feature_registry.hpp"
#include "ngx_hooks/ngx_api.hpp"
#include "nr/ngx.hpp"

namespace nexus::ngx_hooks {

// One hooked CreateFeature call as the observer sees it.
struct CreateCall {
  NgxApi api = NgxApi::D3D12;
  ID3D12GraphicsCommandList* list = nullptr;  // on Vulkan, the VkCommandBuffer; on Direct3D 11, the ID3D11DeviceContext
  VkDevice vk_device = VK_NULL_HANDLE;        // NVSDK_NGX_VULKAN_CreateFeature1's device; null otherwise
  NVSDK_NGX_Feature feature = NVSDK_NGX_Feature_Reserved_Unknown;
  NVSDK_NGX_Parameter* parameters = nullptr;
  // The outermost call's return address. MinHook enters the detour by a jump, so this is the code
  // that called the export: the game, an interposer, or a runtime Nexus loaded itself.
  const void* caller = nullptr;
  std::optional<CreateSnapshot> submitted;  // dimensions submitted for the final original-call attempt; other metadata is read after creation
};

// One hooked EvaluateFeature call before the original runs.
struct EvaluateCall {
  NgxApi api = NgxApi::D3D12;
  ID3D12GraphicsCommandList* list = nullptr;  // on Vulkan, the VkCommandBuffer; on Direct3D 11, the ID3D11DeviceContext
  const NVSDK_NGX_Handle* handle = nullptr;
  const NVSDK_NGX_Parameter* parameters = nullptr;
  // Optional game-native DLSS-NR panel overrides. The detour applies only keys already present in the game's block and restores them after the original call.
  std::optional<nr::Controls> native_nr_controls;
  // Set by BeforeEvaluate: what DLSS reads as Color for this call only. On Vulkan an NVSDK_NGX_Resource_VK* (nr::AsResource), which the
  // detour writes into the block as a void*, as the game sets its own. On Direct3D 11 an ID3D11Resource* (nr::AsResource), which the
  // detour writes into the block with the ID3D11Resource* overload, as NGX_D3D11_EVALUATE_DLSS_EXT does, and puts back after the original.
  ID3D12Resource* color = nullptr;
  // The live preset swap (addon/dlss_swap.hpp): set by BeforeEvaluate to the handle the original evaluate must run with instead of the
  // game's (Nexus's own SuperSampling feature with the panel's presets). Null evaluates `handle`; AfterEvaluate still sees `handle`.
  const NVSDK_NGX_Handle* eval_handle = nullptr;
  // The XMX mode (src/xmx/): BeforeEvaluate already produced this frame's output into the DLSS-G
  // buffers, so the core's FrameGeneration evaluate must not run -- it would overwrite them, and hooked
  // it produces nothing anyway. A skipped evaluate reports success: the frame exists. Set only for a
  // frame XeFG really generated; a refusal leaves it false and the core runs its own generation.
  bool skip_original = false;
  // HUD-less (design §6): what DLSS-G reads as DLSSG.HUDLess for this call only. 0 leaves it, 1 hides it (null), 2 uses `hudless`
  // (an ID3D12Resource*, or an NVSDK_NGX_Resource_VK* on Vulkan). `hudless_owner` keeps that image alive until the game's value is back.
  // Direct3D 12 and Vulkan only. The detour writes it with the type the game's value was read with and puts the game's back after the original.
  uint8_t hudless_action = 0;
  void* hudless = nullptr;
  std::shared_ptr<const void> hudless_owner;
};

// Receives the hooked NGX calls. Every method runs on the game's calling
// thread, with no lock held by the detour. A method may throw: the detour catches, logs once, and
// the NGX call goes through unchanged.
class NgxObserver {
 public:
  virtual ~NgxObserver() = default;
  // Before the original CreateFeature. May change `call->parameters` (e.g. the preset swap's keys).
  virtual void BeforeCreate(CreateCall* call) = 0;
  // After the original CreateFeature, also when it failed (`handle` is then null).
  virtual void AfterCreate(const CreateCall& call, NVSDK_NGX_Handle* handle, NVSDK_NGX_Result result) = 0;
  // Before the original EvaluateFeature or EvaluateFeature_C, once per outermost call, with no lock held
  // by the detour. Setting `call->color` swaps DLSS's Color for this call: the detour writes it into the
  // game's block and puts the game's own Color back after the original, on every path.
  virtual void BeforeEvaluate(EvaluateCall* /*call*/) {}
  // BeforeEvaluate set `call->color`, but the game's own parameter block
  // had no readable Color for the detour to swap it into, so the swap did not happen. Same call, same
  // thread as BeforeEvaluate; may throw, caught and logged once like the others.
  virtual void OnColorSwapRejected(NgxApi /*api*/, ID3D12GraphicsCommandList* /*list*/, const NVSDK_NGX_Handle* /*handle*/) {}
  // Once per outermost evaluate after temporary swaps have been restored. A detour-completed call has original_ran=false.
  virtual void AfterEvaluate(NgxApi api, ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
                             const NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Result result, bool original_ran) = 0;
  // Before the original ReleaseFeature.
  virtual void BeforeRelease(NVSDK_NGX_Handle* handle) = 0;
  // After the original GetCapabilityParameters of an outermost call, when it returned a block. The
  // core caches the DLSS capability block, so this sees it once per copy in practice -- the render
  // scale override (addon/dlss_ratio.hpp) plants its OptimalSettings callback there. Runs on the
  // game's calling thread, with no lock held by the detour.
  virtual void AfterCapabilityParameters(NgxApi /*api*/, NVSDK_NGX_Parameter* /*parameters*/) {}
  // Batch 3 review I-1: before the original NVSDK_NGX_VULKAN_Shutdown1 of an outermost call (Streamline's slShutdown, before the game destroys
  // `device`, a VkDevice), with no lock held by the detour. `caller` is the call's return address (the game, an interposer, or a runtime Nexus
  // loaded itself). Every NGX call Nexus still has to make for `device` must happen here: after the original the core no longer serves it.
  // NVSDK_NGX_D3D12_Shutdown1 too (`api` D3D12, `device` the ID3D12Device the caller passed: ReShade's proxy, or the device itself).
  // NVSDK_NGX_D3D11_Shutdown1 (`api` D3D11, `device` the ID3D11Device the caller passed), and the core's device-less NVSDK_NGX_D3D11_Shutdown
  // (`device` null: every Direct3D 11 device).
  virtual void BeforeCoreShutdown(NgxApi /*api*/, void* /*device*/, const void* /*caller*/) {}
};

// `_nvngx.dll` or `nvngx.dll`, in any case: the NGX core file names Nexus hooks.
[[nodiscard]] bool IsNgxCoreFileName(std::wstring_view file_name);

// The NGX core module copy that received the outermost hooked call on this thread (the swap feature's
// creates and releases go through its own exports), or null outside one. One TLS read.
[[nodiscard]] HMODULE CurrentNgxCore();

// Nexus's own NGX feature calls, made from an observer callback of an outermost hooked call: they run
// the same module copy's original (trampolined) entry point, so no detour sees them -- no observer, no
// create-time overrides, no registry insert. The swap feature (addon/dlss_swap.hpp) creates and retires
// through these. Vulkan uses CreateFeature (the command buffer names the device); a copy that exports
// only CreateFeature1 cannot serve one (false, with Fail). `list` is the API's own command-list type
// punned as ID3D12GraphicsCommandList* (a VkCommandBuffer, or the Direct3D 11 device context).
NVSDK_NGX_Result OwnCreate(NgxApi api, ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature,
                           NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** out_handle);
NVSDK_NGX_Result OwnRelease(NgxApi api, NVSDK_NGX_Handle* handle);

struct HookedModule {
  std::wstring file_name;
  HMODULE module = nullptr;
  bool evaluate_c = false;  // the module exports D3D12 EvaluateFeature_C, and it is hooked too
  bool d3d12 = false;       // the D3D12 entry points are hooked
  bool vulkan = false;      // the Vulkan entry points are hooked
  bool vulkan_shutdown = false;  // NVSDK_NGX_VULKAN_Shutdown1 is hooked (Nexus releases NR on a device before it)
  bool d3d12_shutdown = false;   // NVSDK_NGX_D3D12_Shutdown1 is hooked (the same, on the game's Direct3D 12 device)
  bool d3d11 = false;               // the Direct3D 11 entry points are hooked
  bool d3d11_shutdown = false;      // NVSDK_NGX_D3D11_Shutdown1 is hooked
  bool d3d11_shutdown_all = false;  // the device-less NVSDK_NGX_D3D11_Shutdown is hooked (Final Fantasy XV's DLSS 1 SDK has no Shutdown1)
};

// The hooked APIs of `module` for the log: "Direct3D 12, Direct3D 11 and Vulkan", "Direct3D 12 and Vulkan", "Direct3D 11", ...
[[nodiscard]] std::string HookedApis(const HookedModule& module);

// True on a thread inside the original NVSDK_NGX_VULKAN_EvaluateFeature(_C) of an
// outermost hooked call, so a ReShade event raised by NGX's own commands (a pipeline bind) can tell it came from DLSS. One TLS read.
[[nodiscard]] bool InsideVulkanEvaluate();

// MinHook detours on CreateFeature, EvaluateFeature, EvaluateFeature_C (where exported) and
// ReleaseFeature of every loaded NGX core copy, and on the same copy's NVSDK_NGX_VULKAN_ CreateFeature, CreateFeature1,
// EvaluateFeature, EvaluateFeature_C, ReleaseFeature and Shutdown1 (where exported); NVSDK_NGX_D3D12_Shutdown1
// too, where exported (optional, as EvaluateFeature_C); and NVSDK_NGX_D3D11_ CreateFeature, EvaluateFeature, ReleaseFeature (required for that
// API), EvaluateFeature_C, Shutdown1 and Shutdown (optional, where exported); a Direct3D 11 entry point that cannot be hooked costs the Direct3D 11
// placements only. A copy is hooked when it exports any API's create, evaluate and release. The detours are process-wide, so one installer runs
// at a time. Nexus's module and every hooked module are pinned, so no detour, trampoline or notification
// ever dangles. GetCapabilityParameters is also hooked when exported by a supported API.
class HookInstaller {
 public:
  static constexpr size_t MAX_MODULES = 8u;

  HookInstaller() = default;
  ~HookInstaller();
  HookInstaller(const HookInstaller&) = delete;
  HookInstaller& operator=(const HookInstaller&) = delete;

  // Starts MinHook, pins Nexus, registers the DLL-load notification and hooks every NGX core
  // loaded now. False, with `error` set, when MinHook cannot start or another installer runs.
  bool Start(NgxObserver* observer, std::string* error);
  // Any thread; a relaxed load makes the no-op case (nothing pending) a single read, with an atomic
  // exchange only when the DLL-load notification saw an NGX core load since the last call, which it
  // then hooks. Call it from entry points, never under the loader lock; the add-on calls it on every
  // reset and execute, so the common case must stay cheap.
  void Poll();
  // Hooks every loaded NGX core copy that is not hooked yet; returns how many were newly hooked.
  size_t Scan();
  // Test cleanup: unhooks everything, drops the observer and the notification, stops MinHook. The
  // add-on never calls it; its hooks live as long as the process.
  void Shutdown();

  [[nodiscard]] bool Started() const;

 private:
  struct Installed {
    HookedModule module;
    std::vector<void*> exports;  // the export addresses whose calls reach Nexus
    std::vector<void*> targets;  // what MinHook hooks for them: the export, or what another tool's patch on it leads to
    std::vector<void*> hooked;     // by entry point, what takes that entry's calls (null where none does); another copy's same entry may share it
    // By entry point, where the calls `hooked` takes go on: MinHook's trampoline, or past another copy's hook further on (null where this module's
    // hook is not the one there).
    std::vector<void*> originals;
    std::vector<std::vector<void*>> ways;        // by entry point, the places its calls pass behind another tool's patch (hooks::ToolPatch::way)
    std::vector<std::vector<void*>> other_ways;  // the same for every other function the module exports, where a tool patched one
    size_t slot = 0;             // the DETOURS/g_originals index; never reused while poisoned
  };

  // Installs one previously unknown module while mutex_ is held; rejection records it for subsequent scans.
  bool InstallSlot(HMODULE module, const std::wstring& file_name);
  size_t ScanLocked();

  mutable std::shared_mutex mutex_;
  std::vector<Installed> installed_;
  std::vector<HMODULE> rejected_;  // NGX-named modules that cannot be hooked; never retried
  std::vector<std::vector<void*>> rejected_ways_;  // the ways behind patches on the functions of those Nexus read before it gave up
  std::atomic<bool> pending_{false};
  void* notification_cookie_ = nullptr;
  bool started_ = false;
};

}  // namespace nexus::ngx_hooks
