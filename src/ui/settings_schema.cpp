#include "ui/settings_schema.hpp"
#include "nr/types.hpp"
#include "nvfp4/NrNvfp4.h"
#include "ui/settings.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <type_traits>
#include <utility>
#include <vector>

namespace uplift::ui {
namespace {

constexpr std::array<std::string_view, 3> MODELS = {"Style A", "Style B", "Style C"};
constexpr std::array<std::string_view, 8> NR_NETWORKS = {
    "Default", "A: Legacy", "B: Small FP8", "NVFP4: Original", "NVFP4: 2x in one", "NVFP4: 3x in one",
    "FP8: 2x in one", "FP8: 3x in one"};
constexpr auto PASS_NETWORKS = [] {
  auto choices = NR_NETWORKS;
  choices[0] = "Same as pass 1";
  return choices;
}();
namespace nvfp4 = DlssNr::Nvfp4;
constexpr std::array<uint32_t, 8> NETWORK_PRESET_VALUES = {
    0u, 1u, 2u, nvfp4::ModelANvfp4, nvfp4::ModelTwoDouble4k, nvfp4::ModelTwoTriple4k,
    nvfp4::ModelFp8Double4k, nvfp4::ModelFp8Triple4k};
static_assert(NR_NETWORKS.size() == NETWORK_PRESET_VALUES.size());

double NetworkPresetIndex(uint32_t preset) {
  const auto it = std::find(NETWORK_PRESET_VALUES.begin(), NETWORK_PRESET_VALUES.end(), preset);
  return static_cast<double>(it == NETWORK_PRESET_VALUES.end() ? 0u : std::distance(NETWORK_PRESET_VALUES.begin(), it));
}

uint32_t NetworkPresetValue(double index) {
  const size_t i = static_cast<size_t>(index);
  return (i < NETWORK_PRESET_VALUES.size() ? NETWORK_PRESET_VALUES[i] : 0u);
}

constexpr std::array<std::string_view, 3> SOURCES = {"Auto", "After DLSS", "Present"};
constexpr std::array<std::string_view, 5> MOTION_VECTORS = {"Auto", "DLSS", "Launchpad", "None", "Lumenite"};  // stored-index order (Setup shows Lumenite after Launchpad)
constexpr std::array<std::string_view, 5> PRESETS = {"Game", "J", "K", "L", "M"};
constexpr std::array<std::string_view, 4> FG_PRESETS = {"Game", "A", "B", "C"};
constexpr std::array<std::string_view, 3> SMOOTH_MOTION_MODES = {"Driver", "Off", "On"};
constexpr std::array<std::string_view, 7> FG_MULTIPLIERS = {"Game", "2x", "3x", "4x", "5x", "6x", "Off"};
constexpr std::array<std::string_view, 4> REFLEX_MODES = {"Game", "On", "Boost", "Off"};
constexpr std::array<std::string_view, 4> RR_PRESETS = {"Game", "D", "E", "F"};
constexpr std::array<std::string_view, 6> ENCODINGS = {"Auto", "Linear BT.709", "sRGB", "BT.2100 PQ", "scRGB", "scRGB-nl"};
constexpr std::array<std::string_view, 3> DEPTH_DIRECTIONS = {"Game", "Normal", "Inverted"};
constexpr std::array<std::string_view, 2> STATE_RESTORE_MODES = {"Full", "Minimal"};
constexpr std::array<std::string_view, 4> LOG_LEVELS = {"Error", "Warning", "Info", "Debug"};
constexpr std::array<std::string_view, 2> NGX_HOOK_MODES = {"Auto", "Off (safe mode)"};
constexpr std::array<std::string_view, 2> FOREIGN_NR_MODES = {"Yield", "Observe"};
constexpr std::array<std::string_view, 4> NATIVE_NR_MODES = {"Off", "Parameters", "After", "Replace"};
constexpr std::array<std::string_view, 3> VRAM_CHECKS = {"Careful", "Relaxed", "Off"};
constexpr std::array<std::string_view, 3> VULKAN_NR_MODES = {"Native", "Direct3D 12", "Helper"};
constexpr std::array<std::string_view, 6> RESOLUTION_MODES = {"Full", "Quality (67 %)", "Balanced (58 %)",
                                                              "Performance (50 %)", "Match game", "Custom"};
constexpr std::array<std::string_view, 3> BEFORE_FG_MOTION = {"Choose", "Off", "DLSS"};
constexpr std::array<std::string_view, 3> FG_PRESENT_MODES = {"Off", NR_STAGE_NAMES[3], NR_STAGE_NAMES[2]};
constexpr std::array<std::string_view, 2> UPSAMPLING_MODES = {"Classic", "Edge-aware"};
// Split chain: a pass's Runs at after its first choice, "Same as pass n-1" (PassStageChoices), in stored-index order.
constexpr std::array<std::string_view, 3> PASS_STAGES = {NR_STAGE_NAMES[0], NR_STAGE_NAMES[1], NR_STAGE_NAMES[3]};
constexpr std::array<std::string_view, 2> UI_CORRECTION_MODES = {"Off", "On"};
constexpr std::array<std::string_view, 3> STABILIZE_MODES = {"Off", "Static", "Motion"};
constexpr std::array<std::string_view, 4> INPUT_EXPOSURES = {"Auto", "Game", "Metered", "Manual"};
constexpr std::array<std::string_view, 2> ADAPT_MODES = {"Off", "Smooth"};
constexpr std::array<std::string_view, 4> PRIMARIES = {"Auto", "BT.709", "BT.2020", "AP1 (ACEScg)"};
constexpr std::array<std::string_view, 2> NEURAL_TRANSFERS = {"Bounded ratio", "Consistent"};

constexpr std::string_view FG_MULTIPLIER_TOOLTIP =
    "The frame-generation multiplier, forced through the game's own DLSS-G options (Streamline games). Applies live at the game's next "
    "frame-generation settings call -- toggle frame generation off/on to apply it immediately. Game keeps the game's choice. Off disables "
    "the Streamline backend; with UI correction On and the game's own FG request still enabled, Uplift routes through Before Framegen and uses available HUD inputs.";

constexpr std::string_view DYNAMIC_MFG_TOOLTIP =
    "Hands multiplier selection to NVIDIA's Dynamic MFG (DLSS-G 4.5): the provider picks the per-scene multiplier and owns pacing. Needs "
    "Direct3D 12 and the release-supported Streamline (2.14.1/2.14.16) with DLSS-G (310.9.1/310.9.16); otherwise it stays off and the "
    "fixed multiplier above applies. Takes priority over the fixed multiplier while active.";

constexpr std::string_view XMX_GENERATOR_TOOLTIP =
    "XMX: Intel's XeFG generates the frames for DLSS-G, on every GPU, through the ported multi-frame model while NVIDIA's NGX keeps owning "
    "presentation. It needs libxess_fg.dll 1.3.1.78 and libxell.dll beside the add-on. Applies live on the next DLSS-G evaluation; turning it "
    "off restores NVIDIA's generation. If XMX cannot handle an evaluation, it falls back to NVIDIA's generator. Works with Add frame generation: enable both to use XMX in DLSS SR/RR games.";

constexpr std::string_view REFLEX_MODE_TOOLTIP =
    "NVIDIA Reflex, rewritten into the game's own latency calls: On is low latency, Boost also forces maximum GPU clocks, Off disables the "
    "latency wait (frame generation keeps working). The game's own frame-rate limit is never relaxed. Game keeps the game's/driver's mode.";

// AutoExposureBlend is stored 0..1 and shown as 0-100 %.
constexpr double AUTO_EXPOSURE_BLEND_DISPLAY_SCALE = 100.0;

using setting_flags::APPLY_ON_RELEASE;
using setting_flags::BOOKKEEPING;

using setting_flags::KEEP_FACES_HERE;
using setting_flags::KEEP_FACES_OWN;
using setting_flags::KEEP_FACES_ROW;
using setting_flags::KEEP_FACES_TUNING;
using setting_flags::NEXT_START;
using setting_flags::NETWORK_PRESET;
using setting_flags::PASS_STAGE;
using setting_flags::PASS_SWITCH;
using setting_flags::SLIDER_ALWAYS_CLAMP;
using setting_flags::SLIDER_RANGE_ONLY;
using setting_flags::COALESCE_DRAG;

template <class Enum>
double Index(Enum value) {
  return static_cast<double>(static_cast<uint32_t>(value));
}

template <class Enum>
Enum FromIndex(double value) {
  return static_cast<Enum>(static_cast<uint32_t>(value));
}

double Flag(bool value) {
  return (value ? 1.0 : 0.0);
}

// The rows' `hidden` conditions: each is true while the choice that makes its row matter has not been made.

bool StabilizeOff(const Settings& s) {
  return s.look.stabilize == look::StabilizeMode::OFF;
}

// The Adaptation rows matter wherever the meter can be used: Metered, and Auto, which meters when the game's exposure is missing, broken or blended.
bool ExposureAdaptationHidden(const Settings& s) {
  return (s.input_exposure != color::InputExposure::AUTO && s.input_exposure != color::InputExposure::METERED);
}

bool ExposureRatesHidden(const Settings& s) {
  return ExposureAdaptationHidden(s) || s.exposure_adapt == ExposureAdapt::OFF;
}

bool AutoExposureBlendHidden(const Settings& s) {
  return s.input_exposure != color::InputExposure::AUTO;
}

bool ResolutionScaleNotCustom(const Settings& s) {
  return s.resolution_mode != ResolutionMode::CUSTOM;
}

bool ResolutionScaleAfterDlssNotCustom(const Settings& s) {
  return s.resolution_mode_after_dlss != ResolutionMode::CUSTOM;
}

bool ResolutionScalePresentNotCustom(const Settings& s) {
  return s.resolution_mode_present != ResolutionMode::CUSTOM;
}

bool KeepFacesOff(const Settings& s) {
  return !s.keep_faces;
}

// The fill's radius and tolerance are also the Keep faces mask's tuning.
bool KeepFacesOrFillOff(const Settings& s) {
  return (!s.keep_faces || !s.face_tuning.fill_skin);
}

// HUD-less: hiding the HUD-less image matters only while NR runs before or after frame generation.
bool HideHudlessUnused(const Settings& s) {
  return s.fg_present == Settings::FgPresent::OFF
      && !(s.fg_multiplier == FgMultiplierOverride::OFF && s.ui_correction == UiCorrection::ON);
}

// The Before frame generation motion choice is shown only while that placement is on and the motion is Launchpad's or Lumenite's.
bool BeforeFGMotionUnused(const Settings& s) {
  return ((s.fg_present != Settings::FgPresent::BEFORE
           && !(s.fg_multiplier == FgMultiplierOverride::OFF && s.ui_correction == UiCorrection::ON))
          || (s.motion_vectors != MotionVectorSource::LAUNCHPAD && s.motion_vectors != MotionVectorSource::LUMENITE));
}

constexpr std::string_view PRESET_TOOLTIP =
    "The DLSS render preset for this quality mode (J-M). Switches live in game: Uplift evaluates its own DLSS feature with the chosen "
    "preset, and each switch briefly hitches while DLSS loads the model. Game keeps the game's choice.";

constexpr std::string_view RENDER_SCALE_TOOLTIP =
    "This quality mode's render size as a percent of the output (e.g. Ultra Performance at 40 instead of its 33). Applied by answering the "
    "game's DLSS size queries, so it lands when the game next re-queries: a quality-mode flip or a resolution change, a restart if it never "
    "does. Some games that never rebuild to the answer go black -- if the screen blacks, flip the quality mode once to recover. "
    "100 keeps the game's own choice.";

template <DlssPresetMode Mode>
constexpr SettingDescriptor DlssPresetRow(std::string_view key, std::string_view label) {
  constexpr size_t slot = static_cast<size_t>(Mode);
  static_assert(slot < static_cast<size_t>(DlssPresetMode::COUNT));
  return {
      .key = key,
      .kind = SettingKind::CHOICE,
      .section = SettingSection::DLSS_REFLEX,
      .label = label,
      .tooltip = PRESET_TOOLTIP,
      .choices = PRESETS,
      .get = [](const Settings& s) { return Index(s.dlss_presets[slot]); },
      .set = [](Settings& s, double v) { s.dlss_presets[slot] = FromIndex<DlssPresetOverride>(v); },
  };
}

template <DlssPresetMode Mode>
constexpr SettingDescriptor DlssRenderScaleRow(std::string_view key, std::string_view label) {
  constexpr size_t slot = static_cast<size_t>(Mode);
  static_assert(slot < static_cast<size_t>(DlssPresetMode::COUNT));
  return {
      .key = key,
      .kind = SettingKind::UINT,
      .section = SettingSection::DLSS_REFLEX,
      .label = label,
      .tooltip = RENDER_SCALE_TOOLTIP,
      .min = 33.0,
      .max = 100.0,
      .flags = APPLY_ON_RELEASE,
      .get = [](const Settings& s) { return static_cast<double>(s.dlss_render_scale[slot]); },
      .set = [](Settings& s, double v) { s.dlss_render_scale[slot] = static_cast<uint32_t>(v); },
  };
}

constexpr std::string_view FG_PRESET_TOOLTIP =
    "The DLSS Frame Generation model preset (A/B/C; C is 310.9.16+'s lighter performance mode, older runtimes ignore it). Applied through the "
    "game's driver-settings read, which also beats a NVIDIA App frame-generation override. The provider caches the model at its first FG feature, "
    "so a change in a Streamline game is applied live: Uplift turns frame generation off for one frame, lets the provider drop the cached model, "
    "and turns the game's own request back on -- expect a short hitch while the new model loads. In a game without Streamline, or with an add-on "
    "that owns the FG pipeline (MFG-Unlocker and the like), a change needs a restart.";

constexpr std::string_view RR_PRESET_TOOLTIP =
    "The Ray Reconstruction render preset, applied to every quality mode: D is the transformer, E the latest transformer (a game using the DoF "
    "guide needs it), F the RR2 default. Switches live in game, like the SR presets -- Uplift evaluates its own Ray Reconstruction feature with the "
    "chosen preset. Game keeps the game's choice.";

constexpr std::array<std::string_view, 2> LANGUAGES = {"English", "简体中文"};

const auto BASE_ROWS = std::to_array<SettingDescriptor>({
    {
        .key = "Language",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::HIDDEN,
        .label = "Language",
        .tooltip = "English / Simplified Chinese",
        .choices = LANGUAGES,
        .get = [](const Settings& s) { return Index(s.language); },
        .set = [](Settings& s, double v) { s.language = FromIndex<Language>(v); },
    },
    {
        .key = ENABLED_KEY,
        .kind = SettingKind::BOOL,
        .section = SettingSection::TOP,
        .label = "Enable",
        .tooltip = "Runs DLSS-NR. Switching it off returns all of NR's video memory after the grace period.",
        .get = [](const Settings& s) { return Flag(s.enabled); },
        .set = [](Settings& s, double v) { s.enabled = (v != 0.0); },
    },
    {
        .key = "EnableKey",
        .kind = SettingKind::KEY,
        .section = SettingSection::HOTKEYS,
        .label = "NR hotkey",
        .tooltip = "Toggles Enable. Click, then press a key; right-click clears it.",
        .min = 0.0,
        .max = 255.0,
        .get = [](const Settings& s) { return static_cast<double>(s.enable_key); },
        .set = [](Settings& s, double v) { s.enable_key = static_cast<uint32_t>(v); },
    },
    {
        .key = "PanelKey",
        .kind = SettingKind::KEY,
        .section = SettingSection::HOTKEYS,
        .label = "Panel hotkey",
        .tooltip = "Opens this panel; ReShade's own panel keeps its own key. Click, then press a key; right-click clears it.",
        .min = 0.0,
        .max = 255.0,
        .get = [](const Settings& s) { return static_cast<double>(s.panel_key); },
        .set = [](Settings& s, double v) { s.panel_key = static_cast<uint32_t>(v); },
    },
    {
        .key = "ReflexFpsCapKey",
        .kind = SettingKind::KEY,
        .section = SettingSection::HOTKEYS,
        .label = "Reflex FPS cap hotkey",
        .tooltip = "Toggles Uplift's Reflex FPS cap without changing the target FPS or Reflex mode.",
        .min = 0.0,
        .max = 255.0,
        .get = [](const Settings& s) { return static_cast<double>(s.reflex_fps_cap_key); },
        .set = [](Settings& s, double v) { s.reflex_fps_cap_key = static_cast<uint32_t>(v); },
    },
    {
        .key = "ResolutionMode",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::PLACEMENT,
        .label = "Resolution",
        .tooltip = "The size NR works at. Smaller sizes cost less GPU time and video memory. Match game uses DLSS render size. "
                   "The minimum NR size is " UPLIFT_NR_FLOOR_TEXT ". Smaller inputs are mirror-padded before upscaling; other stages skip them.",
        .choices = RESOLUTION_MODES,
        .get = [](const Settings& s) { return Index(s.resolution_mode); },
        .set = [](Settings& s, double v) { s.resolution_mode = FromIndex<ResolutionMode>(v); },
    },
    {
        .key = "Intensity",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LOOK,
        .label = "Intensity",
        .tooltip = "How strongly NR changes the image, from 0 (off) to 1 (full). NR itself caps this at 1. Use edit strength in shape.",
        .min = 0.0,
        .max = 10.0,
        .ui_max = 1.0,
        .flags = SLIDER_RANGE_ONLY,
        .get = [](const Settings& s) { return static_cast<double>(s.intensity); },
        .set = [](Settings& s, double v) { s.intensity = static_cast<float>(v); },
    },
    {
        .key = "Style",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::LOOK,
        .label = "Style",
        .tooltip = "Processing style A/B/C (0/1/2), separate from pass 1's network preset. A change restarts NR's temporal history.",
        .choices = MODELS,
        .get = [](const Settings& s) { return static_cast<double>(s.style); },
        .set = [](Settings& s, double v) { s.style = static_cast<uint32_t>(v); },
    },
    {
        .key = "LocalStructure",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LOOK,
        .label = "Structure",
        .tooltip = "Fine structure NR adds. A change restarts NR's temporal history.",
        .min = 0.0,
        .max = 10.0,
        .ui_max = 2.0,
        .flags = SLIDER_RANGE_ONLY | COALESCE_DRAG,
        .get = [](const Settings& s) { return static_cast<double>(s.local_structure); },
        .set = [](Settings& s, double v) { s.local_structure = static_cast<float>(v); },
    },
    {
        .key = "LocalTone",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LOOK,
        .label = "Local tone",
        .tooltip = "Local contrast NR adds. A change restarts NR's temporal history.",
        .min = 0.0,
        .max = 10.0,
        .ui_max = 2.0,
        .flags = SLIDER_RANGE_ONLY | COALESCE_DRAG,
        .get = [](const Settings& s) { return static_cast<double>(s.local_tone); },
        .set = [](Settings& s, double v) { s.local_tone = static_cast<float>(v); },
    },
    {
        .key = "AutoMask",
        .kind = SettingKind::BOOL,
        .section = SettingSection::LOOK,
        .label = "Character mask",
        .tooltip = "Protects characters with NR's own mask. A change restarts NR's temporal history.",
        .get = [](const Settings& s) { return Flag(s.auto_mask); },
        .set = [](Settings& s, double v) { s.auto_mask = (v != 0.0); },
    },
    {
        .key = "SkinStructure",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LOOK,
        .label = "Skin structure",
        .tooltip = "Structure on skin; -1 follows Structure. A change restarts NR's temporal history.",
        .min = 0.0,
        .max = 10.0,
        .special = static_cast<double>(SKIN_SAME_AS_STRUCTURE),
        .ui_max = 2.0,
        .flags = SLIDER_RANGE_ONLY | COALESCE_DRAG,
        .get = [](const Settings& s) { return static_cast<double>(s.skin_structure); },
        .set = [](Settings& s, double v) { s.skin_structure = static_cast<float>(v); },
    },
    {
        .key = "KeepFaces",
        .kind = SettingKind::BOOL,
        .section = SettingSection::LOOK,
        .label = "Keep faces",
        .tooltip = "Keeps NR's lighting on characters but stops it reshaping their faces. Costs one more NR run per frame.",
        .flags = KEEP_FACES_ROW,
        .get = [](const Settings& s) { return Flag(s.keep_faces); },
        .set = [](Settings& s, double v) { s.keep_faces = (v != 0.0); },
    },
    {
        .key = "FaceProtection",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LOOK,
        .label = "Face protection",
        .tooltip = "How much of NR's fine structure faces still get: 0 leaves faces as the game drew them, 1 lets NR's structure through. "
                   "A change restarts the extra run's history.",
        .min = 0.0,
        .max = 1.0,
        .flags = KEEP_FACES_OWN | COALESCE_DRAG,
        .get = [](const Settings& s) { return static_cast<double>(s.face_protection); },
        .set = [](Settings& s, double v) { s.face_protection = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "LightingScale",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LOOK,
        .label = "Lighting scale (% of height)",
        .tooltip = "On characters, NR's change broader than this counts as lighting and is kept; anything finer is left out. Larger keeps only "
                   "the broadest lighting, smaller keeps more of NR's change on faces.",
        .min = 0.5,
        .max = 10.0,
        .flags = KEEP_FACES_OWN,
        .get = [](const Settings& s) { return static_cast<double>(s.lighting_scale); },
        .set = [](Settings& s, double v) { s.lighting_scale = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "MaskBlendMode",
        .kind = SettingKind::UINT,
        .section = SettingSection::LOOK,
        .label = "Native mask blend mode",
        .tooltip = "Experimental DLSSNR.MaskBlendMode for NR 310.9.16: 0 to 3, default 1. Each value's visual effect depends on the model and inputs. Only Uplift's own NR passes use this setting; native parameter overrides leave the game's mask mode unchanged.",
        .min = 0.0,
        .max = 3.0,
        .flags = COALESCE_DRAG,
        .get = [](const Settings& s) { return static_cast<double>(s.mask_blend_mode); },
        .set = [](Settings& s, double v) { s.mask_blend_mode = static_cast<uint32_t>(v); },
    },
    {
        .key = "UICorrection",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::HUD,
        .label = "UI correction",
        .tooltip = "On uses the game's HUD-less image and HUD opacity to preserve the HUD at Before Framegen or Present when the game provides usable inputs. Off does not force UI correction.",
        .choices = UI_CORRECTION_MODES,
        .get = [](const Settings& s) { return Flag(s.ui_correction == UiCorrection::ON); },
        .set = [](Settings& s, double v) { s.ui_correction = (v != 0.0 ? UiCorrection::ON : UiCorrection::OFF); },
    },
    {
        .key = "ShapeResult",
        .kind = SettingKind::BOOL,
        .section = SettingSection::RESULT,
        .label = "Shape result",
        .tooltip = "More detailed tweaking of shadows, highlights etc",
        .get = [](const Settings& s) { return Flag(s.look.enabled); },
        .set = [](Settings& s, double v) { s.look.enabled = (v != 0.0); },
    },
    {
        .key = "EditStrength",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Edit strength",
        .tooltip = "0 removes NR's change, 1 keeps it, 2 doubles it, in stops and in colour.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.edit_strength); },
        .set = [](Settings& s, double v) { s.look.shape.edit_strength = static_cast<float>(v); },
    },
    {
        .key = "Brighten",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Brightening",
        .tooltip = "How much of NR's brightening is kept.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.brighten); },
        .set = [](Settings& s, double v) { s.look.shape.brighten = static_cast<float>(v); },
    },
    {
        .key = "Darken",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Darkening",
        .tooltip = "How much of NR's darkening is kept, including the dark halos it can leave around bright objects.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.darken); },
        .set = [](Settings& s, double v) { s.look.shape.darken = static_cast<float>(v); },
    },
    {
        .key = "ResultColor",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Colour",
        .tooltip = "How far NR moves colours toward or away from grey; 0 keeps the game's saturation.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.color); },
        .set = [](Settings& s, double v) { s.look.shape.color = static_cast<float>(v); },
    },
    {
        .key = "HueShift",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Hue shift",
        .tooltip = "How far NR turns hues; 0 keeps the game's hues.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.hue); },
        .set = [](Settings& s, double v) { s.look.shape.hue = static_cast<float>(v); },
    },
    {
        .key = "Shadows",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Shadows",
        .tooltip = "Scales NR's change where the game's image is dark.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.shadows); },
        .set = [](Settings& s, double v) { s.look.shape.shadows = static_cast<float>(v); },
    },
    {
        .key = "Midtones",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Midtones",
        .tooltip = "Scales NR's change in the game's midtones.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.midtones); },
        .set = [](Settings& s, double v) { s.look.shape.midtones = static_cast<float>(v); },
    },
    {
        .key = "Highlights",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::RESULT,
        .label = "Highlights",
        .tooltip = "Scales NR's change where the game's image is bright.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.highlights); },
        .set = [](Settings& s, double v) { s.look.shape.highlights = static_cast<float>(v); },
    },
    {
        .key = "MaxBrighten",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Max brightening (stops)",
        .tooltip = "A soft cap on how far a pixel is brightened; 0 is no cap.",
        .min = 0.0,
        .max = 3.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.max_brighten); },
        .set = [](Settings& s, double v) { s.look.shape.max_brighten = static_cast<float>(v); },
    },
    {
        .key = "MaxDarken",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Max darkening (stops)",
        .tooltip = "A soft cap on how far a pixel is darkened; 0 is no cap.",
        .min = 0.0,
        .max = 3.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.max_darken); },
        .set = [](Settings& s, double v) { s.look.shape.max_darken = static_cast<float>(v); },
    },
    {
        .key = "MaxColorChange",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Max colour change",
        .tooltip = "A soft cap on colour movement, in normalised chroma; 0 is no cap.",
        .min = 0.0,
        .max = 0.5,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.max_color); },
        .set = [](Settings& s, double v) { s.look.shape.max_color = static_cast<float>(v); },
    },
    {
        .key = "LargeScaleTone",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Large-scale tone",
        .tooltip = "Scales NR's broad lighting change.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.tone); },
        .set = [](Settings& s, double v) { s.look.shape.tone = static_cast<float>(v); },
    },
    {
        .key = "FineDetail",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Fine detail",
        .tooltip = "Scales NR's small-scale change.",
        .min = 0.0,
        .max = 2.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.detail); },
        .set = [](Settings& s, double v) { s.look.shape.detail = static_cast<float>(v); },
    },
    {
        .key = "DetailRadius",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Detail radius (% of height)",
        .tooltip = "Where broad change ends and fine detail begins, as a share of the image height; also how far halo "
                   "suppression reaches. A change restarts the stabiliser.",
        .min = 0.25,
        .max = 10.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.look.detail_radius); },
        .set = [](Settings& s, double v) { s.look.detail_radius = static_cast<float>(v); },
    },
    {
        .key = "HaloSuppression",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Halo suppression",
        .tooltip = "Reduces the dark rings NR leaves next to bright objects. Even darkening across a surface, and "
                   "shadows beside dark objects, are left alone.",
        .min = 0.0,
        .max = 1.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.shape.halo); },
        .set = [](Settings& s, double v) { s.look.shape.halo = static_cast<float>(v); },
    },
    {
        .key = "Stabilize",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::LIMITS,
        .label = "Stabilise",
        .tooltip = "Smooths NR's broad change over time. Static suits still views; Motion follows the motion vectors. Both add a little "
                   "lag to lighting changes.",
        .choices = STABILIZE_MODES,
        .get = [](const Settings& s) { return Index(s.look.stabilize); },
        .set = [](Settings& s, double v) { s.look.stabilize = FromIndex<look::StabilizeMode>(v); },
    },
    {
        .key = "StabilizeMs",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::LIMITS,
        .label = "Stabilise time (ms)",
        .tooltip = "Longer is steadier but slower to follow lighting.",
        .min = 16.0,
        .max = 2000.0,
        .get = [](const Settings& s) { return static_cast<double>(s.look.stabilize_ms); },
        .set = [](Settings& s, double v) { s.look.stabilize_ms = static_cast<float>(v); },
        .hidden = StabilizeOff,
    },
    {
        .key = "StabilizeDetail",
        .kind = SettingKind::BOOL,
        .section = SettingSection::LIMITS,
        .label = "Stabilise detail",
        .tooltip = "Also smooths NR's small-scale change.",
        .get = [](const Settings& s) { return Flag(s.look.stabilize_detail); },
        .set = [](Settings& s, double v) { s.look.stabilize_detail = (v != 0.0); },
        .hidden = StabilizeOff,
    },
    {
        .key = "StabilizeChange",
        .kind = SettingKind::BOOL,
        .section = SettingSection::LIMITS,
        .label = "Stabilise NR's change",
        .tooltip = "Smooths the change NR itself makes, along the motion vectors, so a residue the network is unsure of stops shimmering. Real edits "
                   "still come through; the cost is a little lag on them.",
        .get = [](const Settings& s) { return Flag(s.look.stabilize_change); },
        .set = [](Settings& s, double v) { s.look.stabilize_change = (v != 0.0); },
    },
    {
        .key = "Source",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::PLACEMENT,
        .label = "NR stage",
        .tooltip = "Where NR runs. Auto: right after the game's DLSS once the game uses DLSS, else on the presented frame. "
                   "After DLSS needs ReShade 6.1 or newer. A change applies at once.",
        .choices = SOURCES,
        .get = [](const Settings& s) { return Index(s.source); },
        .set = [](Settings& s, double v) { s.source = FromIndex<PlacementSource>(v); },
    },
    {
        .key = "PreUpscale",
        .kind = SettingKind::BOOL,
        .section = SettingSection::PLACEMENT,
        .label = "Before upscaling (pre-SR)",
        .tooltip = "NR works on the game's render-resolution image, and the game's DLSS upscales the result. With Ray Reconstruction, NR "
                   "works on its input. Source images below " UPLIFT_NR_FLOOR_TEXT " skip NR.",
        .get = [](const Settings& s) { return Flag(s.pre_upscale); },
        .set = [](Settings& s, double v) { s.pre_upscale = (v != 0.0); },
    },
    {
        .key = "ResolutionScale",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::PLACEMENT,
        .label = "Custom scale",
        .tooltip = "The work size for Resolution = Custom, in percent of the output's width. Applies when the slider is released.",
        .min = 25.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE | SLIDER_RANGE_ONLY | SLIDER_ALWAYS_CLAMP,  // a share of the output: 100 % at most
        .get = [](const Settings& s) { return static_cast<double>(s.resolution_scale); },
        .set = [](Settings& s, double v) { s.resolution_scale = static_cast<float>(v); },
        .hidden = ResolutionScaleNotCustom,
    },
    {
        // Anamorphic (2026-10-29): Custom's two axes apart. The same pixel budget buys a smaller width and a
        // near-native height, which is what a scene's vertical detail (edges, text) notices most.
        .key = "ResolutionAsymmetric",
        .kind = SettingKind::BOOL,
        .section = SettingSection::PLACEMENT,
        .label = "Separate scales per axis",
        .tooltip = "Resolution = Custom scales width and height on their own axes. A smaller width with a height near 100 % costs "
                   "as much as one uniform scale between them, but keeps vertical detail -- edges and text -- closer to native. "
                   "Foveated edges can act beside it: its shares are carried onto whichever grid the axes land on.",
        .get = [](const Settings& s) { return Flag(s.resolution_asymmetric); },
        .set = [](Settings& s, double v) { s.resolution_asymmetric = (v != 0.0); },
    },
    {
        .key = "ResolutionScaleY",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::PLACEMENT,
        .label = "Custom scale Y",
        .tooltip = "The height's share of the output for Resolution = Custom while the scales are separate. At 100 the height stays native. "
                   "Applies when the slider is released.",
        .min = 25.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE | SLIDER_RANGE_ONLY,
        .get = [](const Settings& s) { return static_cast<double>(s.resolution_scale_y); },
        .set = [](Settings& s, double v) { s.resolution_scale_y = static_cast<float>(v); },
    },
    {
        .key = "Upsampling",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::PLACEMENT,
        .label = "Upsampling",
        .tooltip = "How NR's change returns to full size below Full. Edge-aware keeps it on the side of an edge where NR "
                   "made it; Classic is bilinear and slightly cheaper.",
        .choices = UPSAMPLING_MODES,
        .get = [](const Settings& s) { return Index(s.upsampling); },
        .set = [](Settings& s, double v) { s.upsampling = FromIndex<color::Upsampling>(v); },
    },
    {
        // Split chain: a later stage group's own size, keyed by stage so moving a boundary pass keeps each stage's size.
        .key = "ResolutionAfterDlss",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::PLACEMENT,
        .label = "Resolution at After DLSS",
        .tooltip = "The size NR works at for the passes at After DLSS. Pass 1's Resolution, above, sets pass 1's stage. Lower it if these "
                   "passes cost too much. A change restarts NR.",
        .choices = RESOLUTION_MODES,
        .get = [](const Settings& s) { return Index(s.resolution_mode_after_dlss); },
        .set = [](Settings& s, double v) { s.resolution_mode_after_dlss = FromIndex<ResolutionMode>(v); },
    },
    {
        .key = "ResolutionScaleAfterDlss",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::PLACEMENT,
        .label = "Custom scale at After DLSS",
        .tooltip = "The work size for Resolution at After DLSS = Custom, in percent of the output. Applies when the slider is released.",
        .min = 25.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE | SLIDER_RANGE_ONLY | SLIDER_ALWAYS_CLAMP,  // a share of the output: 100 % at most
        .get = [](const Settings& s) { return static_cast<double>(s.resolution_scale_after_dlss); },
        .set = [](Settings& s, double v) { s.resolution_scale_after_dlss = static_cast<float>(v); },
        .hidden = ResolutionScaleAfterDlssNotCustom,
    },
    {
        .key = "ResolutionPresent",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::PLACEMENT,
        .label = "Resolution at Present",
        .tooltip = "The size NR works at for the passes at Present. Pass 1's Resolution, above, sets pass 1's stage. Lower it if these "
                   "passes cost too much. A change restarts NR.",
        .choices = RESOLUTION_MODES,
        .get = [](const Settings& s) { return Index(s.resolution_mode_present); },
        .set = [](Settings& s, double v) { s.resolution_mode_present = FromIndex<ResolutionMode>(v); },
    },
    {
        .key = "ResolutionScalePresent",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::PLACEMENT,
        .label = "Custom scale at Present",
        .tooltip = "The work size for Resolution at Present = Custom, in percent of the output. Applies when the slider is released.",
        .min = 25.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE | SLIDER_RANGE_ONLY | SLIDER_ALWAYS_CLAMP,  // a share of the output: 100 % at most
        .get = [](const Settings& s) { return static_cast<double>(s.resolution_scale_present); },
        .set = [](Settings& s, double v) { s.resolution_scale_present = static_cast<float>(v); },
        .hidden = ResolutionScalePresentNotCustom,
    },
    {
        // Foveated edge scaling (2026-10-21): the work grid keeps the output's centre at full density and falls off toward the edges, so the edges cost fewer
        // NR pixels than the centre (and the guide resample they need). Every NR stage warps, before upscaling included.
        .key = "Foveation",
        .kind = SettingKind::BOOL,
        .section = SettingSection::PLACEMENT,
        .label = "Foveated edges",
        .tooltip = "NR works a grid that keeps the centre of the output at full density and falls off toward the edges: the edges cost fewer NR pixels, the centre "
                   "is unchanged. At every NR stage. A screen that cannot save at least 5 % of them stays uniform, and the four controls below are kept "
                   "to that share of the screen when the Resolution mode shrinks the grid.",
        .get = [](const Settings& s) { return Flag(s.foveation); },
        .set = [](Settings& s, double v) { s.foveation = (v != 0.0); },
    },
    {
        // Re-plans the grid; numeric edits only apply when the control is released.
        // Stored in per cent of the screen; FoveatedWorkPlan turns them into pixels.
        .key = "FoveationWidth",
        .kind = SettingKind::UINT,
        .section = SettingSection::PLACEMENT,
        .label = "Full-density centre width",
        .tooltip = "The centre's width as a share of the screen's width: this part of the image keeps NR's full density at any resolution. A centre wider than the "
                   "grid is clamped to it, which switches the scaling off.",
        .min = 5.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.foveation_width); },
        .set = [](Settings& s, double v) { s.foveation_width = static_cast<uint32_t>(v); },
    },
    {
        .key = "FoveationHeight",
        .kind = SettingKind::UINT,
        .section = SettingSection::PLACEMENT,
        .label = "Full-density centre height",
        .tooltip = "The centre's height as a share of the screen's height, as the width above. On a wide screen the height is usually what the centre can still "
                   "span.",
        .min = 5.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.foveation_height); },
        .set = [](Settings& s, double v) { s.foveation_height = static_cast<uint32_t>(v); },
    },
    {
        .key = "FoveationFalloffX",
        .kind = SettingKind::UINT,
        .section = SettingSection::PLACEMENT,
        .label = "Fall-off length X",
        .tooltip = "How far the density takes to fall from the centre to the edge value along the screen's width, as a share of the screen's height. Longer is "
                   "gentler and leaves the edges sharper; shorter saves more. A fall-off longer than the distance to the edge simply reaches the edge later.",
        .min = 0.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.foveation_falloff_x); },
        .set = [](Settings& s, double v) { s.foveation_falloff_x = static_cast<uint32_t>(v); },
    },
    {
        .key = "FoveationFalloffY",
        .kind = SettingKind::UINT,
        .section = SettingSection::PLACEMENT,
        .label = "Fall-off length Y",
        .tooltip = "The same fall-off along the screen's height, as a share of the screen's height. Shortening it alone is the usual win: a widescreen's aspect "
                   "gives the vertical ramp less room, so a long shared length never reaches the edge there.",
        .min = 0.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.foveation_falloff_y); },
        .set = [](Settings& s, double v) { s.foveation_falloff_y = static_cast<uint32_t>(v); },
    },
    {
        .key = "FoveationEdgeX",
        .kind = SettingKind::UINT,
        .section = SettingSection::PLACEMENT,
        .label = "Edge density X",
        .tooltip = "The NR density the horizontal fall-off reaches at the left/right edges. 100 % is off. 4K and ultrawide screens are happiest well below it.",
        .min = 25.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.foveation_edge_x); },
        .set = [](Settings& s, double v) { s.foveation_edge_x = static_cast<uint32_t>(v); },
    },
    {
        .key = "FoveationEdgeY",
        .kind = SettingKind::UINT,
        .section = SettingSection::PLACEMENT,
        .label = "Edge density Y",
        .tooltip = "The NR density the vertical fall-off reaches at the top/bottom edges; independent of X so a widescreen can thin the short vertical ramp "
                   "more. 100 % is off.",
        .min = 25.0,
        .max = 100.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.foveation_edge_y); },
        .set = [](Settings& s, double v) { s.foveation_edge_y = static_cast<uint32_t>(v); },
    },
    {
        // Split chain, owner's decision Q5a: a later stage group's own Keep faces, default off. Pass 1's group follows Keep faces itself.
        .key = "KeepFacesAfterDlss",
        .kind = SettingKind::BOOL,
        .section = SettingSection::PLACEMENT,
        .label = "Keep faces here",
        .tooltip = "Also protects faces in the passes at After DLSS. Costs one more NR run per frame.",
        .flags = KEEP_FACES_HERE,
        .get = [](const Settings& s) { return Flag(s.keep_faces_after_dlss); },
        .set = [](Settings& s, double v) { s.keep_faces_after_dlss = (v != 0.0); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "KeepFacesPresent",
        .kind = SettingKind::BOOL,
        .section = SettingSection::PLACEMENT,
        .label = "Keep faces here",
        .tooltip = "Also protects faces in the passes at Present. Costs one more NR run per frame.",
        .flags = KEEP_FACES_HERE,
        .get = [](const Settings& s) { return Flag(s.keep_faces_present); },
        .set = [](Settings& s, double v) { s.keep_faces_present = (v != 0.0); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "MotionVectors",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::PLACEMENT,
        .label = "Motion vectors",
        .tooltip = "Where NR gets its motion.",
        .choices = MOTION_VECTORS,
        .get = [](const Settings& s) { return Index(s.motion_vectors); },
        .set = [](Settings& s, double v) { s.motion_vectors = FromIndex<MotionVectorSource>(v); },
    },
    {
        .key = "PassCount",
        .kind = SettingKind::UINT,
        .section = SettingSection::PLACEMENT,
        .label = "Pass count",
        .tooltip = "Each extra pass runs NR again on the previous pass's output, at the full cost of one more pass. "
                   "Applies when the slider is released.",
        .min = 1.0,
        .max = 10.0,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.pass_count); },
        .set = [](Settings& s, double v) { s.pass_count = static_cast<uint32_t>(v); },
    },
    // Per-mode SR overrides retain their INI keys and save/display order.
    DlssPresetRow<DlssPresetMode::DLAA>("DLSSPresetDLAA", "DLAA preset"),
    DlssPresetRow<DlssPresetMode::ULTRA_QUALITY>("DLSSPresetUltraQuality", "Ultra Quality preset"),
    DlssPresetRow<DlssPresetMode::QUALITY>("DLSSPresetQuality", "Quality preset"),
    DlssPresetRow<DlssPresetMode::BALANCED>("DLSSPresetBalanced", "Balanced preset"),
    DlssPresetRow<DlssPresetMode::PERFORMANCE>("DLSSPresetPerformance", "Performance preset"),
    DlssPresetRow<DlssPresetMode::ULTRA_PERFORMANCE>("DLSSPresetUltraPerformance", "Ultra Performance preset"),
    // Render scales apply on release and reach the next native OptimalSettings query.
    DlssRenderScaleRow<DlssPresetMode::DLAA>("DLSSRenderScaleDLAA", "DLAA render scale"),
    DlssRenderScaleRow<DlssPresetMode::ULTRA_QUALITY>("DLSSRenderScaleUltraQuality", "Ultra Quality render scale"),
    DlssRenderScaleRow<DlssPresetMode::QUALITY>("DLSSRenderScaleQuality", "Quality render scale"),
    DlssRenderScaleRow<DlssPresetMode::BALANCED>("DLSSRenderScaleBalanced", "Balanced render scale"),
    DlssRenderScaleRow<DlssPresetMode::PERFORMANCE>("DLSSRenderScalePerformance", "Performance render scale"),
    DlssRenderScaleRow<DlssPresetMode::ULTRA_PERFORMANCE>("DLSSRenderScaleUltraPerformance", "Ultra Performance render scale"),
    {
        .key = "AddFrameGeneration",
        .kind = SettingKind::BOOL,
        .section = SettingSection::DLSS_REFLEX,
        .label = "Add frame generation",
        .tooltip = "Add frame generation to D3D12 DLSS SR/RR games using Streamline or NGX. Enable before launch; live toggles work after startup loading. Matching plugins come from the Streamline folder beside the addon. Game FG keeps control while active. NGX without camera matrices uses approximate camera constants and game depth/motion. Compatible Streamline outputs can supply HUD-less color; other pipelines may show HUD artifacts.",
        .get = [](const Settings& s) { return Flag(s.add_frame_generation); },
        .set = [](Settings& s, double v) { s.add_frame_generation = v != 0.0; },
    },
    // The FG preset overrides the driver-setting read; Streamline can drain FG to rebuild the cached model.
    {
        .key = "DLSSFGPreset",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::DLSS_REFLEX,
        .label = "FG preset",
        .tooltip = FG_PRESET_TOOLTIP,
        .choices = FG_PRESETS,
        .get = [](const Settings& s) { return Index(s.fg_preset); },
        .set = [](Settings& s, double v) { s.fg_preset = FromIndex<FgPresetOverride>(v); },
    },
    // The FG frame multiplier (2026-10-25, addon/sl_fg_hooks.hpp): forced through the game's own
    // slDLSSGSetOptions (wrapped at slGetFeatureFunction), live at the game's next enabled call.
    {
        .key = "FGMultiplier",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::DLSS_REFLEX,
        .label = "FG multiplier",
        .tooltip = FG_MULTIPLIER_TOOLTIP,
        .choices = FG_MULTIPLIERS,
        .get = [](const Settings& s) { return static_cast<double>(s.fg_multiplier); },
        .set = [](Settings& s, double v) { s.fg_multiplier = FromIndex<FgMultiplierOverride>(v); },
    },
    // NVIDIA Dynamic MFG (2026-10-25, addon/sl_fg_hooks.hpp): submit DLSSGMode::eDynamic and let
    // NVIDIA's provider own the multiplier. Only the release-supported Streamline/DLSS-G pairs
    // qualify; anything else stays on the fixed multiplier above.
    {
        .key = "DynamicMFG",
        .kind = SettingKind::BOOL,
        .section = SettingSection::DLSS_REFLEX,
        .label = "Dynamic MFG",
        .tooltip = DYNAMIC_MFG_TOOLTIP,
        .get = [](const Settings& s) { return Flag(s.dynamic_mfg); },
        .set = [](Settings& s, double v) { s.dynamic_mfg = v != 0.0; },
    },
    {
        .key = "DynamicMFGTargetFps",
        .kind = SettingKind::UINT,
        .section = SettingSection::DLSS_REFLEX,
        .label = "Dynamic MFG target FPS",
        .tooltip = "The frame rate NVIDIA's Dynamic MFG paces toward. 0 follows the active display refresh rate.",
        .min = 0.0,
        .max = 600.0,
        .step = 1,
        .fast_step = 32,
        // Submit the FPS target once per edit, not once per digit.
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.dynamic_mfg_target_fps); },
        .set = [](Settings& s, double v) { s.dynamic_mfg_target_fps = static_cast<uint32_t>(v); },
    },
    // XeFG generates inside DLSS-G's EvaluateFeature; NVIDIA Dynamic MFG stands down while XMX is on.
    {
        .key = "XmxGenerator",
        .kind = SettingKind::BOOL,
        .section = SettingSection::DLSS_REFLEX,
        .label = "XMX (Intel XeFG generator)",
        .tooltip = XMX_GENERATOR_TOOLTIP,
        .get = [](const Settings& s) { return Flag(s.xmx_generator); },
        .set = [](Settings& s, double v) { s.xmx_generator = v != 0.0; },
    },
    {
        .key = "SmoothMotion",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::DLSS_REFLEX,
        .label = "Smooth Motion",
        .tooltip = "On and Off save Smooth Motion in the NVIDIA game profile. Driver restores the previous values. Restart if NvPresent is missing. Live switching supports DX11, DX12 and Vulkan on driver 621.47.",
        .choices = SMOOTH_MOTION_MODES,
        .get = [](const Settings& s) { return static_cast<double>(s.smooth_motion_mode); },
        .set = [](Settings& s, double v) { s.smooth_motion_mode = static_cast<uint32_t>(v); },
    },
    // Native and Streamline Reflex share the NvAPI_D3D_SetSleepMode override.
    {
        .key = "ReflexMode",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::DLSS_REFLEX,
        .label = "Reflex",
        .tooltip = REFLEX_MODE_TOOLTIP,
        .choices = REFLEX_MODES,
        .get = [](const Settings& s) { return static_cast<double>(s.reflex_mode); },
        .set = [](Settings& s, double v) { s.reflex_mode = FromIndex<ReflexOverride>(v); },
    },
    {
        .key = "ReflexFpsCapEnabled",
        .kind = SettingKind::BOOL,
        .section = SettingSection::DLSS_REFLEX,
        .label = "Limit FPS",
        .tooltip = "Enables Uplift's Reflex FPS cap when the target FPS is nonzero. Turning it off keeps the target FPS for later.",
        .get = [](const Settings& s) { return s.reflex_fps_cap_enabled ? 1.0 : 0.0; },
        .set = [](Settings& s, double v) { s.reflex_fps_cap_enabled = (v != 0.0); },
    },
    {
        .key = "ReflexFpsCap",
        .kind = SettingKind::UINT,
        .section = SettingSection::DLSS_REFLEX,
        .label = "Reflex FPS cap",
        .tooltip = "Limits FPS through native Reflex on D3D11/D3D12 (64-bit). Without observed native Reflex settings, no cap is applied. "
                   "Rejected caps do not fall back to software pacing. "
                   "0 clears Uplift's cap. A stricter game cap is preserved.",
        .min = 0.0,
        .max = 1000.0,
        .step = 1,
        .fast_step = 32,
        .flags = APPLY_ON_RELEASE,
        .get = [](const Settings& s) { return static_cast<double>(s.reflex_fps_cap); },
        .set = [](Settings& s, double v) { s.reflex_fps_cap = static_cast<uint32_t>(v); },
    },
    // The Ray Reconstruction render preset (2026-10-25): one choice for every mode -- RR's default
    // model does not vary by mode (all modes default to F/RR2). The live preset swap writes all six
    // RayReconstruction.* keys with it for an RR feature.
    {
        .key = "RayReconstructionPreset",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::DLSS_REFLEX,
        .label = "RR preset",
        .tooltip = RR_PRESET_TOOLTIP,
        .choices = RR_PRESETS,
        .get = [](const Settings& s) { return static_cast<double>(s.rr_preset); },
        .set = [](Settings& s, double v) { s.rr_preset = FromIndex<RrPresetOverride>(v); },
    },
    {
        .key = "PresentWithFrameGen",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "Present with frame generation",
        .tooltip = "With FG on - Before Framegen processes each real frame before frames are generated. On Present also processes "
                   "generated frames when ReShade runs after frame generation - EXPENSIVE.",
        .enable_warning = "NR will run on every presented frame, including the frames created by frame generation.\n\n"
                          "This can dramatically reduce FPS and wipe out much of frame generation's performance benefit. At 3x or 4x "
                          "frame generation, each Present pass may run three or four times per game-rendered frame. Higher resolutions "
                          "and more Present passes increase the cost further.\n\n"
                          "NR at After DLSS runs before frame generation and avoids processing the generated frames. "
                          "The result of NR on generated frames is not guaranteed.",
        .choices = FG_PRESENT_MODES,
        .get = [](const Settings& s) { return Index(s.fg_present); },
        .set = [](Settings& s, double v) { s.fg_present = FromIndex<Settings::FgPresent>(v); },
    },
    {
        .key = "BeforeFGMotion",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "Motion when ReShade runs after FG",
        .tooltip = "Launchpad and Lumenite have not produced this real frame's vectors yet. Select motion for Before FG here. Ordinary Present keeps your original choice.",
        .choices = BEFORE_FG_MOTION,
        .get = [](const Settings& s) { return Index(s.before_fg_motion); },
        .set = [](Settings& s, double v) { s.before_fg_motion = FromIndex<Settings::FgMotion>(v); },
        .hidden = BeforeFGMotionUnused,
    },
    {
        .key = "AllowCrossQueuePasses",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Allow cross-queue passes (DX12, experimental)",
        .tooltip = "DX12: allows passes split between a DLSS stage and Present on different GPU queues. May cost FPS or cause image "
                   "problems.",
        .enable_warning = "Allows a pass at After DLSS or Before upscaling and a later pass at Present to run on different GPU queues "
                          "in a 64-bit Direct3D 12 game.\n\n"
                          "This can reduce FPS and increase latency as the passes compete for the same GPU. The cost depends on the game, "
                          "network and resolution.\n\n"
                          "Experimental: image differences or instability are possible. Turn this off if you see problems.\n\n"
                          "With frame generation, Present with frame generation must also be enabled. That option has its own potentially "
                          "much larger performance cost.",
        .get = [](const Settings& s) { return Flag(s.allow_cross_queue_passes); },
        .set = [](Settings& s, double v) { s.allow_cross_queue_passes = (v != 0.0); },
    },
    {
        .key = "HideHudless",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Hide HUD-less image when NR cannot use it",
        .tooltip = "When NR is not using the game's HUD-less image (UI correction not On, or NR cannot use it), hide it from frame "
                   "generation: it no longer matches and frames can judder. Turn off if the HUD looks worse",
        .get = [](const Settings& s) { return Flag(s.hide_hudless); },
        .set = [](Settings& s, double v) { s.hide_hudless = (v != 0.0); },
        .hidden = HideHudlessUnused,
    },
    {
        .key = "Encoding",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::FIXES_COLOR,
        .label = "Encoding",
        .tooltip = "How the image is encoded. Auto follows the swap chain; After DLSS reads DLSS's HDR flag.",
        .choices = ENCODINGS,
        .get = [](const Settings& s) { return Index(s.encoding); },
        .set = [](Settings& s, double v) { s.encoding = FromIndex<color::Encoding>(v); },
    },
    {
        .key = "DiffuseWhiteNits",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Diffuse white (nits)",
        .tooltip = "The brightness NR treats as paper white. Higher gives NR a darker input with more headroom.",
        .min = 48.0,
        .max = 500.0,
        .special = 0.0,
        .get = [](const Settings& s) { return static_cast<double>(s.diffuse_white_nits); },
        .set = [](Settings& s, double v) { s.diffuse_white_nits = static_cast<float>(v); },
    },
    {
        .key = "TransferStrength",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Transfer strength",
        .tooltip = "How much of NR's brightness change reaches the image.",
        .min = 0.0,
        .max = 1.0,
        .get = [](const Settings& s) { return static_cast<double>(s.transfer_strength); },
        .set = [](Settings& s, double v) { s.transfer_strength = static_cast<float>(v); },
    },
    {
        .key = "ColorStrength",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Colour strength",
        .tooltip = "How much of NR's colour change reaches the image.",
        .min = 0.0,
        .max = 1.0,
        .get = [](const Settings& s) { return static_cast<double>(s.color_strength); },
        .set = [](Settings& s, double v) { s.color_strength = static_cast<float>(v); },
    },
    {
        .key = "InputExposure",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::FIXES_COLOR,
        .label = "Input exposure",
        .tooltip = "Where NR's input brightness comes from on scene-linear images.",
        .choices = INPUT_EXPOSURES,
        .get = [](const Settings& s) { return Index(s.input_exposure); },
        .set = [](Settings& s, double v) { s.input_exposure = FromIndex<color::InputExposure>(v); },
    },
    {
        // Shown only for Auto. Stored 0..1, shown as a percentage.
        .key = "AutoExposureBlend",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Blend (game to meter)",
        .tooltip = "0 % is the game's exposure, 100 % Uplift's meter. Lower stays closer to the game's own look; higher "
                   "is more even between scenes. A broken game exposure always falls back to the meter.",
        .min = 0.0,
        .max = 1.0,
        .flags = SLIDER_RANGE_ONLY,  // a blend: 100 % is the meter alone
        .get = [](const Settings& s) { return static_cast<double>(s.auto_exposure_blend); },
        .set = [](Settings& s, double v) { s.auto_exposure_blend = static_cast<float>(v); },
        .hidden = AutoExposureBlendHidden,
        .display_scale = AUTO_EXPOSURE_BLEND_DISPLAY_SCALE,
    },
    {
        .key = "ExposureAdapt",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::FIXES_COLOR,
        .label = "Adaptation",
        .tooltip = "When the meter is used (Metered, or Auto). Smooth adapts at the rates below, with a small dead band; Off follows every frame.",
        .choices = ADAPT_MODES,
        .get = [](const Settings& s) { return Index(s.exposure_adapt); },
        .set = [](Settings& s, double v) { s.exposure_adapt = FromIndex<ExposureAdapt>(v); },
        .hidden = ExposureAdaptationHidden,
    },
    {
        .key = "AdaptBrighterStops",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Adapt to brighter scenes (stops/s)",
        .tooltip = "When the meter is used (Metered, or Auto).",
        .min = 0.1,
        .max = 20.0,
        .get = [](const Settings& s) { return static_cast<double>(s.adapt_brighter_stops); },
        .set = [](Settings& s, double v) { s.adapt_brighter_stops = static_cast<float>(v); },
        .hidden = ExposureRatesHidden,
    },
    {
        .key = "AdaptDarkerStops",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Adapt to darker scenes (stops/s)",
        .tooltip = "When the meter is used (Metered, or Auto).",
        .min = 0.1,
        .max = 20.0,
        .get = [](const Settings& s) { return static_cast<double>(s.adapt_darker_stops); },
        .set = [](Settings& s, double v) { s.adapt_darker_stops = static_cast<float>(v); },
        .hidden = ExposureRatesHidden,
    },
    {
        .key = "LinearUnitNits",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Linear unit (nits)",
        .tooltip = "Nits per 1.0 of a linear or scRGB image; 0 is automatic (100 for linear BT.709, 80 for scRGB). The "
                   "reset arrow returns to automatic.",
        .min = 1.0,
        .max = 10000.0,
        .special = 0.0,
        .get = [](const Settings& s) { return static_cast<double>(s.linear_unit_nits); },
        .set = [](Settings& s, double v) { s.linear_unit_nits = static_cast<float>(v); },
    },
    {
        .key = "SourcePrimaries",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::FIXES_COLOR,
        .label = "Primaries",
        .tooltip = "The image's colour primaries, converted to BT.709 for NR and back. Auto is BT.709, and BT.2020 for "
                   "HDR10.",
        .choices = PRIMARIES,
        .get = [](const Settings& s) { return Index(s.source_primaries); },
        .set = [](Settings& s, double v) { s.source_primaries = FromIndex<color::Primaries>(v); },
    },
    {
        .key = "NeuralTransfer",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::FIXES_COLOR,
        .label = "Neural transfer",
        .tooltip = "How NR's edit returns to HDR. Consistent undoes the proxy curve's compression in highlights, up to "
                   "4x.",
        .choices = NEURAL_TRANSFERS,
        .get = [](const Settings& s) { return Index(s.neural_transfer); },
        .set = [](Settings& s, double v) { s.neural_transfer = FromIndex<color::NeuralTransfer>(v); },
    },
    {
        .key = "ChromaClamp",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_COLOR,
        .label = "Chroma clamp (stops)",
        .tooltip = "Holds each colour channel's change within this many stops of the brightness change; 0 is off.",
        .min = 0.0,
        .max = 3.0,
        .get = [](const Settings& s) { return static_cast<double>(s.chroma_clamp); },
        .set = [](Settings& s, double v) { s.chroma_clamp = static_cast<float>(v); },
    },
    {
        .key = "NearBlackGuard",
        .kind = SettingKind::BOOL,
        .section = SettingSection::FIXES_COLOR,
        .label = "Near-black colour guard",
        .tooltip = "Fades NR's colour change where the image is near black, so noise does not turn into green or grey "
                   "specks.",
        .get = [](const Settings& s) { return Flag(s.near_black_guard); },
        .set = [](Settings& s, double v) { s.near_black_guard = (v != 0.0); },
    },
    {
        .key = "MotionScaleX",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_GUIDES,
        .label = "Motion scale X",
        .tooltip = "Multiplies the horizontal motion NR is given; a negative value flips the axis.",
        .min = -4.0,
        .max = 4.0,
        .get = [](const Settings& s) { return static_cast<double>(s.motion_scale_x); },
        .set = [](Settings& s, double v) { s.motion_scale_x = static_cast<float>(v); },
    },
    {
        .key = "MotionScaleY",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::FIXES_GUIDES,
        .label = "Motion scale Y",
        .tooltip = "Multiplies the vertical motion NR is given; a negative value flips the axis.",
        .min = -4.0,
        .max = 4.0,
        .get = [](const Settings& s) { return static_cast<double>(s.motion_scale_y); },
        .set = [](Settings& s, double v) { s.motion_scale_y = static_cast<float>(v); },
    },
    {
        .key = "DepthDirection",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::HIDDEN,
        .label = "Depth direction",
        .tooltip = "Forwarded as DLSSNR.DepthInverted.",
        .choices = DEPTH_DIRECTIONS,
        .get = [](const Settings& s) { return Index(s.depth_direction); },
        .set = [](Settings& s, double v) { s.depth_direction = FromIndex<DepthDirection>(v); },
    },
    {
        .key = "ChainedHistory",
        .kind = SettingKind::BOOL,
        .section = SettingSection::FIXES_GUIDES,
        .label = "Chained history",
        .tooltip = "Off resets the history of passes 2 and later every frame (a diagnostic).",
        .get = [](const Settings& s) { return Flag(s.chained_history); },
        .set = [](Settings& s, double v) { s.chained_history = (v != 0.0); },
    },
    {
        .key = "StateRestore",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::FIXES_GUIDES,
        .label = "Game state after NR",
        .tooltip = "After NR runs inside the game's frame. Full replays the game's compute state; Minimal restores only "
                   "the descriptor heaps and root signature.",
        .choices = STATE_RESTORE_MODES,
        .get = [](const Settings& s) { return Index(s.state_restore); },
        .set = [](Settings& s, double v) { s.state_restore = FromIndex<StateRestore>(v); },
    },
    {
        .key = "Preset",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::PLACEMENT,
        .label = "Network preset",
        .tooltip = "Which NR network runs. NVFP4 models use Uplift's 4-bit kernels; FP8 models use NVIDIA's FP8 kernels with Uplift's weights.",
        .choices = NR_NETWORKS,
        .flags = NETWORK_PRESET,
        .get = [](const Settings& s) { return NetworkPresetIndex(s.preset); },
        .set = [](Settings& s, double v) { s.preset = NetworkPresetValue(v); },
    },
    {
        .key = "Performance",
        .kind = SettingKind::UINT,
        .section = SettingSection::HIDDEN,
        .label = "Performance",
        .tooltip = "Legacy NR creation option, forwarded as PerfQualityValue. Its effect on inference quality and speed is unverified.",
        .min = 1.0,
        .max = 6.0,
        .get = [](const Settings& s) { return static_cast<double>(s.performance); },
        .set = [](Settings& s, double v) { s.performance = static_cast<uint32_t>(v); },
    },
    {
        .key = "GraceSeconds",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Grace (seconds)",
        .tooltip = "How long NR keeps its memory after being switched off, so a quick toggle does not reload it.",
        .min = 0.0,
        .max = 60.0,
        .get = [](const Settings& s) { return static_cast<double>(s.grace_seconds); },
        .set = [](Settings& s, double v) { s.grace_seconds = static_cast<float>(v); },
    },
    {
        .key = "BudgetMarginMB",
        .kind = SettingKind::UINT,
        .section = SettingSection::ADVANCED,
        .label = "VRAM margin (MiB, 0 = automatic)",
        .tooltip = "Video memory NR always leaves free for the game. 0 = automatic, 512 MiB.",
        .min = 0.0,
        .max = 65536.0,
        .get = [](const Settings& s) { return static_cast<double>(s.budget_margin_mb); },
        .set = [](Settings& s, double v) { s.budget_margin_mb = static_cast<uint32_t>(v); },
    },
    {
        // A Budget input, applied at once with no NR reload.
        .key = "VramCheck",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "Video memory check",
        .tooltip = "Careful pauses NR when the game needs its video memory back. Relaxed lets NR use about 1 GB more. Off never checks.",
        .choices = VRAM_CHECKS,
        .get = [](const Settings& s) { return Index(s.vram_check); },
        .set = [](Settings& s, double v) { s.vram_check = FromIndex<nr::VramCheck>(v); },
    },
    {
        .key = "AutoResume",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Resume when VRAM frees up",
        .tooltip = "After NR suspended itself because the game needed video memory.",
        .get = [](const Settings& s) { return Flag(s.auto_resume); },
        .set = [](Settings& s, double v) { s.auto_resume = (v != 0.0); },
    },
    {
        .key = "ShowNvIndicator",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Show the NVIDIA indicator (from the next load)",
        .tooltip = "NVIDIA's on-screen NR indicator.",
        .get = [](const Settings& s) { return Flag(s.show_nv_indicator); },
        .set = [](Settings& s, double v) { s.show_nv_indicator = (v != 0.0); },
    },
    {
        .key = "ShowFaceMask",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Show the face mask",
        .tooltip = "Tints what Keep faces protects in magenta, to check what it finds while you tune it. Turn it off to see the result.",
        .flags = KEEP_FACES_ROW,
        .get = [](const Settings& s) { return Flag(s.show_face_mask); },
        .set = [](Settings& s, double v) { s.show_face_mask = (v != 0.0); },
    },
    // The face mask's tuning, live in game. Shader constants only: none restarts NR or the extra run.
    {
        .key = "FaceMaskThreshold",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Mask threshold (% of brightness)",
        .tooltip = "How large NR's change must be, against the pixel's brightness, to count as more than noise. Raise it if the mask "
                   "speckles the background; lower it if faces are only faintly tinted.",
        .min = 0.0,
        .max = 10.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.threshold); },
        .set = [](Settings& s, double v) { s.face_tuning.threshold = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "FaceMaskFull",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Full protection at (% of brightness)",
        .tooltip = "The change, against the pixel's brightness, at which a pixel counts fully as face. Lower it if faces are tinted in "
                   "patches; raise it if hair or clothes are tinted too.",
        .min = 1.0,
        .max = 30.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.full); },
        .set = [](Settings& s, double v) { s.face_tuning.full = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "FaceMaskStrength",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Mask strength",
        .tooltip = "Raise it if the mask has holes inside faces; lower it if it spreads past them.",
        .min = 0.5,
        .max = 4.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.strength); },
        .set = [](Settings& s, double v) { s.face_tuning.strength = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "FaceMaskSoftness",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Mask softness (% of height)",
        .tooltip = "Raise it if the mask looks blotchy or flickers; lower it if it spreads past faces.",
        .min = 0.1,
        .max = 2.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.softness); },
        .set = [](Settings& s, double v) { s.face_tuning.softness = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "FaceEdgeFalloff",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Edge falloff (% of height)",
        .tooltip = "Lower it if light glows past a character's outline; raise it if outlines show a dark rim.",
        .min = 0.05,
        .max = 1.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.edge_falloff); },
        .set = [](Settings& s, double v) { s.face_tuning.edge_falloff = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    {
        // Lighting comes back only where the mask is dense at the Lighting scale.
        .key = "FaceLightingDensity",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Lighting density",
        .tooltip = "How much of a region must be face before NR's lighting returns in full. Raise it if glints leave glowing spots; lower "
                   "it if lighting fades at the edges of faces.",
        .min = 0.05,
        .max = 1.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.density); },
        .set = [](Settings& s, double v) { s.face_tuning.density = static_cast<float>(v); },
        .hidden = KeepFacesOff,
    },
    // Shader constants only.
    {
        .key = "FaceFillSkin",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Fill skin by colour",
        .tooltip = "Extends the face mask over nearby skin of the same colour, such as skin in shadow. Turn it off if skin-coloured "
                   "clothes or hair turn magenta.",
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return Flag(s.face_tuning.fill_skin); },
        .set = [](Settings& s, double v) { s.face_tuning.fill_skin = (v != 0.0); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "FaceFillRadius",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Fill radius (% of height)",
        .tooltip = "How far the fill reaches from marked skin. Raise it if broad patches of skin are still uncovered; lower it if the fill spreads onto "
                   "nearby surfaces.",
        .min = 0.5,
        .max = 10.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.fill_radius); },
        .set = [](Settings& s, double v) { s.face_tuning.fill_radius = static_cast<float>(v); },
        .hidden = KeepFacesOrFillOff,
    },
    {
        .key = "FaceFillTolerance",
        .kind = SettingKind::FLOAT,
        .section = SettingSection::ADVANCED,
        .label = "Colour tolerance",
        .tooltip = "How far a pixel's colour may be from the nearby skin colour and still be filled. Raise it if skin in shadow is still uncovered; lower "
                   "it if clothes or hair turn magenta.",
        .min = 0.005,
        .max = 0.2,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.fill_tolerance); },
        .set = [](Settings& s, double v) { s.face_tuning.fill_tolerance = static_cast<float>(v); },
        .hidden = KeepFacesOrFillOff,
    },
    {
        // The unpublished FaceSpeckFilter Boolean has no migration; this size setting is the persisted control.
        .key = "FaceSpeckSize",
        .kind = SettingKind::UINT,
        .section = SettingSection::ADVANCED,
        .label = "Remove specks (px)",
        .tooltip = "Bright specks up to this size, such as glints, keep NR's normal result. Larger sizes can also unprotect tiny face "
                   "details like catchlights. 0 turns it off.",
        .min = 0.0,
        .max = 3.0,
        .flags = KEEP_FACES_TUNING,
        .get = [](const Settings& s) { return static_cast<double>(s.face_tuning.speck_size); },
        .set = [](Settings& s, double v) { s.face_tuning.speck_size = static_cast<uint32_t>(v); },
        .hidden = KeepFacesOff,
    },
    {
        .key = "LogLevel",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "Log level",
        .tooltip = "How much Uplift writes to ReShade.log.",
        .choices = LOG_LEVELS,
        .get = [](const Settings& s) { return Index(s.log_level); },
        .set = [](Settings& s, double v) { s.log_level = FromIndex<nr::LogLevel>(v); },
    },
    {
        .key = "SnippetPath",
        .kind = SettingKind::TEXT,
        .section = SettingSection::ADVANCED,
        .label = "Runtime path (from the next game start)",
        .tooltip = "nvngx_dlssnr.dll. Empty looks next to gitc-uplift.addon64, then next to the game.",
        .flags = NEXT_START,
        .get_text = [](const Settings& s) { return std::string_view(s.snippet_path); },
        .set_text = [](Settings& s, std::string_view v) { s.snippet_path = std::string(v); },
    },
    {
        .key = "NgxHooks",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "NGX hooks (from the next game start)",
        .tooltip = "Off is safe mode: nothing is hooked, and only the Present placement exists.",
        .choices = NGX_HOOK_MODES,
        .flags = NEXT_START,
        .get = [](const Settings& s) { return Index(s.ngx_hooks); },
        .set = [](Settings& s, double v) { s.ngx_hooks = FromIndex<NgxHooksMode>(v); },
    },
    {
        .key = "ForeignNr",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "When another NR producer runs",
        .tooltip = "Yield stands down while another tool runs NR in this game; Observe keeps running.",
        .choices = FOREIGN_NR_MODES,
        .get = [](const Settings& s) { return Index(s.foreign_nr); },
        .set = [](Settings& s, double v) { s.foreign_nr = FromIndex<ForeignNrMode>(v); },
    },
    {
        .key = "NativeNrMode",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "Native DLSS-NR mode",
        .tooltip = "Choose how Uplift works with the game's native DLSS-NR.",
        .choices = NATIVE_NR_MODES,
        .get = [](const Settings& s) { return Index(s.native_nr_mode); },
        .set = [](Settings& s, double v) { s.native_nr_mode = FromIndex<NativeNrMode>(v); },
    },
    {
        // Native by default, the private Direct3D 12 device as the fallback and as a choice. Uplift's helper process
        // after both, and as a choice.
        .key = "VulkanNr",
        .kind = SettingKind::CHOICE,
        .section = SettingSection::ADVANCED,
        .label = "Vulkan NR at Present",
        .tooltip = "Where NR runs in 64-bit Vulkan games. Native: on the game's device, else a private Direct3D 12 device, else Uplift's "
                   "helper. Direct3D 12 and Helper run NR at Present only.",
        .choices = VULKAN_NR_MODES,
        .get = [](const Settings& s) { return Index(s.vulkan_nr); },
        .set = [](Settings& s, double v) { s.vulkan_nr = FromIndex<VulkanNrMode>(v); },
    },
    {
        .key = "AutoRetry",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Retry automatically after a failure",
        .tooltip = "After NR fails it retries after 1, 2, 4, 8, 16 and 30 s, then waits for a settings change or Retry now.",
        .get = [](const Settings& s) { return Flag(s.auto_retry); },
        .set = [](Settings& s, double v) { s.auto_retry = (v != 0.0); },
    },
    {
        .key = "UseD3D9Ex",
        .kind = SettingKind::BOOL,
        .section = SettingSection::ADVANCED,
        .label = "Use Direct3D 9Ex (faster; restart the game)",
        .tooltip = "Asks ReShade to create the game's Direct3D 9 device as 9Ex, so frames reach NR on the GPU. Some games "
                   "misbehave on 9Ex: if this one does not start, Uplift turns this off by itself.",
        .flags = NEXT_START,
        .get = [](const Settings& s) { return Flag(s.use_d3d9ex); },
        .set = [](Settings& s, double v) { s.use_d3d9ex = (v != 0.0); },
    },
    {
        .key = "AdjustVulkanDevices",
        .kind = SettingKind::BOOL,
        .section = SettingSection::HIDDEN,
        .label = "Adjust Vulkan devices when the game creates them (restart the game)",
        .tooltip = "1 adds the sharing extensions NR needs to the game's Vulkan device; 0 leaves the device as is and NR runs CPU-ordered.",
        .flags = NEXT_START,
        .get = [](const Settings& s) { return Flag(s.adjust_vulkan_devices); },
        .set = [](Settings& s, double v) { s.adjust_vulkan_devices = (v != 0.0); },
    },
    {
        // The pending marker's first tier. Never in the panel, like AdjustVulkanDevices.
        .key = "AdjustVulkanDevicesForNgx",
        .kind = SettingKind::BOOL,
        .section = SettingSection::HIDDEN,
        .label = "Add NGX's extensions to Vulkan devices when the game creates them (restart the game)",
        .tooltip = "Needs AdjustVulkanDevices = 1. 1 adds what NGX needs to run NR natively on the game's Vulkan device; 0 uses the "
                   "Direct3D 12 route. Uplift sets 0 itself after a failed start.",
        .flags = NEXT_START,
        .get = [](const Settings& s) { return Flag(s.adjust_vulkan_devices_for_ngx); },
        .set = [](Settings& s, double v) { s.adjust_vulkan_devices_for_ngx = (v != 0.0); },
    },
    {
        // Native NR at Present's latch. Never in the panel, like AdjustVulkanDevicesForNgx.
        .key = "VulkanNativeNr",
        .kind = SettingKind::BOOL,
        .section = SettingSection::HIDDEN,
        .label = "Allow native Vulkan NR at Present (restart the game)",
        .tooltip = "1 lets NR at Present run natively on the game's Vulkan device; 0 starts at the next route. Uplift sets 0 itself when "
                   "native NR failed early or lost the device.",
        .flags = NEXT_START,
        .get = [](const Settings& s) { return Flag(s.vulkan_native_nr); },
        .set = [](Settings& s, double v) { s.vulkan_native_nr = (v != 0.0); },
    },
    {
        // Diagnostic only, never in the panel. It exercises Retry now and the 2-strike rule without a real hang.
        .key = "DiagnosticRemoveDevice",
        .kind = SettingKind::UINT,
        .section = SettingSection::HIDDEN,
        .label = "Diagnostic: remove Uplift's private device after this many frames",
        .tooltip = "Diagnostic only. N > 0 removes Uplift's private Direct3D 12 device (never the game's) after N frames of NR, then "
                   "retries by itself. 0, the default, is off.",
        .min = 0.0,
        .max = 1000000.0,
        .get = [](const Settings& s) { return static_cast<double>(s.diagnostic_remove_device); },
        .set = [](Settings& s, double v) { s.diagnostic_remove_device = static_cast<uint32_t>(v); },
    },
    {
        .key = "StartupSafetyLatches",
        .kind = SettingKind::UINT,
        .section = SettingSection::HIDDEN,
        .label = "Startup safety latches",
        .min = 0.0,
        .max = 7.0,
        .flags = BOOKKEEPING,
        .get = [](const Settings& s) { return static_cast<double>(s.startup_latches); },
        .set = [](Settings& s, double v) { s.startup_latches = static_cast<uint32_t>(v); },
    },
    {
        .key = "DlssPlacementBlocked",
        .kind = SettingKind::BOOL,
        .section = SettingSection::HIDDEN,
        .label = "DLSS placement blocked after a device removal",
        .flags = BOOKKEEPING,
        .get = [](const Settings& s) { return Flag(s.dlss_placement_blocked); },
        .set = [](Settings& s, double v) { s.dlss_placement_blocked = (v != 0.0); },
    },
});

