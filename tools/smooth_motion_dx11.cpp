// Native DX11 fixture: Off/On/Off/On, with final output readback.
#include "smooth_motion/runtime.hpp"
#include "testing/smooth_motion_frames.hpp"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <MinHook.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>
#include <string>

using Microsoft::WRL::ComPtr;
using nexus::smooth_motion::Mode;
namespace {
std::atomic<bool> requested{false};
bool readback = false;
using NativePresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*,UINT,UINT);
NativePresent original_present = nullptr;
std::ofstream native_csv;
std::chrono::steady_clock::time_point native_start;
std::atomic<unsigned> output_frames{0}, unique_frames{0};
void CaptureOutput(IDXGISwapChain* chain, UINT flags) {
  ComPtr<ID3D11Device> dev;
  ComPtr<ID3D11Texture2D> back;
  if(FAILED(chain->GetDevice(IID_PPV_ARGS(&dev))) || FAILED(chain->GetBuffer(0,IID_PPV_ARGS(&back)))) return;
  D3D11_TEXTURE2D_DESC d{}; back->GetDesc(&d);
  d.Usage=D3D11_USAGE_STAGING; d.BindFlags=0; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ; d.MiscFlags=0;
  ComPtr<ID3D11Texture2D> copy;
  if(FAILED(dev->CreateTexture2D(&d,nullptr,&copy))) return;
  ComPtr<ID3D11DeviceContext> ctx; dev->GetImmediateContext(&ctx);
  ctx->CopyResource(copy.Get(),back.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  if(FAILED(ctx->Map(copy.Get(),0,D3D11_MAP_READ,0,&m))) return;
  uint64_t hash=1469598103934665603ull;
  for(unsigned y=0;y<d.Height;y+=4) for(unsigned x=0;x<d.Width;x+=4) {
    const auto p=static_cast<const unsigned char*>(m.pData)+y*m.RowPitch+x*4;
    for(unsigned c=0;c<3;++c) { hash^=p[c]; hash*=1099511628211ull; }
  }
  ctx->Unmap(copy.Get(),0);
  static uint64_t previous=0;
  if(hash!=previous) ++unique_frames; previous=hash;
  native_csv<<std::chrono::duration<double>(std::chrono::steady_clock::now()-native_start).count()<<','<<requested<<','<<flags<<','<<hash<<std::endl;
}
HRESULT STDMETHODCALLTYPE NativePresentHook(IDXGISwapChain* chain,UINT sync,UINT flags) {
  if(readback && !(flags & DXGI_PRESENT_TEST)) CaptureOutput(chain,flags);
  const auto result=original_present(chain,sync,flags);
  if(SUCCEEDED(result) && !(flags & DXGI_PRESENT_TEST)) ++output_frames;
  return result;
}
bool running = true;
LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_CLOSE) { running = false; return 0; }
  return DefWindowProcW(hwnd,msg,wp,lp);
}
constexpr char shader[] = R"(
cbuffer Frame : register(b0) { float time; float3 pad; };
struct V { float4 p : SV_Position; float2 uv : TEXCOORD; };
V vs(uint id : SV_VertexID) {
  V v; v.uv=float2((id<<1)&2,id&2); v.p=float4(v.uv*float2(2,-2)+float2(-1,1),0,1); return v;
}
float4 ps(V v) : SV_Target {
  float2 p=v.uv;
  float stripe=step(0.5,frac(p.x*20-time*1.7));
  float ball=1-smoothstep(.065,.07,length((p-float2(.5+.35*sin(time*1.2),.5+.25*cos(time)))*float2(1.5,1)));
  float grid=step(.96,frac(p.y*14));
  float3 col=lerp(float3(.035,.055,.09),float3(.15,.45,.7),stripe*.65);
  col=lerp(col,float3(1,.55,.12),ball); col+=grid*.1;
  return float4(col,1);
})";
}

