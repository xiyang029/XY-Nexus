#include "ui/overlay.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "memory_units.hpp"
#include "ui/settings_schema.hpp"
#include "nr/foveation.hpp"
#include "sources/work_size.hpp"
#include "text/hudless_messages.hpp"
#include "ui/overlay_widgets.hpp"

namespace nexus::ui {
namespace {

// The tooltip line of a highlighted option while the highlight is not the stored preference (what runs differs from what ReShade.ini holds).
std::string SavedNote(std::string_view preference) {
  return std::format("Saved: {}; it runs again by itself when it can.", preference);
}

// A condition the row cannot satisfy, said in the danger colour where its control would have been.
void WarnText(const char* text) {
  style::StyleScope warn;
  warn.Color(ImGuiCol_Text, style::tokens::kBad);
  gui::TextWrapped("%s", text);
}

bool DrawReset(const SettingDescriptor& descriptor, Settings& settings, OverlayState& state, const SetupView& setup) {
  if (descriptor.section == SettingSection::TOP || IsDefault(settings, descriptor)) return false;
  // The row's end slot as RowLabel measured it: an undo arrow in the secondary colour, the accent while the
  // pointer is over its cell, so a panel with many changed rows does not read as a column of arrows.
  const std::string default_text = descriptor.key == "MotionVectors" ? "DLSS" : FormatSettingValue(descriptor, DefaultSettings());
  const bool reset = widgets::ResetButton(descriptor.key.data(), default_text.c_str());
  if (reset) {
    state.numeric_edit.Cancel(descriptor);
    ResetSetting(&settings, descriptor);
    if (descriptor.key == "ResolutionMode") state.setup_settle.ClickedBest(SetupRow::RESOLUTION, static_cast<uint32_t>(DefaultSettings().resolution_mode), setup);
    if (descriptor.key == "MotionVectors") state.setup_settle.ClickedBest(SetupRow::MOTION, static_cast<uint32_t>(MotionPick::DLSS), setup, true);
  }
  return reset;
}

// The upsampling row is needed only when a stage uses a reduced working grid.
bool UpsamplingRowHidden(std::string_view key, const SetupView& setup, const Settings& settings) {
  if (key != "Upsampling") return false;
  const auto reduced = [](ResolutionMode mode, float percent, float percent_y) {
    return mode != ResolutionMode::FULL && (mode != ResolutionMode::CUSTOM || percent < 100.f || percent_y < 100.f);
  };
  const auto later_group_scaled = [&](const PassStageRow& row) {
    return row.starts_group
           && ((row.runs == SourcePick::AFTER_DLSS && reduced(settings.resolution_mode_after_dlss, settings.resolution_scale_after_dlss, settings.resolution_scale_after_dlss))
               || (row.runs == SourcePick::PRESENT && reduced(settings.resolution_mode_present, settings.resolution_scale_present, settings.resolution_scale_present)));
  };
  const bool reduced_any =
      settings.foveation || reduced(settings.resolution_mode, settings.resolution_scale,
                                     AsymmetricAxes(settings) ? settings.resolution_scale_y : settings.resolution_scale)
      || std::ranges::any_of(setup.pass_stages, later_group_scaled);
  return !reduced_any;
}

// Only keys and input history survive the frame. The detail picker may capture this draw's local values.
struct DetailFocus {
  struct Option {
    std::string label;
    std::string why;
  };
  std::string key;
  std::string title;
  std::string body;
  std::string why;
  std::vector<Option> options;
  int option_value = 0;
  std::function<bool(int)> pick;
};

struct DetailFrame {
  enum class Source { NONE, RETAINED, NAVIGATION, POINTER, ACTIVATION };
  DetailFocus focus;
  Source source = Source::NONE;
  ImGuiID nav_choice = 0;
  std::string_view hovered_row;

