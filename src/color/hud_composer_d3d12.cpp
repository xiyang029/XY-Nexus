#include "color/hud_composer_d3d12.hpp"

#include <climits>
#include <optional>
#include <utility>

#include "color/encoding.hpp"
#include "decode_vs.h"
#include "hud_compose_ps.h"
#include "nr/log.hpp"

namespace nexus::color {
namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t SHADER_RESOURCES = 4u;  // F, N, H, A
constexpr uint32_t ROOT_CONSTANTS = 2u;    // alpha_channel, clamp_unit
constexpr uint32_t CONSTANTS_PARAMETER = 0u;
constexpr uint32_t TABLE_PARAMETER = 1u;
constexpr uint32_t ALPHA_IN_RED = 0u;
constexpr uint32_t ALPHA_IN_ALPHA = 3u;
constexpr uint32_t TRIANGLE_VERTICES = 3u;
constexpr D3D12_RESOURCE_STATES READ_IN_PASS = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

struct Transition {
  ID3D12Resource* resource;
  D3D12_RESOURCE_STATES before, after;
};

template <size_t N>
void Barriers(ID3D12GraphicsCommandList* list, const Transition (&transitions)[N]) {
  D3D12_RESOURCE_BARRIER barriers[N]{};
  UINT count = 0u;
  for (const auto& [resource, before, after] : transitions) {
    if (!resource || before == after) continue;
    auto& barrier = barriers[count++];
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  }
  if (count) list->ResourceBarrier(count, barriers);
}

bool IsSrgb(DXGI_FORMAT format) {
  return (format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
}

bool IsTypeless(DXGI_FORMAT format) {
  return (format == DXGI_FORMAT_R8G8B8A8_TYPELESS || format == DXGI_FORMAT_B8G8R8A8_TYPELESS || format == DXGI_FORMAT_R10G10B10A2_TYPELESS
          || format == DXGI_FORMAT_R16G16B16A16_TYPELESS);
}

// The format an SRV reads a resource's stored values with: its own when typed, its family's UNORM or FLOAT when typeless.
DXGI_FORMAT ReadFormat(DXGI_FORMAT format) {
  if (!IsTypeless(format)) return format;
  const std::optional<FormatInfo> info = DescribeFormat(format);
  return (info ? info->source_view_format : format);
}

// Where the opacity is: .r for single- and three-channel UI alpha, .a for UI colour and alpha, A8 and four-channel images.
uint32_t AlphaChannel(DXGI_FORMAT format, bool ui_colour) {
  if (ui_colour) return ALPHA_IN_ALPHA;
  switch (format) {
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
      return ALPHA_IN_RED;
    default:
      return ALPHA_IN_ALPHA;
  }
}

ComPtr<ID3D12Resource> MakeImage(ID3D12Device* device, const D3D12_RESOURCE_DESC& like, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                                 D3D12_RESOURCE_STATES state, const wchar_t* name) {
  D3D12_RESOURCE_DESC description = like;
  description.Format = format;
  description.Flags = flags;
  description.MipLevels = 1u;
  description.DepthOrArraySize = 1u;
  description.SampleDesc = {1u, 0u};
  description.Alignment = 0u;
  description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  ComPtr<ID3D12Resource> image;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, state, nullptr, IID_PPV_ARGS(&image)))) return nullptr;
  image->SetName(name);
  return image;
}

}  // namespace

HudComposerD3D12::~HudComposerD3D12() { Destroy(); }

bool HudComposerD3D12::Initialize(ID3D12Device* native_device, std::string* error) {
  device_ = native_device;
  const D3D12_DESCRIPTOR_RANGE range = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = SHADER_RESOURCES, .BaseShaderRegister = 0u,
                                        .OffsetInDescriptorsFromTableStart = 0u};
  D3D12_ROOT_PARAMETER parameters[2] = {};
  parameters[CONSTANTS_PARAMETER].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[CONSTANTS_PARAMETER].Constants = {.ShaderRegister = 0u, .RegisterSpace = 0u, .Num32BitValues = ROOT_CONSTANTS};
  parameters[CONSTANTS_PARAMETER].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  parameters[TABLE_PARAMETER].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[TABLE_PARAMETER].DescriptorTable = {.NumDescriptorRanges = 1u, .pDescriptorRanges = &range};
  parameters[TABLE_PARAMETER].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  const D3D12_ROOT_SIGNATURE_DESC signature = {.NumParameters = 2u, .pParameters = parameters};
  ComPtr<ID3DBlob> blob, messages;
  if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &messages))
      || FAILED(device_->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_signature_)))) {
    *error = "the HUD-less composer's root signature could not be made";
    return false;
  }
  const D3D12_DESCRIPTOR_HEAP_DESC srv = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = HUD_COMPOSER_RING_SLOTS * SHADER_RESOURCES,
                                          .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  const D3D12_DESCRIPTOR_HEAP_DESC rtv = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = HUD_COMPOSER_RING_SLOTS};
  if (FAILED(device_->CreateDescriptorHeap(&srv, IID_PPV_ARGS(&srv_heap_))) || FAILED(device_->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&rtv_heap_)))
      || FAILED(device_->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
    *error = "the HUD-less composer's descriptors or fence could not be made";
    return false;
  }
  srv_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  rtv_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  auto timer = std::make_shared<HudGpuTimingD3D12>();
  if (timer->Initialize(device_.Get(), fence_.Get())) timing_ = std::move(timer);
  else nr::Log(nr::LogLevel::WARN, "HUD GPU timing unavailable; correction continues without timestamps");
  return true;
}

