#pragma once

namespace nexus::text {

// The card's reason when the file Nexus would load is already mapped outside the game's folder (Snippet::Load refuses it): another host of the
// same file, or Nexus's own module left mapped after ReShade reloaded the add-on. The mapped path follows in parentheses.
inline constexpr char RUNTIME_MAPPED_ELSEWHERE_LINE[] =
    "nvngx_dlssnr.dll is already mapped in this game by another component, or stayed mapped after Nexus unloaded it";

// The NR producer text while the game's own NR evaluates (ForeignNr = Yield).
inline constexpr char FOREIGN_NR_EVALUATING_LINE[] = "another tool is running NR through NVIDIA NGX in this game";

inline constexpr char NVIDIA_GPU_REQUIRED_LINE[] = "Nexus needs an NVIDIA GPU; this game renders on another adapter";

inline constexpr char GAME_QUEUE_NOT_WAITING_LINE[] = "not yet at its wait after {} ms";
inline constexpr char BRIDGE_STALLED_LINE[] = "the cross-API fences made no progress for {} s while NR's work was outstanding";

inline constexpr char DESCRIPTORS_BUSY_LINE[] =
    "NR after DLSS: descriptors busy for over {} s in a row; the descriptor ring may be too small for this thread's submission timing";
inline constexpr char VK_RING_DRAIN_TIMEOUT_LINE[] =
    "Vulkan: Nexus's command buffers did not finish within {} s of leaving Present; NR stays off on this device until the game exits";
inline constexpr char VK_PRESENT_DEVICE_LOST_LINE[] =
    "Vulkan: the game's device was lost within {} s of native NR at Present: native NR is off from now on (VulkanNativeNr = 0)";
inline constexpr char VK_STALE_TOKEN_LINE[] = "Vulkan: a recording has no completion proof after {} s; resources remain protected";

}  // namespace nexus::text