  bool Select(const OverlayState& state, std::string_view key, bool hovered, ImGuiID nav_id = 0, bool activated = false) {
    if (hovered) hovered_row = key;
    if (nav_id != 0) nav_choice = nav_id;
    const ImGuiIO& io = gui::GetIO();
    const bool pointer_changed = hovered && (state.panel_hovered_row != key || io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f);
    const bool nav_changed = nav_id != 0 && nav_id != state.panel_nav_choice && io.NavVisible;
    const Source candidate = activated ? Source::ACTIVATION : pointer_changed ? Source::POINTER
                             : nav_changed ? Source::NAVIGATION : key == state.panel_focus ? Source::RETAINED : Source::NONE;
    if (candidate <= source) return false;
    source = candidate;
    return true;
  }
};

DetailFrame& PendingDetail() {
  static thread_local DetailFrame frame;
  return frame;
}

void FocusDetailRow(const OverlayState& state, std::string_view key, const char* title,
                    std::string_view body, ImVec2 top, bool activated) {
  const bool hovered = gui::IsWindowHovered() && gui::IsMouseHoveringRect(
      top, ImVec2(widgets::row_slot_x, gui::GetCursorScreenPos().y - gui::GetStyle().ItemSpacing.y));
  auto& frame = PendingDetail();
  const ImGuiID nav = gui::IsItemFocused() ? gui::GetItemID() : 0;
  if (frame.Select(state, key, hovered, nav, activated)) {
    frame.focus = {std::string(key), title, std::string(body), {}, {}, 0, {}};
  }
}

// Both columns use the same setter. Choice details are rebuilt from this row's live value and
// availability, including when the pointer has moved over to the right column.
bool DrawChoice(OverlayState& state, std::string_view key, const char* title, const char* const* names,
                int count, int value, const std::string_view* reasons, std::string_view body,
                std::string_view disabled, std::function<bool(int)> apply) {
  const bool blocked = !disabled.empty();
  gui::BeginDisabled(blocked);
  const auto hit = widgets::ChoiceRow(key, title, names, count, value, reasons, blocked);
  gui::EndDisabled();
  auto& frame = PendingDetail();
  const bool focused = frame.Select(state, key, hit.hovered, hit.nav_id, hit.activated);
  if (focused) {
    auto& detail = frame.focus;
    detail = {std::string(key), gui::Visible(title), std::string(body), std::string(disabled), {}, value, {}};
    detail.options.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
      const auto reason = blocked ? disabled : reasons != nullptr ? reasons[i] : std::string_view();
      detail.options.push_back({names[i], std::string(reason)});
    }
  }
  const bool changed = !blocked && hit.picked >= 0 && apply(hit.picked);
  if (focused && !blocked) frame.focus.pick = std::move(apply);
  return changed;
}

// Draw a settings-schema row with its normal availability, reset and commit rules.
bool DrawRow(const SettingDescriptor& descriptor, const OverlayView& view, Settings* settings, OverlayState* state,
             const char* label_override = nullptr) {
  if (descriptor.key == "BeforeFGMotion" && ((settings->fg_present != Settings::FgPresent::BEFORE
      && !(settings->fg_multiplier == FgMultiplierOverride::OFF && settings->ui_correction == UiCorrection::ON))
      || (settings->motion_vectors != MotionVectorSource::LAUNCHPAD && settings->motion_vectors != MotionVectorSource::LUMENITE))) return false;
  std::string label(label_override ? std::string_view(label_override) : descriptor.label);
  if (descriptor.key == "ResolutionPresent") label = std::format("Resolution at {}", view.SharedPresentName(*settings));
  if (descriptor.key == "ResolutionScalePresent") label = std::format("Custom scale at {}", view.SharedPresentName(*settings));
  // Not `follows`: the SkinStructure branch below declares one (C4456).
  const bool pass_follows = (descriptor.pass != 0u && (descriptor.flags & setting_flags::PASS_SWITCH) == 0u
                             && settings->passes[descriptor.pass - 2u].follow_pass1);
  // The change field's own stabiliser is not part of shaping: it runs with Shape result off, so its rows stay (LIMITS section or not).
  const bool shaping_off = ((descriptor.section == SettingSection::RESULT || descriptor.section == SettingSection::LIMITS)
                            && descriptor.key != "ShapeResult" && descriptor.key != "StabilizeChange" && !settings->look.enabled);
  const bool stabilize_off = ((descriptor.key == "StabilizeMs" || descriptor.key == "StabilizeDetail")
                              && settings->look.stabilize == look::StabilizeMode::OFF);
  // The Adaptation rows only where the meter can be used; Auto's own rows only under Auto.
  const bool exposure_hidden = ExposureRowHidden(descriptor, *settings);
  // Split chain: a later stage group's Custom scale as Setup's.
  const bool resolution_scale_hidden =
      ((descriptor.key == "ResolutionScale" && settings->resolution_mode != ResolutionMode::CUSTOM)
       || (descriptor.key == "ResolutionScaleAfterDlss" && settings->resolution_mode_after_dlss != ResolutionMode::CUSTOM)
       || (descriptor.key == "ResolutionScalePresent" && settings->resolution_mode_present != ResolutionMode::CUSTOM));
  // Keep faces' own rows, and (fix round 1 addendum) its mask's tuning in Advanced, only while it is on.
  const bool keep_faces_tuning = descriptor.key.starts_with("FaceMask") || descriptor.key.starts_with("FaceFill") || descriptor.key == "FaceEdgeFalloff"
                                 || descriptor.key == "FaceLightingDensity" || descriptor.key == "FaceSpeckSize";
  // Split chain: a later stage's Keep faces here too.
  const bool keep_faces_here = (descriptor.key == "KeepFacesAfterDlss" || descriptor.key == "KeepFacesPresent");
  const bool keep_faces_off =
      ((descriptor.key == "FaceProtection" || descriptor.key == "LightingScale" || keep_faces_tuning || keep_faces_here) && !settings->keep_faces);
  // The fill's radius and tolerance only while it is on.
  const bool fill_off = ((descriptor.key == "FaceFillRadius" || descriptor.key == "FaceFillTolerance") && !settings->face_tuning.fill_skin);
  // These rows matter only after a choice in the row just above them, so they
  // are hidden -- not merely greyed -- until that choice is made.
  if (pass_follows || shaping_off || stabilize_off || exposure_hidden || resolution_scale_hidden || UpsamplingRowHidden(descriptor.key, view.setup, *settings)
      || keep_faces_off || fill_off) {
    return false;
  }

  gui::PushID(descriptor.key.data());
  const ImVec2 row_top = gui::GetCursorScreenPos();  // the row's own top: its tooltip is asked for over the whole row
  // On the press frame the control can start blocking window hover: sample before submitting it as well.
  const bool mouse_in_column = descriptor.kind != SettingKind::CHOICE && gui::IsWindowHovered();
  // Game state after NR only matters once NR can run inside the
  // game's frame; while no DLSS placement can run this session, it is greyed and says why.
  // The Direct3D 9Ex row is greyed the same way where it does nothing (every game but a Direct3D 9 one).
  // The VulkanNr row likewise, everywhere but a 64-bit Vulkan game.
  // The Diffuse white row on an sRGB image, where it does nothing (and the Manual exposure choice with it, below), and the Colour conversion rows
  // that do nothing on the shown encoding (ColorFixUnavailable).
  // Keep faces: its rows where it cannot run, and the face mask's view (in Advanced, far from the switch) while it is off.
  const bool keep_faces_row = (descriptor.key == "KeepFaces" || descriptor.key == "FaceProtection" || descriptor.key == "LightingScale"
                               || descriptor.key == "ShowFaceMask" || keep_faces_tuning || keep_faces_here);
  // Skin structure reaches NR only through the character-mask path; with the mask off the row is inert,
  // so it greys like the other rows that do nothing (the Keep faces twin forces its own mask and skin value).
  const std::string_view white_unavailable = DiffuseWhiteUnavailable(view.encoding);
  const std::string_view fix_unavailable = ColorFixUnavailable(descriptor.key, view.encoding);
  const std::string_view disabled_reason =
      ((descriptor.flags & setting_flags::NETWORK_PRESET) != 0u && view.legacy_runtime)                   ? std::string_view("NR 310.8 only provides the Legacy network.")
      : (descriptor.key == "StateRestore" && !view.dlss_unavailable.empty())   ? std::string_view(view.dlss_unavailable)
      : (descriptor.key == "UseD3D9Ex" && !view.d3d9ex_unavailable.empty())    ? std::string_view(view.d3d9ex_unavailable)
      : (descriptor.key == "VulkanNr" && !view.vulkan_nr_unavailable.empty()) ? std::string_view(view.vulkan_nr_unavailable)
      : (descriptor.key == "DiffuseWhiteNits" && !white_unavailable.empty())  ? white_unavailable
      : (!fix_unavailable.empty())                                               ? fix_unavailable
      : (descriptor.key == "AllowCrossQueuePasses" && !view.cross_queue_passes_available) ? std::string_view("Only for 64-bit Direct3D 12 games")
      : (keep_faces_row && !view.keep_faces_unavailable.empty())               ? std::string_view(view.keep_faces_unavailable)
      : (SkinStructureUnavailable(descriptor, *settings))              ? std::string_view("Skin structure needs the character mask on.")
      : (descriptor.key == "ShowFaceMask" && !settings->keep_faces)            ? std::string_view("Turn on Keep faces (Look) first")
                                                                               : std::string_view();
  // Contextual notes belong to the detail pane; unavailable reasons are shown separately there.
  const std::string_view detail_note =
      descriptor.key == "UICorrection" ? std::string_view(view.ui_correction_note)
      : descriptor.key == "UseD3D9Ex" && disabled_reason.empty() ? std::string_view(view.d3d9ex_readout)
      : descriptor.key == "VulkanNr" && disabled_reason.empty() ? std::string_view(view.vulkan_nr_note)
      : descriptor.key == "PassCount" ? std::string_view(view.frame_generation_warning)
                                       : std::string_view();
  const std::string_view tooltip = SettingTooltip(descriptor, *settings);
  const std::string detail_body = detail_note.empty() ? std::string(tooltip)
                                                     : std::format("{}\n\n{}", tooltip, detail_note);
  gui::BeginDisabled(!disabled_reason.empty() || (descriptor.key == "AddFrameGeneration" && view.game_owns_fg));
  bool changed = false;
  if (descriptor.key == "SkinStructure") {
    bool follows = (settings->skin_structure < 0.f);
    constexpr const char* title = "Skin follows Structure";
    const ImVec2 top = gui::GetCursorScreenPos();
    const bool edited = widgets::SwitchRow(title, "##SkinFollows", &follows);
    if (edited) {
      state->numeric_edit.Cancel(descriptor);
      settings->skin_structure = (follows ? SKIN_SAME_AS_STRUCTURE : settings->local_structure);
      changed = true;
    }
    FocusDetailRow(*state, "SkinFollows", title, descriptor.tooltip, top, edited);
  }
  if (descriptor.key == "DiffuseWhiteNits") {
    bool automatic = (settings->diffuse_white_nits <= 0.f);
    constexpr const char* title = "Automatic diffuse white";
    const ImVec2 top = gui::GetCursorScreenPos();
    const bool edited = widgets::SwitchRow(title, "##AutoDiffuseWhite", &automatic);
    if (edited) {
      state->numeric_edit.Cancel(descriptor);
      settings->diffuse_white_nits = (automatic ? 0.f : std::clamp(view.effective_diffuse_white_nits, 48.f, 500.f));
      changed = true;
    }
    FocusDetailRow(*state, "AutoDiffuseWhite", title, descriptor.tooltip, top, edited);
  }
  // A choice row draws its own caption inside ChoiceRow, so it needs no caption line of its own.
  const bool captioned = descriptor.kind != SettingKind::BOOL && descriptor.kind != SettingKind::CHOICE;
  const std::string caption = descriptor.key == "ResolutionMode" ? "Working resolution"
                            : descriptor.key == "ResolutionScale" ? "Custom scale"
                                                                  : label;
  if (captioned) {
    // Two rows (Skin follows Structure, Automatic diffuse white) drew their own label and switch just above:
    // their control goes on the line under it, from the row's control column to its end slot, and still names
    // itself there -- the switch's words say "follows", the number below has to say what it is.
    // Nothing is disabled around that label: the only row that can be inherited is SkinStructure, whose own
    // switch already carried the disable when it was drawn above.
    widgets::RowLabel(caption.c_str());
    label = "##value";
  }
  if (descriptor.key == "SkinStructure") {
    const bool follows = settings->skin_structure < 0.f;
    gui::BeginDisabled(follows);
    float skin = follows ? settings->local_structure : static_cast<float>(state->numeric_edit.Preview(descriptor, settings->skin_structure));
    bool active = false;
    const bool edited = widgets::Slider(label.c_str(), &skin, static_cast<float>(descriptor.min),
                                        static_cast<float>(SliderMax(descriptor)), "%.2f", &active);
    if (!follows) changed |= state->numeric_edit.Update(*settings, descriptor, skin, edited, active);
    gui::EndDisabled();
  } else if (descriptor.key == "DiffuseWhiteNits") {
    // An Automatic checkbox, the control greyed at the value
    // in use -- shown, not hidden, so the effective value always reads even while it is automatic.
    const bool automatic = settings->diffuse_white_nits <= 0.f;
    gui::BeginDisabled(automatic);
    float nits = automatic ? view.effective_diffuse_white_nits : static_cast<float>(state->numeric_edit.Preview(descriptor, settings->diffuse_white_nits));
    bool active = false;
    const bool edited = widgets::Slider(label.c_str(), &nits, 48.f, 500.f, "%.0f", &active);
    if (!automatic) changed |= state->numeric_edit.Update(*settings, descriptor, nits, edited, active);
    gui::EndDisabled();
  } else {
    switch (descriptor.kind) {
      case SettingKind::BOOL: {
        bool value = (descriptor.get(*settings) != 0.0);
        if (widgets::SwitchRow(descriptor.label.data(), label.c_str(), &value)) {
          if (value && !descriptor.enable_warning.empty()) {
            state->enable_warning_key = descriptor.key;
          } else {
            descriptor.set(*settings, (value ? 1.0 : 0.0));
            changed = true;
          }
        }
        break;
      }
      case SettingKind::UINT: {
        int value = static_cast<int>(state->numeric_edit.Preview(descriptor, descriptor.get(*settings)));
        const int low = static_cast<int>(descriptor.min), high = static_cast<int>(descriptor.max);
        bool active = false;
        const bool typed = descriptor.max > 100.0 && (descriptor.flags & setting_flags::SLIDER) == 0u;
        // The render scales are shares of the output, so their number carries the sign: the label names the row
        // ("Quality render scale"), the value says what it is in.
        const char* const format = IntPercentSetting(descriptor.key) ? "%d %%" : "%d";
        const bool edited = typed ? widgets::NumberField(label.c_str(), &value, descriptor.step, descriptor.fast_step, &active)
                                  : widgets::SliderInt(label.c_str(), &value, low, high, &active, format);
        changed |= state->numeric_edit.Update(*settings, descriptor, value, edited, active);
        break;
      }
      case SettingKind::FLOAT: {
        // Slider converts the stored value; its bounds are in display units.
        const float shown_scale = static_cast<float>(descriptor.display_scale);
        float value = static_cast<float>(state->numeric_edit.Preview(descriptor, descriptor.get(*settings)));
        const float high = static_cast<float>(SliderMax(descriptor)) * shown_scale;  // Ctrl+click may type past it (DescriptorMax)
        const bool percent = FloatPercentSetting(descriptor.key) || descriptor.key == "AutoExposureBlend";
        const char* const format = (percent ? "%.0f %%" : descriptor.key == "GraceSeconds" ? "%.1f"
                                                      : descriptor.key == "StabilizeMs" ? "%.0f ms" : "%.2f");
        bool active = false;
        const bool edited =
            widgets::Slider(label.c_str(), &value, static_cast<float>(descriptor.min) * shown_scale, high, format, &active, shown_scale);
        changed |= state->numeric_edit.Update(*settings, descriptor, value, edited, active);
        break;
      }
      case SettingKind::CHOICE: {
        int value = static_cast<int>(descriptor.get(*settings));
        if ((descriptor.flags & setting_flags::NETWORK_PRESET) != 0u && view.legacy_runtime) value = 1;
        const int count = static_cast<int>(descriptor.choices.size());
        if (count > 0) {
          std::vector<const char*> choices(static_cast<size_t>(count));
          for (int index = 0; index < count; ++index) {
            choices[static_cast<size_t>(index)] = descriptor.choices[static_cast<size_t>(index)].data();  // literals: NUL-terminated
          }
          // One reason per option; an option with one is stepped over, never landed on (the schema carries no
          // per-option text, so the column's radio list says what each choice is and this says which can run).
          std::vector<std::string_view> why(static_cast<size_t>(count));
          int shown = std::clamp(value, 0, count - 1);
          std::string note;
          if (descriptor.key == "ResolutionMode" || descriptor.key == "ResolutionAfterDlss" || descriptor.key == "ResolutionPresent") {
            // The entries that cannot run now carry their reason, and the preview is the mode that runs.
            // Split chain: a later stage group's Resolution greys the same entries (Match game reads the same DLSS render size),
            // but its preview is its own stored mode, since Setup's highlight is pass 1's.
            const bool setup_row = (descriptor.key == "ResolutionMode");
            const size_t stored_index = std::min(static_cast<size_t>(value), static_cast<size_t>(count - 1));
            const size_t highlighted = std::min(setup_row ? static_cast<size_t>(view.setup.resolution) : stored_index,
                                               static_cast<size_t>(count - 1));
            shown = static_cast<int>(highlighted);
            const OptionState& stored = view.setup.resolution_options[stored_index];
            if (highlighted != stored_index && (stored.why.empty() || stored.temporary)) {  // a fixed cause never clears: no promise
              note = SavedNote(choices[stored_index]);
            }
            for (int index = 0; index < count; ++index) {
              const OptionState& option = view.setup.resolution_options[static_cast<size_t>(index)];
              if (!option.why.empty() && (setup_row || static_cast<size_t>(index) != highlighted)) {
                why[static_cast<size_t>(index)] = option.why;
              }
            }
          } else if (descriptor.key == "PresentWithFrameGen") {
            why[static_cast<size_t>(Settings::FgPresent::BEFORE)] = view.before_fg_unavailable;
          } else if (descriptor.key == "VulkanNr" && disabled_reason.empty()) {
            // Native greyed where it cannot run, with why; the highlight is the route that runs. Direct3D 12 too.
            why[static_cast<size_t>(VulkanNrMode::NATIVE)] = view.vulkan_native_unavailable;
            why[static_cast<size_t>(VulkanNrMode::DIRECT3D_12)] = view.vulkan_d3d12_unavailable;
            if (view.vulkan_nr_running) {
              shown = static_cast<int>(*view.vulkan_nr_running);
            }
          }
          const std::string body = note.empty() ? detail_body : std::format("{}\n{}", detail_body, note);
          changed |= DrawChoice(*state, descriptor.key, caption.c_str(), choices.data(), count, shown, why.data(), body,
              disabled_reason,
              [settings, state, row = &descriptor](int picked) {
                if (row->key == "PresentWithFrameGen" && picked == static_cast<int>(Settings::FgPresent::AFTER)) {
                  state->confirm_present_stage = false;
                  state->enable_warning_key = row->key;
                  return false;
                }
                row->set(*settings, static_cast<double>(picked));
                if (row->key == "ResolutionMode") state->setup_settle.Clicked(SetupRow::RESOLUTION, static_cast<uint32_t>(picked));
                return true;
              });
        }
        break;
      }
      case SettingKind::TEXT: {
        std::string text(descriptor.get_text(*settings));
        if (widgets::TextField(label.c_str(), &text)) {
          descriptor.set_text(*settings, text);
          changed = true;
        }
        break;
      }
      case SettingKind::KEY: break;  // the Enable hotkey is drawn beside Enable
    }
  }
  if (descriptor.kind != SettingKind::CHOICE) {
    // Test the full row: the last ImGui item may only be the slider value. Exclude the reset cell.
    const float row_bottom = gui::GetCursorScreenPos().y - gui::GetStyle().ItemSpacing.y;
    const float row_right = (std::min)(widgets::row_slot_x, gui::GetWindowPos().x + gui::GetWindowSize().x);
    const bool over_row = (mouse_in_column || gui::IsWindowHovered())
                          && gui::IsMouseHoveringRect(ImVec2(gui::GetWindowPos().x, row_top.y), ImVec2(row_right, row_bottom));
    auto& frame = PendingDetail();
    if (frame.Select(*state, descriptor.key, over_row)) {
      frame.focus = {std::string(descriptor.key), gui::Visible(caption), detail_body,
                     std::string(disabled_reason), {}, 0, {}};
    }
  }
  // The reset arrow here, on the control's own line: RowLabel reserved its slot before the control was drawn, so
  // drawing it earlier moved the cursor to the row's end and the control itself wrapped to a new line. It has to
  // stay after the control so the arrow remains on the same line.
  changed |= DrawReset(descriptor, *settings, *state, view.setup);
  gui::EndDisabled();
  gui::PopID();
  return changed;
}

bool DrawEnableWarning(Settings* settings, OverlayState* state, bool explicit_dlss) {
  if (state->enable_warning_key.empty()) return false;
  const auto& descriptor = *FindSetting(state->enable_warning_key);
  const bool frame_gen = descriptor.key == "PresentWithFrameGen";
  // The visible title can be translated without changing the ImGui ID.
  const std::string title = std::format("{} - performance warning###enable_warning_{}", descriptor.label, descriptor.key);
  bool open = true;
  const bool enable = widgets::ConfirmDialog(title.c_str(), descriptor.enable_warning,
      frame_gen ? "Keep current mode" : "Keep disabled", "Enable anyway", open, style::tokens::kDialogWidth);
  if (!open) state->enable_warning_key = {};
  if (enable) {
    descriptor.set(*settings, 1.0);
    if (frame_gen && state->confirm_present_stage) {
      SetSourcePick(settings, SourcePick::PRESENT, explicit_dlss);
      state->setup_settle.Clicked(SetupRow::STAGE, static_cast<uint32_t>(SourcePick::PRESENT));
    }
  }
  return enable;
}

// Later passes get their stage and availability from the resolved chain.
bool DrawPassStageRow(const SettingDescriptor& descriptor, const OverlayView& view, Settings* settings, OverlayState* state) {
  const auto& row = view.setup.pass_stages[descriptor.pass - 2u];
  const auto stored = static_cast<size_t>(settings->passes[descriptor.pass - 2u].stage);
  const auto shown = static_cast<size_t>(row.shown);
  const std::array names{descriptor.choices[0].data(), NR_STAGE_NAMES[0], NR_STAGE_NAMES[1], view.SharedPresentName(*settings)};
  const std::string label(descriptor.label);
  std::string tooltip(descriptor.tooltip);
  if (shown != stored && (row.options[stored].why.empty() || row.options[stored].temporary)) {
    tooltip += "\n" + SavedNote(names[stored]);
  }
  std::array<std::string_view, 4> why{};
  for (size_t i = 0; i < why.size(); ++i) why[i] = row.options[i].why;
  const std::string_view blocked = !view.setup.split_capable ? ONE_STAGE_REASON : view.setup.stopped ? "NR has stopped" : "";
  gui::PushID(descriptor.key.data());
  bool changed = DrawChoice(*state, descriptor.key, label.c_str(), names.data(), static_cast<int>(names.size()),
                            static_cast<int>(shown), why.data(), tooltip, blocked,
      [settings, row = &descriptor, stored](int picked) {
        if (static_cast<size_t>(picked) == stored) return false;
        row->set(*settings, static_cast<double>(picked));
        return true;
      });
  gui::BeginDisabled(!blocked.empty());
  changed |= DrawReset(descriptor, *settings, *state, view.setup);
  gui::EndDisabled();
  gui::PopID();
  return changed;
}

// The Motion vectors row -- Off / DLSS / Launchpad / Lumenite -- from Setup, as the NR stage row.
bool DrawMotionRow(const OverlayView& view, Settings* settings, OverlayState* state) {
  gui::PushID("MotionVectors");
  static constexpr std::array<const char*, 4> OPTIONS = {"Off", "DLSS", "Launchpad", "Lumenite"};
  std::array<std::string_view, 4> tips = {
      "No motion vectors, anywhere.",
      "The game's own DLSS motion vectors: bound directly inside the frame, and copied for Present when "
      "NR stage is Present.",
      "iMMERSE Launchpad on, and Nexus.fx's Nexus technique below it. The presented image only.",
      "LumeniteFX's Kernel on, and Nexus.fx's Nexus technique below it. The presented image only. Auto uses Launchpad when both are on.",
  };
  std::array<std::string_view, 4> why = {};
  for (size_t index = 0u; index < why.size(); ++index) {
    why[index] = view.setup.motion_options[index].why;
  }
  const MotionPick preferred = MotionPickOf(*settings);
  const int shown = static_cast<int>(view.setup.motion);
  std::string tip_note;
  const OptionState& stored_motion = view.setup.motion_options[static_cast<size_t>(preferred)];
  if (view.setup.motion != preferred && (stored_motion.why.empty() || stored_motion.temporary)) {  // a fixed cause never clears: no promise
    const std::string_view stored = (settings->motion_vectors == MotionVectorSource::AUTO ? std::string_view("Auto") : std::string_view(OPTIONS[static_cast<size_t>(preferred)]));
    tip_note = SavedNote(stored);
  }
  if (!tip_note.empty()) {
    tip_note = std::format("{}\n{}", tips[static_cast<size_t>(shown)], tip_note);
    tips[static_cast<size_t>(shown)] = tip_note;
  }
  bool changed = DrawChoice(*state, "MotionVectors", "Motion vectors", OPTIONS.data(), static_cast<int>(OPTIONS.size()),
                            shown, why.data(), tips[static_cast<size_t>(shown)], {},
      [settings, state](int picked) {
        SetMotionPick(settings, static_cast<MotionPick>(picked));
        state->setup_settle.Clicked(SetupRow::MOTION, static_cast<uint32_t>(picked));
        return true;
      });
  changed |= DrawReset(*FindSetting("MotionVectors"), *settings, *state, view.setup);
  gui::PopID();
  return changed;
}

// The NR stage row -- Pre-DLSS / After DLSS / Before Framegen / On Present -- as one ordinary choice row.
// It replaced the pipeline diagram (2026-11-23): the six drawn nodes said nothing these four names do not,
// and the diagram took a third of the card. The last two names share SourcePick::PRESENT, so Present while
// frame generation is on goes through the same warning dialog the diagram opened, because it changes what
// the generated frames see.
bool DrawStageRow(const OverlayView& view, Settings* settings, OverlayState* state) {
  static constexpr std::array<const char*, 4> TIPS = {
      "Run pass 1 on the game's render-resolution input before DLSS upscales it.",
      "Run pass 1 on the upscaled image before the game's remaining post-processing.",
      "Run Present passes on the finished real frame before Streamline frame generation.",
      "Run Present passes at ReShade's Present placement. With downstream ReShade this includes generated frames."};
  gui::PushID("Source");
  bool changed = false;
  const bool before_framegen = (view.frame_generation_active && settings->fg_present == Settings::FgPresent::BEFORE)
      || (settings->fg_multiplier == FgMultiplierOverride::OFF && settings->ui_correction == UiCorrection::ON
          && view.before_fg_unavailable.empty());
  const SourcePick preferred = SourcePickOf(*settings, view.dlss_explicit);
  const size_t shown = preferred == SourcePick::PRESENT ? (before_framegen ? 2u : 3u) : static_cast<size_t>(preferred);
  std::array<std::string_view, 4> why = {};
  for (size_t index = 0u; index < why.size(); ++index) {
    const auto source = static_cast<SourcePick>((std::min)(index, size_t{2}));
    std::string_view reason = view.setup.stage_options[static_cast<size_t>(source)].why;
    // Present's "turn Present with frame generation on" note explains a switch, not this row's own choice.
    if (source == SourcePick::PRESENT && reason == FG_PRESENT_OFF_REASON) reason = {};
    // Before Framegen has no setting of its own: what blocks it is the game's Streamline integration.
    if (index == 2u && !view.before_fg_unavailable.empty()) reason = view.before_fg_unavailable;
    why[index] = reason;
  }
  std::string tip = shown == 0u && view.setup.before_upscaling_on_rr ? "NR works on Ray Reconstruction's input." : TIPS[shown];
  // What runs differs from what is stored (a temporary fallback): say what is stored, as the Motion row does.
  const OptionState& stored = view.setup.stage_options[static_cast<size_t>(preferred)];
  if (view.setup.stage != preferred && (stored.why.empty() || stored.temporary)) {
    tip += '\n';
    tip += SavedNote(StageLabel(preferred, before_framegen));
  }
  changed |= DrawChoice(*state, "Source", "NR stage", NR_STAGE_NAMES.data(), static_cast<int>(NR_STAGE_NAMES.size()),
                        static_cast<int>(shown), why.data(), tip, view.setup.stopped ? "NR has stopped" : "",
      [&view, settings, state](int picked) {
        const auto source = static_cast<SourcePick>((std::min)(picked, 2));
        if (picked == 3 && view.frame_generation_active && settings->fg_present != Settings::FgPresent::AFTER) {
          state->confirm_present_stage = true;
          state->enable_warning_key = "PresentWithFrameGen";
          return false;
        }
        SetSourcePick(settings, source, view.dlss_explicit);
        if (picked == 2) settings->fg_present = Settings::FgPresent::BEFORE;
        state->setup_settle.Clicked(SetupRow::STAGE, static_cast<uint32_t>(source));
        return true;
      });
  if (!IsDefault(*settings, *FindSetting("Source")) || !IsDefault(*settings, *FindSetting("PreUpscale"))) {
    if (widgets::ResetButton("Source", view.dlss_explicit ? "Present on Vulkan" : "After DLSS")) {
      const SourcePick pick = view.dlss_explicit ? SourcePick::PRESENT : SourcePick::AFTER_DLSS;
      SetSourcePick(settings, pick, view.dlss_explicit);
      state->setup_settle.ClickedBest(SetupRow::STAGE, static_cast<uint32_t>(pick), view.setup);
      changed = true;
    }
  }
  gui::PopID();
  return changed;
}

// The target row shows the grid that will actually run: with edge scaling on, the warped extent.
nr::Size FovAdjustedSize(nr::Size uniform, const OverlayView& view, const Settings& settings) {
  const nr::Size out = view.output_size.Empty() ? view.first_stage_input : view.output_size;
  if (out.Empty()) return uniform;
  const nr::foveation::Plan plan = sources::FoveatedWorkPlan(
      settings.foveation,
      {settings.foveation_width, settings.foveation_height, settings.foveation_falloff_x, settings.foveation_falloff_y, settings.foveation_edge_x, settings.foveation_edge_y},
      out, uniform);
  return {plan.width, plan.height};
}

void DrawWorkingSize(const OverlayView& view, const Settings& settings) {
  nr::Size input = view.first_stage_input;
  if (input.Empty() && view.setup.stage == SourcePick::PRESENT) input = view.output_size;
  nr::Size size = view.first_stage_canvas;
  if (settings.resolution_mode == ResolutionMode::CUSTOM && !input.Empty()) {
    const auto axes = sources::CustomWorkScale::FromPercent(settings.resolution_scale, settings.resolution_scale_y, settings.resolution_asymmetric);
    size = sources::WorkSize(input.width * axes.width, input.height * axes.height, input);
    size = FovAdjustedSize(size, view, settings);
  } else if (size.Empty() && settings.resolution_mode == ResolutionMode::FULL && view.setup.stage == SourcePick::PRESENT) {
    size = input;
    size = FovAdjustedSize(size, view, settings);
  }
  if (view.setup.stage == SourcePick::BEFORE_UPSCALING) size = sources::PreSrCanvasSize(size);
  const bool pending = !size.Empty() && !view.first_stage_canvas.Empty() && size != view.first_stage_canvas;
  widgets::NextGap(style::BlockGap());
  const std::string dimensions = size.Empty() ? gui::Display("Unknown") : std::format("{} × {}", size.width, size.height);
  const float right = gui::GetCursorScreenPos().x + gui::GetContentRegionAvail().x - style::BlockGap();
  widgets::Readout(pending ? "Target NR size" : "NR working size", dimensions.c_str(), right);
  if (!view.output_size.Empty()) {
    const std::string output = std::format("{} × {}", view.output_size.width, view.output_size.height);
    widgets::NextGap(style::RowGap());
    widgets::Readout("Output", output.c_str(), right);
  }
}

// The DLSS / Reflex tab's sub-captions: the first row of each group names the group. The rows are drawn in
// schema order, so these keys are where a group begins.
constexpr const char* DlssReflexGroup(std::string_view key) {
  if (key == "DLSSPresetDLAA") return "DLSS presets";
  if (key == "DLSSRenderScaleDLAA") return "DLSS render scale";
  if (key == "AddFrameGeneration") return "Frame generation";
  if (key == "SmoothMotion") return "Smooth Motion";
  if (key == "ReflexMode") return "Reflex";
  if (key == "RayReconstructionPreset") return "Ray Reconstruction";
  if (key == "XmxGenerator") return "XMX";
  return nullptr;
}

bool DrawDlssReflexTab(const OverlayView& view, Settings* settings, OverlayState* state) {
  bool changed = false;
  const char* group = nullptr;
  for (const SettingDescriptor& descriptor : SettingsSchema()) {
    if (descriptor.section != SettingSection::DLSS_REFLEX || descriptor.kind == SettingKind::KEY) continue;
    if (sizeof(void*) != 8 && descriptor.key == "ReflexFpsCapEnabled") continue;
    if (sizeof(void*) != 8 && descriptor.key == "SmoothMotion") continue;
    // The 32-bit add-on has no added-FG, FG preset, multiplier or Dynamic MFG implementation.
    if (sizeof(void*) != 8
        && (descriptor.key == "AddFrameGeneration" || descriptor.key == "DLSSFGPreset"
            || descriptor.key == "FGMultiplier" || descriptor.key == "DynamicMFG"
            || descriptor.key == "DynamicMFGTargetFps")) continue;
    if (const char* const next = DlssReflexGroup(descriptor.key); next != nullptr && next != group) {
      widgets::GroupHeading(next, nullptr, group != nullptr);
      group = next;
    }
    const char* label = nullptr;
    if (descriptor.key == "XmxGenerator") label = "Intel XeFG generator";
    if (descriptor.key == "ReflexMode") label = "Mode";
    if (descriptor.key == "ReflexFpsCap") label = "FPS cap";
    changed |= DrawRow(descriptor, view, settings, state, label);
  }
  // What actually runs, gathered in one place at the bottom: a row says what was asked for, these say what the
  // runtime is doing with it.
  const std::array<const std::string*, 10> live = {&view.dlss_live_line,     &view.added_fg_line,
                                                  &view.fg_hud_inputs_line, &view.fg_hud_tags_line,
                                                  &view.fg_multiplier_line, &view.dynamic_mfg_line, &view.frame_rate_line,
                                                  &view.reflex_live_line, &view.xmx_live_line, &view.smooth_motion_line};
  if (std::ranges::any_of(live, [](const std::string* line) { return !line->empty(); })) {
    widgets::GroupHeading("Currently", nullptr, true);
    for (const std::string* line : live) {
      if (!line->empty()) widgets::SecondaryWrapped(line->c_str());
    }
  }
  return changed;
}

bool DrawSetupGroups(const OverlayView& view, Settings* settings, OverlayState* state) {
  bool changed = false;
  changed |= DrawMotionRow(view, settings, state);
  widgets::NextGap(style::BlockGap());
  changed |= DrawRow(*FindSetting("PassCount"), view, settings, state);
  widgets::GroupHeading("NR processing", "Pass 1 defaults", true);
  changed |= DrawRow(*FindSetting("Preset"), view, settings, state);
  changed |= DrawRow(*FindSetting("ResolutionMode"), view, settings, state);
  changed |= DrawRow(*FindSetting("ResolutionScale"), view, settings, state);
  // Anamorphic (2026-10-29): Custom's two axes apart, under the mode they belong to.
  if (settings->resolution_mode == ResolutionMode::CUSTOM) {
    changed |= DrawRow(*FindSetting("ResolutionAsymmetric"), view, settings, state);
    if (settings->resolution_asymmetric) changed |= DrawRow(*FindSetting("ResolutionScaleY"), view, settings, state);
  }
  changed |= DrawRow(*FindSetting("Upsampling"), view, settings, state);
  // The rows stay at every Resolution mode: edge scaling acts on whichever grid the axes land on.
  changed |= DrawRow(*FindSetting("Foveation"), view, settings, state);
  if (settings->foveation) {
    changed |= DrawRow(*FindSetting("FoveationWidth"), view, settings, state);
    changed |= DrawRow(*FindSetting("FoveationHeight"), view, settings, state);
    changed |= DrawRow(*FindSetting("FoveationFalloffX"), view, settings, state);
    changed |= DrawRow(*FindSetting("FoveationFalloffY"), view, settings, state);
    changed |= DrawRow(*FindSetting("FoveationEdgeX"), view, settings, state);
    changed |= DrawRow(*FindSetting("FoveationEdgeY"), view, settings, state);
  }
  return changed;
}

bool DrawLookGroups(const OverlayView& view, Settings* settings, OverlayState* state) {
  bool changed = false;
  widgets::GroupHeading("Image", "Pass 1", true);
  for (const char* key : {"Style", "Intensity", "LocalStructure", "LocalTone"}) {
    changed |= DrawRow(*FindSetting(key), view, settings, state);
  }
  widgets::GroupHeading("Characters", nullptr, true);
  for (const char* key : {"AutoMask", "SkinStructure", "KeepFaces", "FaceProtection", "LightingScale"}) {
    changed |= DrawRow(*FindSetting(key), view, settings, state);
  }
  return changed;
}

}  // namespace

