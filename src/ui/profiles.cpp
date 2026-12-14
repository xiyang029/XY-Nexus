#include "ui/profiles.hpp"
#include <Windows.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <stdexcept>
#include <unordered_set>
#include "ui/settings_schema.hpp"

namespace nexus::ui {
namespace {
namespace fs = std::filesystem;
unsigned GroupOf(const SettingDescriptor& d) {
  using S = SettingSection;
  const auto k = d.key;
  if (d.kind == SettingKind::TEXT || (d.flags & (setting_flags::BOOKKEEPING | setting_flags::PASS_STAGE))) return 0;
  if (d.section == S::DLSS_REFLEX) {
    if (k == "AddFrameGeneration" || k == "DLSSFGPreset" || k == "FGMultiplier" || k.starts_with("DynamicMFG") ||
        k == "XmxGenerator" || k == "SmoothMotion") return Profiles::Frames;
    return Profiles::Dlss;
  }
  if (d.pass || d.section == S::LOOK || d.section == S::RESULT || d.section == S::LIMITS ||
      k == "PassCount" || k == "Preset" || k.starts_with("KeepFaces") || k.starts_with("Face") ||
      k == "TransferStrength" || k == "ColorStrength") return Profiles::Look;
  return 0;
}

fs::path File(const fs::path& dir, const std::string& name) {
  if (dir.empty() || name.empty() || name.size() > 160 || name.front() == ' ' || name.back() == ' ' ||
      name.back() == '.' || name.find_first_of("<>:\"/\\|?*#") != std::string::npos ||
      std::ranges::any_of(name, [](unsigned char c){ return c < 32; })) throw std::invalid_argument("name");
  auto stem = name.substr(0, name.find('.'));
  for (auto& c : stem) if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
      ((stem.starts_with("COM") || stem.starts_with("LPT")) && stem.size() == 4 && isdigit(static_cast<unsigned char>(stem[3]))))
    throw std::invalid_argument("name");
  return dir / fs::path(std::u8string(reinterpret_cast<const char8_t*>(name.data()), name.size()) + u8".ini");
}

bool Apply(Settings& target, const Settings& source, unsigned groups) {
  bool restart = false;
  for (const auto& d : SettingsSchema()) {
    if (!(GroupOf(d) & groups) || d.get(target) == d.get(source)) continue;
    if ((d.flags & setting_flags::NEXT_START) || d.key == "AddFrameGeneration" || d.key == "SmoothMotion" ||
        d.key.starts_with("DLSS") || d.key == "RayReconstructionPreset") restart = true;
    d.set(target, d.get(source));
  }
  return restart;
}

void Write(const fs::path& file, const std::string& data, bool replace) {
  fs::create_directories(file.parent_path());
  auto tmp = file;
  tmp += std::format(L".{}.{}.tmp", GetCurrentProcessId(), GetCurrentThreadId());
  HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("create");
  DWORD n = 0;
  const bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &n, nullptr) && n == data.size() && FlushFileBuffers(h);
  if (!CloseHandle(h) || !ok || !MoveFileExW(tmp.c_str(), file.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0)) {
    const auto error = GetLastError();
    DeleteFileW(tmp.c_str());
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) throw std::runtime_error("exists");
    throw std::runtime_error("write");
  }
}
}  // namespace

bool Profiles::modified(const Settings& s) const {
  if (active.name.empty()) return false;
  for (const auto& d : SettingsSchema())
    if ((GroupOf(d) & active.groups) && d.get(s) != d.get(active.values)) return true;
  return false;
}

void Profiles::refresh() {
  std::vector<std::string> files;
  if (!directory.empty() && fs::exists(directory)) {
    for (const auto& entry : fs::directory_iterator(directory)) {
      if (!entry.is_regular_file() || entry.is_symlink() || entry.path().extension() != L".ini") continue;
      const auto stem = entry.path().stem().u8string();
      std::string name(stem.begin(), stem.end());
      try { File(directory, name); } catch (const std::invalid_argument&) { continue; }
      files.push_back(name);
    }
  }
  std::ranges::sort(files);
  names.swap(files);
  const auto missing = [&](const std::string& name) { return !std::ranges::binary_search(names, name); };
  if (missing(selected)) selected = names.empty() ? "" : names.front();
  if (!active.name.empty() && missing(active.name)) active = {};
  if (undo && !undo->previous.name.empty() && missing(undo->previous.name)) undo->previous = {};
}

void Profiles::save(const Settings& s, std::string name, bool overwrite) {
  if (scope == 0 || scope > 7) throw std::invalid_argument("scope");
  auto file = File(directory, name);
  if (overwrite && (name != selected || !fs::is_regular_file(file))) throw std::runtime_error("missing");
  std::string data = std::format("[NexusProfile]\nVersion=1\nGroups={}\n", scope);
  for (const auto& d : SettingsSchema()) {
    if (!(GroupOf(d) & scope)) continue;
    const auto value = d.kind == SettingKind::FLOAT ? std::format("{}", static_cast<float>(d.get(s)))
                                                    : std::format("{}", static_cast<uint32_t>(d.get(s)));
    data += std::format("{}={}\n", d.key, value);
  }
  Write(file, data, overwrite);
  active = {name, s, scope};
  // Undo restores the original settings, but compares them with the file as saved now.
  if (undo && undo->previous.name == name) undo->previous = active;
  selected = name;
  refresh();
}

void Profiles::renameSelected(std::string name) {
  const auto from = File(directory, selected), to = File(directory, name);
  if (!MoveFileW(from.c_str(), to.c_str())) throw std::runtime_error(fs::exists(to) ? "exists" : "rename");
  if (active.name == selected) active.name = name;
  if (undo && undo->previous.name == selected) undo->previous.name = name;
  selected = name;
  refresh();
}

void Profiles::eraseSelected() {
  if (!DeleteFileW(File(directory, selected).c_str())) throw std::runtime_error("delete");
  refresh();
}

void Profiles::load(Settings& s) {
  if (!canLoad()) return;
  const auto file = File(directory, selected);
  if (fs::file_size(file) > 65536) throw std::runtime_error("invalid");
  std::ifstream stream(file);
  if (!stream) throw std::runtime_error("open");
  Settings next = s;
  std::string line;
  std::unordered_set<std::string_view> seen;
  if (!std::getline(stream, line) || line != "[NexusProfile]" || !std::getline(stream, line) || line != "Version=1" ||
      !std::getline(stream, line) || !line.starts_with("Groups=") || line.size() != 8 || line[7] < '1' || line[7] > '7')
    throw std::runtime_error("invalid");
  const unsigned groups = line[7] - '0';
  while (std::getline(stream, line)) {
    if (line.empty() || line.front() == ';') continue;
    const auto eq = line.find('=');
    const auto* d = FindSetting(std::string_view(line).substr(0, eq));
    if (eq == line.npos || !d || !(GroupOf(*d) & groups) || !seen.insert(d->key).second ||
        ApplySettingText(next, *d, std::string_view(line).substr(eq + 1)) != std::errc{}) throw std::runtime_error("invalid");
  }
  if (!stream.eof()) throw std::runtime_error("read");
  for (const auto& d : SettingsSchema())
    if ((GroupOf(d) & groups) && !seen.contains(d.key)) throw std::runtime_error("invalid");
  undo = Undo{active, s, groups};
  active = {selected, next, groups};
  scope = groups;
  restart = Apply(s, next, groups);
}

void Profiles::revert(Settings& s) {
  if (!undo) return;
  restart = Apply(s, undo->values, undo->groups);
  active = std::move(undo->previous);
  undo.reset();
}
}  // namespace nexus::ui
