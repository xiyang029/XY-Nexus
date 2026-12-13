#include "testing/check.hpp"
// SPDX-License-Identifier: MIT
// Exercise the real adoption/hooks with COM-shaped lists and a WARP descriptor heap. Driver calls
// are substituted by default; --driver fatbin also runs a real NVIDIA convolution/output oracle.
#include "xmx/vendor/cuda/cuda_route.cpp"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <fstream>
#include "native_nr_test_gpu.hpp"

namespace xefg_cuda::regression {
using native::kUnwrappedObject;
using native::kBaseInterface;

using uplift::testing::Check;

struct FakeList {
    void** table{};
    ULONG refs{1};
    D3D12_COMMAND_LIST_TYPE type{D3D12_COMMAND_LIST_TYPE_DIRECT};
    unsigned resets{}, dispatches{};
    ID3D12GraphicsCommandList* forward{};
    ID3D12GraphicsCommandList* unwrap{};
    bool reshadeContract{true};
    std::array<void*, kVtableSlots> own{};
    ID3D12GraphicsCommandList* Get() { return reinterpret_cast<ID3D12GraphicsCommandList*>(this); }
};

FakeList& Fake(void* list) { return *static_cast<FakeList*>(list); }
ULONG STDMETHODCALLTYPE AddRef(IUnknown* list) { return ++Fake(list).refs; }
ULONG STDMETHODCALLTYPE Release(IUnknown* list) { return --Fake(list).refs; }
HRESULT STDMETHODCALLTYPE Query(IUnknown* list, REFIID iid, void** out) {
    *out = nullptr;
    if (iid == kUnwrappedObject || iid == kBaseInterface) {
        if (iid == kUnwrappedObject && !Fake(list).reshadeContract) return E_NOINTERFACE;
        if (!Fake(list).unwrap) return E_NOINTERFACE;
        *out = Fake(list).unwrap;
        Fake(list).unwrap->AddRef();
        return S_OK;
    }
    if (iid != __uuidof(IUnknown) && iid != __uuidof(ID3D12GraphicsCommandList)) return E_NOINTERFACE;
    *out = list;
    AddRef(list);
    return S_OK;
}
D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType(ID3D12CommandList* list) { return Fake(list).type; }
HRESULT STDMETHODCALLTYPE Reset(ID3D12GraphicsCommandList* list, ID3D12CommandAllocator*, ID3D12PipelineState*) {
    ++Fake(list).resets;
    return S_OK;
}
void STDMETHODCALLTYPE Dispatch(ID3D12GraphicsCommandList* list, UINT x, UINT y, UINT z) {
    auto& fake = Fake(list);
    ++fake.dispatches;
    if (fake.forward) fake.forward->Dispatch(x, y, z);
}
void STDMETHODCALLTYPE Pipeline(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso) {
    if (auto* forward = Fake(list).forward) forward->SetPipelineState(pso);
}
void STDMETHODCALLTYPE Heaps(ID3D12GraphicsCommandList* list, UINT count, ID3D12DescriptorHeap* const* heaps) {
    if (auto* forward = Fake(list).forward) forward->SetDescriptorHeaps(count, heaps);
}
void STDMETHODCALLTYPE Signature(ID3D12GraphicsCommandList* list, ID3D12RootSignature* signature) {
    if (auto* forward = Fake(list).forward) forward->SetComputeRootSignature(signature);
}
void STDMETHODCALLTYPE Table(ID3D12GraphicsCommandList* list, UINT index, D3D12_GPU_DESCRIPTOR_HANDLE table) {
    if (auto* forward = Fake(list).forward) forward->SetComputeRootDescriptorTable(index, table);
}
void STDMETHODCALLTYPE Constant(ID3D12GraphicsCommandList* list, UINT index, UINT value, UINT offset) {
    if (auto* forward = Fake(list).forward) forward->SetComputeRoot32BitConstant(index, value, offset);
}
void STDMETHODCALLTYPE Constants(ID3D12GraphicsCommandList* list, UINT index, UINT count, const void* values, UINT offset) {
    if (auto* forward = Fake(list).forward) forward->SetComputeRoot32BitConstants(index, count, values, offset);
}

void Initialize(std::array<void*, kVtableSlots>& table) {
    table[0] = reinterpret_cast<void*>(&Query);
    table[1] = reinterpret_cast<void*>(&AddRef);
    table[2] = reinterpret_cast<void*>(&Release);
    table[8] = reinterpret_cast<void*>(&GetType);
    table[kReset] = reinterpret_cast<void*>(&Reset);
    table[kDispatch] = reinterpret_cast<void*>(&Dispatch);
    table[kSetPipelineState] = reinterpret_cast<void*>(&Pipeline);
    table[kSetDescriptorHeaps] = reinterpret_cast<void*>(&Heaps);
    table[kSetComputeRootSignature] = reinterpret_cast<void*>(&Signature);
    table[kSetComputeRootDescriptorTable] = reinterpret_cast<void*>(&Table);
    table[kSetComputeRoot32BitConstant] = reinterpret_cast<void*>(&Constant);
    table[kSetComputeRoot32BitConstants] = reinterpret_cast<void*>(&Constants);
}

// A separate image section lets the test check HookSlot's temporary page-protection change.
#pragma section(".xmxvt", read, write)
__declspec(allocate(".xmxvt")) std::array<void*, kVtableSlots> wrapperTable{};
std::array<void*, kVtableSlots> unknownTable{};
std::vector<std::unique_ptr<FakeList>> lists;
std::vector<std::string> logs;
unsigned driverLaunches{};
int driverResult{};
ID3D12GraphicsCommandList* lastLaunch{};
uintptr_t fakePso{};
SIZE_T nativeCpu{};
UINT descriptorCount{};
unsigned descriptorCalls{}, invalidDescriptors{};
bool descriptorFault{};

// ReShade 6.8 shape: CPU handles are wrapper tokens; GPU handles already address the native heap.
class HeapWrapper final : public ID3D12DescriptorHeap {
public:
    explicit HeapWrapper(ID3D12DescriptorHeap* original) : native(original) {}
    ComPtr<ID3D12DescriptorHeap> native;
    bool expose{true};
    ULONG refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid == kUnwrappedObject || iid == kBaseInterface) {
            if (!expose) return E_NOINTERFACE;
            *out = native.Get(); native->AddRef(); return S_OK;
        }
        if (iid != __uuidof(IUnknown) && iid != __uuidof(ID3D12DescriptorHeap)) return E_NOINTERFACE;
        *out = this; AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** out) override { return native->GetDevice(iid, out); }
    D3D12_DESCRIPTOR_HEAP_DESC STDMETHODCALLTYPE GetDesc() override { return native->GetDesc(); }
    D3D12_CPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetCPUDescriptorHandleForHeapStart() override {
        return {reinterpret_cast<SIZE_T>(this) + 0x100000000ull};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetGPUDescriptorHandleForHeapStart() override {
        return native->GetGPUDescriptorHandleForHeapStart();
    }
};

