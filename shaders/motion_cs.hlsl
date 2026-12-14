#include "change_common.hlsli"
#include "foveation.hlsli"
#include "vk_common.hlsli"

cbuffer MotionConstants : register(b0) {
  uint region_x;       // the game's motion vectors: this region of t1
  uint region_y;
  uint region_width;
  uint region_height;
  uint image_width;    // the destination image, at the destination's origin
  uint image_height;
  uint canvas_width;   // the destination, including any mirrored padding
  uint canvas_height;
  float scale_x;       // MV.Scale × MotionScale × image / region: vectors land in destination pixels
  float scale_y;
  uint flip_y;         // 1.1.6: 1 when the source is upside down against the destination (DLSS's vectors at Present in some engines, Unity's for one)
  float offset_x;      // jitter compensation in destination pixels, after MV scale and before flipping
  float offset_y;
  uint reserved3;
  uint reserved4;
  uint reserved5;
  uint foveation_x;    // foveated grid: the packed per-axis warp (0 = identity) and its realized density
  uint foveation_y;
  float foveation_gmax_x;
  float foveation_gmax_y;
};

Texture2D<float4> motion_source : register(t1);
NEXUS_IMAGE_FORMAT("rg16f") RWTexture2D<float2> motion_target : register(u1);

// 1.0.1 (the Launchpad investigation): the longest vector NR is given, in canvases per axis. A vector more than twice the canvas long points off
// the frame however long it is, so clamping it there keeps its direction (history off-screen) while NR, the stabiliser and the look never see
// thousands of canvases (65504 px, RG16F's largest finite value, from an optical flow on a cut). Every source copied here gets it: the game's DLSS
// vectors (the Present copy, the pre-SR canvas) and Launchpad's NEXUS_MV.
static const float MOTION_LIMIT_CANVASES = 2.f;

// The game's motion vectors copied into a Nexus texture in destination pixels, resampled to the
// work image, with padded texels mirrored and their reflected components negated. Nexus binds the
// result with its full size as the subrect and a scale of (1, 1). A non-finite vector (Inf, NaN)
// becomes no motion; a finite one is clamped to MOTION_LIMIT_CANVASES.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= canvas_width || id.y >= canvas_height) return;
  const uint2 image = uint2(image_width, image_height);
  const bool padded = any(id.xy >= image);
  const uint2 pixel = padded ? uint2(Mirror(id.x, image.x), Mirror(id.y, image.y)) : id.xy;
  const uint2 region = uint2(region_width, region_height);
  const uint2 packed = uint2(foveation_x, foveation_y);
  const float2 gmax = float2(foveation_gmax_x, foveation_gmax_y);
  // Foveated grid: this destination texel's centre, unwarped, is the full-frame position its vector is
  // about. Under the warp the vector's length is carried through the warp, not scaled by it (foveation.hlsli).
  const float2 v_now = (float2(pixel) + 0.5f) / float2(image);
  const float2 n = FovUnwarp(v_now, packed, gmax);
  uint2 read = min(uint2(n * float2(region)), region - 1u);
  if (flip_y != 0u) {
    read.y = region.y - 1u - read.y;  // the source's rows run the other way
  }
  float2 motion = motion_source.Load(int3(uint2(region_x, region_y) + read, 0)).xy * float2(scale_x, scale_y);
  const float2 offset = float2(offset_x, offset_y);
  if (any(offset != 0.f)) {
    motion += offset;
  }
  if (flip_y != 0u) {
    motion.y = -motion.y;  // and so does its vertical motion
  }
  if (FovAny(packed)) {
    // The vector points at the previous position: warp that endpoint, so a vector crossing the fall-off keeps its
    // exact warped length instead of the length the uniform grid would give it.
    const float2 v_prev = FovWarp(n + motion / float2(image), packed, gmax);
    motion = (v_prev - v_now) * float2(image);
  }
  if (padded) {
    const bool2 reflected = (id.xy % (2u * image)) >= image;
    motion = select(reflected, -motion, motion);
  }
  // Non-finite first: clamp's result for a NaN is the hardware's choice.
  motion = (all(isfinite(motion)) ? motion : float2(0.f, 0.f));
  const float2 limit = MOTION_LIMIT_CANVASES * float2(canvas_width, canvas_height);
  motion_target[id.xy] = clamp(motion, -limit, limit);
}