void FinishSetup(OverlayView* view, OverlayState* state, const void* device, const SetupFacts& facts, std::chrono::steady_clock::time_point now) {
  if (state->setup_device != device) {
    state->setup_device = device;
    state->activity_since = {};
    state->activity_seconds = 0.0;
    state->setup_settle.Reset();
  }
  view->first_stage_input = facts.frame;
  view->first_stage_canvas = facts.canvas.Empty() ? facts.work : facts.canvas;
  view->setup = state->setup_settle.Update(ResolveSetup(facts), now);
  if (view->card.working) {
    view->live = BuildLiveCard(facts, view->setup);
  }
}

void OverlayView::AddStartupLocks(const Settings& settings, bool vulkan, bool d3d9) {
  if (d3d9 && (settings.startup_latches & Settings::LATCH_D3D9EX)) {
    safety_locks.push_back({"Direct3D 9Ex", "The previous 9Ex startup ended before the first frame.", &Settings::use_d3d9ex});
  }
  if (vulkan && (settings.startup_latches & Settings::LATCH_VK_DEVICE)) {
    safety_locks.push_back({"Vulkan device adjustments", "The previous startup ended before the adjusted device presented a frame.", &Settings::adjust_vulkan_devices});
  }
  if (vulkan && (settings.startup_latches & Settings::LATCH_VK_NGX)) {
    safety_locks.push_back({"Vulkan NGX device extensions", "The previous startup with these extensions ended before the first frame.", &Settings::adjust_vulkan_devices_for_ngx});
  }
}

