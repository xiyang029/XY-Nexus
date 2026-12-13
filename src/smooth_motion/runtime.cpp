#include "smooth_motion/runtime.hpp"

#include <bcrypt.h>
#include <array>
#include <fstream>
#include <vector>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <MinHook.h>
#include <intrin.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "ngx_hooks/minhook_once.hpp"

namespace uplift::smooth_motion {
namespace {
constexpr char kSha256[] = "0bda80be76070a9d22d6bdcf6daffaa6916e64a0b8bfef29da74fcf30f3fc7e4";
constexpr size_t kConfig = 0x7667d0;
constexpr size_t kDx11WrapperVtable = 0x1f26e8;
constexpr size_t kDx12WrapperVtable = 0x1f2800;
constexpr size_t kVulkanWrapperVtable = 0x1f2b30;
constexpr size_t kSwapchainMap = kConfig + 0x12b0;
size_t WrapperVtable(Api api) {
  switch (api) {
    case Api::DX11: return kDx11WrapperVtable;
    case Api::DX12: return kDx12WrapperVtable;
    case Api::VULKAN: return kVulkanWrapperVtable;
  }
  return 0;
}
const char* StatusText(Mode mode, Api api) {
  if (mode == Mode::DRIVER) return "Smooth Motion: driver control";
  const bool on = mode == Mode::ON;
  switch (api) {
    case Api::VULKAN: return on ? "Smooth Motion: On (Vulkan)" : "Smooth Motion: Off (Vulkan)";
    case Api::DX12: return on ? "Smooth Motion: On (DX12)" : "Smooth Motion: Off (DX12)";
    case Api::DX11: return on ? "Smooth Motion: On (DX11)" : "Smooth Motion: Off (DX11)";
  }
  return "Smooth Motion: driver control";
}
constexpr size_t kFeatureVtable = 0x1f1f10;
constexpr size_t kEnabled = 0x2e3c0;
using Enabled = bool(*)(void*);
Enabled original_enabled = nullptr;
std::mutex control_mutex;
std::unordered_set<void*> disabled_features;
std::unordered_map<void*, Api> disabled_wrappers;
// 621.47 CPU-waits for the copied output at 0x32cf2 before native Present.
// Controlled Off can retain GPU synchronization without serializing the host:
// DX11/DX12 retain their context/queue ordering; Vulkan also needs an explicit
// render-queue wait. Allocator/source reuse waits remain intact for every API.
constexpr size_t kPresentLoop = 0x32b90;
constexpr size_t kCopyFenceWait = 0x41890;
constexpr size_t kDx11CopyFenceWait = 0x40230;
constexpr size_t kVulkanCopyFenceWait = 0x596c0;
constexpr size_t kVulkanFenceQueueWait = 0x59960;
constexpr size_t kCopyWaitReturn = 0x32cf5;
using PresentLoop = void(*)(void*, bool, void*, void*, unsigned, unsigned, void*, unsigned);
using CopyFenceWait = bool(*)(void*);
PresentLoop original_present_loop = nullptr;
CopyFenceWait original_copy_fence_wait = nullptr;
CopyFenceWait original_dx11_copy_fence_wait = nullptr;
CopyFenceWait original_vulkan_copy_fence_wait = nullptr;
using VulkanFenceQueueWait = bool(*)(void*, void*, bool);
VulkanFenceQueueWait vulkan_fence_queue_wait = nullptr;
const void* copy_wait_return = nullptr;
struct OffPresent {
  bool skip_copy_cpu_wait = false;
  void* vulkan_wrapper = nullptr;
  void* vulkan_source = nullptr;
};
thread_local OffPresent off_present;

template <typename T>
bool Read(const void* at, T& out) {
  SIZE_T read = 0;
  return at && ReadProcessMemory(GetCurrentProcess(), at, &out, sizeof(out), &read) && read == sizeof(out);
}

std::optional<Api> QueuedOffApi(void* pacer, bool async, void* wrapper, unsigned frame, void* queue) {
  if (async || !queue) return std::nullopt;
  Api api;
  {
    const std::lock_guard lock(control_mutex);
    auto found = disabled_wrappers.find(wrapper);
    if (found == disabled_wrappers.end()) return std::nullopt;
    api = found->second;
  }
  uintptr_t begin = 0, end = 0;
  unsigned count = 0;
  void* present_queue = nullptr;
  if (!(Read(pacer, begin) && Read(static_cast<uint8_t*>(pacer)+8, end) &&
         begin && end >= begin && (end-begin)%48 == 0 && frame < (end-begin)/48 &&
          Read(reinterpret_cast<void*>(begin+48*frame), count) && count == 1)) return std::nullopt;
  auto* bytes = static_cast<uint8_t*>(wrapper);
  if (api == Api::DX11) {
    void* context = nullptr;
    if (!Read(bytes+0x1620, context) || !context ||
        !Read(static_cast<uint8_t*>(context)+0xc8, present_queue)) return std::nullopt;
  } else if (!Read(bytes+(api == Api::DX12 ? 0x16e8 : 0x2988), present_queue)) {
    return std::nullopt;
  }
  return present_queue == queue ? std::optional<Api>{api} : std::nullopt;
}
void PresentLoopHook(void* pacer, bool async, void* wrapper, void* source,
                     unsigned frame, unsigned sync, void* queue, unsigned policy) {
  struct Restore {
    OffPresent previous;
    ~Restore() { off_present = previous; }
  } restore{off_present};
  const auto api = QueuedOffApi(pacer, async, wrapper, frame, queue);
  off_present = {api.has_value(), api == Api::VULKAN ? wrapper : nullptr,
                 api == Api::VULKAN ? source : nullptr};
  original_present_loop(pacer, async, wrapper, source, frame, sync, queue, policy);
}
__declspec(noinline) bool CopyFenceWaitHook(void* fence) {
  if (off_present.skip_copy_cpu_wait && _ReturnAddress() == copy_wait_return) return true;
  return original_copy_fence_wait(fence);
}
__declspec(noinline) bool Dx11CopyFenceWaitHook(void* fence) {
  if (off_present.skip_copy_cpu_wait && _ReturnAddress() == copy_wait_return) return true;
  return original_dx11_copy_fence_wait(fence);
}
bool HasVulkanPresentSemaphore(void* wrapper, void* fence) {
  if (!wrapper || fence != static_cast<uint8_t*>(wrapper)+0x28c0) return false;
  uint32_t image = UINT32_MAX; VkSemaphore ready = VK_NULL_HANDLE;
  return Read(static_cast<uint8_t*>(wrapper)+0x28b8, image) && image < 8 &&
         Read(static_cast<uint8_t*>(wrapper)+0x28e0+8*image, ready) && ready;
}
bool QueueVulkanOffCompletion(void* wrapper, void* fence, void* source) {
  if (!vulkan_fence_queue_wait || !source || !HasVulkanPresentSemaphore(wrapper, fence)) return false;
  void* render_queue = nullptr;
  void** table = nullptr; VulkanFenceQueueWait wait = nullptr;
  if (!Read(static_cast<uint8_t*>(wrapper)+0x1fd8, render_queue) || !render_queue ||
      !Read(source, table) || !table || !Read(table+2, wait) || wait != vulkan_fence_queue_wait) return false;
  // The copy/present queue already signals a binary semaphore consumed by native
  // Present. Also order subsequent render-queue source signals after this copy:
  // otherwise source value 3 can overtake value 2 on the other queue and hang
  // image acquisition. Slot 2 queues a native timeline wait; false means current
  // value, whereas true waits for a future signal. Wait on source value 2 (queued
  // after the copy), since the copy timeline alone precedes that source signal.
  // No host wait or bridge is used.
  return wait(source, render_queue, false);
}
__declspec(noinline) bool VulkanCopyFenceWaitHook(void* fence) {
  // 0x56020 signals the native-image binary semaphore alongside its timeline;
  // 0x56f40 already passes that binary semaphore to vkQueuePresentKHR. Preserve
  // both operations, replacing the host wait with native render-queue ordering.
  if (off_present.skip_copy_cpu_wait && _ReturnAddress() == copy_wait_return &&
      QueueVulkanOffCompletion(off_present.vulkan_wrapper, fence, off_present.vulkan_source)) {
    return true;
  }
  return original_vulkan_copy_fence_wait(fence);
}
bool InstallOffHook(uint8_t* base) {
  const std::lock_guard lock(control_mutex);
  if (original_present_loop && original_copy_fence_wait && original_dx11_copy_fence_wait && original_vulkan_copy_fence_wait) return true;
  const std::array<uint8_t, 6> expected{0xff,0x50,0x28,0x45,0x85,0xff};
  std::array<uint8_t, 6> actual{};
  if (!Read(base+kCopyWaitReturn-3, actual) || actual != expected) return false;
  struct Hook { size_t rva; void* detour; void** original; };
  const Hook hooks[]{
    {kCopyFenceWait,reinterpret_cast<void*>(&CopyFenceWaitHook),reinterpret_cast<void**>(&original_copy_fence_wait)},
    {kDx11CopyFenceWait,reinterpret_cast<void*>(&Dx11CopyFenceWaitHook),reinterpret_cast<void**>(&original_dx11_copy_fence_wait)},
    {kVulkanCopyFenceWait,reinterpret_cast<void*>(&VulkanCopyFenceWaitHook),reinterpret_cast<void**>(&original_vulkan_copy_fence_wait)},
    {kPresentLoop,reinterpret_cast<void*>(&PresentLoopHook),reinterpret_cast<void**>(&original_present_loop)}
  };
  MH_STATUS result=MH_OK; size_t created=0;
  for (const auto& hook : hooks) {
    result=MH_CreateHook(base+hook.rva,hook.detour,hook.original);
    if (result!=MH_OK) break;
    ++created;
  }
  if (result==MH_OK) {
    copy_wait_return=base+kCopyWaitReturn;
    vulkan_fence_queue_wait=reinterpret_cast<VulkanFenceQueueWait>(base+kVulkanFenceQueueWait);
    for (const auto& hook : hooks) if ((result=MH_EnableHook(base+hook.rva))!=MH_OK) break;
  }
  if (result!=MH_OK) {
    for (size_t i=0;i<created;++i) { MH_DisableHook(base+hooks[i].rva); MH_RemoveHook(base+hooks[i].rva); *hooks[i].original=nullptr; }
    copy_wait_return=nullptr;
    vulkan_fence_queue_wait=nullptr;
  }
  return result == MH_OK;
}
bool EnabledHook(void* feature) {
  {
    const std::lock_guard lock(control_mutex);
    if (disabled_features.contains(feature)) return false;
  }
  return original_enabled(feature);
}
bool InstallEnableHook(uint8_t* base) {
  const std::lock_guard lock(control_mutex);
  if (original_enabled) return true;
  // Pin the callback owner before publishing a process-lifetime detour.
  HMODULE owner = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&EnabledHook), &owner)) return false;
  if (hooks::EnsureMinHook() != MH_OK) return false;
  void* target = base + kEnabled;
  if (MH_CreateHook(target, reinterpret_cast<void*>(&EnabledHook), reinterpret_cast<void**>(&original_enabled)) != MH_OK) return false;
  if (MH_EnableHook(target) != MH_OK) {
    MH_RemoveHook(target);
    original_enabled = nullptr;
    return false;
  }
  hooks::HoldMinHook();
  return true;
}

