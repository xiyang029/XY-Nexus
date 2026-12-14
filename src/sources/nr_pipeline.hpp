#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "color/color_pipeline.hpp"
#include "color/encoding.hpp"
#include "look/look_math.hpp"
#include "nr/foveation.hpp"
#include "nr/session.hpp"
#include "nr/skip_reason.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"
#include "sources/auto_exposure.hpp"
#include "sources/look_plan.hpp"
#include "sources/motion_source.hpp"
#include "sources/present_change_history.hpp"
#include "sources/present_motion_counts.hpp"
#include "sources/present_motion_ring.hpp"
#include "state/compute_shadow.hpp"
#include "color/hud_gpu_timing_d3d12.hpp"

namespace nexus::ngx_hooks { struct DlssFrame; }
namespace nexus::color { class HudComposerD3D12; }

namespace nexus::testing { struct NrPipelineProbe; }

namespace nexus::sources {
class DlssFrameHost;

// The Present path's target: the primary swap chain's back buffer.
struct PresentTarget {
  ID3D12Resource* resource = nullptr;                // COPY_SOURCE on entry and on return
  color::Encoding encoding = color::Encoding::SRGB;  // resolved, never AUTO
  float diffuse_white_nits = 100.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  nr::BoundResource dlss_motion;       // DLSS's vectors copied in the game's frame (Vulkan's bridge): the region's own pixels, bound whole at a scale of (1, 1); or none
  float dlss_motion_scale_x = 1.f;     // Direct3D 11's ring keeps DLSS's raw vectors: their MV.Scale x MotionScale; 1 for Vulkan's scaled copies
  float dlss_motion_scale_y = 1.f;
  // `dlss_motion` holds DLSS's raw vectors (Direct3D 11's ring), so the recording runs them through the motion copy
  // (motion_cs.hlsl: non-finite vectors dropped, the rest clamped, the scale applied) at the region's size and binds the result at (1, 1), as
  // RecordMotionCopy's copies; false for Vulkan's copies, which their own copy filtered.
  bool dlss_motion_raw = false;
  bool dlss_motion_flip = false;  // 1.1.6: `dlss_motion` (raw) is upside down against the back buffer: the conversion flips it
  nr::BoundResource launchpad_motion;  // this frame's NEXUS_MV (back-buffer pixels), or none; converted before NR
  float motion_scale_x = 1.f;          // MotionScaleX/Y for it
  float motion_scale_y = 1.f;
  uint64_t dlss_motion_age = 0u;  // bridged copy; the native ring reports its age separately
  bool motion_enabled = true;    // false for an explicit None, not for a missed copy
  ID3D12Resource* shared_mask = nullptr;
  // HUD correction reads H directly; resource is the separate decoded output N. Null: read resource as usual.
  ID3D12Resource* source = nullptr;
  D3D12_RESOURCE_STATES source_state = D3D12_RESOURCE_STATE_COMMON;  // mip 0, restored after the snapshot
  color::HudComposerD3D12* hud_composer = nullptr;  // immediate Present scope only, for fusion/timestamps
};

// The After-DLSS target: the region of DLSS's Output that NR runs on. Also pre-SR's
// input, where `resource` is the game's Color, only read.
struct UavTarget {
  ID3D12Resource* resource = nullptr;                // UNORDERED_ACCESS on entry and on return
  nr::Rect region;                                   // all zero means the whole resource
  color::Encoding encoding = color::Encoding::SRGB;  // resolved, never AUTO
  float diffuse_white_nits = 100.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  ID3D12Resource* exposure = nullptr;  // DLSS's ExposureTexture, NON_PIXEL_SHADER_RESOURCE, or null
  float exposure_factor = 1.f;         // DLSS.Exposure.Scale ÷ DLSS.Pre.Exposure
  // Native-NR replacement may read Color and write a different Output. Empty: read the target as before.
  nr::BoundResource source;
  D3D12_RESOURCE_STATES source_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
};

struct PipelineResult {
  bool recorded = false;    // commands went onto the list: an After-DLSS caller owes a replay and a token
  bool nr_applied = false;  // the target now holds the decoded NR output
  uint32_t passes_run = 0u;
  nr::SkipReason reason = nr::SkipReason::NONE;  // NONE when every requested pass ran
  bool from_session = false;  // `reason` is Session::Evaluate's own, so its message explains it
  MotionSource motion_source = MotionSource::NONE;
  float motion_scale_x = 1.f;  // valid when motion_source == DIRECT: MV.Scale x MotionScale
  float motion_scale_y = 1.f;
  uint64_t token = 0u;  // split chain: a game-list recording's completion token (RecordOnGameList); 0 otherwise
  bool first_pass_reset = false;  // only set after the Session has issued the first evaluate
  // Successful separate-source Present only: raw, full-resolution H in both shader-read states.
  // Consume immediately on the same queue before another pipeline recording; never retain across frames.
  ID3D12Resource* source_snapshot = nullptr;
  bool direct_color = false;  // native UAV path omitted the input snapshot
};

// The size NR works at for one recording.
struct WorkLayout {
  nr::Size image;   // the output region resampled to this size; empty = the output size (Full)
  color::Upsampling upsampling = color::Upsampling::EDGE_AWARE;  // how NR's change returns to the output size
  // Foveated edge scaling (2026-10-21): `image` is already the warped grid's size (WorkSize times each axis' gmax), so the shaders only need
  // the grid to map between them and the output. Identity axes (a default Grid) leave every mapping exactly as it was.
  nr::foveation::Grid foveation;
};

// The sizes one recording's set of intermediates is made for, in both pipelines: a set made for other sizes is made again.
struct SetSizes {
  nr::Size output;         // the region NR's result lands on; Before upscaling: the work image
  nr::Size image;          // the work image, resolved: never empty
  nr::Size canvas;         // NR's network size (A and B), resolved: never empty
  nr::Size private_color;  // Before upscaling: the game's Color dimensions, what its private colour is made at; empty otherwise
  friend bool operator==(const SetSizes&, const SetSizes&) = default;
};

// Split chain: the part of the NR chain one recording runs. The default is every pass on the first set: the single chain of before the split.
struct ChainPart {
  nr::StageSlice slice;  // the Session's passes and their stage
  // The stage group's index in chain order (0: pass 1's), below NrPipeline::STAGE_SETS: its own surfaces, exposure, look and Keep faces. Keyed by the
  // group, not the stage, so a one-group chain always uses set 0, across placement switches too, exactly as the single set did.
  uint32_t set = 0u;
};

// LookConfig and LookPlan are shared with the Vulkan pipeline in sources/look_plan.hpp.

// The stabiliser's motion vectors (current -> previous) with a resolved rect and their scale, or none: absent or unreadable vectors, or a rect reaching
// outside their texture (MotionRectOf), make Motion change-gated static.
[[nodiscard]] color::StabilizeMotion StabilizeMotionOf(const nr::BoundResource& motion, float scale_x, float scale_y);

enum class TargetKind : uint8_t {
  PRESENT,  // the source copy rests in both shader-read states, for the pixel-shader decode
  UAV,      // only NON_PIXEL_SHADER_RESOURCE, legal on compute queues too
  PRE_SR,   // no source copy: the game's Color is read in place, the result lands in the private colour
};

// Source copy ← target, encode into A, the Session's passes, decode
// into the target. Owns the colour intermediates and the all-zero RG16F motion texture (the None
// provider), sized to the region NR runs on. Never blocks. Not thread-safe: the device context's lock.
class NrPipeline final : private nr::PassResolver {
 public:
  static constexpr uint32_t STAGE_SETS = nr::SESSION_STAGES;  // split chain: one set per stage group

