// Foveated NR working grid (separable warp).
//
// The NR model is same-resolution, so a spatially varying working resolution is
// expressed as a warp: the frame is resampled into a smaller working image whose
// density, per axis, is 1 (relative to the uniform working scale) inside the
// centre zone, falls along a smoothstep ramp, and settles at Edge.  The axes are
// independent (corners get Edge x Edge).  The model runs once on the warped
// image with warped guides, and every stage that maps between the working grid
// and the full grid goes through FovWarp / FovUnwarp.
//
// Coordinates are normalized: n in [0, 1] across the full image, v in [0, 1]
// across the working image.  Both extend monotonically past [0, 1] so off-screen
// reprojection stays well defined.
//
// Per-axis packed dword (src/nr/foveation.hpp mirrors it; 0 = identity axis):
//   bits  0..11  a: centre half-extent / screen half-extent, code / 4095
//   bits 12..23  b: fall-off length / screen half-extent, code / 2048
//   bits 24..30  e: edge density, code / 128
//   bit  31      enabled
// gmax is passed beside the dword: MakePlan sets it to the axis' realized
// work/uniform ratio, which is what keeps the plateau an exact 1:1 copy, so no
// shader evaluates G(1) per pixel.
//
// Cost: identity axes return immediately; the plateau and edge segments are
// closed form; only the fall-off band runs the 4-step Newton inverse, and the
// encode footprint skips even that on the plateau, where the warp is affine.

#ifndef NEXUS_FOVEATION_HLSLI
#define NEXUS_FOVEATION_HLSLI

struct FovAxis {
  float a;     // plateau half-width
  float b;     // ramp length
  float e;     // edge density
  float k;     // 1 - e
  float gmax;  // the normalizer: the axis' realized work / uniform ratio
};

bool FovAxisOn(uint packed) {
  return (packed & 0x80000000u) != 0u;
}

bool FovAny(uint2 packed) {
  return ((packed.x | packed.y) & 0x80000000u) != 0u;
}

FovAxis FovDecode(uint packed, float gmax) {
  FovAxis p;
  p.a = float(packed & 0xFFFu) * (1.0 / 4095.0);
  p.b = float((packed >> 12) & 0xFFFu) * (1.0 / 2048.0);
  p.e = float((packed >> 24) & 0x7Fu) * (1.0 / 128.0);
  p.k = 1.0 - p.e;
  p.gmax = gmax;
  return p;
}

// G(tau): integral of the density over [0, tau], tau = |2n - 1|.  The ramp may
// run past tau = 1 (truncated by the screen edge); G stays monotone.
float FovG(float tau, FovAxis p) {
  [branch] if (tau <= p.a) return tau;
  const float ramp_end = p.a + p.b;
  const float ramp_area = p.b * (1.0 - 0.5 * p.k);
  [branch] if (tau >= ramp_end) return p.a + ramp_area + p.e * (tau - ramp_end);
  const float q = (tau - p.a) / p.b;
  const float q2 = q * q;
  return p.a + p.b * (q - p.k * (q2 * q - 0.5 * q2 * q2));
}

// Inverse of FovG.  The ramp segment h(q) = q - k(q^3 - q^4/2) has
// h'(q) = 1 - k * smoothstep(q) >= Edge >= 0.25, so Newton from q = r reaches
// fp32 precision in four steps (measured: <0.003 px at 7680 px, Edge 0.25).
float FovGInv(float g, FovAxis p) {
  [branch] if (g <= p.a) return g;
  const float ramp_area = p.b * (1.0 - 0.5 * p.k);
  [branch] if (g >= p.a + ramp_area) return p.a + p.b + (g - p.a - ramp_area) / p.e;
  const float r = (g - p.a) / p.b;
  float q = r;
  [unroll]
  for (int i = 0; i < 4; ++i) {
    const float q2 = q * q;
    const float h = q - p.k * (q2 * q - 0.5 * q2 * q2) - r;
    const float dh = 1.0 - p.k * (3.0 * q2 - 2.0 * q2 * q);
    q = saturate(q - h / dh);
  }
  return p.a + p.b * q;
}

// One axis, decoded: full normalized -> working normalized.
float FovWarpAxis1(float n, FovAxis p) {
  const float t = 2.0 * n - 1.0;
  return 0.5 + 0.5 * sign(t) * FovG(abs(t), p) / p.gmax;
}

// One axis, decoded: working normalized -> full normalized.  Callers that hold the decoded axis (the footprint,
// which needs it four times) decode once.
float FovUnwarpAxis1(float v, FovAxis p) {
  const float s = 2.0 * v - 1.0;
  return 0.5 + 0.5 * sign(s) * FovGInv(abs(s) * p.gmax, p);
}