bool SupportedFile(const std::filesystem::path& path) {
  constexpr size_t file_size = 7962856;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() != file_size) return false;
  file.seekg(0);
  std::vector<unsigned char> bytes(file_size);
  if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return false;
  std::array<unsigned char, 32> digest{};
  if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()),
                 digest.data(), static_cast<ULONG>(digest.size())) < 0) return false;
  constexpr char hex[] = "0123456789abcdef";
  for (size_t i = 0; i < digest.size(); ++i) {
    if (hex[digest[i] >> 4] != kSha256[i*2] || hex[digest[i] & 15] != kSha256[i*2+1]) return false;
  }
  return true;
}
} // namespace

bool Installed() {
  const std::lock_guard lock(control_mutex);
  return original_enabled != nullptr;
}

bool Runtime::Bind(HMODULE module) {
  wchar_t path[32768]{};
  if (!GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path))) || !SupportedFile(path)) {
    rejected_ = {module, "Smooth Motion: unsupported NvPresent64.dll build"};
    status_ = rejected_.status;
    return false;
  }
  auto base = reinterpret_cast<const uint8_t*>(module);
  void* methods[7]{};
  void* dx11_first = nullptr;
  void* dx12_first = nullptr;
  void* vulkan_first = nullptr;
  if (!Read(base+kFeatureVtable, methods) || methods[6] != base+kEnabled ||
      !Read(base+kDx11WrapperVtable, dx11_first) || dx11_first != base+0x46130 ||
      !Read(base+kDx12WrapperVtable, dx12_first) || dx12_first != base+0x46170 ||
      !Read(base+kVulkanWrapperVtable, vulkan_first) || vulkan_first != base+0x539e0) {
    rejected_ = {module, "Smooth Motion: internal interface validation failed"};
    status_ = rejected_.status;
    return false;
  }
  HMODULE pinned = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(module), &pinned)) {
    status_ = "Smooth Motion: NvPresent64.dll failed to load";
    return false;
  }
  module_ = pinned;
  return true;
}