int wmain(int argc, wchar_t** argv) {
  bool baseline=false, uncapped=false; unsigned work=0, cpu_us=0;
  for(int i=1;i<argc;++i) {
    std::wstring arg=argv[i];
    if(arg==L"--baseline") baseline=true;
    else if(arg==L"--uncapped") uncapped=true;
    else if(arg==L"--readback") readback=true;
    else if(arg.starts_with(L"--work=")) work=std::stoul(arg.substr(7));
    else if(arg.starts_with(L"--cpu=")) cpu_us=std::stoul(arg.substr(6));
    else return 2;
  }
  std::ofstream log("smooth-motion-dx11.log",std::ios::trunc);
  auto report = [&](const std::string& line) { std::printf("%s\n",line.c_str()); std::fflush(stdout); log<<line<<std::endl; };
  nexus::smooth_motion::Runtime runtime;
  HINSTANCE instance=GetModuleHandleW(nullptr);
  WNDCLASSW wc{}; wc.lpfnWndProc=Proc; wc.hInstance=instance; wc.lpszClassName=L"NexusSmoothMotionDX11"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
  RegisterClassW(&wc);
  HWND hwnd=CreateWindowW(wc.lpszClassName,L"Nexus DX11 Smooth Motion",WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,
                         80,80,1000,740,nullptr,nullptr,instance,nullptr);
  ShowWindow(hwnd,SW_SHOW);
  ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; ComPtr<IDXGISwapChain> swap;
  DXGI_SWAP_CHAIN_DESC desc{}; desc.BufferDesc.Width=960; desc.BufferDesc.Height=640;
  desc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count=1; desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount=2; desc.OutputWindow=hwnd; desc.Windowed=TRUE; desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
  HRESULT hr=D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&desc,&swap,&device,nullptr,&context);
  if (FAILED(hr)) { report("D3D11CreateDeviceAndSwapChain failed: "+std::to_string(static_cast<uint32_t>(hr))); return 3; }
  if(baseline && GetModuleHandleW(L"NvPresent64.dll")) { report("FAIL baseline: NvPresent was loaded"); return 18; }
  ComPtr<IDXGIDevice> dxgi_device; device.As(&dxgi_device); ComPtr<IDXGIAdapter> adapter; dxgi_device->GetAdapter(&adapter);
  DXGI_ADAPTER_DESC adapter_desc{}; adapter->GetDesc(&adapter_desc);
  report("adapter vendor="+std::to_string(adapter_desc.VendorId)+" device="+std::to_string(adapter_desc.DeviceId));
  if (!baseline && !GetModuleHandleW(L"NvPresent64.dll")) {
    report("SKIP: NvPresent64.dll is not loaded. Enable Smooth Motion for this executable in the NVIDIA app and restart.");
    return 77;
  }
  bool attached=baseline || runtime.Apply(swap.Get(),Mode::OFF);
  report(runtime.Status());
  if (!attached) { report("FAIL: no verified native DX11 wrapper; no interpolation claim"); return 4; }
  if(readback) {
    native_csv.open("smooth-motion-output.csv",std::ios::trunc); native_csv<<"seconds,on,flags,hash\n";
    native_start=std::chrono::steady_clock::now();
  }
  void* native_chain=nullptr; SIZE_T got=0;
  if (baseline) native_chain=swap.Get();
  else if (!ReadProcessMemory(GetCurrentProcess(),static_cast<unsigned char*>(runtime.Wrapper(swap.Get()))+0x1610,
                         &native_chain,sizeof(native_chain),&got) || !native_chain) return 11;
  auto present=(*reinterpret_cast<void***>(native_chain))[8];
  if(baseline && MH_Initialize()!=MH_OK) return 17;
  HMODULE owner=nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(present),&owner);
  if(owner!=GetModuleHandleW(L"dxgi.dll") ||
     MH_CreateHook(present,reinterpret_cast<void*>(&NativePresentHook),reinterpret_cast<void**>(&original_present))!=MH_OK ||
     MH_EnableHook(present)!=MH_OK) { report("Native output capture hook failed"); return 12; }
  ComPtr<ID3D11Texture2D> buffer; swap->GetBuffer(0,IID_PPV_ARGS(&buffer));
  ComPtr<ID3D11RenderTargetView> rtv; hr=device->CreateRenderTargetView(buffer.Get(),nullptr,&rtv);
  if(FAILED(hr)) return 5;
  ComPtr<ID3DBlob> vs_code,ps_code;
  hr=D3DCompile(shader,sizeof(shader),nullptr,nullptr,nullptr,"vs","vs_5_0",0,0,&vs_code,nullptr); if(FAILED(hr)) return 6;
  hr=D3DCompile(shader,sizeof(shader),nullptr,nullptr,nullptr,"ps","ps_5_0",0,0,&ps_code,nullptr); if(FAILED(hr)) return 7;
  ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps;
  device->CreateVertexShader(vs_code->GetBufferPointer(),vs_code->GetBufferSize(),nullptr,&vs);
  device->CreatePixelShader(ps_code->GetBufferPointer(),ps_code->GetBufferSize(),nullptr,&ps);
  D3D11_BUFFER_DESC cbdesc{}; cbdesc.ByteWidth=16; cbdesc.Usage=D3D11_USAGE_DEFAULT; cbdesc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
  ComPtr<ID3D11Buffer> cb; device->CreateBuffer(&cbdesc,nullptr,&cb);
  D3D11_VIEWPORT viewport{0,0,960,640,0,1};
  ComPtr<ID3D11ComputeShader> compute; ComPtr<ID3D11Buffer> output; ComPtr<ID3D11UnorderedAccessView> uav;
  if(work) {
    const char source[]=R"(RWStructuredBuffer<float> output:register(u0); cbuffer Settings:register(b0){uint iterations;}
      [numthreads(64,1,1)] void main(uint3 id:SV_DispatchThreadID){float x=float(id.x+1)*.00001;
      [loop] for(uint i=0;i<iterations;++i)x=sin(x)*.9999+.0001; output[id.x]=x;})";
    ComPtr<ID3DBlob> code;
    if(FAILED(D3DCompile(source,sizeof(source),nullptr,nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,nullptr))) return 13;
    if(FAILED(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&compute))) return 14;
    D3D11_BUFFER_DESC bd{}; bd.ByteWidth=65536*4; bd.Usage=D3D11_USAGE_DEFAULT; bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS; bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride=4;
    if(FAILED(device->CreateBuffer(&bd,nullptr,&output))) return 15;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{}; ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements=65536;
    if(FAILED(device->CreateUnorderedAccessView(output.Get(),&ud,&uav))) return 16;
  }
  std::ofstream csv("smooth-motion-dx11.csv",std::ios::trunc); csv<<"seconds,requested,outputs,unique,presents,status\n";
  using Clock=std::chrono::steady_clock; auto start=Clock::now(), next=start, last=start;
  uint64_t presents=0;
  unsigned stage=0; bool passed[4]{}; bool off_ok=true;
  report("READY: animated DX11 window; auto stages at 0/5/10/15 seconds");
  while(running) {
    MSG msg{}; while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    double seconds=std::chrono::duration<double>(Clock::now()-start).count();
    stage=static_cast<unsigned>(seconds/5); if(stage>=4) break;
    requested=!baseline && stage%2;
    if(!baseline && !runtime.Apply(swap.Get(),requested?Mode::ON:Mode::OFF)) { report(runtime.Status()); return 8; }
    auto cpu_start=Clock::now(); while(Clock::now()-cpu_start<std::chrono::microseconds(cpu_us)) YieldProcessor();
    if(work) {
      unsigned settings[4]={work,0,0,0}; context->UpdateSubresource(cb.Get(),0,nullptr,settings,0,0);
      auto constant=cb.Get(); auto view=uav.Get(); context->CSSetShader(compute.Get(),nullptr,0);
      context->CSSetConstantBuffers(0,1,&constant); context->CSSetUnorderedAccessViews(0,1,&view,nullptr); context->Dispatch(1024,1,1);
      view=nullptr; context->CSSetUnorderedAccessViews(0,1,&view,nullptr);
    }
    float frame[4]={static_cast<float>(seconds),0,0,0}; context->UpdateSubresource(cb.Get(),0,nullptr,frame,0,0);
    auto target=rtv.Get(); auto constant=cb.Get();
    context->OMSetRenderTargets(1,&target,nullptr); context->RSSetViewports(1,&viewport);
    context->VSSetShader(vs.Get(),nullptr,0); context->PSSetShader(ps.Get(),nullptr,0); context->PSSetConstantBuffers(0,1,&constant);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); context->Draw(3,0);
    hr=swap->Present(0,0); ++presents;
    if(FAILED(hr)) { report("Present failed: "+std::to_string(static_cast<uint32_t>(hr))); return 9; }
    auto now=Clock::now();
    if(now-last>=std::chrono::seconds(1)) {
      const auto outputs=output_frames.exchange(0), unique=unique_frames.exchange(0);
      report("t="+std::to_string(seconds)+" requested="+std::to_string(requested.load())+" outputs="+std::to_string(outputs)+" unique="+std::to_string(unique)+" presents="+std::to_string(presents));
      report("stage="+std::to_string(stage)+" app_fps="+std::to_string(presents/std::chrono::duration<double>(now-last).count())+" baseline="+std::to_string(baseline));
      csv<<seconds<<','<<requested.load()<<','<<outputs<<','<<unique<<','<<presents<<','<<runtime.Status()<<std::endl;
      SetWindowTextA(hwnd,("Nexus DX11 | "+runtime.Status()+" | outputs/s "+std::to_string(outputs)).c_str());
      if(seconds-stage*5>1.5) {
        const bool valid = nexus::testing::SmoothMotionSample(seconds,stage,presents,outputs,requested) &&
                           (!readback || unique>=outputs*0.9);
        if (!requested && !valid) off_ok=false;
        if (valid) passed[stage]=true;
      }
      presents=0; last=now;
    }
    if(!uncapped) { next+=std::chrono::microseconds(33333); std::this_thread::sleep_until(next); }
    if(Clock::now()-next>std::chrono::milliseconds(100)) next=Clock::now();
  }
  if(!baseline) runtime.Apply(swap.Get(),Mode::OFF);
  const bool ok=off_ok && passed[0] && passed[1] && passed[2] && passed[3];
  if (baseline) report("RESULT baseline="+std::to_string(ok));
  else report("RESULT off="+std::to_string(off_ok && passed[0])+" on="+std::to_string(passed[1])+
              " off_again="+std::to_string(off_ok && passed[2])+" reenable="+std::to_string(passed[3]));
  ExitProcess(ok?0:10);
}
