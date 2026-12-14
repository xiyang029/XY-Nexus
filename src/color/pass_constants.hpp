#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

#include "nr/types.hpp"
#include "shader_values.h"

namespace nexus::color {

inline constexpr uint32_t PASS_CONSTANTS = 24u;
inline uint32_t Bits(float value) { return std::bit_cast<uint32_t>(value); }

// shaders/encode_cs.hlsl's constants; `change_mode` selects its change-field pass, `second_output` its u1 write.
template <class Pass>
std::array<uint32_t, PASS_CONSTANTS> EncodeConstants(const Pass& pass, uint32_t change_mode, bool second_output, bool has_exposure) {
  const bool whole = (pass.region.width == 0u || pass.region.height == 0u);
  const bool unpadded = pass.canvas.Empty();
  // MakePlan stores realized work/uniform ratios. Recover the integer extents once, then use
  // the existing four spare root/push constants for the encoder's affine source map.
  const uint32_t uniform_width = pass.foveation.x.packed != 0u
      ? static_cast<uint32_t>(std::lround(double(pass.width) / pass.foveation.x.gmax)) : pass.width;
  const uint32_t uniform_height = pass.foveation.y.packed != 0u
      ? static_cast<uint32_t>(std::lround(double(pass.height) / pass.foveation.y.gmax)) : pass.height;
  return {
      static_cast<uint32_t>(pass.encoding), pass.width, pass.height, Bits(pass.input_scale),
      (second_output ? 1u : 0u), (has_exposure ? 1u : 0u), Bits(pass.exposure_factor),
      (whole ? 0u : pass.region.x), (whole ? 0u : pass.region.y), (whole ? pass.width : pass.region.width),
      (whole ? pass.height : pass.region.height), (unpadded ? pass.width : pass.canvas.width),
      (unpadded ? pass.height : pass.canvas.height), change_mode, pass.options, 0u,
      pass.foveation.x.packed, pass.foveation.y.packed, Bits(pass.foveation.x.gmax), Bits(pass.foveation.y.gmax),
      Bits(float(whole ? pass.width : pass.region.width) / float(uniform_width)),
      Bits(float(whole ? pass.height : pass.region.height) / float(uniform_height)),
      Bits(.5f * (float(uniform_width) - float(pass.width))), Bits(.5f * (float(uniform_height) - float(pass.height))),
  };
}

// All callers use compact histories. Keep the shader ABI bit to preserve the measured GPU program.
template <class Pass>
std::array<uint32_t, PASS_CONSTANTS> StabilizeConstants(uint32_t mode, const Pass& pass, nr::Rect rect, bool vectors) {
  const uint32_t flags = (pass.reset ? NEXUS_STABILIZE_FLAG_RESET : 0u) | (pass.motion_mode ? NEXUS_STABILIZE_FLAG_MOTION : 0u)
                         | (vectors ? NEXUS_STABILIZE_FLAG_VECTORS : 0u) | NEXUS_STABILIZE_FLAG_PACKED_HISTORY;
  return {
      pass.atlas.image.width, pass.atlas.image.height, pass.atlas.levels, mode, pass.bands.stable_level, flags,
      Bits(pass.rate), Bits(pass.bands.low_level), Bits(pass.motion.scale_x), Bits(pass.motion.scale_y), rect.x,
      rect.y, (vectors ? rect.width : 1u), (vectors ? rect.height : 1u), 0u, 0u,
  };
}

template <class Pass>
std::array<uint32_t, 20> ShapeConstants(const Pass& pass, bool history, bool detail) {
  const auto& shape = pass.settings;
  const uint32_t flags = (pass.sdr ? NEXUS_SHAPE_FLAG_SDR : 0u) | (history ? NEXUS_SHAPE_FLAG_STABILIZED : 0u)
                        | (detail ? NEXUS_SHAPE_FLAG_DETAIL : 0u) | NEXUS_SHAPE_FLAG_PACKED_HISTORY;
  return {pass.atlas.image.width, pass.atlas.image.height, pass.atlas.levels, flags,
      Bits(pass.bands.low_level), pass.bands.peak_level, Bits(shape.tone), Bits(shape.detail),
      Bits(shape.halo), Bits(shape.brighten), Bits(shape.darken), Bits(shape.color), Bits(shape.hue),
      Bits(shape.shadows), Bits(shape.midtones), Bits(shape.highlights), Bits(shape.edit_strength),
      Bits(shape.max_brighten), Bits(shape.max_darken), Bits(shape.max_color)};
}

// change_stabilize_cs.hlsl's constants: no modes, so no atlas.
template <class Pass>
std::array<uint32_t, PASS_CONSTANTS> ChangeStabilizeConstants(const Pass& pass, nr::Rect rect, bool vectors) {
  const uint32_t flags = (pass.reset ? NEXUS_CHANGE_STABILIZE_FLAG_RESET : 0u) | (vectors ? NEXUS_CHANGE_STABILIZE_FLAG_VECTORS : 0u)
                         | (pass.flat_denoise ? NEXUS_CHANGE_STABILIZE_FLAG_FLAT_DENOISE : 0u);
  return {
      pass.image.width, pass.image.height, Bits(pass.rate), flags, rect.x, rect.y,
      (vectors ? rect.width : 1u), (vectors ? rect.height : 1u), Bits(pass.motion.scale_x), Bits(pass.motion.scale_y),
  };
}

}  // namespace nexus::color
