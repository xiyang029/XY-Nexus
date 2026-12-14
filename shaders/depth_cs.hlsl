#include "foveation.hlsli"
#include "foreground.hlsli"
cbuffer DepthConstants : register(b0) {
  uint2 origin;
  uint2 region;
  uint2 size;
  uint2 grid;
  float2 gmax;
  uint flip_y;
  uint reversed;
};
Texture2D<float> source_depth : register(t0);
RWTexture2D<float> target_depth : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  uint2 pos = id.xy;
  float2 uv = 0.f;
  if (FovAny(grid)) {
    uv = FovUnwarp((float2(pos) + 0.5f) / float2(size), grid, gmax);
    pos = min(uint2(saturate(uv) * float2(region)), region - 1u);
  }
  if (flip_y) pos.y = region.y - 1u - pos.y;
  if (FovAny(grid) && any(size < region)) {
    if (flip_y) uv.y = 1.f - uv.y;
    pos = ForegroundTexel(source_depth, origin, region, uv, pos, reversed != 0u);
  }
  target_depth[id.xy] = source_depth.Load(int3(origin + pos, 0));
}
