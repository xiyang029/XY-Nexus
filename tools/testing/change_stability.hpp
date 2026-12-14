#pragma once

#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>
#include "nr/types.hpp"
#include "look/look_math.hpp"

namespace nexus::testing {
struct ChangeStabilityCase {
  std::string name;
  nr::Size image{17u, 13u};
  nr::Size motion_size = image;
  nr::Rect motion_rect{0u, 0u, image.width, image.height};
  std::vector<uint16_t> change, previous, motion;
  bool vectors = false, reset = false, flat = false;
  float rate = .25f;
  struct Sample { uint32_t x, y; float expected; };
  std::vector<Sample> samples;
};
inline uint16_t StabilityHalf(float value) { return DirectX::PackedVector::XMConvertFloatToHalf(value); }
inline ChangeStabilityCase StabilityCase(std::string name, float current = .012f, float previous = 0.f) {
  ChangeStabilityCase c{.name = std::move(name)};
  c.change.resize(c.image.Pixels() * 4u); c.previous.resize(c.change.size()); c.motion.resize(c.image.Pixels() * 2u);
  for (size_t i = 0u; i < c.change.size(); i += 4u) { c.change[i] = StabilityHalf(current); c.previous[i] = StabilityHalf(previous); }
  return c;
}
inline void StabilityPixel(std::vector<uint16_t>& data, nr::Size size, uint32_t x, uint32_t y, float value, float guide = 0.f) {
  const size_t i = 4u * (size_t(y) * size.width + x);
  data[i] = StabilityHalf(value); data[i + 3u] = StabilityHalf(guide);
}
inline void StabilityMotion(ChangeStabilityCase& c, float x, float y = 0.f) {
  c.vectors = true; c.motion.resize(c.motion_size.Pixels() * 2u);
  for (size_t i = 0u; i < c.motion.size(); i += 2u) { c.motion[i] = StabilityHalf(x); c.motion[i + 1u] = StabilityHalf(y); }
}
inline std::vector<ChangeStabilityCase> ChangeStabilityCases() {
  constexpr uint32_t x = 7u, y = 6u;
  const float nan = std::numeric_limits<float>::quiet_NaN();
  std::vector<ChangeStabilityCase> cases;
  auto c = StabilityCase("static small flicker keeps temporal averaging"); c.samples = {{x, y, .003f}}; cases.push_back(c);
  c = StabilityCase("reset ignores poisoned history", .012f, nan); c.reset = true; c.samples = {{x, y, .012f}}; cases.push_back(c);
  c = StabilityCase("rate one bypasses poisoned history", .012f, nan); c.rate = 1.f; c.samples = {{x, y, .012f}}; cases.push_back(c);
  c = StabilityCase("unchanged history is exact", .012f, .012f); c.samples = {{x, y, .012f}}; cases.push_back(c);
  c = StabilityCase("guide disocclusion rejects history");
  for (size_t i = 3u; i < c.previous.size(); i += 4u) c.previous[i] = StabilityHalf(2.f);
  c.samples = {{x, y, .012f}}; cases.push_back(c);
  c = StabilityCase("subpixel jitter retains unresampled averaging"); StabilityMotion(c, .125f);
  c.samples = {{x, y, .003f}}; cases.push_back(c);
  for (const auto invalid : {nan, std::numeric_limits<float>::infinity()}) {
    c = StabilityCase(std::isnan(invalid) ? "NaN motion rejects stale history" : "infinite motion rejects stale history");
    StabilityMotion(c, invalid); c.samples = {{x, y, .012f}}; cases.push_back(c);
  }
  c = StabilityCase("offscreen motion rejects history"); StabilityMotion(c, 128.f);
  c.samples = {{x, y, .012f}}; cases.push_back(c);
  c = StabilityCase("integer reprojection ignores zero-weight NaN neighbour"); StabilityMotion(c, 1.f);
  for (size_t i = 3u; i < c.previous.size(); i += 4u) c.previous[i] = StabilityHalf(2.f);
  StabilityPixel(c.previous, c.image, x + 1u, y, .006f);
  StabilityPixel(c.previous, c.image, x + 2u, y, nan);
  c.samples = {{x, y, .0075f}}; cases.push_back(c);
  c = StabilityCase("partial footprint excludes invalid history and retains support"); StabilityMotion(c, .5f);
  StabilityPixel(c.previous, c.image, x, y, nan); StabilityPixel(c.previous, c.image, x + 1u, y, .006f);
  c.samples = {{x, y, .00975f}}; cases.push_back(c);
  c = StabilityCase("invalid stationary history rejects safely", .012f, nan);
  c.samples = {{x, y, .012f}}; cases.push_back(c);
  c = StabilityCase("flat denoise is consistent on reset"); c.reset = true; c.flat = true;
  StabilityPixel(c.change, c.image, x, y, .015f); c.samples = {{x, y, .01425f}}; cases.push_back(c);
  c.name = "flat denoise remains active at rate one"; c.reset = false; c.rate = 1.f; cases.push_back(c);
  c = StabilityCase("motion atlas and differing rect scale map to an integer step");
  c.motion_size = {36u, 28u}; c.motion_rect = {1u, 1u, 34u, 26u}; StabilityMotion(c, 2.f);
  for (size_t i = 3u; i < c.previous.size(); i += 4u) c.previous[i] = StabilityHalf(2.f);
  StabilityPixel(c.previous, c.image, x + 1u, y, .006f);
  c.samples = {{x, y, .0075f}}; cases.push_back(c);
  c = StabilityCase("worse vector change does not displace a matching static history", .012f, .012f);
  StabilityMotion(c, 1.f); StabilityPixel(c.previous, c.image, x + 1u, y, .04f);
  c.samples = {{x, y, .012f}}; cases.push_back(c);
  c = StabilityCase("worse vector guide cannot win on change match alone", .04f);
  StabilityMotion(c, 1.f); StabilityPixel(c.previous, c.image, x + 1u, y, .04f, .125f);
  c.samples = {{x, y, .02034f}}; cases.push_back(c);
  c = StabilityCase("large genuine edit rejects stationary history", .2f);
  c.samples = {{x, y, .2f}}; cases.push_back(c);
  c = StabilityCase("dark history is clipped to the existing neighbourhood margin", 0.f, .5f);
  for (size_t i = 3u; i < c.change.size(); i += 4u) c.change[i] = c.previous[i] = StabilityHalf(-12.f);
  const float dark_t = (.0625f * (.693147f / 3.f) * .5f - .0067f) / (.020f - .0067f);
  const float dark_history_weight = .75f * (1.f - dark_t * dark_t * (3.f - 2.f * dark_t));
  c.samples = {{x, y, .125f * dark_history_weight}}; cases.push_back(c);
  c = StabilityCase("clipping preserves matching adjacent detail in darks", 0.f, .5f);
  for (size_t i = 3u; i < c.change.size(); i += 4u) c.change[i] = c.previous[i] = StabilityHalf(-12.f);
  StabilityPixel(c.change, c.image, x + 1u, y, .5f, -12.f);
  c.samples = {{x, y, .5f * dark_history_weight}}; cases.push_back(c);
  return cases;
}

// Feed the actual GPU output back as history: one-frame tests cannot detect temporal trails or flicker.
template<class Run, class Check>
void CheckChangeStabilitySequences(Run run, Check check) {
  using DirectX::PackedVector::XMConvertHalfToFloat;
  for (const float fps : {30.f, 60.f, 144.f}) {
    auto c = StabilityCase("alternating static flicker", .006f);
    c.rate = look::StabilizeRate(1.f / fps, look::CHANGE_STABILIZE_MS);
    double square_sum = 0.;
    for (uint32_t frame = 0u; frame < 80u; ++frame) {
      const float input = frame % 2u ? -.006f : .006f;
      for (size_t i = 0u; i < c.change.size(); i += 4u) c.change[i] = StabilityHalf(input);
      c.previous = run(c);
      if (frame >= 40u) { const double value = XMConvertHalfToFloat(c.previous[0u]); square_sum += value * value; }
    }
    const double rms = std::sqrt(square_sum / 40.);
    const double rate = 1. - std::exp(-1. / (fps * .060));
    const double expected = .006 * rate / (2. - rate);
    check(std::abs(rms - expected) < .000025, "static flicker no longer follows the fixed 60 ms time constant");
  }
  auto c = StabilityCase("moving low-contrast line over successive frames", 0.f);
  StabilityMotion(c, 1.f);
  for (uint32_t frame = 0u; frame < 20u; ++frame) {
    const uint32_t line = 12u - frame % 10u; c.reset = frame % 10u == 0u;
    std::fill(c.change.begin(), c.change.end(), 0u);
    for (uint32_t row = 0u; row < c.image.height; ++row) StabilityPixel(c.change, c.image, line, row, .04f);
    c.previous = run(c);
    for (uint32_t x = 1u; x + 1u < c.image.width; ++x) {
      const float actual = XMConvertHalfToFloat(c.previous[4u * (6u * c.image.width + x)]);
      check(std::abs(actual - (x == line ? .04f : 0.f)) < .00004f, "moving line left a multi-frame trail or lost contrast");
    }
  }
}
template<class Run, class Check>
void CheckChangeStabilityGpu(Run run, Check check) {
  using DirectX::PackedVector::XMConvertHalfToFloat;
  for (const auto& c : ChangeStabilityCases()) {
    const auto pixels = run(c);
    for (const auto& sample : c.samples) {
      const float actual = XMConvertHalfToFloat(pixels[4u * (sample.y * c.image.width + sample.x)]);
      const auto message = c.name + ": expected " + std::to_string(sample.expected) + " got " + std::to_string(actual);
      const float expected = XMConvertHalfToFloat(StabilityHalf(sample.expected));
      check(std::isfinite(actual) && std::abs(actual - expected) < .00004f, message.c_str());
    }
    bool finite = true, guide = true;
    for (size_t i = 0u; i < pixels.size(); i += 4u) {
      for (size_t channel = 0u; channel < 3u; ++channel) finite &= std::isfinite(XMConvertHalfToFloat(pixels[i + channel]));
      guide &= XMConvertHalfToFloat(pixels[i + 3u]) == XMConvertHalfToFloat(c.change[i + 3u]);
    }
    check(finite, (c.name + ": nonfinite history escaped").c_str());
    check(guide, (c.name + ": current guide was not preserved").c_str());
  }
  CheckChangeStabilitySequences(run, check);
}
}  // namespace nexus::testing
