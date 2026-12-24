// zFastSaveLoad - work that can wait, or that another thread can do, while a save is loaded.
//
//  FastLoadCopy      the first step of a load copies the slot into the folder "current", 24 MB. Another thread copies the large
//                    files while the main thread deletes the old world, and the main thread waits for it (join) before it opens
//                    the first of them
//  FastMonitorLookup the graphics driver asks Windows for all monitors for every picture: about 5 % of the time while playing

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <string>
#include <map>
#include <tuple>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_LoadCopy, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

static bool Active(OptId o) { return g_optOn[o] && InSession() && IsMainThread(); }

// =====================================================================================================
// FastLoadCopy
// =====================================================================================================
struct Copy { std::string from, to; bool ok; };
static std::vector<Copy> g_copies;
static HANDLE g_worker = nullptr;
static bool g_collecting = false;
static const DWORD kLarge = 256 * 1024;

// only Windows functions: nothing of the engine may run here
static DWORD WINAPI CopyWorker(void*) {
  static char buffer[64 * 1024];
  for (Copy& c : g_copies) {
    c.ok = CopyFileA(c.from.c_str(), c.to.c_str(), FALSE) != 0;
    if (!c.ok) continue;
    // The virus scanner checks a new file when it is opened for the first time: do that here as well.
    HANDLE f = CreateFileA(c.to.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) continue;
    DWORD n = 0;
    while (ReadFile(f, buffer, sizeof(buffer), &n, nullptr) && n) {}
    CloseHandle(f);
  }
  return 0;
}

// called by the hook of zFILE_FILE::FileCopy. true = this file will be copied later
bool LoadCopy_Take(const std::string& source, const std::string& to) {
  if (!g_collecting) return false;
  // paths of the engine may start at the game folder
  static const std::string root = [] {
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string s = exe;
    for (int i = 0; i < 2; i++) s = s.substr(0, s.find_last_of('\\'));
    return s;
  }();
  const std::string from = !source.empty() && source[0] == '\\' ? root + source : source;
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (!GetFileAttributesExA(from.c_str(), GetFileExInfoStandard, &a) || a.nFileSizeLow < kLarge) return false;
  g_copies.push_back({ from, to, false });
  return true;
}
bool LoadCopy_Collecting() { return g_collecting; }

void LoadCopy_Begin() { LoadCopy_Join(); g_copies.clear(); g_collecting = Active(OPT_LoadCopy) && SessionKind() == K_LOAD; }

static void CopyNow(Copy& c) {
  if (!CopyFileA(c.from.c_str(), c.to.c_str(), FALSE)) Diag::Log("!!! FastLoadCopy: %s could not be copied (error %lu)", c.from.c_str(), GetLastError());
}

void LoadCopy_End() {
  g_collecting = false;
  if (g_copies.empty()) return;
  g_worker = CreateThread(nullptr, 0, CopyWorker, nullptr, 0, nullptr);
  if (!g_worker) { for (Copy& c : g_copies) CopyNow(c); g_copies.clear(); }
}

void LoadCopy_Join() {
  if (!g_worker) return;
  LARGE_INTEGER a, b, f;
  QueryPerformanceCounter(&a);
  WaitForSingleObject(g_worker, INFINITE);
  QueryPerformanceCounter(&b);
  QueryPerformanceFrequency(&f);
  CloseHandle(g_worker);
  g_worker = nullptr;
  S.copiesLater += (long)g_copies.size();
  S.copyWaitUs += (long)((b.QuadPart - a.QuadPart) * 1000000 / f.QuadPart);
  for (Copy& c : g_copies) if (!c.ok) CopyNow(c);
  g_copies.clear();
}

void LoadCopy_JoinFor(void* file) {
  if (!g_worker) return;
  if (file) {
    zSTRING path = ((zFILE_FILE*)file)->GetFullPath();
    const char* s = path.ToChar(), * name = s ? strrchr(s, '\\') : nullptr;
    bool ours = !name;
    for (Copy& c : g_copies) ours = ours || _stricmp(name, c.to.c_str() + c.to.find_last_of('\\')) == 0;
    if (!ours) return;
  }
  LoadCopy_Join();
}

// =====================================================================================================
// FastMonitorLookup - USER32!EnumDisplayDevicesA
// The answers are remembered for one second, so a monitor that is plugged in or switched off is noticed soon enough.
// =====================================================================================================
struct DeviceKey { std::string name; bool noName; DWORD index, flags, size; bool operator<(const DeviceKey& o) const { return std::tie(name, noName, index, flags, size) < std::tie(o.name, o.noName, o.index, o.flags, o.size); } };
struct DeviceAnswer { BOOL ok; DWORD error; std::string data; };
static std::map<DeviceKey, DeviceAnswer> g_devices;

BOOL WINAPI Devices_h(const char*, DWORD, DISPLAY_DEVICEA*, DWORD);
static auto Hook_Devices = Union::CreateHook((void*)GetProcAddress(LoadLibraryA("user32.dll"), "EnumDisplayDevicesA"), &Devices_h, Union::HookType::Hook_Detours);
BOOL WINAPI Devices_h(const char* name, DWORD index, DISPLAY_DEVICEA* out, DWORD flags) {
  if (!g_optOn[OPT_Monitors] || !IsMainThread() || !out || out->cb < 4 || out->cb > 4096) return Hook_Devices(name, index, out, flags);
  static DWORD since = 0;
  if (GetTickCount() - since > 1000) { g_devices.clear(); since = GetTickCount(); }
  DeviceKey k{ name ? name : "", !name, index, flags, out->cb };
  auto it = g_devices.find(k);
  if (it == g_devices.end()) {
    DeviceAnswer a;
    a.ok = Hook_Devices(name, index, out, flags);
    a.error = GetLastError();
    a.data.assign((const char*)out, k.size);
    g_devices.emplace(std::move(k), a);
    SetLastError(a.error);
    return a.ok;
  }
  S.devicesFast++;
  memcpy(out, it->second.data.data(), it->second.data.size());
  SetLastError(it->second.error);
  return it->second.ok;
}

// =====================================================================================================
void LoadCopy_SessionBegin() {}
void LoadCopy_SessionEnd() { LoadCopy_Join(); }
void LoadCopy_WriteStats(FILE* f) {
  fprintf(f, "     files copied by another thread: %ld, waited %.1f ms  monitor lookups: fast=%ld\n", S.copiesLater, S.copyWaitUs / 1000.0, S.devicesFast);
}

} // namespace Gothic_II_Addon