// Pass n = Index + 2's own PassSettings field, through Settings::passes[Index].
// `get`/`set` must stay plain function pointers (SettingDescriptor::get/set), so Index and Member are template
// parameters rather than captured state.
template <size_t Index, auto Member>
double PassGet(const Settings& s) {
  using Field = std::remove_cvref_t<decltype(std::declval<PassSettings&>().*Member)>;
  if constexpr (std::is_same_v<Field, bool>) {
    return Flag(s.passes[Index].*Member);
  } else if constexpr (std::is_enum_v<Field>) {
    return static_cast<double>(static_cast<uint32_t>(s.passes[Index].*Member));
  } else {
    return static_cast<double>(s.passes[Index].*Member);
  }
}

template <size_t Index, auto Member>
void PassSet(Settings& s, double v) {
  using Field = std::remove_cvref_t<decltype(std::declval<PassSettings&>().*Member)>;
  if constexpr (std::is_same_v<Field, bool>) {
    s.passes[Index].*Member = (v != 0.0);
  } else if constexpr (std::is_enum_v<Field>) {
    s.passes[Index].*Member = FromIndex<Field>(v);
  } else {
    s.passes[Index].*Member = static_cast<Field>(v);
  }
}

// Pass n's own network preset, mapped the same way as the main row.
template <size_t Index>
double PassPresetGet(const Settings& s) {
  return NetworkPresetIndex(s.passes[Index].preset);
}