// ---------------------------------------------------------------------------------------------------------
// The panel (2026-11-23). One window with its own chrome: a title row, capsule tabs, a column of settings and a
// column that explains whatever the pointer is on.
// The tabs are the panel's jobs, not new settings -- every row is still drawn by DrawRow from the schema, so a
// row on this tab and a row on that one cannot drift apart, and no setting exists here that is not in ReShade.ini.
// ---------------------------------------------------------------------------------------------------------
namespace panel {
enum Tab : int { GENERAL, LOOK, LAYERS, FIXES, DLSS_REFLEX, ADVANCED, PROFILES, COUNT };
inline constexpr std::array<const char*, COUNT> kNames{"General", "Look", "Layers", "Fixes", "DLSS / Reflex", "Advanced", "Profiles"};
// What the detail column says before the pointer rests on a row.
inline constexpr std::array<const char*, COUNT> kBlurb{
    "Turns NR on, sets hotkeys and the language, and shows the current status.",
    "Where the passes run, the size they work at, and the look of pass 1 and of every additional pass.",
    "Result shaping, NR change stabilisation, and HUD settings.",
    "Colour, exposure and motion repair.",
    "DLSS and Reflex overrides, frame generation, and their current runtime status.",
    "Routing, memory, logging, and recorded passes."};
}  // namespace panel

// One schema row group: the rows every tab body draws, in schema order, grouped so the label column is shared.
bool DrawRows(const OverlayView& view, Settings* settings, OverlayState* state, std::initializer_list<std::string_view> keys) {
  bool changed = false;
  for (const auto key : keys) changed |= DrawRow(*FindSetting(key), view, settings, state);
  return changed;
}

// A virtual-key code as the name the keyboard gave it, so both hotkeys and the footer print the same words.
std::string KeyName(uint32_t key) {
  if (key >= VK_F1 && key <= VK_F24) return std::format("F{}", key - VK_F1 + 1u);
  if (key == 0u) return {};
  std::array<wchar_t, 64> key_name = {};
  const auto scan_code = static_cast<LONG>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC) << 16u);
  const int length = GetKeyNameTextW(scan_code, key_name.data(), static_cast<int>(key_name.size()));
  if (length <= 0) return std::format("key {:#04x}", key);
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, key_name.data(), length, nullptr, 0, nullptr, nullptr);
  std::string utf8(static_cast<size_t>(bytes), '\0');
  WideCharToMultiByte(CP_UTF8, 0, key_name.data(), length, utf8.data(), bytes, nullptr, nullptr);
  return utf8;
}

