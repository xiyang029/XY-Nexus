#pragma once
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ImDreamt
// Route A, adapted from MFGAdaUnlock-RenoDx (MIT): force_fg.hpp/framecount.hpp.
#include <Windows.h>
#include <sl.h>
#include <sl_dlss_g.h>
#include <filesystem>
#include <string>
#include <vector>
#include <chrono>

struct IDXGISwapChain;
struct IDXGIFactory;
struct IUnknown;
struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct NVSDK_NGX_Parameter;
namespace nexus::ngx_hooks { struct DlssFrame; }

namespace nexus::fg_host {
enum class Decision { OFF, UNKNOWN_ABI, UNSUPPORTED_API, EMPTY_FEATURES, NO_SR, ADDED };
struct Plan {
  Decision decision = Decision::OFF;
  bool game_fg = false;  // Native DLSS-G is in the load list; this is capability, not current mode.
  std::vector<sl::Feature> features;
};
Plan PlanFeatures(const sl::Preferences& preferences, bool enabled);
void Configure(bool enabled, const std::filesystem::path& addon_directory);
// Outside the loader lock, before swapchain creation. Never takes over initialized game SL.
void PrepareHost();
bool Hosting();
// Returns an owned factory proxy only for the NGX-only host. Device binding is deferred
// until the actual presentation queue is known (never inside ReShade init_device).
IDXGIFactory* HostFactory(IDXGIFactory* factory, IUnknown* queue);
bool GameOwnsFrameGeneration();
// True while the supplemental route can own an NGX FG feature (including native SL hosts).
bool AddedFrameGeneration();
// Optional entry points let the regression exercise rollback without initializing GPU plugins.
struct Runtime {
  PFun_slShutdown* shutdown = nullptr;
  PFun_slGetFeatureFunction* get_feature = nullptr;
  PFun_slGetNewFrameToken* get_token = nullptr;
  PFun_slSetConstants* set_constants = nullptr;
  using LegacyTag = decltype(&slSetTag);
  LegacyTag set_tag = nullptr;
  PFun_slSetTagForFrame* set_tag_for_frame = nullptr;
};
sl::Result Init(PFun_slInit* real, HMODULE interposer, const sl::Preferences& preferences, uint64_t sdk_version,
                const Runtime* runtime = nullptr);
// ReShade's primary Present is evidence only; activation still runs at the outer Streamline Present.
void ObservePrimaryPresent(bool diagnostics = false);
// Successful D3D12 main-upscaler calls that bypass Streamline. Reads the game's
// camera matrices and copies depth, MVs and compatible HUD-less output on the same list.
void NgxEvaluate(ID3D12GraphicsCommandList* list, const ngx_hooks::DlssFrame& frame,
                 const NVSDK_NGX_Parameter& parameters);
// A null token denotes legacy global resource tagging.
void ObserveTags(const sl::FrameToken* token, const sl::ViewportHandle& viewport, const sl::ResourceTag* tags, uint32_t count,
                 sl::CommandBuffer* commands = nullptr);
sl::Result Evaluate(PFun_slEvaluateFeature* real, sl::Feature feature, const sl::FrameToken& token,
                    const sl::BaseStructure** inputs, uint32_t count, sl::CommandBuffer* command_buffer);
void ForgetDevice(ID3D12Device* device);
// Null denotes destruction of ReShade's selected primary (which may wrap the proxy).
void ForgetSwapchain(IDXGISwapChain* chain = nullptr);
void NewToken(const uint32_t* explicit_index);
void ObserveFunction(sl::Feature feature, const char* name, void*& function);
// Serialize game submissions with host presentation; only accepted modes change ownership.
sl::Result GameFgOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options,
                         PFun_slDLSSGSetOptions* submit);
void ObserveGameFgOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options, sl::Result result);
// Shares the panel's detector before host activation; stable inactive evidence replaces a missing Off packet.
void ObserveFrameGeneration(bool active, bool reliable,
                            std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
void Shutdown();
// Only the outermost, non-test Streamline proxy Present calls these.
bool BeforePresent(IDXGISwapChain* chain);
void AfterPresent(bool marked, HRESULT result = S_OK, UINT flags = 0);
// CPU timings only: Present includes provider/driver waits, not a GPU duration.
void PresentTiming(double before_ms, double present_ms, double after_ms, UINT interval, UINT flags);
void BeforeResize(IDXGISwapChain* chain = nullptr);
std::string Status();
}  // namespace nexus::fg_host