template <size_t Index>
void PassPresetSet(Settings& s, double v) {
  s.passes[Index].preset = NetworkPresetValue(v);
}

constexpr size_t PASS_ROW_COUNT = 11u;
constexpr size_t LATER_PASS_COUNT = MAX_PASSES - 1u;

// The 99 per-pass keys ("Pass2FollowPass1".."Pass10Preset"), built once: every per-pass
// SettingDescriptor::key points into this array, which must outlive them (function-local static).
const std::array<std::string, LATER_PASS_COUNT * PASS_ROW_COUNT>& PassKeyStrings() {
  static const std::array<std::string, LATER_PASS_COUNT * PASS_ROW_COUNT> keys = [] {
    constexpr std::array<std::string_view, PASS_ROW_COUNT> SUFFIXES = {
        "FollowPass1", "Intensity", "Style", "LocalTone", "LocalStructure", "SkinStructure", "AutoMask",
        "TransferStrength", "ColorStrength", "Stage", "Preset",
    };
    std::array<std::string, LATER_PASS_COUNT * PASS_ROW_COUNT> result;
    for (size_t index = 0u; index < LATER_PASS_COUNT; ++index) {
      for (size_t field = 0u; field < PASS_ROW_COUNT; ++field) {
        result[index * PASS_ROW_COUNT + field] = std::format("Pass{}{}", index + 2u, SUFFIXES[field]);
      }
    }
    return result;
  }();
  return keys;
}

