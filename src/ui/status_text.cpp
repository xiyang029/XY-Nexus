#include "ui/status_text.hpp"
#include "memory_units.hpp"
#include "nr/types.hpp"
#include "text/before_fg_messages.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

namespace nexus::ui {
namespace {
constexpr char WORKING_TITLE[] = "NR is working";
constexpr std::string_view GPU_STAGE_NAMES[] = {"Pre-DLSS", "After DLSS", "On Present"};
std::string_view GpuStageName(uint32_t stage) { return GPU_STAGE_NAMES[std::min(stage, 2u)]; }
}  // namespace

SetupView ResolveSetup(const SetupFacts& facts) {
  SetupView view;
  const auto at = [](auto& options, auto value) -> OptionState& { return options[static_cast<size_t>(value)]; };
  const auto selectable = [](const OptionState& option) { return option.why.empty(); };
  const auto grey_for_dlss = [&facts](OptionState* option) {
    if (!facts.dlss_unavailable.empty()) {
      *option = {.why = facts.dlss_unavailable};
    } else if (!facts.dlss_seen) {
      *option = {.why = DLSS_NOT_SEEN_REASON, .temporary = true};
    } else if (facts.dlss_off) {
      *option = {.why = DLSS_OFF_REASON, .temporary = true};
    }
  };

  // NR stage.
  grey_for_dlss(&at(view.stage_options, SourcePick::AFTER_DLSS));
  OptionState& before = at(view.stage_options, SourcePick::BEFORE_UPSCALING);
  grey_for_dlss(&before);
  if (selectable(before) && facts.ray_reconstruction && facts.ray_reconstruction_after_dlss) {
    before = {.why = "The game's DLSS is Ray Reconstruction, which keeps NR after DLSS", .temporary = true};
  }
  view.before_upscaling_on_rr = (facts.ray_reconstruction && !facts.ray_reconstruction_after_dlss);
  // A stage whose image the Direct3D 11 bridge cannot share is a fixed cause for that stage alone; it beats the temporary ones.
  const auto grey_fixed = [](OptionState* option, std::string_view fixed) {
    if (!fixed.empty() && (option->why.empty() || option->temporary)) {
      *option = {.why = fixed};
    }
  };
  grey_fixed(&at(view.stage_options, SourcePick::AFTER_DLSS), facts.after_dlss_fixed);
  grey_fixed(&before, facts.before_upscaling_fixed);
  if (!facts.present_fixed.empty()) {
    at(view.stage_options, SourcePick::PRESENT) = {.why = facts.present_fixed};  // a fixed cause beats the temporary one: it would not clear
  } else if (facts.frame_generation_blocks_present) {
    at(view.stage_options, SourcePick::PRESENT) = {.why = FG_PRESENT_OFF_REASON, .temporary = true};
  }
  // Held after the game's NGX shutdown on Direct3D 12, no stage can run until the game's DLSS starts again. That beats the other temporary causes
  // (it is why nothing runs now); a fixed cause keeps its own text, since it would not clear with the hold.
  const auto hold = [&facts](OptionState* option) {
    if (!facts.held.empty() && (option->why.empty() || option->temporary)) {
      *option = {.why = facts.held, .temporary = true};
    }
  };
  for (OptionState& option : view.stage_options) {
    hold(&option);
  }
  const OptionState stage_wish = at(view.stage_options, facts.preferred_stage);  // the preference's option, before the running one is un-greyed
  if (facts.stage) {
    view.stage = *facts.stage;
  } else if (selectable(stage_wish)) {
    view.stage = facts.preferred_stage;
  } else if (facts.preferred_stage == SourcePick::BEFORE_UPSCALING && selectable(at(view.stage_options, SourcePick::AFTER_DLSS))) {
    view.stage = SourcePick::AFTER_DLSS;  // Ray Reconstruction keeps NR after DLSS
  } else {
    view.stage = SourcePick::PRESENT;
  }

  // Motion vectors (Launchpad depends on the stage just decided).
  OptionState& dlss = at(view.motion_options, MotionPick::DLSS);
  grey_for_dlss(&dlss);
  if (dlss.why.empty() || dlss.temporary) {
    // A fixed reason beats "not seen yet": it would not clear when DLSS starts.
    if (!facts.dlss_motion_fixed.empty()) {
      dlss = {.why = facts.dlss_motion_fixed};
    } else if (selectable(dlss) && !facts.game_passes_motion) {
      dlss = {.why = "The game passes DLSS no motion vectors", .temporary = true};
    }
  }
  OptionState& launchpad = at(view.motion_options, MotionPick::LAUNCHPAD);
  if (!facts.launchpad_fixed.empty()) {
    launchpad = {.why = facts.launchpad_fixed};  // a fixed cause beats the temporary ones: it would not clear
  } else if (view.stage != SourcePick::PRESENT && !facts.present_fixed.empty()) {
    launchpad = {.why = facts.present_fixed};  // Launchpad runs at Present only, which cannot run again
  } else if (view.stage != SourcePick::PRESENT) {
    launchpad = {.why = "Launchpad feeds NR on the presented image only", .temporary = true};
  } else if (!facts.launchpad_ready) {
    launchpad = {.why = "Enable Launchpad above Nexus and allow Launchpad motion in Nexus.fx.", .temporary = true};
  }
  // Lumenite, as Launchpad.
  OptionState& lumenite = at(view.motion_options, MotionPick::LUMENITE);
  if (!facts.lumenite_fixed.empty()) {
    lumenite = {.why = facts.lumenite_fixed};
  } else if (view.stage != SourcePick::PRESENT && !facts.present_fixed.empty()) {
    lumenite = {.why = facts.present_fixed};
  } else if (view.stage != SourcePick::PRESENT) {
    lumenite = {.why = "Lumenite feeds NR on the presented image only", .temporary = true};
  } else if (!facts.lumenite_ready) {
    lumenite = {.why = "Enable Lumenite Kernel above Nexus and allow Lumenite motion in Nexus.fx.", .temporary = true};
  }
  if (facts.before_fg_late_effects) {
    launchpad = {.why = "Launchpad runs after frame generation", .temporary = true};
    lumenite = {.why = "Lumenite runs after frame generation", .temporary = true};
  }
  hold(&dlss);
  hold(&launchpad);
  hold(&lumenite);
  const OptionState motion_wish = at(view.motion_options, facts.preferred_motion);
  MotionPick resolved_motion = MotionPick::OFF;
  if (selectable(motion_wish)) {
    resolved_motion = facts.preferred_motion;
  } else if (facts.motion_auto && selectable(launchpad)) {
    resolved_motion = MotionPick::LAUNCHPAD;
  } else if (facts.motion_auto && selectable(lumenite)) {
    resolved_motion = MotionPick::LUMENITE;  // Auto's order: DLSS, Launchpad, Lumenite
  } else if ((facts.preferred_motion == MotionPick::LAUNCHPAD || facts.preferred_motion == MotionPick::LUMENITE) && view.stage != SourcePick::PRESENT
             && selectable(dlss)) {
    resolved_motion = MotionPick::DLSS;  // inside the game's frame a Launchpad or Lumenite preference runs on the game's own vectors (the engine's rule)
  }
  view.motion = facts.motion.value_or(resolved_motion);

  // Resolution.
  OptionState& match_game = at(view.resolution_options, ResolutionMode::MATCH_GAME);
  if (!facts.match_game_readable && facts.match_game_at_dlss_stages) {
    match_game = {.why = VULKAN_MATCH_GAME_REASON, .temporary = true};  // a DLSS stage here reads it
  } else if (!facts.match_game_readable) {
    match_game = {.why = "Match game needs the game's DLSS render size, which Nexus cannot read here"};
  } else if (!facts.dlss_seen) {
    match_game = {.why = DLSS_NOT_SEEN_REASON, .temporary = true};
  } else if (facts.dlss_off) {
    match_game = {.why = DLSS_OFF_REASON, .temporary = true};  // it reads DLSS's render size, which is off too
  }
  const OptionState resolution_wish = at(view.resolution_options, facts.preferred_resolution);
  view.resolution = facts.resolution.value_or(selectable(resolution_wish) ? facts.preferred_resolution : ResolutionMode::FULL);

  // What runs is possible by definition: its option is never greyed.
  at(view.stage_options, view.stage) = {};
  at(view.motion_options, view.motion) = {};
  at(view.resolution_options, view.resolution) = {};

  // Split chain: passes 2..N's "Runs at" rows. Where each pass runs is the context's chain; without one, the stored picks from pass 1's highlight,
  // raised to the pass before's stage (DecideChain's never-backwards rule; its fallbacks need the engine's facts).
  const uint32_t passes = std::clamp(facts.pass_count, 1u, MAX_PASSES);
  std::array<SourcePick, MAX_PASSES> runs = {};
  runs.fill(view.stage);
  if (facts.chain) {
    runs = *facts.chain;
  } else if (facts.split_capable) {
    for (uint32_t pass = 1u; pass < passes; ++pass) {
      const PassStage stored = facts.stored_stages[pass - 1u];
      runs[pass] = runs[pass - 1u];
      if (stored != PassStage::SAME) {
        runs[pass] = std::max(runs[pass - 1u], static_cast<SourcePick>(static_cast<uint32_t>(stored) - 1u));
      }
    }
  }
  view.split_capable = facts.split_capable;
  for (uint32_t pass = 1u; pass < passes; ++pass) {
    PassStageRow& row = view.pass_stages[pass - 1u];
    const SourcePick pass_before = runs[pass - 1u];
    row.runs = runs[pass];
    row.starts_group = (facts.split_capable && runs[pass] != pass_before);
    const PassStage stored = facts.stored_stages[pass - 1u];
    const auto runs_pick = static_cast<PassStage>(static_cast<uint32_t>(runs[pass]) + 1u);
    const bool runs_as_stored = (stored == runs_pick || (stored == PassStage::SAME && runs[pass] == pass_before));
    row.shown = (runs_as_stored ? stored : runs_pick);
    if (!facts.split_capable) {
      for (PassStageOption& option : row.options) {
        option = {.why = std::string(ONE_STAGE_REASON)};  // the highlight too: nothing here is a choice
      }
      continue;
    }
    for (uint32_t stage = 0u; stage < static_cast<uint32_t>(view.stage_options.size()); ++stage) {
      PassStageOption& option = row.options[stage + 1u];
      const auto pick = static_cast<SourcePick>(stage);
      const OptionState& setup_option = view.stage_options[stage];
      if (pick < pass_before) {
        option = {.why = std::format("Pass {} already runs at {}.", pass, StageLabel(pass_before, facts.before_framegen))};
      } else if (pick != pass_before && !setup_option.why.empty()) {
        option = {.why = std::string(setup_option.why), .temporary = setup_option.temporary};  // never the pass before's stage, which always takes it
      }
    }
    row.options[static_cast<size_t>(row.shown)] = {};  // what runs is possible by definition
  }

  // Stopped for the session, nothing can run, the highlights included: every option of the three rows is greyed with the fixed
  // reason (the card says it too), and there is no Why line. The same holds for a split chain's Runs at rows.
  if (!facts.stopped.empty()) {
    view.stopped = true;
    const auto stop = [&facts](auto& options) {
      for (OptionState& option : options) {
        option = {.why = facts.stopped};
      }
    };
    stop(view.stage_options);
    stop(view.motion_options);
    stop(view.resolution_options);
    for (PassStageRow& row : view.pass_stages) {  // the Runs at rows too
      for (PassStageOption& option : row.options) {
        option = {.why = std::string(facts.stopped)};
      }
    }
    return view;
  }
  // While held, the card says why NR waits (CardFacts::held), and a held context's card is never the working one, which alone draws the Why line.
  if (!facts.held.empty()) return view;

  // The Why line: temporary fallbacks from the preference only (a fixed cause has its tooltip). The first sentence as written (it starts with a name),
  // later ones with a capital.
  const auto add = [&view](std::string sentence) {
    if (!view.why.empty()) {
      sentence[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(sentence[0])));
      view.why += ' ';
    }
    view.why += sentence;
  };
  // A DLSS stage waits for the game's DLSS: not seen yet, or seen (a create) but not evaluated yet, or Vulkan's hand-off from Present.
  const bool stage_waits = (view.stage != facts.preferred_stage && facts.preferred_stage != SourcePick::PRESENT
                            && (selectable(stage_wish) || stage_wish.why == DLSS_NOT_SEEN_REASON));
  const bool motion_falls_back = (facts.preferred_motion == MotionPick::DLSS && view.motion != MotionPick::DLSS);
  const bool motion_waits = (motion_falls_back
                             && (motion_wish.why == DLSS_NOT_SEEN_REASON || (selectable(motion_wish) && facts.dlss_motion_gap == MotionGap::NONE)));
  const std::string_view stage_name = StageLabel(facts.preferred_stage, facts.before_framegen);
  // The game switched its DLSS off: what fell back returns when it is on again.
  const bool stage_off = (view.stage != facts.preferred_stage && facts.preferred_stage != SourcePick::PRESENT && stage_wish.why == DLSS_OFF_REASON);
  const bool motion_off = (motion_falls_back && motion_wish.why == DLSS_OFF_REASON);
  if (stage_off) {
    add(motion_off ? std::format("{} and DLSS's motion vectors return when the game's DLSS is on again.", stage_name)
                   : std::format("{} returns when the game's DLSS is on again.", stage_name));
  } else if (stage_waits) {
    add(motion_waits ? std::format("{} and DLSS's motion vectors start when the game renders with DLSS.", stage_name)
                     : std::format("{} starts when the game renders with DLSS.", stage_name));
  } else if (view.stage != facts.preferred_stage && stage_wish.temporary && facts.preferred_stage == SourcePick::BEFORE_UPSCALING) {
    add("Pre-DLSS returns when the game's DLSS is not Ray Reconstruction.");
  }
  if (motion_off) {
    if (!stage_off) {
      add("DLSS's motion vectors return when the game's DLSS is on again.");  // else said with the stage above
    }
  } else if (motion_waits && !stage_waits) {
    add("DLSS's motion vectors start when the game renders with DLSS.");
  } else if (motion_falls_back && (facts.dlss_motion_gap == MotionGap::GAME_PASSED_NONE || (motion_wish.temporary && !motion_waits))) {
    add("the game passes DLSS no motion vectors.");
  } else if (motion_falls_back && selectable(motion_wish) && facts.dlss_motion_gap == MotionGap::NO_COPY) {
    add("no copy of DLSS's motion vectors reaches the Present path (the GPU runs too far behind).");
  } else if (motion_falls_back && selectable(motion_wish) && facts.dlss_motion_gap == MotionGap::DLSS_PAUSED) {
    add("DLSS's motion vectors return when the game's DLSS runs again (it is paused, as in a menu or a loading screen).");
  }
  if (facts.preferred_motion == MotionPick::LAUNCHPAD && view.motion != MotionPick::LAUNCHPAD) {
    if (motion_wish.temporary && view.stage != SourcePick::PRESENT) {
      add("Launchpad's vectors return when NR runs at Present; inside the game's frame NR uses the game's own.");
    } else if (motion_wish.temporary) {
      add("Launchpad's vectors return when Launchpad and Nexus.fx's Nexus technique are on.");
    } else if (selectable(motion_wish) && facts.launchpad_gap == MotionGap::NO_NEXUS_MV) {
      add("no NEXUS_MV arrives: put Nexus.fx's Nexus technique below Launchpad.");
    }
  }
  if (facts.preferred_motion == MotionPick::LUMENITE && view.motion != MotionPick::LUMENITE) {
    if (motion_wish.temporary && view.stage != SourcePick::PRESENT) {
      add("Lumenite's vectors return when NR runs at Present; inside the game's frame NR uses the game's own.");
    } else if (motion_wish.temporary) {
      add("Lumenite's vectors return when Lumenite's Kernel and Nexus.fx's Nexus technique are on.");
    } else if (selectable(motion_wish) && facts.launchpad_gap == MotionGap::NO_NEXUS_MV) {
      add("no NEXUS_MV arrives: put Nexus.fx's Nexus technique below Lumenite's Kernel.");
    }
  }
  if (view.resolution != facts.preferred_resolution && facts.preferred_resolution == ResolutionMode::MATCH_GAME
      && (selectable(resolution_wish) || resolution_wish.why == DLSS_NOT_SEEN_REASON)) {
    add("Match game applies when the game renders with DLSS.");
  } else if (view.resolution != facts.preferred_resolution && facts.preferred_resolution == ResolutionMode::MATCH_GAME
             && resolution_wish.why == VULKAN_MATCH_GAME_REASON) {
    add("Match game applies when NR runs at After DLSS or Pre-DLSS.");
  } else if (view.resolution != facts.preferred_resolution && facts.preferred_resolution == ResolutionMode::MATCH_GAME
             && resolution_wish.why == DLSS_OFF_REASON) {
    add("Match game applies when the game's DLSS is on again.");
  }
  return view;
}

