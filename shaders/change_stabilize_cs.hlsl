#include "../src/color/shader_values.h"
#include "look_common.hlsli"
#include "vk_common.hlsli"

// NR's change field stabilised on its own. The network's own output flickers (its change moves by a grey level or two from frame to frame) and the game's
// vectors are not trustworthy everywhere, so C is averaged along the vectors in C's own encoding - as look_stabilize_cs.hlsl averages the look's history -
// except that this pass runs after the shape, on the one field the decode consumes. The history is the previous frame's stabilised C, and three gates decide
// how much of it this frame keeps:
// - l_M (w) gates each bilinear tap before mixing, so taps across an edge cannot average their way into a match. w itself is always this frame's.
// - the vector must explain the guide better, or fully support a clearly better change match at an equally good guide.
//   Short vectors and close calls keep the static texel, which is not resampled.
// An edit of C itself - NR's change moving the display value by a few codes of 255 - is taken at once too: that is what l_M alone misses, a soft shadow
// moving the luminance too little to clear its gate while the change still steps. A small perceptual clip margin lets flat regions average their own
// flicker without letting stale history cross a nearby surface.
cbuffer ChangeStabilizeConstants : register(b0) {
  uint image_width;
  uint image_height;
  float rate;            // alpha = 1 - exp(-dt/tau), look::StabilizeRate
  uint flags;            // CHANGE_STABILIZE_FLAG_*
  uint motion_x;         // the vectors' rect in t2
  uint motion_y;
  uint motion_width;
  uint motion_height;
  float motion_scale_x;  // the vectors' scale into the pixels of their rect (MV.Scale x MotionScale)
  float motion_scale_y;
};

static const uint FLAG_RESET = NEXUS_CHANGE_STABILIZE_FLAG_RESET;      // this frame starts the history afresh
static const uint FLAG_VECTORS = NEXUS_CHANGE_STABILIZE_FLAG_VECTORS;  // t2 holds them; without them Motion is change-gated static
static const uint FLAG_FLAT_DENOISE = NEXUS_CHANGE_STABILIZE_FLAG_FLAT_DENOISE;
static const float GUIDE_GATE_LOW = 0.25f;   // stops of l_M: below this the history is trusted fully
static const float GUIDE_GATE_HIGH = 1.0f;   // and above it, not at all (a real change is taken at once)
static const float MIN_MOTION_PIXELS = 0.25f;  // a shorter vector is the frame's own jitter: reprojecting along it would only soften the history
static const float MIN_VECTOR_SUPPORT = 0.15f;  // fraction of the bilinear footprint supported by the guide
static const float VECTOR_SUPPORT_PENALTY = 0.35f;  // guide-equivalent stops for missing footprint
static const float VECTOR_MARGIN = 0.025f;  // guide-equivalent stops; prefer unresampled history on close calls
static const float EDIT_SCORE_LIMIT = 0.04f;  // capped guide-equivalent edit penalty, secondary to l_M
// An edit, in OkLab lightness (which is what the display value tracks): about 2 of 255 codes is the low gate and 6 is the high gate;
// a flicker moves C by about one. The amounts are the change's luminance move (ln2/3 of its stops, OkLab's L being the cube root of the light) and its chroma
// move (Chroma is per lightness, so Rebuild's chroma*lightness), both against the pixel's own lightness - the same codes at any level, as a display is.
static const float EDIT_LOW = 0.0067f;  // ~2 of 255: isolated one-code noise remains filtered
static const float EDIT_HIGH = 0.020f;  // ~6 of 255: persistent small edits catch up sooner
static const float CLIP_MAX_LUMINANCE_STOPS = 0.125f;  // limits how much a stale edge can escape the local range
static const float CLIP_MAX_CHROMA = 0.05f;            // likewise for the two chroma channels
static const float FLAT_GUIDE_LOW = 0.035f;  // original luminance range, in stops
static const float FLAT_GUIDE_HIGH = 0.12f;
static const float FLAT_LIGHTNESS_FLOOR = 0.25f;  // keep the edit gate from overlooking detail in darks
static const float FLAT_BLEND = 0.25f;

Texture2D<float4> change_texture : register(t0);    // this frame's C (shape's output)
Texture2D<float4> previous_texture : register(t1);  // last frame's stabilised C
Texture2D<float4> motion_texture : register(t2);    // current -> previous
NEXUS_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> current_texture : register(u0);  // this frame's stabilised C, next frame's history

// current -> previous in work pixels. Avoid a UV round trip: integer vectors must land on exact texels.
// The host binds vectors already remapped for foveation. Keep invalid vectors invalid so they reject history.
float2 MotionAt(uint2 pixel, uint2 image) {
  const uint2 rect = uint2(motion_width, motion_height);
  const uint2 texel = uint2(motion_x, motion_y) + min(uint2((float2(pixel) + 0.5f) * (float2(rect) / float2(image))), rect - 1u);
  return motion_texture.Load(int3(texel, 0)).xy * (float2(motion_scale_x, motion_scale_y) * (float2(image) / float2(rect)));
}

