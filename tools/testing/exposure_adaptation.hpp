#pragma once

#include <cmath>
#include <stdexcept>
#include <string>

namespace nexus::testing {

// Run the same exposure-history transitions against each real GPU backend.
template<class Frame>
void CheckExposureAdaptation(const Frame& frame, const char* api) {
  const auto check = [api](bool passed, const char* reason) {
    if (!passed) throw std::runtime_error(std::string(api) + ": " + reason);
  };
  const auto reset = frame(1.f, .5f, true, 0.f, true);
  const auto jump = frame(16.f, .5f, false, 0.f, true);
  const auto follow = frame(16.f, .5f, false, 0.f, true);
  const auto direct = frame(16.f, 1.f, false, 0.f, true);
  const auto return_to_blend = frame(16.f, .5f, false, 0.f, true);
  check(std::abs(reset.first - .5f * reset.second) < .03f, "initial applied EV did not match the 50% target blend");
  check(jump.first > reset.first && jump.first - reset.first <= .201f && std::abs(jump.second - reset.second) < .03f,
        "blended exposure bypassed the EV rate limit or polluted meter EV");
  check(follow.first > jump.first && follow.first - jump.first <= .201f, "blended exposure exceeded the per-frame EV rate limit");
  check(std::abs(direct.first - 4.f) < .03f, "direct-game probe did not mirror actual game exposure");
  check(return_to_blend.first < direct.first && direct.first - return_to_blend.first <= .201f, "fallback into blend did not rate-limit from applied history");
  const auto base = frame(1.f, .5f, true, 0.f, true);
  const auto drift = frame(1.f, .5f, false, 1.f, true);
  check(drift.first < base.first && base.first - drift.first <= .201f && base.second - drift.second <= .201f,
        "ordinary scene drift bypassed exposure adaptation");
  const auto cut = frame(1.f, .5f, false, 4.f, true);
  const auto snapped = frame(1.f, .5f, true, 4.f, true);
  check(std::abs(cut.first - snapped.first) < .001f && std::abs(cut.second - snapped.second) < .001f
        && drift.second - cut.second > 1.5f, "bright scene cut did not immediately snap both exposure histories");
  const auto dark_cut = frame(1.f, .5f, false, -2.f, true);
  const auto dark_snap = frame(1.f, .5f, true, -2.f, true);
  check(std::abs(dark_cut.first - dark_snap.first) < .001f && std::abs(dark_cut.second - dark_snap.second) < .001f,
        "dark scene cut did not immediately snap both exposure histories");
  const auto off = frame(1.f, .5f, false, -1.f, false);
  const auto off_snap = frame(1.f, .5f, true, -1.f, true);
  check(std::abs(off.first - off_snap.first) < .001f && std::abs(off.second - off_snap.second) < .001f,
        "adaptation Off did not use the current exposure target");
}

}  // namespace nexus::testing
