#pragma once
#include <array>
#include <cstdint>

namespace nexus::addon {
// Only copies inside the original tag call count. Stop observing before Nexus
// records its own snapshots, but keep the mapping until the observer returns.
struct HudCopyScope {
  inline static thread_local HudCopyScope* current = nullptr;
  HudCopyScope* previous = current;
  struct Pair { uint64_t source, dest; };
  std::array<Pair, 16> pairs{};
  unsigned count = 0;
  bool recording = true;
  bool valid = true;
  explicit HudCopyScope() { current = this; }
  ~HudCopyScope() { current = previous; }
  void Add(uint64_t src, uint64_t dst) {
    if (!recording) return;
    if (count == pairs.size()) valid = false;
    else pairs[count++] = {src, dst};
  }
  uint64_t Find(uint64_t src) const {
    if (recording || !valid) return 0;
    uint64_t dst = 0;
    for (unsigned i = 0; i < count; ++i) {
      if (pairs[i].source != src) continue;
      if (dst && dst != pairs[i].dest) return 0;
      dst = pairs[i].dest;
    }
    for (unsigned i = 0; i < count; ++i)
      if (pairs[i].dest == dst && pairs[i].source != src) return 0;
    return dst;
  }
};
}  // namespace nexus::addon
