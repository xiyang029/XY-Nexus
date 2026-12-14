#pragma once

#include <stdexcept>

namespace nexus::testing {
inline void Check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
}  // namespace nexus::testing
