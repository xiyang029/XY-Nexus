#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "color/encoding.hpp"
#include "look/look_math.hpp"
#include "nr/budget.hpp"
#include "nr/log.hpp"
#include "nr/types.hpp"

namespace uplift::ui {

constexpr bool HotkeyInUse(uint32_t key, uint32_t other_key, uint32_t third_key) {
  return key != 0u && (key == other_key || key == third_key);
}

using nr::MAX_PASSES;

inline constexpr char CONFIG_SECTION[] = "Uplift";
inline constexpr char ENABLED_KEY[] = "Enabled";  // the one key the add-on polls every present
inline constexpr float SKIN_SAME_AS_STRUCTURE = -1.f;

// Every combo is stored as its index, in the order below.
enum class PlacementSource : uint32_t {
  AUTO = 0u,     // after DLSS once the game has used DLSS, else Present
  DLSS = 1u,     // after DLSS only
  PRESENT = 2u,  // the presented frame only
};

// The Resolution combo, in stored-index order.
enum class ResolutionMode : uint32_t {
  FULL = 0u,
  QUALITY = 1u,      // 67 %
  BALANCED = 2u,     // 58 %
  PERFORMANCE = 3u,  // 50 %
  MATCH_GAME = 4u,   // DLSS's create-time render size
  CUSTOM = 5u,       // ResolutionScale
};

enum class MotionVectorSource : uint32_t {
  AUTO = 0u,  // DLSS's vectors, else Launchpad's, else Lumenite's (the last two at Present only), else none
  DLSS = 1u,
  LAUNCHPAD = 2u,
  NONE = 3u,
  LUMENITE = 4u,  // LumeniteFX's Kernel flow, through Uplift.fx's UPLIFT_MV as Launchpad's (stored last, shown after Launchpad)
};

// The Source toggle the overlay draws, in pipeline order. `SourcePickOf`/`SetSourcePick`
// translate to and from the persisted (PlacementSource, PreUpscale) pair; there are no new ini keys.
enum class SourcePick : uint32_t {
  BEFORE_UPSCALING,
  AFTER_DLSS,
  PRESENT,
};

inline constexpr std::array<const char*, 4> NR_STAGE_NAMES{"Pre-DLSS", "After DLSS", "Before Framegen", "On Present"};

inline constexpr const char* StageLabel(SourcePick stage, bool before_framegen = false) {
  return NR_STAGE_NAMES[stage == SourcePick::PRESENT ? (before_framegen ? 2u : 3u) : static_cast<size_t>(stage)];
}


// The Motion vectors toggle, in pipeline order. `MotionPickOf`/`SetMotionPick` translate
// to and from the persisted MotionVectorSource.
enum class MotionPick : uint32_t {
  OFF,
  DLSS,
  LAUNCHPAD,
  LUMENITE,
};

// GAME keeps the game's preset; J..M are DLSS render presets 10..13 (spec §10).
enum class DlssPresetOverride : uint32_t {
  GAME = 0u,
  J = 1u,
  K = 2u,
  L = 3u,
  M = 4u,
};

// The DLSS-SR modes with a preset key, in `DLSSPreset<Mode>` order; indexes `Settings::dlss_presets`.
enum class DlssPresetMode : uint32_t {
  DLAA = 0u,
  ULTRA_QUALITY = 1u,
  QUALITY = 2u,
  BALANCED = 3u,
  PERFORMANCE = 4u,
  ULTRA_PERFORMANCE = 5u,
  COUNT = 6u,
};

// The Ray Reconstruction render preset (2026-10-25): D is the transformer, E the latest transformer
// (required for the DoF guide), F the RR2 default; A-C are retired. Values are the wire values.
enum class RrPresetOverride : uint32_t {
  GAME = 0u,
  D = 1u,
  E = 2u,
  F = 3u,
};

// The DLSS-FG model preset (2026-10-25, addon/fg_preset.hpp): A/B/C are the provider's model presets,
// read from a driver setting at its first feature create; Game keeps the game's/driver's own.
enum class FgPresetOverride : uint32_t {
  GAME = 0u,
  A = 1u,
  B = 2u,
  C = 3u,
};

// The FG frame multiplier (2026-10-25, addon/sl_fg_hooks.hpp): forced through the game's
// slDLSSGSetOptions on Streamline games, live at the next enabled call. Game keeps the game's own.
enum class FgMultiplierOverride : uint32_t {
  GAME = 0u,
  X2 = 1u,
  X3 = 2u,
  X4 = 3u,
  X5 = 4u,
  X6 = 5u,
  OFF = 6u,  // Appended so the existing Game and 2x-6x stored indexes remain stable.
};

// The Reflex mode (2026-10-25, addon/reflex_override.hpp): rewritten into the game's
// NvAPI_D3D_SetSleepMode calls. Game keeps the game's/driver's own.
enum class ReflexOverride : uint32_t {
  GAME = 0u,
  ON = 1u,
  BOOST = 2u,
  OFF = 3u,
};

// DLSSNR.DepthInverted: GAME follows native NR's evaluate flag (default false), or DLSS's create flag on ordinary DLSS routes.
// No effect in NR 310.8 (tools/nrspike's e8).
enum class DepthDirection : uint32_t {
  GAME = 0u,
  NORMAL = 1u,
  INVERTED = 2u,
};

// What Uplift replays after recording on a game list.
enum class StateRestore : uint32_t {
  FULL = 0u,
  MINIMAL = 1u,  // the descriptor heaps and root signature only
};

enum class NgxHooksMode : uint32_t {
  AUTO = 0u,
  OFF = 1u,  // safe mode, from the next game start: only the Present path exists
};

// One mode shared by the panel and the NativeNrMode INI choice.
enum class NativeNrMode : uint8_t {
  OFF,
  PARAMETERS,  // drive the game's own NR handle with Uplift's controls
  AFTER,       // run Uplift immediately after the game-owned NR evaluate
  REPLACE,     // run Uplift at the native NR call site and skip it on success
};

[[nodiscard]] constexpr bool UsesNativeNrRouting(NativeNrMode mode) {
  return mode != NativeNrMode::OFF;
}

enum class ForeignNrMode : uint32_t {
  YIELD = 0u,    // stand down while another NR producer runs
  OBSERVE = 1u,  // keep running, and log it
};

// Where NR at Present runs on a 64-bit Vulkan game. Native runs on the game's own VkDevice when it can (else Direct3D 12,
// and the card says why); Direct3D 12 always uses the private Direct3D 12 device (the bridge). The chain goes on to Uplift's helper
// process when Direct3D 12 cannot run either; Helper starts there. NGX's device additions are made only when this is Native at AddonInit.
enum class VulkanNrMode : uint32_t {
  NATIVE = 0u,
  DIRECT3D_12 = 1u,
  HELPER = 2u,
};

// Forwards DLSSNR.UICorrection on the Present path only, when On.
enum class UiCorrection : uint32_t {
  // Keep the persisted IDs; legacy Auto (0) loads as Off.
  OFF = 1u,
  ON = 2u,
};

// Smooth adapts at AdaptBrighterStops/AdaptDarkerStops; Off applies the target every frame.
enum class ExposureAdapt : uint32_t {
  OFF = 0u,
  SMOOTH = 1u,
};

enum class Language : uint32_t { ENGLISH = 0u, SIMPLIFIED_CHINESE = 1u };

// Split chain: pass n >= 2's "Runs at", in stored-index order. SAME runs it where the pass before it runs.
enum class PassStage : uint32_t {
  SAME = 0u,
  BEFORE_UPSCALING = 1u,
  AFTER_DLSS = 2u,
  PRESENT = 3u,
};

// Pass n >= 2's own settings, used only while it does not follow pass 1. `stage` and `preset` apply either way.
struct PassSettings {
  bool follow_pass1 = true;
  float intensity = 1.f;
  uint32_t style = 0u;
  float local_tone = 1.f;
  float local_structure = 1.f;
  float skin_structure = 1.f;
  bool auto_mask = true;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  PassStage stage = PassStage::SAME;
  uint32_t preset = 0u;  // 0 = inherit Setup; 1 = Legacy; 2 = Small FP8
  friend bool operator==(const PassSettings&, const PassSettings&) = default;
};

// Every setting persisted in ReShade.ini [Uplift], with their defaults.
// ui/settings_schema.cpp describes each field once; load, save, sanitising and the overlay read it.
struct Settings {
  Language language = Language::SIMPLIFIED_CHINESE;
  bool enabled = false;
  uint32_t enable_key = 0x76u;                   // VK_F7: switches NR on and off; 0 = no hotkey
  uint32_t panel_key = 0x2Du;                    // VK_INSERT: opens this panel; ReShade's own panel keeps Home
  uint32_t reflex_fps_cap_key = 0u;               // unbound by default
  float intensity = 1.f;     // slider 0-1; typed values up to 10 pass through
  uint32_t style = 0u;       // 0-2 = Model A/B/C
  float local_structure = 1.f;
  float local_tone = 1.f;
  bool auto_mask = true;
  float skin_structure = 1.f;  // SKIN_SAME_AS_STRUCTURE or 0-2
  // Keep faces: pass 1 runs a second time with the Character mask on and Skin structure at `face_protection`; on characters only the part
  // of NR's change broader than `lighting_scale` (% of the image height) is kept from the user's own run.
  bool keep_faces = false;
  float face_protection = 0.f;
  float lighting_scale = 2.5f;
  bool show_face_mask = false;  // Advanced: tints what Keep faces protects, for tuning
  look::FacesTuning face_tuning;  // the mask's Advanced rows (FaceMaskThreshold ... FaceEdgeFalloff)
  uint32_t pass_count = 1u;
  color::Encoding encoding = color::Encoding::AUTO;
  float diffuse_white_nits = 0.f;  // 0 = automatic for the encoding, else 48-500
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  uint32_t preset = 1u;       // 310.9.16: 1 = legacy, 2 = small FP8; ignored by 310.8
  uint32_t mask_blend_mode = 1u;  // DLSSNR.MaskBlendMode, experimental values 0..3
  uint32_t performance = 3u;      // hidden legacy creation option, forwarded as PerfQualityValue = value - 1
  float grace_seconds = 5.f;
  uint32_t budget_margin_mb = 0u;  // 0 = automatic: 512 MiB
  nr::VramCheck vram_check = nr::VramCheck::CAREFUL;
  bool auto_resume = true;
  bool show_nv_indicator = false;
  nr::LogLevel log_level = nr::LogLevel::INFO;
  std::string snippet_path;  // UTF-8; empty = next to the add-on, then the game folder
  PlacementSource source = PlacementSource::AUTO;
  MotionVectorSource motion_vectors = MotionVectorSource::AUTO;
  std::array<DlssPresetOverride, static_cast<size_t>(DlssPresetMode::COUNT)> dlss_presets = {};
  // The render scale override (2026-10-25, addon/dlss_ratio.hpp): each mode's render size as percent of
  // the output, 100 = the game's choice. Applied at the game's next OptimalSettings query.
  std::array<uint32_t, static_cast<size_t>(DlssPresetMode::COUNT)> dlss_render_scale {100u, 100u, 100u, 100u, 100u, 100u};
  // The Ray Reconstruction render preset (the swap writes the RR keys for an RR feature). One choice
  // for every mode: RR's default model does not vary by mode (all modes default to F/RR2).
  RrPresetOverride rr_preset = RrPresetOverride::GAME;