  NrPipeline(ID3D12Device* device, nr::Session& session, nr::Timeline& timeline);
  ~NrPipeline();  // releases the intermediates directly: only after the GPU is idle for them
  NrPipeline(const NrPipeline&) = delete;
  NrPipeline& operator=(const NrPipeline&) = delete;

  bool Initialize(std::string* error);
  // Once per presented frame: the whole back buffer at `layout`. Binds the copy of the game's motion
  // vectors made for this frame (RecordMotionCopy), else the zero texture; a switch between the two
  // restarts NR's history for one frame.
  // Split chain: each recording runs `part` of the chain (every recording below takes one).
  PipelineResult RecordPresent(ID3D12GraphicsCommandList* list, const PresentTarget& target, const nr::Controls& controls,
                               bool reset_hint, const WorkLayout& layout = {}, const ChainPart& part = {}, ID3D12CommandQueue* queue = nullptr);
  // Any number of times per frame (every evaluate of the main handle): a region copy,
  // encode with the game's exposure, NR with `inputs` (a null inputs.motion.resource binds the
  // all-zero texture), a compute decode into the region, then a UAV barrier on the target. Only
  // compute-legal states. The caller issues its completion token before calling.
  PipelineResult RecordUav(ID3D12GraphicsCommandList* list, const UavTarget& target, const nr::FrameInputs& inputs,
                           const nr::Controls& controls, const WorkLayout& layout = {}, const ChainPart& part = {}, DlssFrameHost* host = nullptr);
  // NR on the region of the game's Color (`color.resource`, only read) before DLSS
  // upscales it. The image is resampled to `layout`'s work size; foveated motion
  // vectors are copied into the work grid. NR's result is composed into PrivateColor() at the same
  // region, left in NON_PIXEL_SHADER_RESOURCE for DLSS.
  PipelineResult RecordPreSr(ID3D12GraphicsCommandList* list, const UavTarget& color, const nr::FrameInputs& inputs,
                             const nr::Controls& controls, const WorkLayout& layout, const ChainPart& part = {}, DlssFrameHost* host = nullptr);
  // After RecordPreSr applied NR and until the next recording: what DLSS reads as Color. Before upscaling is always pass 1's group: set 0.
  [[nodiscard]] ID3D12Resource* PrivateColor() const { return sets_[0].intermediates.private_color.Get(); }
  // Split chain: the sets of the groups from `first` on, a chain that has fewer, go behind their last use, as a placement switch's set did.
  void RetireSetsFrom(uint32_t first);
  // At an evaluate of the game's DLSS, copies its motion vectors (`motion`, scaled into the
  // region's own pixels by `scale_x/y`) on the game's list, for the present that closes the current
  // frame. False when nothing was recorded.
  // 1.1.6: `flip_y` when DLSS's images are upside down against the back buffer (ReShade's RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN).
  bool RecordMotionCopy(ID3D12GraphicsCommandList* list, const nr::BoundResource& motion, float scale_x, float scale_y, bool flip_y = false,
                        float offset_x = 0.f, float offset_y = 0.f, const std::shared_ptr<nr::Timeline::SubmissionProof>& producer = {},
                        const WorkLayout& layout = {}, nr::BoundResource depth = {}, bool inverted = false);
  // Samples DLSS's depth subrect into a read-only colour texture on the producer's list.
  bool RecordDepthCopy(ID3D12GraphicsCommandList* list, const nr::BoundResource& depth, bool inverted,
                       const std::shared_ptr<nr::Timeline::SubmissionProof>& producer, const WorkLayout& layout = {}, bool flip_y = false);
  // Frees the intermediates now when the GPU has passed the newest recording that used them (a drain to OFF
  // normally has); otherwise hands them to the timeline, which frees them once it does. Also the look set,
  // the mask copy and the exposure state too.
  void ReleaseIntermediates();
  // The Present motion copies alone, the same way -- for a caller that
  // drops them as soon as Source leaves Present or MotionVectors becomes None, without waiting for a
  // drain to OFF. A no-op when there is nothing to release.
  // Direct3D 11's converted ring vectors too, which the same conditions stop.
  void ReleaseMotionCopies() {
    RetireMotionCopies();
    RetireDlssPresentMotion();
  }
  // Launchpad's converted motion alone, the same way, once the placement leaves Present or MotionVectors stops wanting
  // Launchpad. Separate from ReleaseMotionCopies, which also runs every frame of Source = Present with MotionVectors = Launchpad (no DLSS copies
  // wanted), where the converted motion is in use.
  void ReleaseLaunchpadMotion() { RetireLaunchpadMotion(); }
  // Depth input: the depth copies alone, the same way -- for a caller whose Present group went away without waiting for a drain to OFF.
  void ReleaseDepthCopies() { RetireDepthCopies(); }
  [[nodiscard]] uint64_t HeldBytes() const;
  // The panel's GPU readout: model inference and the latest recorded stage from the newest completed
  // Direct3D 12 timestamp sample, without smoothing. False until a sample has been read back.
  [[nodiscard]] bool GpuTiming(double& nr_ms, double& total_ms, uint32_t& stage) const;
  // A DLSS Output format RecordUav can write: DescribeUavFormat knows it and the device stores to it.
  [[nodiscard]] bool SupportsUavTarget(DXGI_FORMAT format) const;
  // The look stage, the colour fixes, the mask and passes 2..10 for the next recordings.
  void SetLookConfig(const LookConfig& config);
  // Nexus's copy of NEXUS_MASK, shaped like `mask` (its size and format), which the add-on copies the effect's
  // texture into at the end of ReShade's effects. Recordings bind it from NoteMaskCopied on. `mask` null, or a
  // format Nexus cannot read, releases the copy and returns null.
  ID3D12Resource* PrepareMaskCopy(const D3D12_RESOURCE_DESC* mask);
  void NoteMaskCopied() { mask_.copied = (mask_.texture != nullptr); }
  // The exposure the latest recording's encode read (the Details line). Split chain: pass 1's group's (set 0).
  [[nodiscard]] ExposureReport LastExposure() const { return sets_[0].exposure_report; }
  // Keep faces: the device loads the formats its recombination reads back (typed UAV loads, as the look stage needs).
  [[nodiscard]] bool KeepFacesSupported() const { return color_.SupportsUavLoads() && color_.FacesReady(); }

