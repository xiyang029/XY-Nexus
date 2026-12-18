#include "ui/panel_context.hpp"

#include <Windows.h>

#include <imgui_internal.h>

#include <algorithm>

#include "ui/overlay.hpp"
#include "ui/panel_font.hpp"

namespace nexus::ui {
namespace {

class ContextScope {
 public:
  explicit ContextScope(ImGuiContext* context) : previous_(ImGui::GetCurrentContext()) { ImGui::SetCurrentContext(context); }
  ~ContextScope() { ImGui::SetCurrentContext(previous_); }
 private:
  ImGuiContext* previous_;
};

bool SyncAtlas(ImDrawData& data, PanelFrameSink& sink) {
  bool ready = true;
  for (ImTextureData* texture : *data.Textures) {
    switch (texture->Status) {
      case ImTextureStatus_WantCreate: {
        const auto id = sink.CreateAtlas(texture->GetPixels(), texture->Width, texture->Height, texture->GetPitch());
        if (id != ImTextureID_Invalid) {
          texture->SetTexID(id);
          texture->SetStatus(ImTextureStatus_OK);
        } else {
          ready = false;
        }
        break;
      }
      case ImTextureStatus_WantUpdates: {
        const auto& rect = texture->UpdateRect;
        if (sink.UpdateAtlas(texture->GetTexID(), texture->GetPixelsAt(rect.x, rect.y), texture->GetPitch(),
                             rect.x, rect.y, rect.w, rect.h)) {
          texture->SetStatus(ImTextureStatus_OK);
        } else {
          ready = false;
        }
        break;
      }
      case ImTextureStatus_WantDestroy:
        if (texture->UnusedFrames > 0) {
          sink.RetireAtlas(texture->GetTexID());
          texture->SetTexID(ImTextureID_Invalid);
          texture->SetStatus(ImTextureStatus_Destroyed);
        }
        break;
      default:
        break;
    }
  }
  return ready;
}

}  // namespace

PanelContext::~PanelContext() {
  if (context_) ImGui::DestroyContext(context_);
}

bool PanelContext::DrawFrame(const PanelInput& input, PanelFrameSink& sink, void* window, const OverlayView& view,
                             Settings* settings, OverlayState* state) {
  if (input.width <= 0.f || input.height <= 0.f) return false;
  const ContextScope context_scope(context_);
  if (!context_) {
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags = ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    io.ConfigFlags = ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::GetMainViewport()->PlatformHandleRaw = window;
    LoadPanelTypeface();
  }
  auto& io = ImGui::GetIO();
  // Lay out in client pixels so a stretched swapchain cannot distort the panel.
  ImVec2 display(input.width, input.height);
  RECT client{};
  if (window && GetClientRect(static_cast<HWND>(window), &client) && client.right > client.left && client.bottom > client.top) {
    display = {static_cast<float>(client.right - client.left), static_cast<float>(client.bottom - client.top)};
  }
  const ImVec2 scale(input.width / display.x, input.height / display.y);
  const bool scaled = scale.x != 1.f || scale.y != 1.f;
  io.DisplaySize = display;
  io.DeltaTime = (std::max)(input.dt, 0.0001f);
  // The events below are queued by this bridge after the host has already run its
  // NewFrame. Always trickle them so a press and release sampled in one host frame
  // are delivered to the private context in order.
  io.ConfigInputTrickleEventQueue = true;
  io.AddFocusEvent(input.focused);
  ImVec2 mouse(input.mouse_x, input.mouse_y);
  if (scaled && ImGui::IsMousePosValid(&mouse)) mouse = {mouse.x / scale.x, mouse.y / scale.y};
  const bool draw_cursor = input.focused && !input.cursor_visible;
  if (draw_cursor && window && (mouse.x < 0.f || mouse.y < 0.f || mouse.x >= display.x || mouse.y >= display.y)) {
    // A game can hide the pointer and leave the host with an off-screen position.
    POINT pos{};
    if (GetCursorPos(&pos) && ScreenToClient(static_cast<HWND>(window), &pos) && PtInRect(&client, pos)) {
      mouse = {static_cast<float>(pos.x), static_cast<float>(pos.y)};
    }
  }
  io.AddMousePosEvent(mouse.x, mouse.y);
  for (int i = 0; i < IM_ARRAYSIZE(input.mouse_down); ++i) {
    // ReShade retains the release when a whole click happens between polls. Queue the missing
    // down before the up so ImGui can deliver them on separate frames at the sampled position.
    if (!suspended_ && input.focused && input.mouse_released[i] && !previous_mouse_down_[i] && !input.mouse_down[i]) {
      io.AddMouseButtonEvent(i, true);
    }
    io.AddMouseButtonEvent(i, input.mouse_down[i]);
    previous_mouse_down_[i] = input.mouse_down[i];
  }
  io.AddMouseWheelEvent(input.wheel_x, input.wheel_y);
  io.AddKeyEvent(ImGuiMod_Ctrl, input.ctrl);
  io.AddKeyEvent(ImGuiMod_Shift, input.shift);
  io.AddKeyEvent(ImGuiMod_Alt, input.alt);
  io.AddKeyEvent(ImGuiMod_Super, input.super);
  for (size_t i = 0; i < input.keys.size(); ++i) {
    const auto key = static_cast<ImGuiKey>(ImGuiKey_NamedKey_BEGIN + i);
    if (key >= ImGuiKey_MouseLeft) break;  // ImGui derives mouse aliases from mouse events.
    io.AddKeyEvent(key, input.keys[i]);
  }
  for (const auto c : input.characters) io.AddInputCharacter(c);
  suspended_ = false;

  ImGui::NewFrame();
  const bool edited = DrawOverlayWindow(view, settings, state, window, draw_cursor);
  ImGui::Render();
  auto& data = *ImGui::GetDrawData();
  if (!SyncAtlas(data, sink)) {
    state->panel_drew = false;  // Do not block game input when the panel could not be rendered.
    return edited;
  }
  for (auto* list : data.CmdLists) {
    // Convert vertices and clipping together back to the host display coordinates.
    if (scaled) {
      for (auto& vertex : list->VtxBuffer) {
        vertex.pos.x *= scale.x;
        vertex.pos.y *= scale.y;
      }
    }
    for (const auto& cmd : list->CmdBuffer) {
      if (cmd.UserCallback || !cmd.ElemCount || cmd.GetTexID() == ImTextureID_Invalid) continue;
      const float clip[] = {cmd.ClipRect.x * scale.x, cmd.ClipRect.y * scale.y,
                            cmd.ClipRect.z * scale.x, cmd.ClipRect.w * scale.y};
      sink.Draw(cmd.GetTexID(), clip, list->VtxBuffer.Data + cmd.VtxOffset,
                {list->IdxBuffer.Data + cmd.IdxOffset, cmd.ElemCount});
    }
  }
  return edited;
}

void PanelContext::Suspend() {
  std::fill_n(previous_mouse_down_, IM_ARRAYSIZE(previous_mouse_down_), false);
  if (!context_ || suspended_) return;
  const ContextScope scope(context_);
  auto& io = ImGui::GetIO();
  io.ClearEventsQueue();
  io.ClearInputKeys();
  io.ClearInputMouse();
  ImGui::ClearActiveID();
  ImGui::ClearDragDrop();
  if (!ImGui::GetCurrentContext()->OpenPopupStack.empty()) ImGui::ClosePopupToLevel(0, false);
  suspended_ = true;
}

}  // namespace nexus::ui