// The key capture button shared by the hotkey rows. Returns true when the captured key changed.
bool DrawHotkeyButton(const OverlayView& view, const SettingDescriptor& descriptor,
                      uint32_t* key, OverlayState* state, uint32_t other_key, uint32_t third_key) {
  const bool capturing = state->capturing_hotkey == descriptor.key;
  const char* label = descriptor.label.data();
  const ImVec2 top = gui::GetCursorScreenPos();
  widgets::RowLabel(label, descriptor.tooltip.data());
  std::string key_label;
  if (!capturing) {
    const std::string name = KeyName(*key);
    key_label = name.empty() ? "Hotkey: none" : "Hotkey: " + name;
  }
  const auto hit = widgets::KeyCaptureButton(label, key_label.c_str(), capturing);
  FocusDetailRow(*state, descriptor.key, label, descriptor.tooltip, top, hit.clicked || hit.right_clicked);
  bool changed = false;
  if (capturing) {
    state->capture_seen = std::chrono::steady_clock::now();  // a capture the tab stops drawing ends on its own
    if (hit.right_clicked) {
      *key = 0u;
      state->capturing_hotkey = {};
      changed = true;
    } else if (view.last_key_pressed != 0u) {
      state->key_captured_this_frame = true;
      if (view.last_key_pressed == VK_ESCAPE) {
        state->capturing_hotkey = {};
      } else if (HotkeyInUse(view.last_key_pressed, other_key, third_key)) {
        state->hotkey_conflict = true;
      } else {
        *key = view.last_key_pressed;
        changed = true;
        state->capturing_hotkey = {};
      }
    }
    if (!state->capturing_hotkey.empty() && state->hotkey_conflict) {
      WarnText("Hotkey already in use.");
    }
    return changed;
  }
  if (hit.clicked) {
    state->capturing_hotkey = descriptor.key;
    state->hotkey_conflict = false;
    state->capture_seen = std::chrono::steady_clock::now();
  } else if (hit.right_clicked && *key != 0u) {
    *key = 0u;
    changed = true;
  }
  widgets::ItemTooltip("Click, then press a key. Right-click clears it.");
  return changed;
}

// The title band doubles as the panel's drag handle.
bool DrawPanelHeader(OverlayState* state) {
  const float height = style::HeaderHeight();
  const ImVec2 at = gui::GetCursorScreenPos();
  const float width = (std::max)(1.f, gui::GetContentRegionAvail().x);
  const float cross = (std::min)(width, style::CloseSize());
  // The grab area is the whole band above the close button, not just the content line: the window's padding strip
  // (the very top of the panel, before the header's cursor) is part of it too, or dragging there does nothing.
  const ImVec2 drag_min = gui::GetWindowPos();
  const ImVec2 drag_max(at.x + (std::max)(1.f, width - cross - style::RowGap()), at.y + height);
  gui::SetCursorScreenPos(drag_min);
  ImGui::InvisibleButton("##panel_drag", ImVec2((std::max)(1.f, drag_max.x - drag_min.x), (std::max)(1.f, drag_max.y - drag_min.y)));
  gui::SetCursorScreenPos(at);
  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
    const ImVec2 delta = gui::GetIO().MouseDelta;
    // Position bounds are applied by DrawOverlayWindow. Allow the panel to cross the display edge while dragging;
    // its visible title strip remains the grab handle so it can always be brought back.
    state->panel_x += delta.x;
    state->panel_y += delta.y;
  }
  ImDrawList* draw = gui::GetWindowDrawList();
  const float center_y = at.y + height * 0.5f;
  const float close_x = at.x + width - cross;
  const float title_limit = close_x - style::RowGap();
  ImGui::PushFont(PanelBoldFont(), ImGui::GetStyle().FontSizeBase * style::tokens::kTitleScale);
  const std::string title = widgets::Ellipsize(gui::Display("XY Nexus").c_str(), title_limit - at.x);
  widgets::DrawAlignedText(draw, {at.x, center_y}, style::ToU32(style::tokens::kTextPrimary), title.c_str(), false);
  ImGui::PopFont();
  gui::SetCursorScreenPos(ImVec2(close_x, at.y + (height - cross) * 0.5f));
  if (widgets::ActionButton(style::icons::Action::Close, "###panel_close", {cross, cross})) return true;
  gui::SetCursorScreenPos({at.x, at.y + height + style::RowGap()});
  return false;
}

// The columns carry NoScrollWithMouse so a wheel notch is handled once, by the column under the pointer.
void ScrollColumnWithWheel() {
  const ImGuiIO& io = gui::GetIO();
  if (io.MouseWheel == 0.f || io.WantTextInput || !gui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) return;
  const float range = gui::GetScrollMaxY();
  if (range <= 0.f) return;
  const float step = gui::GetTextLineHeight() * style::tokens::kScrollLines;
  gui::SetScrollY(std::clamp(gui::GetScrollY() - io.MouseWheel * step, 0.f, range));
}

// The tab bar owns reset commands so the content can start directly with its first control or group.
std::span<const SettingSection> PanelSections(int tab) {
  static constexpr SettingSection look[] = {SettingSection::PLACEMENT, SettingSection::LOOK, SettingSection::PASSES};
  static constexpr SettingSection layers[] = {SettingSection::RESULT, SettingSection::LIMITS, SettingSection::HUD};
  static constexpr SettingSection fixes[] = {SettingSection::FIXES_COLOR, SettingSection::FIXES_GUIDES};
  static constexpr SettingSection dlss[] = {SettingSection::DLSS_REFLEX};
  static constexpr SettingSection advanced[] = {SettingSection::ADVANCED};
  switch (tab) {
    case panel::LOOK: return look;
    case panel::LAYERS: return layers;
    case panel::FIXES: return fixes;
    case panel::DLSS_REFLEX: return dlss;
    case panel::ADVANCED: return advanced;
    default: return {};
  }
}

bool DrawPanelTabs(const OverlayView& view, Settings* settings, OverlayState* state) {
  int tab = state->panel_tab;
  const auto sections = PanelSections(tab);
  const char* label = "Reset";
  bool enabled = false;
  if (tab == panel::GENERAL) {
    label = "Restore all defaults";
    enabled = true;
  } else if (tab == panel::PROFILES) {
    label = "Refresh";
    enabled = state->profiles.action == Profiles::Action::None;
  } else {
    enabled = std::ranges::any_of(sections, [settings](SettingSection section) { return SectionChanged(*settings, section); });
  }

  bool action_pressed = false;
  if (widgets::TabBar("##panel_tabs", panel::kNames, &tab, label, enabled, &action_pressed)) {
    state->panel_tab = tab;
    state->profiles.action = Profiles::Action::None;
    state->profiles.refresh_pending = true;
    // Start the slide/fade on the click frame itself: DrawOverlayWindow would otherwise restart it next
    // frame, flashing the new tab at full alpha for one frame before the transition begins.
    state->panel_tab_transition_started = ImGui::GetTime();
    state->panel_animation_tab = tab;
    state->panel_focus.clear();
    if (tab == panel::LOOK) state->panel_focus = "Source";
  }
  widgets::NextGap(style::BlockGap());
  if (!action_pressed) return false;
  if (tab == panel::PROFILES) {
    state->profiles.refresh_pending = true;
    return false;
  }
  if (tab == panel::GENERAL) {
    state->confirm_restore = true;
    return false;
  }
  state->numeric_edit.Cancel();
  for (SettingSection section : sections) ResetSection(settings, section);
  if (tab == panel::LOOK) {
    const Settings& defaults = DefaultSettings();
    state->setup_settle.ClickedBest(SetupRow::STAGE, static_cast<uint32_t>(SourcePickOf(defaults, view.dlss_explicit)), view.setup);
    state->setup_settle.ClickedBest(SetupRow::MOTION, static_cast<uint32_t>(MotionPickOf(defaults)), view.setup, true);
    state->setup_settle.ClickedBest(SetupRow::RESOLUTION, static_cast<uint32_t>(defaults.resolution_mode), view.setup);
  }
  return true;
}

// The status card: what the panel says about the running frames, in the same words it used before the tabs.
// Prefer recorded stages to the live estimate in both status summaries.
std::string RunningStages(const OverlayView& view) {
  std::string recorded;
  for (size_t i = 0; i < view.stage_runs.size(); ++i) {
    if (view.stage_runs[i].count == 0) continue;
    if (!recorded.empty()) recorded += " · ";
    recorded += gui::Display(NR_STAGE_NAMES[i]);
  }
  return recorded.empty() ? view.live.stage : recorded;
}

void DrawStatusPanel(const OverlayView& view, OverlayState* state) {
  const StatusCard& card = view.card;
  // The standalone preview has no runtime card.
  if (card.title.empty() && card.reason.empty() && card.before_fg_note.empty() && card.fixes.empty()
      && !card.working && card.button == CardButton::NONE) return;
  widgets::NextGap(style::BlockGap());
  constexpr auto flags = ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened;
  if (gui::BeginChild("##status_card", {}, flags, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    if (!card.title.empty()) {
      widgets::Heading(card.title.c_str());
      widgets::NextGap(style::RowGap());
    }
    if (card.working) {
      const bool show_hudless = view.hudless_on_card && !view.hudless_line.empty();
      const std::string stages = RunningStages(view);
      const std::pair<const char*, const std::string*> rows[] = {
          {"Running at", &stages},
          {"Motion vectors", &view.live.motion},
          {"Backend", view.details_backend.empty() ? nullptr : &view.details_backend},
          {"Resolution", &view.live.resolution},
          {text::HUDLESS_DETAILS_LABEL.data(), show_hudless ? &view.hudless_line : nullptr},
      };
      float label_width = 0.f;
      for (const auto& [label, value] : rows) {
        if (value) label_width = (std::max)(label_width, gui::CalcTextSize(label).x);
      }
      label_width = style::SnapUp(label_width) + style::BlockGap();
      const bool two_columns = gui::GetContentRegionAvail().x >=
          label_width + gui::GetFontSize() * style::tokens::kStatusValueMinEm;
      {
        style::StyleScope readouts;
        readouts.Var(ImGuiStyleVar_CellPadding, {0.f, 0.f});
        constexpr auto table_flags = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings
            | ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_NoPadInnerX;
        if (gui::BeginTable("##status_readouts", two_columns ? 2 : 1, table_flags)) {
          if (two_columns) gui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, label_width);
          gui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
          for (const auto& [label, value] : rows) {
            if (!value) continue;
            gui::TableNextRow();
            gui::TableNextColumn();
            widgets::SecondaryWrapped(label);
            if (two_columns) gui::TableNextColumn();
            gui::TextWrapped("%s", value->c_str());
          }
          gui::EndTable();
        }
      }
      const bool has_notes = !view.setup.why.empty() || !view.live.note.empty() || !card.before_fg_note.empty();
      if (has_notes) widgets::NextGap(style::RowGap());
      if (!view.setup.why.empty()) {
        const std::string why = gui::Display("Why: ") + gui::Display(view.setup.why);
        widgets::SecondaryWrapped(why.c_str());
      } else {
        if (!view.live.note.empty()) {
          widgets::SecondaryWrapped(view.live.note.c_str());
        }
        if (!card.before_fg_note.empty()) {
          widgets::SecondaryWrapped(card.before_fg_note.c_str());
        }
      }
      if (!view.live.footer.empty()) {
        widgets::NextGap(style::BlockGap());
        style::StyleScope footer;
        footer.Color(ImGuiCol_Text, style::tokens::kTextTertiary);
        gui::TextWrapped("%s", view.live.footer.c_str());
      }
    } else {
      if (!card.reason.empty()) {
        gui::TextWrapped("%s", card.reason.c_str());
      }
      if (!card.before_fg_note.empty()) {
        widgets::SecondaryWrapped(card.before_fg_note.c_str());
      }
      for (const std::string& fix : card.fixes) {
        gui::BulletText("%s", fix.c_str());
      }
    }
    switch (card.button) {
      case CardButton::NONE: break;
      case CardButton::RETRY_NOW:
        widgets::NextGap(style::BlockGap());
        if (widgets::PrimaryButton("Retry now")) state->retry_now = true;
        break;
    }
  }
  gui::EndChild();
}

