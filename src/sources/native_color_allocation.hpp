#pragma once

#include <d3d12.h>
#include <cstdint>

namespace nexus::sources::native_color {

// Attached at creation, never inferred from two different resource pointers. IDs are
// process-unique and live on the objects, so releasing/reusing a pointer is harmless.
inline constexpr GUID ALLOCATION_ID = {0xb0152523,0x54eb,0x4df4,{0xae,0x80,0x5f,0x39,0x72,0x42,0x06,0xa1}};
struct Allocation {
  uint64_t heap = 0u;
  uint64_t offset = 0u;
  uint64_t bytes = 0u;
  bool committed = false;  // private implicit heap, inaccessible to placed/shared resources
};
inline Allocation ReadAllocation(ID3D12Resource* resource) {
  Allocation allocation{};
  UINT bytes = sizeof(allocation);
  if (!resource || FAILED(resource->GetPrivateData(ALLOCATION_ID, &bytes, &allocation)) || bytes != sizeof(allocation)) return {};
  return allocation;
}
inline bool Disjoint(ID3D12Resource* color, ID3D12Resource* output) {
  if (!color || !output || color == output) return false;
  const auto a = ReadAllocation(color), b = ReadAllocation(output);
  if (a.heap && a.heap == b.heap) {
    if (!a.bytes || !b.bytes) return false;
    return a.offset <= b.offset ? a.bytes <= b.offset - a.offset : b.bytes <= a.offset - b.offset;
  }
  // One known private committed allocation already rules out overlap with any other
  // resource. Placed resources need two known, non-shared heaps/ranges.
  return (a.heap && a.committed) || (b.heap && b.committed) || (a.heap && b.heap);
}

}  // namespace nexus::sources::native_color
