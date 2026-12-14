#include "addon/hud_present_d3d12.hpp"

#include <utility>

namespace nexus::addon {
namespace {

// Direct3D 12 tags carry no description that Nexus trusts: the resource itself is asked (design §2).
void Describe(TaggedImage& image) {
  if (image.native == 0u) return;
  auto* const resource = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(image.native));
  const D3D12_RESOURCE_DESC description = resource->GetDesc();
  image.described = true;
  image.width = static_cast<uint32_t>(description.Width);
  image.height = description.Height;
  image.format = static_cast<uint32_t>(description.Format);
  image.layers = description.DepthOrArraySize;
  image.samples = description.SampleDesc.Count;
  image.denies_shader_reads = ((description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0);
}

}  // namespace

HudBegun BeginHudD3D12(const HudPresentD3D12& present, ID3D12GraphicsCommandList* list, ID3D12Resource* back_buffer, uint64_t present_number,
                       std::chrono::steady_clock::time_point now, TakeResult taken) {
  HudBegun begun;
  if (present.input == nullptr || present.composer == nullptr || back_buffer == nullptr) {
    if (present.settle) present.settle->Admit(HudReason::NOT_TAGGED);
    return begun;
  }
  if (taken.frame) {
    Describe(taken.frame->hudless);
    Describe(taken.frame->opacity);
  }
  const D3D12_RESOURCE_DESC target = back_buffer->GetDesc();
  const HudFrameFacts facts = {.width = static_cast<uint32_t>(target.Width), .height = target.Height, .format = static_cast<uint32_t>(target.Format),
                               .api = TagApi::D3D12, .early = present.early, .effects_on = present.effects_on,
                               .technique_expected = present.technique_expected, .inputs_only = present.inputs_only};
  begun.reason = DecideHudFrame(present.use_wanted, present.input->FrameGenerationReads(now), taken, facts);
  NoteHudFormats(begun.reason, taken, facts);
  if (present.settle && !present.settle->Admit(begun.reason) && begun.reason == HudReason::USABLE)
    begun.reason = HudReason::SETTLING;
  if (begun.reason != HudReason::USABLE) return begun;
  const HudFrame& frame = *taken.frame;
  const color::HudComposerD3D12::Inputs inputs = {
      .back_buffer = back_buffer,
      .back_buffer_state = present.back_buffer_state,
      .hudless = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(frame.hudless.native)),
      .hudless_state = static_cast<D3D12_RESOURCE_STATES>(frame.hudless.state),
      .opacity = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(frame.opacity.native)),
      .opacity_state = static_cast<D3D12_RESOURCE_STATES>(frame.opacity.state),
      .opacity_from_ui_colour = frame.opacity_is_ui_colour,
      .owned_hudless = frame.hudless.original != 0u,
      .capture = {frame.hudless.stamp, frame.opacity.stamp},
  };
  begun.n = present.composer->Begin(list, inputs, present_number, std::move(taken.hold));
  if (begun.n == nullptr) {
    begun.reason = HudReason::NO_FREE_IMAGE;
    return begun;
  }
  begun.inputs = {.hudless = frame.hudless.original ? frame.hudless.original : frame.hudless.native,
                  .opacity = frame.opacity.original ? frame.opacity.original : frame.opacity.native,
                  .hudless_copy = frame.hudless.streamline_copy, .opacity_copy = frame.opacity.streamline_copy};
  begun.source = inputs.hudless;
  begun.source_state = inputs.hudless_state;
  return begun;
}

}  // namespace nexus::addon
