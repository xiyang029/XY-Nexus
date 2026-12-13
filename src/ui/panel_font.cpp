#include "ui/panel_font.hpp"

#include <Windows.h>

#include <filesystem>

namespace uplift::ui {

bool LoadPanelTypeface() {
  auto& io = ImGui::GetIO();
  io.Fonts->UserData = nullptr;
  wchar_t windows_dir[MAX_PATH]{};
  const UINT length = GetWindowsDirectoryW(windows_dir, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) return false;
  const auto fonts = std::filesystem::path(windows_dir) / L"Fonts";
  io.FontDefault = io.Fonts->AddFontFromFileTTF((fonts / L"msyh.ttc").string().c_str(), 0.f);
  io.Fonts->UserData = io.Fonts->AddFontFromFileTTF((fonts / L"msyhbd.ttc").string().c_str(), 0.f);
  return io.FontDefault != nullptr && io.Fonts->UserData != nullptr;
}

ImFont* PanelBoldFont() { return static_cast<ImFont*>(ImGui::GetIO().Fonts->UserData); }

}  // namespace uplift::ui
