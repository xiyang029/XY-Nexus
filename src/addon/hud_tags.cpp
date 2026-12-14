#include "addon/hud_tags.hpp"
#include "color/snapshot_timing.hpp"
#include "addon/hud_copy_scope.hpp"

#include <algorithm>
#include <string_view>

#include <d3d12.h>
#include <wrl/client.h>

#include "addon/sl_tag_layout.hpp"
#include "nr/log.hpp"

namespace nexus::addon {
namespace {

// Design §2: the newest frames kept per viewport.
constexpr size_t HUD_FRAMES = 3u;

IUnknown* AsUnknown(uint64_t native) { return reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(native)); }

std::string_view BufferTypeName(sl::BufferType type) {
  switch (type) {
    case sl::kBufferTypeHUDLessColor: return "HUDLessColor";
    case sl::kBufferTypeUIColorAndAlpha: return "UIColorAndAlpha";
    case sl::kBufferTypeUIAlpha: return "UIAlpha";
    default: return "other";
  }
}

TaggedImage Read(const sl::ResourceTag& tag) {
  const sl::Resource& resource = *tag.resource;
  TaggedImage image = {
      .native = reinterpret_cast<uint64_t>(resource.native),
      .state = resource.state,
      .lifecycle = tag.lifecycle,
      .extent_x = tag.extent.left,
      .extent_y = tag.extent.top,
      .extent_w = tag.extent.width,
      .extent_h = tag.extent.height,
  };
  if (HasHudResourceDescription(resource)) {
    image.described = true;
    image.width = resource.width;
    image.height = resource.height;
    image.format = resource.nativeFormat;
    image.layers = resource.arrayLayers;
    image.samples = 1u;  // sl::Resource carries no sample count; Direct3D 12 asks the resource itself
    image.usage = resource.usage;
  }
  return image;
}

// Record on the game's direct list while the tag is valid. Copies return to COPY_DEST
// after composition. The composer holds their leases through GPU completion.
bool Capture(TaggedImage& image, void* buffer, auto& pool, std::shared_ptr<void>& owner, bool sample) {
  using Microsoft::WRL::ComPtr;
  if (!buffer || image.state == UINT32_MAX) return false;
  auto* list = static_cast<ID3D12GraphicsCommandList*>(buffer);
  if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return false;
  auto* src = reinterpret_cast<ID3D12Resource*>(image.native);
  auto desc = src->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 ||
      desc.MipLevels != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) return false;
  ComPtr<ID3D12Device> device;
  if (FAILED(src->GetDevice(IID_PPV_ARGS(&device)))) return false;
  ID3D12Resource* dst = nullptr;
  size_t selected = 0;
  for (; selected < pool.size(); ++selected) {
    const auto& item = pool[selected].resource;
    if (item.use_count() != 1) continue;
    auto* candidate = static_cast<ID3D12Resource*>(item.get());
    const auto d = candidate->GetDesc();
    if (d.Width != desc.Width || d.Height != desc.Height || d.Format != desc.Format) continue;
    dst = candidate;
    break;
  }
  if (!dst) {
    if (pool.size() >= 12u) return false;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    desc.Alignment = 0;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&dst)))) return false;
    pool.emplace_back().resource.reset(dst, [](ID3D12Resource* resource) { resource->Release(); });
  }
  owner = pool[selected].resource;
  if (sample) {
    auto& timer = pool[selected].timer;
    if (!timer) timer = std::make_shared<color::SnapshotTiming>(device.Get());
    image.stamp = timer;
    timer->Stamp(list, false);
  }
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, static_cast<D3D12_RESOURCE_STATES>(image.state),
                        D3D12_RESOURCE_STATE_COPY_SOURCE};
  const bool transition = !(image.state & D3D12_RESOURCE_STATE_COPY_SOURCE);
  if (transition) list->ResourceBarrier(1, &barrier);
  list->CopyResource(dst, src);
  if (transition) {
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
  }
  if (image.stamp) image.stamp->Stamp(list, true);
  image.original = image.native;
  image.native = reinterpret_cast<uint64_t>(dst);
  image.state = D3D12_RESOURCE_STATE_COPY_DEST;
  image.lifecycle = sl::eValidUntilPresent;
  return true;
}

}  // namespace

