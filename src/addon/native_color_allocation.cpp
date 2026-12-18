#include "addon/native_color_allocation.hpp"

#include <MinHook.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>
#include <tuple>
#include <unordered_map>

#include "ngx_hooks/minhook_once.hpp"
#include "sources/native_color_allocation.hpp"

namespace nexus::addon {
namespace {
using Microsoft::WRL::ComPtr;
using sources::native_color::Allocation;
using sources::native_color::ALLOCATION_ID;
constexpr GUID HEAP_ID = {0xa9c65f93,0xdb26,0x45f6,{0x8a,0x41,0x54,0x70,0x10,0x64,0xbe,0xef}};
std::atomic<uint64_t> next_id{1u};
std::mutex heap_mutex, install_mutex;

void Clear(ID3D12Resource* resource) { resource->SetPrivateData(ALLOCATION_ID, 0u, nullptr); }
bool PrivateHeap(D3D12_HEAP_FLAGS flags) {
  return (flags & (D3D12_HEAP_FLAG_SHARED | D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER)) == 0u;
}

template<bool Placed, bool Castable, class Device, class... Args>
void Observe(Device* device, Args... args) {
  const auto arguments = std::forward_as_tuple(args...);
  void** output = std::get<sizeof...(Args) - 1u>(arguments);
  if (!output || !*output) return;  // validation-only call
  ComPtr<ID3D12Resource> resource;
  if (FAILED(static_cast<IUnknown*>(*output)->QueryInterface(IID_PPV_ARGS(&resource)))) return;
  Clear(resource.Get());  // a newer/shared creation must not inherit a nested older API's tag
  // CreatePlacedResource2's castable formats can change the allocation size.
  // Keep its snapshot without inferring a range from the older API.
  if constexpr (!(Placed && Castable)) {
    Allocation allocation{};
    if constexpr (Placed) {
      ID3D12Heap* heap = std::get<0u>(arguments);
      if (!heap) return;
      const auto heap_desc = heap->GetDesc();
      if (!PrivateHeap(heap_desc.Flags)) return;
      const auto desc = resource->GetDesc();
      const auto info = device->GetResourceAllocationInfo(0u, 1u, &desc);
      if (!info.SizeInBytes || info.SizeInBytes == UINT64_MAX) return;
      allocation.offset = std::get<1u>(arguments);
      allocation.bytes = info.SizeInBytes;
      if (allocation.offset > heap_desc.SizeInBytes || allocation.bytes > heap_desc.SizeInBytes - allocation.offset) return;
      const std::lock_guard lock(heap_mutex);
      UINT size = sizeof(allocation.heap);
      if (FAILED(heap->GetPrivateData(HEAP_ID, &size, &allocation.heap)) || size != sizeof(allocation.heap) || !allocation.heap) {
        allocation.heap = next_id.fetch_add(1u, std::memory_order_relaxed);
        if (FAILED(heap->SetPrivateData(HEAP_ID, sizeof(allocation.heap), &allocation.heap))) return;
      }
    } else {
      if (!PrivateHeap(std::get<1u>(arguments))) return;
      if constexpr (sizeof...(Args) >= 8u) { if (std::get<5u>(arguments)) return; } // protected session
      allocation.heap = next_id.fetch_add(1u, std::memory_order_relaxed);
      allocation.committed = true;
    }
    resource->SetPrivateData(ALLOCATION_ID, sizeof(allocation), &allocation);
  }
}

// ABI slots from ID3D12Device{,4,8,10}. Each signature has its own trampoline map:
// multiple real devices and ReShade/proxy implementations may coexist.
template<class Method, UINT Slot, bool Placed, bool Castable = false> struct CreationHook;
template<UINT Slot, bool Placed, bool Castable, class Device, class... Args>
struct CreationHook<HRESULT (STDMETHODCALLTYPE Device::*)(Args...), Slot, Placed, Castable> {
  using Fn = HRESULT (STDMETHODCALLTYPE*)(Device*, Args...);
  static inline std::mutex mutex;
  static inline std::unordered_map<void*, Fn> originals;
  static HRESULT STDMETHODCALLTYPE Detour(Device* device, Args... args) {
    Fn original;
    {
      const std::lock_guard lock(mutex);
      const auto found = originals.find((*reinterpret_cast<void***>(device))[Slot]);
      if (found == originals.end()) return E_UNEXPECTED;
      original = found->second;
    }
    const HRESULT result = original(device, args...);
    if (SUCCEEDED(result)) try { Observe<Placed, Castable>(device, args...); } catch (...) {}
    return result;
  }
  static bool Install(Device* device) {
    void* target = (*reinterpret_cast<void***>(device))[Slot];
    const std::lock_guard lock(mutex);
    if (originals.contains(target)) return true;
    void* original = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&Detour), &original) != MH_OK) return false;
    originals.emplace(target, reinterpret_cast<Fn>(original));
    if (MH_EnableHook(target) == MH_OK) return true;
    originals.erase(target);
    MH_RemoveHook(target);
    return false;
  }
};
}

void ObserveNativeColorAllocations(ID3D12Device* device) {
  if (!device) return;
  const std::lock_guard lock(install_mutex);
  // Installed detours must outlive the game's devices, including addon unregister.
  HMODULE pinned = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
      reinterpret_cast<LPCWSTR>(&ObserveNativeColorAllocations), &pinned) || hooks::EnsureMinHook() != MH_OK) return;
  bool installed = false;
  installed |= CreationHook<decltype(&ID3D12Device::CreateCommittedResource), 27u, false>::Install(device);
  installed |= CreationHook<decltype(&ID3D12Device::CreatePlacedResource), 29u, true>::Install(device);
  ComPtr<ID3D12Device4> device4;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device4)))) {
    installed |= CreationHook<decltype(&ID3D12Device4::CreateCommittedResource1), 53u, false>::Install(device4.Get());
  }
  ComPtr<ID3D12Device8> device8;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device8)))) {
    installed |= CreationHook<decltype(&ID3D12Device8::CreateCommittedResource2), 69u, false>::Install(device8.Get());
    installed |= CreationHook<decltype(&ID3D12Device8::CreatePlacedResource1), 70u, true>::Install(device8.Get());
  }
  ComPtr<ID3D12Device10> device10;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device10)))) {
    installed |= CreationHook<decltype(&ID3D12Device10::CreateCommittedResource3), 76u, false>::Install(device10.Get());
    installed |= CreationHook<decltype(&ID3D12Device10::CreatePlacedResource2), 77u, true, true>::Install(device10.Get());
  }
  static bool held = false;
  if (installed && !held) { hooks::HoldMinHook(); held = true; }
}
}  // namespace nexus::addon
