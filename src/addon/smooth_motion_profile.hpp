#pragma once

#include <chrono>
#include <future>
#include <optional>
#include <utility>

#include "smooth_motion/drs.hpp"
#include "ui/settings.hpp"

namespace uplift::addon {

// One game profile per add-on. The owner serializes requests and config access.
// Only the copied path, mode and backup go to the DRS worker.
class SmoothMotionProfile {
 public:
  using Mode = smooth_motion::Mode;
  using Sync = decltype(&smooth_motion::SyncProfile);
  explicit SmoothMotionProfile(Sync sync = smooth_motion::SyncProfile) : sync_(sync) {}

  bool Pending() const { return job_.valid(); }
  int Error() const { return error_; }

  void Request(const std::filesystem::path& exe, Mode mode, ui::ConfigStore& config) {
    desired_ = mode;
    if (Pending() || (mode_ == mode && !error_)) return;
    auto saved = config.Get(smooth_motion::BackupKey(exe)).value_or("");
    mode_ = mode;
    error_ = 0;
    if (mode == Mode::DRIVER && saved.empty()) return;
    try {
      job_ = std::async(std::launch::async, [sync = sync_, exe, mode, saved = std::move(saved)] {
        auto backup = saved;
        const int status = sync(exe, mode, backup);
        return Result{status, backup != saved ? std::optional(std::move(backup)) : std::nullopt};
      });
    } catch (...) {
      error_ = -1;
    }
  }

  bool Poll(const std::filesystem::path& exe, ui::ConfigStore& config) {
    if (!Pending() || job_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return false;
    Complete(exe, config);
    return true;
  }

  // Only during normal add-on shutdown, before ReShade drops the config API.
  void Drain(const std::filesystem::path& exe, ui::ConfigStore& config) {
    while (Pending()) Complete(exe, config);
  }

 private:
  struct Result {
    int status;
    std::optional<std::string> changed_backup;
  };

  void Complete(const std::filesystem::path& exe, ui::ConfigStore& config) {
    Result result{};
    try {
      result = job_.get();
    } catch (...) {
      result.status = -1;
    }
    error_ = result.status;
    // Even a superseded On may hold the only copy of the original values.
    if (!error_ && result.changed_backup) config.Set(smooth_motion::BackupKey(exe), *result.changed_backup);
    if (desired_ != mode_) Request(exe, desired_, config);
  }

  Sync sync_;
  std::future<Result> job_;
  std::optional<Mode> mode_;  // Running or last attempted mode. A failed request can be retried.
  Mode desired_ = Mode::DRIVER;
  int error_ = 0;
};

}  // namespace uplift::addon
