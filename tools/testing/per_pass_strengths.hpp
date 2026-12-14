#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>
#include <DirectXPackedVector.h>
#include "color/reference.hpp"

namespace nexus::testing {
// Different constants in one recording expose overwritten Vulkan ring slots; alternating
// A/B resources expose collisions between D3D12 resolve descriptor tables.
inline constexpr uint32_t RESOLVE_WIDTH = 17u, RESOLVE_HEIGHT = 13u;
inline constexpr std::array<std::array<float, 2>, 9> PASS_STRENGTHS{{
    {1.f, .1f}, {.3f, 1.f}, {.9f, .3f}, {.1f, .8f}, {.7f, .5f}, {.4f, .6f}, {0.f, 1.f}, {1.f, 0.f}, {0.f, 0.f}}};
inline std::vector<uint16_t> ResolvePixels(bool returned) {
  std::vector<uint16_t> pixels(RESOLVE_WIDTH * RESOLVE_HEIGHT * 4u);
  for (size_t i = 0u; i < pixels.size(); ++i) {
    const float v = i % 4u == 3u ? (returned ? .75f : .25f) : .05f + float((i * (returned ? 13u : 7u)) % 83u) / 100.f;
    pixels[i] = DirectX::PackedVector::XMConvertFloatToHalf(v);
  }
  return pixels;
}
inline void ResolveReference(const std::vector<uint16_t>& given, std::vector<uint16_t>& returned, const std::array<float, 2>& strengths) {
  const auto f = [](uint16_t h) { return DirectX::PackedVector::XMConvertHalfToFloat(h); };
  for (size_t i = 0u; i < given.size(); i += 4u) {
    const auto value = color::ResolveStrengths({f(given[i]), f(given[i + 1u]), f(given[i + 2u])},
                                              {f(returned[i]), f(returned[i + 1u]), f(returned[i + 2u])}, strengths[0], strengths[1]);
    returned[i] = DirectX::PackedVector::XMConvertFloatToHalf(value.r);
    returned[i + 1u] = DirectX::PackedVector::XMConvertFloatToHalf(value.g);
    returned[i + 2u] = DirectX::PackedVector::XMConvertFloatToHalf(value.b);
  }
}
inline void CheckResolved(const uint16_t* actual, const uint16_t* expected, size_t count) {
  for (size_t i = 0u; i < count; ++i) {
    const float a = DirectX::PackedVector::XMConvertHalfToFloat(actual[i]);
    const float b = DirectX::PackedVector::XMConvertHalfToFloat(expected[i]);
    if (!std::isfinite(a) || std::abs(a - b) > .004f || (i % 4u == 3u && actual[i] != expected[i]))
      throw std::runtime_error("per-pass resolve diverged from the upstream CPU reference or changed alpha");
  }
}
}  // namespace nexus::testing