void DrawSafetyPanel(const OverlayView& view, Settings* settings, OverlayState* state, bool* changed) {
  if (view.safety_locks.empty()) return;
  widgets::NextGap(style::BlockGap());
  gui::PushID("##safety_locks");
  widgets::Heading("SAFETY LATCH ACTIVE", style::tokens::kBad);
  for (const auto& lock : view.safety_locks) {
    gui::PushID(lock.feature.data());
    widgets::GroupHeading(lock.feature.data(), nullptr, true);
    gui::TextWrapped("%s", lock.reason.c_str());
    if (lock.setting != nullptr) {
      if (settings->*(lock.setting) == lock.restore_value) {
        gui::TextWrapped("Latch cleared for next launch. Restart the game to retry.");
      } else if (widgets::QuietButton("Clear latch for next launch")) {
        settings->*(lock.setting) = lock.restore_value;
        *changed = true;
      }
    } else if (lock.retry_now) {
      if (widgets::QuietButton("Retry now")) state->retry_now = true;
    } else {
      gui::TextWrapped("Restart the game to retry this feature.");
    }
    gui::PopID();
  }
  gui::PopID();
}

bool DrawGeneralTab(const OverlayView& view, Settings* settings, OverlayState* state) {
  bool changed = false;
  gui::PushID("##general_body");
  changed |= DrawRow(*FindSetting(ENABLED_KEY), view, settings, state);
  widgets::NextGap(style::BlockGap());
  const uint32_t reflex_key = sizeof(void*) == 8 ? settings->reflex_fps_cap_key : 0u;
  changed |= DrawHotkeyButton(view, *FindSetting("EnableKey"), &settings->enable_key, state, settings->panel_key, reflex_key);
  widgets::NextGap(style::BlockGap());
  changed |= DrawHotkeyButton(view, *FindSetting("PanelKey"), &settings->panel_key, state, settings->enable_key, reflex_key);
  if (settings->panel_key == 0x24u) {
    // ReShade consumes its own overlay key before an add-on sees the press, so Home can never reach this panel.
    WarnText("Home is ReShade's own overlay key, so it cannot open this panel. Pick another key here.");
  }
  if constexpr (sizeof(void*) == 8) {
    widgets::NextGap(style::BlockGap());
    changed |= DrawHotkeyButton(view, *FindSetting("ReflexFpsCapKey"), &settings->reflex_fps_cap_key, state, settings->enable_key, settings->panel_key);
    if (HotkeyInUse(settings->reflex_fps_cap_key, settings->enable_key, settings->panel_key)) {
      WarnText("Reflex hotkey conflicts with another binding.");
    }
  }
  widgets::NextGap(style::BlockGap());
  const auto& language = *FindSetting("Language");
  std::array<const char*, 2> names{};
  std::ranges::transform(language.choices, names.begin(), [](std::string_view choice) { return choice.data(); });
  changed |= DrawChoice(*state, language.key, language.label.data(), names.data(), static_cast<int>(names.size()),
                        static_cast<int>(language.get(*settings)), nullptr, language.tooltip, {},
      [settings, row = &language](int picked) {
        row->set(*settings, static_cast<double>(picked));
        return true;
      });
  gui::PopID();
  DrawSafetyPanel(view, settings, state, &changed);
  DrawStatusPanel(view, state);
  if (widgets::ConfirmDialog("Restore all defaults###restore_defaults",
                             "Every setting returns to its default, including hotkeys; Enable stays as it is.",
                             "Keep my settings", "Restore all", state->confirm_restore, style::tokens::kRestoreDialogWidth)) {
    state->numeric_edit.Cancel();
    RestoreAllDefaults(settings);
    changed = true;
  }
  return changed;
}

bool DrawLayersTab(const OverlayView& view, Settings* settings, OverlayState* state) {
  widgets::GroupHeading("Result");
  bool changed = false;
  changed |= DrawRows(view, settings, state, {"ShapeResult"});
  if (settings->look.enabled) {
    widgets::GroupHeading("Strength and colour", nullptr, true);
    changed |= DrawRows(view, settings, state, {"EditStrength", "Brighten", "Darken", "ResultColor", "HueShift"});
    widgets::GroupHeading("Tonal range", nullptr, true);
    changed |= DrawRows(view, settings, state, {"Shadows", "Midtones", "Highlights"});
    widgets::GroupHeading("Limits", nullptr, true);
    changed |= DrawRows(view, settings, state, {"MaxBrighten", "MaxDarken", "MaxColorChange"});
    widgets::GroupHeading("Detail and stability", nullptr, true);
    changed |= DrawRows(view, settings, state, {"LargeScaleTone", "FineDetail", "DetailRadius", "HaloSuppression", "Stabilize", "StabilizeMs", "StabilizeDetail"});
  }
  widgets::GroupHeading("NR change", nullptr, true);
  changed |= DrawRows(view, settings, state, {"StabilizeChange"});
  widgets::GroupHeading("HUD", nullptr, true);
  changed |= DrawRows(view, settings, state, {"UICorrection"});
  return changed;
}

// Setup and Look are one tab: where the passes run, at what size, and how pass 1 and every
// additional pass look. The reset button in the tab bar restores all three sections at once.
bool DrawLookTab(const OverlayView& view, Settings* settings, OverlayState* state) {
  bool changed = false;
  // MaskBlendMode is not drawn: it only takes effect when a game ControlMask is bound, which no
  // Nexus pass does, so the row would be a dead control. The INI key stays (the schema still loads it).
  changed |= DrawStageRow(view, settings, state);
  changed |= DrawSetupGroups(view, settings, state);
  changed |= DrawLookGroups(view, settings, state);
  if (settings->pass_count < 2u) return changed;

  const uint32_t count = std::clamp(settings->pass_count, 2u, MAX_PASSES);
  for (uint32_t pass = 2u; pass <= count; ++pass) {
    const auto pass_key = [pass](const char* suffix) { return std::format("Pass{}{}", pass, suffix); };
    const PassStageRow& stage_row = view.setup.pass_stages[pass - 2u];
    gui::PushID(static_cast<int>(pass));
    const std::string label = std::format("Pass {}", pass);
    widgets::GroupHeading(label.c_str(), nullptr, true);
    changed |= DrawPassStageRow(*FindSetting(pass_key("Stage")), view, settings, state);
    changed |= DrawRow(*FindSetting(pass_key("Preset")), view, settings, state);
    if (stage_row.starts_group && stage_row.runs != SourcePick::BEFORE_UPSCALING) {
      widgets::SecondaryWrapped("Resolution and face protection are shared within this stage.");
      if (stage_row.runs == SourcePick::AFTER_DLSS) {
        changed |= DrawRows(view, settings, state, {"ResolutionAfterDlss", "ResolutionScaleAfterDlss", "KeepFacesAfterDlss"});
      } else {
        changed |= DrawRows(view, settings, state, {"ResolutionPresent", "ResolutionScalePresent", "KeepFacesPresent"});
      }
    }
    for (const SettingDescriptor& descriptor : SettingsSchema()) {
      if (descriptor.pass == pass && (descriptor.flags & (setting_flags::PASS_STAGE | setting_flags::NETWORK_PRESET)) == 0u) {
        changed |= DrawRow(descriptor, view, settings, state);
      }
    }
    gui::PopID();
  }
  return changed;
}

bool DrawFixesTab(const OverlayView& view, Settings* settings, OverlayState* state) {
  bool changed = false;
  widgets::GroupHeading("Colour");
  changed |= DrawRows(view, settings, state, {"Encoding"});
  const bool white_in_exposure = DiffuseWhiteInExposureGroup(*settings);
  if (!white_in_exposure) changed |= DrawRows(view, settings, state, {"DiffuseWhiteNits"});
  changed |= DrawRows(view, settings, state, {"TransferStrength", "ColorStrength"});
  widgets::GroupHeading("Exposure", nullptr, true);
  changed |= DrawRows(view, settings, state, {"InputExposure"});
  if (white_in_exposure) changed |= DrawRows(view, settings, state, {"DiffuseWhiteNits"});
  changed |= DrawRows(view, settings, state, {"AutoExposureBlend", "ExposureAdapt", "AdaptBrighterStops", "AdaptDarkerStops"});
  widgets::GroupHeading("Colour conversion", nullptr, true);
  changed |= DrawRows(view, settings, state, {"LinearUnitNits", "SourcePrimaries", "NeuralTransfer", "ChromaClamp", "NearBlackGuard"});
  widgets::GroupHeading("Motion and game state", nullptr, true);
  changed |= DrawRows(view, settings, state, {"MotionScaleX", "MotionScaleY", "ChainedHistory", "StateRestore"});
  return changed;
}