// Whether working position `v` is inside the axis' full-density plateau, where the warp is affine.  FovGInv's
// own first test, without running the inverse: on the plateau FovGInv is the identity, so the warp is
// x = 0.5 + (v - 0.5) * gmax.
bool FovPlateau1(float v, FovAxis p) {
  return abs(2.0 * v - 1.0) * p.gmax <= p.a;
}

// Both axes at once.  A grid with no warped axis is the common case and returns its input untouched, so the decode
// and the integral stay out of shaders that never foveate; a single identity axis beside a warped one pays the select.
float2 FovWarp(float2 n, uint2 packed, float2 gmax) {
  if (!FovAny(packed)) return n;
  return float2((FovAxisOn(packed.x) ? FovWarpAxis1(n.x, FovDecode(packed.x, gmax.x)) : n.x),
                (FovAxisOn(packed.y) ? FovWarpAxis1(n.y, FovDecode(packed.y, gmax.y)) : n.y));
}

float2 FovUnwarp(float2 v, uint2 packed, float2 gmax) {
  if (!FovAny(packed)) return v;
  return float2((FovAxisOn(packed.x) ? FovUnwarpAxis1(v.x, FovDecode(packed.x, gmax.x)) : v.x),
                (FovAxisOn(packed.y) ? FovUnwarpAxis1(v.y, FovDecode(packed.y, gmax.y)) : v.y));
}

// Source interval for one working texel. Native axes and a Full plateau use integer edges,
// rather than normalizing and then discarding small overlaps to hide rounding error.
float2 FovWorkInterval(uint pixel, uint work, uint full, uint packed, float gmax, float plateau_scale, float plateau_offset) {
  const float2 edges = float2(pixel, pixel + 1u);
  if (work == full) return edges;
  [branch] if (FovAxisOn(packed)) {
    const FovAxis p = FovDecode(packed, gmax);
    const float2 v = edges / float(work);
    if (FovPlateau1(v.x, p) && FovPlateau1(v.y, p)) {
      return (edges + plateau_offset) * plateau_scale;
    }
    return clamp(float2(FovUnwarpAxis1(v.x, p), FovUnwarpAxis1(v.y, p)) * float(full), 0.f, float(full));
  }
  // Calculate both shared boundaries in the same way: high(i) == low(i+1).
  return edges * plateau_scale;
}

// Full-grid rectangle [lo, hi) covered by working texel `pixel`.
void FovWorkFootprint(uint2 pixel, uint2 work, uint2 full, uint2 packed, float2 gmax, float2 plateau_scale, float2 plateau_offset,
                      out float2 lo, out float2 hi) {
  const float2 x = FovWorkInterval(pixel.x, work.x, full.x, packed.x, gmax.x, plateau_scale.x, plateau_offset.x);
  const float2 y = FovWorkInterval(pixel.y, work.y, full.y, packed.y, gmax.y, plateau_scale.y, plateau_offset.y);
  lo = float2(x.x, y.x);
  hi = float2(x.y, y.y);
}

// Continuous work position for one output pixel. Matching axes are exactly integer-aligned.
float FovFullToWorkPos1(uint pixel, uint src, uint dst, uint packed, float gmax) {
  if (src == dst) return float(pixel);
  [branch] if (FovAxisOn(packed)) {
    const float n = (float(pixel) + 0.5) / float(src);
    const FovAxis p = FovDecode(packed, gmax);
    const float t = 2.0 * n - 1.0;
    [branch] if (abs(t) <= p.a) {
      // gmax = dst / uniform, where uniform is an integer extent. Recover that extent before
      // mapping the affine plateau to avoid subpixel leakage from normalized-coordinate rounding.
      // MakePlan preserves parity, so a Full plateau is an exact integer translation.
      const float uniform_extent = round(float(dst) / p.gmax);
      if (uniform_extent == float(src)) return float(pixel) + 0.5 * (float(dst) - float(src));
      return (float(pixel) + 0.5) * (uniform_extent / float(src)) + 0.5 * (float(dst) - uniform_extent) - 0.5;
    }
    return FovWarpAxis1(n, p) * float(dst) - 0.5;
  }
  return (float(pixel) + 0.5) * (float(dst) / float(src)) - 0.5;
}

// Both reconstruction filters share the same map. Only the coordinates are needed, not the density.
float2 FovFullToWorkPos(uint2 pixel, uint2 src, uint2 dst, uint2 packed, float2 gmax) {
  return float2(FovFullToWorkPos1(pixel.x, src.x, dst.x, packed.x, gmax.x),
                FovFullToWorkPos1(pixel.y, src.y, dst.y, packed.y, gmax.y));
}

#endif  // NEXUS_FOVEATION_HLSLI