LiveCard BuildLiveCard(const SetupFacts& facts, const SetupView& shown) {
  LiveCard card;
  card.stage = StageLabel(shown.stage);
  switch (shown.motion) {
    case MotionPick::OFF:       card.motion = "none"; break;
    case MotionPick::DLSS:      card.motion = (facts.motion_copied ? "DLSS (the game's, copied for Present)" : "DLSS (the game's)"); break;
    case MotionPick::LAUNCHPAD: card.motion = "Launchpad"; break;
    case MotionPick::LUMENITE:  card.motion = "Lumenite"; break;
  }
  std::string mode;
  switch (shown.resolution) {
    case ResolutionMode::FULL:        mode = "Full"; break;
    case ResolutionMode::QUALITY:     mode = "Quality"; break;
    case ResolutionMode::BALANCED:    mode = "Balanced"; break;
    case ResolutionMode::PERFORMANCE: mode = "Performance"; break;
    case ResolutionMode::MATCH_GAME:  mode = "Match game"; break;
    case ResolutionMode::CUSTOM:
      mode = facts.resolution_asymmetric
          ? std::format("Custom {:.0f}% × {:.0f}%", facts.custom_scale, facts.custom_scale_y)
          : std::format("Custom {:.0f} %", facts.custom_scale);
      break;
  }
  const std::string_view upsampling = (facts.upsampling == color::Upsampling::CLASSIC ? "Classic" : "Edge-aware");
  const nr::Size work = facts.work;
  const bool full_size = (facts.frame.Empty() || work == facts.frame);
  if (work.Empty()) {
    card.resolution = mode;
  } else if (shown.stage == SourcePick::BEFORE_UPSCALING) {
    if (!facts.canvas.Empty() && facts.canvas != work) {
      card.resolution = std::format("{}x{} ({}, a {}x{} render padded)", facts.canvas.width, facts.canvas.height, mode, work.width, work.height);
    } else if (full_size) {
      card.resolution = std::format("{}x{} ({}, the render size)", work.width, work.height, mode);
    } else {
      card.resolution = std::format("{}x{} of the {}x{} render ({}, {})", work.width, work.height, facts.frame.width, facts.frame.height, mode, upsampling);
    }
  } else if (full_size) {
    card.resolution = std::format("{}x{} ({})", work.width, work.height, mode);
  } else {
    card.resolution = std::format("{}x{} of {}x{} ({}, {})", work.width, work.height, facts.frame.width, facts.frame.height, mode, upsampling);
  }
  for (const std::string_view note : {facts.latch_note, facts.passes_note, facts.chain_note, facts.frame_generation_line}) {
    if (!note.empty()) {
      card.note = std::string(note);
      break;
    }
  }
  card.footer = std::format("{} · {}/{} {}", facts.api, facts.passes_run, facts.passes_requested, (facts.passes_requested == 1u ? "pass" : "passes"));
  if (facts.vram_bytes > 0u) {
    card.footer += std::format(" · VRAM {:.0f} MiB", static_cast<double>(facts.vram_bytes) / BYTES_PER_MIB);
  }
  if (facts.gpu_timing_valid) {
    card.footer += std::format(" · {}: NR {:.2f} ms / stage {:.2f} ms", GpuStageName(facts.gpu_timing_stage), facts.gpu_nr_ms, facts.gpu_total_ms);
  }
  return card;
}

