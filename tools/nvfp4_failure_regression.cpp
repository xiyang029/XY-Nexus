#include "testing/check.hpp"
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include "bridge/d3d12_side.hpp"
// Fault injection into the actual layer boundaries without loading NVIDIA's NR runtime or CUDA kernels.
#include "nvfp4/NrFfnV2.cpp"
#include "nvfp4/NrNet4.cpp"
#include "nvfp4/NrSwin4.cpp"
#include "nvfp4/NrFp8.cpp"
#include "nvfp4/NrNvfp4.cpp"

namespace {
using uplift::testing::Check;
inline void Hr(HRESULT value) { if (FAILED(value)) throw std::runtime_error("D3D12 failure: " + std::to_string(value)); }
unsigned launches = 0;
NvAPI_Status launchResult = NVAPI_OK;
NvAPI_Status __cdecl Driver(ID3D12GraphicsCommandList*, const NVAPI_CU_KERNEL_LAUNCH_PARAMS*, NvU32) {
    ++launches;
    return launchResult;
}
using LaunchFn = decltype(&NvAPI_D3D12_LaunchCuKernelChain);
LaunchFn InstallDriver() {
    return reinterpret_cast<LaunchFn>(DlssNr::Nvfp4::WrapNvapi(0x24973538u, reinterpret_cast<void*>(&Driver)));
}

unsigned moduleCreates = 0, moduleDestroys = 0, functionCreates = 0, functionDestroys = 0;
NvAPI_Status destroyResult = NVAPI_OK;
NvAPI_Status __cdecl CreateModuleDriver(ID3D12Device*, const void*, NvU32, NVDX_ObjectHandle* out) {
    ++moduleCreates;
    *out = reinterpret_cast<NVDX_ObjectHandle>(uintptr_t{0x100});
    return NVAPI_OK;
}
NvAPI_Status __cdecl CreateFunctionDriver(ID3D12Device*, NVDX_ObjectHandle, const char*, NVDX_ObjectHandle* out) {
    ++functionCreates;
    *out = reinterpret_cast<NVDX_ObjectHandle>(uintptr_t{0x200});
    return NVAPI_OK;
}
NvAPI_Status __cdecl DestroyModuleDriver(ID3D12Device*, NVDX_ObjectHandle) {
    ++moduleDestroys;
    return NVAPI_OK;
}
NvAPI_Status __cdecl DestroyFunctionDriver(ID3D12Device*, NVDX_ObjectHandle) {
    ++functionDestroys;
    return destroyResult;
}

void HookLifetime() {
    const auto hook = [](unsigned id, auto original) {
        return reinterpret_cast<decltype(original)>(DlssNr::Nvfp4::WrapNvapi(id, reinterpret_cast<void*>(original)));
    };
    Check(hook(nvfp4::kCreateModule, &CreateModuleDriver) == &CreateModuleDriver &&
          hook(nvfp4::kDestroyModule, &DestroyModuleDriver) == &DestroyModuleDriver,
          "module entry points gained unnecessary detours");
    Check(hook(0u, &Driver) == &Driver && DlssNr::Nvfp4::WrapNvapi(nvfp4::kLaunch, nullptr) == nullptr,
          "unknown or unavailable entry point was intercepted");
    const auto create = hook(nvfp4::kCreateFunction, &CreateFunctionDriver);
    const auto destroy = hook(nvfp4::kDestroyFunction, &DestroyFunctionDriver);
    auto* device = reinterpret_cast<ID3D12Device*>(uintptr_t{0x4000});
    NVDX_ObjectHandle module = nullptr, function = nullptr;
    Check(NrFfnV2::S().createModule(device, nullptr, 0, &module) == NVAPI_OK,
          "module creation entry point was not retained");
    Check(create(device, module, "cc_cb_clear", &function) == NVAPI_OK &&
          create(device, module, "cc_cb_clear", &function) == NVAPI_OK, "function creation failed");
    const auto refs = [&](unsigned expected) {
        Check(NrFfnV2::S().targets.at(function).refs == expected &&
              NrNet4::S().targets.at(function).refs == expected &&
              NrSwin4::S().targets.at(function).refs == expected, "shared function reference count changed");
    };
    refs(2);
    Check(NrSwin4::S().destroyModule(device, module) == NVAPI_OK, "module destruction entry point was not retained");
    refs(2); // A shared module can be released before its functions.
    destroyResult = NVAPI_ERROR;
    Check(destroy(device, function) == NVAPI_ERROR, "driver destruction failure was hidden");
    refs(2);
    destroyResult = NVAPI_OK;
    Check(destroy(device, function) == NVAPI_OK, "first function release failed");
    refs(1);
    Check(destroy(device, function) == NVAPI_OK, "last function release failed");
    Check(NrFfnV2::S().targets.empty() && NrNet4::S().targets.empty() && NrSwin4::S().targets.empty(),
          "destroyed function was retained by a layer");
    Check(create(device, module, "cc_cb_clear", &function) == NVAPI_OK &&
          create(device, module, "unrecognised_kernel", &function) == NVAPI_OK, "handle reuse failed");
    Check(NrFfnV2::S().targets.empty() && NrSwin4::S().targets.empty() &&
          NrNet4::S().targets.at(function).name == "unrecognised_kernel" && NrNet4::S().targets.at(function).refs == 1,
          "reused function handle kept stale classification");
    Check(destroy(device, function) == NVAPI_OK && NrNet4::S().targets.empty(), "reused handle was retained");
    Check(moduleCreates == 1 && moduleDestroys == 1 && functionCreates == 4 && functionDestroys == 4,
          "hook chain called the driver more than once");
    std::cout << "PASS transparent module hooks, shared function handles, failed destruction and handle reuse\n";
}

void ModelAssets(const std::filesystem::path& root, ID3D12Device* device) {
    const auto write = [](const std::filesystem::path& path, size_t bytes, char value) {
        std::filesystem::create_directories(path.parent_path());
        const std::vector<char> data(bytes, value);
        std::ofstream file(path, std::ios::binary);
        Check(bool(file.write(data.data(), std::streamsize(data.size()))), "could not write model weights");
    };
    const auto refused = [](auto load, const char* reason) {
        try { load(); } catch (const std::exception& error) {
            Check(std::string(error.what()).find(reason) != std::string::npos, "model lost its validation diagnostic");
            return;
        }
        throw std::runtime_error("corrupt model was accepted");
    };
    const auto net = root / "net";
    write(net / "split4.bin", 256, 1);
    const auto netManifest = [&](uint64_t offset, const char* annotation) {
        std::ofstream file(net / "split4.txt");
        file << annotation << "family split\nkernel 0 file split.cubin entry split\n"
             << "slot 0 launch 1 name split group " << NrNet4::kGroupName[NrNet4::Split][0]
             << " kernel 0 block 32x1x1 params 16 record 8 size 16 w 0 options 8 offset " << offset
             << " bytes 256 map 12:0:4\n";
    };
    netManifest(0, "");
    NrNet4::State ns;
    ns.manifest[NrNet4::Split] = NrNet4::LoadManifest(net, NrNet4::Split);
    NrNet4::Device nd;
    NrNet4::LoadWeights(ns, nd, NrNet4::Split, device);
    Check(nd.weights[NrNet4::Split].ready && nd.parked.empty(), "Net weight upload retained completed resources");
    netManifest(0, "runtime legacy-annotation\nevaluation 0 retired-fingerprint\n");
    Check(NrNet4::LoadManifest(net, NrNet4::Split).loaded, "legacy annotations were treated as compatibility gates");
    netManifest(256, "");
    refused([&] { NrNet4::LoadManifest(net, NrNet4::Split); }, "outside the weight file");

    const auto swin = root / "swin";
    write(swin / "swin4_trained.bin", 256, 2);
    const auto swinManifest = [&](uint64_t offset, unsigned layers) {
        std::ofstream file(swin / "swin4.txt");
        for (unsigned n = 0; n < layers; ++n)
            file << "layer " << n << " index " << n << " heads 1 variant 0 offset " << offset << " bytes 256\n";
    };
    swinManifest(0, NrSwin4::kLayers);
    NrSwin4::State ss;
    ss.options.assets = swin;
    NrSwin4::LoadManifest(ss);
    NrSwin4::Device sd;
    NrSwin4::LoadWeights(ss, sd, device);
    Check(ss.manifest.trainedIsFirst && sd.weightsReady && sd.parked.empty(), "Swin trained-only package did not load");
    swinManifest(256, NrSwin4::kLayers);
    NrSwin4::State bad; bad.options.assets = swin;
    refused([&] { NrSwin4::LoadManifest(bad); }, "outside swin4.bin");
    swinManifest(0, NrSwin4::kLayers - 1);
    NrSwin4::State incomplete; incomplete.options.assets = swin;
    refused([&] { NrSwin4::LoadManifest(incomplete); }, "44 fused blocks");

    const auto ffn = root / "ffn";
    write(ffn / "ffn_v2_trained.bin", NrFfnV2::kWqBytes, 3);
    write(ffn / "ffn_v2_set2.bin", NrFfnV2::kWqBytes, 4);
    {
        std::ofstream file(ffn / "ffn_v2.txt");
        for (unsigned n = 0; n < 8; ++n)
            file << "block " << n << " w1 0 w2 0 gain 0 tx 3f800000 out1 3f800000 th 3f800000 out2 3f800000\n";
    }
    NrFfnV2::ModelWeights fw;
    NrFfnV2::LoadWeights(fw, device, ffn);
    Check(fw.ready && fw.trainedIsFirst && fw.setAt[2] == NrFfnV2::kWqBytes && fw.parked.empty(),
          "FFN trained/numbered weights were not packed or released");
    write(ffn / "ffn_v2_set2.bin", 256, 4);
    NrFfnV2::ModelWeights wrongSize;
    refused([&] { NrFfnV2::LoadWeights(wrongSize, device, ffn); }, "another size");
    std::cout << "PASS NVFP4 uploads, trained-only models, legacy metadata, bounds, block counts and set sizes\n";
}

void ModelAdmission(const std::filesystem::path& root, ID3D12GraphicsCommandList* commands) {
    DlssNr::Nvfp4::Configure(true, root);
    NrSwin4::S().lists[commands].level.saved = 1;
    const auto before_refused = launches;
    {
        nvfp4::EvaluationScope evaluation(commands, true);
        Check(!DlssNr::Nvfp4::BeginEvaluation(4, commands), "unavailable NVFP4 layers reached Evaluate");
        evaluation.Reject("selected custom model is unavailable");
        DlssNr::Nvfp4::EndEvaluation(commands);
        Check(evaluation.failed && launches == before_refused, "pre-Evaluate refusal replayed a deferred kernel prefix");
    }
    Check(NrSwin4::S().lists.empty(), "pre-Evaluate refusal retained command-list state");
    for (unsigned preset : {5u, 15u, 16u}) {
        Check(!DlssNr::Nvfp4::BeginEvaluation(preset, commands), "retired model reached Evaluate");
        DlssNr::Nvfp4::EndEvaluation(commands);
        Check(!DlssNr::Nvfp4::OursRan() && DlssNr::Nvfp4::gWhy.find("was removed") != std::string::npos,
              "retired model was treated as a missing asset");
        Check(NrFfnV2::S().paused && NrSwin4::S().paused && NrNet4::S().paused, "retired model enabled a replacement layer");
    }
    for (unsigned preset : {17u, 18u, 23u, 24u}) {
        Check(!DlssNr::Nvfp4::BeginEvaluation(preset, commands), "FP8 model without records reached Evaluate");
        DlssNr::Nvfp4::EndEvaluation(commands);
        Check(!DlssNr::Nvfp4::OursRan() && DlssNr::Nvfp4::gWhy.find("was removed") == std::string::npos,
              "an FP8 model was reported as a removed preset");
    }
    Check(DlssNr::Nvfp4::BeginEvaluation(1, commands), "built-in NR was refused by custom model checks");
    DlssNr::Nvfp4::EndEvaluation(commands);
    Check(DlssNr::Nvfp4::BeginEvaluation(2, commands), "built-in small FP8 was removed with the retired custom models");
    Check(NrFfnV2::S().paused && NrSwin4::S().paused && NrNet4::S().paused, "built-in small FP8 enabled a replacement layer");
    DlssNr::Nvfp4::EndEvaluation(commands);
    std::cout << "PASS unavailable and retired models refused; built-in models preserved\n";
}

void LaunchBoundary(ID3D12GraphicsCommandList* commands) {
    const auto launch = InstallDriver();
    Check(DlssNr::Nvfp4::WrapNvapi(0x24973538u, reinterpret_cast<void*>(launch)) == reinterpret_cast<void*>(launch),
          "repeated hook installation recursed");
    NVAPI_CU_KERNEL_LAUNCH_PARAMS kernel{};
    launches = 0;
    {
        nvfp4::EvaluationScope evaluation(commands, true);
        launchResult = NVAPI_ERROR;
        Check(launch(commands, &kernel, 1) == NVAPI_ERROR && evaluation.failed, "driver failure was not latched");
        launchResult = NVAPI_OK;
        Check(launch(commands, &kernel, 1) == NVAPI_ERROR && launches == 1, "a kernel ran after this evaluation failed");
        auto* other = reinterpret_cast<ID3D12GraphicsCommandList*>(uintptr_t{0x3000});
        Check(launch(other, &kernel, 1) == NVAPI_OK && launches == 2, "failure leaked into another command list");
        {
            nvfp4::EvaluationScope native(commands, false);
            Check(launch(commands, &kernel, 1) == NVAPI_OK, "custom failure leaked into built-in NR");
        }
        Check(launch(commands, &kernel, 1) == NVAPI_ERROR, "nested scope did not restore the failed boundary");
    }
    {
        nvfp4::EvaluationScope next(commands, true);
        Check(launch(commands, &kernel, 1) == NVAPI_OK && !next.failed, "failure poisoned the next evaluation");
    }
    std::cout << "PASS cross-layer launch stop, command-list isolation, nested scopes and next-evaluation recovery\n";
}

void ModelSelection(ID3D12GraphicsCommandList* commands) {
    using namespace DlssNr::Nvfp4;
    auto& swin = NrSwin4::S();
    auto& net = NrNet4::S();
    auto& ffn = NrFfnV2::S();
    gEnableProblem.clear();
    swin.enabled = net.enabled = ffn.enabled = ffn.modelFiles = true;
    ffn.broken = ffn.failed = false;
    swin.manifest = {};
    swin.manifest.loaded = swin.manifest.trainedIsFirst = true;
    for (auto& m : net.manifest) { m = {}; m.loaded = m.trainedIsFirst = true; m.blob.resize(256); }
    for (unsigned set : {1u, 10u, 11u}) {
        auto& weights = swin.manifest.sets[set];
        weights.present = true; weights.fp8.resize(512);
        if (set != 1) weights.blob.resize(256); // Trained-only Swin packages alias the base records.
        for (auto& blob : net.sets[set].blob) blob.resize(256);
        ffn.setFile[set] = true;
    }
    for (const auto [preset, set] : {std::pair{ModelTwoDouble4k, 10u}, std::pair{ModelTwoTriple4k, 11u}, std::pair{ModelANvfp4, 1u}}) {
        Check(BeginEvaluation(preset, commands), "complete model was refused during selection");
        Check(swin.passSet == set && net.passSet == set && ffn.passSet == set &&
              !swin.paused && !net.paused && !ffn.paused, "layers selected different weight sets");
        swin.active = true;
        ++swin.replaced;
        ++net.replaced[NrNet4::Split];
        Check(!OursRan() && Problem().find("feed-forward:") != std::string::npos,
              "a selected NVFP4 model was accepted without its FFN work");
        ++ffn.pairs;
        EndEvaluation(commands);
        Check(OursRan(), "complete NVFP4 model was rejected");
    }
    const auto refused = [&](const char* asset) {
        Check(!BeginEvaluation(ModelTwoDouble4k, commands) && swin.paused && net.paused && ffn.paused,
              "incomplete model enabled a layer");
        Check(!OursRan() && gSetMissing.find(asset) != std::string::npos, "missing asset diagnostic was lost");
        EndEvaluation(commands);
    };
    swin.manifest.sets[10].fp8.clear(); refused("swin4_set10");
    Check(swin.passSet == 1, "missing Swin set changed the selection");
    swin.manifest.sets[10].fp8.resize(512);
    net.sets[10].blob[NrNet4::Vit].clear(); refused("vit4_set10");
    Check(net.passSet == 1, "partial network set changed the selection");
    net.sets[10].blob[NrNet4::Vit].resize(256);
    ffn.setFile[10] = false; refused("ffn_v2_set10");
    Check(ffn.passSet == 1, "missing FFN set changed the selection");
    ffn.setFile[10] = true;
    std::string missing;
    for (unsigned invalid : {0u, 14u, ~0u})
        Check(!NrSwin4::SetComplete(invalid, missing) && !NrNet4::SetComplete(invalid, missing) &&
              !NrFfnV2::SetComplete(invalid, missing), "invalid weight set was accepted");
    ffn.failed = true;
    Check(!NrFfnV2::SetComplete(1, missing), "failed FFN layer accepted another evaluation");
    ffn.failed = false;
    std::cout << "PASS trained/2x/3x selection, incomplete models stay paused and invalid sets never fall back\n";
}

void FourBitFailure(ID3D12GraphicsCommandList* commands) {
    auto& s = NrFfnV2::S();
    s.enabled = true;
    s.broken = s.failed = false;
    for (bool half : {false, true}) {
        auto& list = s.lists[commands];
        list.counting = true;
        list.pending.active = half;
        const auto before = launches;
        {
            nvfp4::EvaluationScope evaluation(commands, true);
            Check(NrFfnV2::Fail(s, list, commands, nullptr, 0, "injected pair failure") == NVAPI_ERROR, "FFN failure was hidden");
            Check(evaluation.failed && !list.pending.active && launches == before && s.enabled && !s.broken && !s.failed,
                  "FFN failure ran fallback work or permanently disabled healthy models");
            // A saved Swin prefix must not be replayed during failed-evaluation cleanup.
            NrSwin4::S().lists[commands].level.saved = 1;
            NrNet4::S().lists[commands] = {};
            NrFfnV2::EndEvaluation(commands);
            NrSwin4::EndEvaluation(commands);
            NrNet4::EndEvaluation(commands);
        }
        Check(s.lists.empty() && NrSwin4::S().lists.empty() && NrNet4::S().lists.empty() && launches == before,
              "failed evaluation cleanup replayed work or retained list state");
    }
    NrFfnV2::ModelWeights weights;
    s.passSet = 10;
    bool rejected = false;
    try { NrFfnV2::SetAt(s, weights); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "missing numbered FFN set silently used another model");
    weights.setAt[10] = 512;
    Check(NrFfnV2::SetAt(s, weights) == 512, "valid FFN set was refused");
    s.passSet = 1;
    weights.trainedIsFirst = true;
    Check(NrFfnV2::SetAt(s, weights) == 0, "trained-only FFN records were not selected");
    weights.smallSplit = 2; weights.smallMaxTokens = 4096; weights.smallMinSet = 1;
    Check(!NrFfnV2::SmallContract(weights, 128, 1) && NrFfnV2::SmallContract(weights, 128, 10),
          "numbered-only small-contract gate changed for trained records");
    const bool paused = s.paused;
    s.paused = false;
    NrFfnV2::ListState retired;
    retired.counting = true;
    retired.launches = 20;
    Check(!NrFfnV2::CanReplace(s, retired) && s.notice.find("20 launches") != std::string::npos,
          "retired launch sequence was still recognised");
    s.paused = paused;
    std::cout << "PASS FFN pre/half-pair failure, no cleanup replay and strict weight selection\n";
}

void ModelWorkChecks() {
    using namespace DlssNr::Nvfp4;
    auto& swin = NrSwin4::S();
    auto& net = NrNet4::S();
    auto& ffn = NrFfnV2::S();
    swin.enabled = swin.active = true;
    net.manifest[NrNet4::Split].loaded = true;
    ffn.failed = false;
    gSetMissing.clear();
    gEnableProblem.clear();
    gBefore = Read();
    ++swin.replaced;
    ++net.replaced[NrNet4::Split];
    ++ffn.pairs;
    Check(OursRan(), "structured work counters rejected a complete model");
    ++swin.ioPassed;
    Check(!OursRan(), "structured work counters hid runtime weights in a fused block");
    --swin.ioPassed;
    ++net.passed[NrNet4::Split];
    Check(!OursRan(), "structured work counters hid a network launch without replacement");
    --net.passed[NrNet4::Split];
    ++ffn.faults;
    Check(!OursRan(), "structured work counters hid a feed-forward failure");
    --ffn.faults;
    ffn.failed = true;
    Check(!OursRan(), "half-pair failure guard was removed");
    ffn.failed = false;
    swin.active = false;
    Check(!OursRan(), "inactive fused layer was accepted");
    swin.active = true;
    gBefore = Read();
    ++swin.levelReplaced[0];
    ++net.replaced[NrNet4::Split];
    ++ffn.pairs;
    Check(OursRan(), "fused-level work was lost when replacing status parsing");
    gBefore = Read();
    Check(!OursRan(), "a pass with no new work was accepted");
    std::cout << "PASS direct work counters retain missing-work, mixed-weight and failure checks\n";
}

void RemovedAllocator() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12Device5> removable;
    ComPtr<ID3D12CommandQueue> queue;
    Hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    Hr(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    Hr(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    Hr(device.As(&removable));
    D3D12_COMMAND_QUEUE_DESC desc{};
    Hr(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
    auto side = uplift::bridge::D3D12Side::OnGameQueue(queue.Get());
    Check(side && side->SlotFree(), "healthy allocator was refused");
    auto* commands = side->BeginList();
    Check(commands != nullptr, "healthy command list was refused");
    auto& swin = NrSwin4::S();
    const auto previousLaunch = swin.launch;
    swin.launch = &Driver;
    swin.lists[commands].level.saved = 1;
    launchResult = NVAPI_ERROR;
    {
        nvfp4::EvaluationScope evaluation(commands, true);
        NrSwin4::EndEvaluation(commands);
        Check(evaluation.failed && !evaluation.failure.empty(), "cleanup kernel failure was not propagated to the evaluation");
    }
    swin.launch = previousLaunch;
    launchResult = NVAPI_OK;
    Check(swin.lists.empty(), "cleanup kernel failure retained command-list state");
    std::cout << "PASS cleanup kernel failure rejects the evaluation and releases list state\n";
    side->CloseList();
    removable->RemoveDevice();
    Check(side->Progress()->GetCompletedValue() == UINT64_MAX, "test device did not report removal");
    Check(!side->SlotFree() && !side->BeginList(), "removed device allocator was reused");
    std::cout << "PASS removed WARP device refuses allocator/list reuse\n";
}
void Fp8Assets(const std::filesystem::path& folder) {
    // A minimal valid manifest: one launch that reads a 512-aligned record.
    std::filesystem::create_directories(folder);
    const auto write = [](const std::filesystem::path& path, const std::string& text) {
        std::ofstream file(path, std::ios::binary);
        file.write(text.data(), std::streamsize(text.size()));
    };
    write(folder / "fp8_set1.bin", std::string(1024, '\0'));
    write(folder / "fp8_set1.txt",
          "evaluation 2\n"
          "launch 1 name cc_tinlayout_fused_swin_1h_32_1_fp8 params 88 record 16 offset 0 bytes 512\n");
    // A record that is not 512-aligned is refused when the set is read, and says so by name.
    write(folder / "fp8_set2.bin", std::string(1024, '\0'));
    write(folder / "fp8_set2.txt",
          "evaluation 2\n"
          "launch 1 name cc_tinlayout_fused_swin_1h_32_1_fp8 params 88 record 16 offset 100 bytes 512\n");
    NrFp8::Enable({folder});
    std::string missing;
    Check(NrFp8::SetComplete(1, missing), "a complete FP8 set was refused");
    Check(!NrFp8::SetComplete(2, missing) && missing.find("512-aligned") != std::string::npos,
          "a misaligned FP8 record was accepted");
    Check(!NrFp8::SetComplete(3, missing) && missing.find("fp8_set3") != std::string::npos,
          "an absent FP8 set was accepted or left unnamed");
    std::cout << "PASS FP8 manifest validation and missing asset diagnostics\n";
}
} // namespace

int main() {
    try {
        DlssNr::Nvfp4::SetLog([](const char*) {});
        HookLifetime();
        const auto fixtures = std::filesystem::path("build") / "nr-failure-fixtures" /
                              (std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
        using Microsoft::WRL::ComPtr;
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        Hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        Hr(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        Hr(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        Hr(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        Hr(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
        auto* commands = list.Get();
        ModelAssets(fixtures / "models", device.Get());
        Fp8Assets(fixtures / "fp8");
        ModelAdmission(fixtures, commands);
        LaunchBoundary(commands);
        ModelSelection(commands);
        FourBitFailure(commands);
        ModelWorkChecks();
        Hr(list->Close());
        DlssNr::Nvfp4::Release(device.Get());
        ComPtr<ID3D12InfoQueue> messages;
        if (SUCCEEDED(device.As(&messages))) {
            for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
                SIZE_T bytes = 0;
                Hr(messages->GetMessage(i, nullptr, &bytes));
                std::vector<unsigned char> storage(bytes);
                auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
                Hr(messages->GetMessage(i, message, &bytes));
                Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION,
                      message->pDescription);
            }
            std::cout << "PASS D3D12 debug layer: no upload state or resource lifetime errors\n";
        }
        RemovedAllocator();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
