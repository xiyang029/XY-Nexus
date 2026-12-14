#pragma once

#include "bridge/bridge_sequence.hpp"
#include "client/nr_link.hpp"
#include "nr/log.hpp"
#include "text/helper_messages.hpp"

namespace nexus::client {

struct FencedRunState {
  bool& run_sent;
  uint64_t& pending_out;
  bool& in_flight;
  uint64_t& busy_skips;
  bool& mask_fresh;
  bridge::BridgeWatchdog& watchdog;
};

// A sent RUN that times out may still own the shared textures. A refused RUN never does.
// False means the caller must skip the rest of reply processing for this frame.
inline bool ApplyFencedRunResult(FencedRunState state, const ipc::Run& run, bool sent, bool timed_out,
                                 const ipc::Reply& reply, const bridge::BridgedFrame& frame) {
  state.run_sent = sent;
  if (timed_out) {
    if (sent) {
      state.pending_out = run.out;
      state.in_flight = true;
      nr::Logf(nr::LogLevel::WARN, text::RUN_REPLY_TIMEOUT_LINE, std::chrono::duration<double>(RUN_REPLY_CAP).count());
    }
    return false;
  }
  if (reply.busy != 0u) ++state.busy_skips;
  if (reply.submitted != 0u && run.mask_fresh != 0u) state.mask_fresh = false;
  if (frame.d3d12_signalled) state.watchdog.Submitted(run.out, std::chrono::steady_clock::now());
  return true;
}

}  // namespace nexus::client
