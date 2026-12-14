#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <cstring>
#include <optional>

namespace nexus::color {
// One timestamp pair per sampled pooled image. The reader holds its lease until
// the existing composition fence completes. No waits or extra submissions.
struct SnapshotTiming {
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> queries;
  Microsoft::WRL::ComPtr<ID3D12Resource> data;
  explicit SnapshotTiming(ID3D12Device* device) {
    const D3D12_QUERY_HEAP_DESC query{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2u};
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 16, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (SUCCEEDED(device->CreateQueryHeap(&query, IID_PPV_ARGS(&queries))))
      device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&data));
  }
  void Stamp(ID3D12GraphicsCommandList* list, bool end) const {
    if (!data) return;
    list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, end ? 1 : 0);
    if (end) list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, data.Get(), 0);
  }
  std::optional<double> Milliseconds(uint64_t hz) const {
    void* mapped = nullptr;
    if (!hz || !data || FAILED(data->Map(0, nullptr, &mapped))) return {};
    uint64_t stamps[2];
    std::memcpy(stamps, mapped, sizeof(stamps));
    const D3D12_RANGE empty{};
    data->Unmap(0, &empty);
    if (stamps[1] < stamps[0]) return {};
    return 1000. * double(stamps[1] - stamps[0]) / double(hz);
  }
};
}  // namespace nexus::color