void* Runtime::MappedWrapper(void* swapchain, Api api) const {
  const auto expected = reinterpret_cast<const uint8_t*>(module_) + WrapperVtable(api);
  {
    // NvPresent owns the wrappers separately from the native swapchains. ReShade
    // can expose the native DXGI object, which has no pointer back to its wrapper.
    // Vulkan uses the same map with a non-dispatchable VkSwapchainKHR key.
    uintptr_t sentinel = 0, node = 0;
    if (Read(reinterpret_cast<const uint8_t*>(module_) + kSwapchainMap, sentinel))
      Read(reinterpret_cast<void*>(sentinel + 8), node);
    const auto key = reinterpret_cast<uintptr_t>(swapchain);
    for (unsigned depth = 0; depth < 64 && node && node != sentinel; ++depth) {
      uint8_t nil = 1;
      uintptr_t stored = 0;
      if (!Read(reinterpret_cast<void*>(node+0x19), nil) || nil ||
           !Read(reinterpret_cast<void*>(node+0x20), stored)) break;
      if (stored == key) {
        void* wrapper = nullptr;
        void* table = nullptr;
        if (Read(reinterpret_cast<void*>(node+0x28), wrapper) && Read(wrapper, table) && table == expected) return wrapper;
        break;
      }
      if (!Read(reinterpret_cast<void*>(node+(key < stored ? 0 : 0x10)), node)) break;
    }
  }
  return nullptr;
}