SetupView SetupSettle::Update(SetupView resolved, std::chrono::steady_clock::time_point now, std::chrono::milliseconds settle) {
  if (!last_update_ || now - *last_update_ > 2 * settle) {
    rows_ = {};  // the first draw, or the overlay was closed for a while: what runs shows at once
  }
  last_update_ = now;
  const std::array<uint32_t, 3> wanted = {
      static_cast<uint32_t>(resolved.stage),
      static_cast<uint32_t>(resolved.motion),
      static_cast<uint32_t>(resolved.resolution),
  };
  std::array<uint32_t, 3> shown = {};
  bool settling = false;
  for (size_t index = 0u; index < rows_.size(); ++index) {
    Row& row = rows_[index];
    if (!row.shown || row.shown == wanted[index]) {
      row.shown = wanted[index];
      row.candidate.reset();
    } else {
      if (row.candidate != wanted[index]) {
        row.candidate = wanted[index];
        row.since = now;
      }
      if (now - row.since >= settle) {
        row.shown = wanted[index];
        row.candidate.reset();
      }
    }
    shown[index] = *row.shown;
    settling = settling || (*row.shown != wanted[index]);
  }
  resolved.stage = static_cast<SourcePick>(shown[0]);
  resolved.motion = static_cast<MotionPick>(shown[1]);
  resolved.resolution = static_cast<ResolutionMode>(shown[2]);
  // What is shown is what ran a moment ago: never greyed, and the Why belongs to the resolved highlights. Unless nothing can run again.
  if (!resolved.stopped) {
    resolved.stage_options[shown[0]] = {};
    resolved.motion_options[shown[1]] = {};
    resolved.resolution_options[shown[2]] = {};
  }
  if (settling) {
    resolved.why.clear();
  }
  return resolved;
}

