#include "testing/check.hpp"
#include <Windows.h>
#include <imgui.h>
#include <vector>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <unordered_set>

#include "ui/overlay.hpp"
#include "ui/panel_context.hpp"

namespace {
using nexus::testing::Check;

class Sink final : public nexus::ui::PanelFrameSink {
 public:
  uint64_t CreateAtlas(const void* rgba, uint32_t width, uint32_t height, uint32_t pitch) override {
    Check(rgba && width && height && pitch >= width * 4u, "invalid font atlas");
    textures.insert(++next);
    return next;
  }
  bool UpdateAtlas(uint64_t id, const void* rgba, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {
    Check(textures.contains(id) && rgba, "update of an unknown atlas");
    return true;
  }
  void RetireAtlas(uint64_t id) override { textures.erase(id); }
  void Draw(uint64_t texture, const float clip[4], const ImDrawVert* vertices,
            std::span<const unsigned short> indices) override {
    Check(textures.contains(texture) && vertices && !indices.empty(), "invalid panel draw");
    for (unsigned i = 0; i < 4; ++i) Check(std::isfinite(clip[i]), "non-finite panel clipping");
    if (capture) {
      for (auto index : indices) {
        const auto& pos = vertices[index].pos;
        geometry.push_back({pos.x, pos.y, clip[0], clip[1], clip[2], clip[3]});
      }
    }
    ++draws;
  }
  bool capture = false;
  std::vector<std::array<float, 6>> geometry;
  unsigned draws = 0;
 private:
  uint64_t next = 0;
  std::unordered_set<uint64_t> textures;
};
}  // namespace

int main() try {
  using namespace nexus::ui;
  const auto off_card = BuildStatusCard({.enabled = false});
  Check(off_card.title == "NR is off" && off_card.button == CardButton::NONE,
        "disabled NR status card still duplicates the Enable switch");
  const auto failed_card = BuildStatusCard({.enabled = true,
      .session = {.state = nexus::nr::SessionState::FAILED}});
  Check(failed_card.button == CardButton::RETRY_NOW, "failed NR lost Retry now");
  const auto latched_card = BuildStatusCard({.enabled = true,
      .placement_note = "latched", .dlss_latched = true});
  Check(latched_card.button == CardButton::NONE, "DLSS latch card exposed an unconnected action");
  SetupFacts card_facts;
  card_facts.custom_scale = 50.f;
  card_facts.api = "Direct3D 12";
  card_facts.passes_run = 1u;
  card_facts.vram_bytes = 412u * 1024u * 1024u;
  const auto fg_note = FormatFrameGenerationLine(true, 3u, true, true);
  Check(fg_note == "Frame generation: on (3x, Streamline)", "Streamline FG was mislabeled as NGX");
  Check(FormatFrameGenerationLine(true, 3u, true, false) == "Frame generation: on (3x, NGX)",
        "NGX FG lost its backend label");
  card_facts.frame_generation_line = fg_note;
  SetupView card_setup;
  card_setup.resolution = ResolutionMode::CUSTOM;
  auto live_card = BuildLiveCard(card_facts, card_setup);
  Check(live_card.resolution == "Custom 50 %", "card custom scale differs from 2.1.0");
  Check(live_card.note == "Frame generation: on (3x, Streamline)", "card lost the 2.1.0 FG note and source");
  Check(live_card.footer == "Direct3D 12 · 1/1 pass · VRAM 412 MiB", "card no longer shows total VRAM only");
  card_facts.gpu_timing_valid = true;
  card_facts.gpu_nr_ms = 3.42;
  card_facts.gpu_total_ms = 5.10;
  Check(BuildLiveCard(card_facts, card_setup).footer == "Direct3D 12 · 1/1 pass · VRAM 412 MiB · On Present: NR 3.42 ms / stage 5.10 ms",
        "card footer lost the GPU timing readout");
  card_facts.chain_note = "rerouted";
  Check(BuildLiveCard(card_facts, card_setup).note == "rerouted", "FG overrode the chain note");
  card_facts.passes_note = "limited passes";
  Check(BuildLiveCard(card_facts, card_setup).note == "limited passes", "chain overrode the pass note");
  card_facts.latch_note = "safety latch";
  Check(BuildLiveCard(card_facts, card_setup).note == "safety latch", "card lost latch-note priority");
  for (bool automatic : {false, true}) {
    SetupFacts motion_facts;
    motion_facts.preferred_stage = SourcePick::PRESENT;
    motion_facts.motion_auto = automatic;
    motion_facts.dlss_seen = true;
    motion_facts.motion = MotionPick::OFF;
    motion_facts.dlss_motion_gap = MotionGap::NO_COPY;
    const auto missing_copy = ResolveSetup(motion_facts);
    Check(missing_copy.motion == MotionPick::OFF && BuildLiveCard(motion_facts, missing_copy).motion == "none",
          "an unfinished motion copy must show the actual Off state as in 2.1.0");
    Check(missing_copy.why == "no copy of DLSS's motion vectors reaches the Present path (the GPU runs too far behind).",
          "an unfinished motion copy lost the 2.1.0 fallback explanation");
    motion_facts.motion = MotionPick::DLSS;
    motion_facts.dlss_motion_gap = MotionGap::NONE;
    motion_facts.motion_copied = true;
    const auto ready_copy = ResolveSetup(motion_facts);
    Check(ready_copy.motion == MotionPick::DLSS && ready_copy.why.empty()
          && BuildLiveCard(motion_facts, ready_copy).motion == "DLSS (the game's, copied for Present)",
          "a completed motion copy must restore DLSS and clear the fallback explanation");
  }
  OverlayView diagnostics;
  diagnostics.AddBeforeFgNote({.id = nexus::text::BeforeFgNote::DX12_PRESENT});
  diagnostics.AddBeforeFgNote({.id = nexus::text::BeforeFgNote::DETAIL, .detail = "recorded"});
  Check(diagnostics.details_note.empty(), "diagnostics included Before FG progress absent from upstream Details");
  const nexus::text::BeforeFgMessage unavailable{.id = nexus::text::BeforeFgNote::NO_STREAMLINE_PRESENT};
  diagnostics.AddBeforeFgNote(unavailable);
  Check(diagnostics.details_note == unavailable.Text(), "diagnostics omitted upstream Before FG unavailability");
  diagnostics.details_note = "chain routing reason";
  diagnostics.AddBeforeFgNote(unavailable);
  Check(diagnostics.details_note == "chain routing reason", "Before FG replaced the upstream-priority chain note");
  Sink sink;
  PanelContext panel;
  Settings settings;
  settings.enabled = true;
  settings.pass_count = 10u;
  settings.passes[0].follow_pass1 = false;
  settings.passes[0].transfer_strength = .4f;
  settings.passes[0].color_strength = .7f;
  settings.foveation = true;
  settings.resolution_mode = ResolutionMode::CUSTOM;
  settings.resolution_asymmetric = true;
  settings.look.enabled = true;
  settings.look.stabilize = nexus::look::StabilizeMode::MOTION;
  settings.look.stabilize_detail = true;
  settings.fg_multiplier = FgMultiplierOverride::OFF;
  OverlayView view;
  view.output_size = {2560u, 1440u};
  view.status_line = "Port verification";
  view.output_space = nexus::color::ColorSpace::HDR10_ST2084;
  view.details_backend = "Direct3D 12";
  view.frame_generation_active = true;
  view.frame_generation_line = "Frame generation: on (3x)";
  view.card.before_fg_note = "Before FG: waiting for the game's HUD-less image";
  view.hudless_line = "left as the game made it (NR did not change this image)";
  view.chain_note = "Pass 1 runs at After DLSS: frame generation is on";
  view.details_note = view.chain_note;
  view.intermediate_bytes = 56u * 1024u * 1024u;
  view.runtime_bytes = 356u * 1024u * 1024u;
  view.lumenite_motion = true;
  view.stage_runs[3] = {.first = 0u, .count = 1u, .resolution = {1280u, 864u},
      .motion = nexus::sources::MotionSource::LAUNCHPAD, .planned = 2u, .skip = "Budget"};
  OverlayState state;
  OpenPanel(&state);
  PanelInput input{.width = 1920.f, .height = 1080.f, .dt = 1.f / 60.f,
      .mouse_x = -100.f, .mouse_y = -100.f, .focused = true};
  for (const auto language : {Language::ENGLISH, Language::SIMPLIFIED_CHINESE}) {
    settings.language = language;
    state.profiles.names = {"stale"};
    state.profiles.selected = "stale";
    for (int tab = 0; tab != 7; ++tab) {
      state.panel_tab = tab;
      const auto saved = settings;
      const unsigned before = sink.draws;
      for (unsigned frame = 0; frame != 20; ++frame) panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
      Check(state.panel_drew && sink.draws > before, "panel tab produced no geometry");
      Check(settings == saved, "drawing the panel modified saved settings");
    }
    Check(state.profiles.names.empty() && state.profiles.selected.empty(), "Profiles tab retained a stale selection");
    state.profiles.names = {"极致画质", "Performance", "Look"};
    state.profiles.selected = state.profiles.names.front();
    std::array<bool, ImGuiKey_NamedKey_COUNT> keys{};
    input.keys = keys;
    const auto saved_profiles_settings = settings;
    for (auto action : {Profiles::Action::Save, Profiles::Action::Rename, Profiles::Action::Overwrite, Profiles::Action::Delete}) {
      state.profiles.action = action;
      for (int frame = 0; frame < 4; ++frame) {
        keys[ImGuiKey_Escape - ImGuiKey_NamedKey_BEGIN] = frame == 2;
        panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
      }
      Check(state.panel_open && state.profiles.action == Profiles::Action::None, "Escape did not cancel the profile action");
    }
    Check(settings == saved_profiles_settings, "cancelling a profile action changed settings");
    input.keys = {};
    state.profiles = {};
    state.panel_tab = 5;
    for (const auto mode : {NativeNrMode::OFF, NativeNrMode::PARAMETERS, NativeNrMode::AFTER, NativeNrMode::REPLACE}) {
      settings.native_nr_mode = mode;
      state.panel_focus = "NativeNrMode";
      const auto saved = settings;
      const unsigned before = sink.draws;
      for (unsigned frame = 0; frame != 3; ++frame) panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
      Check(sink.draws > before && settings == saved, "drawing native NR choices or details changed settings");
    }
  }
  settings.native_nr_mode = NativeNrMode::OFF;
  state.panel_tab = 0;
  view.card = {};  // The standalone preview has no game/runtime status yet.
  // A second runtime must not replace the surviving panel's bold font with its own.
  {
    Sink other_sink;
    PanelContext other_panel;
    OverlayState other_state;
    OpenPanel(&other_state);
    const auto saved = settings;
    for (unsigned frame = 0; frame != 3; ++frame) {
      other_panel.DrawFrame(input, other_sink, nullptr, view, &settings, &other_state);
      panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
    }
    Check(settings == saved && other_sink.draws > 0, "interleaved panel contexts changed settings or failed to draw");
  }
  for (unsigned frame = 0; frame != 20; ++frame) panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  Check(settings.enabled, "empty preview status changed Enable");
  for (const auto& card : {off_card, failed_card, latched_card}) {
    view.card = card;
    const unsigned before = sink.draws;
    for (unsigned frame = 0; frame != 3; ++frame) panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
    Check(sink.draws > before, "restored status card produced no geometry");
    Check(settings.enabled, "status-card drawing changed Enable without a click");
  }
  view.card = BuildStatusCard({.enabled = true,
      .session = {.state = nexus::nr::SessionState::ACTIVE}, .nr_applied = true});
  view.live = live_card;
  panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  state.panel_tab = 5;
  for (unsigned frame = 0; frame != 20; ++frame) panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  view.activity = OverlayView::Activity{60u, 120u, 60u};
  panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  state.activity_since -= std::chrono::milliseconds(1100);
  view.activity = OverlayView::Activity{120u, 240u, 120u};
  panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  Check(state.activity_delta.real == 60u && state.activity_delta.reshade == 120u && state.activity_delta.passes == 60u,
        "advanced panel did not restore the FG activity sample");
  const auto click = [&](float x, float y) {
    input.mouse_x = x;
    input.mouse_y = y;
    panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
    input.mouse_down[0] = true;
    panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
    input.mouse_down[0] = false;
    input.mouse_released[0] = true;
    panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
    input.mouse_released[0] = false;
  };
  state.panel_tab = 6;
  for (int frame = 0; frame < 20; ++frame) panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  state.profiles.names = {"111", "233", "Look"};
  state.profiles.selected = "111";
  const auto before_selection = settings;
  click(696.f, 205.f);
  Check(state.profiles.selected == "233", "profile choice did not advance");
  click(840.f, 274.f);
  Check(state.profiles.selected == "Look", "profile radio did not select the third profile");
  click(367.f, 205.f);
  Check(state.profiles.selected == "233", "profile choice ignored the radio selection");
  Check(settings == before_selection && !state.profiles.undo && state.profiles.message.empty(),
        "selecting a profile attempted to load it");
  // Points inside the first tab and close button in the 1920x1080 fixture at 96 DPI.
  constexpr float general_x = 80.f, general_y = 111.f;
  constexpr float close_x = 1182.f, close_y = 63.f;
  click(general_x, general_y);
  Check(state.panel_tab == 0, "mouse click did not select the General tab");
  const auto quick_click = [&](float x, float y) {
    input.mouse_x = x;
    input.mouse_y = y;
    input.mouse_released[0] = true;  // Down and up both landed between host frames.
    panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
    input.mouse_released[0] = false;
    input.mouse_x = -100.f;  // Moving away after the click should not discard its queued release.
    input.mouse_y = -100.f;
    panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  };
  state.panel_tab = 5;
  quick_click(general_x, general_y);
  Check(state.panel_tab == 0, "quick mouse click did not select the General tab");
  quick_click(close_x, close_y);
  Check(!state.panel_open, "quick mouse click did not close the panel");
  panel.Suspend();
  OpenPanel(&state);
  for (unsigned frame = 0; frame != 20; ++frame) panel.DrawFrame(input, sink, nullptr, view, &settings, &state);
  click(close_x, close_y);
  Check(!state.panel_open, "mouse click did not close the reopened panel");
  panel.Suspend();
  // A real client rect exercises the stretch correction, including clipping and hit testing.
  struct TestWindow {
    HWND handle = CreateWindowExW(0, L"STATIC", L"Nexus panel scaling regression", WS_POPUP, 0, 0, 1920, 1080,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    ~TestWindow() { if (handle) DestroyWindow(handle); }
  } window;
  Check(window.handle != nullptr, "could not create scaling fixture window");
  settings.language = Language::ENGLISH;
  state.panel_tab = 5;
  OpenPanel(&state);
  input.cursor_visible = true;  // Keep OS cursor movement out of the two geometry snapshots.
  input.mouse_x = input.mouse_y = -100.f;
  for (unsigned i = 0; i < 30; ++i) panel.DrawFrame(input, sink, window.handle, view, &settings, &state);
  sink.capture = true;
  panel.DrawFrame(input, sink, window.handle, view, &settings, &state);
  const auto baseline = sink.geometry;
  sink.geometry.clear();
  constexpr float sx = 2.f, sy = .5f;
  input.width *= sx; input.height *= sy;
  panel.DrawFrame(input, sink, window.handle, view, &settings, &state);
  Check(!baseline.empty() && baseline.size() == sink.geometry.size(), "stretch changed panel geometry count");
  for (size_t i = 0; i < baseline.size(); ++i) {
    for (size_t component = 0; component < 6; ++component) {
      const float scale = component % 2 == 0 ? sx : sy;
      Check(std::abs(sink.geometry[i][component] - baseline[i][component] * scale) < .05f,
          "stretch did not transform panel vertices and clipping together");
    }
  }
  sink.capture = false;
  input.mouse_x = general_x * sx; input.mouse_y = general_y * sy;
  panel.DrawFrame(input, sink, window.handle, view, &settings, &state);
  input.mouse_down[0] = true;
  panel.DrawFrame(input, sink, window.handle, view, &settings, &state);
  input.mouse_down[0] = false;
  panel.DrawFrame(input, sink, window.handle, view, &settings, &state);
  Check(state.panel_tab == 0, "stretched window mouse hit testing missed General tab");
  panel.Suspend();
  std::cout << "PASS 2.1.0 status cards, motion-copy fallback/recovery, actions and note priority, upstream diagnostic-note priority, all seven panel tabs in English and Chinese, mouse clicks, independent panel fonts, atlas lifecycle and valid draw geometry\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL: " << error.what() << '\n';
  return 1;
}