// Split chain: pass n's Runs at choices, its first "Same as pass n-1", built once like PassKeyStrings (SettingDescriptor::choices points
// into it).
const std::array<std::array<std::string_view, 4>, LATER_PASS_COUNT>& PassStageChoices() {
  static const std::array<std::string, LATER_PASS_COUNT> same_labels = [] {
    std::array<std::string, LATER_PASS_COUNT> result;
    for (size_t index = 0u; index < LATER_PASS_COUNT; ++index) {
      result[index] = std::format("Same as pass {}", index + 1u);
    }
    return result;
  }();
  static const std::array<std::array<std::string_view, 4>, LATER_PASS_COUNT> choices = [] {
    std::array<std::array<std::string_view, 4>, LATER_PASS_COUNT> result;
    for (size_t index = 0u; index < LATER_PASS_COUNT; ++index) {
      result[index] = {same_labels[index], PASS_STAGES[0], PASS_STAGES[1], PASS_STAGES[2]};
    }
    return result;
  }();
  return choices;
}

// Pass n = Index + 2's rows, in the order settings.cpp's SaveSettings and the overlay's Pass tree expect.
template <size_t Index>
std::array<SettingDescriptor, PASS_ROW_COUNT> PassRows() {
  constexpr auto PASS = static_cast<uint8_t>(Index + 2u);
  const std::array<std::string, LATER_PASS_COUNT * PASS_ROW_COUNT>& keys = PassKeyStrings();
  const auto key = [&](size_t field) { return std::string_view(keys[Index * PASS_ROW_COUNT + field]); };
  return std::to_array<SettingDescriptor>({
      {
          .key = key(0),
          .kind = SettingKind::BOOL,
          .section = SettingSection::PASSES,
          .label = "Same look as pass 1",
          .tooltip = "Off gives this pass its own look settings. Runs at and Network preset are independent.",
          .flags = PASS_SWITCH,
          .get = &PassGet<Index, &PassSettings::follow_pass1>,
          .set = &PassSet<Index, &PassSettings::follow_pass1>,
          .pass = PASS,
      },
      {
          .key = key(1),
          .kind = SettingKind::FLOAT,
          .section = SettingSection::PASSES,
          .label = "Intensity",
          .tooltip = "How strongly this pass changes the image, from 0 (off) to 1 (full). NR itself caps this at 1. Use edit strength in "
                     "shape.",
          .min = 0.0,
          .max = 10.0,
          .ui_max = 1.0,
          .flags = SLIDER_RANGE_ONLY,
          .get = &PassGet<Index, &PassSettings::intensity>,
          .set = &PassSet<Index, &PassSettings::intensity>,
          .pass = PASS,
      },
      {
          .key = key(2),
          .kind = SettingKind::CHOICE,
          .section = SettingSection::PASSES,
          .label = "Style",
          .tooltip = "This pass's processing style A/B/C (0/1/2), separate from the network preset. A change restarts its history.",
          .choices = MODELS,
          .get = &PassGet<Index, &PassSettings::style>,
          .set = &PassSet<Index, &PassSettings::style>,
          .pass = PASS,
      },
      {
          .key = key(3),
          .kind = SettingKind::FLOAT,
          .section = SettingSection::PASSES,
          .label = "Local tone",
          .tooltip = "Local contrast this pass adds. A change restarts its history.",
          .min = 0.0,
          .max = 10.0,
          .ui_max = 2.0,
          .flags = SLIDER_RANGE_ONLY | COALESCE_DRAG,
          .get = &PassGet<Index, &PassSettings::local_tone>,
          .set = &PassSet<Index, &PassSettings::local_tone>,
          .pass = PASS,
      },
      {
          .key = key(4),
          .kind = SettingKind::FLOAT,
          .section = SettingSection::PASSES,
          .label = "Structure",
          .tooltip = "Fine structure this pass adds. A change restarts its history.",
          .min = 0.0,
          .max = 10.0,
          .ui_max = 2.0,
          .flags = SLIDER_RANGE_ONLY | COALESCE_DRAG,
          .get = &PassGet<Index, &PassSettings::local_structure>,
          .set = &PassSet<Index, &PassSettings::local_structure>,
          .pass = PASS,
      },
      {
          .key = key(5),
          .kind = SettingKind::FLOAT,
          .section = SettingSection::PASSES,
          .label = "Skin structure",
          .tooltip = "Structure on skin for this pass; -1 follows its Structure. A change restarts its history.",
          .min = 0.0,
          .max = 10.0,
          .special = static_cast<double>(SKIN_SAME_AS_STRUCTURE),
          .ui_max = 2.0,
          .flags = SLIDER_RANGE_ONLY | COALESCE_DRAG,
          .get = &PassGet<Index, &PassSettings::skin_structure>,
          .set = &PassSet<Index, &PassSettings::skin_structure>,
          .pass = PASS,
      },
      {
          .key = key(6),
          .kind = SettingKind::BOOL,
          .section = SettingSection::PASSES,
          .label = "Character mask",
          .tooltip = "This pass protects characters with NR's own mask. A change restarts its history.",
          .get = &PassGet<Index, &PassSettings::auto_mask>,
          .set = &PassSet<Index, &PassSettings::auto_mask>,
          .pass = PASS,
      },
      {
          .key = key(7),
          .kind = SettingKind::FLOAT,
          .section = SettingSection::PASSES,
          .label = "Transfer strength",
          .tooltip = "How much of this pass's brightness change it passes on.",
          .min = 0.0,
          .max = 1.0,
          .get = &PassGet<Index, &PassSettings::transfer_strength>,
          .set = &PassSet<Index, &PassSettings::transfer_strength>,
          .pass = PASS,
      },
      {
          .key = key(8),
          .kind = SettingKind::FLOAT,
          .section = SettingSection::PASSES,
          .label = "Colour strength",
          .tooltip = "How much of this pass's colour change it passes on.",
          .min = 0.0,
          .max = 1.0,
          .get = &PassGet<Index, &PassSettings::color_strength>,
          .set = &PassSet<Index, &PassSettings::color_strength>,
          .pass = PASS,
      },
      {
          // Split chain: written and shown whether or not the pass follows pass 1.
          .key = key(9),
          .kind = SettingKind::CHOICE,
          .section = SettingSection::PASSES,
          .label = "Runs at",
          .tooltip = "Choose a stage for this pass. Present passes share the placement set in Advanced. Each pass runs at or after the previous pass.",
          .choices = PassStageChoices()[Index],
          .flags = PASS_SWITCH | PASS_STAGE,
          .get = &PassGet<Index, &PassSettings::stage>,
          .set = &PassSet<Index, &PassSettings::stage>,
          .pass = PASS,
      },
      {
          .key = key(10),
          .kind = SettingKind::CHOICE,
          .section = SettingSection::PASSES,
          .label = "Network preset",
          .tooltip = "Which NR network this pass runs. \"Same as pass 1\" uses pass 1's network.",
          .choices = PASS_NETWORKS,
          .flags = PASS_SWITCH | NETWORK_PRESET,
          .get = &PassPresetGet<Index>,
          .set = &PassPresetSet<Index>,
          .pass = PASS,
      },
  });
}