void SetupSettle::Clicked(SetupRow row, uint32_t index) {
  Row& clicked = rows_[static_cast<size_t>(row)];
  clicked.shown = index;
  clicked.candidate.reset();
}

void SetupSettle::ClickedBest(SetupRow row, uint32_t index, const SetupView& options, bool motion_auto) {
  const auto runs = [](const auto& states, auto pick) { return states[static_cast<size_t>(pick)].why.empty(); };
  uint32_t best = index;
  switch (row) {
    case SetupRow::STAGE:
      if (!runs(options.stage_options, index)) {
        const bool after_dlss = (index == static_cast<uint32_t>(SourcePick::BEFORE_UPSCALING) && runs(options.stage_options, SourcePick::AFTER_DLSS));
        best = static_cast<uint32_t>(after_dlss ? SourcePick::AFTER_DLSS : SourcePick::PRESENT);
      }
      break;
    case SetupRow::MOTION:
      if (!runs(options.motion_options, index)) {
        const std::optional<uint32_t>& stage = rows_[static_cast<size_t>(SetupRow::STAGE)].shown;
        const bool present = (!stage || *stage == static_cast<uint32_t>(SourcePick::PRESENT));
        const bool launchpad = (motion_auto && present && runs(options.motion_options, MotionPick::LAUNCHPAD));
        const bool lumenite = (motion_auto && present && runs(options.motion_options, MotionPick::LUMENITE));  // Auto's order
        best = static_cast<uint32_t>(launchpad ? MotionPick::LAUNCHPAD : lumenite ? MotionPick::LUMENITE : MotionPick::OFF);
      }
      break;
    case SetupRow::RESOLUTION:
      if (!runs(options.resolution_options, index)) {
        best = static_cast<uint32_t>(ResolutionMode::FULL);
      }
      break;
  }
  Clicked(row, best);
}

