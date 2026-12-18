// Native DX12 fixture: count final DXGI presents rather than app presents.
#include "smooth_motion/runtime.hpp"
#include "testing/smooth_motion_frames.hpp"
#include <d3d12.h>
#include "smooth_motion_dx12_load.hpp"
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <MinHook.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>
#include <stdexcept>
#include <string>
using Microsoft::WRL::ComPtr;
using nexus::smooth_motion::Mode;
using nexus::smooth_motion::Api;
namespace {
std::atomic<unsigned> outputs{0};
std::atomic<unsigned> unique_outputs{0};
bool readback=false;
ComPtr<ID3D12CommandQueue> capture_queue;
ComPtr<ID3D12Device> capture_device;
ComPtr<ID3D12CommandAllocator> capture_allocator;
ComPtr<ID3D12GraphicsCommandList> capture_list;
ComPtr<ID3D12Resource> capture_buffer;
ComPtr<ID3D12Fence> capture_fence;
HANDLE capture_event=nullptr;
UINT64 capture_value=0;
D3D12_PLACED_SUBRESOURCE_FOOTPRINT capture_layout{};
uint64_t previous_hash=0;
using Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*,UINT,UINT);
Present original = nullptr;
void CaptureOutput(IDXGISwapChain* chain) {
  ComPtr<IDXGISwapChain3> extended;
  ComPtr<ID3D12Resource> back;
  if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&extended))) ||
      FAILED(chain->GetBuffer(extended->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&back)))) throw std::runtime_error("readback buffer");
  auto check=[](HRESULT hr) { if(FAILED(hr)) throw std::runtime_error("readback HRESULT"); };
  if (!capture_buffer) {
    check(capture_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&capture_allocator)));
    check(capture_device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,capture_allocator.Get(),nullptr,IID_PPV_ARGS(&capture_list)));
    check(capture_list->Close());
    auto desc=back->GetDesc(); UINT64 bytes=0;
    capture_device->GetCopyableFootprints(&desc,0,1,0,&capture_layout,nullptr,nullptr,&bytes);
    D3D12_HEAP_PROPERTIES hp{}; hp.Type=D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{}; rd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width=bytes;
    rd.Height=1; rd.DepthOrArraySize=1; rd.MipLevels=1; rd.SampleDesc.Count=1; rd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    check(capture_device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&rd,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&capture_buffer)));
    check(capture_device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&capture_fence)));
    capture_event=CreateEventW(nullptr,FALSE,FALSE,nullptr); if(!capture_event) throw std::runtime_error("readback event");
  }
  check(capture_allocator->Reset()); check(capture_list->Reset(capture_allocator.Get(),nullptr));
  D3D12_RESOURCE_BARRIER barrier{}; barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource=back.Get(); barrier.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore=D3D12_RESOURCE_STATE_PRESENT; barrier.Transition.StateAfter=D3D12_RESOURCE_STATE_COPY_SOURCE;
  capture_list->ResourceBarrier(1,&barrier);
  D3D12_TEXTURE_COPY_LOCATION from{},to{};
  from.pResource=back.Get(); from.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  to.pResource=capture_buffer.Get(); to.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint=capture_layout;
  capture_list->CopyTextureRegion(&to,0,0,0,&from,nullptr);
  std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter); capture_list->ResourceBarrier(1,&barrier);
  check(capture_list->Close()); ID3D12CommandList* lists[]={capture_list.Get()}; capture_queue->ExecuteCommandLists(1,lists);
  check(capture_queue->Signal(capture_fence.Get(),++capture_value));
  check(capture_fence->SetEventOnCompletion(capture_value,capture_event));
  if(WaitForSingleObject(capture_event,10000)!=WAIT_OBJECT_0) throw std::runtime_error("readback fence timeout");
  void* data=nullptr; check(capture_buffer->Map(0,nullptr,&data));
  uint64_t hash=1469598103934665603ull;
  for(unsigned y=0;y<capture_layout.Footprint.Height;y+=4) for(unsigned x=0;x<capture_layout.Footprint.Width;x+=4) {
    const auto* pixel=static_cast<const unsigned char*>(data)+capture_layout.Offset+y*capture_layout.Footprint.RowPitch+x*4;
    for(unsigned c=0;c<3;++c) { hash^=pixel[c]; hash*=1099511628211ull; }
  }
  D3D12_RANGE written{0,0}; capture_buffer->Unmap(0,&written);
  if(hash!=previous_hash) ++unique_outputs; previous_hash=hash;
}
HRESULT STDMETHODCALLTYPE CountPresent(IDXGISwapChain* chain, UINT sync, UINT flags) {
  if(readback && !(flags & DXGI_PRESENT_TEST)) CaptureOutput(chain);
  const auto hr = original(chain,sync,flags);
  if (SUCCEEDED(hr) && !(flags & DXGI_PRESENT_TEST)) ++outputs;
  return hr;
}
bool running = true;
LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_CLOSE) { running=false; return 0; }
  return DefWindowProcW(hwnd,msg,wp,lp);
}
void Hr(HRESULT hr) { if (FAILED(hr)) throw std::runtime_error("HRESULT " + std::to_string(static_cast<unsigned>(hr))); }
}
int wmain(int argc, wchar_t** argv) {
  bool baseline = false, uncapped = false, large = false, vsync = false;
  unsigned work=0, cpu_us=0, pipeline=1;
  for (int i = 1; i < argc; ++i) {
    if (std::wstring(argv[i]) == L"--baseline") baseline = true;
    else if (std::wstring(argv[i]) == L"--uncapped") uncapped = true;
    else if (std::wstring(argv[i]) == L"--1440p") large = true;
    else if (std::wstring(argv[i]) == L"--vsync") vsync = true;
    else if (std::wstring(argv[i]) == L"--readback") readback = true;
    else if (std::wstring(argv[i]).starts_with(L"--work=")) work=std::stoul(argv[i]+7);
    else if (std::wstring(argv[i]).starts_with(L"--cpu=")) cpu_us=std::stoul(argv[i]+6);
    else if (std::wstring(argv[i]).starts_with(L"--pipeline=")) pipeline=std::stoul(argv[i]+11);
    else return 2;
  }
  std::ofstream log("smooth-motion-dx12.log");
  auto report = [&](const std::string& s) { std::puts(s.c_str()); std::fflush(stdout); log<<s<<std::endl; };
  try {
    if (pipeline<1 || pipeline>8) throw std::runtime_error("pipeline must be 1 through 8");
    nexus::smooth_motion::Runtime runtime;
    auto instance=GetModuleHandleW(nullptr);
    WNDCLASSW wc{}; wc.lpfnWndProc=Proc; wc.hInstance=instance; wc.lpszClassName=L"NexusSmoothMotionDX12";
    RegisterClassW(&wc);
    HWND hwnd=CreateWindowW(wc.lpszClassName,L"Nexus DX12 Smooth Motion: Off/On/Off/On",WS_OVERLAPPEDWINDOW,
                            80,80,1000,740,nullptr,nullptr,instance,nullptr);
    if (!hwnd) return 3;
    ShowWindow(hwnd,SW_SHOW);
    ComPtr<IDXGIFactory4> factory; Hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i=0; factory->EnumAdapters1(i,&adapter)!=DXGI_ERROR_NOT_FOUND; ++i) {
      DXGI_ADAPTER_DESC1 d{}; adapter->GetDesc1(&d); if(d.VendorId==0x10de) break; adapter.Reset();
    }
    if (!adapter) throw std::runtime_error("NVIDIA adapter missing");
    ComPtr<ID3D12Device> device; Hr(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue; Hr(device->CreateCommandQueue(&qd,IID_PPV_ARGS(&queue)));
    if(readback) { capture_device=device; capture_queue=queue; }
    DXGI_SWAP_CHAIN_DESC1 sd{}; sd.Width=960; sd.Height=640; sd.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    if (large) { sd.Width=2560; sd.Height=1440; }
    sd.SampleDesc.Count=1; sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount=2; sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> first; Hr(factory->CreateSwapChainForHwnd(queue.Get(),hwnd,&sd,nullptr,nullptr,&first));
    ComPtr<IDXGISwapChain3> swap; Hr(first.As(&swap));
    if(baseline && GetModuleHandleW(L"NvPresent64.dll")) throw std::runtime_error("baseline loaded NvPresent");
    if (!baseline && !GetModuleHandleW(L"NvPresent64.dll")) {
      report("SKIP: NvPresent64.dll is not loaded. Enable Smooth Motion for this executable in the NVIDIA app and restart.");
      return 77;
    }
    if (!baseline && !runtime.Apply(swap.Get(),Mode::OFF,Api::DX12)) { report(runtime.Status()); return 4; }
    report(baseline ? "Baseline: NvPresent absent" : runtime.Status());
    void* native=nullptr; SIZE_T read=0;
    if (baseline) native = swap.Get();
    else if (!ReadProcessMemory(GetCurrentProcess(),static_cast<unsigned char*>(runtime.Wrapper(swap.Get()))+0x1588,&native,sizeof(native),&read) || read!=sizeof(native) || !native) return 5;
    auto target=(*static_cast<void***>(native))[8]; HMODULE owner=nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(target),&owner);
    wchar_t owner_path[32768]{}; GetModuleFileNameW(owner,owner_path,32768);
    report("Present owner="+std::filesystem::path(owner_path).string()+" RVA="+std::to_string(reinterpret_cast<uintptr_t>(target)-reinterpret_cast<uintptr_t>(owner)));
    if (owner!=GetModuleHandleW(L"dxgi.dll")) return 6;
    if (baseline && MH_Initialize() != MH_OK) return 6;
    const auto created=MH_CreateHook(target,reinterpret_cast<void*>(&CountPresent),reinterpret_cast<void**>(&original));
    const auto enabled=created==MH_OK?MH_EnableHook(target):created;
    if (enabled!=MH_OK) { report("Present hook error="+std::to_string(enabled)); return 6; }
    D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors=2;
    ComPtr<ID3D12DescriptorHeap> heap; Hr(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap)));
    auto step=device->GetDescriptorHandleIncrementSize(hd.Type);
    ComPtr<ID3D12Resource> buffers[2];
    for (UINT i=0;i<2;++i) { Hr(swap->GetBuffer(i,IID_PPV_ARGS(&buffers[i]))); auto h=heap->GetCPUDescriptorHandleForHeapStart(); h.ptr+=i*step; device->CreateRenderTargetView(buffers[i].Get(),nullptr,h); }
    ComPtr<ID3D12CommandAllocator> allocators[8];
    for (unsigned i=0;i<pipeline;++i) Hr(device->CreateCommandAllocator(qd.Type,IID_PPV_ARGS(&allocators[i])));
    ComPtr<ID3D12GraphicsCommandList> list; Hr(device->CreateCommandList(0,qd.Type,allocators[0].Get(),nullptr,IID_PPV_ARGS(&list))); Hr(list->Close());
    SmoothMotionLoad load; load.Initialize(device.Get(),work);
    ComPtr<ID3D12Fence> fence; Hr(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr); if(!event) return 7;
    UINT64 value=0, frame_values[8]{}; unsigned frame=0;
    auto wait=[&] { Hr(queue->Signal(fence.Get(),++value)); if(fence->GetCompletedValue()<value) { Hr(fence->SetEventOnCompletion(value,event)); if(WaitForSingleObject(event,10000)!=WAIT_OBJECT_0) throw std::runtime_error("GPU fence timeout"); } };
    using Clock=std::chrono::steady_clock; auto start=Clock::now(),next=start,last=start;
    unsigned presents=0,stage=0; bool passed[4]{};
    double present_ms = 0, fence_ms = 0, resource_ms = 0;
    std::ofstream csv("smooth-motion-dx12.csv"); csv<<"seconds,stage,presents,outputs,status\n";
    report(baseline ? "READY DX12: 20-second baseline without NvPresent initialization" : "READY DX12: four 5-second stages Off/On/Off/On");
    report("WORK iterations="+std::to_string(work)+" cpu_us="+std::to_string(cpu_us)+" pipeline="+std::to_string(pipeline));
    while(running) {
      MSG m{}; while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
      double seconds=std::chrono::duration<double>(Clock::now()-start).count(); stage=static_cast<unsigned>(seconds/5); if(stage>=4) break;
      if(!baseline && !runtime.Apply(swap.Get(),stage%2?Mode::ON:Mode::OFF,Api::DX12)) throw std::runtime_error(runtime.Status());
      const unsigned slot=frame%pipeline;
      const auto resource_start=Clock::now();
      if (frame_values[slot] && fence->GetCompletedValue()<frame_values[slot]) {
        Hr(fence->SetEventOnCompletion(frame_values[slot],event));
        if(WaitForSingleObject(event,10000)!=WAIT_OBJECT_0) throw std::runtime_error("frame resource timeout");
      }
      resource_ms+=std::chrono::duration<double,std::milli>(Clock::now()-resource_start).count();
      if (cpu_us) { const auto until=Clock::now()+std::chrono::microseconds(cpu_us); while(Clock::now()<until) YieldProcessor(); }
      Hr(allocators[slot]->Reset()); Hr(list->Reset(allocators[slot].Get(),nullptr));
      load.Record(list.Get(),work);
      UINT index=swap->GetCurrentBackBufferIndex(); auto h=heap->GetCPUDescriptorHandleForHeapStart(); h.ptr+=index*step;
      D3D12_RESOURCE_BARRIER b{}; b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource=buffers[index].Get(); b.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      b.Transition.StateBefore=D3D12_RESOURCE_STATE_PRESENT; b.Transition.StateAfter=D3D12_RESOURCE_STATE_RENDER_TARGET; list->ResourceBarrier(1,&b);
      const float bg[4]={.03f,.05f,.09f,1}; list->ClearRenderTargetView(h,bg,0,nullptr);
      for(int x=-1;x<12;++x) { int left=x*96+static_cast<int>(seconds*160)%96; D3D12_RECT rect{left<0?0:left,60,left+40>960?960:left+40,580}; if(rect.right>rect.left) { const float color[4]={.2f,.6f,.9f,1}; list->ClearRenderTargetView(h,color,1,&rect); } }
      std::swap(b.Transition.StateBefore,b.Transition.StateAfter); list->ResourceBarrier(1,&b); Hr(list->Close());
      ID3D12CommandList* lists[]={list.Get()}; queue->ExecuteCommandLists(1,lists);
      auto before = Clock::now(); Hr(swap->Present(vsync ? 1 : 0,0)); auto after = Clock::now();
      if (pipeline==1) wait();
      else { Hr(queue->Signal(fence.Get(),++value)); frame_values[slot]=value; }
      ++frame;
      present_ms += std::chrono::duration<double, std::milli>(after-before).count();
      fence_ms += std::chrono::duration<double, std::milli>(Clock::now()-after).count(); ++presents;
      auto now=Clock::now(); if(now-last>=std::chrono::seconds(1)) {
        unsigned count=outputs.exchange(0);
        unsigned unique=unique_outputs.exchange(0);
        report("stage="+std::to_string(stage)+" presents="+std::to_string(presents)+" outputs="+std::to_string(count)+" "+runtime.Status());
        if(readback) report("READBACK unique="+std::to_string(unique)+" outputs="+std::to_string(count));
        report("app_fps="+std::to_string(presents/std::chrono::duration<double>(now-last).count())+" present_ms="+std::to_string(present_ms/presents)+" fence_ms="+std::to_string(fence_ms/presents)+" resource_ms="+std::to_string(resource_ms/presents)+" baseline="+std::to_string(baseline));
        csv<<seconds<<','<<stage<<','<<presents<<','<<count<<','<<runtime.Status()<<std::endl;
        if (nexus::testing::SmoothMotionSample(seconds,stage,presents,count,!baseline && stage%2) &&
            (!readback || unique>=count*.8)) passed[stage]=true;
        presents=0; present_ms=0; fence_ms=0; resource_ms=0; last=now;
      }
      if (!uncapped) { next+=std::chrono::microseconds(33333); std::this_thread::sleep_until(next); }
      if(Clock::now()-next>std::chrono::milliseconds(100)) next=Clock::now();
    }
    if(!baseline) runtime.Apply(swap.Get(),Mode::OFF,Api::DX12);
    wait();
    const bool ok=passed[0]&&passed[1]&&passed[2]&&passed[3];
    if (baseline) report("RESULT baseline="+std::to_string(ok));
    else report("RESULT off="+std::to_string(passed[0])+" on="+std::to_string(passed[1])+" off_again="+std::to_string(passed[2])+" reenable="+std::to_string(passed[3]));
    ExitProcess(ok?0:10);
  } catch(const std::exception& e) { report(e.what()); ExitProcess(11); }
}
