#pragma once

#include <d3d12.h>

namespace nexus::addon {
// Creation-time metadata only; pairs without proven independent storage keep snapshots.
void ObserveNativeColorAllocations(ID3D12Device* device);
}
