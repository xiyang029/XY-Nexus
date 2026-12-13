#pragma once

// Shared palette, geometry and scoped ImGui styling for the panel.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "ui/localized_imgui.hpp"

namespace uplift::ui::style {

// Shared control colours and spacing.
namespace tokens {

constexpr ImVec4 Hex(std::uint32_t rgb, float alpha = 1.f) {
  return ImVec4(static_cast<float>((rgb >> 16) & 0xff) / 255.f,
                static_cast<float>((rgb >> 8) & 0xff) / 255.f,
                static_cast<float>(rgb & 0xff) / 255.f, alpha);
}

// Blend toward `to` by `t`, including alpha.
constexpr ImVec4 Mix(const ImVec4& from, const ImVec4& to, float t) {
  return ImVec4(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t, from.z + (to.z - from.z) * t,
                from.w + (to.w - from.w) * t);
}

constexpr ImVec4 Fade(const ImVec4& color, float alpha) {
  return ImVec4(color.x, color.y, color.z, alpha);
}

constexpr ImVec4 kTransparent = ImVec4(0.f, 0.f, 0.f, 0.f);

// A light amount of transparency keeps the game visible without washing out text.
constexpr ImVec4 kBgPanel = Hex(0x18191C, 0.85f);
constexpr ImVec4 kBgCard = Hex(0x1E1F23);
constexpr ImVec4 kBgControl = Hex(0x28292E);
constexpr ImVec4 kBgPopup = Hex(0x222327, 0.99f);
constexpr ImVec4 kBgControlHover = Hex(0x303136);
constexpr ImVec4 kBgControlActive = Hex(0x38393F);
constexpr ImVec4 kBorder = Hex(0xFFFFFF, 0.06f);
constexpr ImVec4 kTextPrimary = Hex(0xEEEFF1);
constexpr ImVec4 kTextSecondary = Hex(0xAFB0B8);
constexpr ImVec4 kTextTertiary = Hex(0x96979F);
constexpr ImVec4 kTextFaint = Hex(0x85868F);
constexpr ImVec4 kBad = Hex(0xD99A9E);
constexpr ImVec4 kAccent = Hex(0xC8C9D1);
constexpr ImVec4 kPrimary = Hex(0x7169B2);
constexpr ImVec4 kPrimaryHover = Mix(kPrimary, kTextPrimary, 0.12f);
constexpr ImVec4 kPrimaryActive = Mix(kPrimary, Hex(0x000000), 0.14f);
constexpr ImVec4 kOnPrimary = Hex(0xFFFFFF);
constexpr ImVec4 kAccentHalo = Fade(kAccent, 0.22f);
constexpr ImVec4 kAccentStrong = Fade(kAccent, 0.70f);
constexpr ImVec4 kSurfaceHover = Fade(kTextPrimary, 0.035f);
constexpr ImVec4 kSurfaceActive = Fade(kTextPrimary, 0.065f);
constexpr ImVec4 kScrollbar = Fade(kTextPrimary, 0.13f);
constexpr ImVec4 kScrollbarHover = Fade(kTextPrimary, 0.20f);
constexpr ImVec4 kScrollbarActive = Fade(kTextPrimary, 0.28f);
constexpr ImVec4 kNavHighlight = Fade(kTextPrimary, 0.70f);
constexpr ImVec4 kNavDim = Hex(0x000000, 0.35f);
constexpr ImVec4 kModalDim = Hex(0x000000, 0.55f);
constexpr ImVec4 kIconDisabled = Fade(kTextTertiary, 0.32f);

constexpr float kBaseFont = 13.f;      // unit reference for the existing panel geometry
constexpr float kBodyFont = 18.f;      // body size in pixels at 96 DPI
constexpr float kControlHeight = 32.f; // standard frame height at 96 DPI
constexpr float kTitleScale = 22.f / kBodyFont;
constexpr float kHeadingScale = 20.f / kBodyFont;
constexpr float kDefaultDpi = 96.f;
constexpr float kMaxFont = 32.f;       // body font ceiling at high desktop scaling

// Spacing follows a four-pixel grid. Panel, card and control radii step down with their size.
constexpr float kGrid = 4.f;
constexpr float kRowGap = 1.f;
constexpr float kBlockGap = 2.f;
constexpr float kCardInset = 3.f;
constexpr float kCardGap = 4.f;
constexpr float kPanelRadius = 2.5f;
constexpr float kSurfaceRadius = 1.5f;
constexpr float kControlRadius = 1.f;
constexpr float kHeaderHeightEm = 1.95f;
constexpr float kCloseSizeEm = 1.75f;
constexpr float kDisabledAlpha = 0.62f;
constexpr float kHoverFeedback = 0.70f;
constexpr float kTooltipDelay = 0.4f;
constexpr float kScrollLines = 3.f;

// Row geometry measured in the body font; the width limit is relative to the current column.
constexpr float kLabelEm = 16.f;
constexpr float kLabelShare = 0.46f;
constexpr float kTooltipEm = 35.f;
constexpr float kStatusValueMinEm = 12.f;
constexpr float kChoiceArrowEm = 1.25f;
constexpr float kChoiceMinValueEm = 2.f;
constexpr float kChoiceSlideEm = 0.8f;
constexpr float kOptionIconEm = 1.2f;
constexpr float kOptionRadiusEm = 0.30f;
constexpr float kOptionDotScale = 0.45f;
constexpr float kOptionStroke = 1.f;
constexpr float kSliderThumbShare = 0.20f;
constexpr float kSliderRail = 1.5f;
constexpr float kSliderGrabPadding = 2.f;  // matches ImGui's interaction geometry
constexpr float kSliderMinWidth = 1.5f;
constexpr float kSliderThumbHover = 1.10f;
constexpr float kSliderThumbActive = 1.18f;
constexpr float kSliderHalo = 2.f;
constexpr float kSliderHaloActive = 2.8f;
constexpr float kSwitchHeight = 0.68f;
constexpr float kSwitchAspect = 1.82f;
constexpr float kSwitchThumb = 0.39f;

// The panel's designed size, and the inset it keeps from the edge of the swapchain.
constexpr float kPanelWidth = 200.f;
constexpr float kPanelHeight = 120.f;
constexpr float kPanelMargin = 4.f;
constexpr float kPanelMaxScale = 2.f;  // the box stops scaling here, at twice the 96 DPI geometry
constexpr float kTitleGrab = 40.f;
constexpr float kColumnStackEm = 42.f;
constexpr float kSettingsHeightShare = 0.57f;
constexpr float kDetailWidthShare = 0.36f;
constexpr float kDialogWidth = 96.f;
constexpr float kRestoreDialogWidth = 88.f;
constexpr float kActionMinWidth = 16.f;

namespace icon {
constexpr float kStroke = 1.5f;
constexpr float kResetRadius = 6.5f;
constexpr float kDegreesToRadians = 0.01745329252f;
constexpr float kResetStart = -150.f * kDegreesToRadians;
constexpr float kResetEnd = 139.f * kDegreesToRadians;
constexpr std::array<ImVec2, 3> kResetHead{{{-5.5f, -7.5f}, {-5.5f, -3.25f}, {-1.f, -3.25f}}};
constexpr std::array<ImVec2, 3> kChevron{{{-3.5f, -6.f}, {3.5f, 0.f}, {-3.5f, 6.f}}};
constexpr std::array<ImVec2, 2> kCloseDown{{{-6.f, -6.f}, {6.f, 6.f}}};
constexpr std::array<ImVec2, 2> kCloseUp{{{-6.f, 6.f}, {6.f, -6.f}}};
}  // namespace icon

namespace motion {
constexpr float kSliderFollow = 0.06f;
constexpr float kToggle = 0.12f;
constexpr float kHover = 0.09f;
constexpr float kChoiceFeedback = 0.075f;
constexpr float kChoiceSlide = 0.16f;
constexpr float kTabSlide = 0.15f;
constexpr float kIntro = 0.22f;
constexpr float kMaxDelta = 0.1f;
constexpr float kEpsilon = 0.001f;
constexpr float kIntroOffset = 2.f;
constexpr float kTabOffset = 2.f;
}  // namespace motion

}  // namespace tokens

namespace icons {
enum class Action { Reset, Previous, Next, Close };
}  // namespace icons

// Round the scaled 4 px step once so repeated gaps stay integral at fractional font scales.
inline float Scale() { return gui::GetFontSize() / tokens::kBaseFont; }
inline float Px(float value) { return value * Scale(); }
inline float GridStep() { return (std::max)(1.f, std::round(tokens::kGrid * Scale())); }
inline float Units(float count) { return std::round(GridStep() * count); }

// The panel's box uses that grid too, but stops at kPanelMaxScale so it stays a panel on large displays.
inline float PanelUnits(float count) {
  const float step = (std::max)(1.f, std::round(tokens::kGrid * (std::min)(Scale(), tokens::kPanelMaxScale)));
  return std::round(step * count);
}
// Designed size in panel units, kept one inset clear of each display edge.
inline ImVec2 PanelBox(const ImVec2& display) {
  const float inset = PanelUnits(tokens::kPanelMargin);
  return {std::clamp(PanelUnits(tokens::kPanelWidth), 1.f, (std::max)(1.f, display.x - inset * 2.f)),
          std::clamp(PanelUnits(tokens::kPanelHeight), 1.f, (std::max)(1.f, display.y - inset * 2.f))};
}
inline float RowGap() { return Units(tokens::kRowGap); }
inline float BlockGap() { return Units(tokens::kBlockGap); }
inline float CardInset() { return Units(tokens::kCardInset); }
inline float CardGap() { return Units(tokens::kCardGap); }
inline float SnapDown(float size) { const float step = GridStep(); return std::floor(size / step) * step; }
inline float SnapUp(float size) { const float step = GridStep(); return std::ceil(size / step) * step; }
inline float PanelRadius() { return Units(tokens::kPanelRadius); }
inline float SurfaceRadius() { return Units(tokens::kSurfaceRadius); }
inline float ControlRadius() { return Units(tokens::kControlRadius); }
inline float HeaderHeight() { return SnapUp(gui::GetFontSize() * tokens::kHeaderHeightEm); }
inline float CloseSize() { return SnapUp(gui::GetFontSize() * tokens::kCloseSizeEm); }

inline ImU32 ToU32(const ImVec4& color) { return ImGui::GetColorU32(color); }

// Small, ID-backed transitions keep animation state with ImGui's window and disappear with it.
inline ImGuiID AnimationID(const char* id) {
  ImGui::PushID(id);
  const ImGuiID animation_id = ImGui::GetID("##animation");
  ImGui::PopID();
  return animation_id;
}

inline float Animate(ImGuiID id, float target, float duration) {
  float* const value = ImGui::GetStateStorage()->GetFloatRef(id, target);
  const float delta = std::clamp(ImGui::GetIO().DeltaTime, 0.f, tokens::motion::kMaxDelta);
  const float step = duration > 0.f ? std::min(1.f, delta / duration) : 1.f;
  *value += (target - *value) * step;
  if (std::abs(*value - target) < tokens::motion::kEpsilon) *value = target;
  return *value;
}

constexpr float EaseOut(float t) { return 1.f - (1.f - t) * (1.f - t); }

// Restore style stacks on every return path.
class StyleScope {
 public:
  StyleScope() = default;
  StyleScope(const StyleScope&) = delete;
  StyleScope& operator=(const StyleScope&) = delete;
  ~StyleScope() {
    if (vars_ != 0) ImGui::PopStyleVar(vars_);
    if (colors_ != 0) ImGui::PopStyleColor(colors_);
  }
  StyleScope& Color(ImGuiCol index, const ImVec4& color) {
    ImGui::PushStyleColor(index, color);
    ++colors_;
    return *this;
  }
  StyleScope& Var(ImGuiStyleVar index, float value) {
    ImGui::PushStyleVar(index, value);
    ++vars_;
    return *this;
  }
  StyleScope& Var(ImGuiStyleVar index, const ImVec2& value) {
    ImGui::PushStyleVar(index, value);
    ++vars_;
    return *this;
  }
  StyleScope& AccentButton() {
    return Button(tokens::kPrimary, tokens::kPrimaryHover, tokens::kPrimaryActive, tokens::kOnPrimary);
  }
  // A button with no surface of its own: the reset arrows and other quiet icon actions.
  StyleScope& FlatButton() {
    return Button(tokens::kTransparent, tokens::kSurfaceHover, tokens::kSurfaceActive, tokens::kTextSecondary);
  }
 private:
  // A button's four colours: its surface at rest, hovered and pressed, and the words on it.
  StyleScope& Button(const ImVec4& base, const ImVec4& hovered, const ImVec4& active, const ImVec4& text) {
    return Color(ImGuiCol_Button, base)
        .Color(ImGuiCol_ButtonHovered, hovered)
        .Color(ImGuiCol_ButtonActive, active)
        .Color(ImGuiCol_Text, text);
  }
  int colors_ = 0;
  int vars_ = 0;
};

namespace detail {

// Native widgets share the same roles as the custom-drawn controls.
struct SlotColor {
  ImGuiCol slot;
  ImVec4 color;
};

constexpr SlotColor kPalette[] = {
    {ImGuiCol_Text, tokens::kTextPrimary},
    {ImGuiCol_TextDisabled, tokens::kTextFaint},
    {ImGuiCol_WindowBg, tokens::kBgPanel},
    {ImGuiCol_ChildBg, tokens::kBgCard},
    {ImGuiCol_PopupBg, tokens::kBgPopup},
    {ImGuiCol_Border, tokens::kBorder},
    {ImGuiCol_BorderShadow, tokens::kTransparent},

    // Text fields and native slider fallbacks.
    {ImGuiCol_FrameBg, tokens::kBgControl},
    {ImGuiCol_FrameBgHovered, tokens::kBgControlHover},
    {ImGuiCol_FrameBgActive, tokens::kBgControlActive},

    {ImGuiCol_Button, tokens::kBgControl},
    {ImGuiCol_ButtonHovered, tokens::kBgControlHover},
    {ImGuiCol_ButtonActive, tokens::kBgControlActive},

    // Keep the thumb visible whenever content overflows, with stronger interaction feedback.
    {ImGuiCol_ScrollbarBg, tokens::kTransparent},
    {ImGuiCol_ScrollbarGrab, tokens::kScrollbar},
    {ImGuiCol_ScrollbarGrabHovered, tokens::kScrollbarHover},
    {ImGuiCol_ScrollbarGrabActive, tokens::kScrollbarActive},

    // Native sliders remain available for narrow rows and for text input.
    {ImGuiCol_SliderGrab, tokens::kTextSecondary},
    {ImGuiCol_SliderGrabActive, tokens::kAccent},
    {ImGuiCol_InputTextCursor, tokens::kAccent},
    {ImGuiCol_NavCursor, tokens::kAccentStrong},
    {ImGuiCol_TextSelectedBg, tokens::kAccentHalo},

    {ImGuiCol_NavWindowingHighlight, tokens::kNavHighlight},
    {ImGuiCol_NavWindowingDimBg, tokens::kNavDim},
    {ImGuiCol_ModalWindowDimBg, tokens::kModalDim},
};

// Override the metrics and palette for the panel and its controls.
inline void ApplyPanelStyle() {
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowBorderSize = 0.f;
  style.ChildBorderSize = 0.f;
  style.FrameBorderSize = 0.f;
  style.PopupBorderSize = 1.f;

  const float step = RowGap();
  style.WindowRounding = PanelRadius();
  style.ChildRounding = SurfaceRadius();
  style.PopupRounding = SurfaceRadius();
  style.ScrollbarRounding = ControlRadius();
  style.WindowPadding = ImVec2(CardGap(), CardInset());
  // Shared frame height: 18 px text + 7 px padding at the top and bottom at 100% scaling.
  // Derive vertical padding from the scaled font for native and custom controls alike.
  const float font = ImGui::GetFontSize();
  const float frame_height = std::round(tokens::kControlHeight * font / tokens::kBodyFont);
  style.FramePadding = ImVec2(BlockGap(), (frame_height - font) * 0.5f);
  style.FrameRounding = ControlRadius();
  style.GrabRounding = ControlRadius();
  style.ItemSpacing = ImVec2(step, step);
  style.ItemInnerSpacing = ImVec2(step, step);

  style.ScrollbarSize = step;
  style.ScrollbarPadding = 0.f;

  style.DisabledAlpha = tokens::kDisabledAlpha;
  style.HoverDelayNormal = tokens::kTooltipDelay;

  for (const SlotColor& entry : kPalette) {
    style.Colors[entry.slot] = entry.color;
  }
}

}  // namespace detail

// The panel's type and style, scoped to its frames. The type follows the display's DPI alone: a resize may clip or
// uncover the panel, but it never rescales the words and controls inside it.
class PanelStyle {
 public:
  explicit PanelStyle(unsigned dpi) : saved_(ImGui::GetStyle()) {
    const float scale = dpi != 0 ? static_cast<float>(dpi) / tokens::kDefaultDpi : 1.f;
    auto& style = ImGui::GetStyle();
    style.FontScaleMain = style.FontScaleDpi = 1.f;
    ImGui::PushFont(nullptr, std::round((std::min)(tokens::kBodyFont * scale, tokens::kMaxFont)));
    detail::ApplyPanelStyle();
  }
  PanelStyle(const PanelStyle&) = delete;
  PanelStyle& operator=(const PanelStyle&) = delete;
  ~PanelStyle() {
    ImGui::PopFont();
    ImGui::GetStyle() = saved_;
  }

 private:
  ImGuiStyle saved_;
};

}  // namespace uplift::ui::style