std::string FormatStatusLine(const StatusView& view) {
  std::string line(nr::SessionStateName(view.state));
  if (view.suspended) {
    line += " (suspended: game needs VRAM)";
  }
  if (view.state == nr::SessionState::GRACE) {
    // Round up to whole seconds: a caller must never see "released in 0 s" while still counting down.
    const auto seconds_left = (view.grace_remaining.count() + 999) / 1000;
    line += std::format(": NR memory is released in {} s", seconds_left);
    return line;
  }
  if (view.state != nr::SessionState::ACTIVE) return line;
  line += std::format(" | {}/{} passes", view.passes_run, view.passes_requested);
  if (!view.frame.Empty()) {
    line += std::format(" | {}x{}", view.frame.width, view.frame.height);
  }
  if (!view.trigger.empty()) {
    line += std::format(" | {}", view.trigger);
  }
  if (view.encoding) {
    line += std::format(" | {}", color::EncodingName(*view.encoding));
    if (*view.encoding != color::Encoding::SRGB && view.diffuse_white_nits > 0.f) {
      line += std::format(", diffuse white {} nits", view.diffuse_white_nits);
    }
  }
  return line;
}

std::string FormatFrameGenerationLine(bool active, uint32_t multiplier, bool from_ngx, bool from_streamline) {
  if (!active) return "Frame generation: off";
  const char* source = from_streamline ? ", Streamline" : (from_ngx ? ", NGX" : "");
  return std::format("Frame generation: on ({}x{})", multiplier, source);
}

std::string FormatXmxLive(const XmxFacts& facts) {
  if (!facts.failure.empty()) return std::format("XMX: cannot start ({})", facts.failure);
  if (facts.generation) {
    // A route that launched nothing is not the one producing the frames: the DXIL port is, and the
    // frame rate cannot say which -- it rises either way.
    if (facts.launches == 0u) {
      if (facts.layers == 0u) return "XMX: Intel XeFG is generating (DP4A port)";
      return facts.fallbacks == 0u
                 ? std::format("XMX: Intel XeFG is generating (DP4A port; {} layers, 0 launches)", facts.layers)
                 : std::format("XMX: Intel XeFG is generating (DP4A port; {} layers, 0 launches, {} fell back)",
                               facts.layers, facts.fallbacks);
    }
    // The tensor-core line: what the CUDA route has actually run, so a silent regression to the
    // DXIL port (or a layer it stopped recognizing) is visible without reading the log.
    if (facts.fallbacks != 0u) {
      return std::format("XMX: Intel XeFG is generating (tensor cores {} layers, {} launches, {} fell back)",
                         facts.layers, facts.launches, facts.fallbacks);
    }
    return std::format("XMX: Intel XeFG is generating (tensor cores {} layers, {} launches)", facts.layers,
                       facts.launches);
  }
  // Up and no frame: a game that has stopped calling DLSS-G is pausing the mode, and one that is
  // still calling it has a reason -- and both are a different answer from "not started yet".
  if (facts.hooked) {
    if (!facts.evaluating)
      return "XMX: XeFG is up; DLSS-G is not being called (a menu, a cutscene, or the game's own frame generation off)";
    if (!facts.idle.empty()) return std::format("XMX: not generating ({})", facts.idle);
    return "XMX: XeFG is up, waiting for a frame from the game's DLSS-G";
  }
  return "XMX: waiting for the game's DLSS-G to be evaluated";
}

std::string FormatDlssLive(const std::string& mode_name, const std::string& model_name, bool ray_reconstruction,
                            uint32_t render_width, uint32_t render_height, uint32_t output_width, uint32_t output_height) {
  // One complete line, whichever parts exist: Localize matches whole strings, so a concatenation would
  // never be translated. The sizes come from the game's own create, so they are what DLSS is rendering
  // into -- the one place a render-scale override becomes visible.
  const bool sized = (render_width != 0u && render_height != 0u && output_width != 0u && output_height != 0u);
  // The mode carries the share of the output it renders at, so an override reads off the name: 40 % beside
  // Performance is the override answering, 50 % DLSS's own ratio for that mode. It comes from the created sizes,
  // so a game that ignored the override shows what it did rather than what was asked for.
  const std::string named = (sized && !mode_name.empty())
                                ? std::format("{} ({}%)", mode_name, (render_width * 100u + output_width / 2u) / output_width)
                                : mode_name;
  std::string line;
  if (mode_name.empty()) return {};
  line = model_name.empty() ? std::format("DLSS: {}", named)
                            : std::format("DLSS: {} ({} model {})", named, ray_reconstruction ? "RR" : "SR", model_name);
  if (sized) line += std::format(" {}x{} -> {}x{}", render_width, render_height, output_width, output_height);
  // Localize has patterns both with and without the size suffix, so the selection stays translated
  // when the game has supplied dimensions.
  return line;
}

