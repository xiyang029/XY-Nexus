#pragma once

namespace nexus::testing {
struct NrPipelineProbe {
  static auto DepthFrames(const sources::NrPipeline& pipeline) { return pipeline.depth_copies_.frames; }
  static nr::Mark DepthWriter(const sources::NrPipeline& pipeline, size_t slot) { return pipeline.depth_copies_.last_write[slot]; }
  static void DepthRead(sources::NrPipeline& pipeline, size_t slot, nr::Mark mark) { pipeline.depth_copies_.last_read[slot] = mark; }
  static ID3D12Resource* DepthTexture(const sources::NrPipeline& pipeline, size_t slot) { return pipeline.depth_copies_.textures[slot].Get(); }
};
}  // namespace nexus::testing