 private:
  friend struct nexus::testing::HudGpuTimingProbe;
  friend struct nexus::testing::NrPipelineProbe;
  using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
  // The look stage's surfaces (sources::LookPlan), apart from the main set so that the look never restarts
  // NR's history. Freed like the main set: at once when the GPU is done with them, else at their mark.
  struct LookSurfaces {
    LookPlan plan;
    nr::Size history_size;
    look::Atlas atlas;
    Texture basis;                          // κ_M, RG16F
    Texture gauss;                          // the pyramid atlas, RGBA16F
    Texture peaks;                          // the max-pyramid atlas, R16F
    std::array<Texture, 2> history;         // the stabilised levels, ping-pong
    std::array<Texture, 2> detail_history;  // the stabilised fine band, ping-pong
    Texture state;                          // 1x1 RGBA32F: the scene cut
    // The change field's own histories, ping-pong (change_stabilize_cs.hlsl): at the work image's size; this frame's result is written into
    // change_history[change_current] itself.
    std::array<Texture, 2> change_history;
    uint32_t current = 0u;                  // the history this frame writes
    bool history_valid = false;             // the histories hold a previous frame
    uint32_t change_current = 0u;           // the change history this frame writes
    bool change_valid = false;              // it holds a previous frame's
    uint64_t bytes = 0u;
    nr::Mark last_use;
  };
  // Nexus's copy of the effect's NEXUS_MASK, in both shader-read states.
  struct MaskCopy {
    Texture texture;
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT view_format = DXGI_FORMAT_R8_UNORM;
    uint64_t bytes = 0u;
    bool copied = false;  // the add-on has copied into it: recordings may bind it
    nr::Mark last_use;
  };
  // RGBA32F state, (final multiplier, independent meter EV, last anchor, set), in both shader-read states. 2x1, the second texel Auto's check
  // (the game's exposure beside the meter's target).
  struct MeterState {
    Texture state;
    std::optional<MeterBasis> basis;
    bool snap = true;  // new exposure state or a changed metering basis
    nr::Mark last_use;
  };
  // What the encode and the decode read as their exposure (InputExposure).
  struct ExposureChoice {
    ID3D12Resource* texture = nullptr;
    float factor = 1.f;
    bool metered = false;  // `texture` is the meter's state
    bool probe = false;    // the meter runs beside the game's exposure for Auto's check
    // With `probe`: the game's exposure as the meter reads it, and its share of the state's multiplier in stops.
    ID3D12Resource* game_texture = nullptr;
    float game_factor = 1.f;
    float game_weight = 0.f;
  };
  // Auto's check. The meter state's two texels are copied into a readback ring after the meter and read once the GPU has passed them: a few frames
  // late, never a wait. A busy ring skips the sample.
  static constexpr uint32_t CHECK_SLOTS = 4u;
  struct ExposureCheck {
    Texture readback;  // CHECK_SLOTS placed footprints of 2x1 RGBA32F, READBACK heap, COPY_DEST
    const std::byte* mapped = nullptr;  // mapped for the readback resource's life
    std::array<double, CHECK_SLOTS> recorded_seconds = {};
    std::array<nr::Mark, CHECK_SLOTS> marks = {};
    std::array<bool, CHECK_SLOTS> pending = {};
    uint32_t next = 0u;  // the oldest slot, written next
  };
  // Keep faces: the twin's output, which pass 1's recombination rewrites with the face mask the later passes read, and the pyramid of a pass's
  // weighted change, both at the canvas. Apart from the main set, made while Keep faces is on and freed like the look set.
  struct FaceSurfaces {
    Texture twin;    // RGBA16F
    Texture detail;  // RGBA16F: despiked difference (made with the others, so Remove specks never reallocates)
    Texture atlas;   // RGBA16F, look::MakeAtlas(size)
    Texture fill;    // RGBA16F, the same size: fill pyramid (made with the others, so Fill skin by colour never reallocates)
    look::Atlas layout;
    nr::Size size;
    uint64_t bytes = 0u;
    nr::Mark last_use;
  };