std::string FormatMultiplierLive(bool dynamic, uint32_t multiplier, bool panel_multiplier, uint32_t panel_choice,
                                 std::string_view fg_model) {
  if (dynamic) return fg_model.empty() ? "Frame generation: Dynamic MFG picks the multiplier"
      : std::format("Frame generation: Dynamic MFG picks the multiplier (DLSS-G model {})", fg_model);
  if (multiplier < 2u) return {};
  if (panel_multiplier) return fg_model.empty() ? std::format("Frame generation: {}x", multiplier)
      : std::format("Frame generation: {}x (DLSS-G model {})", multiplier, fg_model);
  // A game whose own request already equals the panel's choice is forwarded untouched, so the count is
  // the game's -- but saying that choice was "refused" while the row shows that very multiplier reads as
  // a contradiction. The refusal is only a fact when the two numbers differ.
  if (panel_choice >= 2u && panel_choice != multiplier) return fg_model.empty()
      ? std::format("Frame generation: {}x (the game's own; {}x was refused)", multiplier, panel_choice)
      : std::format("Frame generation: {}x (the game's own; {}x was refused, DLSS-G model {})", multiplier, panel_choice, fg_model);
  return fg_model.empty() ? std::format("Frame generation: {}x (the game's own)", multiplier)
      : std::format("Frame generation: {}x (the game's own, DLSS-G model {})", multiplier, fg_model);
}

std::string FormatHudInputsLive(const HudInputsFacts& facts) {
  if (!facts.wanted) {
    if (!facts.off_applied) return {};
    return facts.refused ? "FG Off: restoring the game's request was refused; toggle game FG to retry"
                         : "FG Off: waiting to restore the game's request";
  }
  if (!facts.streamline) return "FG Off: waiting for Streamline DLSS-G";
  if (facts.unsupported) return "FG Off: unsupported options ABI; no request submitted";
  if (facts.refused) return "FG Off: backend refused Off; check the log";
  if (!facts.off_applied) return "FG Off: waiting for the game's FG request";
  return "FG Off: backend accepted Off; UI correction still needs game-provided HUD inputs";
}

std::string FormatHudInputsTags(const HudInputsFacts& facts) {
  if (!facts.wanted && !facts.off_applied) return {};
  // Recent means a non-empty tag arrived within two seconds, not a validated same-frame pair.
  // The existing UI-correction note still explains whether the pair can actually be used.
  return std::format("FG Off inputs: HUD-less {}, opacity {}; recent tags {}/{}; FG evaluate calls {}; last presented batch {}",
                     facts.hudless_tags, facts.opacity_tags, facts.hudless_recent ? 1 : 0, facts.opacity_recent ? 1 : 0,
                     facts.fg_evaluates, facts.presented_batch);
}

std::string FormatFrameRateLine(uint32_t real_milli, uint32_t output_milli, bool output_estimated, uint64_t age_ms) {
  // A window older than two seconds is not "now" any more (a paused or minimized game): say nothing
  // rather than a stale number.
  if (real_milli == 0u || age_ms > 2000u) return {};
  const double real = static_cast<double>(real_milli) / 1000.0;
  // With frame generation off there is no second rate to report: real and output are the same number,
  // and printing it twice reads as though generation were running.
  if (output_milli <= real_milli) return std::format("Frame rate: {:.1f}", real);
  const double output = static_cast<double>(output_milli) / 1000.0;
  if (output_estimated) return std::format("Frame rate: {:.1f} real, {:.1f} estimated", real, output);
  return std::format("Frame rate: {:.1f} real, {:.1f} generated", real, output);
}

std::string FormatDynamicMfgLive(const DynamicMfgFacts& facts) {
  if (!facts.wanted) return {};
  // The target is what the panel asked Dynamic MFG to hold, not what the game happens to run at: the
  // multiplier follows the target, so a line about the moment-to-moment rate would describe the scene
  // rather than the choice.
  const bool counted = (facts.multiplier >= 2u);
  const bool targeted = (facts.target_fps != 0u);
  if (facts.in_force) {
    if (counted && targeted) return std::format("Dynamic MFG: on (target {} FPS, now {}x)", facts.target_fps, facts.multiplier);
    if (targeted) return std::format("Dynamic MFG: on (target {} FPS)", facts.target_fps);
    if (counted) return std::format("Dynamic MFG: on (now {}x)", facts.multiplier);
    return "Dynamic MFG: on (target: the display's refresh rate)";
  }
  if (!facts.d3d12) return "Dynamic MFG: Direct3D 12 only";
  if (facts.declined) return "Dynamic MFG: refused by the runtime (toggle to retry)";
  if (!facts.support_known) return "Dynamic MFG: waiting for the runtime's support answer";
  if (!facts.supported) return "Dynamic MFG: not supported by this runtime";
  if (!facts.ready) {
    return (counted ? std::format("Dynamic MFG: waiting for frame generation (last {}x)", facts.multiplier)
                    : std::string("Dynamic MFG: waiting for frame generation"));
  }
  return "Dynamic MFG: applies at the next call";
}

