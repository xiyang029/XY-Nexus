#pragma once

#include <cstdint>

namespace nexus::color {

inline constexpr uint32_t COLOR_PIPELINE_RING_SLOTS = 128u;
inline constexpr uint32_t HUD_COMPOSER_RING_SLOTS = 4u;
inline constexpr uint64_t HUD_COMPOSER_RETIRE_PRESENTS = 16u;

}  // namespace nexus::color