float GuideConfidence(float error) {
  return 1.f - smoothstep(GUIDE_GATE_LOW, GUIDE_GATE_HIGH, error);
}

float PerceptualEdit(float3 history, float3 current, float lightness) {
  const float3 delta = current - history;
  return lightness * max((0.693147f / 3.f) * abs(delta.x), length(delta.yz));
}

float EditPenalty(float edit) {
  return EDIT_SCORE_LIMIT * smoothstep(EDIT_LOW, EDIT_HIGH, edit);
}

// Keep the original bilinear footprint. Normalise the change, but retain the pre-normalisation weight as confidence.
void GuidedHistory(float2 position, int2 size, float guide, out float3 change, out float support, out float guide_error) {
  const float2 clamped = clamp(position, float2(0.f, 0.f), float2(size - 1));
  const int2 first = int2(floor(clamped));
  const int2 last = min(first + 1, size - 1);
  const float2 fraction = clamped - float2(first);
  float4 sum = 0.f;
  support = 0.f;
  [unroll] for (int y = 0; y < 2; ++y) {
    [unroll] for (int x = 0; x < 2; ++x) {
      const float bilinear = (x == 0 ? 1.f - fraction.x : fraction.x) * (y == 0 ? 1.f - fraction.y : fraction.y);
      const int2 pixel = int2(x == 0 ? first.x : last.x, y == 0 ? first.y : last.y);
      const float4 tap = previous_texture.Load(int3(pixel, 0));
      const bool valid = all(isfinite(tap));
      const float error = valid ? abs(guide - tap.w) : GUIDE_GATE_HIGH;
      const float weight = bilinear * GuideConfidence(error);
      sum += weight * float4(valid ? tap.xyz : 0.f, error);
      support += weight;
    }
  }
  sum /= max(support, MIN_VECTOR_SUPPORT);
  change = sum.xyz;
  guide_error = sum.w;
}

// A shared 10x10 tile gives each 8x8 group a clamped one-texel halo for the 3x3 range.
groupshared float4 change_tile[100];

void Neighbourhood(uint centre, float4 current, bool measure_guide, out float3 low, out float3 high, out float guide_range) {
  float4 lo = current;
  float4 hi = current;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      if (x == 0 && y == 0) continue;
      const uint index = uint(int(centre) + y * 10 + x);
      const float4 neighbour = change_tile[index];
      lo.xyz = min(lo.xyz, neighbour.xyz);
      hi.xyz = max(hi.xyz, neighbour.xyz);
      if (measure_guide) {
        lo.w = min(lo.w, neighbour.w);
        hi.w = max(hi.w, neighbour.w);
      }
    }
  }
  low = lo.xyz;
  high = hi.xyz;
  guide_range = hi.w - lo.w;
}

