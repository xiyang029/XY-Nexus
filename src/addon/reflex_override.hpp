#pragma once

// The Reflex override (addon/reflex_override.{hpp,cpp}).
//
// The panel's Reflex mode and output-FPS cap, applied by rewriting the game's
// NvAPI_D3D_SetSleepMode calls in transit (the implementation nvapi_QueryInterface resolves for
// that id, like the FG preset hook reaches NvAPI_DRS_GetSetting's). Native Reflex games and
// Streamline's sl.reflex both funnel into this call, so one hook covers both.
// Unknown versions pass through. Rejected caps fall back to the requested mode with the game's cap,
// then to the game's packet if needed. The game's frame limit is only ever tightened.
// Mode overrides still follow native calls; a cap is only added once Present can replay the device's settings.
// Without observed native settings, no cap is applied. Rejected settings never fall back to software pacing.

#include <cstdint>
#include <functional>

struct IUnknown;

namespace nexus::addon::reflex {

enum class ReflexModeOverride : uint32_t {
  GAME = 0u,  // the game's/driver's own mode
  ON = 1u,
  BOOST = 2u,
  OFF = 3u,
};

struct Choices {
  ReflexModeOverride mode{};
  uint32_t fps{};
  bool operator==(const Choices&) const = default;
};

// The panel's current choice. An unmatched native device waits for its next game call for mode changes.
void SetDesired(ReflexModeOverride mode, uint32_t fps_cap);
[[nodiscard]] Choices Desired() noexcept;

// One attempt from AddonInit, outside the loader lock. The host must stay loaded before enabling the detour.
void EnsureReflexHook(const std::function<bool()>& pin_host);
[[nodiscard]] bool HookInstalled() noexcept;

// Called on the actual D3D11/12 device of the selected swapchain, outside the add-on lock.
void OnPresent(IUnknown* device, Choices choices) noexcept;

// What the driver last accepted for this device. Mode is 0 off, 1 on, 2 boost.
struct LiveState {
  bool known = false;
  uint32_t mode = 0u;
  uint32_t fps_cap = 0u;
  bool rejected = false;
  bool unavailable = false;
};
[[nodiscard]] LiveState ReadLiveState(IUnknown* device) noexcept;

}  // namespace nexus::addon::reflex