template <size_t... Index>
std::vector<SettingDescriptor> AllPassRows(std::index_sequence<Index...>) {
  std::vector<SettingDescriptor> rows;
  rows.reserve(sizeof...(Index) * PASS_ROW_COUNT);
  (
      [&] {
        const std::array<SettingDescriptor, PASS_ROW_COUNT> pass_rows = PassRows<Index>();
        rows.insert(rows.end(), pass_rows.begin(), pass_rows.end());
      }(),
      ...);
  return rows;
}

}  // namespace

std::span<const SettingDescriptor> SettingsSchema() {
  static const std::vector<SettingDescriptor> schema = [] {
    std::vector<SettingDescriptor> rows(BASE_ROWS.begin(), BASE_ROWS.end());
    const std::vector<SettingDescriptor> pass_rows = AllPassRows(std::make_index_sequence<LATER_PASS_COUNT>{});
    rows.insert(rows.end(), pass_rows.begin(), pass_rows.end());
    return rows;
  }();
  return schema;
}

const SettingDescriptor* FindSetting(std::string_view key) {
  const std::span<const SettingDescriptor> schema = SettingsSchema();
  const auto found = std::ranges::find(schema, key, &SettingDescriptor::key);
  return (found == schema.end() ? nullptr : &*found);
}

