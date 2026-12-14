#pragma once
#include "smooth_motion/runtime.hpp"

namespace nexus::smooth_motion {
// Keep the original per-profile overrides across restarts. Empty means unmanaged.
std::string BackupKey(const std::filesystem::path& executable);
int SyncProfile(const std::filesystem::path& executable, Mode mode, std::string& backup);
}  // namespace nexus::smooth_motion