float3 FilterFlatChange(uint centre, float3 current, float3 low, float3 high, float guide_range, float lightness) {
  const float guide_flatness = 1.f - smoothstep(FLAT_GUIDE_LOW, FLAT_GUIDE_HIGH, guide_range);
  const float change_range = PerceptualEdit(low, high, max(lightness, FLAT_LIGHTNESS_FLOOR));
  const float change_flatness = 1.f - smoothstep(EDIT_LOW, EDIT_HIGH, change_range);
  const float weight = FLAT_BLEND * guide_flatness * change_flatness;
  if (!(weight > 0.f)) return current;
  const float3 average = 0.25f * (change_tile[centre - 10u].xyz + change_tile[centre + 10u].xyz +
                                 change_tile[centre - 1u].xyz + change_tile[centre + 1u].xyz);
  return all(isfinite(average)) ? lerp(current, average, weight) : current;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint3 group_thread_id : SV_GroupThreadID, uint group_index : SV_GroupIndex) {
  const uint2 image = uint2(image_width, image_height);
  const bool reset = (flags & FLAG_RESET) != 0u || rate >= 1.f;
  const bool flat_denoise = (flags & FLAG_FLAT_DENOISE) != 0u;
  // Uniform for the entire dispatch, before the shared-memory barrier. Reset needs no history or halo.
  if (reset && !flat_denoise) {
    if (id.x < image.x && id.y < image.y) current_texture[id.xy] = change_texture.Load(int3(id.xy, 0));
    return;
  }
  [unroll] for (uint tile_iteration = 0u; tile_iteration < 2u; ++tile_iteration) {
    const uint tile_index = group_index + tile_iteration * 64u;
    if (tile_index >= 100u) continue;
    const uint2 tile_pixel = uint2(tile_index % 10u, tile_index / 10u);
    const int2 source_pixel = clamp(int2(group_id.xy * 8u + tile_pixel) - int2(1, 1), int2(0, 0), int2(image) - int2(1, 1));
    change_tile[tile_index] = change_texture.Load(int3(source_pixel, 0));
  }
  GroupMemoryBarrierWithGroupSync();
  if (id.x >= image.x || id.y >= image.y) return;
  const uint2 local = group_thread_id.xy;
  const uint centre = (local.y + 1u) * 10u + local.x + 1u;
  const float4 current = change_tile[centre];
  const float lightness = max(exp2(current.w * (1.f / 3.f)), LIGHTNESS_FLOOR);
  float3 low;
  float3 high;
  float guide_range;
  float4 result = current;
  // Filter only new data; keep history rejection based on the raw current change. Use the same spatial
  // filter on reset frames so a reset does not also toggle the spatial filter.
  if (flat_denoise) {
    Neighbourhood(centre, current, true, low, high, guide_range);
    result.xyz = FilterFlatChange(centre, current.xyz, low, high, guide_range, lightness);
  }
  if (!reset) {
    const float4 stationary = previous_texture.Load(int3(id.xy, 0));
    const bool static_valid = all(isfinite(stationary));
    const float static_guide_error = static_valid ? abs(current.w - stationary.w) : GUIDE_GATE_HIGH;
    float3 history = static_valid ? stationary.xyz : current.xyz;
    float confidence = GuideConfidence(static_guide_error);
    float edit = static_valid ? PerceptualEdit(history, current.xyz, lightness) : EDIT_HIGH;
    if ((flags & FLAG_VECTORS) != 0u) {
      const float2 work_motion = MotionAt(id.xy, image);
      const float2 position = float2(id.xy) + work_motion;
      const bool inside = all(isfinite(work_motion)) && all(position >= -0.5f) && all(position <= float2(image) - 0.5f);
      if (!inside) {
        confidence = 0.f;  // off screen: nothing to reproject from
      // Neither selection rule can prefer a vector when the stationary guide and edit already
      // match within their gates. Keep validity and screen checks even in this common case.
      } else if ((static_guide_error > VECTOR_MARGIN || edit > EDIT_LOW) &&
                 dot(work_motion, work_motion) >= MIN_MOTION_PIXELS * MIN_MOTION_PIXELS) {
        float3 reprojected;
        float support;
        float guide_error;
        GuidedHistory(position, int2(image), current.w, reprojected, support, guide_error);
        if (support >= MIN_VECTOR_SUPPORT) {
          const float vector_edit = PerceptualEdit(reprojected, current.xyz, lightness);
          const float vector_score = guide_error + VECTOR_SUPPORT_PENALTY * (1.f - saturate(support)) + EditPenalty(vector_edit);
          const float static_score = static_guide_error + EditPenalty(edit);
          // A moving soft edit can share the same guide on both sides of its edge. Do not retain the
          // stationary trail when a full footprint explains the change by more than the flicker gate.
          const bool change_match = support >= 0.999f && guide_error <= static_guide_error && vector_edit + EDIT_LOW < edit;
          if (vector_score + VECTOR_MARGIN < static_score || change_match) {
            history = reprojected;
            confidence = saturate(support);
            edit = vector_edit;
          }
        }
      }
    }
    // An edit of C itself: NR moving the display value by a few codes, which l_M does not see when it is a soft shadow rather than a brightness step.
    confidence *= 1.f - smoothstep(EDIT_LOW, EDIT_HIGH, edit);
    if (!(confidence > 0.f)) {
      current_texture[id.xy] = result;
      return;
    }
    // A hard min/max erases temporal averaging when a whole flat patch flickers together. Allow only a small
    // perceptual error beyond the local hull, with caps that keep history from crossing a nearby surface.
    const float luminance_clip = min(CLIP_MAX_LUMINANCE_STOPS, EDIT_LOW / max(lightness * (0.693147f / 3.f), 1e-5f));
    const float chroma_clip = min(CLIP_MAX_CHROMA, EDIT_LOW / max(lightness, LIGHTNESS_FLOOR));
    const float3 clip_margin = float3(luminance_clip, chroma_clip, chroma_clip);
    if (flat_denoise || any(abs(history - current.xyz) > clip_margin)) {
      // Current is inside the neighbourhood hull. History inside its margin is already safe.
      if (!flat_denoise) Neighbourhood(centre, current, false, low, high, guide_range);
      history = clamp(history, low - clip_margin, high + clip_margin);
    }
    const float blend = 1.f - (1.f - rate) * confidence;  // this frame's weight
    const float4 blended = float4(history + blend * (result.xyz - history), current.w);
    if (all(isfinite(blended))) result = blended;
  }
  current_texture[id.xy] = result;
}