void HudComposerD3D12::BeginTiming(ID3D12GraphicsCommandList* list) {
  if (timing_ && begun_)
    timing_->Begin(list, false, ring_->width, ring_->height, ring_->format);
}

void HudComposerD3D12::Timing(ID3D12GraphicsCommandList* list, HudGpuStage stage, bool end) {
  if (timing_) timing_->Stamp(list, stage, end);
}

ID3D12PipelineState* HudComposerD3D12::PipelineFor(DXGI_FORMAT target_format) {
  if (const auto found = pipelines_.find(target_format); found != pipelines_.end()) return found->second.Get();
  D3D12_GRAPHICS_PIPELINE_STATE_DESC description = {};
  description.pRootSignature = root_signature_.Get();
  description.VS = {.pShaderBytecode = g_decode_vs, .BytecodeLength = sizeof(g_decode_vs)};
  description.PS = {.pShaderBytecode = g_hud_compose_ps, .BytecodeLength = sizeof(g_hud_compose_ps)};
  description.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  description.SampleMask = UINT_MAX;
  description.RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE, .DepthClipEnable = TRUE};
  description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  description.NumRenderTargets = 1u;
  description.RTVFormats[0] = target_format;
  description.SampleDesc = {1u, 0u};
  ComPtr<ID3D12PipelineState> pipeline;
  if (FAILED(device_->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&pipeline)))) {
    nr::Logf(nr::LogLevel::WARN, "HUD-less composer: no pipeline for back-buffer format {}", static_cast<int>(target_format));
    return nullptr;
  }
  return pipelines_.emplace(target_format, std::move(pipeline)).first->second.Get();
}

bool HudComposerD3D12::EnsureRing(ID3D12Resource* back_buffer, uint64_t present_number) {
  const D3D12_RESOURCE_DESC wanted = back_buffer->GetDesc();
  const auto width = static_cast<uint32_t>(wanted.Width);
  if (ring_ && ring_->width == width && ring_->height == wanted.Height && ring_->format == wanted.Format) {
    return true;
  }
  const std::optional<FormatInfo> info = DescribeFormat(wanted.Format);
  if (!info) return false;
  if (ring_) {
    ring_->retired_at = present_number;
    retiring_.push_back(std::move(ring_));
  }
  auto ring = std::make_unique<Ring>();
  ring->width = width;
  ring->height = wanted.Height;
  ring->format = wanted.Format;
  bool made = true;
  for (Slot& slot : ring->slots) {
    slot.n = std::make_shared<Image>();
    slot.n->resource = MakeImage(device_.Get(), wanted, wanted.Format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, N_REST_STATE, L"Nexus HUD-less N");
    made = made && slot.n->resource;
  }
  ring->final_copy = MakeImage(device_.Get(), wanted, info->copy_format, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, L"Nexus HUD-less F");
  made = made && ring->final_copy;
  if (!made) {
    if (!std::exchange(allocation_warned_, true)) {
      nr::Logf(nr::LogLevel::WARN, "HUD-less composer: its images ({}x{}) could not be made; this frame skips correction and later frames retry",
               width, wanted.Height);
    }
    return false;
  }
  capture_ms_ = {};
  capture_count_ = {};
  ring_ = std::move(ring);
  allocation_warned_ = false;
  next_slot_ = 0u;
  return true;
}

