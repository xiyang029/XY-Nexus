#pragma once

#include <cstdint>

namespace uplift::testing {
// Ignore the first sample after each transition. It can contain both modes.
inline bool SmoothMotionSample(double seconds, unsigned stage, uint64_t presents, unsigned outputs, bool doubled) {
  if (!presents || seconds - stage * 5.0 <= 1.5) return false;
  const double ratio = static_cast<double>(outputs) / presents;
  return doubled ? ratio >= 1.7 && ratio <= 2.3 : ratio >= 0.8 && ratio <= 1.2;
}
}  // namespace uplift::testing