void HudTags::SetApi(TagApi api) noexcept {
  const std::lock_guard lock(mutex_);
  if (api_ == api) return;
  ClearLocked();
  copies_.clear();
  api_ = api;
}

void HudTags::SetStoring(bool storing) noexcept {
  const std::lock_guard lock(mutex_);
  storing_ = storing;
  if (!storing) ClearLocked();
}

void HudTags::Record(const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* buffer) noexcept {
  const std::lock_guard lock(mutex_);
  RecordLocked(nullptr, viewport, tags, count, buffer);
}

void HudTags::RecordForFrame(const sl::FrameToken* frame, const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* buffer) noexcept {
  if (frame == nullptr) return;
  const std::lock_guard lock(mutex_);
  RecordLocked(frame, viewport, tags, count, buffer);
}

void HudTags::RecordLocked(const sl::FrameToken* token, const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* buffer) {
  if (api_ == TagApi::UNKNOWN || tags == nullptr) return;
  const uint32_t viewport_id = storing_ && viewport ? static_cast<uint32_t>(*viewport) : 0u;
  std::optional<uint32_t> key;
  // The last tag for each slot wins. Avoid recording copies immediately
  // discarded by a replacement or explicit null in this same call.
  std::array<uint32_t, SLOTS> last{};
  const auto slot_of = [](const sl::ResourceTag& tag) {
    if (tag.type == sl::kBufferTypeHUDLessColor) return SLOT_HUDLESS;
    if (tag.type == sl::kBufferTypeUIAlpha) return SLOT_ALPHA;
    if (tag.type == sl::kBufferTypeUIColorAndAlpha) return SLOT_COLOUR;
    return SLOTS;
  };
  if (storing_ && count > 1) {
    for (uint32_t i = 0; i < count; ++i) {
      if (tags[i].structType != sl::ResourceTag::s_structType) continue;
      const auto slot = slot_of(tags[i]);
      if (slot < SLOTS) last[slot] = i;
    }
  }
  for (uint32_t index = 0u; index < count; ++index) {
    const sl::ResourceTag& tag = tags[index];
    if (tag.structType != sl::ResourceTag::s_structType) continue;
    if (std::ranges::find(observed_types_, tag.type) == observed_types_.end()) {
      observed_types_.push_back(tag.type);
      nr::Logf(nr::LogLevel::INFO, "Streamline ResourceTag BufferType {} ({}) observed", tag.type, BufferTypeName(tag.type));
    }
    if (!storing_) continue;
    const size_t slot = slot_of(tag);
    if (slot == SLOTS || index != last[slot]) continue;
    if (token && !key) {
      if (token->structType != sl::FrameToken::s_structType || token->structVersion != sl::kStructVersion1) return;
      key = static_cast<uint32_t>(*token);
    }
    auto frame = std::ranges::find_if(frames_, [&](const Frame& f) { return f.viewport == viewport_id && f.key == key; });
    if (frame == frames_.end()) {
      frames_.push_back({.viewport = viewport_id, .key = key, .sequence = ++sequence_});
      frame = std::prev(frames_.end());
    }
    const bool empty = (tag.resource == nullptr || tag.resource->native == nullptr);
    auto& owner = frame->owners[slot];
    owner.reset();
    if (empty) {
      frame->images[slot] = {};
      if (slot == SLOT_HUDLESS) ++counts_.empty_hudless;
      continue;
    }
    auto& image = frame->images[slot];
    image = Read(tag);
    if (api_ == TagApi::D3D12 && (tag.lifecycle == sl::eOnlyValidNow || tag.lifecycle == sl::eValidUntilEvaluate)) {
      const bool saved = Capture(image, buffer, copies_, owner, (captures_[slot]++ % 16u) == 0u);
      if (saved && HudCopyScope::current) image.streamline_copy = HudCopyScope::current->Find(image.original);
      const int status = 1 + static_cast<int>(tag.lifecycle) * 4 + (saved ? 2 : buffer ? 1 : 0);
      if (last_capture_[slot] != status) {
        last_capture_[slot] = status;
        nr::Logf(nr::LogLevel::INFO, "HUD tag {} StreamlineCopy={} lifetime={} snapshot={}", BufferTypeName(tag.type), image.streamline_copy != 0,
                 tag.lifecycle == sl::eOnlyValidNow ? "now" : "evaluate", saved ? "recorded" : buffer ? "unavailable" : "no command list");
      }
    }
    if (api_ == TagApi::D3D12 && !owner) {
      auto* resource = AsUnknown(image.native);
      resource->AddRef();
      owner.reset(resource, [](IUnknown* p) { p->Release(); });
    }
    if (slot == SLOT_HUDLESS) ++counts_.hudless;
    if (slot == SLOT_ALPHA) ++counts_.opacity;
    if (slot == SLOT_COLOUR) ++counts_.ui_colour;
    if (slot == SLOT_HUDLESS) counts_.last_hudless_ms = GetTickCount64();
    if (slot == SLOT_ALPHA || slot == SLOT_COLOUR) counts_.last_opacity_ms = GetTickCount64();
  }
  // Keep the newest HUD_FRAMES frames of each viewport.
  const auto in_viewport = [&](const Frame& f) { return f.viewport == viewport_id; };
  while (static_cast<size_t>(std::ranges::count_if(frames_, in_viewport)) > HUD_FRAMES) {
    auto oldest = frames_.end();
    for (auto it = frames_.begin(); it != frames_.end(); ++it) {
      if (in_viewport(*it) && (oldest == frames_.end() || it->sequence < oldest->sequence)) oldest = it;
    }
    frames_.erase(oldest);
  }
}

