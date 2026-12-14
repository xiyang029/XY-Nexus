#pragma once

#include <cstdint>
#include <string_view>

#include "addon/hud_tags.hpp"

namespace nexus::addon {

// HUD-less (design §3): can this Present's HUD-less image be used. Pure: the Present fills the facts.

struct HudFrameFacts {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;  // the backbuffer's DXGI_FORMAT or VkFormat
  TagApi api = TagApi::UNKNOWN;
  bool early = false;               // ReShade sits before frame generation
  bool effects_on = false;          // frame_facts.effects_on, read before BeginFrame
  bool technique_expected = false;  // a Nexus technique is expected this frame
  bool inputs_only = false;  // Forced FG Off can use tagged HUD inputs without an FG consumer.
};

// USABLE when every condition holds, else the first that fails. `use_wanted`: UICorrection On.
// `frame_generation_reads`: FgInput::FrameGenerationReads.
[[nodiscard]] HudReason DecideHudFrame(bool use_wanted, bool frame_generation_reads, const TakeResult& taken, const HudFrameFacts& back_buffer);

// The reason's English (text/hudless_messages.hpp), for Details and the log.
[[nodiscard]] std::string_view HudReasonText(HudReason reason);
// Logs the three formats behind a FORMAT reason, once for each new set of them: the reason alone does not say which one NR cannot use.
void NoteHudFormats(HudReason reason, const TakeResult& taken, const HudFrameFacts& back_buffer);

inline constexpr uint32_t HUD_SETTLE_PRESENTS = 8u;

class HudSettle {
 public:
  // Always reject invalid inputs. Finish records the actual result once per Present.
  bool Admit(HudReason reason) noexcept;
  bool Finish(HudReason reason, bool used) noexcept;

 private:
  uint32_t usable_ = 0u;
  uint32_t successes_ = 0u;
};

}  // namespace nexus::addon