  // After NR: what the decode reads as t1.
  struct AfterNr {
    ID3D12Resource* texture = nullptr;            // the (shaped) change field
    std::optional<color::Upsampling> upsampling;  // unset: direct reads; set: resample the change field
    bool ok = true;                               // false: the change pass could not be recorded
    bool fused = false;
    ID3D12Resource* model_input = nullptr;
  };

  void ResolvePass(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* given, ID3D12Resource* returned) override;
  // Keep faces: pass 1's recombination (FacesPass with no mask), after the Session's twin evaluate.
  void CombineFaces(ID3D12GraphicsCommandList* list, ID3D12Resource* lighting, ID3D12Resource* faces) override;
  // Keep faces: the twin and the atlas at `canvas`, made now unless held. False (logged once): Keep faces is skipped this recording.
  bool EnsureFaces(nr::Size canvas);
  // Keep faces: the recombination of one pass (`pass.changed` rewritten), on the recording's slot: the pyramid of its weighted change, then the combine.
  void RecordFaces(ID3D12GraphicsCommandList* list, color::FacesPass pass);
  [[nodiscard]] LookPlan LookPlanFor(nr::Size image) const;  // sources::PlanLook for this device and this set
  bool EnsureLook(const LookPlan& plan);       // false: optional shaping is skipped this recording
  void RetireMask();
  void NoteMeterBasis(uint8_t stage, color::Encoding encoding, float input_scale);
  ExposureChoice ChooseExposure(color::Encoding encoding, ID3D12Resource* game_texture, float game_factor);
  // The meter (and, for Auto's check, the copy of its state into the readback ring) before the encode.
  void RecordMeter(ID3D12GraphicsCommandList* list, uint32_t slot, color::MeterPass pass, const ExposureChoice& exposure);
  void PollExposureChecks();  // reads the samples the GPU has passed into the set's auto_exposure
  std::shared_ptr<color::HudGpuTimingD3D12>& EnsureTiming(uint32_t stage);
  color::HudGpuTimingD3D12* BeginTiming(uint32_t stage, ID3D12GraphicsCommandList* list, nr::Size size, DXGI_FORMAT format);
  struct MaskBinding { ID3D12Resource* texture = nullptr; DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT; };
  MaskBinding BoundMask(uint32_t slot, ID3D12Resource* shared);
  AfterNr RecordAfterNr(ID3D12GraphicsCommandList* list, uint32_t slot, const color::EncodePass& encode,
                        ID3D12Resource* nr_output, uint32_t passes_run, bool reduced, bool look_ready, color::Upsampling upsampling,
                        const color::StabilizeMotion& motion, bool reset, std::optional<ChangeStabilizeInput> change_input = std::nullopt);