ID3D12Resource* HudComposerD3D12::Begin(ID3D12GraphicsCommandList* list, const Inputs& inputs, uint64_t present_number,
                                       std::shared_ptr<const void> snapshots) {
  if (!device_ || begun_ || inputs.back_buffer == nullptr || inputs.hudless == nullptr) return nullptr;
  if (IsSrgb(inputs.back_buffer->GetDesc().Format)) return nullptr;  // no UNORM render target over an sRGB-typed image
  if (!EnsureRing(inputs.back_buffer, present_number)) return nullptr;
  const uint64_t completed = fence_->GetCompletedValue();
  std::optional<uint32_t> free;
  if (completed == UINT64_MAX) return nullptr;
  for (uint32_t step = 0u; step < HUD_COMPOSER_RING_SLOTS; ++step) {
    const uint32_t index = (next_slot_ + step) % HUD_COMPOSER_RING_SLOTS;
    Slot& slot = ring_->slots[index];
    if (slot.pending || completed < slot.fence_value) continue;
    for (size_t i = 0; i < slot.capture.size(); ++i) {
      if (!slot.capture[i]) continue;
      if (auto ms = slot.capture[i]->Milliseconds(slot.frequency)) {
        capture_ms_[i] += *ms;
        if (++capture_count_[i] == 120u) {
          nr::Logf(nr::LogLevel::INFO, "Capture GPU {} {}x{} n=120 mean={:.4f} ms", i ? "Alpha" : "HUDless",
                   ring_->width, ring_->height, capture_ms_[i] / 120.);
          capture_ms_[i] = 0.;
          capture_count_[i] = 0;
        }
      }
      slot.capture[i].reset();
    }
    slot.snapshots.reset();
    if (!free && slot.n.use_count() == 1) free = index;
  }
  if (!free) return nullptr;
  if (!PipelineFor(DescribeFormat(ring_->format)->source_view_format)) return nullptr;
  slot_ = *free;
  next_slot_ = (slot_ + 1u) % HUD_COMPOSER_RING_SLOTS;
  Slot& slot = ring_->slots[slot_];
  slot.pending = true;
  slot.capture = inputs.capture;
  slot.snapshots = std::move(snapshots);
  frame_ = inputs;
  begun_ = true;
  ended_ = false;
  fused_ = preparing_fused_ = false;
  ID3D12Resource* const n = slot.n->resource.Get();
  Barriers(list, {{n, N_REST_STATE, D3D12_RESOURCE_STATE_PRESENT}});  // NR writes N; it snapshots H itself
  return n;
}

void HudComposerD3D12::CopyFinal(ID3D12GraphicsCommandList* list, ID3D12Resource* decoded) {
  Barriers(list, {{frame_.back_buffer, frame_.back_buffer_state, D3D12_RESOURCE_STATE_COPY_SOURCE}});
  list->CopyResource(ring_->final_copy.Get(), frame_.back_buffer);
  // All independent transitions needed by the next draw share this copy dependency.
  Barriers(list, {{frame_.back_buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET},
                 {ring_->final_copy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, READ_IN_PASS},
                 {frame_.opacity, frame_.opacity_state, READ_IN_PASS},
                 {decoded, D3D12_RESOURCE_STATE_PRESENT, READ_IN_PASS}});
}

void HudComposerD3D12::RestoreFinal(ID3D12GraphicsCommandList* list) {
  Barriers(list, {{frame_.back_buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, frame_.back_buffer_state},
                 {ring_->final_copy.Get(), READ_IN_PASS, D3D12_RESOURCE_STATE_COPY_DEST},
                 {frame_.opacity, READ_IN_PASS, frame_.opacity_state}});
}

bool HudComposerD3D12::ReadSnapshot(ID3D12GraphicsCommandList* list, ID3D12Resource* source, DXGI_FORMAT view) {
  // A null alias pointer can still pin the pool entry through submission.
  if (!begun_ || reading_snapshot_ || !frame_.owned_hudless || !ring_->slots[slot_].snapshots.use_count()
      || source != frame_.hudless || source == frame_.back_buffer || source == frame_.opacity
      || frame_.hudless_state != D3D12_RESOURCE_STATE_COPY_DEST) return false;
  const auto desc = source->GetDesc();
  if (desc.MipLevels != 1u || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) || ReadFormat(desc.Format) != view) return false;
  Barriers(list, {{source, frame_.hudless_state, N_REST_STATE}});
  reading_snapshot_ = true;
  return true;
}

