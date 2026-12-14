#pragma once

#include <Windows.h>
#include <dxgi1_6.h>
#include <vulkan/vulkan.h>

#include <atomic>
#include <cstdint>
#include <string_view>

namespace sl {
struct FrameToken;
struct ResourceTag;
struct ViewportHandle;
}

namespace nexus::addon::streamline {

// Borrowed pointers to VkForward are valid only while its forwarding scope is alive.
// An unclaimed scope must complete release_tick, which takes the add-on lock, before it may destroy this object.
// Takers dereference only under that same lock and disarm release_tick after their final read.
struct VkForward {
  VkPresentInfoKHR info;
  VkResult failure = VK_SUCCESS;
  bool native_tick = false;
  using ReleaseTick = void (*)(const VkForward*) noexcept;
  std::atomic<ReleaseTick> release_tick{};
  bool TakeNativeTick() noexcept {
    const bool ticked = native_tick;
    release_tick.store(nullptr, std::memory_order_release);  // Last access: the outer scope may now end on another thread.
    return ticked;
  }
  // A forwarded call that produces no accepted inner present must not leave its tick for a later frame.
  void ReleaseNativeTick() noexcept {
    if (const auto release = release_tick.load(std::memory_order_acquire)) release(this);
  }
};

// The callbacks run before forwarding the application's call, outside the hook installation lock.
struct Observer {
  void (*dxgi_created)(IDXGISwapChain* outer, IUnknown* creation_device, void* reshade_chain);
  void (*dxgi_present)(IDXGISwapChain* outer, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters);
  void (*vk_present)(VkQueue queue, const VkPresentInfoKHR* application, VkForward* forwarded);
  void (*dxgi_resize)(IDXGISwapChain*, UINT count, IUnknown* const* queues, void* inner) = nullptr;
  void (*vk_created)(VkDevice, VkSwapchainKHR, const VkSwapchainCreateInfoKHR&, void* inner) = nullptr;
  void (*vk_images)(VkDevice, VkSwapchainKHR, uint32_t, const VkImage*) = nullptr;
  void (*vk_destroyed)(VkDevice, VkSwapchainKHR) = nullptr;
  void (*vk_acquired)(VkDevice, VkSwapchainKHR, uint32_t) = nullptr;
  VkImageUsageFlags (*vk_usage)(VkDevice, const VkSwapchainCreateInfoKHR&) = nullptr;
  void (*dxgi_retry)(IDXGISwapChain*) = nullptr;
  // HUD-less (design §2): Streamline's tags, reported after the call was forwarded unchanged. `viewport` is an sl::ViewportHandle*,
  // `tags` an sl::ResourceTag array; `frame` is the sl::FrameToken's address, never null. v2 interposers only. They must not throw.
  void (*hud_tags)(const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* command_buffer) = nullptr;
  void (*hud_tags_for_frame)(const sl::FrameToken* frame, const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* command_buffer) = nullptr;
  // Before Streamline's slShutdown is forwarded.
  void (*sl_shutdown)() = nullptr;
  bool diagnostic_dxgi = false;
};

bool Start(HMODULE self, const Observer& observer);
// Loader-lock bootstrap patches imports; the first application slInit call installs normal hooks.
bool PrepareEarlyImports(HMODULE self);
// Outside the loader lock: install resolution/initialization hooks without factory probes.
bool StartEarly(HMODULE self);
// Sole owner of the slGetFeatureFunction detour (also used by the multiplier policy).
void EnsureFeatureHooks();
void Poll();
void NoteReshadeSwapchain(void* chain);
bool WatchGameFacing(IDXGISwapChain* chain, bool trace_method = false);
bool InsideOuterPresent();
bool Installed();
bool PresentationStarted();
// The game's Streamline interposer (sl.interposer.dll) is in the process, so frame generation can exist here; false until Poll or the game's first
// resolved Streamline export finds it, and for good in a game without Streamline (the overlay greys Before FG with why).
bool StreamlineLoaded();
enum class FgMode { UNKNOWN, OFF, ON, AUTO };
[[nodiscard]] constexpr FgMode EffectiveMode(FgMode observed, bool panel_fg_off_accepted) {
  return panel_fg_off_accepted ? FgMode::OFF : observed;
}
FgMode Mode();
// The mode's name for the DiagnosticBeforeFG trace.
std::string_view ModeName(FgMode mode);

[[nodiscard]] constexpr bool FrameGenerationActive(FgMode mode, bool detected) {
  return mode != FgMode::OFF && (mode == FgMode::ON || mode == FgMode::AUTO || detected);
}

// Whether the overlay shows the game's frame generation as running: the stage diagram's FG box and the Before FG choice read this one
// fact. `detected`: the device's frame generation detector or a running Before FG pass; `owns_frame`: Before FG's outer Present owns the frame.
// A known Off remains Off while the forced-Off Before FG route owns that Present.
[[nodiscard]] constexpr bool FrameGenerationShown(FgMode mode, bool detected, bool owns_frame) {
  return FrameGenerationActive(mode, detected || owns_frame);
}

}  // namespace nexus::addon::streamline