  LookConfig config_;
  // Keep faces: this recording's first pass ran its twin, so the later passes keep only their broad change inside the face mask. Split chain: the
  // recording's slice's first pass (`faces_first_`), whose own result the recombination already made.
  bool faces_ran_ = false;
  uint32_t faces_first_ = 0u;
  MaskCopy mask_;
  uint32_t resolve_slot_ = 0u;  // the recording's descriptor slot, for per-pass strengths and Keep faces

  // What one recording needs allocated. Each surface is reused while its own dimensions/format fit.
  struct SetPlan {
    SetSizes sizes;
    DXGI_FORMAT copy_format = DXGI_FORMAT_UNKNOWN;  // the source copy's; UNKNOWN: none (pre-SR reads Color in place)
    uint32_t source_bytes_per_pixel = 0u;
    TargetKind kind = TargetKind::PRESENT;
    bool canvas_motion = false;                     // motion to remap into a warped work image
    // The warped work grid the set was made for (nr/foveation.hpp). A grid that moves while the surfaces still fit restarts
    // the histories instead of reallocating: see EnsureIntermediates.
    nr::foveation::Grid foveation;
    bool native_depth = false;  // warped R32F depth
    friend bool operator==(const SetPlan&, const SetPlan&) = default;
  };
  struct Intermediates {
    Texture source_copy;
    Texture model_a;
    Texture model_b;
    Texture zero_motion;
    Texture change;         // required RGBA16F change field at the image size
    Texture canvas_motion;  // the canvas size: only with SetPlan::canvas_motion
    Texture private_color;  // pre-SR only
    Texture native_depth;  // optional warped R32F depth
    SetPlan plan;
    uint64_t bytes = 0u;    // every texture above, as the budget charges them
    bool reset_pending = true;  // only a frame that ran NR pays off the owed reset
    color::Encoding encoding = color::Encoding::AUTO;
    color::Primaries primaries = color::Primaries::AUTO;
    float input_scale = 0.f;
    nr::Mark last_use;  // the newest recording on this set (CommitSlot): the GPU is done with it once complete
  };
  // Split chain: what one stage group records on, apart from every other group's, so a group's encoding, size, exposure and look never
  // restart another's. With every pass at one stage only sets_[0] is ever made: the single set of before the split.
  struct StageSet {
    Intermediates intermediates;
    LookSurfaces look;
    FaceSurfaces faces;
    MeterState exposure;
    ExposureCheck check;
    AutoExposure auto_exposure;  // kept for the pipeline's life (a latch never flips back), across disables and setting changes
    ExposureReport exposure_report;
    PresentChangeHistory present_change_history;
  };
  struct PresentMotionCounters : PresentMotionCounts {
    uint64_t age_max = 0u;
    uint64_t resets = 0u, input_resets = 0u, provider_resets = 0u;
    uint64_t gpu_waits = 0u, older_gpu_waits = 0u;
    uint64_t gpu_wait_failures = 0u;
    uint64_t slot_redirects = 0u;
    uint64_t extended = 0u, hud_background = 0u;
    std::chrono::steady_clock::time_point since;
  };

