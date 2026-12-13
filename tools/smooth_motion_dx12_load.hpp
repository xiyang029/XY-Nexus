#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <stdexcept>
#include <string>

// A fixed compute workload makes loss of CPU/GPU overlap measurable. With
// --pipeline=3 the CPU may prepare later frames while this work runs on the GPU.
struct SmoothMotionLoad {
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
  Microsoft::WRL::ComPtr<ID3D12Resource> output;
  void Initialize(ID3D12Device* device, unsigned iterations) {
    if (!iterations) return;
    auto check = [](HRESULT hr) {
      if (FAILED(hr)) throw std::runtime_error("compute workload HRESULT " + std::to_string(static_cast<unsigned>(hr)));
    };
    constexpr char shader[] = R"(
      RWStructuredBuffer<float> output : register(u0);
      cbuffer Settings : register(b0) { uint iterations; }
      [numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID) {
        float x = float(id.x+1)*0.00001;
        [loop] for (uint i=0; i<iterations; ++i) x=sin(x)*0.9999+0.0001;
        output[id.x]=x;
      })";
    Microsoft::WRL::ComPtr<ID3DBlob> code, errors, signature;
    check(D3DCompile(shader, sizeof(shader), nullptr, nullptr, nullptr, "main", "cs_5_0",
                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors));
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[1].Constants.Num32BitValues = 1;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = 2; description.pParameters = parameters;
    check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors));
    check(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&root)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC state{};
    state.pRootSignature = root.Get(); state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
    check(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&pipeline)));
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = 65536*4;
    buffer.Height = 1; buffer.DepthOrArraySize = 1; buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1; buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buffer.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&output)));
  }
  void Record(ID3D12GraphicsCommandList* list, unsigned iterations) const {
    if (!iterations) return;
    list->SetComputeRootSignature(root.Get()); list->SetPipelineState(pipeline.Get());
    list->SetComputeRootUnorderedAccessView(0, output->GetGPUVirtualAddress());
    list->SetComputeRoot32BitConstant(1, iterations, 0); list->Dispatch(1024,1,1);
    D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = output.Get(); list->ResourceBarrier(1, &barrier);
  }
};