FakeList& NewList(D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT) {
    auto list = std::make_unique<FakeList>();
    Initialize(list->own);
    list->table = list->own.data();
    list->type = type;
    lists.push_back(std::move(list));
    return *lists.back();
}
void Capture(const char* stage, const std::string& fields) noexcept {
    try { logs.emplace_back(std::string(stage) + " " + fields); } catch (...) {}
}
int __cdecl Descriptor(DescriptorObject* request) {
    ++descriptorCalls;
    if (descriptorFault) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    if (request->device != gDevice || request->descriptor.ptr < nativeCpu
        || (request->descriptor.ptr - nativeCpu) % gIncrement
        || (request->descriptor.ptr - nativeCpu) / gIncrement >= descriptorCount) {
        ++invalidDescriptors; return -1;
    }
    request->handle = request->descriptor.ptr + 1;
    return 0;
}
int __cdecl LaunchStub(ID3D12GraphicsCommandList* list, void*, uint32_t x, uint32_t y, uint32_t z, const void*, uint32_t bytes) {
    Check(x == 2 && y == 1 && z == 1 && bytes == sizeof(XefgCudaParams), "CUDA launch dimensions/parameter layout changed");
    ++driverLaunches;
    lastLaunch = list;
    return driverResult;
}

void Bind(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap) {
    list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(&fakePso));
    list->SetComputeRootSignature(nullptr);
    list->SetDescriptorHeaps(1, &heap);
    const auto base = heap->GetGPUDescriptorHandleForHeapStart();
    list->SetComputeRootDescriptorTable(0, base);
    list->SetComputeRootDescriptorTable(1, {base.ptr + 4 * gIncrement});
}

