#pragma once

namespace nexus::text {

// Must match the shipped fx/Nexus.fx filename.
inline constexpr char NEXUS_FX_EFFECT[] = "Nexus.fx";
// Must match the motion texture declared by fx/Nexus.fx.
inline constexpr char NEXUS_MOTION_TEXTURE[] = "NEXUS_MV";
// Matches the mask name declared by fx/NexusMask.fx; custom effects may declare it too.
inline constexpr char NEXUS_MASK_TEXTURE[] = "NEXUS_MASK";

}  // namespace nexus::text