  // The DLSS-FG model preset (addon/fg_preset.hpp): applied through the driver-setting read filter.
  FgPresetOverride fg_preset = FgPresetOverride::GAME;
  // The FG multiplier and Dynamic MFG (addon/sl_fg_hooks.hpp) and the Reflex override
  // (addon/reflex_override.hpp); each applies live on the game's next relevant call.
  FgMultiplierOverride fg_multiplier = FgMultiplierOverride::GAME;
  bool add_frame_generation = false;
  uint32_t smooth_motion_mode = 0u; // Driver / Off / On; DX11, DX12 and Vulkan.
  bool dynamic_mfg = false;
  uint32_t dynamic_mfg_target_fps = 0u;  // 0 = the display's refresh rate
  // The XMX mode (src/xmx/): let XeFG's own context generate inside DLSS-G's EvaluateFeature,
  // through the ported multi-frame model, while NGX keeps owning presentation. Off by default; the
  // switch is live either way, and the core's own generation is never patched.
  bool xmx_generator = false;
  ReflexOverride reflex_mode = ReflexOverride::GAME;
  bool reflex_fps_cap_enabled = true;  // preserve an existing nonzero cap when loading older configs
  uint32_t reflex_fps_cap = 0u;  // 0 = no cap; an output-FPS cap submitted through Reflex
  uint32_t EffectiveReflexFpsCap() const { return reflex_fps_cap_enabled ? reflex_fps_cap : 0u; }
  enum class FgPresent : uint8_t { OFF, AFTER, BEFORE };
  FgPresent fg_present = sizeof(void*) == 8 ? FgPresent::BEFORE : FgPresent::OFF;
  enum class FgMotion : uint8_t { SELECT, OFF, DLSS };
  FgMotion before_fg_motion = FgMotion::SELECT;
  bool allow_cross_queue_passes = false;
  bool hide_hudless = true;  // HideHudless: Before FG hides the game's HUD-less image from DLSS-G when NR cannot use it
  float motion_scale_x = 1.f;  // multiplies DLSSNR.MVecScaleX; negative flips the axis
  float motion_scale_y = 1.f;
  DepthDirection depth_direction = DepthDirection::GAME;
  bool chained_history = true;  // off resets passes 2+ every frame (a diagnostic)
  StateRestore state_restore = StateRestore::FULL;
  NgxHooksMode ngx_hooks = NgxHooksMode::AUTO;
  ForeignNrMode foreign_nr = ForeignNrMode::YIELD;
  NativeNrMode native_nr_mode = NativeNrMode::OFF;
  VulkanNrMode vulkan_nr = VulkanNrMode::NATIVE;  // Plan 19
  ResolutionMode resolution_mode = ResolutionMode::FULL;  // user ruling: Full by default
  float resolution_scale = 100.f;                         // Custom: % of the output's width, 25-100
  // Anamorphic (2026-10-29): Custom may scale the two axes apart, so a smaller width buys pixels the height
  // keeps (0.65 x 0.85 costs what a uniform 0.74 does, with the vertical axis near native). Off by default:
  // the height follows the width, which is every build before this one.
  bool resolution_asymmetric = false;
  float resolution_scale_y = 100.f;  // Custom: % of the output's height while resolution_asymmetric, 25-100
  color::Upsampling upsampling = color::Upsampling::EDGE_AWARE;
  // Foveated edge scaling (2026-10-21): NR's work grid keeps the centre of the output at full density and falls off toward the edges. The centre's width is a
  // share of the output's width, its height and both fall-offs shares of the output's height (whole per cent, the UI's sliders); `edge` is the density the
  // fall-off reaches (whole per cent, 25-100, where 100 is off). The two fall-offs are separate: the vertical one is the one a screen's aspect cuts short.
  bool foveation = false;
  uint32_t foveation_width = 55;     // % of the output's width
  uint32_t foveation_height = 55;    // % of the output's height
  uint32_t foveation_falloff_x = 28;  // left/right sides, % of the output's height
  uint32_t foveation_falloff_y = 15;  // top/bottom sides, % of the output's height: short enough that the vertical ramp reaches the edge density
  uint32_t foveation_edge_x = 50;  // density at the left/right edges
  uint32_t foveation_edge_y = 50;  // density at the top/bottom edges
  // Split chain (2026-10-10): a later stage group's size (its first pass is not pass 1), keyed by stage; pass 1's group uses Resolution above. Before
  // upscaling is always the first stage, so it has none.
  ResolutionMode resolution_mode_after_dlss = ResolutionMode::FULL;
  float resolution_scale_after_dlss = 100.f;
  ResolutionMode resolution_mode_present = ResolutionMode::FULL;
  float resolution_scale_present = 100.f;
  // Split chain: Keep faces also protects a later stage group (its first pass runs twice). Pass 1's group is protected whenever
  // Keep faces is on.
  bool keep_faces_after_dlss = false;
  bool keep_faces_present = false;
  bool pre_upscale = false;  // Before upscaling (pre-SR), off by default
  std::array<PassSettings, MAX_PASSES - 1u> passes = {};  // passes 2..10
  look::LookSettings look;                                // Shape result and its rows
  UiCorrection ui_correction = UiCorrection::OFF;
  color::InputExposure input_exposure = color::DEFAULT_INPUT_EXPOSURE;
  float auto_exposure_blend = color::DEFAULT_AUTO_EXPOSURE_BLEND;  // 0 the game's, 1 the meter's
  ExposureAdapt exposure_adapt = ExposureAdapt::SMOOTH;
  float adapt_brighter_stops = color::DEFAULT_ADAPT_BRIGHTER;
  float adapt_darker_stops = color::DEFAULT_ADAPT_DARKER;
  float linear_unit_nits = 0.f;  // 0 = automatic
  color::Primaries source_primaries = color::Primaries::AUTO;
  color::NeuralTransfer neural_transfer = color::NeuralTransfer::BOUNDED_RATIO;
  float chroma_clamp = 0.f;
  bool near_black_guard = false;
  bool dlss_placement_blocked = false;       // hidden: the device-removal latch
  bool auto_retry = true;                    // retry a failed session on the backoff
  // These settings can also be turned off manually. Remember which ones Uplift disabled after a failed start.
  static constexpr uint32_t LATCH_D3D9EX = 1u, LATCH_VK_DEVICE = 2u, LATCH_VK_NGX = 4u;
  uint32_t startup_latches = 0u;
  bool use_d3d9ex = false;                   // ask ReShade for a Direct3D 9Ex device (Direct3D 9 games, 32- and 64-bit)
  bool adjust_vulkan_devices = true;         // hidden; 0 keeps the vkCreateDevice hook recording devices but adding nothing
  bool adjust_vulkan_devices_for_ngx = true;  // hidden; 0 keeps NGX's extensions and bufferDeviceAddress off the game's device (64-bit)
  bool vulkan_native_nr = true;  // hidden; 0 keeps NR at Present off the native route (Uplift's latch after a crash or a device loss)
  uint32_t diagnostic_remove_device = 0u;    // hidden, diagnostic only (DiagnosticRemoveDevice); 0 = off

