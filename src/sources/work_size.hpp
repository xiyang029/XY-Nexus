#pragma once

#include <chrono>
#include <optional>

#include "nr/foveation.hpp"
#include "nr/types.hpp"

namespace nexus::sources {

// The Resolution presets' scale of the output size.
inline constexpr double QUALITY_SCALE = 2.0 / 3.0;
inline constexpr double BALANCED_SCALE = 0.58;
inline constexpr double PERFORMANCE_SCALE = 0.5;

// Size rule for a target of `target_width` x `target_height` (the output times the
// mode's scale, or Match game's create-time render size), which must be finite:
// - each side is rounded to the nearest even number;
// - below the NR floor, both sides are scaled up by one factor until it is met, rounded up to even;
// - the result is capped at `output`.
// - if that cap lost the floor under asymmetric scaling, each side is clamped to the output's oriented floor.
// An output below the floor is returned unchanged; only pre-SR can pad it for NR.
// A target that reaches `output` in both sides returns `output` itself (Full), odd sides included.
[[nodiscard]] nr::Size WorkSize(double target_width, double target_height, nr::Size output);
// Before upscaling, NR can mirror-pad a nonempty work image to the floor without resizing it.
[[nodiscard]] nr::Size PreSrCanvasSize(nr::Size image);
// Every NR stage and the UI use the same floor-limited FOV plan. The uniform image must already meet the floor.
// A smaller image remains unwarped.
[[nodiscard]] nr::foveation::Plan FoveatedWorkPlan(bool enabled, const nr::foveation::Shares& shares, nr::Size output, nr::Size uniform);

struct CustomWorkScale {
  double width;
  double height;
  static CustomWorkScale FromPercent(float width, float height, bool separate) {
    return {width / 100.0, (separate ? height : width) / 100.0};
  }
  bool operator==(const CustomWorkScale&) const = default;
};

// The applied size moves to the target:
// - once the target has differed from it by more than SETTLE_PERCENT in either side for SETTLE_TIME;
// - once the target has rested (stayed unchanged) for SETTLE_TIME, whatever the difference;
// - at once on the first update after construction or Reset, or when a committed Custom scale changes.
class WorkSizeSettle {
 public:
  nr::Size Update(nr::Size target, std::chrono::steady_clock::time_point now,
                  std::optional<CustomWorkScale> custom_scale = std::nullopt);
  void Reset();

 private:
  nr::Size applied_;
  nr::Size last_target_;
  std::chrono::steady_clock::time_point target_since_;
  std::optional<std::chrono::steady_clock::time_point> differing_since_;
  std::optional<CustomWorkScale> custom_scale_;
};

}  // namespace nexus::sources
