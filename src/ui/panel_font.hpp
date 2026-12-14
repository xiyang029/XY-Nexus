#pragma once

#include <imgui.h>

namespace nexus::ui {

// Load Microsoft YaHei regular and bold faces into the current (Nexus-owned) ImGui context.
// The panel reserves its font atlas UserData for the bold face.
bool LoadPanelTypeface();
ImFont* PanelBoldFont();

}  // namespace nexus::ui