  friend bool operator==(const Settings&, const Settings&) = default;
};

// Present reads PlacementSource::PRESENT; Before upscaling reads PreUpscale on;
// After DLSS is the fallback, so it also reads a legacy PlacementSource::DLSS (the dropped strict "wait for
// DLSS" choice) as itself.
// With `explicit_dlss` (a Vulkan device), Auto stays at Present, so it reads as Present, and the DLSS picks are
// PlacementSource::DLSS (Before upscaling with PreUpscale on).
[[nodiscard]] SourcePick SourcePickOf(const Settings& settings, bool explicit_dlss = false);
// Writes the toggle's (PlacementSource, PreUpscale) pair. Any click -- Present or After DLSS included --
// rewrites a legacy PlacementSource::DLSS back to Auto. With `explicit_dlss` the DLSS picks write
// PlacementSource::DLSS and Present writes Auto (the default, which stays at Present on Vulkan).
void SetSourcePick(Settings* settings, SourcePick pick, bool explicit_dlss = false);
// Off and Launchpad read their own MotionVectorSource; DLSS is the fallback, so it
// also reads a legacy MotionVectorSource::DLSS (strict, never Launchpad) as itself.
[[nodiscard]] MotionPick MotionPickOf(const Settings& settings);
// Writes the toggle's MotionVectorSource. Any click rewrites a legacy MotionVectorSource::DLSS to Auto.
void SetMotionPick(Settings* settings, MotionPick pick);

// Whether Custom's two axes are apart on this frame: the switch only counts under Resolution = Custom, as
// StageLayoutTarget reads it.
[[nodiscard]] inline bool AsymmetricAxes(const Settings& settings) {
  return settings.resolution_mode == ResolutionMode::CUSTOM && settings.resolution_asymmetric;
}

struct SessionOptions {
  bool enabled = false;
  uint32_t pass_count = 1u;
  std::array<uint32_t, MAX_PASSES> presets = {};
  uint32_t performance = 3u;
  std::chrono::milliseconds grace{5000};
  bool auto_resume = true;
  std::optional<uint64_t> margin_override_bytes;
  nr::VramCheck vram_check = nr::VramCheck::CAREFUL;
  bool auto_retry = true;
  friend bool operator==(const SessionOptions&, const SessionOptions&) = default;
};

// The [Uplift] section of a config file; the add-on binds it to ReShade's config API.
class ConfigStore {
 public:
  virtual ~ConfigStore() = default;
  [[nodiscard]] virtual std::optional<std::string> Get(std::string_view key) const = 0;
  virtual void Set(std::string_view key, std::string_view value) = 0;
};

// The boolean forms ReShade's config API and this file use ("1"/"true", "0"/"false"); nullopt for
// anything else, including an empty string. Shared by `LoadSettings` and a caller that wants a
// single boolean key without loading the rest of the section (the add-on's `Enabled` poll).
[[nodiscard]] std::optional<bool> ParseBoolSetting(std::string_view text);

// Missing keys keep their defaults. An unreadable, non-finite or out-of-range value keeps its default
// and adds one line to `warnings`. Unknown keys are ignored; values are not migrated.
[[nodiscard]] Settings LoadSettings(const ConfigStore& store, std::vector<std::string>* warnings);
void SaveSettings(const Settings& settings, ConfigStore* store);
// After an overlay edit: a non-finite value returns to its default, a number is clamped into its
// range (a documented special value such as 0 = automatic is kept), an unknown combo index or key
// code returns to its default.
[[nodiscard]] Settings Sanitized(Settings settings);
[[nodiscard]] nr::Controls ToControls(const Settings& settings);
[[nodiscard]] std::optional<nr::Controls> NativeNrParameterOverrides(const Settings& settings);
[[nodiscard]] SessionOptions ToSessionOptions(const Settings& settings);

// Re-reads `Enabled` at most once per period, so a tool that writes [Uplift] Enabled through
// ReShade's config API toggles NR (used by the end-to-end test).
class EnabledPoller {
 public:
  explicit EnabledPoller(std::chrono::milliseconds period = std::chrono::seconds(1)) : period_(period) {}
  // The config value when it differs from the last value seen, else nullopt.
  std::optional<bool> Poll(std::chrono::steady_clock::time_point now, const std::function<std::optional<bool>()>& read);
  // Records a value the add-on applied itself (loaded, UI, hotkey), so it is not reported back.
  void Seen(bool value) { last_seen_ = value; }

 private:
  std::chrono::milliseconds period_;
  std::optional<std::chrono::steady_clock::time_point> last_poll_;
  std::optional<bool> last_seen_;
};

}  // namespace uplift::ui
