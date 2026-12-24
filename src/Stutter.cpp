// zFastSaveLoad - what makes single frames slow while playing.
//
//  StutterLogMs    frames longer than this go to stutter.csv, with the time spent in each kind of loading. 0 = off, and then
//                  none of the functions below is hooked
//  SoundCacheMB    limits of the engine's sound cache. With 4 GB of memory or more the engine means to triple them, but its
//  SoundCacheMs    calculation overflows: sounds are thrown away after 10 seconds and read and decoded again
//
// Scripts are part of "other": they look at the machine stack of zCParser::DoStack, so that function must not be wrapped.
//
// A line of stutter.csv has the time of every kind without the time of the kinds inside it, so the parts can be added up.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <string>
#include <unordered_set>
#include "Common.h"
#include "Diag.h"
#include "Sampler.h"

HOOKSPACE(zFastSaveLoad_Stutter, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

int g_stutterMs = 0;
int g_soundCacheMB = 100;
int g_soundCacheMs = 600000;

// ---------------------------------------------------------------- time per kind
enum Part { P_TEXTURE, P_MESH, P_MODEL, P_SOUND, P_NPC, P_SPAWN, P_COUNT };
static const char* const kPartNames = "textures,meshes,models,sounds,npcs,spawning";

static long long g_ticks[P_COUNT];
static long g_calls[P_COUNT];
static int g_open = -1;
static long long g_since = 0;
static long g_soundsAgain = 0;
static std::unordered_set<std::string> g_soundsSeen;

static long long Ticks() { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c.QuadPart; }
static double TicksPerMs() { static double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart / 1000.0; }(); return f; }

struct Timed {
  int before;
  bool on;
  Timed(Part p) : before(g_open), on(IsMainThread()) {
    if (!on) return;
    long long now = Ticks();
    if (g_open >= 0) g_ticks[g_open] += now - g_since;
    g_open = p;
    g_since = now;
    g_calls[p]++;
  }
  ~Timed() {
    if (!on) return;
    long long now = Ticks();
    g_ticks[g_open] += now - g_since;
    g_open = before;
    g_since = now;
  }
};

// The hooks are only created when the log is switched on.
typedef void(__fastcall* This0)(void*, void*);
typedef int(__fastcall* IntThis0)(void*, void*);
typedef int(__cdecl* Static4)(void*, void*, void*, void*);
typedef void*(__cdecl* Static2)(void*, void*);
typedef void*(__cdecl* Static1)(void*);

template<typename F> struct Lazy {
  Union::Hook<F>* hook = nullptr;
  void Set(unsigned addr, F fn) { hook = new Union::Hook<F>(Union::CreateHook((void*)addr, fn, Union::HookType::Hook_Detours)); }
  operator F() { return (F)*hook; }
};

static Lazy<IntThis0> Real_Texture;
static int __fastcall Texture_h(void* s, void* e) { Timed t(P_TEXTURE); return ((IntThis0)Real_Texture)(s, e); }
static Lazy<Static1> Real_Mesh;
static void* __cdecl Mesh_h(void* n) { Timed t(P_MESH); return ((Static1)Real_Mesh)(n); }
static Lazy<Static2> Real_Model;
static void* __cdecl Model_h(void* n, void* b) { Timed t(P_MODEL); return ((Static2)Real_Model)(n, b); }
static Lazy<Static4> Real_Body;
static int __cdecl Body_h(void* a, void* b, void* c, void* d) { Timed t(P_MODEL); return ((Static4)Real_Body)(a, b, c, d); }
static Lazy<Static1> Real_Morph;
static void* __cdecl Morph_h(void* n) { Timed t(P_MODEL); return ((Static1)Real_Morph)(n); }
static Lazy<This0> Real_Wake;
static void __fastcall Wake_h(void* s, void* e) { Timed t(P_NPC); ((This0)Real_Wake)(s, e); }
static Lazy<This0> Real_Insert;
static void __fastcall Insert_h(void* s, void* e) { Timed t(P_SPAWN); ((This0)Real_Insert)(s, e); }
static Lazy<This0> Real_Sound;
static void __fastcall Sound_h(void* wave, void* e) {
  // +04 data: already loaded, nothing to do
  if (AT(void*, wave, 4)) { ((This0)Real_Sound)(wave, e); return; }
  Timed t(P_SOUND);
  if (IsMainThread()) {
    // zCWaveData::GetName returns a zSTRING by value
    char raw[sizeof(zSTRING)];
    ((void*(__thiscall*)(void*, void*))0x004F5E70)(wave, raw);
    const char* name = AT(const char*, raw, 8);
    if (name && !g_soundsSeen.insert(name).second) g_soundsAgain++;
    ((void(__thiscall*)(void*))0x00401160)(raw);
  }
  ((This0)Real_Sound)(wave, e);
}

static void Install() {
  Real_Texture.Set(0x005F54D0, &Texture_h);
  Real_Mesh.Set(0x005C7180, &Mesh_h);
  Real_Model.Set(0x00589250, &Model_h);
  Real_Body.Set(0x005A01D0, &Body_h);
  Real_Morph.Set(0x005A3900, &Morph_h);
  Real_Wake.Set(0x0072CBA0, &Wake_h);
  Real_Insert.Set(0x00777BE0, &Insert_h);
  Real_Sound.Set(0x004FB9A0, &Sound_h);
}

