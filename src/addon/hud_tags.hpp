#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace nexus::color { struct SnapshotTiming; }

namespace sl {
struct FrameToken;
struct ResourceTag;
struct ViewportHandle;
}

namespace nexus::addon {

// HUD-less (design §2): Streamline's HUD-less and opacity tags, read only. The tag hooks forward every call unchanged
// and then report it here.

enum class TagApi : uint8_t { UNKNOWN, D3D12, VULKAN };

// Why a Present's HUD-less image can or cannot be used (design §3), in the order the conditions are tested.
enum class HudReason : uint8_t {
  USABLE,
  CORRECTION_OFF,
  NOT_READ,
  NOT_TAGGED,
  MORE_THAN_ONE_FRAME,
  NO_OPACITY,
  LIFECYCLE,
  EXTENT,
  SIZE,
  SAMPLES,
  FORMAT,
  STATE,
  USAGE,
  EFFECTS_ON,
  SETTLING,  // waiting for consecutive usable tagged frames
  NO_FREE_IMAGE,  // the composer had no free N, or could not make one
  NR_NOT_APPLIED,
  COUNT,
};

// One tagged image. `native` is an ID3D12Resource* or a VkImage; 0 = none. The description fields are filled only
// when the resource's header is sl::Resource's, or by the Present for Direct3D 12 from the resource itself.
struct TaggedImage {
  uint64_t native = 0;
  uint32_t state = UINT32_MAX;  // D3D12_RESOURCE_STATES or VkImageLayout
  int lifecycle = 0;
  uint32_t extent_x = 0, extent_y = 0, extent_w = 0, extent_h = 0;
  bool described = false;
  uint32_t width = 0, height = 0, format = 0, layers = 0, samples = 0;
  uint32_t usage = 0;  // VkImageUsageFlags
  uint64_t original = 0;  // FG identity only, never dereference
  uint64_t streamline_copy = 0;  // identity only
  std::shared_ptr<color::SnapshotTiming> stamp;
  bool denies_shader_reads = false;  // D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE
};

struct HudFrame {
  TaggedImage hudless;
  TaggedImage opacity;  // UI alpha, else UI colour and alpha
  bool opacity_is_ui_colour = false;
};

struct TakeResult {
  std::optional<HudFrame> frame;
  HudReason reason = HudReason::NOT_TAGGED;
  std::shared_ptr<const void> hold;  // Direct3D 12: transferred to the composer's fenced slot.
};

class HudTags {
 public:
  HudTags() = default;
  HudTags(const HudTags&) = delete;
  HudTags& operator=(const HudTags&) = delete;

  void SetApi(TagApi api) noexcept;
  // Off clears and releases. Forced FG Off with UI correction can collect tags without FG reads.
  void SetStoring(bool storing) noexcept;
  // slSetTag: no frame token. `viewport` is an sl::ViewportHandle*, `tags` an sl::ResourceTag array.
  void Record(const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* buffer = nullptr) noexcept;
  // Snapshot the SDK frame index while the token is valid. Legacy tags have no index.
  void RecordForFrame(const sl::FrameToken* frame, const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* buffer = nullptr) noexcept;
  // A frame only when exactly one frame with a real HUD-less image is waiting. Clears everything either way.
  TakeResult Take() noexcept;
  // Forced-Off correction leaves tags for the active Before FG Present unless that route will record this frame.
  // Other modes retain the outer callback's consumption, including rejected Before FG attempts.
  TakeResult TakeForBeforeFg(bool forced_off_correction, bool will_record) noexcept;
  // Streamline shutdown, a resize, a new swapchain, device loss.
  void Clear() noexcept;

  struct Counts {
    uint64_t hudless = 0, empty_hudless = 0, opacity = 0, ui_colour = 0, frames_waiting_max = 0;
    uint64_t last_hudless_ms = 0, last_opacity_ms = 0;  // non-empty submissions; Clear invalidates freshness
  };
  Counts Totals() const noexcept;

 private:
  static constexpr size_t SLOT_HUDLESS = 0u, SLOT_ALPHA = 1u, SLOT_COLOUR = 2u, SLOTS = 3u;
  struct Frame {
    uint32_t viewport = 0;
    std::optional<uint32_t> key;
    uint64_t sequence = 0;
    std::array<TaggedImage, SLOTS> images = {};
    std::array<std::shared_ptr<void>, SLOTS> owners;
  };
  void RecordLocked(const sl::FrameToken* token, const sl::ViewportHandle* viewport, const sl::ResourceTag* tags, uint32_t count, void* buffer);
  void ClearLocked(bool invalidate_freshness = true) noexcept;

  mutable std::mutex mutex_;
  TagApi api_ = TagApi::UNKNOWN;
  bool storing_ = false;
  uint64_t sequence_ = 0;
  std::vector<Frame> frames_;
  std::vector<uint32_t> observed_types_;  // one diagnostic line per Streamline BufferType value
  Counts counts_;
  struct Snapshot {
    std::shared_ptr<void> resource;
    std::shared_ptr<color::SnapshotTiming> timer;
  };
  std::vector<Snapshot> copies_;
  std::array<uint32_t, SLOTS> captures_{};
  std::array<int, SLOTS> last_capture_{};
};

}  // namespace nexus::addon
