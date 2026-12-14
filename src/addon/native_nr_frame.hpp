#pragma once

#include <algorithm>
#include <array>
#include <utility>

namespace nexus::addon {

// Scoped to one Present interval. Failed or disabled native calls alone never claim the image.
struct NativeNrFrame {
  bool native_applied = false;
  // Successful original calls can block After/Replace only for their own output.
  // No resource ownership is retained; these are identity hints for one Present interval.
  std::array<const void*, 8> game_outputs{};
  bool ordinary_dlss_applied = false;
  bool native_site = false;

  void MarkGameOutput(const void* output) {
    if (output == nullptr || GameOwns(output)) return;
    const auto free = std::ranges::find(game_outputs, nullptr);
    if (free != game_outputs.end()) *free = output;
  }
  [[nodiscard]] bool GameOwns(const void* output = nullptr) const {
    if (output == nullptr) return game_outputs.front() != nullptr;
    return std::ranges::find(game_outputs, output) != game_outputs.end();
  }
  [[nodiscard]] bool NativeOwns() const { return native_applied || GameOwns(); }
  [[nodiscard]] bool CanApplyNative(const void* output) const {
    // One Nexus temporal chain per primary frame, irrespective of the number of native evaluations.
    return !native_applied && !GameOwns(output) && !ordinary_dlss_applied;
  }
  [[nodiscard]] bool ReservesGameListRoute() const {
    return NativeOwns() || native_site;
  }
  [[nodiscard]] NativeNrFrame Close() { return std::exchange(*this, {}); }
};

}  // namespace nexus::addon
