#pragma once

#include <d3d12.h>

#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>

#include "color/encoding.hpp"
#include "ngx_hooks/dlss_capture.hpp"
#include "nr/timeline.hpp"
#include "nr/log.hpp"
#include "nr/types.hpp"
#include "sources/nr_pipeline.hpp"
#include "state/compute_shadow.hpp"

namespace nexus::sources {

// What the add-on or a GPU test supplies for one After-DLSS recording on the game's list.
class DlssFrameHost {
 public:
  virtual ~DlssFrameHost() = default;
  // The native list the game recorded DLSS on; Nexus records on it natively.
  [[nodiscard]] virtual ID3D12GraphicsCommandList* NativeList() = 0;
  // Every compute-state change since the list's last Reset was seen. False as well
  // for a list Nexus does not track.
  [[nodiscard]] virtual bool StateKnown() = 0;
  // Replays the game's compute state after Nexus's recording.
  virtual void ReplayState(state::RestoreMode mode) = 0;
  // The recording's completion token travels with the list: submitted and stamped with it.
  virtual void AttachToken(uint64_t token) = 0;
  [[nodiscard]] virtual uint64_t RecordingToken() const { return 0u; }
  [[nodiscard]] virtual ID3D12Resource* SharedMask() const { return nullptr; }
  [[nodiscard]] virtual ID3D12Resource* PreSrOutput() const { return nullptr; }
};

// Adjacent input capture and NR share one token and one restore. A skipped source cannot
// drop a token another source has already used. The wrapper lives only for one evaluate.
class DlssRecordingBatch final : public DlssFrameHost {
 public:
  DlssRecordingBatch(DlssFrameHost& host, state::RestoreMode restore) : host_(host), restore_(restore) {}
  ~DlssRecordingBatch() override {
    if (token_ == 0u) return;
    try { host_.ReplayState(restore_); } catch (...) {
      try { nr::Log(nr::LogLevel::ERR, "could not restore compute state after an NR recording batch"); } catch (...) {}
    }
  }
  ID3D12GraphicsCommandList* NativeList() override { return host_.NativeList(); }
  bool StateKnown() override { return host_.StateKnown(); }
  void ReplayState(state::RestoreMode restore) override { restore_ = restore; }
  void AttachToken(uint64_t token) override { host_.AttachToken(token); token_ = token; }
  uint64_t RecordingToken() const override { return token_; }
  ID3D12Resource* SharedMask() const override { return host_.SharedMask(); }
  ID3D12Resource* PreSrOutput() const override { return host_.PreSrOutput(); }
 private:
  DlssFrameHost& host_;
  state::RestoreMode restore_;
  uint64_t token_ = 0u;
};

struct AfterDlssConfig {
  color::Encoding encoding = color::Encoding::AUTO;       // native routes resolve AUTO from Nexus's output policy; ordinary DLSS follows IsHDR
  float diffuse_white_nits = 0.f;                         // 0: automatic for the resolved encoding
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  bool motion_vectors = true;                             // false: MotionVectors = None, the all-zero texture
  float motion_scale_x = 1.f;                             // MotionScaleX/Y; ordinary DLSS additionally applies its MV.Scale
  float motion_scale_y = 1.f;
  std::optional<bool> depth_inverted;                     // DepthDirection; nullopt = native NR's evaluate flag (default false), otherwise DLSS's create flag
  bool chained_history = true;                            // ChainedHistory
  state::RestoreMode restore = state::RestoreMode::FULL;  // StateRestore
  nr::Controls controls;
  WorkLayout layout;  // set by DeviceContext; empty = Full
  ChainPart part;  // split chain: the stage group this evaluate's recording runs; the default is the whole chain
};

// The region of DLSS's Output NR runs on: the Output subrect, or the whole Output
// when the create-time output size is unknown.
[[nodiscard]] nr::Rect ResolveOutputRegion(const ngx_hooks::DlssFrame& frame);

// What both DLSS placements take from one evaluate: the target with the game's exposure
// and the resolved encoding, and NR's inputs with the game's motion vectors in place.
struct GameFrame {
  UavTarget target;
  nr::FrameInputs inputs;
};
[[nodiscard]] GameFrame ReadGameFrame(const ngx_hooks::DlssFrame& frame, ID3D12Resource* resource, nr::Rect region,
                                      bool reset_hint, const AfterDlssConfig& config);

// An Nexus recording on the game's list. Its completion token is issued first,
// attached to the list once anything was recorded (also when `record` throws), and the game's compute
// state is replayed after it. `record` returns the recording's PipelineResult.
// Split chain: a recorded result carries that token, which a later stage group's recording waits to see completed (Timeline::StageWorkDone).
template <class Record>
PipelineResult RecordOnGameList(DlssFrameHost& host, nr::Timeline& timeline, state::RestoreMode restore, Record&& record) {
  if (const uint64_t shared = host.RecordingToken(); shared != 0u) {
    PipelineResult result;
    if constexpr (std::is_invocable_v<Record, uint64_t>) result = record(shared);
    else result = record();
    if (result.recorded) {
      host.ReplayState(restore);
      result.token = shared;
    }
    return result;
  }
  const uint64_t token = timeline.IssueToken();  // before recording, so every mark taken while recording includes it
  bool attached = false;
  try {
    PipelineResult result;
    if constexpr (std::is_invocable_v<Record, uint64_t>) {
      result = record(token);
    } else {
      result = record();
    }
    if (!result.recorded) {
      timeline.Drop(std::span<const uint64_t>(&token, 1u));
      return result;
    }
    host.AttachToken(token);
    attached = true;
    host.ReplayState(restore);
    result.token = token;
    return result;
  } catch (...) {
    // The list may already hold commands: an attached token completes at the list's reset or destroy,
    // or is submitted and stamped at its execute; it is never left RECORDED.
    if (!attached) {
      host.AttachToken(token);
    }
    throw;
  }
}

// NR on DLSS's output inside the game's frame. The caller has chosen the main handle
// and ticked the Session. Never blocks. Not thread-safe: the device context's lock.
class AfterDlssSource {
 public:
  AfterDlssSource(NrPipeline& pipeline, nr::Timeline& timeline);
  [[nodiscard]] NrPipeline& Pipeline() { return pipeline_; }

  PipelineResult Run(DlssFrameHost& host, const ngx_hooks::DlssFrame& frame, bool reset_hint, const AfterDlssConfig& config);
  // An evaluate Run never saw (the Direct3D 11 bridge skipped it before recording) did not apply NR either: the next one that
  // does starts its history afresh, as Run's own skips owe it.
  void OweReset() { reset_owed_ = true; }

 private:
  NrPipeline& pipeline_;
  nr::Timeline& timeline_;
  bool reset_owed_ = false;  // a frame that did not apply NR: the next one that does starts its history afresh
};

}  // namespace nexus::sources
