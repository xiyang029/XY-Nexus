#include "fg_host/streamline_sr.hpp"
#include "addon/sl_fg_hooks.hpp"
#include "nr/log.hpp"
#include <sl_reflex.h>
#include <iostream>
#include "testing/check.hpp"

namespace {
using nexus::testing::Check;
unsigned calls = 0;
bool expect_added = false;
bool fail_added = false, cleanup_ok = true;
unsigned cleanup_calls = 0;
sl::PreferenceFlags expected_flags{};
const sl::Feature* native_features = nullptr;
sl::Result CaptureNative(const sl::Preferences& p, uint64_t) {
  Check(p.featuresToLoad == native_features && p.numFeaturesToLoad == 2,
        "native feature list was modified");
  return sl::Result::eOk;
}
sl::Result AcceptOptions(const sl::ViewportHandle&, const sl::DLSSGOptions&) { return sl::Result::eOk; }
sl::Result Cleanup() {
  ++cleanup_calls;
  return cleanup_ok ? sl::Result::eOk : sl::Result::eErrorNotInitialized;
}
sl::Result Capture(const sl::Preferences& p, uint64_t) {
  ++calls;
  const auto has = [&](sl::Feature f) {
    for (uint32_t i = 0; i < p.numFeaturesToLoad; ++i) if (p.featuresToLoad[i] == f) return true;
    return false;
  };
  Check(has(sl::kFeatureDLSS_G) == expect_added, "incorrect feature list reached slInit");
  Check(p.flags == expected_flags, "tagging mode or preferences flags changed");
  if (expect_added) Check(has(sl::kFeatureReflex) && has(sl::kFeaturePCL), "missing Reflex/PCL");
  if (expect_added && fail_added) {
    expect_added = false;
    return sl::Result::eErrorFeatureMissing;
  }
  return sl::Result::eOk;
}
}
int wmain(int argc, wchar_t** argv) {
  try {
    using namespace nexus::fg_host;
    sl::Preferences p{};
    const sl::Feature sr[] = {sl::kFeatureDLSS};
    p.featuresToLoad = sr; p.numFeaturesToLoad = 1;
    Check(PlanFeatures(p, false).decision == Decision::OFF, "disabled decision");
    const auto plan = PlanFeatures(p, true);
    Check(plan.decision == Decision::ADDED && plan.features.size() == 4, "SR-only expansion");
    Check(p.numFeaturesToLoad == 1 && p.featuresToLoad == sr, "caller preferences mutated");
    const sl::Feature rr[] = {sl::kFeatureDLSS_RR};
    p.featuresToLoad = rr;
    Check(PlanFeatures(p, true).decision == Decision::ADDED, "RR-only feature list rejected");
    p.featuresToLoad = sr;
    p.renderAPI = sl::RenderAPI::eVulkan;
    Check(PlanFeatures(p, true).decision == Decision::UNSUPPORTED_API, "Vulkan entered the DX12-only route");
    p.renderAPI = sl::RenderAPI::eD3D11;
    Check(PlanFeatures(p, true).decision == Decision::UNSUPPORTED_API, "D3D11 entered the DX12-only route");
    p.renderAPI = sl::RenderAPI::eD3D12;
    const sl::Feature native[] = {sl::kFeatureDLSS, sl::kFeatureDLSS_G};
    p.featuresToLoad = native; p.numFeaturesToLoad = 2;
    const auto native_plan = PlanFeatures(p, true);
    Check(native_plan.game_fg && native_plan.decision == Decision::OFF && native_plan.features.empty(), "native FG capability not detected");
    Check(PlanFeatures(p, false).game_fg, "disabled policy lost native FG capability");
    native_features = native;
    Runtime native_runtime{};
    Configure(false, {});
    Check(Init(&CaptureNative, nullptr, p, sl::kSDKVersion, &native_runtime) == sl::Result::eOk,
          "native initialization failed");
    Check(!GameOwnsFrameGeneration() && Status() == "waiting for the game's current FG mode",
          "loading native FG was treated as an enabled mode");
    Check(!AddedFrameGeneration(), "unresolved game FG allowed provider adoption");
    unsigned timing_logs = 0;
    nexus::nr::SetLogSink([](nexus::nr::LogLevel, std::string_view line, void* user) {
      if (line.starts_with("FG CPU timing:") || line.starts_with("Add frame generation callbacks:")) ++*static_cast<unsigned*>(user);
    }, &timing_logs, nexus::nr::LogLevel::INFO);
    for (unsigned present = 0; present < 2400; ++present) {
      PresentTiming(.01, .5, .01, 0, 0x200);
      ObservePrimaryPresent();
    }
    nexus::nr::SetLogSink(nullptr, nullptr, nexus::nr::LogLevel::INFO);
    Check(timing_logs == 0, "inactive FG emitted recurring timing diagnostics");
    sl::DLSSGOptions options{};
    options.mode = sl::DLSSGMode::eOn;
    GameFgOptions(sl::ViewportHandle{0}, options, &AcceptOptions);
    Check(GameOwnsFrameGeneration(), "native On was not observed with addon switch off");
    options.mode = sl::DLSSGMode::eOff;
    GameFgOptions(sl::ViewportHandle{0}, options, &AcceptOptions);
    Check(!AddedFrameGeneration(), "disabled route allowed provider adoption after native Off");
    Configure(true, {});
    Check(AddedFrameGeneration() && !GameOwnsFrameGeneration() && Status().find("DLSS-G, Reflex and PCL added") == 0,
          "native Off did not preserve the loaded route for live enabling");
    Shutdown();
    p.featuresToLoad = nullptr; p.numFeaturesToLoad = 0;
    Check(PlanFeatures(p, true).decision == Decision::EMPTY_FEATURES, "empty list must pass through");
    const sl::Feature other[] = {sl::kFeatureReflex};
    p.featuresToLoad = other; p.numFeaturesToLoad = 1;
    Check(PlanFeatures(p, true).decision == Decision::NO_SR, "non-SR decision");
    p.featuresToLoad = sr; p.structVersion = 99;
    Check(PlanFeatures(p, true).decision == Decision::UNKNOWN_ABI, "unknown ABI decision");
    p.structVersion = 1;
    p.next = reinterpret_cast<sl::BaseStructure*>(1);
    Check(PlanFeatures(p, true).decision == Decision::UNKNOWN_ABI, "extensions must pass through");
    p.next = nullptr;
    if (argc > 1) {
      const std::filesystem::path dlls(argv[1]);
      HMODULE interposer = LoadLibraryExW((dlls / L"sl.interposer.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
      Check(interposer != nullptr, "provided interposer did not load");
      wchar_t executable[32768]{}; GetModuleFileNameW(nullptr, executable, 32768);
      const auto workspace = std::filesystem::path(executable).parent_path() / L"route-a-regression";
      const auto local_plugins = workspace / L"Streamline";
      std::filesystem::create_directories(local_plugins);
      std::filesystem::copy_file(dlls / L"sl.dlss_g.dll", local_plugins / L"sl.dlss_g.dll", std::filesystem::copy_options::overwrite_existing);
      Configure(true, workspace);
      expected_flags = p.flags;
      expect_added = true;
      Check(Init(&Capture, interposer, p, sl::kSDKVersion) == sl::Result::eOk, "matching plugin init");
      Check(calls == 1 && p.numFeaturesToLoad == 1, "init forwarding count/mutation");
      Configure(false, workspace);
      Check(Status() == "off", "live disable status");
      Configure(true, workspace);
      Check(Status().find("DLSS-G, Reflex and PCL added") == 0, "live re-enable lost loaded route");
      Shutdown();
      Runtime functions{};
      functions.shutdown = &Cleanup;
      const unsigned before = calls;
      fail_added = true;
      expect_added = true;
      Check(Init(&Capture, interposer, p, sl::kSDKVersion, &functions) == sl::Result::eOk, "failed extension did not restore original SR");
      Check(calls == before + 2 && cleanup_calls == 1, "rollback did not clean up exactly once before original init");
      Check(Status() == "added FG unavailable; original SR initialization restored", "rollback status missing");
      Shutdown();
      cleanup_ok = false;
      expect_added = true;
      const unsigned failed_before = calls;
      Check(Init(&Capture, interposer, p, sl::kSDKVersion, &functions) == sl::Result::eErrorFeatureMissing, "unclean partial initialization was retried");
      Check(calls == failed_before + 1 && cleanup_calls == 2, "cleanup refusal still retried slInit");
      Shutdown();
      fail_added = false;
      cleanup_ok = true;
      p.flags = sl::PreferenceFlags::eUseFrameBasedResourceTagging;
      expected_flags = p.flags;
      expect_added = true;
      Check(Init(&Capture, interposer, p, sl::kSDKVersion, &functions) == sl::Result::eOk, "frame-based tagging preferences changed");
      Shutdown();
      std::filesystem::remove(local_plugins / L"sl.dlss_g.dll");
      Configure(true, workspace);
      expect_added = false;
      const unsigned missing_before = calls;
      Check(Init(&Capture, interposer, p, sl::kSDKVersion) == sl::Result::eOk && calls == missing_before + 1, "missing plugin must retain SR");
      Shutdown();
      FreeLibrary(interposer);
    }
    std::cout << "Route A regression passed\n";
    return 0;
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
