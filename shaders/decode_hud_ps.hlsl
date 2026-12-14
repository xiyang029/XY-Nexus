#include "hud_common.hlsli"
#include "decode_common.hlsli"

Texture2D<float4> final_frame : register(t5);
Texture2D<float4> hud_opacity : register(t6);
cbuffer HudDecodeConstants : register(b1) {
  uint hud_flags;  // bits 0-1 select opacity, bit 2 selects RGB10
};

struct Outputs {
  float4 nr : SV_Target0;
  float4 final : SV_Target1;
};

Outputs main(float4 position : SV_Position) {
  const uint2 pixel = uint2(position.xy);
  const int3 texel = int3(pixel, 0);
  Outputs output;
  output.nr = DecodePixel(pixel);
  // Match the separate composition draw reading N after RTV conversion.
  const bool rgb10 = (hud_flags & 4u) != 0u;
  const float3 stored = rgb10 ? round(saturate(output.nr.rgb) * 1023.f) / 1023.f : f16tof32(f32tof16(output.nr.rgb));
  const float4 original = source_texture.Load(texel);
  const float4 final_value = final_frame.Load(texel);
  const float4 opacity_value = hud_opacity.Load(texel);
  const float alpha = (hud_flags & 3u) == 3u ? opacity_value.a : opacity_value.r;
  output.final = final_value;
  output.final.rgb = HudComposite(final_value.rgb, stored, original.rgb, alpha);
  if (rgb10) output.final = saturate(output.final);
  return output;
}
