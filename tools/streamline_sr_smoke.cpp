// Real Streamline Route A fixture. The application asks for SR only and never
// calls slDLSSGSetOptions in SR-only modes; native-fg explicitly submits game Off.
#include "fg_host/streamline_sr.hpp"
#include "addon/streamline_present.hpp"
#include "addon/sl_fg_hooks.hpp"
#include "native_nr_test_gpu.hpp"
#include <sl_reflex.h>
#include <sl_dlss.h>
#include <sl_dlss_g.h>
#include <DirectXMath.h>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <algorithm>
#include <atomic>
#include "ngx_hooks/dlss_capture.hpp"
#include "nvsdk_ngx_defs_dlssd.h"
#include "addon/ngx_bridge.hpp"
#include "xmx/hook.hpp"
#include "xmx/host.hpp"
#include "nr/log.hpp"

using namespace nexus;
using namespace nexus::native_nr_test;
namespace {
struct SmokeRouting final : addon::NgxRouting {
  ngx_hooks::SrOverrides DlssPresetOverrides() override { return {}; }
  ngx_hooks::SrOverrides RrPresetOverrides() override { return {}; }
  std::optional<nr::Controls> NativeNrParameterOverrides() override { return {}; }
  bool BeforeNativeNrEvaluate(ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override { return false; }
  void OnNativeNrEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override {}
  const void* DeviceOf(ID3D12GraphicsCommandList*) override { return nullptr; }
  nr::Size SwapchainSize(const void*) override { return {}; }
  bool IsOwnCode(const void*) override { return false; }
  void OnMainEvaluate(const void*, ID3D12GraphicsCommandList*, const ngx_hooks::DlssFrame&) override {}
};
uint32_t observed_fallback_tags = 0;
std::atomic<uint32_t> hud_capture_reports{0};
bool verbose_log = false;
void ObserveTags(const sl::ViewportHandle*, const sl::ResourceTag* tags, uint32_t count, void*) {
  for (uint32_t i = 0; i < count; ++i) observed_fallback_tags += tags[i].type == sl::kBufferTypeHUDLessColor;
}
void ObserveFrameTags(const sl::FrameToken*, const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* buffer) {
  ObserveTags(viewport, tags, count, buffer);
}
template<class T> T Load(HMODULE dll, const char* name) {
  const auto result = reinterpret_cast<T>(GetProcAddress(dll, name));
  Check(result != nullptr, name); return result;
}
void Sl(sl::Result result, const char* name) {
  if (result != sl::Result::eOk) throw std::runtime_error(std::string(name) + ": " + std::to_string(static_cast<int>(result)));
}
void Message(sl::LogType type, const char* message) {
  if (type != sl::LogType::eInfo) std::cerr << "SL " << message;
}
LRESULT CALLBACK WindowProc(HWND w, UINT m, WPARAM a, LPARAM b) { return DefWindowProcW(w, m, a, b); }
void Focus(HWND window) {
  const DWORD current = GetCurrentThreadId();
  const DWORD foreground = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
  const bool attached = foreground && foreground != current && AttachThreadInput(current, foreground, TRUE);
  BringWindowToTop(window); SetForegroundWindow(window); SetActiveWindow(window); SetFocus(window);
  if (attached) AttachThreadInput(current, foreground, FALSE);
}
}
int wmain(int argc, wchar_t** argv) {
  try {
    std::cout << std::unitbuf;
    Check(argc > 1, "pass the Streamline DLL directory");
    const auto dlls = std::filesystem::absolute(argv[1]);
    const std::wstring_view mode = argc > 2 ? argv[2] : L"synthetic";
    const bool recreate = mode == L"recreate";
    const bool late_xmx = mode == L"ngx-host-xmx-late";
    const bool hosted_xmx = mode == L"ngx-host-xmx" || late_xmx || mode == L"ngx-host-xmx-pause";
    const bool input_gap = mode == L"constants-gap" || mode == L"ngx-host-xmx-pause";
    const bool use_xmx = mode == L"xmx" || hosted_xmx;
    verbose_log = use_xmx;
    nr::SetLogSink([](nr::LogLevel, std::string_view line, void*) {
      if (line == "Add frame generation: SR output copied and tagged HUD-less for DLSS-G" ||
          line == "Add frame generation: NGX output copied and tagged HUD-less for DLSS-G")
        hud_capture_reports.fetch_add(1, std::memory_order_relaxed);
      if (verbose_log) std::cout << line << '\n';
    }, nullptr, nr::LogLevel::INFO);
    SmokeRouting routing;
    addon::NgxBridge bridge(routing);
    ngx_hooks::HookInstaller hooks;
    if (use_xmx) {
      for (const auto* name : {L"libxess_fg.dll", L"libxell.dll"}) {
        const auto target = xmx::AddonDirectory() / name;
        if (!std::filesystem::exists(target)) std::filesystem::copy_file(dlls.parent_path() / name, target);
      }
      xmx::SetEnabled(true);
      addon::slfg::SetXmxMode(true);
      std::string error;
      Check(hooks.Start(&bridge, &error), error.c_str());
    }
    const bool partial = mode == L"partial-reflex";
    const bool native_off = mode == L"reflex-off";
    const bool no_fg_options = mode == L"native-fg-no-options";
    const bool host = mode == L"ngx-host" || mode == L"ngx-host-sr" || hosted_xmx;
    const bool ngx_sr = mode == L"ngx-sr" || mode == L"ngx-host-sr";
    const bool ngx_ahead = mode == L"ngx-ahead";
    const bool ngx_bridge = mode == L"ngx-bridge" || ngx_ahead || host || ngx_sr;
    const bool native_fg = mode == L"native-fg" || no_fg_options;
    const bool native_reflex = mode == L"native-reflex" || partial || native_off;
    const bool late_interposer = mode == L"late-interposer";
    const bool actual_addon = mode == L"actual-addon" || late_interposer;
    const bool legacy = mode == L"legacy-tags";
    const bool implicit = mode == L"implicit-tokens";
    HMODULE interposer = late_interposer || host ? nullptr : LoadLibraryExW((dlls / L"sl.interposer.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    Check(late_interposer || host || interposer != nullptr, "loading sl.interposer.dll");
    // Normal hooks also cover an address cached before StartEarly. The loader-safe
    // addon bootstrap covers imports and lookups made after its early load.
    auto init = interposer ? Load<PFun_slInit*>(interposer, "slInit") : nullptr;
    const auto original_init = init;
    wchar_t exe[32768]{}; GetModuleFileNameW(nullptr, exe, 32768);
    const auto logs = std::filesystem::path(exe).parent_path() / L"route-a-smoke";
    std::filesystem::create_directories(logs);
    if (actual_addon) {
      const auto fixture = logs / L"addon-fixture";
      std::filesystem::create_directories(fixture);
      const auto binary = std::filesystem::path(exe).parent_path() / L"XY-Nexus.addon64";
      std::filesystem::copy_file(binary, fixture / binary.filename(), std::filesystem::copy_options::overwrite_existing);
      std::ofstream ini(fixture / L"ReShade.ini");
      ini << "[Nexus]\nAddFrameGeneration=1\n"; ini.close();
      Check(LoadLibraryW((fixture / binary.filename()).c_str()) != nullptr, "loading actual addon early");
      if (late_interposer) {
        interposer = LoadLibraryExW((dlls / L"sl.interposer.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        Check(interposer != nullptr, "loading late sl.interposer.dll");
      }
      init = Load<PFun_slInit*>(interposer, "slInit");
      Check(init != original_init, "loader-safe bootstrap did not intercept slInit lookup");
    } else {
      if (mode == L"feature-first") addon::slfg::EnsureSlFgHooks();
      fg_host::Configure(true, logs);
      addon::slfg::SetForceMultiplier(2);
      Check(addon::streamline::StartEarly(GetModuleHandleW(nullptr)), "early interception");
      Check(addon::streamline::Installed() && !addon::streamline::PresentationStarted(), "feature hooks claimed presentation callbacks");
      Check(addon::streamline::Start(GetModuleHandleW(nullptr), {.hud_tags = &ObserveTags, .hud_tags_for_frame = &ObserveFrameTags}), "tag observation");
      if (host) {
        fg_host::Configure(true, dlls.parent_path());
        fg_host::PrepareHost();
        interposer = GetModuleHandleW(L"sl.interposer.dll");
        Check(interposer != nullptr, "NGX-only host did not load Streamline");
        init = Load<PFun_slInit*>(interposer, "slInit");
        Check(addon::streamline::Start(GetModuleHandleW(nullptr), {.dxgi_present = +[](IDXGISwapChain*, UINT, const DXGI_PRESENT_PARAMETERS*) {}}), "host DXGI observation");
        Check(addon::streamline::PresentationStarted(), "normal Start failed after early feature hooks");
      }
    }
    const auto shutdown = Load<PFun_slShutdown*>(interposer, "slShutdown");
    const auto set_device = Load<PFun_slSetD3DDevice*>(interposer, "slSetD3DDevice");
    const auto upgrade = Load<PFun_slUpgradeInterface*>(interposer, "slUpgradeInterface");
    const auto token_fn = Load<PFun_slGetNewFrameToken*>(interposer, "slGetNewFrameToken");
    const auto constants_fn = Load<PFun_slSetConstants*>(interposer, "slSetConstants");
    const auto tags_fn = Load<PFun_slSetTagForFrame*>(interposer, "slSetTagForFrame");
    const auto legacy_tags_fn = Load<fg_host::Runtime::LegacyTag>(interposer, "slSetTag");
    const auto evaluate_fn = Load<PFun_slEvaluateFeature*>(interposer, "slEvaluateFeature");
    const auto feature_fn = Load<PFun_slGetFeatureFunction*>(interposer, "slGetFeatureFunction");
    const sl::Feature features[] = {sl::kFeatureDLSS};
    const sl::Feature native_features[] = {sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    const auto dll_text = dlls.wstring(), log_text = logs.wstring();
    const wchar_t* paths[] = {dll_text.c_str()};
    sl::Preferences preferences{};
    preferences.featuresToLoad = features; preferences.numFeaturesToLoad = 1;
    if (native_fg) { preferences.featuresToLoad = native_features; preferences.numFeaturesToLoad = 4; }
    preferences.pathsToPlugins = paths; preferences.numPathsToPlugins = 1;
    preferences.pathToLogsAndData = log_text.c_str();
    preferences.logMessageCallback = Message;
    preferences.flags = sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eDisableCLStateTracking;
    if (!legacy) preferences.flags = preferences.flags | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    preferences.engine = sl::EngineType::eCustom;
    preferences.engineVersion = "1.0";
    preferences.projectId = "6c4b60e1-1181-4af0-96ad-e6678c5a42c0";
    preferences.renderAPI = sl::RenderAPI::eD3D12;
    if (!host) Sl(init(preferences, sl::kSDKVersion), "SR-only slInit");
    std::cout << "Init: " << fg_host::Status() << '\n';
    std::cout << "Creating GPU\n";
    Gpu gpu(true, 30000, false);
    if (!host) Sl(set_device(gpu.device.Get()), "slSetD3DDevice");
    std::cout << "Device attached\n";
    if (no_fg_options) {
      const auto now = std::chrono::steady_clock::now();
      fg_host::ObserveFrameGeneration(false, true, now);
      fg_host::ObserveFrameGeneration(false, true, now + std::chrono::seconds(3));
      Check(!fg_host::GameOwnsFrameGeneration(), "inactive detector retained game ownership");
    } else if (native_fg) {
      Check(!fg_host::GameOwnsFrameGeneration(), "plugin loading was treated as game FG On");
      void* pointer = nullptr;
      Sl(feature_fn(sl::kFeatureDLSS_G, "slDLSSGSetOptions", pointer), "native FG options function");
      sl::DLSSGOptions options{}; options.mode = sl::DLSSGMode::eOff;
      Sl(reinterpret_cast<PFun_slDLSSGSetOptions*>(pointer)(sl::ViewportHandle{0}, options), "native FG Off");
      Check(!fg_host::GameOwnsFrameGeneration(), "native FG Off retained game ownership");
    }
    void* state_pointer = nullptr;
    PFun_slReflexSetOptions* native_options = nullptr;
    if (native_reflex) {
      void* pointer = nullptr;
      Sl(feature_fn(sl::kFeatureReflex, "slReflexSetOptions", pointer), "native Reflex function");
      native_options = reinterpret_cast<PFun_slReflexSetOptions*>(pointer);
      sl::ReflexOptions options{}; options.mode = native_off ? sl::ReflexMode::eOff : sl::ReflexMode::eLowLatency;
      Sl(native_options(options), "native Reflex options");
    }
    WNDCLASSW cls{}; cls.hInstance = GetModuleHandleW(nullptr); cls.lpfnWndProc = WindowProc; cls.lpszClassName = L"NexusRouteA";
    RegisterClassW(&cls);
    HWND window = CreateWindowW(cls.lpszClassName, L"Nexus Streamline SR-only test", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 1300, 780, nullptr, nullptr, cls.hInstance, nullptr);
    Check(window != nullptr, "test window"); ShowWindow(window, SW_SHOW);
    Focus(window);
    ComPtr<IDXGIFactory2> factory; Hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    void* factory_proxy = factory.Get();
    ComPtr<IDXGIFactory2> proxy;
    if (host) proxy = factory;
    else { Sl(upgrade(&factory_proxy), "factory upgrade"); proxy.Attach(static_cast<IDXGIFactory2*>(factory_proxy)); }
    constexpr UINT width = 1280, height = 720;
    DXGI_SWAP_CHAIN_DESC1 desc{}; desc.Width = width; desc.Height = height; desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1; desc.BufferCount = 3; desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> base; Hr(proxy->CreateSwapChainForHwnd(gpu.queue.Get(), window, &desc, nullptr, nullptr, &base));
    ComPtr<IDXGISwapChain3> chain; Hr(base.As(&chain));
    if (host) std::cout << "Host swapchain: " << fg_host::Status() << "\n";
    Sl(feature_fn(sl::kFeatureDLSS_G, "slDLSSGGetState", state_pointer), "added FG function");
    std::cout << "FG state function acquired\n";
    const auto state_fn = reinterpret_cast<PFun_slDLSSGGetState*>(state_pointer);
    std::vector<float> depth_values(size_t(width) * height, 0.5f);
    std::vector<float> motion_values(size_t(width) * height * 2, 0.f);
    auto depth = gpu.Texture(width, height, DXGI_FORMAT_R32_FLOAT, depth_values.data(), 4);
    auto motion = gpu.Texture(width, height, DXGI_FORMAT_R32G32_FLOAT, motion_values.data(), 8);
    std::vector<uint32_t> colors(size_t(width) * height, 0xff765432u);
    auto sr_input = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, colors.data(), 4);
    const auto output_state = ngx_bridge ? UAV : READ;
    auto sr_output = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, colors.data(), 4, output_state);
    void* dlss_pointer = nullptr;
    if (!host) Sl(feature_fn(sl::kFeatureDLSS, "slDLSSSetOptions", dlss_pointer), "SR options function");
    sl::DLSSOptions dlss_options{};
    dlss_options.mode = sl::DLSSMode::eDLAA;
    dlss_options.outputWidth = width; dlss_options.outputHeight = height;
    dlss_options.colorBuffersHDR = sl::Boolean::eFalse;
    dlss_options.useAutoExposure = sl::Boolean::eTrue;
    if (!host) Sl(reinterpret_cast<PFun_slDLSSSetOptions*>(dlss_pointer)(sl::ViewportHandle{0}, dlss_options), "SR DLAA options");
    gpu.Submit();
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{}; heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; heap_desc.NumDescriptors = 3;
    ComPtr<ID3D12DescriptorHeap> heap; Hr(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    const UINT stride = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    std::array<ComPtr<ID3D12Resource>, 3> buffers;
    for (UINT i = 0; i < 3; ++i) {
      Hr(chain->GetBuffer(i, IID_PPV_ARGS(&buffers[i])));
      auto handle = heap->GetCPUDescriptorHandleForHeapStart(); handle.ptr += size_t(i) * stride;
      gpu.device->CreateRenderTargetView(buffers[i].Get(), nullptr, handle);
    }
    PFun_slPCLSetMarker* native_marker = nullptr;
    if (native_reflex && !native_off) {
      void* p = nullptr; Sl(feature_fn(sl::kFeaturePCL, "slPCLSetMarker", p), "native PCL");
      native_marker = reinterpret_cast<PFun_slPCLSetMarker*>(p);
    }
    uint64_t presented = 0, good = 0, extra_batches = 0, off_extra = 0, triple_batches = 0, resized_batches = 0;
    uint32_t last_status = 0;
    ComPtr<ID3D12QueryHeap> bridge_queries;
    ComPtr<ID3D12Resource> bridge_readback;
    UINT64 bridge_frequency = 0;
    std::vector<double> bridge_gpu_ms;
    std::vector<double> present_cpu_ms, submit_cpu_ms;
    if (ngx_bridge) {
      const D3D12_QUERY_HEAP_DESC query_desc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
      Hr(gpu.device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&bridge_queries)));
      bridge_readback = gpu.Buffer(2 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK);
      Hr(gpu.queue->GetTimestampFrequency(&bridge_frequency));
    }
    for (uint32_t frame = 1; frame <= (actual_addon ? 220u : 440u); ++frame) {
      if (use_xmx && (!late_xmx || frame > 150)) hooks.Poll();
      if (use_xmx && frame == 225) {
        Check(xmx::Snapshot().generating, "added FG never reached the XMX generator");
        xmx::SetEnabled(false); addon::slfg::SetXmxMode(false);
      }
      if (use_xmx && frame == 245) { xmx::SetEnabled(true); addon::slfg::SetXmxMode(true); }
      if (frame == 221) fg_host::Configure(false, logs);
      if (frame == 241) { addon::slfg::SetForceMultiplier(3); fg_host::Configure(true, logs); }
      if (frame == 281) {
        for (auto& buffer : buffers) buffer.Reset();
        if (recreate) {
          fg_host::ForgetSwapchain(chain.Get());
          chain.Reset(); base.Reset();
          Hr(proxy->CreateSwapChainForHwnd(gpu.queue.Get(), window, &desc, nullptr, nullptr, &base));
          Hr(base.As(&chain));
        } else Hr(chain->ResizeBuffers(3, width, height, desc.Format, 0));
        for (UINT i = 0; i < 3; ++i) {
          Hr(chain->GetBuffer(i, IID_PPV_ARGS(&buffers[i])));
          auto rtv = heap->GetCPUDescriptorHandleForHeapStart(); rtv.ptr += size_t(i) * stride;
          gpu.device->CreateRenderTargetView(buffers[i].Get(), nullptr, rtv);
        }
      }
      if (GetForegroundWindow() != window) Focus(window);
      MSG msg{}; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
      sl::FrameToken* token = nullptr;
      if (!ngx_bridge) Sl(token_fn(token, implicit ? nullptr : &frame), "frame token");
      if (implicit) Check(static_cast<uint32_t>(*token) == frame, "internal token queries changed implicit frame counting");
      if (native_marker) Sl(native_marker(sl::PCLMarker::eSimulationStart, *token), "simulation start");
      const UINT index = chain->GetCurrentBackBufferIndex();
      auto handle = heap->GetCPUDescriptorHandleForHeapStart(); handle.ptr += size_t(index) * stride;
      Barrier(gpu.list.Get(), buffers[index].Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
      const float color[] = {float(frame % 60) / 60.f, .15f, .35f, 1.f};
      gpu.list->ClearRenderTargetView(handle, color, 0, nullptr);
      Barrier(gpu.list.Get(), buffers[index].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
      sl::Resource depth_resource{sl::ResourceType::eTex2d, depth.Get(), nullptr, nullptr, READ};
      sl::Resource motion_resource{sl::ResourceType::eTex2d, motion.Get(), nullptr, nullptr, READ};
      sl::Extent extent{0, 0, width, height};
      sl::Resource input_resource{sl::ResourceType::eTex2d, sr_input.Get(), READ};
      sl::Resource output_resource{sl::ResourceType::eTex2d, sr_output.Get(), READ};
      const sl::ResourceTag tags[] = {
        {&input_resource, sl::kBufferTypeScalingInputColor, sl::eValidUntilEvaluate, &extent},
        {&output_resource, sl::kBufferTypeScalingOutputColor, sl::eValidUntilEvaluate, &extent},
        {&depth_resource, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &extent},
        {&motion_resource, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &extent}};
      if (!ngx_bridge) {
        if (legacy) Sl(legacy_tags_fn(sl::ViewportHandle{0}, tags, 4, reinterpret_cast<sl::CommandBuffer*>(gpu.list.Get())), "legacy input tags");
        else Sl(tags_fn(*token, sl::ViewportHandle{0}, tags, 4, reinterpret_cast<sl::CommandBuffer*>(gpu.list.Get())), "input tags");
      }
      sl::Constants c{};
      DirectX::XMFLOAT4X4 proj{}, inv{}, identity{};
      const auto matrix = DirectX::XMMatrixPerspectiveFovLH(1.0471976f, float(width)/height, .1f, 1000.f);
      DirectX::XMStoreFloat4x4(&proj, matrix); DirectX::XMStoreFloat4x4(&inv, DirectX::XMMatrixInverse(nullptr, matrix));
      DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
      std::memcpy(&c.cameraViewToClip, &proj, sizeof(proj)); std::memcpy(&c.clipToCameraView, &inv, sizeof(inv));
      std::memcpy(&c.clipToLensClip, &identity, sizeof(identity)); std::memcpy(&c.clipToPrevClip, &identity, sizeof(identity)); std::memcpy(&c.prevClipToClip, &identity, sizeof(identity));
      c.jitterOffset = {0, 0}; c.mvecScale = {1.f/width, 1.f/height}; c.cameraPinholeOffset = {0, 0};
      c.cameraPos = {0, 0, 0}; c.cameraUp = {0, 1, 0}; c.cameraRight = {1, 0, 0}; c.cameraFwd = {0, 0, 1};
      c.cameraNear = .1f; c.cameraFar = 1000.f; c.cameraFOV = 1.0471976f; c.cameraAspectRatio = float(width)/height;
      c.depthInverted = sl::Boolean::eFalse; c.cameraMotionIncluded = sl::Boolean::eTrue; c.motionVectors3D = sl::Boolean::eFalse;
      c.reset = frame == 1 ? sl::Boolean::eTrue : sl::Boolean::eFalse;
      if (native_marker && !partial) {
        Sl(native_marker(sl::PCLMarker::eSimulationEnd, *token), "simulation end");
        Sl(native_marker(sl::PCLMarker::eRenderSubmitStart, *token), "render start");
      }
      if (!ngx_bridge) Sl(constants_fn(c, *token, sl::ViewportHandle{0}), "constants");
      const sl::ViewportHandle viewport{0};
      const sl::BaseStructure* inputs[] = {&viewport};
      const bool evaluate = !input_gap || frame < 180 || frame >= 190;
      if (ngx_bridge) {
        gpu.list->EndQuery(bridge_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        // Model a completed direct NGX RR call: no game SL constants, tags or evaluate.
        // The real DLSS-G runtime must interpolate using only the bridge's inputs.
        Parameters parameters;
        if (!ngx_sr) {
          parameters.Set(NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX, static_cast<void*>(&identity));
          parameters.Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(&proj));
        }
        ngx_hooks::DlssFrame f; f.feature = ngx_sr ? NVSDK_NGX_Feature_SuperSampling : NVSDK_NGX_Feature_RayReconstruction; f.serial = 1;
        f.snapshot.output = f.render = {width, height}; f.reset = frame == 1;
        f.depth = depth.Get(); f.motion_vectors = motion.Get();
        f.output = sr_output.Get();
        f.output_region = f.depth_region = f.motion_region = {0, 0, width, height};
        if (evaluate) fg_host::NgxEvaluate(gpu.list.Get(), f, parameters);
        // Hold one completed render ahead of Present across the entire run.
        // Previously this caused Off/On and expensive DLSS-G reconstruction.
        if (ngx_ahead && (frame == 1 || frame == 241 || frame == 281))
          fg_host::NgxEvaluate(gpu.list.Get(), f, parameters);
        gpu.list->EndQuery(bridge_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
        gpu.list->ResolveQueryData(bridge_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, bridge_readback.Get(), 0);
      } else if (evaluate) {
        Sl(evaluate_fn(sl::kFeatureDLSS, *token, inputs, 1, reinterpret_cast<sl::CommandBuffer*>(gpu.list.Get())), "real SR evaluate");
      }
      Barrier(gpu.list.Get(), sr_output.Get(), output_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      Barrier(gpu.list.Get(), buffers[index].Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.list->CopyResource(buffers[index].Get(), sr_output.Get());
      Barrier(gpu.list.Get(), buffers[index].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
      Barrier(gpu.list.Get(), sr_output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, output_state);
      const auto submit_start = std::chrono::steady_clock::now();
      gpu.Submit();
      if (frame > 140 && frame <= 220)
        submit_cpu_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - submit_start).count());
      // Submit already waits for its fixture fence; no extra wait or signal for timing.
      if (ngx_bridge && frame > 140 && frame <= 220) {
        const D3D12_RANGE range{0, 2 * sizeof(UINT64)};
        void* mapped = nullptr;
        Hr(bridge_readback->Map(0, &range, &mapped));
        UINT64 ticks[2]; std::memcpy(ticks, mapped, sizeof(ticks));
        const D3D12_RANGE written{0, 0}; bridge_readback->Unmap(0, &written);
        Check(bridge_frequency && ticks[1] >= ticks[0], "invalid bridge GPU timestamps");
        bridge_gpu_ms.push_back(double(ticks[1] - ticks[0]) * 1000.0 / bridge_frequency);
      }
      if (native_marker && !partial) {
        Sl(native_marker(sl::PCLMarker::eRenderSubmitEnd, *token), "render end");
        Sl(native_marker(sl::PCLMarker::ePresentStart, *token), "present start");
      }
      const auto present_start = std::chrono::steady_clock::now();
      Hr(chain->Present(0, 0));
      if (frame > 140 && frame <= 220)
        present_cpu_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - present_start).count());
      if (native_marker && !partial) Sl(native_marker(sl::PCLMarker::ePresentEnd, *token), "present end");
      if (!actual_addon && frame == 10) Check(addon::streamline::Mode() == addon::streamline::FgMode::ON, "valid upscale frames did not activate FG promptly");
      if (!actual_addon && (frame == 220 || frame == 280)) Check(addon::streamline::Mode() == addon::streamline::FgMode::ON, "FG mode observation lost the provider address");
      if (!actual_addon && frame == 240) Check(addon::streamline::Mode() == addon::streamline::FgMode::OFF, "FG Off mode was not observed");
      sl::DLSSGState state{}; Sl(state_fn(sl::ViewportHandle{0}, state, nullptr), "FG state");
      last_status = static_cast<uint32_t>(state.status);
      if (input_gap && frame == 189) {
        Check(addon::streamline::Mode() == addon::streamline::FgMode::OFF, "missing SR inputs never paused FG");
        Check(fg_host::Status().find("paused: no valid upscale inputs") != std::string::npos, "input pause reason lost");
      }
      if (input_gap && frame == 205) Check(addon::streamline::Mode() == addon::streamline::FgMode::ON, "FG did not resume after input gap");
      if (frame > 140 && frame <= 220) {
        presented += state.numFramesActuallyPresented;
        good += last_status == 0;
        extra_batches += state.numFramesActuallyPresented > 1;
      }
      if (frame > 225 && frame <= 240) off_extra += state.numFramesActuallyPresented > 1;
      if (frame > 250 && frame <= 280) triple_batches += state.numFramesActuallyPresented == 3;
      if (frame > 340) resized_batches += state.numFramesActuallyPresented == 3;
      // Leave presentation headroom for three frames per render; saturating the
      // display makes the driver's metering drop generated frames nondeterministically.
      Sleep(25);
    }
    std::cout << "Route A " << (native_reflex ? "native Reflex" : "synthetic Reflex") << ": status=" << last_status
              << " good=" << good << "/80 presented=" << presented << " extra_batches=" << extra_batches
              << " off_extra=" << off_extra << " triple_batches=" << triple_batches << " resized_batches=" << resized_batches
              << " hud_capture_reports=" << hud_capture_reports.load() << " route=" << fg_host::Status() << '\n';
    const auto report_timing = [](const char* name, std::vector<double>& values) {
      if (values.empty()) return;
      std::sort(values.begin(), values.end());
      std::cout << name << ": samples=" << values.size() << " median=" << values[values.size()/2]
          << "ms p95=" << values[values.size()*95/100] << "ms\n";
    };
    report_timing("Bridge GPU timestamps", bridge_gpu_ms);
    report_timing("Present CPU (provider/driver waits included)", present_cpu_ms);
    report_timing("Fixture submit CPU (fence wait included)", submit_cpu_ms);
    // The application never submits FG options; this catches a detached activation path.
    Check(extra_batches > 10 && good > 40, "no sustained frame generation observed");
    if (!actual_addon) Check(hud_capture_reports.load() > 0, "no HUD-less output captured from the upscaler");
    Check(observed_fallback_tags == 0, "transient fallback leaked into the game's persistent HUD observer");
    if (!actual_addon) Check(off_extra == 0 && triple_batches > 20 && resized_batches > 80, "Off/3x/resize regression");
    if (use_xmx) Check(xmx::Snapshot().generating && xmx::Snapshot().launches > 0, "XMX multi-frame/CUDA path did not resume after resize");
    fg_host::BeforeResize();
    for (auto& buffer : buffers) buffer.Reset();
    chain.Reset(); base.Reset(); proxy.Reset(); factory.Reset();
    DestroyWindow(window);
    Sl(shutdown(), "shutdown");
    ComPtr<IDXGIFactory> restarted_factory;
    if (host) {
      fg_host::Configure(true, dlls.parent_path());
      fg_host::PrepareHost();
      Check(fg_host::Hosting(), "NGX host shutdown/reinit");
      ComPtr<IDXGIFactory2> raw; Hr(CreateDXGIFactory1(IID_PPV_ARGS(&raw)));
      restarted_factory.Attach(fg_host::HostFactory(raw.Get(), gpu.queue.Get()));
      Check(restarted_factory != nullptr, "host device after reinit");
    } else {
      Sl(init(preferences, sl::kSDKVersion), "SR shutdown/reinit");
      Sl(set_device(gpu.device.Get()), "device after reinit");
    }
    void* fresh_state = nullptr;
    Sl(feature_fn(sl::kFeatureDLSS_G, "slDLSSGGetState", fresh_state), "fresh FG function after reinit");
    sl::DLSSGState restarted{};
    Sl(reinterpret_cast<PFun_slDLSSGGetState*>(fresh_state)(sl::ViewportHandle{0}, restarted, nullptr), "fresh FG state after reinit");
    Sl(shutdown(), "second shutdown");
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