void* Runtime::FindWrapper(void* swapchain, Api api) const {
  if (!swapchain) return nullptr;
  // A Vulkan handle is not an object and must never enter the COM pointer walk.
  if (api == Api::VULKAN) return MappedWrapper(swapchain, api);
  const auto expected = reinterpret_cast<const uint8_t*>(module_) + WrapperVtable(api);
  // Follow only shallow pointer fields. This also permits a ReShade COM proxy.
  // Every read is checked and only the exact validated driver vtable is callable.
  constexpr size_t max_candidates = 8192;
  std::vector<void*> queue{swapchain};
  std::unordered_set<void*> seen{swapchain};
  size_t begin = 0;
  for (int depth = 0; depth < 5 && begin < queue.size(); ++depth) {
    const size_t end = queue.size();
    for (; begin < end; ++begin) {
      void* object = queue[begin];
      // A proxy may point to the native map key without pointing to the wrapper.
      if (void* wrapper = MappedWrapper(object, api)) return wrapper;
      void* fields[64]{};
      if (!Read(object, fields)) continue;
      if (fields[0] == expected) return object;
      if (depth == 4) continue;
      for (size_t i = 1; i < std::size(fields); ++i) {
        if (seen.size() < max_candidates && reinterpret_cast<uintptr_t>(fields[i]) >= 0x10000 &&
            (reinterpret_cast<uintptr_t>(fields[i]) & 7) == 0 && seen.insert(fields[i]).second)
          queue.push_back(fields[i]);
      }
    }
  }
  return nullptr;
}