void Run() {
    SetLog(&Capture);
    auto& direct = NewList(); // created before the route is active
    Adopt(nullptr);
    Adopt(direct.Get());
    Check(direct.table[kDispatch] == reinterpret_cast<void*>(&Dispatch), "inactive route patched a list");
    gState = State::Active;
    gActive.store(true);
    gNvapi.object = &Descriptor;
    gNvapi.launch = &LaunchStub;
    gKernels[0] = reinterpret_cast<void*>(uintptr_t{1});
    Check(Insert(&fakePso, 1), "could not register a convolution pipeline");
    gAnyLayer.store(true);

    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory failed");
    Check(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))), "WARP adapter failed");
    Check(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "WARP device failed");
    ComPtr<ID3D12Device> nativeDevice;
    Check(native::Unwrap(device.Get(), nativeDevice) && nativeDevice.Get() == device.Get(),
        "shared COM resolver rejected a native device");
    ComPtr<ID3D12DescriptorHeap> heap;
    const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 12, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    Check(SUCCEEDED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap))), "descriptor heap failed");
    gIncrement = device->GetDescriptorHandleIncrementSize(desc.Type);
    gDevice = device.Get();
    nativeCpu = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    descriptorCount = desc.NumDescriptors;

    Adopt(direct.Get());
    Check(direct.resets == 0 && direct.refs == 2, "adoption reset the recording list or did not retain its private table");
    const auto adopted = Snapshot().counters.executeLists;
    Adopt(direct.Get());
    Check(Snapshot().counters.executeLists == adopted && direct.refs == 2, "repeated adoption was not idempotent");
    auto& dropped = NewList();
    Adopt(dropped.Get());
    Check(dropped.refs == 2 && dropped.Get()->Release() == 1, "temporary list retention fixture failed");
    Adopt(direct.Get());  // common already-adopted path must still collect abandoned private lists
    Check(dropped.refs == 0 && dropped.table[kDispatch] == reinterpret_cast<void*>(&Dispatch)
        && !FindTable(dropped.table)->complete.load(), "known-list fast path retained an abandoned private list");
    std::cout << "PASS dropped private list reclaimed and hooks restored through known-list fast path" << std::endl;
    direct.Get()->Dispatch(1, 1, 1);
    Check(direct.dispatches == 1 && driverLaunches == 0, "unrecognized dispatch was replaced");
    Bind(direct.Get(), heap.Get());
    direct.Get()->Dispatch(1, 1, 1);
    Check(driverLaunches == 1 && direct.dispatches == 1 && lastLaunch == direct.Get(), "recognized convolution did not replace Dispatch");
    Check(Snapshot().counters.binds == 1 && Snapshot().counters.dispatches == 1 && Snapshot().counters.launches == 1,
        "bind/dispatch/launch diagnostics disagree with the calls");
    Check(std::count_if(logs.begin(), logs.end(), [](const auto& s) { return s.starts_with("cuda_first_launch "); }) == 1,
        "first successful CUDA launch was not reported");

    direct.Get()->SetComputeRootSignature(nullptr); // clears required bindings
    direct.Get()->Dispatch(1, 1, 1);
    Check(direct.dispatches == 2 && Snapshot().counters.fallbacks == 1, "incomplete bindings did not retain DP4A Dispatch");
    Bind(direct.Get(), heap.Get());
    driverResult = -1;
    direct.Get()->Dispatch(1, 1, 1);
    Check(direct.dispatches == 3 && Snapshot().counters.launches == 1 && Snapshot().counters.fallbacks == 2,
        "failed CUDA launch suppressed the original Dispatch");
    driverResult = 0;
    std::cout << "PASS caller list adoption, CUDA dispatch replacement, and DP4A fallback" << std::endl;

    auto& compute = NewList(D3D12_COMMAND_LIST_TYPE_COMPUTE);
    Adopt(compute.Get());
    Bind(compute.Get(), heap.Get());
    compute.Get()->Dispatch(1, 1, 1);
    Check(lastLaunch == compute.Get() && compute.dispatches == 0 && compute.resets == 0, "compute list was not adopted");
    Bind(direct.Get(), heap.Get());
    Bind(compute.Get(), heap.Get());
    const auto interleaved = Snapshot().counters.launches;
    direct.Get()->Dispatch(1, 1, 1);
    compute.Get()->Dispatch(1, 1, 1);
    Check(Snapshot().counters.launches == interleaved + 2, "interleaved lists lost their independent recording state");
    auto& copy = NewList(D3D12_COMMAND_LIST_TYPE_COPY);
    Adopt(copy.Get());
    Check(copy.table[kDispatch] == reinterpret_cast<void*>(&Dispatch) && copy.refs == 1, "copy list was patched");
    std::cout << "PASS compute lists and unsupported-list bypass" << std::endl;

    Initialize(unknownTable);
    auto& unknown = NewList();
    unknown.table = unknownTable.data();
    Adopt(unknown.Get());
    Check(unknown.table[kDispatch] == reinterpret_cast<void*>(&Dispatch) && Snapshot().counters.listRefusals == 1,
        "untrusted image table was patched or refusal not counted");

    Initialize(wrapperTable);
    Check(ProviderRange(GetModuleHandleW(nullptr), gWrapperBegin, gWrapperEnd), "test wrapper image not found");
    DWORD protection{}, unused{};
    Check(VirtualProtect(wrapperTable.data(), sizeof(wrapperTable), PAGE_READONLY, &protection) != 0, "wrapper protection setup failed");
    auto& wrapper = NewList();
    auto& raw = NewList();
    wrapper.table = wrapperTable.data();
    wrapper.unwrap = raw.Get();
    Adopt(wrapper.Get());
    MEMORY_BASIC_INFORMATION memory{};
    VirtualQuery(wrapperTable.data(), &memory, sizeof(memory));
    Check(memory.Protect == PAGE_READONLY && wrapper.refs == 1, "wrapper protection/refcount changed");
    const auto before = Snapshot().counters.launches;
    HeapWrapper wrappedHeap(heap.Get());
    Check(wrappedHeap.GetCPUDescriptorHandleForHeapStart().ptr != nativeCpu, "wrapper CPU handle was not poisoned");
    Bind(wrapper.Get(), &wrappedHeap);
    wrapper.Get()->Dispatch(1, 1, 1);
    Check(Snapshot().counters.launches == before + 1 && wrapper.dispatches == 0 && lastLaunch == raw.Get(),
        "wrapped heap/list did not resolve to native objects for CUDA");
    Check(!invalidDescriptors && descriptorCalls > 0 && wrappedHeap.refs == 1 && raw.refs == 1,
        "wrapper descriptors reached NVAPI or unwrapping leaked references");
    wrappedHeap.expose = false;
    const auto callsBeforeRefusal = descriptorCalls;
    wrapper.Get()->Dispatch(1, 1, 1);
    Check(wrapper.dispatches == 1 && descriptorCalls == callsBeforeRefusal, "opaque heap did not retain DP4A");
    wrappedHeap.expose = true;
    wrapper.unwrap = nullptr;
    wrapper.Get()->Dispatch(1, 1, 1);
    Check(wrapper.dispatches == 2 && descriptorCalls == callsBeforeRefusal, "opaque list reached NVAPI");
    wrapper.unwrap = raw.Get();
    ComPtr<ID3D12GraphicsCommandList> unwrapped;
    raw.unwrap = raw.Get();
    Check(!native::Unwrap(raw.Get(), unwrapped) && raw.refs == 1, "self unwrap cycle was accepted or leaked");
    raw.unwrap = wrapper.Get();
    Check(!native::Unwrap(wrapper.Get(), unwrapped) && raw.refs == 1 && wrapper.refs == 1, "nested unwrap cycle was accepted or leaked");
    raw.unwrap = nullptr;
    auto& streamline = NewList();
    streamline.unwrap = raw.Get();
    streamline.reshadeContract = false;
    Adopt(streamline.Get());
    Bind(streamline.Get(), &wrappedHeap);
    const auto launchesBeforeStreamline = driverLaunches;
    streamline.Get()->Dispatch(1, 1, 1);
    Check(driverLaunches == launchesBeforeStreamline + 1 && lastLaunch == raw.Get()
        && raw.refs == 1 && wrappedHeap.refs == 1, "Streamline base-interface unwrapping failed");
    const auto callsBeforeBounds = descriptorCalls;
    auto bad = heap->GetGPUDescriptorHandleForHeapStart();
    bad.ptr += uint64_t(desc.NumDescriptors) * gIncrement;
    wrapper.Get()->SetComputeRootDescriptorTable(0, bad);
    wrapper.Get()->Dispatch(1, 1, 1);
    Check(wrapper.dispatches == 3 && descriptorCalls == callsBeforeBounds, "out of range descriptors reached NVAPI");
    std::cout << "PASS native heap/list unwrapping, poisoned CPU handles, opaque objects, cycles, and descriptor bounds" << std::endl;

    auto& forwarding = NewList();
    forwarding.table = wrapperTable.data();
    forwarding.forward = direct.Get();
    Adopt(forwarding.Get());
    const auto forwarded = Snapshot().counters.launches;
    Bind(forwarding.Get(), heap.Get());
    forwarding.Get()->Dispatch(1, 1, 1);
    Check(Snapshot().counters.launches == forwarded + 1 && lastLaunch == direct.Get(), "wrapper/native chaining lost or duplicated a launch");
    auto& outer = NewList();
    outer.table = wrapperTable.data();
    outer.forward = forwarding.Get();
    Adopt(outer.Get());
    const auto nested = Snapshot().counters.launches;
    Bind(outer.Get(), heap.Get());
    outer.Get()->Dispatch(1, 1, 1);
    Check(Snapshot().counters.launches == nested + 1 && lastLaunch == direct.Get(), "nested wrappers lost or duplicated a launch");
    descriptorFault = true;
    Bind(direct.Get(), heap.Get());
    const auto faultsBefore = direct.dispatches;
    direct.Get()->Dispatch(1, 1, 1);
    Check(direct.dispatches == faultsBefore + 1 && !gActive.load(), "driver fault did not disable CUDA and retain DP4A");
    const auto faultStatus = Snapshot();
    Check(faultStatus.state == State::Unavailable && faultStatus.reason == "descriptor_object_fault_0xC0000005",
        "faulted CUDA route still reports active");
    Faulted(EXCEPTION_ILLEGAL_INSTRUCTION); // a different later fault must not rewrite the first code
    RuntimeFault(FaultCall::Launch);
    Check(Snapshot().reason == faultStatus.reason
        && std::count_if(logs.begin(), logs.end(), [](const auto& s) { return s.starts_with("cuda_route_fault "); }) == 1,
        "duplicate driver faults replaced the first cause or repeated its log");
    std::string reinstallReason;
    Check(!Install(device.Get(), nullptr, {}, reinstallReason) && reinstallReason == faultStatus.reason,
        "faulted route was reported installed");
    const auto original = direct.dispatches;
    direct.Get()->Dispatch(1, 1, 1);
    Check(direct.dispatches == original + 1, "disabled CUDA route suppressed DP4A");
    std::cout << "PASS driver access-violation fallback and unavailable runtime diagnostics" << std::endl;
    std::cout << "PASS unknown-table refusal, read-only wrapper adoption, and wrapper/native chaining" << std::endl;

    // Restore the shared image table and all private tables before releasing the fake objects.
    Check(VirtualProtect(wrapperTable.data(), sizeof(wrapperTable), PAGE_READWRITE, &unused) != 0, "wrapper cleanup protection failed");
    Initialize(wrapperTable);
    VirtualProtect(wrapperTable.data(), sizeof(wrapperTable), protection, &unused);
    for (auto& record : gTables) Check(Retire(record), "private list retirement failed");
    for (const auto& list : lists) Check(list->refs == (list.get() == &dropped ? 0u : 1u), "adopted list reference leaked");
}

