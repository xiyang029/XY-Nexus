#include "addon/frame_config.hpp"

#include <optional>

#include "addon/before_fg_decision.hpp"
#include "state/compute_shadow.hpp"

namespace nexus::addon {
namespace {

sources::LookConfig LookConfigFrom(const ui::Settings& settings) {
  sources::LookConfig config = {
      .look = settings.look,
      .fixes = {
          .primaries = settings.source_primaries,
          .linear_unit_nits = settings.linear_unit_nits,
          .input_exposure = settings.input_exposure,
          .auto_blend = settings.auto_exposure_blend,
          .smooth_adapt = (settings.exposure_adapt == ui::ExposureAdapt::SMOOTH),
          .adapt_brighter = settings.adapt_brighter_stops,
          .adapt_darker = settings.adapt_darker_stops,
          .transfer = settings.neural_transfer,
          .chroma_clamp = settings.chroma_clamp,
          .near_black_guard = settings.near_black_guard,
      },
      .encoding = settings.encoding,
      .diffuse_white_nits = settings.diffuse_white_nits,
      .transfer_strength = settings.transfer_strength,
      .color_strength = settings.color_strength,
      .present_ui_correction = (settings.ui_correction == ui::UiCorrection::ON),
      .keep_faces = {.enabled = settings.keep_faces, .protection = settings.face_protection, .lighting_scale = settings.lighting_scale,
                     .show_mask = settings.show_face_mask, .tuning = settings.face_tuning},
  };
  for (size_t index = 0u; index < settings.passes.size(); ++index) {
    const auto& pass = settings.passes[index];
    if (pass.follow_pass1) continue;
    config.later_strengths[index] = {.transfer = pass.transfer_strength, .color = pass.color_strength};
    config.later_controls[index] = nr::Controls{
        .intensity = pass.intensity, .local_tone = pass.local_tone, .local_structure = pass.local_structure,
        .auto_mask = pass.auto_mask, .skin_structure = pass.skin_structure, .style = pass.style,
        .mask_blend_mode = settings.mask_blend_mode,
    };
  }
  return config;
}

}  // namespace

FrameSettings BuildFrameSettings(const FrameSettingsInputs& inputs) {
  const ui::Settings& settings = *inputs.settings;
  FrameSettings frame = {
      .session = ui::ToSessionOptions(settings),
      .controls = ui::ToControls(settings),
      .encoding = settings.encoding,
      .diffuse_white_nits = settings.diffuse_white_nits,
      .source = settings.source,
      .allow_cross_queue_passes = settings.allow_cross_queue_passes,
      .hudless_use = (settings.ui_correction == ui::UiCorrection::ON ? HudlessUse::USE : HudlessUse::NEVER),
      .hide_hudless = settings.hide_hudless,
      // Launchpad and Lumenite feed the presented image only: inside the game's frame either runs on DLSS's own vectors.
      .motion_vectors = (settings.motion_vectors == ui::MotionVectorSource::AUTO
                         || settings.motion_vectors == ui::MotionVectorSource::DLSS
                         || ((settings.motion_vectors == ui::MotionVectorSource::LAUNCHPAD || settings.motion_vectors == ui::MotionVectorSource::LUMENITE)
                             && settings.source != ui::PlacementSource::PRESENT)),
      .motion_vectors_want_launchpad = (settings.motion_vectors == ui::MotionVectorSource::LAUNCHPAD
                                        || settings.motion_vectors == ui::MotionVectorSource::LUMENITE),
      .motion_scale_x = settings.motion_scale_x,
      .motion_scale_y = settings.motion_scale_y,
      .depth_inverted = (settings.depth_direction == ui::DepthDirection::GAME
                             ? std::optional<bool>()
                             : std::optional<bool>(settings.depth_direction == ui::DepthDirection::INVERTED)),
      .chained_history = settings.chained_history,
      .restore = (settings.state_restore == ui::StateRestore::MINIMAL ? state::RestoreMode::MINIMAL
                                                                      : state::RestoreMode::FULL),
      .resolution = settings.resolution_mode,
      .resolution_scale = settings.resolution_scale,
      .resolution_asymmetric = settings.resolution_asymmetric,
      .resolution_scale_y = settings.resolution_scale_y,
      .upsampling = settings.upsampling,
      // Edge scaling plans any work grid: FromPercent, MapToWork, MakeAxis and WarpedExtent each work one axis at a time, so
      // the grid lands on an anisotropic work size as correctly as on a uniform one, and both savings apply at once.
      .foveation = settings.foveation,
      .foveation_width = settings.foveation_width,
      .foveation_height = settings.foveation_height,
      .foveation_falloff_x = settings.foveation_falloff_x,
      .foveation_falloff_y = settings.foveation_falloff_y,
      .foveation_edge_x = settings.foveation_edge_x,
      .foveation_edge_y = settings.foveation_edge_y,
      .pre_upscale = settings.pre_upscale,
      .native_nr_mode = settings.native_nr_mode,
      .look = LookConfigFrom(settings),
      .launchpad_motion = (settings.motion_vectors == ui::MotionVectorSource::AUTO || settings.motion_vectors == ui::MotionVectorSource::LAUNCHPAD
                           || settings.motion_vectors == ui::MotionVectorSource::LUMENITE),
      .settings_generation = inputs.settings_generation,
      // The later stage groups' own Resolution and "Keep faces here" (After DLSS, Present). `split_capable` is the add-on's.
      .stage_resolution = {{{.mode = settings.resolution_mode_after_dlss, .scale = settings.resolution_scale_after_dlss},
                             {.mode = settings.resolution_mode_present, .scale = settings.resolution_scale_present}}},
      .stage_keep_faces = {settings.keep_faces_after_dlss, settings.keep_faces_present},
  };
  // Split chain: passes 2..10's "Runs at" (PASS_STAGE).
  for (size_t index = 0u; index < settings.passes.size(); ++index) {
    frame.pass_stages[index] = settings.passes[index].stage;
  }
  return frame;
}

FrameFacts BuildFrameFacts(const ui::Settings& settings, const FrameFactsInputs& inputs) {
  return {
      .fg_present_path = settings.fg_present == ui::Settings::FgPresent::AFTER ? FgPresentPath::ALL_PRESENTS : FgPresentPath::NORMAL,
      .ngx_frame_generation = inputs.ngx_frame_generation,
      .nr_allowed = inputs.nr_allowed,
      .nexus_mv_lumenite = inputs.nexus_mv_lumenite,
  };
}

void ApplyGameFacingPresent(FrameSettings& frame_settings, FrameFacts& facts, const ui::Settings& settings) {
  facts.game_facing_present = true;
  facts.fg_present_path = FgPresentPath::BEFORE_READY;
  facts.effects_on = false;
  ApplyOuterInputs(frame_settings, facts, OuterMotionAction(settings.motion_vectors, settings.before_fg_motion));
}

}  // namespace nexus::addon