  // Copies tagged with the frame the next present closes. Writes prefer the frame's natural ring slot but can use any retired slot; the ring grows from
  // PRESENT_MOTION_MIN_SLOTS to PRESENT_MOTION_SLOTS only when no slot is safe to reuse.
  static constexpr size_t MOTION_COPY_SLOTS = PRESENT_MOTION_SLOTS;  // room for the grown ring
  struct MotionCopies {
    nr::foveation::Grid grid{};
    PresentMotionCadence cadence;
    std::array<Texture, MOTION_COPY_SLOTS> textures;
    std::array<std::shared_ptr<nr::Timeline::SubmissionProof>, MOTION_COPY_SLOTS> producers;
    std::array<uint64_t, MOTION_COPY_SLOTS> frames = {};    // the frame each copy was made for; 0 = none
    size_t slots = PRESENT_MOTION_MIN_SLOTS;                 // the slots in use, starting at PRESENT_MOTION_MIN_SLOTS
    std::array<nr::Mark, MOTION_COPY_SLOTS> last_write = {}; // game-list recording that wrote it; keep its replayable resources alive
    std::array<nr::Mark, MOTION_COPY_SLOTS> last_read = {};  // one-shot Present recording; execution completion is enough for reuse
    nr::Size size;
  };

  // Depth for Present: four slots hold the sampled value in R32_FLOAT, with no stencil.
  struct DepthCopies {
    nr::foveation::Grid grid{};
    std::array<Texture, MOTION_COPY_SLOTS> textures;
    std::array<std::shared_ptr<nr::Timeline::SubmissionProof>, MOTION_COPY_SLOTS> producers;
    std::array<uint64_t, MOTION_COPY_SLOTS> frames = {};  // the frame each copy was made for; 0 = none
    size_t slots = PRESENT_MOTION_MIN_SLOTS;
    std::array<nr::Mark, MOTION_COPY_SLOTS> last_write = {};  // replayable game recording
    std::array<nr::Mark, MOTION_COPY_SLOTS> last_read = {};   // one-shot Present execution
    nr::Size size;
    std::array<bool, MOTION_COPY_SLOTS> inverted = {};
    bool warned_format = false;
  };

