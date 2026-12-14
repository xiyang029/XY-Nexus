// SPDX-License-Identifier: MIT
#include "xmx/hook.hpp"

#include <atomic>
#include <string>

#include "nr/log.hpp"
#include "xmx/generator.hpp"
#include "xmx/vendor/cuda/cuda_route.h"

namespace nexus::xmx {
namespace {

// Report soon enough to diagnose a short game test, without logging every evaluate.
std::atomic<uint64_t> g_next_report{};
std::atomic<bool> g_reported_generating{false};

// Installation alone does not prove activity; report interception and launch counts too.
void ReportCudaRoute() {
  const auto route = xefg_cuda::Snapshot();
  // Launches are cumulative; only the delta says whether the route is serving this interval.
  static std::atomic<uint64_t> reportedLaunches{}, reportedExecutes{};
  const uint64_t launches = route.counters.launches - reportedLaunches.exchange(route.counters.launches);
  const auto totalExecutes = generator::g_total_executes.load(std::memory_order_relaxed);
  const uint64_t executes = totalExecutes - reportedExecutes.exchange(totalExecutes);
  const char* state = "not attempted";
  switch (route.state) {
    case xefg_cuda::State::Active: state = "active"; break;
    case xefg_cuda::State::Unavailable: state = "unavailable"; break;
    case xefg_cuda::State::NotAttempted: break;
  }
  nr::Logf(nr::LogLevel::INFO, "xmx: tensor cores {} ({} layer(s), {} bind(s), {} dispatch(es), {} launch(es), +{} this interval, {} fallback(s), {} execute-list(s), {} list refusal(s)){}",
           state, route.counters.layers, route.counters.binds, route.counters.dispatches,
           route.counters.launches, launches, route.counters.fallbacks, route.counters.executeLists, route.counters.listRefusals,
           route.reason.empty() ? std::string() : (" [" + route.reason + "]"));
  if (executes && !launches) {
    const char* reason = route.state != xefg_cuda::State::Active ? "CUDA route unavailable" :
        !route.counters.layers ? "no convolution pipeline recognized" :
        !route.counters.binds ? "no recognized convolution binding intercepted" :
        !route.counters.dispatches ? "no recognized convolution dispatch intercepted" :
        "see cuda_dispatch_fallback and cuda_list_refused for refusals";
    nr::Logf(nr::LogLevel::WARN, "xmx: no CUDA convolution launches during {} XeFG execute(s); {}; DXIL/DP4A fallback remains enabled",
             executes, reason);
  }
}

}  // namespace

bool Evaluate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* parameters) {
  const ModeSnapshot mode = ReadMode();
  generator::ObserveBackend(mode, parameters);
  if (!mode.enabled) return false;
  // Read by the panel asynchronously: a game that stops calling DLSS-G (a menu, a cutscene, frame
  // generation switched off in its own settings) is pausing the mode, not failing it.
  const uint64_t now = GetTickCount64();
  generator::g_last_evaluate_tick.store(now, std::memory_order_relaxed);
  uint64_t due = g_next_report.load(std::memory_order_relaxed);
  const bool report = now >= due && g_next_report.compare_exchange_strong(due, now + 5000u, std::memory_order_relaxed);
  if (!generator::Preflight()) {
    if (report) {
      const generator::Report state = generator::Snapshot();
      nr::Logf(nr::LogLevel::ERR, "xmx: preflight refused ({}); the game's DLSS-G keeps NVIDIA's generation",
               state.failure.empty() ? "no reason recorded" : state.failure);
    }
    return false;
  }
  // The generator writes into DLSSG.OutputInterpolated/OutputReal and returns false on any refusal,
  // in which case the core runs its own generation for this frame.
  const bool generated = generator::Evaluate(list, parameters);
  if (report) ReportCudaRoute();
  return generated;
}

Status Snapshot() {
  // The panel holds a string_view into this (ui::FormatXmxLive copies it before it returns), so the
  // storage has to outlive the call. Per-thread: a caller on another thread then cannot rewrite the
  // string this one is still reading, which is what the mutex used to stand in for.
  static thread_local std::string failure;
  const generator::Report report = generator::Snapshot();
  failure = report.failure;
  if (!g_reported_generating.exchange(report.generating, std::memory_order_relaxed) && report.generating)
    nr::Logf(nr::LogLevel::INFO, "xmx: XeFG is generating this game's DLSS-G frames");
  // Reuse the last counters if a route hook holds the lock, so the overlay can keep drawing.
  static thread_local xefg_cuda::Counters route;
  xefg_cuda::RefreshCounters(route);
  return {report.generating,
          Enabled() && report.hooked,
          report.evaluating,
          failure.c_str(),
          policy::IdleText(report.idle),
          route.layers,
          route.launches,
          route.fallbacks};
}

}  // namespace nexus::xmx
