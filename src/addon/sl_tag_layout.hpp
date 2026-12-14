#pragma once

#include <sl_core_types.h>

namespace nexus::addon {

// Some games leave the Resource header empty. In that case only native/state are used.
[[nodiscard]] inline bool HasHudResourceDescription(const sl::Resource& resource) {
  return resource.structType == sl::Resource::s_structType;
}

}  // namespace nexus::addon