std::string_view SettingTooltip(const SettingDescriptor& descriptor, const Settings& settings) {
  if (descriptor.key != "NativeNrMode") return descriptor.tooltip;
  switch (settings.native_nr_mode) {
    case NativeNrMode::OFF:
      return "Off: native DLSS-NR keeps the game's settings. Uplift follows Source.";
    case NativeNrMode::PARAMETERS:
      return "Parameters: override native Style, Intensity, Local Tone, Local Structure, Skin Structure and Auto Mask without an extra NR pass.\n"
             "Encoding, exposure, motion scale and depth direction remain under the game's control.\n"
             "The master switch must be on. When native NR is inactive, Uplift follows Source.";
    case NativeNrMode::AFTER:
      return "After: run Uplift after successful native NR, reading Color, Depth and Motion and writing Output. Color is the source, even when Output is separate.\n"
             "If native NR fails, this extra Uplift pass does not run.\n"
             "Encoding, exposure, motion scale, depth direction and other processing settings come from Uplift. Frame Generation is not required.\n"
             "The master switch must be on. When native NR is inactive, Uplift follows Source.";
    case NativeNrMode::REPLACE:
      return "Replace: read native Color, Depth and Motion and write Output. Native NR is skipped only after Uplift succeeds; otherwise the game runs native NR.\n"
             "Encoding, exposure, motion scale, depth direction and other processing settings come from Uplift. Frame Generation is not required.\n"
             "The master switch must be on. When native NR is inactive, Uplift follows Source.";
  }
  return descriptor.tooltip;
}