void DrawFgActivity(const OverlayView& view, const Settings& settings, OverlayState& state) {
  if (!view.activity) {
    state.activity_since = {};
    state.activity_seconds = 0.0;
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  const double elapsed = std::chrono::duration<double>(now - state.activity_since).count();
  const auto& current = *view.activity;
  const auto& start = state.activity_start;
  if (state.activity_mode != settings.fg_present || elapsed > 2.5 || current.real < start.real
      || current.reshade < start.reshade || current.passes < start.passes) {
    state.activity_since = now;
    state.activity_start = current;
    state.activity_seconds = 0.0;
    state.activity_mode = settings.fg_present;
  } else if (elapsed >= 1.0) {
    state.activity_delta = {current.real - start.real, current.reshade - start.reshade, current.passes - start.passes};
    state.activity_seconds = elapsed;
    state.activity_start = current;
    state.activity_since = now;
  }
  const auto& delta = state.activity_delta;
  if (state.activity_seconds > 0.0 && delta.real > 0u) {
    const auto line = std::format("{} {:.1f} s: {} {} / {} {} / {} {}", gui::Display("FG activity over"), state.activity_seconds,
                                  delta.real, gui::Display("real frames"), delta.reshade, gui::Display("ReShade Presents"),
                                  delta.passes, gui::Display("Present-pass runs"));
    widgets::SecondaryWrapped(line.c_str());
  }
}

void DrawRuntimeDiagnostics(const OverlayView& view, const Settings& settings, OverlayState& state) {
  widgets::GroupHeading("Runtime diagnostics");
  const auto readout = [](const char* label, const std::string& value) {
    widgets::Readout(label, value.c_str(), widgets::MeasureRow().control_right);
  };
  if (!view.details_backend.empty()) readout("Backend", view.details_backend);
  if (!view.output_size.Empty()) {
    const char* space = "";
    switch (view.output_space) {
      case color::ColorSpace::SRGB_NONLINEAR: space = "sRGB"; break;
      case color::ColorSpace::EXTENDED_SRGB_LINEAR: space = "scRGB"; break;
      case color::ColorSpace::HDR10_ST2084: space = "HDR10"; break;
      case color::ColorSpace::HDR10_HLG: space = "HLG"; break;
      default: break;
    }
    readout("Display output", std::format("{} × {}  {}", view.output_size.width, view.output_size.height, space));
  }
  if (view.frame_generation_active || !view.frame_generation_line.empty()) {
    readout("Frame generation", gui::Display(view.frame_generation_active ? "On" : "Off"));
  }
  if (!view.hudless_line.empty()) readout(text::HUDLESS_DETAILS_LABEL.data(), view.hudless_line);
  bool any = false;
  for (size_t i = 0; i < view.stage_runs.size(); ++i) {
    const auto& group = view.stage_runs[i];
    const char* motion = "None";
    switch (group.motion) {
      case sources::MotionSource::DIRECT: motion = "DLSS"; break;
      case sources::MotionSource::PRESENT_COPY: motion = "DLSS copy"; break;
      case sources::MotionSource::LAUNCHPAD: motion = view.lumenite_motion ? "Lumenite" : "Launchpad"; break;
      default: break;
    }
    for (uint32_t n = 0; n < group.count && group.first + n < view.pass_models.size(); ++n) {
      const uint32_t pass = group.first + n;
      const auto label = std::format("Pass {}", pass + 1u);
      widgets::GroupHeading(label.c_str(), NR_STAGE_NAMES[i], true);
      const auto& model = view.pass_models[pass];
      const char* network = model.network == nr::RecordedNetwork::LEGACY ? "Legacy"
          : model.network == nr::RecordedNetwork::SMALL_FP8 ? "Small FP8"
          : model.network == nr::RecordedNetwork::OTHER ? "Other network" : "Unconfirmed";
      const auto name = model.style < 3u ? std::format("{} / {}", gui::Display(network), static_cast<char>('A' + model.style))
          : gui::Display(network);
      readout("Network / style", name);
      const auto size = group.resolution.Empty() ? gui::Display("Unknown")
          : std::format("{} × {}", group.resolution.width, group.resolution.height);
      readout("NR size", size);
      readout("Motion used", gui::Display(motion));
      any = true;
    }
  }
  if (!any) widgets::SecondaryWrapped("No pass recorded.");
  if (!view.details_note.empty()) widgets::SecondaryWrapped(view.details_note.c_str());
  for (const auto& group : view.stage_runs) {
    if (group.skip.empty() || group.planned <= group.count) continue;
    const uint32_t first = group.first + group.count + 1u, last = group.first + group.planned;
    const auto passes = first == last ? std::format("P{}", first) : std::format("P{}-{}", first, last);
    const auto line = std::format("{}: {}", passes, gui::Display(group.skip));
    widgets::SecondaryWrapped(line.c_str());
  }
  DrawFgActivity(view, settings, state);
  const double intermediates_mib = static_cast<double>(view.intermediate_bytes) / BYTES_PER_MIB;
  const std::string vram = view.runtime_bytes
      ? std::format("VRAM: NR runtime {:.0f} MiB, Nexus intermediates {:.0f} MiB",
                    static_cast<double>(*view.runtime_bytes) / BYTES_PER_MIB, intermediates_mib)
      : std::format("VRAM: Nexus intermediates {:.0f} MiB", intermediates_mib);
  widgets::SecondaryWrapped(vram.c_str());
}

bool DrawAdvancedTab(const OverlayView& view, Settings* settings, OverlayState* state) {
  bool changed = false;
  widgets::GroupHeading("Routing");
  changed |= DrawRows(view, settings, state, {"NativeNrMode", "PresentWithFrameGen", "BeforeFGMotion", "HideHudless", "VulkanNr", "AllowCrossQueuePasses", "UseD3D9Ex"});
  widgets::GroupHeading("Memory and recovery", nullptr, true);
  changed |= DrawRows(view, settings, state, {"VramCheck", "BudgetMarginMB", "GraceSeconds", "AutoResume", "AutoRetry"});
  widgets::GroupHeading("Runtime and logging", nullptr, true);
  changed |= DrawRows(view, settings, state, {"SnippetPath", "NgxHooks", "ForeignNr", "LogLevel", "ShowNvIndicator"});
  if (settings->keep_faces) {
    widgets::GroupHeading("Face mask tuning", nullptr, true);
    changed |= DrawRows(view, settings, state, {"ShowFaceMask", "FaceMaskThreshold", "FaceMaskFull", "FaceMaskStrength", "FaceMaskSoftness", "FaceEdgeFalloff",
                                               "FaceLightingDensity", "FaceSpeckSize", "FaceFillSkin", "FaceFillRadius", "FaceFillTolerance"});
  }
  widgets::NextGap(style::BlockGap());
  DrawRuntimeDiagnostics(view, *settings, *state);
  return changed;
}

// A choice row's metadata and setter stay alive until the detail pane consumes them in this draw.
bool DrawDetailColumn(const OverlayView& view, const Settings& settings, const OverlayState& state) {
  const int tab = std::clamp(state.panel_tab, 0, static_cast<int>(panel::COUNT) - 1);
  const auto& focus = PendingDetail().focus;
  bool changed = false;
  widgets::Heading(focus.title.empty() ? panel::kNames[tab] : focus.title.c_str());
  widgets::NextGap(style::BlockGap());
  if (focus.title.empty()) {
    widgets::DetailText(panel::kBlurb[tab]);
  } else {
    if (!focus.options.empty()) {
      gui::PushID(focus.key.c_str());
      for (size_t index = 0; index < focus.options.size(); ++index) {
        const auto& option = focus.options[index];
        const int value = static_cast<int>(index);
        if (widgets::DetailOption(option.label.c_str(), option.why, value, value == focus.option_value) && focus.pick) {
          changed |= focus.pick(value);
        }
      }
      gui::PopID();
    }
    if (focus.key == "ResolutionMode" || focus.key == "ResolutionScale" || focus.key == "ResolutionScaleY" ||
        focus.key == "ResolutionAsymmetric") {
      DrawWorkingSize(view, settings);
    }
    if (!focus.body.empty()) {
      widgets::NextGap(style::BlockGap());
      widgets::DetailText(focus.body);
    }
    if (!focus.why.empty()) {
      widgets::NextGap(style::RowGap());
      widgets::DetailText(focus.why, style::tokens::kBad);
    }
  }
  return changed;
}

static void SelectProfile(Profiles& p, int index) {
  p.selected = p.names[index];
  p.message.clear();
}

static bool DrawProfiles(Settings& settings, Profiles& p) {
  using A = Profiles::Action;
  const bool zh = settings.language == Language::SIMPLIFIED_CHINESE;
  auto tr = [zh](const char* cn, const char* en) { return zh ? cn : en; };
  auto run = [&](auto fn) {
    try {
      fn();
      p.message.clear();
      return true;
    } catch (const std::exception& e) {
      const std::string_view reason = e.what();
      if (reason == "exists") p.message = tr("名称已存在，请换个名称。", "Name already exists.");
      else if (reason == "name") p.message = tr("请输入有效的配置名称。", "Enter a valid profile name.");
      else if (reason == "invalid") p.message = tr("文件不完整或版本不兼容，未应用。", "Incomplete or incompatible profile. Nothing applied.");
      else p.message = tr("操作失败，请检查配置文件和目录权限。", "Check the profile file and directory permissions.");
      return false;
    }
  };
  if (std::exchange(p.refresh_pending, false)) run([&] { p.refresh(); });
  bool changed = false;
  const bool busy = p.action != A::None;
  const bool selected = !p.selected.empty();
  widgets::GroupHeading(tr("配置管理", "Profile management"),
                        p.active.name.empty() ? tr("未加载", "None loaded") : nullptr);
  gui::BeginDisabled(busy);
  {
    // Profile names are literal, even when they match a translation key.
    const gui::LanguageScope literal(Language::ENGLISH);
    std::vector<const char*> choices;
    choices.reserve(p.names.size());
    int current = 0;
    for (const auto& name : p.names) {
      if (name == p.selected) current = static_cast<int>(choices.size());
      choices.push_back(name.c_str());
    }
    if (choices.empty()) choices.push_back(tr("暂无配置", "No saved profiles"));
    const auto hit = widgets::ChoiceRow("profile", tr("选择配置", "Select profile"), choices.data(),
                                        static_cast<int>(choices.size()), current, nullptr, busy || p.names.empty());
    if (hit.picked >= 0) SelectProfile(p, hit.picked);
  }
  const float right = gui::GetCursorScreenPos().x + gui::GetContentRegionAvail().x;
  auto button = [&](const char* label, bool enabled, bool first = false, bool primary = false) {
    const float width = gui::CalcTextSize(label).x + 2.f * gui::GetStyle().FramePadding.x;
    if (!first && gui::GetItemRectMax().x + style::BlockGap() + width <= right)
      gui::SameLine(0.f, style::BlockGap());
    gui::BeginDisabled(!enabled);
    const bool clicked = primary && enabled ? widgets::PrimaryButton(label) : widgets::QuietButton(label);
    gui::EndDisabled();
    return clicked;
  };
  widgets::NextGap(style::BlockGap());
  if (button(tr("加载配置", "Load profile"), p.canLoad(), true, !busy)) {
    changed |= run([&]{ p.load(settings); });
  }
  if (button(tr("撤销加载", "Undo load"), p.undo.has_value())) {
    changed |= run([&]{ p.revert(settings); });
  }
  widgets::ItemTooltip("%s", p.undo
      ? tr("恢复上次加载前的设置，仅影响当时加载的范围。", "Restore the settings replaced by the last load.")
      : tr("加载配置后，可撤销最近一次加载。", "Load a profile to enable undo."));

  widgets::GroupHeading(tr("保存范围", "Save scope"), p.scope ? nullptr : tr("请至少选择一项", "Select at least one group"), true);
  auto group = [&](const char* label, const char* id, unsigned flag) {
    bool value = (p.scope & flag) != 0;
    if (widgets::SwitchRow(label, id, &value)) p.scope ^= flag;
  };
  group(tr("NR 外观", "NR look"), "##look", Profiles::Look);
  group("DLSS / Reflex", "##dlss", Profiles::Dlss);
  group(tr("帧生成", "Frame generation"), "##frames", Profiles::Frames);
  widgets::ItemTooltip("%s", tr("包含 FG、XMX 和 Smooth Motion", "Includes FG, XMX and Smooth Motion"));

  widgets::NextGap(style::BlockGap() + style::RowGap());
  if (button(tr("另存为", "Save as"), p.scope != 0, true)) p.action = A::Save;
  if (button(tr("覆盖", "Overwrite"), p.scope && selected)) p.action = A::Overwrite;
  if (button(tr("重命名", "Rename"), selected)) p.action = A::Rename;
  if (button(tr("删除", "Delete"), selected)) p.action = A::Delete;
  gui::EndDisabled();

  if (!busy && p.action != A::None) p.message.clear();
  const char* cancel = tr("取消", "Cancel");
  if (p.action == A::Save || p.action == A::Rename) {
    widgets::GroupHeading(tr("配置名称", "Profile name"), nullptr, true);
    gui::SetNextItemWidth(-style::RowGap());
    if (!busy) {
      p.input = p.action == A::Rename ? p.selected : "";
      gui::SetKeyboardFocusHere();
    }
    if (widgets::TextField("##profile_name", &p.input, 161)) p.message.clear();
    if (button(tr("确认", "Confirm"), !p.input.empty(), true, true)) {
      if (run([&]{
        if (p.action == A::Save) p.save(settings, p.input, false);
        else p.renameSelected(p.input);
      })) p.action = A::None;
    }
    if (button(cancel, true) || gui::IsKeyPressed(ImGuiKey_Escape)) {
      p.action = A::None;
      p.message.clear();
    }
  } else if (p.action == A::Overwrite || p.action == A::Delete) {
    const bool erase = p.action == A::Delete;
    const char* title = erase ? tr("删除配置", "Delete profile") : tr("覆盖配置", "Overwrite profile");
    const auto body = erase ? std::format("{}“{}”{}", tr("确认删除", "Delete "), p.selected, tr("？", "?"))
                            : std::format("{}“{}”{}", tr("按所选范围覆盖", "Overwrite "), p.selected, tr("？", " with the selected groups?"));
    bool open = true;
    if (widgets::ConfirmDialog(title, body, cancel, erase ? tr("删除", "Delete") : tr("覆盖", "Overwrite"),
                               open, style::tokens::kDialogWidth)) {
      run([&]{
        if (erase) p.eraseSelected();
        else p.save(settings, p.selected, true);
      });
    }
    if (!open) p.action = A::None;
  }
  return changed;
}

static void DrawProfileList(Profiles& p, const Settings& settings) {
  const bool zh = gui::language == Language::SIMPLIFIED_CHINESE;
  widgets::GroupHeading(zh ? "已保存的配置" : "Saved profiles");
  if (!p.message.empty()) widgets::DetailText(p.message);
  if (p.restart) widgets::DetailText(zh ? "部分设置可能需要切换画质模式或重启游戏。"
                                       : "Some changes may require a quality mode switch or game restart.");
  if (p.names.empty()) widgets::DetailText(zh ? "选择保存范围，点击“另存为”创建第一个配置。"
                                              : "Select groups and use Save as to create your first profile.");
  gui::BeginDisabled(p.action != Profiles::Action::None);
  {
    const gui::LanguageScope literal(Language::ENGLISH);
    for (int i = 0; i < static_cast<int>(p.names.size()); ++i) {
      const auto& name = p.names[i];
      const bool current = name == p.active.name;
      auto label = current ? name + (zh ? "   · 当前" : "   · Current") : std::string{};
      if (current && p.modified(settings)) label += zh ? " · 已修改" : " · Modified";
      if (widgets::DetailOption(current ? label.c_str() : name.c_str(), {}, i, name == p.selected, true))
        SelectProfile(p, i);
    }
  }
  gui::EndDisabled();
  if (p.names.empty() && !p.undo) return;
  widgets::GroupHeading(zh ? "加载说明" : "Loading profiles", nullptr, true);
  widgets::DetailText(zh ? "加载时只应用配置中保存的设置。" : "Loading applies only the settings saved in the profile.");
  if (p.undo) {
    widgets::NextGap(style::RowGap());
    widgets::DetailText(zh ? "撤销仅恢复上次加载所替换的设置。"
                           : "Undo restores only the settings replaced by the last load.");
  }
}

bool DrawPanel(const OverlayView& view, Settings* settings, OverlayState* state) {
  const gui::LanguageScope language_scope(settings->language);
  bool changed = false;
  if (DrawPanelHeader(state)) return ClosePanel(settings, state);
  // A focused modal or typed value handles Escape itself.
  constexpr auto panel_focus_flags = ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy;
  const bool close_on_escape = gui::IsWindowFocused(panel_focus_flags) && gui::IsKeyPressed(ImGuiKey_Escape)
                              && state->profiles.action == Profiles::Action::None
                              && state->capturing_hotkey.empty() && !gui::GetIO().WantTextInput;
  auto& detail = PendingDetail();
  detail = {};
  changed |= DrawPanelTabs(view, settings, state);
  const double now = ImGui::GetTime();
  const float tab_progress = state->panel_tab_transition_started < 0.0
                                 ? 1.f
                                 : std::clamp(static_cast<float>((now - state->panel_tab_transition_started) / style::tokens::motion::kTabSlide), 0.f, 1.f);
  const float tab_eased = style::EaseOut(tab_progress);
  {
    style::StyleScope transition;
    transition.Var(ImGuiStyleVar_Alpha, gui::GetStyle().Alpha * tab_eased);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + style::Units(style::tokens::motion::kTabOffset) * (1.f - tab_eased));
    const ImVec2 available = gui::GetContentRegionAvail();
    const float gutter = style::CardGap();
    const auto fit = [](float size) { return (std::max)(1.f, style::SnapDown(size)); };
    const float total = fit(available.x);
    const float body_height = fit(available.y);
    const bool stacked = total < style::tokens::kColumnStackEm * gui::GetFontSize();
    float settings_height = body_height;
    float detail_height = body_height;
    float left_width = total;
    float right_width = total;
    if (stacked) {
      settings_height = fit((body_height - gutter) * style::tokens::kSettingsHeightShare);
      detail_height = fit(body_height - gutter - settings_height);
    } else {
      right_width = style::SnapDown((total - gutter) * style::tokens::kDetailWidthShare);
      left_width = total - right_width - gutter;
    }

    style::StyleScope columns;
    columns.Var(ImGuiStyleVar_WindowPadding, {style::CardInset(), style::CardInset()});
    constexpr auto flags = ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened;
    // The wheel is handled by hand inside each column (ScrollColumnWithWheel); NoScrollWithMouse keeps ImGui from
    // scrolling them a second time under the pointer.
    {
      gui::PushID(state->panel_tab);  // each tab keeps its own scroll offset and navigation history
      if (gui::BeginChild("##panel_left", ImVec2(left_width, settings_height), flags,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse)) {
        ScrollColumnWithWheel();
        switch (state->panel_tab) {
          case panel::GENERAL: changed |= DrawGeneralTab(view, settings, state); break;
          case panel::LOOK: changed |= DrawLookTab(view, settings, state); break;
          case panel::LAYERS: changed |= DrawLayersTab(view, settings, state); break;
          case panel::FIXES: changed |= DrawFixesTab(view, settings, state); break;
          case panel::DLSS_REFLEX: changed |= DrawDlssReflexTab(view, settings, state); break;
          case panel::ADVANCED: changed |= DrawAdvancedTab(view, settings, state); break;
          case panel::PROFILES: changed |= DrawProfiles(*settings, state->profiles); break;
          default: break;
        }
      }
      gui::EndChild();
      gui::PopID();
    }
    // Resolve once after all rows have offered their detail. A stale nav cursor and a mouse exit are not new hits.
    state->panel_focus = detail.focus.key;
    state->panel_hovered_row = detail.hovered_row;
    state->panel_nav_choice = detail.nav_choice;
    if (stacked) widgets::NextGap(gutter);
    else gui::SameLine(0.f, gutter);
    // Share the panel surface; the gutter and typography separate the explanation.
    if (gui::BeginChild("##panel_right", ImVec2(right_width, detail_height), flags,
                        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse)) {
      ScrollColumnWithWheel();
      if (state->panel_tab == panel::PROFILES) DrawProfileList(state->profiles, *settings);
      else changed |= DrawDetailColumn(view, *settings, *state);
    }
    gui::EndChild();
    detail = {};
    changed |= DrawEnableWarning(settings, state, view.dlss_explicit);
  }
  if (close_on_escape) changed |= ClosePanel(settings, state);
  return changed;
}

