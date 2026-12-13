[[vk::binding(0, 0)]] RWStructuredBuffer<float> output;
struct Settings { uint iterations; };
[[vk::push_constant]] ConstantBuffer<Settings> settings;
[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID) {
  float x=float(id.x+1)*0.00001;
  [loop] for(uint i=0;i<settings.iterations;++i) x=sin(x)*0.9999+0.0001;
  output[id.x]=x;
}