const Settings& DefaultSettings() {
  static const Settings defaults;
  return defaults;
}

bool IsDefault(const Settings& settings, const SettingDescriptor& descriptor) {
  if (descriptor.kind == SettingKind::TEXT) return descriptor.get_text(settings) == descriptor.get_text(DefaultSettings());
  return descriptor.get(settings) == descriptor.get(DefaultSettings());
}

void ResetSetting(Settings* settings, const SettingDescriptor& descriptor) {
  if (descriptor.kind == SettingKind::TEXT) {
    descriptor.set_text(*settings, descriptor.get_text(DefaultSettings()));
    return;
  }
  descriptor.set(*settings, descriptor.get(DefaultSettings()));
}

bool SectionChanged(const Settings& settings, SettingSection section) {
  return std::ranges::any_of(SettingsSchema(), [&settings, section](const SettingDescriptor& descriptor) {
    return descriptor.section == section && !IsDefault(settings, descriptor);
  });
}

void ResetSection(Settings* settings, SettingSection section) {
  for (const SettingDescriptor& descriptor : SettingsSchema()) {
    if (descriptor.section == section) {
      ResetSetting(settings, descriptor);
    }
  }
}

void RestoreAllDefaults(Settings* settings) {
  for (const SettingDescriptor& descriptor : SettingsSchema()) {
    if (descriptor.key != ENABLED_KEY && (descriptor.flags & setting_flags::BOOKKEEPING) == 0u) {
      ResetSetting(settings, descriptor);
    }
  }
}

