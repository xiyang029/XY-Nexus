#include "testing/check.hpp"
#include <array>
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

#include "addon/stage_math.hpp"
#include "client/run_result.hpp"
#include "ui/localization.hpp"
#include "ngx_hooks/dlss_capture.hpp"
#include "nvfp4/NrNvfp4.h"
#include "ui/controls_coalescer.hpp"
#include "ui/settings_schema.hpp"
#include "sources/auto_exposure.hpp"

using namespace uplift;
namespace {
using uplift::testing::Check;

struct Store final : ui::ConfigStore {
  std::map<std::string, std::string, std::less<>> values;
  std::optional<std::string> Get(std::string_view key) const override {
    const auto found = values.find(key);
    return found == values.end() ? std::nullopt : std::optional(found->second);
  }
  void Set(std::string_view key, std::string_view value) override { values[std::string(key)] = value; }
};

void CustomHeightAndFov() {
  Store store;
  for (const auto& [key, value] : std::array<std::pair<const char*, const char*>, 10>{
      {{"Enabled", "1"}, {"ResolutionMode", "5"}, {"ResolutionScale", "50"}, {"ResolutionAsymmetric", "1"},
       {"ResolutionScaleY", "75"}, {"Foveation", "1"}, {"FoveationEdgeX", "100"}, {"FoveationEdgeY", "25"},
       {"ResolutionAfterDlss", "5"}, {"ResolutionScaleAfterDlss", "60"}}}) store.Set(key, value);
  std::vector<std::string> warnings;
  ui::Settings settings = ui::LoadSettings(store, &warnings);
  Check(warnings.empty(), "feature settings could not be loaded");
  auto frame = addon::BuildFrameSettings({.settings = &settings});
  for (const auto stage : {addon::Stage::BEFORE_UPSCALING, addon::Stage::AFTER_DLSS, addon::Stage::PRESENT}) {
    const auto target = addon::StageLayoutTarget(frame, {3840u, 2160u}, stage, true, std::nullopt, false);
    Check(target.width == 1920. && target.height == 1620., "custom height did not reach a rendering stage");
  }
  const auto later = addon::StageLayoutTarget(frame, {3840u, 2160u}, addon::Stage::AFTER_DLSS, false, std::nullopt, false);
  Check(later.width == 2304. && later.height == 1620., "later stage lost its width or the shared custom height");
  const nr::foveation::Shares shares{frame.foveation_width, frame.foveation_height, frame.foveation_falloff_x,
      frame.foveation_falloff_y, frame.foveation_edge_x, frame.foveation_edge_y};
  const auto plan = sources::FoveatedWorkPlan(frame.foveation, shares, {3840u, 2160u}, {1920u, 1620u});
  Check(plan.grid.active() && plan.grid.x.packed == 0u && plan.grid.y.packed != 0u,
        "independent FOV edge axes were not preserved");
  Check(plan.width == 1920u && plan.height < 1620u && nr::MeetsNrFloor({plan.width, plan.height}),
        "FOV did not reduce the independent-height grid within the NR floor");
  const auto off = sources::FoveatedWorkPlan(false, shares, {3840u, 2160u}, {1920u, 1620u});
  Check(!off.grid.active() && off.width == 1920u && off.height == 1620u, "disabled FOV changed the work grid");

  // A dragged height must remain a preview until release, then bypass size settling.
  const auto* height = ui::FindSetting("ResolutionScaleY");
  Check(height != nullptr, "height control missing from the panel schema");
  ui::NumericEdit edit;
  edit.BeginFrame();
  Check(!edit.Update(settings, *height, 80., true, true) && settings.resolution_scale_y == 75.f,
        "dragging resized NR before release");
  Check(edit.Update(settings, *height, 80., false, false) && settings.resolution_scale_y == 80.f,
        "releasing the custom height did not apply");
  sources::WorkSizeSettle settle;
  const auto now = std::chrono::steady_clock::now();
  (void)settle.Update({1920u, 1620u}, now, sources::CustomWorkScale{.5, .75});
  Check(settle.Update({1920u, 1728u}, now, sources::CustomWorkScale{.5, .8}) == nr::Size{1920u, 1728u},
        "committed custom height was held by the dynamic-size timer");
  ui::SaveSettings(settings, &store);
  const auto restored = ui::LoadSettings(store, &warnings);
  Check(restored.resolution_scale_y == 80.f && restored.foveation_edge_x == 100u && restored.foveation_edge_y == 25u,
        "custom height/FOV did not survive saving and loading");
  std::cout << "PASS config -> frame -> three stage layouts, separate FOV axes, release-only height and persistence\n";
}

void PreSrCanvas() {
  using addon::Stage;
  const nr::Size landscape{nr::MIN_NR_LONG_SIDE, nr::MIN_NR_SHORT_SIDE};
  const nr::Size portrait{landscape.height, landscape.width};
  const nr::Size undersized{landscape.width - 1u, landscape.height - 1u};
  Check(addon::StageCanvas(undersized, Stage::BEFORE_UPSCALING) == landscape, "pre-SR did not pad landscape to the floor");
  Check(addon::StageCanvas({undersized.height, undersized.width}, Stage::BEFORE_UPSCALING) == portrait, "pre-SR did not pad portrait to the floor");
  Check(addon::StageCanvas({landscape.width + 1u, undersized.height}, Stage::BEFORE_UPSCALING) == nr::Size{landscape.width + 1u, landscape.height},
        "pre-SR cropped an axis that already reached the floor");
  Check(addon::StageCanvas(landscape, Stage::BEFORE_UPSCALING) == landscape && addon::StageCanvas({}, Stage::BEFORE_UPSCALING).Empty(),
        "pre-SR padded a floor-size or empty input");
  for (const auto stage : {Stage::AFTER_DLSS, Stage::PRESENT}) {
    Check(addon::StageCanvas(undersized, stage) == undersized, "non-pre-SR path unexpectedly padded a small input");
  }
  std::cout << "PASS pre-SR landscape/portrait padding; other stages unchanged\n";
}

void ExternalModelChoices() {
  const auto* preset = ui::FindSetting("Preset");
  Check(preset != nullptr, "model setting is missing");
  constexpr std::array models{4u, 21u, 22u, 23u, 24u};
  for (size_t index = 0u; index < models.size(); ++index) {
    ui::Settings settings;
    Check(ui::ApplySettingText(settings, *preset, std::to_string(index + 3u)) == std::errc{}, "model selection rejected");
    Store store;
    ui::SaveSettings(settings, &store);
    settings = ui::LoadSettings(store, nullptr);
    const auto frame = addon::BuildFrameSettings({.settings = &settings});
    Check(frame.session.presets[0] == models[index], "model ID changed between the panel, config and session");
  }
  for (const auto& choice : ui::SettingsSchema()) {
    if (!(choice.flags & ui::setting_flags::NETWORK_PRESET)) continue;
    ui::Settings settings;
    Check(ui::ApplySettingText(settings, choice, "2") == std::errc{}, "built-in small model was refused");
    Check(ui::ApplySettingText(settings, choice, "8") == std::errc::result_out_of_range && choice.get(settings) == 2.,
          "an invalid menu choice was accepted or changed a valid selection");
  }
  Store builtIn;
  builtIn.Set("Preset", "2");
  const auto smallSettings = ui::LoadSettings(builtIn, nullptr);
  Check(addon::BuildFrameSettings({.settings = &smallSettings}).session.presets[0] == 2u && DlssNr::Nvfp4::RuntimePreset(2u) == 2u,
        "built-in small model was redirected to a custom model");
  Store retired;
  retired.Set("Preset", "8");
  std::vector<std::string> warnings;
  const auto restored = ui::LoadSettings(retired, &warnings);
  Check(restored.preset == ui::Settings{}.preset && warnings.size() == 1u, "invalid saved choice was silently reused");
  Check(DlssNr::Nvfp4::IsNvfp4(15u) && !DlssNr::Nvfp4::IsKnown(15u), "retired ID 15 was reused");
  std::cout << "PASS external and built-in model mapping, persistence and retired choice rejection\n";
}

void SliderCoalescing() {
  using namespace std::chrono_literals;
  const ui::NumericEdit::Clock::time_point start{};
  std::vector<std::string> keys{"LocalStructure", "LocalTone", "SkinStructure", "FaceProtection"};
  for (unsigned pass = 2u; pass <= 10u; ++pass) {
    for (const char* suffix : {"LocalStructure", "LocalTone", "SkinStructure"}) {
      keys.push_back("Pass" + std::to_string(pass) + suffix);
    }
  }
  for (const auto& key : keys) {
    const auto* row = ui::FindSetting(key);
    Check(row != nullptr, "history-resetting slider is missing");
    ui::Settings settings;
    for (auto& pass : settings.passes) pass.follow_pass1 = false;
    row->set(settings, .25);
    ui::NumericEdit edit;
    edit.BeginFrame();
    Check(edit.Update(settings, *row, .5, true, true, start) && row->get(settings) == .5,
          "first drag value was not applied immediately");
    Check(!edit.Update(settings, *row, .75, true, true, start + 50ms)
          && !edit.Update(settings, *row, 1., true, true, start + 99ms)
          && row->get(settings) == .5 && edit.Preview(*row, 0.) == 1.,
          "drag did not coalesce to the latest preview inside 100 ms");
    Store pending;
    ui::SaveSettings(settings, &pending);
    Check(row->get(ui::LoadSettings(pending, nullptr)) == .5, "pending preview leaked into saved/helper settings");
    Check(edit.Update(settings, *row, 1., false, true, start + 100ms) && row->get(settings) == 1.,
          "held slider did not apply its pending value at 100 ms without another edit");
    Check(!edit.Update(settings, *row, .75, true, true, start + 101ms), "next drag interval was not throttled");
    Check(edit.Update(settings, *row, .75, false, false, start + 102ms) && row->get(settings) == .75,
          "release did not bypass the timer and apply the final value");
    const auto frame = addon::BuildFrameSettings({.settings = &settings});
    const auto controls = row->pass == 0u ? frame.controls : *frame.look.later_controls[row->pass - 2u];
    const float applied = key == "FaceProtection" ? frame.look.keep_faces.protection
        : key.ends_with("LocalStructure") ? controls.local_structure
        : key.ends_with("LocalTone") ? controls.local_tone : controls.skin_structure;
    Check(applied == .75f && !edit.EndFrame(settings), "coalesced slider did not reach frame settings exactly once");
  }

  const auto& structure = *ui::FindSetting("LocalStructure");
  const auto& tone = *ui::FindSetting("LocalTone");
  const auto& intensity = *ui::FindSetting("Intensity");
  ui::Settings settings;
  ui::NumericEdit edit;
  auto pending = [&] {
    edit.Cancel();
    settings.local_structure = .25f;
    edit.BeginFrame();
    Check(edit.Update(settings, structure, .5, true, true, start), "drag setup failed");
    Check(!edit.Update(settings, structure, .75, true, true, start + 1ms), "pending drag applied early");
  };
  pending();
  edit.BeginFrame();
  Check(edit.EndFrame(settings) && settings.local_structure == .75f,
        "leaving a page lost the last drag value");
  pending();
  Check(edit.Commit(settings) && settings.local_structure == .75f, "closing the panel lost the last drag value");
  pending();
  Check(edit.Update(settings, tone, .5, true, true, start + 2ms) && settings.local_structure == .75f
        && settings.local_tone == .5f, "switching sliders lost the prior final value or shared its timer");
  pending();
  settings.local_structure = 1.25f;
  Check(!edit.Update(settings, structure, .75, false, true, start + 100ms)
        && !edit.Commit(settings) && settings.local_structure == 1.25f, "pending drag overwrote another settings writer");
  pending();
  ui::ResetSetting(&settings, structure);
  Check(!edit.Commit(settings) && settings.local_structure == ui::DefaultSettings().local_structure,
        "pending drag overwrote a reset");
  pending();
  edit.Cancel(structure);
  Check(!edit.Commit(settings) && settings.local_structure == .5f, "cancel applied the uncommitted preview");
  Check(edit.Update(settings, intensity, .25, true, true, start)
        && edit.Update(settings, intensity, .5, true, true, start + 1ms)
        && settings.intensity == .5f, "non-history slider was throttled");
  for (const char* key : {"ResolutionScale", "ResolutionScaleY", "ResolutionScaleAfterDlss",
                          "ResolutionScalePresent", "FoveationWidth", "FoveationEdgeX"}) {
    const auto* row = ui::FindSetting(key);
    Check(row != nullptr, "release-only slider is missing");
    row->set(settings, 50.);
    Check(!edit.Update(settings, *row, 75., true, true, start)
          && !edit.Update(settings, *row, 75., false, true, start + 1s) && row->get(settings) == 50.,
          "release-only slider applied on the 100 ms timer");
    Check(edit.Update(settings, *row, 75., false, false, start + 1001ms) && row->get(settings) == 75.,
          "release-only slider failed to commit");
  }
  std::cout << "PASS 31 history sliders: 100 ms coalescing, final release, frame/helper settings, reset and release-only controls\n";
}

void LegacyLookRanges() {
  for (unsigned pass = 1u; pass <= 10u; ++pass) {
    const std::string prefix = pass == 1u ? "" : "Pass" + std::to_string(pass);
    for (const char* suffix : {"LocalTone", "LocalStructure", "SkinStructure"}) {
      const auto* row = ui::FindSetting(prefix + suffix);
      Check(row && ui::SliderMax(*row) == 2. && ui::DescriptorMax(*row) == 10., "Look slider/typed ranges changed");
      ui::Settings settings;
      for (auto& own : settings.passes) own.follow_pass1 = false;
      Check(ui::ApplySettingText(settings, *row, "10") == std::errc{} && row->get(settings) == 10., "typed legacy Look value rejected");
      Check(ui::ApplySettingText(settings, *row, "10.01") == std::errc::result_out_of_range && row->get(settings) == 10., "Look accepted over 10");
      Store store; ui::SaveSettings(settings, &store);
      std::vector<std::string> warnings;
      const auto restored = ui::LoadSettings(store, &warnings);
      Check(warnings.empty() && row->get(restored) == 10., "saved legacy Look value was clipped");
      const auto frame = addon::BuildFrameSettings({.settings = &restored});
      const auto controls = pass == 1u ? frame.controls : *frame.look.later_controls[pass - 2u];
      Check((std::string_view(suffix) == "LocalTone" ? controls.local_tone
          : std::string_view(suffix) == "LocalStructure" ? controls.local_structure : controls.skin_structure) == 10.f,
          "legacy Look value did not reach NR");
      if (std::string_view(suffix) == "SkinStructure")
        Check(ui::ApplySettingText(settings, *row, "-1") == std::errc{} && row->get(settings) == -1., "skin follow mode lost");
    }
    const auto* intensity = ui::FindSetting(prefix + "Intensity");
    Check(intensity && intensity->min == 0. && ui::SliderMax(*intensity) == 1. && ui::DescriptorMax(*intensity) == 10.,
          "Intensity slider and typed bounds do not match 2.1");
    ui::Settings settings;
    for (auto& own : settings.passes) own.follow_pass1 = false;
    ui::NumericEdit edit;
    Check(edit.Update(settings, *intensity, 10., true, false) && intensity->get(settings) == 10., "panel clipped typed Intensity");
    Check(ui::ApplySettingText(settings, *intensity, "0") == std::errc{} && intensity->get(settings) == 0., "zero Intensity was rejected");
    Check(ui::ApplySettingText(settings, *intensity, "10") == std::errc{}, "Intensity 10 was rejected");
    Check(ui::ApplySettingText(settings, *intensity, "10.01") == std::errc::result_out_of_range && intensity->get(settings) == 10.,
          "Intensity accepted an out-of-range value");
    Store store; ui::SaveSettings(settings, &store);
    std::vector<std::string> warnings;
    const auto restored = ui::LoadSettings(store, &warnings);
    Check(warnings.empty() && intensity->get(restored) == 10., "saved Intensity was clipped");
    const auto frame = addon::BuildFrameSettings({.settings = &restored});
    Check((pass == 1u ? frame.controls : *frame.look.later_controls[pass - 2u]).intensity == 10.f, "Intensity was clipped before reaching NR");
  }
  std::cout << "PASS 30 legacy Look ranges, skin follow, and typed/save/frame values\n";
}

void StabilitySettings() {
  const auto* change = ui::FindSetting("StabilizeChange");
  const auto defaults = ui::DefaultSettings();
  Check(change && !defaults.look.stabilize_change,
        "dev change stabilizer settings or defaults are missing");
  Store store;
  store.Set("StabilizeChange", "1");
  store.Set("StabilizeMs", "400");
  store.Set("StabilizeDetail", "1");
  std::vector<std::string> warnings;
  auto settings = ui::LoadSettings(store, &warnings);
  Check(warnings.empty(), "dev change stability settings could not be loaded");
  auto frame = addon::BuildFrameSettings({.settings = &settings});
  constexpr nr::Size size{1280u, 720u};
  Check(sources::PlanLook(frame.look, size, true) == sources::LookPlan{.image = size, .change = true},
        "change stabilizer did not run independently of result shaping");
  settings.look.enabled = true;
  for (const auto mode : {look::StabilizeMode::OFF, look::StabilizeMode::STATIC, look::StabilizeMode::MOTION}) {
    settings.look.stabilize = mode;
    Store saved;
    ui::SaveSettings(settings, &saved);
    const auto restored = ui::LoadSettings(saved, &warnings);
    frame = addon::BuildFrameSettings({.settings = &restored});
    Check(restored.look.stabilize_change
          && restored.look.stabilize == mode && frame.look.look.stabilize == mode
          && frame.look.look.stabilize_ms == 400.f && frame.look.look.stabilize_detail,
          "change or upstream stability mode, duration or detail lost during persistence or frame setup");
    const auto plan = sources::PlanLook(frame.look, size, true);
    if (mode == look::StabilizeMode::OFF) {
      Check(plan == sources::LookPlan{.image = size, .change = true}, "disabled shaping stability allocated unnecessary histories");
    } else {
      Check(plan.image == size && plan.shape && plan.stabilize && plan.detail && plan.change,
            "upstream and change stability did not plan their independent histories");
    }
  }
  std::cout << "PASS dev change stabilization settings and independent history with upstream stability modes\n";
}

void ConfigPersistence() {
  Store retired;
  constexpr std::array retired_keys{"DLSSQualityMode", "DLSSAutoExposure", "AutoExposureMode", "ConfigVersion", "StabilizeChangeMs"};
  for (const auto* key : retired_keys) retired.Set(key, "1");
  std::vector<std::string> retired_warnings;
  const auto defaults = ui::LoadSettings(Store{}, nullptr);
  const auto from_retired = ui::LoadSettings(retired, &retired_warnings);
  Check(retired_warnings.empty() && from_retired == defaults, "retired keys affect loaded settings");
  Store saved;
  ui::SaveSettings(from_retired, &saved);
  for (const auto* key : retired_keys) {
    Check(!ui::FindSetting(key) && !saved.Get(key), "retired key retained in the schema or written to a new store");
  }
  const auto& correction = *ui::FindSetting("UICorrection");
  Check(correction.choices.size() == 2u && correction.choices[0] == "Off" && correction.choices[1] == "On",
        "UI correction still offers Auto");
  for (uint32_t value = 0u; value < 2u; ++value) {
    Store store; store.Set("UICorrection", std::to_string(value));
    std::vector<std::string> warnings;
    auto settings = ui::LoadSettings(store, &warnings);
    const auto expected = value == 1u ? ui::UiCorrection::ON : ui::UiCorrection::OFF;
    Check(warnings.empty() && settings.ui_correction == expected, "UI correction index changed during load");
    Check(ui::FormatSettingValue(correction, settings) == (value == 1u ? "On" : "Off"), "UI correction panel label changed");
    Check(addon::BuildFrameSettings({.settings = &settings}).look.present_ui_correction == (value == 1u), "UI correction did not reach frame settings");
    ui::SaveSettings(settings, &store);
    Check(store.Get("UICorrection") == std::to_string(value), "UI correction did not save its choice index");
    Check(ui::LoadSettings(store, nullptr).ui_correction == expected, "UI correction changed after save/reload");
    for (uint32_t picked = 0u; picked < 2u; ++picked) {
      correction.set(settings, picked);
      settings = ui::Sanitized(settings);
      Check(correction.get(settings) == picked, "UI correction selection changed during sanitizing");
      ui::SaveSettings(settings, &store);
      const auto restored = ui::LoadSettings(store, nullptr);
      Check(correction.get(restored) == picked
                && addon::BuildFrameSettings({.settings = &restored}).look.present_ui_correction == (picked == 1u),
            "UI correction panel choice did not survive config and frame setup");
    }
    const auto unchanged = settings;
    Check(ui::ApplySettingText(settings, correction, "2") == std::errc::result_out_of_range && settings == unchanged,
          "retired UI correction value was accepted");
    ui::ResetSetting(&settings, correction);
    Check(settings.ui_correction == ui::UiCorrection::OFF, "UI correction reset no longer disables it");
  }
  Store invalid; invalid.Set("UICorrection", "2");
  std::vector<std::string> warnings;
  Check(ui::LoadSettings(invalid, &warnings).ui_correction == ui::UiCorrection::OFF && warnings.size() == 1u,
        "retired UI correction value did not warn and fall back to Off");
  for (uint32_t version : {1u, 2u, 3u}) for (uint32_t exposure = 0u; exposure < 4u; ++exposure) {
    Store store; store.Set("ConfigVersion", std::to_string(version)); store.Set("InputExposure", std::to_string(exposure));
    auto settings = ui::LoadSettings(store, nullptr);
    Check(static_cast<uint32_t>(settings.input_exposure) == exposure, "retired config version changed input exposure");
    ui::SaveSettings(settings, &store);
    Check(store.Get("ConfigVersion") == std::to_string(version), "saving rewrote a retired config version");
    settings = ui::LoadSettings(store, nullptr);
    Check(static_cast<uint32_t>(settings.input_exposure) == exposure, "saved exposure changed on reload");
    settings.input_exposure = color::InputExposure::GAME; ui::SaveSettings(settings, &store);
    Check(ui::LoadSettings(store, nullptr).input_exposure == color::InputExposure::GAME, "an explicit Game choice was changed");
  }
  Store unversioned; unversioned.Set("InputExposure", "1");
  Check(ui::LoadSettings(unversioned, nullptr).input_exposure == color::InputExposure::GAME, "unversioned config origin was guessed");
  Store legacy; legacy.Set("AutoExposureMode", "1");
  auto settings = ui::LoadSettings(legacy, nullptr);
  Check(settings.auto_exposure_blend == defaults.auto_exposure_blend, "retired exposure key changed the default blend");
  settings.auto_exposure_blend = .65f; ui::SaveSettings(settings, &legacy);
  Check(legacy.Get("AutoExposureMode") == "1" && std::abs(ui::LoadSettings(legacy, nullptr).auto_exposure_blend - .65f) < 1e-6f,
        "retired exposure key was rewritten or overwrote the current blend");
  std::cout << "PASS UI correction 0/1 choices, retired keys ignored and exposure save/reload without migration\n";
}

void SkinAvailability() {
  ui::Settings settings;
  for (uint32_t pass = 1u; pass <= 10u; ++pass) {
    const auto key = pass == 1u ? std::string("SkinStructure") : std::format("Pass{}SkinStructure", pass);
    const auto* row = ui::FindSetting(key);
    Check(row != nullptr, "skin availability descriptor missing");
    bool& mask = pass == 1u ? settings.auto_mask : settings.passes[pass - 2u].auto_mask;
    mask = false;
    Check(ui::SkinStructureUnavailable(*row, settings), "skin row stayed available with its pass mask off");
    mask = true;
    Check(!ui::SkinStructureUnavailable(*row, settings), "skin row ignored its own pass mask");
  }
  settings.auto_mask = false;
  Check(!ui::SkinStructureUnavailable(*ui::FindSetting("LocalStructure"), settings), "mask disabled a non-skin row");
  std::cout << "PASS SkinStructure availability for all ten independent pass masks\n";
}

void MaskAndPassStrengths() {
  Store store;
  auto settings = ui::LoadSettings(store, nullptr);
  Check(!ui::FindSetting("Mask")
        && settings.mask_blend_mode == 1u && settings.performance == 3u, "upstream mask/create defaults changed");
  const auto* mask_mode = ui::FindSetting("MaskBlendMode");
  const auto* performance = ui::FindSetting("Performance");
  Check(mask_mode && performance && performance->section == ui::SettingSection::HIDDEN, "restored controls missing or Performance is visible");
  for (unsigned mode = 0u; mode <= 3u; ++mode) {
    Check(ui::ApplySettingText(settings, *mask_mode, std::to_string(mode)) == std::errc{}
          && ui::ToControls(settings).mask_blend_mode == mode, "native mask mode did not reach controls");
  }
  Check(ui::ApplySettingText(settings, *mask_mode, "4") == std::errc::result_out_of_range, "invalid mask mode accepted");
  for (unsigned value = 1u; value <= 6u; ++value) {
    Check(ui::ApplySettingText(settings, *performance, std::to_string(value)) == std::errc{}
          && addon::BuildFrameSettings({.settings = &settings}).session.performance == value, "Performance did not reach session options");
  }
  Check(ui::ApplySettingText(settings, *performance, "0") == std::errc::result_out_of_range
        && ui::ApplySettingText(settings, *performance, "7") == std::errc::result_out_of_range, "invalid Performance accepted");
  store.Set("Mask", "1"); store.Set("PassCount", "10");
  store.Set("MaskBlendMode", "2"); store.Set("Performance", "5");
  for (uint32_t index = 0; index < settings.passes.size(); ++index) {
    const auto prefix = "Pass" + std::to_string(index + 2u);
    store.Set(prefix + "FollowPass1", "0");
    store.Set(prefix + "TransferStrength", std::to_string(float(index) / 10.f));
    store.Set(prefix + "ColorStrength", std::to_string(1.f - float(index) / 10.f));
  }
  std::vector<std::string> warnings;
  settings = ui::LoadSettings(store, &warnings);
  auto frame = addon::BuildFrameSettings({.settings = &settings});
  Check(warnings.empty() && frame.controls.mask_blend_mode == 2u && frame.session.performance == 5u,
        "retired Mask key disabled automatic masking or create settings did not reach the frame");
  for (uint32_t index = 0; index < settings.passes.size(); ++index) {
    const auto strength = frame.look.later_strengths[index];
    Check(frame.look.later_controls[index] && frame.look.later_controls[index]->mask_blend_mode == 2u,
          "independent later pass lost native mask mode");
    Check(std::abs(strength.transfer - float(index) / 10.f) < 1e-6f && std::abs(strength.color - (1.f - float(index) / 10.f)) < 1e-6f,
          "per-pass strengths did not reach the frame config");
  }
  ui::SaveSettings(settings, &store);
  Check(ui::LoadSettings(store, nullptr).passes == settings.passes, "per-pass strengths changed on save/reload");
  Store fresh;
  ui::SaveSettings(settings, &fresh);
  auto restored = ui::LoadSettings(fresh, nullptr);
  Check(!fresh.Get("Mask").has_value()
        && restored.mask_blend_mode == 2u && restored.performance == 5u, "mask/create settings changed after reload");
  settings.passes[0].follow_pass1 = true;
  frame = addon::BuildFrameSettings({.settings = &settings});
  Check(frame.look.later_strengths[0] == sources::PassStrengths{}, "shared pass applied its dormant strengths");
  std::cout << "PASS automatic mask, retired Mask key ignored, native mask modes, hidden Performance, persistence and all nine per-pass strengths\n";
}

void ResetMerging() {
  using namespace std::chrono;
  const steady_clock::time_point start{};
  ngx_hooks::ResetMerger merger;
  Check(!merger.Filter(false, start), "non-reset consumed the first reset slot");
  Check(merger.Filter(true, start), "first reset was suppressed");
  Check(!merger.Filter(true, start + milliseconds(1)), "consecutive reset was not merged");
  Check(!merger.Filter(true, start + milliseconds(249)), "reset within 250 ms was not merged");
  Check(merger.Filter(true, start + milliseconds(250)), "merged resets extended the window or 250 ms boundary was suppressed");
  Check(!merger.Filter(false, start + milliseconds(499)), "non-reset became a reset");
  Check(merger.Filter(true, start + milliseconds(500)), "non-reset extended the window");
  ngx_hooks::ResetMerger other;
  Check(other.Filter(true, start + milliseconds(501)), "separate contexts shared reset history");
  std::cout << "PASS upstream Reset merging, 250 ms boundary and independent context history\n";
}

void ExposureValidity() {
  for (float game : {1.f, 2.f}) {
    sources::AutoExposure judge;
    sources::ExposureSample sample{.texture_value = game, .game = game, .metered_stops = std::log2(game), .target_stops = std::log2(game)};
    Check(!judge.Observe(sample, 0.), "first valid exposure latched");
    sample.anchor_stops = 3.f;
    Check(!judge.Observe(sample, 1. / 60.) && !judge.Latched() && judge.HeldThroughMove().value_or(0.f) > 2.f,
          "held exposure latched instead of remaining diagnostic");
    for (unsigned i = 2u; i < 100u; ++i) Check(!judge.Observe(sample, double(i) / 60.), "valid fixed exposure eventually latched");
    judge.DiscardPending();
    Check(!judge.LastGap() && !judge.HeldThroughMove(), "discard did not clear pending exposure diagnostics");
  }
  for (float stops : {6.f, -6.f}) {
    const sources::ExposureSample sample{.texture_value = std::exp2(stops), .game = std::exp2(stops)};
    sources::AutoExposure fast;
    for (unsigned i = 0u; i < 8u; ++i) Check(!fast.Observe(sample, double(i) * .01), "invalid exposure latched before one second");
    Check(fast.Observe(sample, 1.01), "sustained invalid exposure did not latch");
    Check(fast.Reason() == (stops > 0.f ? sources::AutoLatch::ABOVE : sources::AutoLatch::BELOW), "invalid exposure latch direction changed");
    fast.DiscardPending(); Check(fast.Latched(), "discard cleared a permanent exposure latch");
    sources::AutoExposure sparse;
    for (unsigned i = 0u; i < 7u; ++i) Check(!sparse.Observe(sample, double(i)), "invalid exposure latched before eight samples");
    Check(sparse.Observe(sample, 7.), "eight sustained samples did not latch");
    sources::AutoExposure interrupted;
    for (unsigned i = 0u; i < 7u; ++i) (void)interrupted.Observe(sample, double(i) * .2);
    interrupted.DiscardPending();
    Check(!interrupted.Observe(sample, 2.), "discarded samples contributed to a new latch");
  }
  std::cout << "PASS fixed exposure diagnostics, eight-sample/one-second invalidity and probe interruption\n";
}

void FencedReplyOwnership() {
  bool sent = false, in_flight = false, fresh = true;
  uint64_t pending = 0u, busy = 0u;
  bridge::BridgeWatchdog watchdog;
  const client::FencedRunState state{sent, pending, in_flight, busy, fresh, watchdog};
  const ipc::Run run{.out = 42u, .mask_fresh = 1u};
  const ipc::Reply submitted{.submitted = 1u};
  Check(!client::ApplyFencedRunResult(state, run, false, true, {}, {}), "refused RUN processed a reply");
  Check(!sent && !in_flight && pending == 0u && fresh, "refused RUN took texture ownership");
  Check(!client::ApplyFencedRunResult(state, run, true, true, submitted, {.d3d12_signalled = true}),
        "timed out RUN processed a reply");
  Check(sent && in_flight && pending == 42u && fresh, "timed out RUN lost texture ownership or consumed its mask");
  const auto later = std::chrono::steady_clock::now() + bridge::BridgeWatchdog::LIMIT + std::chrono::seconds(1);
  Check(!watchdog.Check(0u, 0u, later), "timed out RUN started the GPU watchdog without a reply");
  Check(client::ApplyFencedRunResult(state, run, true, false, {.busy = 1u}, {}), "busy reply was lost");
  Check(busy == 1u && fresh, "busy reply consumed a fresh mask");
  Check(client::ApplyFencedRunResult(state, {.out = 44u}, true, false, submitted, {}), "submitted reply was lost");
  Check(fresh, "submission without mask_fresh consumed a pending mask");
  Check(client::ApplyFencedRunResult(state, run, true, false, submitted, {.d3d12_signalled = true}), "signalled reply was lost");
  Check(!fresh && busy == 1u, "submitted fresh mask was not consumed exactly once");
  Check(watchdog.Check(0u, 0u, later).has_value(), "signalled RUN did not start the GPU watchdog");
  std::cout << "PASS fenced RUN refusal, timeout ownership, mask freshness and watchdog submission\n";
}

void DynamicTranslations() {
  const auto chinese = ui::Language::SIMPLIFIED_CHINESE;
  for (const auto text : {"Hotkey: F12", "Hotkey: key 0xff", "Hotkey: Space", "Unavailable here: test",
                          "The OpenGL bridge stopped: test", "The Vulkan bridge stopped: test"})
    Check(ui::Localize(chinese, text) != text, "live dynamic translation was removed");
  Check(ui::LocalizedLabel(chinese, "NR - performance warning###enable_warning_NR")
        == "NR - 性能警告###enable_warning_NR", "translated label changed its stable ID");
  Check(ui::Localize(chinese, "Why: ") == "当前原因：", "composed reason prefix was removed");
  const auto& native = *ui::FindSetting("NativeNrMode");
  ui::Settings settings;
  std::string previous;
  for (const auto mode : {ui::NativeNrMode::OFF, ui::NativeNrMode::PARAMETERS, ui::NativeNrMode::AFTER, ui::NativeNrMode::REPLACE}) {
    settings.native_nr_mode = mode;
    const auto body = ui::SettingTooltip(native, settings);
    Check(body.starts_with(ui::FormatSettingValue(native, settings) + ":") && body != previous,
          "native NR explanation did not follow the selected mode");
    for (size_t start = 0u; start < body.size();) {
      const size_t end = body.find('\n', start);
      const auto line = body.substr(start, end == std::string_view::npos ? end : end - start);
      Check(ui::Localize(chinese, line) != line, "native NR explanation is missing a Chinese translation");
      start = end == std::string_view::npos ? body.size() : end + 1u;
    }
    previous = body;
  }
  const auto& other = *ui::FindSetting("ForeignNr");
  Check(ui::SettingTooltip(other, settings) == other.tooltip, "unrelated setting explanation changed");
  std::cout << "PASS dynamic hotkeys, bridge diagnostics, per-mode native NR explanations and stable translated label IDs\n";
}

}  // namespace

int main() try {
  const auto* smooth_motion = ui::FindSetting("SmoothMotion");
  Check(smooth_motion && !(smooth_motion->flags & ui::setting_flags::NEXT_START), "Smooth Motion must remain a live choice");
  CustomHeightAndFov();
  PreSrCanvas();
  SliderCoalescing();
  LegacyLookRanges();
  ExternalModelChoices();
  StabilitySettings();
  ConfigPersistence();
  SkinAvailability();
  MaskAndPassStrengths();
  ResetMerging();
  ExposureValidity();
  FencedReplyOwnership();
  DynamicTranslations();
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL: " << error.what() << '\n';
  return 1;
}