void HudTags::ClearLocked(bool invalidate_freshness) noexcept {
  if (invalidate_freshness) counts_.last_hudless_ms = counts_.last_opacity_ms = 0u;
  frames_.clear();
}

TakeResult HudTags::Take() noexcept {
  const std::lock_guard lock(mutex_);
  TakeResult result;
  uint32_t waiting = 0u;
  const Frame* only = nullptr;
  for (const Frame& frame : frames_) {
    if (frame.images[SLOT_HUDLESS].native == 0u) continue;
    ++waiting;
    only = &frame;
  }
  counts_.frames_waiting_max = std::max<uint64_t>(counts_.frames_waiting_max, waiting);
  if (waiting == 1u) {
    const auto& mask = only->images[SLOT_ALPHA];
    const auto& colour = only->images[SLOT_COLOUR];
    // A failed short-lived alpha capture must not hide a valid same-frame UI colour tag.
    const bool alpha = mask.native && (mask.lifecycle == sl::eValidUntilPresent || !colour.native);
    result.frame = HudFrame{
        .hudless = only->images[SLOT_HUDLESS],
        .opacity = alpha ? mask : colour,
        .opacity_is_ui_colour = !alpha && colour.native,
    };
    result.reason = HudReason::USABLE;
    if (api_ == TagApi::D3D12) {
      // Keep only the selected resources alive through the composition fence.
      result.hold = std::make_shared<std::array<std::shared_ptr<void>, 2>>(
          std::array{only->owners[SLOT_HUDLESS], only->owners[alpha ? SLOT_ALPHA : SLOT_COLOUR]});
    }
  } else if (waiting > 1u) {
    result.reason = HudReason::MORE_THAN_ONE_FRAME;
  }
  ClearLocked(false);  // Consumption does not invalidate the last non-empty submission's arrival time.
  return result;
}

TakeResult HudTags::TakeForBeforeFg(bool forced_off_correction, bool will_record) noexcept {
  if (forced_off_correction && !will_record) return {};
  return Take();
}

void HudTags::Clear() noexcept {
  const std::lock_guard lock(mutex_);
  copies_.clear();
  ClearLocked();
}

HudTags::Counts HudTags::Totals() const noexcept {
  const std::lock_guard lock(mutex_);
  return counts_;
}

}  // namespace nexus::addon