std::string FormatSettingValue(const SettingDescriptor& descriptor, const Settings& settings) {
  if (descriptor.kind == SettingKind::TEXT) {
    const std::string_view text = descriptor.get_text(settings);
    return (text.empty() ? std::string("empty") : std::string(text));
  }
  const double value = descriptor.get(settings);
  switch (descriptor.kind) {
    case SettingKind::BOOL:   return (value != 0.0 ? "on" : "off");
    case SettingKind::UINT:
      return (IntPercentSetting(descriptor.key) ? std::format("{} %", static_cast<uint32_t>(value))
                                                : std::format("{}", static_cast<uint32_t>(value)));
    case SettingKind::KEY:    return (value == 0.0 ? std::string("none") : std::format("key {:#04x}", static_cast<uint32_t>(value)));
    case SettingKind::CHOICE: {
      const auto index = static_cast<size_t>(value);
      return (index < descriptor.choices.size() ? std::string(descriptor.choices[index]) : std::string("?"));
    }
    case SettingKind::FLOAT:
      if (descriptor.special.has_value() && value == *descriptor.special) {
        return (value < 0.0 ? std::string("same as Structure") : std::string("automatic"));
      }
      if (FloatPercentSetting(descriptor.key)) return std::format("{:.0f} %", value);
      if (descriptor.key == "AutoExposureBlend") return std::format("{:.0f} %", value * 100.0);  // 2026-10-09: stored 0..1
      return std::format("{:.2f}", value);
    case SettingKind::TEXT: break;
  }
  return {};
}

bool ExposureRowHidden(const SettingDescriptor& descriptor, const Settings& settings) {
  if (descriptor.key == "ExposureAdapt") return ExposureAdaptationHidden(settings);
  if (descriptor.key == "AdaptBrighterStops" || descriptor.key == "AdaptDarkerStops") return ExposureRatesHidden(settings);
  if (descriptor.key == "AutoExposureBlend") return AutoExposureBlendHidden(settings);
  return false;
}

bool DiffuseWhiteInExposureGroup(const Settings& settings) {
  return settings.input_exposure == color::InputExposure::MANUAL;
}

double DescriptorMax(const SettingDescriptor& descriptor) {
  if (descriptor.kind == SettingKind::CHOICE) return static_cast<double>(descriptor.choices.size()) - 1.0;
  // A value typed with Ctrl+click may go past the slider's end, up to ten times it or `max`, except for SLIDER_RANGE_ONLY.
  if (descriptor.kind == SettingKind::FLOAT && (descriptor.flags & setting_flags::SLIDER_RANGE_ONLY) == 0u && SliderMax(descriptor) > 0.0) {
    return std::max(descriptor.max, TYPED_PAST_SLIDER * SliderMax(descriptor));
  }
  return descriptor.max;
}

double SliderMax(const SettingDescriptor& descriptor) {
  return (descriptor.ui_max > 0.0 ? descriptor.ui_max : descriptor.max);
}

}  // namespace uplift::ui