bool DrawOverlayWindow(const OverlayView& view, Settings* settings, OverlayState* state, void* window_handle,
                       bool draw_cursor) {
  state->numeric_edit.BeginFrame();
  state->text_input_this_frame = false;
  // Resolve at runtime so the panel can still load on Windows versions without GetDpiForWindow.
  using GetWindowDpi = UINT(WINAPI*)(HWND);
  static const auto get_window_dpi = reinterpret_cast<GetWindowDpi>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
  const UINT dpi = get_window_dpi && window_handle ? get_window_dpi(static_cast<HWND>(window_handle)) : 0u;
  auto& io = gui::GetIO();
  const ImVec2 room = io.DisplaySize;
  const style::PanelStyle panel_style(dpi);
  const ImVec2 size = style::PanelBox(room);  // needs the panel font pushed by panel_style
  const double now = ImGui::GetTime();
  if (state->panel_intro_started < 0.0) state->panel_intro_started = now;
  if (state->panel_animation_tab < 0) {
    state->panel_animation_tab = state->panel_tab;  // the tab it opens on is already in place, under the intro
  } else if (state->panel_animation_tab != state->panel_tab) {
    state->panel_animation_tab = state->panel_tab;
    state->panel_tab_transition_started = now;
  }
  const float intro_progress = std::clamp(static_cast<float>((now - state->panel_intro_started) / style::tokens::motion::kIntro), 0.f, 1.f);
  const float intro_eased = style::EaseOut(intro_progress);
  if (!state->panel_position_set) {
    state->panel_x = style::PanelUnits(style::tokens::kPanelMargin);
    state->panel_y = state->panel_x;
    state->panel_position_set = true;
  }
  // A panel that hangs off an edge keeps its title band on screen, so it can always be dragged back.
  const float grab = (std::min)(style::PanelUnits(style::tokens::kTitleGrab), size.x);
  const float min_x = grab - size.x;
  state->panel_x = std::clamp(state->panel_x, min_x, (std::max)(min_x, room.x - grab));
  state->panel_y = std::clamp(state->panel_y, 0.f, (std::max)(0.f, room.y - style::HeaderHeight()));
  const ImVec2 pos(state->panel_x, state->panel_y + style::Units(style::tokens::motion::kIntroOffset) * (1.f - intro_eased));
  gui::SetNextWindowPos(pos, ImGuiCond_Always);
  gui::SetNextWindowSize(size, ImGuiCond_Always);
  bool changed = false;
  {
    style::StyleScope window;
    window.Var(ImGuiStyleVar_Alpha, intro_eased);
    const bool visible = gui::Begin("XY Nexus###NexusPanel", nullptr,
                                    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                                        | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings
                                        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    state->panel_drew = visible;
    if (visible) {
      // Sample both sides of the draw: Enter or Escape can close an input that consumed this press.
      state->text_input_this_frame = ImGui::GetInputTextState(ImGui::GetActiveID()) != nullptr;
      changed = DrawPanel(view, settings, state);
      state->text_input_this_frame |= ImGui::GetInputTextState(ImGui::GetActiveID()) != nullptr;
    }
    gui::End();
  }
  // Use the panel's own draw list and hit-test position, including on stretched swapchains.
  io.MouseDrawCursor = draw_cursor && state->panel_drew && ImGui::IsMousePosValid();
  changed |= state->numeric_edit.EndFrame(*settings);
  return changed;
}

static void ResetPanelChrome(OverlayState* state) {
  state->profiles.action = Profiles::Action::None;
  state->profiles.refresh_pending = true;
  state->panel_open = false;
  state->panel_drew = false;  // nothing is on screen from this frame on: the present handler must not block the game's input
  state->capturing_hotkey = {};
  // The next open starts over: the intro replays and its first tab arrives without a tab transition.
  state->panel_intro_started = -1.0;
  state->panel_tab_transition_started = -1.0;
  state->panel_animation_tab = -1;
}

bool ClosePanel(Settings* settings, OverlayState* state) {
  ResetPanelChrome(state);
  return state->numeric_edit.Commit(*settings);
}

void OpenPanel(OverlayState* state) {
  // The same clean slate a close leaves: an open never inherits a half-finished animation from the last one.
  ResetPanelChrome(state);
  state->reshade_overlay_open = false;
  state->panel_open = true;
}

}  // namespace nexus::ui
