#include "ui/controls_coalescer.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "ui/settings_schema.hpp"

namespace nexus::ui {
namespace {

constexpr auto DRAG_PERIOD = std::chrono::milliseconds(100);

bool ApplyValue(Settings& settings, const SettingDescriptor& row, double value) {
  if (!std::isfinite(value)) return false;
  if (row.special != value) value = std::clamp(value, row.min, DescriptorMax(row));
  const double previous = row.get(settings);
  if (value == previous) return false;
  row.set(settings, value);
  return row.get(settings) != previous;
}

}  // namespace

double NumericEdit::Preview(const SettingDescriptor& row, double fallback) const {
  return draft_ && draft_->row == &row ? draft_->value : fallback;
}

bool NumericEdit::Update(Settings& settings, const SettingDescriptor& row, double value, bool edited, bool active,
                         Clock::time_point now) {
  bool changed = false;
  const bool release_only = (row.flags & setting_flags::APPLY_ON_RELEASE) != 0u;
  const bool coalesce = (row.flags & setting_flags::COALESCE_DRAG) != 0u;
  if (edited) {
    if (draft_ && draft_->row != &row) changed = Commit(settings);
    if (!release_only && !coalesce) return ApplyValue(settings, row, value) || changed;
    if (!draft_) draft_ = Draft{&row, row.get(settings), value, std::nullopt};
    else draft_->value = value;
  }
  if (draft_ && draft_->row == &row) {
    seen_ = true;
    if (row.get(settings) != draft_->original) {
      Cancel();  // A reset or another settings writer wins over a pending drag.
    } else if (!active) {
      changed |= Commit(settings);
    } else if (!release_only && (!draft_->last_apply || now - *draft_->last_apply >= DRAG_PERIOD)) {
      if (ApplyValue(settings, row, draft_->value)) {
        changed = true;
        draft_->original = row.get(settings);
        draft_->last_apply = now;
      }
    }
  }
  return changed;
}

bool NumericEdit::EndFrame(Settings& settings) {
  return !seen_ && Commit(settings);
}

bool NumericEdit::Commit(Settings& settings) {
  const auto draft = std::exchange(draft_, std::nullopt);
  return draft && draft->row->get(settings) == draft->original && ApplyValue(settings, *draft->row, draft->value);
}

void NumericEdit::Cancel(const SettingDescriptor& row) {
  if (draft_ && draft_->row == &row) Cancel();
}

}  // namespace nexus::ui
