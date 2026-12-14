#pragma once

#include "nr/log.hpp"

namespace nexus::addon {

// reshade::log::level values (v6.8.0, reshade.hpp): error = 1, warning = 2, info = 3, debug = 4.
[[nodiscard]] constexpr int ToReshadeLogLevel(nr::LogLevel level) {
  return static_cast<int>(level) + 1;
}

// Routes nr::Log into ReShade's log up to `max_level`. Each line reads "[Nexus] ..." (not the
// add-on's NAME, "XY Nexus", which ReShade would put there). Call only after reshade::register_addon succeeded.
void InstallLogBridge(nr::LogLevel max_level);
// Restores nr's default OutputDebugString sink. Call before reshade::unregister_addon.
void RemoveLogBridge();

}  // namespace nexus::addon
