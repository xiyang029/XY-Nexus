#pragma once
// The tensor-core route for XeFG's ported MFG model.
//
// On an NVIDIA adapter with compute capability 7.5 (RTX 20; not the Turing parts without tensor
// cores), 8.6 (RTX 30), 8.9 (RTX 40) or 12.0 (RTX 50), each Dispatch of a
// recognized int8 conv layer program becomes a launch of the equivalent CUDA kernel
// (xefg_cuda_layers.cu) in the same D3D12 command list, through NvAPI_D3D12_LaunchCubinShader:
// no CUDA context, no second queue, no fence. The kernel reads and writes the layer's own
// descriptors (the tables XeFG bound for that Dispatch), and its output is byte-identical to the
// Intel program's (tests/xess_cuda).
//
// Recognition is exact: a pipeline state counts only when the provider image created it from a
// program whose SHA-256 is in the layer table: directly, through the wrapper of its device, or
// through a module that hooks pipeline creation in between, the provider's image then
// being a frame of a bounded stack walk above that module. A Dispatch is replaced only when its recording
// state is complete on the recording thread and every handle resolves; anything else keeps the
// Dispatch, which runs the DXIL port as before.
//
// Provider-created lists are hooked at creation. Adopt also hooks the caller's already-recording
// list before Execute, including the known device wrapper's shared table. Agility SDK runtimes
// give fast-path lists their own table on Reset; their unclassified image tables are not written.
#include <Windows.h>
#include <d3d12.h>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace xefg_cuda
{
using LogFunction = void (*)(const char* stage, const std::string& fields) noexcept;
void SetLog(LogFunction log) noexcept;
enum class State : uint32_t { NotAttempted = 0, Active = 1, Unavailable = 2 };

// Before the provider creates its pipeline states and command lists (its first context), under the
// caller's lock.
// providerModule: the libxess_fg image whose CreateComputePipelineState calls are recognized.
// fatbin: the kernels (embedded RCDATA, verified by the caller). Idempotent on the same device;
// a later different device is refused (its contexts keep the DXIL port). A device another module
// wraps (ReShade, Streamline, Special K) is resolved to the runtime's device under it; the route then
// works on that device's own lists and device tables. Adopt can also hook the caller's known wrapper
// list table, and unwraps its heap and list before calling NvAPI. An unresolved device wrapper is
// refused ("wrapped_device"); unresolved heap/list wrappers retain DXIL/DP4A.
bool Install(ID3D12Device* device, HMODULE providerModule, std::span<const unsigned char> fatbin,
    std::string& reason) noexcept;

// Before each XeFG Execute: its caller may supply a list created before Install. Does not Reset
// the recording list. Refusal leaves its original Dispatch (DXIL/DP4A) available.
void Adopt(ID3D12GraphicsCommandList* list) noexcept;

struct Counters
{
    uint32_t layers{};        // recognized pipeline states
    uint64_t launches{}, fallbacks{};
    uint64_t binds{}, dispatches{};  // recognized convolution bindings and intercepted dispatches
    uint64_t executeLists{}, listRefusals{}; // newly adopted Execute tables and refused attempts
};

struct Status
{
    State state{};
    int major{}, minor{};
    Counters counters;
    std::string reason;
};
Status Snapshot() noexcept;
// Keep the previous counters when the route lock is busy.
void RefreshCounters(Counters& out) noexcept;
// Offline diagnostics only. EndGpuProfile requires the caller to have waited
// for the recording queue fence. Production Evaluate never enables this.
struct LayerProfile {
    std::string program;
    uint32_t calls{};
    double gpuUs{}, prepareCpuUs{}, descriptorsCpuUs{}, launchCpuUs{};
};
bool BeginGpuProfile();
std::vector<LayerProfile> EndGpuProfile(uint64_t frequency);

}
