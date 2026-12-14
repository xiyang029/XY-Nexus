#pragma once

#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "color/reference.hpp"
#include "nr/foveation.hpp"
#include "nr/types.hpp"
#include "testing/upstream_edge_aware.hpp"

namespace nexus::testing {

// An independent double-precision four-neighbour reference. Keep the upstream golden values for
// constant fields and all-guides-rejected fallback; only the deliberately narrowed filter changes.
inline float CompactEdgeExpected(const UpstreamEdgeAwareCase& fixture, const std::vector<float>& source, uint32_t i) {
  if (fixture.constant) return .0154486882f;
  if (fixture.fallback) return kEdgeFallbackExpected[i];
  const double px = (double(i % fixture.width) + .5) * fixture.work_width / fixture.width - .5;
  const double py = (double(i / fixture.width) + .5) * fixture.work_height / fixture.height - .5;
  const double cx = std::clamp(px, 0.0, double(fixture.work_width - 1u));
  const double cy = std::clamp(py, 0.0, double(fixture.work_height - 1u));
  const color::Rgb original{source[4u * i], source[4u * i + 1u], source[4u * i + 2u]};
  const double guide = std::log2(std::max(color::Luminance(color::SrgbDecode(original)), 0.f) + 1.f / 4096.f);
  double sum = 0.0, total = 0.0, bilinear = 0.0;
  // Visit the whole tiny fixture, with the linear basis determining support, rather than mirroring shader tap selection.
  for (uint32_t y = 0u; y < fixture.work_height; ++y) for (uint32_t x = 0u; x < fixture.work_width; ++x) {
    const double spatial = std::max(1.0 - std::abs(cx - x), 0.0) * std::max(1.0 - std::abs(cy - y), 0.0);
    const uint32_t tap = y * fixture.work_width + x;
    const double difference = guide - kEdgeGuides[tap];
    const double weight = spatial * std::exp(-2.0 * difference * difference);
    sum += weight * kEdgeChanges[tap];
    total += weight;
    bilinear += spatial * kEdgeChanges[tap];
  }
  return color::Compose(color::Encoding::SRGB, original, {.stops = float(total >= 1e-4 ? sum / total : bilinear)}, 1.f, {}).r;
}

struct CompactFootprintCase {
  nr::Size full;
  nr::Size uniform;
  nr::Size work;
  nr::foveation::Grid grid;
  uint32_t impulse_x;
  uint32_t impulse_y;
  // A native-height/width axis must never leak an impulse into another row/column.
  bool native_x;
  bool native_y;
  bool single_pixel;
};

inline std::vector<CompactFootprintCase> CompactFootprints() {
  std::vector<CompactFootprintCase> cases{
      {{66u, 50u}, {33u, 50u}, {33u, 50u}, {}, 16u, 25u, false, true, false},
      {{66u, 50u}, {66u, 25u}, {66u, 25u}, {}, 33u, 12u, true, false, false},
      {{66u, 50u}, {33u, 25u}, {33u, 25u}, {}, 16u, 12u, false, false, false},
      {{65u, 49u}, {33u, 49u}, {33u, 49u}, {}, 0u, 0u, false, true, false},
  };
  for (uint32_t layout = 0u; layout < 6u; ++layout) {
    const nr::Size full = layout == 1u ? nr::Size{97u, 65u} : nr::Size{96u, 64u};
    const nr::Size uniform = layout == 2u ? nr::Size{48u, 64u} : full;
    const nr::foveation::Params params
        {.center_width = 40u, .center_height = 28u, .falloff_x = layout == 3u ? 0u : 12u,
         .falloff_y = layout == 3u ? 0u : 8u, .edge_x = layout == 4u ? 1.f : .25f,
         .edge_y = layout == 5u ? 1.f : .5f};
    const auto plan = nr::foveation::MakePlan(nr::foveation::MapToWork(params, full.width, full.height, uniform.width, uniform.height),
                                            uniform.width, uniform.height);
    for (uint32_t spot = 0u; spot < 4u; ++spot) {
      cases.push_back({full, uniform, {plan.width, plan.height}, plan.grid,
          spot == 1u ? 0u : spot == 2u ? plan.width * 3u / 4u : plan.width / 2u,
          spot == 1u ? 0u : spot == 3u ? plan.height * 3u / 4u : plan.height / 2u,
          layout == 4u, layout == 5u, spot == 0u && layout != 2u});
    }
  }
  // A long axis exposes FP32 subpixel drift that small square fixtures can hide.
  const nr::Size full{5121u, 65u};
  const auto plan = nr::foveation::MakePlan({2560u, 28u, 512u, 8u, .25f, .5f}, full.width, full.height);
  cases.push_back({full, full, {plan.width, plan.height}, plan.grid, plan.width / 2u, plan.height / 2u, false, false, true});
  return cases;
}

// Compute the forward map from the known uniform grid and the CPU integral; no shader inverse or
// recovery of the uniform extent is used. The plateau is algebraically affine, including odd parity.
inline double CompactWorkPosition(uint32_t pixel, uint32_t full, uint32_t uniform, uint32_t work, nr::foveation::Axis axis) {
  if (axis.packed == 0u) return (double(pixel) + .5) * work / full - .5;
  const double t = 2.0 * (double(pixel) + .5) / full - 1.0;
  const auto decoded = nr::foveation::Decode(axis.packed);
  if (std::abs(t) <= decoded.a)
    return (double(pixel) + .5) * uniform / full + .5 * (double(work) - uniform) - .5;
  return (.5 + .5 * std::copysign(nr::foveation::G(std::abs(t), decoded), t) / axis.gmax) * work - .5;
}

inline std::vector<float> CompactSource(nr::Size size) {
  std::vector<float> source(size.width * size.height * 4u, .25f);
  for (size_t i = 3u; i < source.size(); i += 4u) source[i] = .375f;
  return source;
}

inline std::vector<uint16_t> CompactImpulse(const CompactFootprintCase& fixture) {
  std::vector<uint16_t> field(fixture.work.width * fixture.work.height * 4u, 0u);
  const float guide = color::ChangeField(color::Encoding::SRGB, {.25f, .25f, .25f}, {.25f, .25f, .25f}, false).guide;
  for (size_t i = 3u; i < field.size(); i += 4u) field[i] = DirectX::PackedVector::XMConvertFloatToHalf(guide);
  field[4u * (fixture.impulse_y * fixture.work.width + fixture.impulse_x)] = DirectX::PackedVector::XMConvertFloatToHalf(1.f);
  return field;
}

inline float CompactImpulseWeight(const CompactFootprintCase& fixture, uint32_t x, uint32_t y) {
  const double px = std::clamp(CompactWorkPosition(x, fixture.full.width, fixture.uniform.width, fixture.work.width, fixture.grid.x),
                               0.0, double(fixture.work.width - 1u));
  const double py = std::clamp(CompactWorkPosition(y, fixture.full.height, fixture.uniform.height, fixture.work.height, fixture.grid.y),
                               0.0, double(fixture.work.height - 1u));
  return float(std::max(1.0 - std::abs(px - fixture.impulse_x), 0.0) * std::max(1.0 - std::abs(py - fixture.impulse_y), 0.0));
}

template <class Read, class Check>
void CheckCompactFootprint(const CompactFootprintCase& fixture, Read read, float tolerance, Check check) {
  uint32_t changed = 0u;
  for (uint32_t y = 0u; y < fixture.full.height; ++y) for (uint32_t x = 0u; x < fixture.full.width; ++x) {
    const size_t i = 4u * (y * fixture.full.width + x);
    const float weight = CompactImpulseWeight(fixture, x, y);
    const float expected = color::Compose(color::Encoding::SRGB, {.25f, .25f, .25f}, {.stops = weight}, 1.f, {}).r;
    for (uint32_t c = 0u; c < 3u; ++c) {
      if (weight == 0.f && read(i + c) != .25f) {
        const auto message = "an NR edit escaped its interpolation footprint at " + std::to_string(x) + "," + std::to_string(y)
            + " full=" + std::to_string(fixture.full.width) + "x" + std::to_string(fixture.full.height)
            + " work=" + std::to_string(fixture.work.width) + "x" + std::to_string(fixture.work.height)
            + " value=" + std::to_string(read(i + c));
        check(false, message.c_str());
      }
      else check(std::abs(read(i + c) - expected) < tolerance, "compact reconstruction disagrees with the CPU integral");
    }
    check(read(i + 3u) == .375f, "compact reconstruction changed alpha");
    if (read(i) != .25f) {
      ++changed;
      if (fixture.native_x) check(x == fixture.impulse_x, "native-width reconstruction spread an edit into another column");
      if (fixture.native_y) check(y == fixture.impulse_y, "native-height reconstruction spread an edit into another row");
    }
  }
  check(changed != 0u, "compact reconstruction lost the impulse");
  if (fixture.single_pixel) check(changed == 1u, "a foveated 1:1 centre pixel affected more than one output pixel");
}

}  // namespace nexus::testing