std::string FormatReflexLive(bool known, uint32_t mode, uint32_t fps_cap, bool rejected, bool unavailable) {
  if (unavailable) return "Reflex: native settings unavailable";
  if (rejected && fps_cap != 0u) return std::format("Reflex: cap change refused (last accepted {} FPS)", fps_cap);
  if (rejected) return "Reflex: driver refused the requested settings";
  if (!known) return "Reflex: no settings observed";
  if (mode == 0u && fps_cap != 0u) return std::format("Reflex: off, cap {} FPS", fps_cap);
  if (mode == 0u) return "Reflex: off";
  if (fps_cap == 0u) return (mode == 2u ? "Reflex: on + boost" : "Reflex: on");
  return std::format("Reflex: {}, cap {} FPS", (mode == 2u ? "on + boost" : "on"), fps_cap);
}

std::optional<std::string> FrameGenerationWarning(bool active, uint32_t passes) {
  if (!active || passes <= 1u) return std::nullopt;
  return std::format("Frame generation is on: {} NR passes can push it past its frame budget; one pass is safest", passes);
}

std::string_view KeepFacesUnavailable(const KeepFacesFacts& facts) {
  if (!facts.nr_runs) return "NR does not run in this game";
  if (!facts.gpu_ready) return "Keep faces cannot run on this GPU (ReShade.log says why)";
  return {};
}

std::string_view BeforeFgUnavailable(const BeforeFgFacts& facts) {
  if (!facts.api_supported) return BEFORE_FG_API_REASON;
  if (!facts.hooks_installed) return text::BeforeFgNoteLine(text::BeforeFgNote::HOOKS_UNAVAILABLE);
  if (!facts.streamline_loaded) return BEFORE_FG_NO_STREAMLINE_REASON;
  if (!facts.frame_generation_running) return BEFORE_FG_FG_OFF_REASON;
  return {};
}

std::string_view DiffuseWhiteUnavailable(std::optional<color::Encoding> encoding) {
  return (encoding.has_value() && color::IsSdr(*encoding)) ? DIFFUSE_WHITE_SRGB_REASON : std::string_view();
}

std::string_view ColorFixUnavailable(std::string_view key, std::optional<color::Encoding> encoding) {
  if (!encoding.has_value()) return {};
  if (key == "LinearUnitNits") {
    const bool linear = (*encoding == color::Encoding::LINEAR_BT709 || *encoding == color::Encoding::SCRGB || *encoding == color::Encoding::SCRGB_NL);
    return (linear ? std::string_view() : LINEAR_UNIT_REASON);
  }
  if ((key == "SourcePrimaries" || key == "NeuralTransfer") && color::IsSdr(*encoding)) return SRGB_FIX_REASON;
  return {};
}

