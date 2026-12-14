#pragma once

#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "color/reference.hpp"
#include "nr/foveation.hpp"
#include "nr/types.hpp"

namespace nexus::testing {
struct EncodeFootprintCase {
  nr::Size full;
  nr::Size uniform;
  nr::Size work;
  nr::foveation::Grid grid;
};
inline EncodeFootprintCase EncodeGrid(nr::Size full, nr::Size uniform, bool foveated, bool hard = false) {
  if (!foveated) return {full, uniform, uniform, {}};
  const auto params = nr::foveation::FromPercent(55u, 55u, hard ? 0u : 28u, hard ? 0u : 15u, 25u, 50u, full.width, full.height);
  const auto plan = nr::foveation::MakePlan(nr::foveation::MapToWork(params, full.width, full.height, uniform.width, uniform.height),
                                          uniform.width, uniform.height);
  return {full, uniform, {plan.width, plan.height}, plan.grid};
}
inline std::vector<EncodeFootprintCase> EncodeFootprints() {
  return {EncodeGrid({64u, 4097u}, {64u, 4096u}, false), // genuine coverage below the former 0.001-pixel trimming threshold
          EncodeGrid({4097u, 64u}, {4096u, 64u}, false),
          EncodeGrid({96u, 64u}, {48u, 64u}, false), EncodeGrid({96u, 64u}, {96u, 32u}, false),
          EncodeGrid({97u, 65u}, {64u, 48u}, false), EncodeGrid({96u, 64u}, {96u, 64u}, true),
          EncodeGrid({97u, 65u}, {97u, 65u}, true), EncodeGrid({96u, 64u}, {48u, 64u}, true),
          EncodeGrid({96u, 64u}, {96u, 48u}, true), EncodeGrid({96u, 64u}, {96u, 64u}, true, true),
          EncodeGrid({5121u, 65u}, {5121u, 65u}, true), EncodeGrid({65u, 4097u}, {65u, 4097u}, true)};
}

// Invert the CPU density integral by bisection, independently of the shader's Newton iteration.
inline double EncodeBoundary(uint32_t edge, uint32_t full, uint32_t uniform, uint32_t work, nr::foveation::Axis axis) {
  if (axis.packed == 0u) return double(edge) * full / work;
  const double v = 2.0 * edge / work - 1.0;
  const double target = std::abs(v) * axis.gmax;
  const auto p = nr::foveation::Decode(axis.packed);
  if (target <= p.a) return (double(edge) + .5 * (double(uniform) - work)) * full / uniform;
  double low = 0.0, high = 8.0;
  for (unsigned i = 0u; i < 60u; ++i) {
    const double mid = .5 * (low + high);
    if (nr::foveation::G(mid, p) < target) low = mid; else high = mid;
  }
  return std::clamp(.5 * (1.0 + std::copysign(.5 * (low + high), v)) * full, 0.0, double(full));
}
inline std::vector<float> EncodeSource(nr::Size full, nr::Size atlas, nr::Rect region) {
  std::vector<float> source(atlas.width * atlas.height * 4u, .875f);
  constexpr float levels[]{0.f, 1.f, .25f, .75f};
  for (uint32_t y = 0u; y < full.height; ++y) for (uint32_t x = 0u; x < full.width; ++x) {
    const size_t i = 4u * ((y + region.y) * atlas.width + x + region.x);
    for (uint32_t c = 0u; c < 3u; ++c) source[i + c] = levels[(x + y + c) % 4u];
    source[i + 3u] = .375f;
  }
  return source;
}
inline std::vector<std::array<float, 3>> EncodeExpected(const EncodeFootprintCase& fixture) {
  std::vector<double> bx(fixture.work.width + 1u), by(fixture.work.height + 1u);
  for (uint32_t x = 0u; x <= fixture.work.width; ++x)
    bx[x] = EncodeBoundary(x, fixture.full.width, fixture.uniform.width, fixture.work.width, fixture.grid.x);
  for (uint32_t y = 0u; y <= fixture.work.height; ++y)
    by[y] = EncodeBoundary(y, fixture.full.height, fixture.uniform.height, fixture.work.height, fixture.grid.y);
  constexpr std::array<color::Rgb, 4> levels{{{0.f, 1.f, .25f}, {1.f, .25f, .75f}, {.25f, .75f, 0.f}, {.75f, 0.f, 1.f}}};
  std::array<color::Rgb, 4> light;
  for (size_t i = 0u; i < 4u; ++i) light[i] = color::SrgbDecode(levels[i]);
  std::vector<std::array<float, 3>> expected(fixture.work.width * fixture.work.height);
  for (uint32_t y = 0u; y < fixture.work.height; ++y) for (uint32_t x = 0u; x < fixture.work.width; ++x) {
    std::array<double, 3> sum{};
    double total = 0.0;
    for (int sy = int(std::floor(by[y])); sy < std::min(int(std::ceil(by[y + 1u])), int(fixture.full.height)); ++sy)
      for (int sx = int(std::floor(bx[x])); sx < std::min(int(std::ceil(bx[x + 1u])), int(fixture.full.width)); ++sx) {
        const double cover = (std::min(double(sx + 1), bx[x + 1u]) - std::max(double(sx), bx[x]))
                           * (std::min(double(sy + 1), by[y + 1u]) - std::max(double(sy), by[y]));
        const auto rgb = light[(sx + sy) % 4];
        sum[0] += cover * rgb.r; sum[1] += cover * rgb.g; sum[2] += cover * rgb.b; total += cover;
      }
    const auto rgb = color::QuantizeHalf(color::SrgbEncode({float(sum[0] / total), float(sum[1] / total), float(sum[2] / total)}));
    expected[y * fixture.work.width + x] = {rgb.r, rgb.g, rgb.b};
  }
  return expected;
}
template <class Read, class Check>
void CheckEncodeFootprint(const EncodeFootprintCase& fixture, const std::vector<std::array<float, 3>>& expected,
                          nr::Size canvas, Read read, Check check) {
  const auto mirror = [](uint32_t i, uint32_t size) { const uint32_t p = i % (2u * size); return p < size ? p : 2u * size - 1u - p; };
  const auto affine = [](uint32_t pixel, uint32_t work, nr::foveation::Axis axis) {
    if (axis.packed == 0u) return true;
    const auto p = nr::foveation::Decode(axis.packed);
    return std::max(std::abs(2.0 * pixel / work - 1.0), std::abs(2.0 * (pixel + 1u) / work - 1.0)) * axis.gmax <= p.a;
  };
  for (uint32_t y = 0u; y < canvas.height; ++y) for (uint32_t x = 0u; x < canvas.width; ++x) {
    const uint32_t px = mirror(x, fixture.work.width), py = mirror(y, fixture.work.height);
    const bool plateau = affine(px, fixture.work.width, fixture.grid.x) && affine(py, fixture.work.height, fixture.grid.y);
    // The unchanged Newton inverse uses normalized FP32 coordinates. Compare non-affine area
    // averages in linear light: sRGB's steep near-black slope magnifies subpixel inverse error.
    // The allowance includes the FP16 store and scales with the inverse's source-space precision.
    // Full plateaus must remain bit exact, even on the 5K grids; uniform grids keep the tighter
    // encoded-value check, which detects genuine coverage removed by the old fixed sliver.
    const float linear_tolerance = .0012f + float(std::max(fixture.full.width, fixture.full.height)) * 1e-7f;
    const bool exact = plateau && fixture.full == fixture.uniform;
    for (uint32_t c = 0u; c < 3u; ++c) {
      const float value = read(4u * (y * canvas.width + x) + c);
      const float target = expected[py * fixture.work.width + px][c];
      const bool mismatch = plateau ? std::abs(value - target) > .0006f
          : std::abs(color::SrgbDecode({value, value, value}).r - color::SrgbDecode({target, target, target}).r) > linear_tolerance;
      if ((exact && value != target) || mismatch) {
        const auto message = "encode footprint mismatch: " + std::to_string(fixture.full.width) + "x" + std::to_string(fixture.full.height)
            + " work=" + std::to_string(fixture.work.width) + "x" + std::to_string(fixture.work.height)
            + " at " + std::to_string(x) + "," + std::to_string(y) + " value=" + std::to_string(value) + " expected=" + std::to_string(target)
            + " exact=" + std::to_string(exact) + " plateau=" + std::to_string(plateau);
        check(false, message.c_str());
      }
    }
    check(read(4u * (y * canvas.width + x) + 3u) == 1.f, "encode changed model alpha");
  }
}
}  // namespace nexus::testing