bool HudComposerD3D12::End(ID3D12GraphicsCommandList* list, ID3D12Resource* source_snapshot) {
  if (begun_ && ended_ && fused_) return true;  // already composed by the NR decode, safe to publish N
  if (!begun_ || ended_ || !list || !source_snapshot) return false;
  Ring& ring = *ring_;
  ID3D12Resource* const n = ring.slots[slot_].n->resource.Get();
  ID3D12Resource* const back_buffer = frame_.back_buffer;
  const FormatInfo info = *DescribeFormat(ring.format);
  const auto snapshot_desc = source_snapshot->GetDesc();
  // Only the raw NR input copy can supply H, never the encoded/work-size surface or an sRGB SRV.
  if (snapshot_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || snapshot_desc.Width != ring.width
      || snapshot_desc.Height != ring.height || snapshot_desc.DepthOrArraySize != 1u || snapshot_desc.MipLevels != 1u
      || snapshot_desc.SampleDesc.Count != 1u || snapshot_desc.SampleDesc.Quality != 0u
      || (snapshot_desc.Format != info.copy_format && !(reading_snapshot_ && source_snapshot == frame_.hudless)) || (snapshot_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0u
      || source_snapshot == n || source_snapshot == back_buffer) return false;
  const DXGI_FORMAT target_format = info.source_view_format;  // UNORM or FLOAT: never an sRGB render target
  ID3D12PipelineState* const pipeline = PipelineFor(target_format);
  // F: the frame as NR left it, raw.
  Timing(list, HudGpuStage::FINAL_COPY, false);
  CopyFinal(list, n);
  Timing(list, HudGpuStage::FINAL_COPY, true);
  Timing(list, HudGpuStage::COMPOSE, false);

  // A typed null SRV fills t3 for difference composition.
  const DXGI_FORMAT opacity_format = frame_.opacity ? frame_.opacity->GetDesc().Format : DXGI_FORMAT_R8_UNORM;
  const std::pair<ID3D12Resource*, DXGI_FORMAT> reads[SHADER_RESOURCES] = {
      {ring.final_copy.Get(), info.source_view_format}, {n, ReadFormat(ring.format)}, {source_snapshot, info.source_view_format}, {frame_.opacity, ReadFormat(opacity_format)}};
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
  cpu.ptr += static_cast<SIZE_T>(slot_) * SHADER_RESOURCES * srv_size_;
  for (const auto& [resource, format] : reads) {
    const D3D12_SHADER_RESOURCE_VIEW_DESC view = {.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                                  .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                  .Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u}};
    device_->CreateShaderResourceView(resource, &view, cpu);
    cpu.ptr += srv_size_;
  }
  D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
  rtv.ptr += static_cast<SIZE_T>(slot_) * rtv_size_;
  const D3D12_RENDER_TARGET_VIEW_DESC target = {.Format = target_format, .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D};
  device_->CreateRenderTargetView(back_buffer, &target, rtv);
  D3D12_GPU_DESCRIPTOR_HANDLE gpu = srv_heap_->GetGPUDescriptorHandleForHeapStart();
  gpu.ptr += static_cast<UINT64>(slot_) * SHADER_RESOURCES * srv_size_;

  const bool unit = (info.source_view_format != DXGI_FORMAT_R16G16B16A16_FLOAT);
  const uint32_t constants[ROOT_CONSTANTS] = {frame_.opacity ? AlphaChannel(opacity_format, frame_.opacity_from_ui_colour) : 4u, unit ? 1u : 0u};
  ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetGraphicsRootSignature(root_signature_.Get());
  list->SetGraphicsRoot32BitConstants(CONSTANTS_PARAMETER, ROOT_CONSTANTS, constants, 0u);
  list->SetGraphicsRootDescriptorTable(TABLE_PARAMETER, gpu);
  list->SetPipelineState(pipeline);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  const D3D12_VIEWPORT viewport = {.Width = static_cast<float>(ring.width), .Height = static_cast<float>(ring.height), .MaxDepth = 1.f};
  const D3D12_RECT scissor = {.right = static_cast<LONG>(ring.width), .bottom = static_cast<LONG>(ring.height)};
  list->RSSetViewports(1u, &viewport);
  list->RSSetScissorRects(1u, &scissor);
  list->OMSetRenderTargets(1u, &rtv, FALSE, nullptr);
  list->DrawInstanced(TRIANGLE_VERTICES, 1u, 0u, 0u);

  RestoreFinal(list);
  Timing(list, HudGpuStage::COMPOSE, true);
  ended_ = true;
  return true;
}

