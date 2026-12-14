// At a minified silhouette choose the foreground from the four taps around
// the sample centre. Preserve nearest on ties, invalid values and aligned axes.
uint2 ForegroundTexel(Texture2D<float> z, uint2 origin, uint2 region, float2 uv, uint2 nearest, bool reversed) {
  float2 p = uv * float2(region) - 0.5f;
  int2 lo = int2(floor(p));
  float2 f = frac(p);
  float best = z.Load(int3(origin + nearest, 0));
  uint2 selected = nearest;
  [unroll] for (int i = 0; i < 4; ++i) {
    int2 corner = int2(i & 1, i >> 1);
    float2 weight = lerp(1.f - f, f, float2(corner));
    uint2 tap = uint2(clamp(lo + corner, 0, int2(region) - 1));
    if (weight.x * weight.y < 0.0625f || all(tap == nearest)) continue;
    float value = z.Load(int3(origin + tap, 0));
    if (isfinite(value) && (!isfinite(best) || (reversed ? value > best : value < best))) {
      selected = tap;
      best = value;
    }
  }
  return selected;
}
