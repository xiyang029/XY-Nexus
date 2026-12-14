#include "addon/swapchain_selector.hpp"

namespace nexus::addon {

bool SwapchainSelector::OnPresent(const void* swapchain, std::chrono::steady_clock::time_point now) {
  if (primary_ == nullptr || (swapchain != primary_ && now - last_present_ >= handover_)) {
    primary_ = swapchain;
  }
  if (swapchain != primary_) return false;
  last_present_ = now;
  return true;
}

void SwapchainSelector::Forget(const void* swapchain) {
  if (primary_ != swapchain) return;
  primary_ = nullptr;
}

}  // namespace nexus::addon
