#include "sources/after_dlss_source.hpp"

#include <utility>

namespace nexus::sources {

// The original game handle's before/after resource staging uses the same device-owned pipeline object,
// while the NR feature itself remains the game's NGX handle.
AfterDlssSource::AfterDlssSource(NrPipeline& pipeline, nr::Timeline& timeline) : pipeline_(pipeline), timeline_(timeline) {}

nr::Rect ResolveOutputRegion(const ngx_hooks::DlssFrame& frame) {
  if (frame.output_region.width != 0u && frame.output_region.height != 0u) return frame.output_region;
  if (frame.output == nullptr) return {};
  const D3D12_RESOURCE_DESC output = frame.output->GetDesc();
  return {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(output.Width), .height = output.Height};
}

GameFrame ReadGameFrame(const ngx_hooks::DlssFrame& frame, ID3D12Resource* resource, nr::Rect region, bool reset_hint,
                        const AfterDlssConfig& config) {
  const bool native = frame.native_nr.has_value();
  color::Encoding encoding = config.encoding;
  if (encoding == color::Encoding::AUTO) {
    encoding = native
        ? color::ResolveEncoding(encoding, color::ColorSpace::UNKNOWN, frame.color ? frame.color->GetDesc().Format : DXGI_FORMAT_UNKNOWN).value_or(color::Encoding::SRGB)
        : (frame.snapshot.IsHdr() ? color::Encoding::LINEAR_BT709 : color::Encoding::SRGB);
  }
  GameFrame game = {
      .target = {
          .resource = resource,
          .region = region,
          .encoding = encoding,
          .diffuse_white_nits = (config.diffuse_white_nits > 0.f ? config.diffuse_white_nits
                                                                 : color::DefaultDiffuseWhiteNits(encoding)),
          .transfer_strength = config.transfer_strength,
          .color_strength = config.color_strength,
          .exposure = native ? nullptr : frame.exposure_texture,
          .exposure_factor = native ? 1.f : frame.exposure_scale / frame.pre_exposure,
      },
      .inputs = {
          .motion_scale_x = (native ? 1.f : frame.mv_scale_x) * config.motion_scale_x,
          .motion_scale_y = (native ? 1.f : frame.mv_scale_y) * config.motion_scale_y,
          .reset_hint = reset_hint,
          .depth_inverted = (config.depth_inverted.value_or(native ? frame.native_nr->depth_inverted : frame.snapshot.DepthInverted()) ? 1 : 0),
          .chained_history = config.chained_history,
      },
  };
  if (config.motion_vectors && frame.motion_vectors != nullptr) {
    game.inputs.motion = {.resource = frame.motion_vectors, .rect = frame.motion_region};
  }
  if (frame.depth != nullptr) {
    game.inputs.depth = {.resource = frame.depth, .rect = frame.depth_region};
  }
  if (native) {
    game.target.source = {frame.color, frame.color_region};
    game.target.source_state = frame.color == frame.output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    game.inputs.native_nr = true;  // remap only depth alongside the colour/motion grid
  }
  return game;
}

PipelineResult AfterDlssSource::Run(DlssFrameHost& host, const ngx_hooks::DlssFrame& frame, bool reset_hint,
                                    const AfterDlssConfig& config) {
  // Pessimistic; only a frame that applies NR clears the owed reset.
  const bool reset_was_owed = std::exchange(reset_owed_, true);
  ID3D12GraphicsCommandList* const list = host.NativeList();
  if (list == nullptr || frame.output == nullptr || (frame.native_nr && frame.color == nullptr)) return {.reason = nr::SkipReason::INVALID_INPUT};
  if (!host.StateKnown()) return {.reason = nr::SkipReason::LIST_STATE_UNKNOWN};
  // Only direct lists are supported; runtime safety on compute lists is unverified.
  if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return {.reason = nr::SkipReason::COMPUTE_QUEUE};
  const nr::Rect region = ResolveOutputRegion(frame);
  if (!nr::MeetsNrFloor({region.width, region.height})) return {.reason = nr::SkipReason::FRAME_TOO_SMALL};
  if (!pipeline_.SupportsUavTarget(frame.output->GetDesc().Format)) return {.reason = nr::SkipReason::UNSUPPORTED_FORMAT};
  // RecordUav checks every effective pass, including later passes with their own controls.
  const GameFrame game = ReadGameFrame(frame, frame.output, region, (reset_hint || reset_was_owed), config);
  const PipelineResult result = RecordOnGameList(host, timeline_, config.restore, [&] {
    return pipeline_.RecordUav(list, game.target, game.inputs, config.controls, config.layout, config.part, &host);
  });
  if (result.nr_applied) {
    reset_owed_ = false;
  }
  return result;
}

}  // namespace nexus::sources
