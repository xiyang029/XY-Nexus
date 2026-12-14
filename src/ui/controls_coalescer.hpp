#pragma once

#include <chrono>
#include <optional>

namespace nexus::ui {

struct SettingDescriptor;
struct Settings;

// History-resetting sliders apply at most every 100 ms while dragged, then once on release.
// Resolution and other release-only controls keep their draft until release or focus loss.
class NumericEdit {
 public:
  using Clock = std::chrono::steady_clock;
  void BeginFrame() { seen_ = false; }
  double Preview(const SettingDescriptor& row, double fallback) const;
  bool Update(Settings& settings, const SettingDescriptor& row, double value, bool edited, bool active,
              Clock::time_point now = Clock::now());
  bool EndFrame(Settings& settings);  // the page or row can disappear before ImGui reports release
  bool Commit(Settings& settings);
  void Cancel() { draft_.reset(); }
  void Cancel(const SettingDescriptor& row);

 private:
  struct Draft {
    const SettingDescriptor* row;
    double original;
    double value;
    std::optional<Clock::time_point> last_apply;
  };
  std::optional<Draft> draft_;
  bool seen_ = false;
};

}  // namespace nexus::ui
