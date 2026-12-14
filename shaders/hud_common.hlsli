// Apply the visible fraction of the scene change in stored colour space.
float3 HudComposite(float3 finalRgb, float3 processed, float3 scene, float alpha) {
  return finalRgb + (1.f - alpha) * (processed - scene);
}
