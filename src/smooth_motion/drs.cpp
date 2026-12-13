#include "smooth_motion/drs.hpp"

#include <shlobj.h>
#include <nvapi.h>
#include <algorithm>
#include <array>
#include <cwctype>
#include <charconv>
#include <optional>

namespace uplift::smooth_motion {
namespace {
constexpr NvU32 kEnabled = 0xB0D384C0u;
constexpr NvU32 kApiMask = 0xB0CC0875u;
constexpr NvU32 kAllApis = 7;
using Override = std::optional<NvU32>;

struct Session {
  NvDRSSessionHandle handle{};
  ~Session() {
    if (handle) NvAPI_DRS_DestroySession(handle);
    NvAPI_Unload();
  }
};

bool EnsureProgramData() {
  if (GetEnvironmentVariableW(L"ALLUSERSPROFILE", nullptr, 0) > 1) return true;
  PWSTR path = nullptr;
  const bool ok = SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &path)) &&
                  SetEnvironmentVariableW(L"ALLUSERSPROFILE", path);
  CoTaskMemFree(path);
  return ok;
}

bool CopyName(NvAPI_UnicodeString& out, const std::wstring& name) {
  if (name.empty() || name.size() >= std::size(out)) return false;
  std::copy(name.begin(), name.end(), out);
  out[name.size()] = 0;
  return true;
}

std::string Encode(Override value) { return value ? std::to_string(*value) : "-"; }
bool Decode(std::string_view text, NvU32& out) {
  if (text == "-") return true;
  NvU32 value{};
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, value);
  if (result.ec != std::errc{} || result.ptr != end) return false;
  out = value;
  return true;
}
}  // namespace

std::string BackupKey(const std::filesystem::path& executable) {
  uint64_t hash = 14695981039346656037ull;
  for (auto c : executable.native()) hash = (hash ^ towlower(c)) * 1099511628211ull;
  return "SmoothMotionDRS_" + std::to_string(hash);
}

int SyncProfile(const std::filesystem::path& executable, Mode mode, std::string& backup) {
  if (mode == Mode::DRIVER && backup.empty()) return NVAPI_OK;
  if (mode != Mode::DRIVER && mode != Mode::ON && mode != Mode::OFF) return NVAPI_INVALID_ARGUMENT;
  if (!executable.is_absolute() || executable.filename().empty()) return NVAPI_INVALID_ARGUMENT;
  // Absent settings ("-") keep these defaults because 621.47 rejects deletion of the private IDs.
  std::array<NvU32, 2> target{mode == Mode::ON ? 1u : 0u, kAllApis};
  if (mode == Mode::DRIVER) {
    const std::string_view saved(backup);
    const auto split = saved.find(':');
    if (split == saved.npos || !Decode(saved.substr(0, split), target[0]) ||
        !Decode(saved.substr(split + 1), target[1])) return NVAPI_INVALID_ARGUMENT;
  }
  if (!EnsureProgramData()) return NVAPI_ACCESS_DENIED;
  auto status = NvAPI_Initialize();
  if (status != NVAPI_OK) return status;
  Session session;
  // The SDK entry points reject the Smooth Motion IDs on 621.47. Use the
  // extended DRS entry points for both the snapshot and the write.
  using Query = void*(__cdecl*)(unsigned);
  using Read = NvAPI_Status(__cdecl*)(NvDRSSessionHandle, NvDRSProfileHandle, unsigned, NVDRS_SETTING*, unsigned*);
  using Write = NvAPI_Status(__cdecl*)(NvDRSSessionHandle, NvDRSProfileHandle, NVDRS_SETTING*, unsigned, unsigned);
  auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"nvapi64.dll"), "nvapi_QueryInterface"));
  if (!query) return NVAPI_NO_IMPLEMENTATION;
  auto read = reinterpret_cast<Read>(query(0xEA99498D));
  auto write = reinterpret_cast<Write>(query(0x8A2CF5F5));
  if (!read || !write) return NVAPI_NO_IMPLEMENTATION;
  status = NvAPI_DRS_CreateSession(&session.handle);
  if (status != NVAPI_OK) return status;
  const auto s = session.handle;
  status = NvAPI_DRS_LoadSettings(s);
  if (status != NVAPI_OK) return status;

  NvDRSProfileHandle profile{};
  NvAPI_UnicodeString path{};
  if (!CopyName(path, executable.native())) return NVAPI_INVALID_ARGUMENT;
  NVDRS_APPLICATION app{};
  app.version = NVDRS_APPLICATION_VER;
  status = NvAPI_DRS_FindApplicationByName(s, path, &profile, &app);
  bool dirty = false;
  if (status == NVAPI_EXECUTABLE_NOT_FOUND) {
    if (mode == Mode::DRIVER) {
      backup.clear();
      return NVAPI_OK;
    }
    const auto name = executable.filename().native();
    NVDRS_PROFILE info{};
    info.version = NVDRS_PROFILE_VER;
    app = {};
    app.version = NVDRS_APPLICATION_VER;
    if (!CopyName(info.profileName, L"Uplift - " + name) || !CopyName(app.appName, name))
      return NVAPI_INVALID_ARGUMENT;
    status = NvAPI_DRS_CreateProfile(s, &info, &profile);
    if (status != NVAPI_OK) return status;
    status = NvAPI_DRS_CreateApplication(s, profile, &app);
    dirty = true;
  }
  if (status != NVAPI_OK) return status;
  if (!profile) return NVAPI_PROFILE_NOT_FOUND;

  constexpr std::array ids{kEnabled, kApiMask};
  std::array<Override, 2> original{};
  for (size_t i = 0; i < ids.size(); ++i) {
    NVDRS_SETTING value{};
    value.version = NVDRS_SETTING_VER;
    unsigned flags = 0;
    status = read(s, profile, ids[i], &value, &flags);
    if (status == NVAPI_OK) {
      if (value.settingType != NVDRS_DWORD_TYPE) return NVAPI_INVALID_ARGUMENT;
      original[i] = value.u32CurrentValue;
    } else if (status != NVAPI_SETTING_NOT_FOUND) return status;
    if (original[i] == target[i] && value.settingLocation == NVDRS_CURRENT_PROFILE_LOCATION) continue;
    value = {};
    value.version = NVDRS_SETTING_VER;
    value.settingId = ids[i];
    value.settingType = NVDRS_DWORD_TYPE;
    value.u32CurrentValue = target[i];
    status = write(s, profile, &value, 0, 0);
    if (status != NVAPI_OK) return status;
    dirty = true;
  }
  if (dirty) {
    status = NvAPI_DRS_SaveSettings(s);
    if (status != NVAPI_OK) return status;
  }
  if (mode == Mode::DRIVER) backup.clear();
  else if (backup.empty()) backup = Encode(original[0]) + ":" + Encode(original[1]);
  return NVAPI_OK;
}
}  // namespace uplift::smooth_motion