// ---------------------------------------------------------------- frames
static long g_frames = 0, g_slowFrames = 0;

static void WriteFrame(double ms, bool saving) {
  SYSTEMTIME st; GetLocalTime(&st);
  char line[600];
  int n = sprintf(line, "%04d-%02d-%02d %02d:%02d:%02d,%.1f,%d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, ms, saving ? 1 : 0);
  double known = 0;
  for (int i = 0; i < P_COUNT; i++) { double part = g_ticks[i] / TicksPerMs(); known += part; n += sprintf(line + n, ",%.1f,%ld", part, g_calls[i]); }
  float x = 0, y = 0, z = 0;
  if (oCNpc::player) { x = AT(float, oCNpc::player, 0x48); y = AT(float, oCNpc::player, 0x58); z = AT(float, oCNpc::player, 0x68); }
  sprintf(line + n, ",%.1f,%ld,%.0f,%.0f,%.0f\n", ms - known, g_soundsAgain, x, y, z);
  std::string text = line, path = Diag::Dir() + "stutter.csv";
  Diag::Later([text, path] {
    bool fresh = GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    FILE* f = fopen(path.c_str(), "a");
    if (!f) return;
    if (fresh) {
      std::string head = "time,frame_ms,save_running";
      std::string names = kPartNames;
      for (size_t at = 0; at < names.size();) {
        size_t end = names.find(',', at);
        if (end == std::string::npos) end = names.size();
        std::string one = names.substr(at, end - at);
        head += "," + one + "_ms," + one;
        at = end + 1;
      }
      fputs((head + ",other_ms,sounds_loaded_again,x,y,z\n").c_str(), f);
    }
    fputs(text.c_str(), f);
    fclose(f);
  });
}

// Called at the start of oCGame::Render. A frame is the time between two calls; loads and saves are measured elsewhere.
void Stutter_OnFrame(int sessions) {
  static long long last = 0;
  static int lastSessions = -1;
  static bool installed = false;
  if (g_stutterMs <= 0) return;
  if (!installed) { installed = true; Install(); }
  long long now = Ticks();
  double ms = last ? (now - last) / TicksPerMs() : 0;
  last = now;
  // longer than two seconds: a menu or another window was open
  if (sessions == lastSessions && ms > 0 && ms < 2000) {
    g_frames++;
    if (ms > g_stutterMs) { g_slowFrames++; WriteFrame(ms, BackgroundSave_Running()); }
  }
  // samples of slow frames, but not of loads
  Sampler::FrameDone(sessions == lastSessions && ms > g_stutterMs && ms < 2000);
  lastSessions = sessions;
  memset(g_ticks, 0, sizeof(g_ticks));
  memset(g_calls, 0, sizeof(g_calls));
  g_open = -1;
}

void Stutter_LogTotals() {
  if (g_frames) Diag::Log("frames: %ld, slower than %d ms: %ld, sounds loaded: %u different, %ld again", g_frames, g_stutterMs, g_slowFrames, (unsigned)g_soundsSeen.size(), g_soundsAgain);
}

// ---------------------------------------------------------------- sound cache
//   manager (0x0099AB30): +18 class caches { array, alloc, count }; class cache, 1C bytes: +00 class, +10 bytes now, +14 limit in
//   bytes, +18 limit in ms (0 = not set yet)
void SoundCache_OnFrame() {
  static DWORD lastCheck = 0;
  static bool logged = false;
  DWORD now = GetTickCount();
  if (now - lastCheck < 2000 || (g_soundCacheMB <= 0 && g_soundCacheMs <= 0)) return;
  lastCheck = now;
  char* manager = *(char**)0x0099AB30;
  if (!manager) return;
  MEMORYSTATUSEX m{ sizeof(m) };
  GlobalMemoryStatusEx(&m);
  // the larger cache must not be what uses up the address space
  const bool enough = (m.ullAvailVirtual >> 20) > 700;
  char* caches = AT(char*, manager, 0x18);
  for (int i = 0, n = AT(int, manager, 0x20); caches && i < n; i++) {
    char* c = caches + i * 0x1C;
    zCClassDef* d = AT(zCClassDef*, c, 0);
    if (d != (zCClassDef*)0x0099ADC0 && (!d || d->baseClassDef != (zCClassDef*)0x0099ADC0)) continue;
    int& bytes = AT(int, c, 0x14);
    unsigned& time = AT(unsigned, c, 0x18);
    if (!time) continue;
    static int oldBytes = bytes;
    static unsigned oldTime = time;
    if (!logged) { logged = true; Diag::Log("sound cache: the engine uses %d KB and %u ms", bytes >> 10, time); }
    bytes = enough && g_soundCacheMB > 0 && (g_soundCacheMB << 20) > oldBytes ? g_soundCacheMB << 20 : oldBytes;
    time = enough && g_soundCacheMs > 0 && (unsigned)g_soundCacheMs > oldTime ? (unsigned)g_soundCacheMs : oldTime;
  }
}

} // namespace Gothic_II_Addon