// Optional hardware oracle, in a fresh process: production Launch unwraps both objects, creates
// real NVAPI descriptors and submits the shipped INT8 MMA kernel. A scalar convolution checks
// every output byte, including zero-padded edges and independent per-channel bias.
void DriverSmoke(const char* fatbinPath) {
    using namespace uplift::native_nr_test;
    Gpu gpu(true);
    ComPtr<ID3D12Device> nativeDevice;
    Check(native::Unwrap(gpu.device.Get(), nativeDevice) && nativeDevice.Get() == gpu.device.Get(),
        "shared COM resolver rejected the hardware device");
    Check(VendorOf(gpu.device->GetAdapterLuid()) == 0x10DE, "driver smoke requires NVIDIA");
    std::ifstream file(fatbinPath, std::ios::binary);
    Check(bool(file), "fatbin file not found");
    const std::vector<unsigned char> fatbin{std::istreambuf_iterator<char>(file), {}};
    std::string reason;
    Check(LoadNvapi(gNvapi, reason), reason.c_str());
    constexpr size_t layerIndex = 6; // 9481d452: 16 input/output channels, signed 3x3 convolution
    const auto& layer = kLayers[layerIndex];
    void* kernel{};
    Check(GuardedCreate(gNvapi.create, gpu.device.Get(), fatbin.data(), uint32_t(fatbin.size()),
        kKernels[layer.kernel], &kernel) == 0 && kernel, "real NVAPI kernel creation failed");
    gKernels[layer.kernel] = kernel;
    gDevice = gpu.device.Get();
    gIncrement = gDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    SetLog([](const char* stage, const std::string& fields) noexcept { std::cout << stage << ' ' << fields << std::endl; });
    constexpr UINT width = 8, height = 8;
    const std::vector<uint32_t> pixels(width * height * 4, 0x01010101u), sentinel(width * height * 4, 0xcdcdcdcdu);
    auto input = gpu.Texture(width, height, DXGI_FORMAT_R32G32B32A32_UINT, pixels.data(), 16);
    auto output = gpu.Texture(width, height, DXGI_FORMAT_R32G32B32A32_UINT, sentinel.data(), 16, UAV);
    auto typedBuffer = [&](const void* data, size_t bytes) {
        auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
        auto buffer = gpu.Buffer(bytes, D3D12_HEAP_TYPE_DEFAULT);
        void* mapped{}; Hr(upload->Map(0, nullptr, &mapped));
        std::memcpy(mapped, data, bytes); upload->Unmap(0, nullptr);
        gpu.list->CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, bytes);
        Barrier(gpu.list.Get(), buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, READ);
        gpu.uploads.push_back(upload); return buffer;
    };
    const std::vector<uint32_t> weightWords(144 * 4, 0x01010101u);
    std::array<float, 16> scales{}, biases{};
    scales.fill(1.0f / 16.0f);
    for (size_t c = 0; c < biases.size(); ++c) biases[c] = float(c + 1);
    auto weights = typedBuffer(weightWords.data(), weightWords.size() * sizeof(uint32_t));
    auto scale = typedBuffer(scales.data(), sizeof(scales));
    auto bias = typedBuffer(biases.data(), sizeof(biases));
    ComPtr<ID3D12DescriptorHeap> heap;
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 7, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    Hr(gDevice->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)));
    auto cpu = [&](UINT i) { return D3D12_CPU_DESCRIPTOR_HANDLE{heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * gIncrement}; };
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R32G32B32A32_UINT; srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY; srv.Texture2DArray.MipLevels = srv.Texture2DArray.ArraySize = 1;
    gDevice->CreateShaderResourceView(input.Get(), &srv, cpu(0));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{}; uav.Format = srv.Format;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY; uav.Texture2DArray.ArraySize = 1;
    gDevice->CreateUnorderedAccessView(output.Get(), nullptr, &uav, cpu(2));
    srv = {}; srv.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Buffer.NumElements = 144; gDevice->CreateShaderResourceView(weights.Get(), &srv, cpu(4));
    srv.Buffer.NumElements = 4; gDevice->CreateShaderResourceView(scale.Get(), &srv, cpu(5));
    gDevice->CreateShaderResourceView(bias.Get(), &srv, cpu(6));
    HeapWrapper wrappedHeap(heap.Get());
    auto& wrappedList = NewList(); wrappedList.unwrap = gpu.list.Get();
    ListState state{}; state.layer = uint8_t(layerIndex + 1); state.heap = &wrappedHeap; state.tableMask = 3;
    state.tables[0] = heap->GetGPUDescriptorHandleForHeapStart();
    state.tables[1] = {state.tables[0].ptr + uint64_t(4) * gIncrement};
    ID3D12DescriptorHeap* heaps[] = {heap.Get()}; gpu.list->SetDescriptorHeaps(1, heaps);
    Check(Launch(wrappedList.Get(), state, 1, 1, 1), "real wrapped-object CUDA convolution launch failed");
    auto readback = gpu.Readback(output.Get(), UAV); gpu.Submit();
    for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
        const UINT taps = (x == 0 || x == width - 1 ? 2 : 3) * (y == 0 || y == height - 1 ? 2 : 3);
        for (UINT word = 0; word < 4; ++word) {
            uint32_t expected{};
            for (UINT byte = 0; byte < 4; ++byte) expected |= (taps + word * 4 + byte + 1) << (byte * 8);
            Check(readback.At<uint32_t>(x, y, 4, word) == expected, "Tensor Core convolution differs from scalar oracle");
        }
    }
    Check(gLaunches.load() == 1 && wrappedHeap.refs == 1 && wrappedList.refs == 1, "hardware launch/refcount mismatch");
    Check(gNvapi.destroy(gDevice, kernel) == 0, "NVAPI kernel destruction failed");
    std::cout << "PASS real NVAPI wrapped heap/list, INT8 Tensor Core convolution and 1024-byte scalar output oracle" << std::endl;
}
} // namespace xefg_cuda::regression

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--driver") xefg_cuda::regression::DriverSmoke(argv[2]);
        else { xefg_cuda::regression::Check(argc == 1, "usage: uplift_xmx_cuda_regression [--driver fatbin]"); xefg_cuda::regression::Run(); }
        return 0;
    }
    catch (const std::exception& e) { std::cerr << "FAIL " << e.what() << std::endl; return 1; }
}
