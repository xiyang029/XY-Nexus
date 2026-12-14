#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace nexus::testing {
// Compact edge-aware input fixtures. Only the unchanged bilinear fallback keeps
// fixed values from 82db9512097c50057676f134e1bbc45a002764ca; ordinary guide
// weighting is checked against the independent reference in compact_upsampling.hpp.
// Grayscale inputs isolate the upsampler's luminance edit from chroma reconstruction.
struct UpstreamEdgeAwareCase {
  static constexpr uint32_t width = 9u, work_width = 4u, work_height = 3u;
  uint32_t height;
  bool fallback;
  bool constant;
};
inline constexpr std::array<float, 12> kEdgeChanges{-.5f, .25f, .75f, -.125f, .125f, -.25f, .5f, .875f, -.75f, .375f, 0.f, .625f};
inline constexpr std::array<float, 12> kEdgeGuides{-8.f, -4.f, -2.f, 0.f, -6.f, -4.f, -1.f, -3.f, -9.f, -5.f, -2.f, 1.f};
inline constexpr std::array<UpstreamEdgeAwareCase, 4> kUpstreamEdgeAwareCases{{
  {5u, false, false}, {3u, false, false}, {5u, true, false}, {5u, false, true},
}};
inline constexpr std::array<float, 45> kEdgeFallbackExpected{
      0.0061471956f, 0.2185306235f, 0.7403663034f, 0.0127930001f, 0.2975888543f, 0.9367835622f, 0.0143202659f, 0.2518494831f, 0.7214430059f,
      0.2286469864f, 0.7047968254f, 0.0094059731f, 0.2574647284f, 0.8356648236f, 0.0170155594f, 0.2980148457f, 0.8324540151f, 0.0127623246f,
      0.7796060779f, 0.0105823905f, 0.2409165620f, 0.7029693928f, 0.0111905656f, 0.2933568836f, 0.9151362333f, 0.0199479654f, 0.3380472946f,
      0.0068147960f, 0.2235435356f, 0.7317944761f, 0.0112320551f, 0.2647234986f, 0.7968631334f, 0.0142531039f, 0.3119195244f, 0.9375797688f,
      0.1902646478f, 0.6292292809f, 0.0094423010f, 0.2829960253f, 0.7948145310f, 0.0101913337f, 0.2722809148f, 0.8807270615f, 0.0171324022f,
  };
inline std::vector<float> EdgeAwareSource(const UpstreamEdgeAwareCase& fixture) {
  std::vector<float> pixels(fixture.width * fixture.height * 4u);
  constexpr float levels[]{.01f, .25f, .75f};
  for (uint32_t y = 0; y < fixture.height; ++y) for (uint32_t x = 0; x < fixture.width; ++x) {
    const auto i = (y * fixture.width + x) * 4u;
    pixels[i] = pixels[i + 1] = pixels[i + 2] = fixture.constant ? .01f : levels[(x + y) % 3u];
    pixels[i + 3] = .375f;
  }
  return pixels;
}
}  // namespace nexus::testing