  // 1.0.1 (the Launchpad investigation, F1): Launchpad's NEXUS_MV as NR gets it on the Present path, made by the motion copy (motion_cs.hlsl) in the
  // recording that binds it: resampled to the work image in its pixels, non-finite vectors dropped and the rest clamped. One texture, rewritten every
  // recording on the same queue, as the canvas motion is.
  struct LaunchpadMotion {
    Texture texture;  // RG16F at the canvas size
    nr::Size size;
    nr::Mark last_use;  // the newest recording that wrote and read it
  };
  // Direct3D 11's ring slot as the Present path binds it, made by the motion copy in the recording that binds it: the region's
  // own pixels with the scale applied, non-finite vectors dropped and the rest clamped (RecordMotionCopy's copy). One texture, rewritten every recording on
  // the same queue, as Launchpad's.
  struct DlssPresentMotion {
    Texture texture;  // RG16F at the region's size
    nr::Size size;
    nr::Mark last_use;  // the newest recording that wrote and read it
  };

  Texture CreateTexture(nr::Size size, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                        const wchar_t* name);
  nr::SkipReason EnsureIntermediates(const SetPlan& plan);  // NONE on success, else OUT_OF_MEMORY
  // `set`'s intermediates only: freed now if the GPU is done with them, else at their mark. The Retire*(StageSet*) free one set's surfaces: the recording's,
  // or any from ReleaseIntermediates and RetireSetsFrom.
  bool EnsureChange(bool required);
  void RetireSet(StageSet* set);
  void RetireLook(StageSet* set);
  void RetireFaces(StageSet* set);
  void RetireExposure(StageSet* set);
  void RetireExposureCheck(StageSet* set);
  void RetireMotionCopies();   // likewise for the motion copies
  void RetireDepthCopies();    // and for the depth copies (Depth input)
  bool MakeDepthCopies(size_t first, size_t end, nr::Size size);
  void RetireLaunchpadMotion();  // likewise for Launchpad's converted motion
  void RetireDlssPresentMotion();  // likewise for Direct3D 11's converted ring vectors
  // Releases a surface the timeline may still be reading and clears the holder: what the Retire* above do.
  template <typename Held>
  void RetireHeld(Held& held) {
    if (held.texture && !timeline_.IsComplete(held.last_use)) {
      timeline_.ReleaseAfter(held.last_use, [retired = held.texture] {});
    }
    held = {};
  }
  bool MakeMotionCopies(size_t first, size_t end, nr::Size size);  // motion_copies_.textures[first, end); none kept on a failure
  // Records the motion copy of `motion` (DLSS's raw vectors in the ring slot, the region its rect) into dlss_present_motion_ at
  // the region's size with `scale_x/y` applied, on the committed `slot`. The texture to bind whole at a scale of (1, 1), or none (an unreadable format, a
  // region outside the texture, or no memory): NR then runs with the zero motion, never with the raw vectors.
  nr::BoundResource ConvertDlssMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const nr::BoundResource& motion, float scale_x, float scale_y,
                                      bool flip_y);
  // Records the conversion of `motion` (NEXUS_MV, back-buffer pixels times MotionScale) into launchpad_motion_ at `work`'s canvas, on the committed
  // `slot`. The texture to bind whole at a scale of (1, 1), or none (an unreadable format, a region outside the texture, or no memory): NR then runs with
  // the zero motion, never with the raw vectors.
  nr::BoundResource ConvertLaunchpadMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const nr::BoundResource& motion, float scale_x, float scale_y,
                                           const WorkLayout& work);
  bool ConvertWorkMotion(ID3D12GraphicsCommandList* list, uint32_t slot, nr::FrameInputs& inputs, const WorkLayout& work, bool flip_y = false);
  void NoteEncoding(color::Encoding encoding, float input_scale);
  void CommitSlot(uint32_t slot, bool replayable);
  bool Encode(ID3D12GraphicsCommandList* list, uint32_t slot, color::EncodePass pass, bool needs_zero_motion);
  nr::EvaluateResult Evaluate(ID3D12GraphicsCommandList* list, uint32_t slot, nr::FrameInputs inputs, const nr::Controls& controls,
                              const nr::StageSlice& slice);

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  nr::Session& session_;
  nr::Timeline& timeline_;
  color::ColorPipeline color_;
  // Independent sampling and readouts for Before upscaling, After DLSS and Present.
  std::array<std::shared_ptr<color::HudGpuTimingD3D12>, 5> stage_timing_;
  std::array<bool, 5> stage_timing_tried_ = {};
  std::weak_ptr<const color::HudGpuTimingD3D12> timing_source_;  // the current route; never owns the composer
  std::array<StageSet, STAGE_SETS> sets_;
  StageSet* set_ = &sets_[0];  // the recording's (ChainPart::set)
  std::array<nr::Mark, color::ColorPipeline::RING_SLOTS> slot_marks_ = {};
  uint32_t next_slot_ = 0u;
  uint64_t last_present_frame_ = 0u;
  bool allocation_failure_logged_ = false;
  // Superior Scaling's fallback rule (PR #237): a degradation the card only names tersely warns once in the
  // log, then runs degraded quietly -- never a per-frame warning, never a fully silent fallback. WarnOnce
  // (nr_pipeline.cpp) does the logging; these are its one-shot gates.
  bool dlss_present_motion_warned_ = false;
  bool native_input_warned_ = false;
  bool launchpad_motion_warned_ = false;
  MotionCopies motion_copies_;
  DepthCopies depth_copies_;
  PresentMotionCounters present_motion_counters_;
  LaunchpadMotion launchpad_motion_;
  DlssPresentMotion dlss_present_motion_;
};

}  // namespace nexus::sources
