#include "addon/streamline_present.hpp"
#include "fg_host/streamline_sr.hpp"

#include <winternl.h>
#include <sl_core_api.h>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <mutex>

namespace uplift::addon::streamline {
namespace {
using GetProc = FARPROC (WINAPI*)(HMODULE, LPCSTR);
const GetProc system_get_proc = &GetProcAddress;
std::atomic<HMODULE> early_self{nullptr}, early_interposer{nullptr};
std::atomic<PFun_slInit*> early_init{nullptr};
std::once_flag activate;
std::atomic<bool> bootstrapped{false};

sl::Result EarlyInit(const sl::Preferences& preferences, uint64_t version) {
  const auto original = early_init.load(std::memory_order_acquire);
  if (!original) return sl::Result::eErrorNotInitialized;
  bool ready = false;
  try {
    std::call_once(activate, [] {
      wchar_t path[32768]{};
      const auto self = early_self.load(std::memory_order_acquire);
      const DWORD n = GetModuleFileNameW(self, path, static_cast<DWORD>(std::size(path)));
      if (n && n < std::size(path)) fg_host::Configure(true, std::filesystem::path(path).parent_path());
      // This runs on slInit's application thread, after the loader has returned.
      StartEarly(self);
    });
    ready = Installed();
  } catch (...) { return original(preferences, version); }
  if (!ready) return original(preferences, version);
  bootstrapped.store(true, std::memory_order_release);
  // The export is now intercepted normally. Never install MinHook from GetProcAddress or DllMain.
  const auto entry = reinterpret_cast<PFun_slInit*>(system_get_proc(early_interposer.load(std::memory_order_acquire), "slInit"));
  return entry ? entry(preferences, version) : original(preferences, version);
}
bool Remember(HMODULE module, FARPROC original) {
  if (!module || !original) return false;
  HMODULE expected = nullptr;
  if (!early_interposer.compare_exchange_strong(expected, module) && expected != module) return false;
  auto init = reinterpret_cast<PFun_slInit*>(original);
  auto empty = static_cast<PFun_slInit*>(nullptr);
  early_init.compare_exchange_strong(empty, init);
  return true;
}
__declspec(noinline) bool IsStreamline(HMODULE module) {
  wchar_t path[32768]{};
  const DWORD n = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
  const wchar_t* file = n && n < std::size(path) ? wcsrchr(path, L'\\') : nullptr;
  return file && !_wcsicmp(file + 1, L"sl.interposer.dll") && system_get_proc(module, "slGetNativeInterface");
}
FARPROC WINAPI EarlyGetProc(HMODULE module, LPCSTR name) {
  const FARPROC original = system_get_proc(module, name);
  if (Installed() || !original || reinterpret_cast<uintptr_t>(name) <= 0xffffu || std::strcmp(name, "slInit") || !IsStreamline(module)) return original;
  return Remember(module, original) ? reinterpret_cast<FARPROC>(&EarlyInit) : original;
}
void PatchDependencies(HMODULE module);
HMODULE WINAPI EarlyLoadLibraryW(LPCWSTR path) {
  const auto module = LoadLibraryW(path);
  if (module && !bootstrapped.load(std::memory_order_acquire)) PatchDependencies(module);
  return module;
}
HMODULE WINAPI EarlyLoadLibraryA(LPCSTR path) {
  const auto module = LoadLibraryA(path);
  if (module && !bootstrapped.load(std::memory_order_acquire)) PatchDependencies(module);
  return module;
}
HMODULE WINAPI EarlyLoadLibraryExW(LPCWSTR path, HANDLE file, DWORD flags) {
  const auto module = LoadLibraryExW(path, file, flags);
  if (module && !bootstrapped.load(std::memory_order_acquire) && !(flags & (DONT_RESOLVE_DLL_REFERENCES | LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE))) PatchDependencies(module);
  return module;
}
HMODULE WINAPI EarlyLoadLibraryExA(LPCSTR path, HANDLE file, DWORD flags) {
  const auto module = LoadLibraryExA(path, file, flags);
  if (module && !bootstrapped.load(std::memory_order_acquire) && !(flags & (DONT_RESOLVE_DLL_REFERENCES | LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE))) PatchDependencies(module);
  return module;
}
void Replace(ULONG_PTR* slot, FARPROC replacement) {
  if (*slot == reinterpret_cast<ULONG_PTR>(replacement)) return;
  DWORD previous = 0;
  if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previous)) return;
  InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), reinterpret_cast<void*>(replacement));
  DWORD ignored = 0;
  VirtualProtect(slot, sizeof(*slot), previous, &ignored);
}
IMAGE_IMPORT_DESCRIPTOR* Imports(HMODULE module) {
  if (!module || (reinterpret_cast<uintptr_t>(module) & 3) || module == early_self.load(std::memory_order_relaxed)) return nullptr;
  // Only application modules need the bootstrap. Patching Windows DLL imports can
  // intercept loader internals and extends the hook to unrelated system activity.
  wchar_t windows[32768]{}, path[32768]{};
  const UINT length = GetSystemWindowsDirectoryW(windows, static_cast<UINT>(std::size(windows)));
  const DWORD n = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
  if (!n || n >= std::size(path)) return nullptr;
  if (length && length < std::size(windows) && n > length && path[length] == L'\\'
      && !_wcsnicmp(path, windows, length)) return nullptr;
  auto* base = reinterpret_cast<unsigned char*>(module);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return nullptr;
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
  const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  return directory.VirtualAddress && directory.Size >= sizeof(IMAGE_IMPORT_DESCRIPTOR)
      ? reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress) : nullptr;
}
void PatchModule(HMODULE module) {
  auto* imports = Imports(module);
  if (!imports) return;
  auto* base = reinterpret_cast<unsigned char*>(module);
  for (auto* item = imports; item->Name; ++item) {
    if (!item->FirstThunk) continue;
    const char* library = reinterpret_cast<const char*>(base + item->Name);
    auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + item->FirstThunk);
    const auto* names = item->OriginalFirstThunk ? reinterpret_cast<const IMAGE_THUNK_DATA*>(base + item->OriginalFirstThunk) : nullptr;
    for (size_t i = 0; slots[i].u1.Function; ++i) {
      const char* name = names && !IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)
          ? reinterpret_cast<const char*>(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData)->Name) : nullptr;
      const auto address = reinterpret_cast<FARPROC>(slots[i].u1.Function);
      FARPROC replacement = nullptr;
      if ((name && !std::strcmp(name, "GetProcAddress")) || address == reinterpret_cast<FARPROC>(system_get_proc)) replacement = reinterpret_cast<FARPROC>(&EarlyGetProc);
      else if (name && !std::strcmp(name, "LoadLibraryW")) replacement = reinterpret_cast<FARPROC>(&EarlyLoadLibraryW);
      else if (name && !std::strcmp(name, "LoadLibraryA")) replacement = reinterpret_cast<FARPROC>(&EarlyLoadLibraryA);
      else if (name && !std::strcmp(name, "LoadLibraryExW")) replacement = reinterpret_cast<FARPROC>(&EarlyLoadLibraryExW);
      else if (name && !std::strcmp(name, "LoadLibraryExA")) replacement = reinterpret_cast<FARPROC>(&EarlyLoadLibraryExA);
      else if (name && !std::strcmp(name, "slInit") && !_stricmp(library, "sl.interposer.dll") && Remember(GetModuleHandleA(library), address)) replacement = reinterpret_cast<FARPROC>(&EarlyInit);
      if (replacement) Replace(&slots[i].u1.Function, replacement);
    }
  }
}
void PatchDependencies(HMODULE root) {
  // A freshly loaded DLL may obtain slInit in a dependency. Follow only its retained import
  // graph; do not walk the process loader list without the loader lock here.
  HMODULE modules[128]{root};
  size_t size = 1;
  for (size_t i = 0; i < size; ++i) {
    PatchModule(modules[i]);
    auto* imports = Imports(modules[i]);
    if (!imports) continue;
    auto* base = reinterpret_cast<const unsigned char*>(modules[i]);
    for (auto* item = imports; item->Name && size < std::size(modules); ++item) {
      const auto next = GetModuleHandleA(reinterpret_cast<const char*>(base + item->Name));
      if (!next) continue;
      size_t found = 0;
      while (found < size && modules[found] != next) ++found;
      if (found == size) modules[size++] = next;
    }
  }
}
}  // namespace

bool PrepareEarlyImports(HMODULE self) {
  // Called with the loader lock held. Use only stack storage and atomic IAT writes: no
  // MinHook, thread creation/suspension, logging, filesystem objects, or runtime mutexes.
  HMODULE pin = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(self), &pin)) return false;
  early_self.store(self, std::memory_order_release);
  const auto* peb = NtCurrentTeb()->ProcessEnvironmentBlock;
  if (!peb || !peb->Ldr) return false;
  auto* head = &peb->Ldr->InMemoryOrderModuleList;
  for (auto* link = head->Flink; link != head; link = link->Flink) {
    const auto* entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
    PatchModule(static_cast<HMODULE>(entry->DllBase));
  }
  return true;
}
}  // namespace uplift::addon::streamline
