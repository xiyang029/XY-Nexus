#pragma once

#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <chrono>

namespace uplift::smooth_motion {

enum class Mode : uint32_t { DRIVER = 0, OFF = 1, ON = 2 };
enum class Api { DX11, DX12, VULKAN };
bool Installed();

// This adapter is deliberately restricted to the inspected 621.47 binary.
// Apply/Forget run on the presentation thread; the owner serializes teardown.
class Runtime {
 public:
  bool Apply(void* swapchain, Mode mode, Api api = Api::DX11);
  void Forget(void* swapchain);
  const std::string& Status() const { return status_; }
  void* Wrapper(void* swapchain) const;

 private:
  friend struct RuntimeTestAccess;
  struct Chain { void* wrapper; void* feature; Mode applied = Mode::DRIVER; };
  struct Retry { Api api; Mode mode; std::chrono::steady_clock::time_point after; };
  bool Bind(HMODULE module);
  void* MappedWrapper(void* swapchain, Api api) const;
  void* FindWrapper(void* swapchain, Api api) const;
  HMODULE module_ = nullptr; // NvPresent owns process-lifetime detours: never unload it.
  struct Rejected { HMODULE module = nullptr; const char* status = nullptr; } rejected_;
  std::unordered_map<void*, Chain> chains_;
  std::unordered_map<void*, Retry> retries_;
  std::string status_ = "Smooth Motion: driver control";
};

} // namespace uplift::smooth_motion
