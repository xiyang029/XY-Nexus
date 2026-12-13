#pragma once

#include <stdexcept>

namespace uplift::testing {
inline void Check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
}  // namespace uplift::testing