StatusCard BuildStatusCard(const CardFacts& facts) {
  const auto card = [&facts](CardStage stage, std::string title, std::string_view reason, std::vector<std::string> fixes,
                       CardButton button) {
    return StatusCard{.stage = stage, .working = stage == CardStage::WORKING, .title = std::move(title), .reason = std::string(reason),
                      .before_fg_note = std::string(facts.before_fg_note), .fixes = std::move(fixes), .button = button};
  };
  if (!facts.device_problem.empty()) {
    return card(CardStage::DEVICE, "Nexus is not running on this device", facts.device_problem, {}, CardButton::NONE);
  }
  // Only while NR is on: a user who turned it off sees the normal off state, and the failure (remembered by the add-on) comes
  // back with Retry now when they turn it on again.
  // The 2-strike rule's second stop, for a bridge's private device and the helper alike.
  if (facts.private_stops_final) {
    return card(CardStage::DEVICE, "NR stopped twice", PRIVATE_DEVICE_STOPPED_TWICE_REASON, {"Restart the game to use NR again."}, CardButton::NONE);
  }
  // A stop on the adapter's shared device is final at once (no new device can be made while the game runs).
  if (facts.private_stop_unretryable && !facts.private_stopped.empty()) {
    return card(CardStage::DEVICE, (facts.device_lost ? "The GPU device was removed" : "NR stopped"), facts.private_stopped,
                {"Restart the game to use NR again."}, CardButton::NONE);
  }
  if (!facts.helper_problem.empty() && facts.enabled) {
    return card(CardStage::DEVICE, "Nexus's 64-bit helper stopped", facts.helper_problem, {"Retry now starts it again."},
                CardButton::RETRY_NOW);
  }
  // A bridge's private device stopped (the first time this session): Retry now builds a new one, as the helper's card restarts the helper.
  if (!facts.private_stopped.empty() && facts.enabled) {
    return card(CardStage::DEVICE, (facts.device_lost ? "The GPU device was removed" : "NR stopped"), facts.private_stopped,
                {"Retry now starts NR again on a new device."}, CardButton::RETRY_NOW);
  }
  if (facts.device_lost) {
    return card(CardStage::DEVICE, "The GPU device was removed", facts.output_problem, {"Restart the game to use NR again."},
                CardButton::NONE);
  }
  // NR stopped on this device for the session (the game shut NVIDIA's NGX down while NR's work was still running).
  if (!facts.stopped.empty()) return card(CardStage::DEVICE, "NR stopped", facts.stopped, {"Restart the game to use NR again."}, CardButton::NONE);
  if (facts.claimed_elsewhere) {
    return card(CardStage::DEVICE, "NR runs on another device", "NR runs on another D3D12 device in this game.",
                {"One device per game runs NR; this one waits."}, CardButton::NONE);
  }
  if (!facts.blocked.empty()) {
    if (facts.runtime_in_game_folder) {
      return card(CardStage::RUNTIME, std::string(RUNTIME_COPY_TITLE), facts.blocked, {std::format(RUNTIME_COPY_ACTION, facts.addon_file)}, CardButton::NONE);
    }
    if (facts.blocked_stage == CardStage::RUNTIME) {
      return card(CardStage::RUNTIME, "The NR runtime was not found", facts.blocked,
                  {std::format("Copy nvngx_dlssnr.dll into the XY-Nexus folder next to {}, or set Runtime path (Advanced).", facts.addon_file)},
                  CardButton::NONE);
    }
    return card(CardStage::CONFLICTS, "Another NR tool is running", facts.blocked,
                {"Remove the other NR add-on, or set \"When another NR producer runs\" to Observe (Advanced)."},
                CardButton::NONE);
  }
  if (!facts.enabled) return card(CardStage::SWITCH, "NR is off", "Neural rendering is switched off.", {}, CardButton::NONE);
  // After the game's NGX shutdown on Direct3D 12 NR waits for the game's DLSS, whatever the stage (a temporary cause; Setup greys with the same text).
  if (!facts.held.empty()) return card(CardStage::PLACEMENT, "Waiting for the game's DLSS", facts.held, {}, CardButton::NONE);
  const nr::SessionStatus& session = facts.session;
  if (session.state == nr::SessionState::FAILED) {
    std::string next = (session.retry_in ? std::format("Retrying automatically in {} s.", (session.retry_in->count() + 999) / 1000)
                        : session.retries_exhausted ? std::string("Automatic retries stopped: change a setting, or retry now.")
                                                    : std::string("Retry now, or change a setting."));
    return card(CardStage::SESSION, "NR failed", session.message, {std::move(next)}, CardButton::RETRY_NOW);
  }
  // The video memory cards also offer the looser Video memory checks there are.
  std::string_view looser_checks;
  switch (facts.vram_check) {
    case nr::VramCheck::CAREFUL: looser_checks = "Relaxed or Off"; break;
    case nr::VramCheck::RELAXED: looser_checks = "Off"; break;
    case nr::VramCheck::OFF:     break;
  }
  if (session.suspended) {
    std::string need_less = (looser_checks.empty() ? std::string("Lower Resolution or Pass count to need less.")
                             : std::format("Lower Resolution or Pass count to need less, or set Video memory check to {} (Advanced).", looser_checks));
    return card(CardStage::SESSION, "Paused: the game needs video memory", session.message,
                {"NR resumes when memory frees up (Resume when VRAM frees up).", std::move(need_less)}, CardButton::NONE);
  }
  if (!facts.output_problem.empty()) {
    return card(CardStage::PLACEMENT, "NR cannot run on this image", facts.output_problem, {}, CardButton::NONE);
  }
  if (!facts.placement_note.empty()) {
    if (facts.dlss_latched) {
      return card(CardStage::PLACEMENT, "NR after DLSS is off", facts.placement_note,
                  {"The device was removed soon after NR ran inside the game's frame.",
                   "Clear the latch to try again from the next start."},
                  CardButton::NONE);
    }
    return card(CardStage::PLACEMENT, "Waiting", facts.placement_note, {}, CardButton::NONE);
  }
  // FAILED already returned above: only ACTIVE falls through to the placement and skip checks below.
  switch (session.state) {
    case nr::SessionState::OFF:
    case nr::SessionState::LOADING:
      return card(CardStage::SESSION, "Starting NR", "NR loads with the next frame.", {}, CardButton::NONE);
    case nr::SessionState::GRACE:
    case nr::SessionState::DRAINING:
      return card(CardStage::SESSION, "NR is releasing its memory", "NR starts again once the release finishes.", {},
                  CardButton::NONE);
    case nr::SessionState::ACTIVE:
    default: break;
  }
  if (!facts.nr_applied) {
    const std::string_view reason =
        (facts.skip_from_session && !session.message.empty() ? std::string_view(session.message) : nr::SkipReasonText(facts.skip_reason));
    if (facts.skip_reason == nr::SkipReason::BUDGET) {
      std::string need_less =
          (looser_checks.empty() ? std::string("Lower Resolution or Pass count, or close other GPU programs.")
           : std::format("Lower Resolution or Pass count, close other GPU programs, or set Video memory check to {} (Advanced).", looser_checks));
      return card(CardStage::BUDGET, "Not enough video memory for NR", reason, {std::move(need_less)}, CardButton::NONE);
    }
    if (facts.skip_reason == nr::SkipReason::FRAME_TOO_SMALL || facts.skip_reason == nr::SkipReason::RESIZING) {
      return card(CardStage::FRAME, "Waiting for a usable frame", reason, {"NR needs at least " NEXUS_NR_FLOOR_TEXT "."}, CardButton::NONE);
    }
    if (facts.skip_reason == nr::SkipReason::EVALUATE_FAILED || facts.skip_reason == nr::SkipReason::CREATE_FAILED) {
      return card(CardStage::EVALUATE, "NR's evaluate failed", reason, {}, CardButton::NONE);
    }
    if (facts.skip_reason == nr::SkipReason::FRAME_GENERATION_ON) {
      return card(CardStage::PLACEMENT, "NR skipped this frame", reason,
                  {"Choose After DLSS, or turn on Present with frame generation (Advanced)."}, CardButton::NONE);
    }
    if (reason.empty()) return card(CardStage::PLACEMENT, "Waiting for a frame", "NR has not run yet.", {}, CardButton::NONE);
    return card(CardStage::PLACEMENT, "NR skipped this frame", reason, {}, CardButton::NONE);
  }
  StatusCard working = card(CardStage::WORKING, WORKING_TITLE, facts.working_line, {}, CardButton::NONE);
  if (facts.passes_run < session.passes_requested) {
    working.fixes.push_back(session.message.empty()
                                ? std::format("Running {} of {} passes.", facts.passes_run, session.passes_requested)
                                : session.message);
  }
  if (!session.faces_note.empty()) {
    working.fixes.emplace_back(session.faces_note);  // Keep faces paused or stopped while NR works
  }
  return working;
}

}  // namespace nexus::ui