bool HudComposerD3D12::PrepareFusedDecode(ID3D12GraphicsCommandList* list, DecodePass& pass) {
  if (!begun_ || ended_ || preparing_fused_ || !list || !frame_.opacity || pass.target != ring_->slots[slot_].n->resource.Get()) return false;
  if (pass.target_view_format != DXGI_FORMAT_R16G16B16A16_FLOAT && pass.target_view_format != DXGI_FORMAT_R10G10B10A2_UNORM) return false;
  const auto info = DescribeFormat(ring_->format);
  if (!info || pass.target_view_srgb || pass.target_view_format != info->source_view_format) return false;
  Timing(list, HudGpuStage::FINAL_COPY, false);
  CopyFinal(list);
  Timing(list, HudGpuStage::FINAL_COPY, true);
  pass.hud_target = frame_.back_buffer;
  pass.hud_final = ring_->final_copy.Get();
  pass.hud_opacity = frame_.opacity;
  const DXGI_FORMAT opacity_format = frame_.opacity->GetDesc().Format;
  pass.hud_opacity_format = ReadFormat(opacity_format);
  pass.hud_alpha_channel = AlphaChannel(opacity_format, frame_.opacity_from_ui_colour);
  preparing_fused_ = true;
  return true;
}

void HudComposerD3D12::CompleteFusedDecode(ID3D12GraphicsCommandList* list, bool decoded) {
  if (!preparing_fused_) return;
  RestoreFinal(list);
  preparing_fused_ = false;
  fused_ = ended_ = decoded;
  if (timing_) timing_->SetFused(decoded);
}

void HudComposerD3D12::Close(ID3D12GraphicsCommandList* list) {
  if (!begun_) return;
  Barriers(list, {{ring_->slots[slot_].n->resource.Get(), (ended_ && !fused_ ? READ_IN_PASS : D3D12_RESOURCE_STATE_PRESENT), N_REST_STATE}});
  if (reading_snapshot_) {
    Barriers(list, {{frame_.hudless, N_REST_STATE, frame_.hudless_state}});
    reading_snapshot_ = false;
  }
  if (timing_) timing_->Finish(list, ended_);
  begun_ = false;
}

void HudComposerD3D12::Submitted(ID3D12CommandQueue* queue) {
  if (!ring_ || !ring_->slots[slot_].pending || begun_) return;
  Slot& slot = ring_->slots[slot_];
  slot.frequency = 0;
  if (slot.capture[0] || slot.capture[1]) queue->GetTimestampFrequency(&slot.frequency);
  const bool submitted = SUCCEEDED(queue->Signal(fence_.Get(), fence_value_ + 1u));
  slot.fence_value = submitted ? ++fence_value_ : UINT64_MAX;
  slot.pending = false;
  if (submitted && ended_) {
    const bool difference = !frame_.opacity;
    switches_ += last_difference_ && *last_difference_ != difference;
    last_difference_ = difference;
    difference_ += difference;
    if (++composed_ == 300u) {
      nr::Logf(nr::LogLevel::INFO, "HUD composition: {} opacity, {} same-frame difference, {} switches",
               composed_ - difference_, difference_, switches_);
      composed_ = difference_ = switches_ = 0;
    }
  }
  if (timing_) timing_->Submitted(queue, submitted ? slot.fence_value : 0u);
}

std::shared_ptr<const void> HudComposerD3D12::Owner() const {
  if (!ring_) return nullptr;
  return ring_->slots[slot_].n;
}

void HudComposerD3D12::Retire(uint64_t present_number) {
  const uint64_t completed = (fence_ ? fence_->GetCompletedValue() : 0u);
  std::erase_if(retiring_, [&](const std::unique_ptr<Ring>& ring) {
    if (present_number < ring->retired_at + HUD_COMPOSER_RETIRE_PRESENTS) return false;
    for (const Slot& slot : ring->slots) {
      if (slot.pending || completed < slot.fence_value || slot.n.use_count() != 1) return false;
    }
    return true;
  });
}

void HudComposerD3D12::Release(uint64_t present_number) {
  if (!ring_ || begun_) return;
  last_difference_.reset();
  ring_->retired_at = present_number;
  retiring_.push_back(std::move(ring_));
}

void HudComposerD3D12::Destroy() {
  composed_ = difference_ = switches_ = 0;
  last_difference_.reset();
  ring_.reset();
  retiring_.clear();
  pipelines_.clear();
  srv_heap_.Reset();
  rtv_heap_.Reset();
  root_signature_.Reset();
  fence_.Reset();
  device_.Reset();
  timing_.reset();
  begun_ = false;
}

}  // namespace nexus::color
