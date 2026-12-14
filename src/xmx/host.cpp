// SPDX-License-Identifier: MIT
#include "xmx/host.hpp"

#include <atomic>
#include <filesystem>
#include "nr/log.hpp"

namespace xess_mod {

HMODULE Self() noexcept {
  static const HMODULE self = [] {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Self), &module);
    return module;
  }();
  return self;
}

void WriteLog(const char* stage, const std::string& fields) noexcept {
  try {
    nexus::nr::Logf(nexus::nr::LogLevel::INFO, "xmx {}{}", stage != nullptr ? stage : "",
                     fields.empty() ? std::string() : (" " + fields));
  } catch (...) {
    // A log line never costs the ported code its frame.
  }
}

}  // namespace xess_mod

namespace nexus::xmx {
namespace {
// Bit 0 is the panel's switch; the upper bits count actual changes so the game-thread evaluator can
// notice an off/on round trip even if no frame-generation call arrived while it was off.
std::atomic<uint64_t> g_mode{0};
// The upstream 1.8.6 switch (e4d4aad). Same access pattern as the panel's switch: the init path
// reads it once per context creation and the add-on's settings push is the only writer.
std::atomic_bool g_jitter_strip{true};
}  // namespace

void SetEnabled(bool enabled) noexcept {
  uint64_t current = g_mode.load(std::memory_order_relaxed);
  for (;;) {
    if ((current & 1u) == static_cast<uint64_t>(enabled)) return;
    const uint64_t next = ((current + 2u) & ~uint64_t{1}) | static_cast<uint64_t>(enabled);
    if (g_mode.compare_exchange_weak(current, next, std::memory_order_release, std::memory_order_relaxed)) return;
  }
}
ModeSnapshot ReadMode() noexcept {
  const uint64_t mode = g_mode.load(std::memory_order_acquire);
  return {(mode & 1u) != 0, mode >> 1u};
}
bool Enabled() noexcept { return ReadMode().enabled; }

void SetJitterStrip(bool strip) noexcept { g_jitter_strip.store(strip, std::memory_order_relaxed); }
bool JitterStrip() noexcept { return g_jitter_strip.load(std::memory_order_relaxed); }

std::filesystem::path AddonDirectory() {
  static const std::filesystem::path cached = [] {
    std::wstring path(32768, L'\0');
    const HMODULE module = xess_mod::Self();
    const DWORD length = module != nullptr
                             ? GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()))
                             : GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return std::filesystem::path{};
    path.resize(length);
    return std::filesystem::path(path).parent_path();
  }();
  return cached;
}

}  // namespace nexus::xmx