bool Runtime::Apply(void* swapchain, Mode mode, Api api) {
  if (mode == Mode::DRIVER) {
    Forget(swapchain);
    status_ = StatusText(mode, api);
    return true;
  }
  if (!module_) {
    const auto module = GetModuleHandleW(L"NvPresent64.dll");
    if (!module) {
      // Without the runtime there is no wrapper to disable: Off is already satisfied.
      if (mode == Mode::OFF) {
        status_ = StatusText(mode, api);
        return true;
      }
      status_ = "Smooth Motion: runtime not loaded; save On and restart the game";
      return false;
    }
    if (module == rejected_.module) {
      status_ = rejected_.status;
      return false;
    }
    if (!Bind(module)) return false;
  }
  auto found = chains_.find(swapchain);
  if (found == chains_.end()) {
    const auto now = std::chrono::steady_clock::now();
    const auto retry = retries_.find(swapchain);
    if (retry != retries_.end() && retry->second.api == api && retry->second.mode == mode && now < retry->second.after)
      return false;
    void* wrapper = FindWrapper(swapchain, api);
    uintptr_t begin = 0, end = 0;
    void* feature = nullptr;
    if (wrapper && Read(static_cast<uint8_t*>(wrapper)+0x68, begin) &&
        Read(static_cast<uint8_t*>(wrapper)+0x70, end) &&
        begin && end >= begin && end-begin <= 8*sizeof(void*) && (end-begin)%sizeof(void*) == 0) {
      for (uintptr_t at = begin; at < end; at += sizeof(void*)) {
        void* candidate = nullptr;
        void* table = nullptr;
        if (Read(reinterpret_cast<void*>(at), candidate) &&
            Read(candidate, table) && table == reinterpret_cast<uint8_t*>(module_)+kFeatureVtable) {
          feature = candidate;
          break;
        }
      }
    }
    if (!feature) {
      retries_.insert_or_assign(swapchain, Retry{api, mode, std::chrono::steady_clock::now() + std::chrono::seconds(1)});
      status_ = api == Api::VULKAN ? "Smooth Motion: Vulkan wrapper missing; recreate the swapchain or restart"
                              : api == Api::DX12 ? "Smooth Motion: DX12 wrapper missing; recreate the swapchain or restart"
                              : "Smooth Motion: DX11 wrapper missing; recreate the swapchain or restart";
      return false;
    }
    retries_.erase(swapchain);
    found = chains_.emplace(swapchain, Chain{wrapper, feature}).first;
  } else {
    void* table = nullptr;
    void* wrapper_table = nullptr;
    const auto expected_wrapper = reinterpret_cast<uint8_t*>(module_) + WrapperVtable(api);
    if (!Read(found->second.wrapper, wrapper_table) || wrapper_table != expected_wrapper ||
        !Read(found->second.feature, table) || table != reinterpret_cast<uint8_t*>(module_)+kFeatureVtable) {
      Forget(swapchain);
      status_ = "Smooth Motion: swapchain changed; waiting for a new wrapper";
      return false;
    }
  }
  if (found->second.applied != mode) {
    if (!InstallEnableHook(reinterpret_cast<uint8_t*>(module_))) {
      status_ = "Smooth Motion: live switch hook unavailable";
      return false;
    }
    if (mode == Mode::OFF && !InstallOffHook(reinterpret_cast<uint8_t*>(module_))) {
      status_ = "Smooth Motion: Off synchronization hook unavailable";
      return false;
    }
    const std::lock_guard lock(control_mutex);
    if (mode == Mode::OFF) {
      disabled_features.insert(found->second.feature);
      disabled_wrappers.insert_or_assign(found->second.wrapper, api);
    } else {
      disabled_features.erase(found->second.feature);
      disabled_wrappers.erase(found->second.wrapper);
    }
    found->second.applied = mode;
  }
  status_ = StatusText(mode, api);
  return true;
}

void Runtime::Forget(void* swapchain) {
  retries_.erase(swapchain);
  if (auto found = chains_.find(swapchain); found != chains_.end()) {
    const std::lock_guard lock(control_mutex);
    disabled_features.erase(found->second.feature);
    disabled_wrappers.erase(found->second.wrapper);
    chains_.erase(found);
  }
}
void* Runtime::Wrapper(void* swapchain) const {
  const auto it = chains_.find(swapchain);
  return it == chains_.end() ? nullptr : it->second.wrapper;
}
} // namespace uplift::smooth_motion
