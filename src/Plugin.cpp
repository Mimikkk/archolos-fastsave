// zFastSaveLoad - Union plugin for Gothic II Addon (2.6 fix), made for The Chronicles of Myrtana: Archolos.
// This file: settings, load/save sessions, call tree, metrics CSV, KeepResources, sampling profiler control.
// Optimizations.cpp holds the replaced engine functions, Diag.cpp the log and crash reports,
// SelfTest.cpp the scripted in-game test driver.

#include <Windows.h>
#include <Psapi.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <string>
#include <algorithm>
#include <unordered_set>
#include <cstdio>
#include "Sampler.h"
#include "Common.h"
#include "Diag.h"

#define ZFSL_VERSION "1.5.0-dev-g2a (" __DATE__ " " __TIME__ ")"

HOOKSPACE(zFastSaveLoad_Main, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))

// ---------------------------------------------------------------- timing
static double g_freqMs = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (double)f.QuadPart / 1000.0; }();
static inline long long Now() { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c.QuadPart; }
static inline double Ms(long long t) { return (double)t / g_freqMs; }

static DWORD g_mainThread = 0;
bool IsMainThread() { return GetCurrentThreadId() == g_mainThread; }

// ---------------------------------------------------------------- switches
bool g_optOn[OPT_COUNT] = {};
const char* const g_optKeys[OPT_COUNT] = { "KeepResources", "KeepResourcesOnChangeLevel", "FastWaypoints", "FastFileRead", "FastLineRead", "FastStringMap", "FastFileWrite", "FastInfoSort",
                                            "FastRayCacheList", "FastGroundTraces", "FastInventoryLoad", "FastLightCache", "FastProtect", "FastLightPolys", "FastWaypointLoad", "FastRayTree", "FastHeap", "FastFileExists",
                                            "FastZoneSort", "FastBufferRead", "FastVarReset", "FastAniSearch", "FastWords", "FastNpcDelete", "FastRoutines",
                                            "FastBufferWrite", "FastLogSave", "FastNameCompare", "FastMeshLookup", "FastSaveCopy", "FastFireSave", "BackgroundSave",
                                            "FastLoadCopy", "FastMonitorLookup", "FastNearestWaypoint",
                                            "FastSkip", "FastClassLookup", "FastSymbolLookup", "FastListRemove", "FastUpper", "FastKeepObjects", "FastFirstPicture", "FastConcat", "FastItemScripts", "FastScriptHooks" };
const char g_optLetters[OPT_COUNT + 1] = "KCWRLMFIATVDPGNOEXSBZHQYJbgnmcfwlpqkauiovhjrt";
// Off by default: KeepResources (about 1 % faster F12, within the noise, for 13,800 held references), KeepResourcesOnChangeLevel
// (no gain, more memory), FastWaypoints (KmLib.dll answers these lookups before us), FastFileWrite (3 writes per save).
static const int g_optDefault[OPT_COUNT] = { 0, 0, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                            1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                            1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
int g_optMode[OPT_COUNT] = {};
static int g_profLevel = 0;              // 0 = off, 1 = sampling profiler + per-vob call tree entries
static int g_keepMinFreeMB = 1200;       // KeepResources is skipped when less address space than this is free
static int g_abCounter[5] = {};          // per session kind, so alternating save / load still gives A/B pairs

static std::string OptString() {         // e.g. "K-WRLMFI-TV": letter = on, '-' = off
  std::string s;
  for (int i = 0; i < OPT_COUNT; i++) s += g_optOn[i] ? g_optLetters[i] : '-';
  for (int i = 0; i < OPT_COUNT; i++) if (g_optMode[i] == 3) { s += "+verify"; break; }
  return s;
}

// ---------------------------------------------------------------- sessions
struct Row {                             // one line of metrics.csv
  bool open = false;
  Kind kind = K_NONE; int slot = -1; std::string world, opts, local;
  double totalMs = 0, mcycles = 0, firstFrameMs = -1, worstFrameMs = 0; int frames = 0, slowFrames = 0;
  unsigned privBefore = 0, privAfter = 0, minFreeVA = 0;
  int kept = 0, keepUnused = 0;
  Stats st{};
};
static Kind g_kind = K_NONE;
static Row g_row;
static long long g_sessionStart = 0;
static std::string g_sessionName;
static int g_sessionCount = 0;           // finished sessions
static double g_lastSessionMs = 0;
static ULONG64 g_sessionCycles = 0;      // CPU cycles of the main thread: comparable even while other programs are busy
static ULONG64 Cycles() { ULONG64 c = 0; QueryThreadCycleTime(GetCurrentThread(), &c); return c; }
bool InSession() { return g_kind != K_NONE; }
Kind SessionKind() { return g_kind; }

static unsigned FreeVA() { MEMORYSTATUSEX m{ sizeof(m) }; GlobalMemoryStatusEx(&m); return (unsigned)(m.ullAvailVirtual >> 20); }
static unsigned PrivateMB() { PROCESS_MEMORY_COUNTERS_EX m{}; m.cb = sizeof(m); GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&m, sizeof(m)); return (unsigned)(m.PrivateUsage >> 20); }

static const char* KindName(Kind k) { static const char* n[] = { "-", "LOAD", "SAVE", "LEVEL", "NEW" }; return n[k]; }

static void FlushRow() {
  if (!g_row.open) return;
  g_row.open = false;
  static const char* header = "time,version,kind,slot,world,opts,total_ms,main_mcycles,first_frame_ms,worst_frame_ms,slow_frames,frames,private_mb_before,private_mb_after,min_free_va_mb,"
    "kept,kept_unused,read_served,read_fills,read_badpos,lines_fast,lines_checked,lines_bad,waypoints,map_fast,map_bad,write_buffered,write_failed,dialogs,dialog_order,rays_fast,trace_hits,trace_misses,trace_bad,inv_fast,inv_slow,inv_bad,cache_skipped,cache_bad,protect_skipped,protect_bad,lights_known,lights_new,lights_bad,ways_fast,ways,way_order,trees_fast,trees_bad,heap_served,heap_mb,heap_bad,exists_fast,exists_missing,exists_bad,zone_sorts,zones_bad,buffer_lines,buffer_bad,var_resets,vars_bad,ani_searches,anis_bad,words,words_bad,npcs_asleep,npcs_bad,routines_fast,routines_bad,buffer_writes,buffer_writes_bad,log_fast,log_bad,compare_bad,mesh_fast,mesh_bad,copy_skipped,fires_kept,engine_errors\n";
  const Row& r = g_row; const Stats& s = r.st;
  char text[2048];
  _snprintf(text, sizeof(text) - 1, "%s,%s,%s,%d,%s,%s,%.1f,%.0f,%.1f,%.1f,%d,%d,%u,%u,%u,%d,%d,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%08X,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%08X,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld\n",
          r.local.c_str(), ZFSL_VERSION, KindName(r.kind), r.slot, r.world.c_str(), r.opts.c_str(), r.totalMs, r.mcycles, r.firstFrameMs, r.worstFrameMs, r.slowFrames, r.frames,
          r.privBefore, r.privAfter, r.minFreeVA, r.kept, r.keepUnused, s.readServed, s.readFills, s.readPosBad, s.lineFast, s.lineChecked, s.lineBad,
          s.fastWp, s.mapFast, s.mapBad, s.writeBuffered, s.writeBad, s.infoCount, s.infoHash, s.rayFast, s.traceHit, s.traceMiss, s.traceBad, s.invFast, s.invSlow, s.invBad,
          s.cacheSkipped, s.cacheBad, s.protectSkipped, s.protectBad, s.lightKnown, s.lightNew, s.lightBad, s.wayFast, s.wayCount, s.wayHash, s.treeFast, s.treeBad, s.heapServed, s.heapMB, s.heapBad, s.existFast, s.existMiss, s.existBad, s.zoneSorts, s.zoneBad, s.bufLines, s.bitBad, s.varResets, s.varBad, s.aniFast, s.aniBad, s.words, s.wordBad, s.npcAsleep, s.npcBad, s.rtnFast, s.rtnBad, s.bitWrites, s.bitWriteBad, s.logFast, s.logBad, s.lessBad, s.meshFast, s.meshBad, s.copySkipped, s.firesKept, s.faults);
  text[sizeof(text) - 1] = 0;
  std::string line = text, path = Diag::Dir() + "metrics.csv";
  Diag::Later([line, path] {
    bool fresh = true;
    if (FILE* f = fopen(path.c_str(), "r")) {
      char first[2048] = {};
      fresh = !fgets(first, sizeof(first), f) || strcmp(first, header) != 0;
      fclose(f);
      // other columns: start over
      if (fresh && first[0]) MoveFileExA(path.c_str(), (path + ".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    FILE* f = fopen(path.c_str(), "a");
    if (!f) return;
    if (fresh) fputs(header, f);
    fputs(line.c_str(), f);
    fclose(f);
  });
}

// ---------------------------------------------------------------- call tree (one line per engine step in the log)
struct TreeEvent { int depth; const char* label; std::string arg; long long start; long long ticks; int calls; };
static std::vector<TreeEvent> g_tree;
static std::vector<int> g_stack;         // indices of open tree events

struct TreeScope {
  int idx = -1; long long t0 = 0;
  TreeScope(const char* label, const char* arg = "") {
    if (g_kind == K_NONE || !IsMainThread()) return;
    t0 = Now();
    // recursion: count it in the outermost call only
    for (int i : g_stack) if (g_tree[i].label == label && g_tree[i].arg == arg) return;
    // repeated sibling calls: merge into one line with a call counter
    int depth = (int)g_stack.size();
    for (int i = (int)g_tree.size() - 1; i >= 0 && g_tree[i].depth >= depth; i--)
      if (g_tree[i].depth == depth) { if (g_tree[i].label == label && g_tree[i].arg == arg) idx = i; break; }
    if (idx < 0) {
      idx = (int)g_tree.size();
      g_tree.push_back({ depth, label, arg, t0, 0, 0 });
      Diag::Crumb("%*s%s %.60s", depth, "", label, arg);
      unsigned va = FreeVA(); if (va < g_row.minFreeVA) g_row.minFreeVA = va;
    }
    g_tree[idx].calls++;
    g_stack.push_back(idx);
  }
  ~TreeScope() {
    if (idx < 0) return;
    g_tree[idx].ticks += Now() - t0; g_stack.pop_back();
  }
};

static const char* Z(const zSTRING& s) { const char* c = s.ToChar(); return c ? c : ""; }
struct zStrByVal { char raw[sizeof(zSTRING)]; };  // pass-through of a by-value zSTRING (callee destroys it)

static void EnsureConfigured();

static bool SessionBegin(Kind kind, int slot, const char* what) {
  if (g_kind != K_NONE) return false;     // nested: part of the running session
  EnsureConfigured();
  FlushRow();
  bool abOn = (g_abCounter[kind]++ % 2) == 1;
  for (int i = 0; i < OPT_COUNT; i++) g_optOn[i] = g_optMode[i] == 1 || g_optMode[i] == 3 || (g_optMode[i] == 2 && abOn);
  g_kind = kind; g_tree.clear(); g_stack.clear();
  g_row = Row{}; g_row.open = true; g_row.kind = kind; g_row.slot = slot; g_row.world = what; g_row.opts = OptString();
  g_row.privBefore = PrivateMB(); g_row.minFreeVA = FreeVA();
  g_sessionName = std::string(KindName(kind)) + (slot >= 0 ? " slot " + std::to_string(slot) : std::string()) + (*what ? std::string(" ") + what : std::string());
  Opt_SessionBegin();
  Diag::RefreshModules();
  Diag::SetPhase("%s [%s]", g_sessionName.c_str(), g_row.opts.c_str());
  if (g_profLevel) { if (Sampler::Active()) Sampler::End("STARTUP"); Sampler::Begin(); }
  g_sessionCycles = Cycles();
  g_sessionStart = Now();
  return true;
}

static long long g_loadedAt = 0;
static int g_loadSign = 0;         // 0 = not asked in this session, 1 = the sign is shown, 2 = the normal loading screen
static void SessionEnd() {
  if (g_loadSign == 1) LoadNotice_End();
  g_loadSign = 0;
  long long total = Now() - g_sessionStart;
  Opt_SessionEnd();                        // flushes pending writes, so it belongs to the measured time
  g_lastSessionMs = Ms(Now() - g_sessionStart);
  if (g_kind != K_SAVE) g_loadedAt = Now();
  g_row.mcycles = (double)(Cycles() - g_sessionCycles) / 1e6;
  g_kind = K_NONE; g_sessionCount++;
  if (g_profLevel) {
    Sampler::End((g_sessionName + "_" + g_row.opts).c_str());
    // what happens until the first picture gets a profile of its own
    if (g_loadedAt) Sampler::Begin();
  }
  SYSTEMTIME st; GetLocalTime(&st);
  char buf[64]; sprintf(buf, "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  g_row.local = buf; g_row.totalMs = g_lastSessionMs; g_row.privAfter = PrivateMB(); g_row.st = S;
  if (ogame && ogame->GetGameWorld()) g_row.world = Z(((oCWorld*)ogame->GetGameWorld())->worldName);
  if (FILE* f = Diag::OpenLog()) {
    fprintf(f, "\n===== %s  %s  [%s]  TOTAL %.1f ms, %.0f million CPU cycles =====\n", buf, g_sessionName.c_str(), g_row.opts.c_str(), g_lastSessionMs, g_row.mcycles);
    for (auto& e : g_tree) {
      fprintf(f, "  %8.1f ms  @%7.1f  %*s%s %s", Ms(e.ticks), Ms(e.start - g_sessionStart), e.depth * 2, "", e.label, e.arg.c_str());
      if (e.calls > 1) fprintf(f, "  (x%d)", e.calls);
      fputc('\n', f);
    }
    fprintf(f, "  -- memory: private %u -> %u MB, lowest free address space %u MB  kept resources: %d, unused after load: %d\n",
            g_row.privBefore, g_row.privAfter, g_row.minFreeVA, g_row.kept, g_row.keepUnused);
    Opt_WriteStats(f);
    fclose(f);
  }
  (void)total;
  Diag::SetPhase("in game (last: %s, %.0f ms)", g_sessionName.c_str(), g_lastSessionMs);
}

// ================================================================ KeepResources
// While the old world is disposed, every texture / mesh / model prototype whose refcount drops to 0 is freed -
// and the very same files are then read & decoded again for the new world. We hold one extra reference on all of
// them for the duration of the load, so the engine finds them by name and reuses them. Afterwards our references
// are dropped, so anything the new world does not use is freed normally.
static std::unordered_set<zCObject*> g_keptObjs;
static std::unordered_set<zCModelPrototype*> g_keptProtos;
static bool g_keeping = false;

static bool DerivesFrom(zCClassDef* d, zCClassDef* base) {
  for (int i = 0; d && i < 32; i++, d = d->baseClassDef) if (d == base) return true;
  return false;
}

static void KeepResources(OptId opt) {
  if (!g_optOn[opt]) return;
  unsigned va = FreeVA();
  if ((int)va < g_keepMinFreeMB) {
    // 32-bit process: holding the old world's resources while the new one loads must not exhaust the address space
    Diag::Log("KeepResources skipped: only %u MB of address space free (limit %d)", va, g_keepMinFreeMB);
    g_optOn[opt] = false; g_row.opts = OptString();
    return;
  }
  TreeScope s("zFastSaveLoad::KeepResources");
  g_keptObjs.clear(); g_keptProtos.clear();
  zCClassDef* targets[] = {
    (zCClassDef*)0x0099B2F8, // zCTexture
    (zCClassDef*)0x00982B48, // zCProgMeshProto (+ zCMeshSoftSkin)
    (zCClassDef*)0x008D8B38, // zCModelMeshLib
    (zCClassDef*)0x0099ADC0, // zCSoundFX
  };
  auto* list = zCClassDef::classDefList;
  for (zCClassDef* base : targets)
    for (int i = 0; list && i < list->numInArray; i++) {
      zCClassDef* d = list->array[i];
      if (!DerivesFrom(d, base)) continue;
      for (int j = 0; j < d->objectList.numInArray; j++) {
        zCObject* o = d->objectList.parray[j];
        if (!o || o->refCtr <= 0 || !g_keptObjs.insert(o).second) continue;
        o->refCtr++;
      }
    }
  int guard = 0;
  for (zCModelPrototype* p = zCModelPrototype::s_modelRoot; p && guard < 100000; p = p->next, guard++) {
    if (p->refCtr <= 0) continue;
    p->refCtr++; g_keptProtos.insert(p);
  }
  g_row.kept = (int)(g_keptObjs.size() + g_keptProtos.size());
  g_keeping = true;
}

static void ReleaseResources() {
  if (!g_keeping) return;
  TreeScope s("zFastSaveLoad::ReleaseResources");
  // g_keeping stays true while releasing: a release may cascade and delete other kept objects,
  // the delete hooks then remove them from the sets before we touch them.
  int freed = 0;
  std::vector<zCObject*> objs(g_keptObjs.begin(), g_keptObjs.end());
  for (zCObject* o : objs) {
    if (!g_keptObjs.erase(o)) continue;
    if (o->refCtr <= 1) freed++;
    o->Release();
  }
  std::vector<zCModelPrototype*> protos(g_keptProtos.begin(), g_keptProtos.end());
  for (zCModelPrototype* p : protos) {
    if (!g_keptProtos.erase(p)) continue;
    if (p->refCtr <= 1) freed++;
    p->Release();
  }
  g_keeping = false;
  g_keptObjs.clear(); g_keptProtos.clear();
  g_row.keepUnused = freed;
}

// Safety net: if the engine destroys an object without going through Release, forget it.
void __cdecl ObjectDeleted_h(zCObject*, zCClassDef*);
auto Hook_ObjectDeleted = HOOK(0x005AAFD0, &ObjectDeleted_h);
void __cdecl ObjectDeleted_h(zCObject* o, zCClassDef* d) {
  if (g_keeping) g_keptObjs.erase(o);
  Keep_Forget(o, d);
  Hook_ObjectDeleted(o, d);
}

void __fastcall ProtoDtor_h(zCModelPrototype*, void*);
auto Hook_ProtoDtor = HOOK(0x00588A10, &ProtoDtor_h);
void __fastcall ProtoDtor_h(zCModelPrototype* p, void* edx) {
  if (g_keeping) g_keptProtos.erase(p);
  LoopOpts_ForgetModel(p);
  Hook_ProtoDtor(p, edx);
}

// ================================================================ session roots
void __fastcall WriteSavegame_h(oCGame*, void*, int, int);
auto Hook_WriteSavegame = HOOK(0x006C5250, &WriteSavegame_h);
struct SaveJob { oCGame* game; int slot, globals; };

// runs in the cloned process
static void WriteInClone(void* arg) {
  const SaveJob& j = *(const SaveJob*)arg;
  g_mainThread = GetCurrentThreadId();
  Heap_EnterClone();
  g_sessionCycles = Cycles();
  g_profLevel = 0;
  g_sessionName += " (in the background)";
  // no progress bar: +17C of the game, +C4 of the world
  *(void**)((char*)j.game + 0x17C) = nullptr;
  *(void**)((char*)j.game->GetGameWorld() + 0xC4) = nullptr;
  { TreeScope s("oCGame::WriteSavegame"); Hook_WriteSavegame(j.game, nullptr, j.slot, j.globals); }
  SessionEnd();
}

void __fastcall CopyFromCurrent_h(void*, void*, int);
static bool SaveInBackground(oCGame* self, int slot, int globals) {
  if (!g_optOn[OPT_BackSave] || !globals || !self->GetGameWorld()) return false;
  // what the original does first, with the same condition
  if (slot >= *(int*)0x0082F2C8 && slot <= *(int*)0x0082F2D0) CopyFromCurrent_h(*(void**)((char*)self + 0x78), nullptr, slot);
  SaveJob job{ self, slot, globals };
  TreeScope s("zFastSaveLoad::CloneProcess");
  return BackgroundSave_Start(slot, &WriteInClone, &job);
}
static void SaveAgain(int slot) {
  int mode = g_optMode[OPT_BackSave];
  g_optMode[OPT_BackSave] = 0;
  if (ogame) WriteSavegame_h(ogame, nullptr, slot, 1);
  g_optMode[OPT_BackSave] = mode;
}

void __fastcall WriteSavegame_h(oCGame* self, void* edx, int slot, int globals) {
  BackgroundSave_Wait();
  bool root = SessionBegin(K_SAVE, slot, "");
  if (!root || !SaveInBackground(self, slot, globals)) {
    { TreeScope s("oCGame::WriteSavegame"); Hook_WriteSavegame(self, edx, slot, globals); }
    if (root && !InClone()) { SaveNotice_Begin(); SaveNotice_Done(); }
  }
  if (root) SessionEnd();
}

// CGameManager::Write_Savegame draws a frame for the picture of the save
void __fastcall MenuSave_h(void*, void*, int);
auto Hook_MenuSave = HOOK(0x0042A2D0, &MenuSave_h);
void __fastcall MenuSave_h(void* self, void* edx, int slot) { SaveNotice_Hide(); Hook_MenuSave(self, edx, slot); }

void __fastcall LoadSavegame_h(oCGame*, void*, int, int);
auto Hook_LoadSavegame = HOOK(0x006C67D0, &LoadSavegame_h);
void __fastcall LoadSavegame_h(oCGame* self, void* edx, int slot, int globals) {
  BackgroundSave_Wait();
  bool root = SessionBegin(K_LOAD, slot, "");
  SaveNotice_Hide();
  if (root) KeepResources(OPT_Keep);
  { TreeScope s("oCGame::LoadSavegame"); Hook_LoadSavegame(self, edx, slot, globals); }
  if (root) { ReleaseResources(); SessionEnd(); }
}

void __fastcall LoadGame_h(oCGame*, void*, int, const zSTRING&);
auto Hook_LoadGame = HOOK(0x006C65A0, &LoadGame_h);
void __fastcall LoadGame_h(oCGame* self, void* edx, int slot, const zSTRING& lvl) {
  BackgroundSave_Wait();
  bool root = SessionBegin(K_NEW, -1, Z(lvl));
  { TreeScope s("oCGame::LoadGame"); Hook_LoadGame(self, edx, slot, lvl); }
  if (root) SessionEnd();
}

void __fastcall ChangeLevel_h(oCGame*, void*, const zSTRING&, const zSTRING&);
auto Hook_ChangeLevel = HOOK(0x006C7290, &ChangeLevel_h);
void __fastcall ChangeLevel_h(oCGame* self, void* edx, const zSTRING& lvl, const zSTRING& wp) {
  BackgroundSave_Wait();
  bool root = SessionBegin(K_LEVEL, -1, Z(lvl));
  SaveNotice_Hide();
  if (root) KeepResources(OPT_KeepLevel);
  { TreeScope s("oCGame::ChangeLevel", Z(lvl)); Hook_ChangeLevel(self, edx, lvl, wp); }
  if (root) { ReleaseResources(); SessionEnd(); }
}

// ================================================================ tree functions
#define TREE_V0(addr, NAME, label) \
  void __fastcall NAME##_h(void*, void*); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  void __fastcall NAME##_h(void* self, void* edx) { TreeScope s(label); Hook_##NAME(self, edx); }
#define TREE_V1(addr, NAME, label, T1) \
  void __fastcall NAME##_h(void*, void*, T1); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  void __fastcall NAME##_h(void* self, void* edx, T1 a) { TreeScope s(label); Hook_##NAME(self, edx, a); }
#define TREE_I1(addr, NAME, label, T1) \
  int __fastcall NAME##_h(void*, void*, T1); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  int __fastcall NAME##_h(void* self, void* edx, T1 a) { TreeScope s(label); return Hook_##NAME(self, edx, a); }

TREE_V1(0x006C5120, PreSave,  "oCGame::PreSaveGameProcessing", int)
TREE_V0(0x006C51C0, PostSave, "oCGame::PostSaveGameProcessing")
TREE_V0(0x006C5ED0, ClearGameState, "oCGame::ClearGameState")
TREE_V0(0x006C61D0, InitNpcAttitudes, "oCGame::InitNpcAttitudes")
TREE_V0(0x006C62D0, CacheVisualsIn, "oCGame::CacheVisualsIn")
TREE_V0(0x006C6530, CacheVisualsOut, "oCGame::CacheVisualsOut")
TREE_V0(0x006C9A50, CompileWorld, "oCGame::CompileWorld")
TREE_V0(0x006C02F0, WorldInit, "oCGame::WorldInit")
TREE_V0(0x006C0D00, NpcInit, "oCGame::NpcInit")
void __fastcall OpenSavescreen_h(void*, void*, bool);
auto Hook_OpenSavescreen = HOOK(0x006C2250, &OpenSavescreen_h);
void __fastcall OpenSavescreen_h(void* self, void* edx, bool a) { if (InClone()) return; TreeScope s("oCGame::OpenSavescreen"); Hook_OpenSavescreen(self, edx, a); }
void __fastcall CloseSavescreen_h(void*, void*);
auto Hook_CloseSavescreen = HOOK(0x006C2630, &CloseSavescreen_h);
void __fastcall CloseSavescreen_h(void* self, void* edx) { if (InClone()) return; TreeScope s("oCGame::CloseSavescreen"); Hook_CloseSavescreen(self, edx); }
void __fastcall CloseLoadscreen_h(void*, void*);
auto Hook_CloseLoadscreen = HOOK(0x006C2BD0, &CloseLoadscreen_h);
void __fastcall CloseLoadscreen_h(void* self, void* edx) {
  if (g_loadSign == 1 && InSession()) return;
  TreeScope s("oCGame::CloseLoadscreen");
  Hook_CloseLoadscreen(self, edx);
}
static int g_disposingWorld = 0;
#define TREE_WORLD(addr, NAME, label) \
  void __fastcall NAME##_h(void*, void*); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  void __fastcall NAME##_h(void* self, void* edx) { \
    TreeScope s(label); \
    if (IsMainThread() && ogame && ogame->GetGameWorld() == self) Keep_WorldGone(); \
    g_disposingWorld++; Hook_##NAME(self, edx); g_disposingWorld--; }
TREE_WORLD(0x00623D30, zDisposeWorld, "zCWorld::DisposeWorld")
TREE_WORLD(0x00623C80, zDisposeStaticWorld, "zCWorld::DisposeStaticWorld")
TREE_WORLD(0x00780D50, oDisposeWorld, "oCWorld::DisposeWorld")
void __fastcall oDisposeVobs_h(void*, void*);
auto Hook_oDisposeVobs = HOOK(0x00780BD0, &oDisposeVobs_h);
void __fastcall oDisposeVobs_h(void* self, void* edx) {
  TreeScope s("oCWorld::DisposeVobs");
  if (!g_disposingWorld) Keep_Collect(self);
  Hook_oDisposeVobs(self, edx);
}
TREE_V1(0x006269D0, zWorldUnarchive, "zCWorld::Unarchive", void*)
TREE_V1(0x007B2200, WayNetUnarchive, "zCWayNet::Unarchive", void*)
void __fastcall CopyFromCurrent_h(void*, void*, int);
auto Hook_CopyFromCurrent = HOOK(0x004394C0, &CopyFromCurrent_h);
void __fastcall CopyFromCurrent_h(void* self, void* edx, int slot) {
  // the game did this before it cloned itself
  if (InClone()) return;
  TreeScope s("oCSavegameManager::CopyFromCurrent");
  if (g_kind == K_SAVE) SaveOpts_CopyBegin();
  Hook_CopyFromCurrent(self, edx, slot);
  SaveOpts_CopyEnd();
}
void __fastcall CopyToCurrent_h(void*, void*, int);
auto Hook_CopyToCurrent = HOOK(0x00439310, &CopyToCurrent_h);
void __fastcall CopyToCurrent_h(void* self, void* edx, int slot) {
  TreeScope s("oCSavegameManager::CopyToCurrent");
  LoadCopy_Begin();
  Hook_CopyToCurrent(self, edx, slot);
  LoadCopy_End();
}
TREE_V0(0x00439670, ClearCurrent, "oCSavegameManager::ClearCurrent")
TREE_V1(0x004370F0, UpdateThumbPic, "oCSavegameInfo::UpdateThumbPic", void*)
TREE_V0(0x00663640, LogArchive, "oCLogManager::Archive")
TREE_I1(0x00796C40, SaveGlobalVars, "zCParser::SaveGlobalVars", void*)
// the scripts of the world look at their hooks: they have to find them as they left them
void __fastcall ScriptInit_h(void*, void*);
auto Hook_ScriptInit = HOOK(0x006C1F60, &ScriptInit_h);
void __fastcall ScriptInit_h(void* self, void* edx) { ScriptHooks_Off(); TreeScope s("oCGame::CallScriptInit"); Hook_ScriptInit(self, edx); }
void __fastcall ScriptStartup_h(void*, void*);
auto Hook_ScriptStartup = HOOK(0x006C1C70, &ScriptStartup_h);
void __fastcall ScriptStartup_h(void* self, void* edx) { ScriptHooks_Off(); TreeScope s("oCGame::CallScriptStartup"); Hook_ScriptStartup(self, edx); }
int __fastcall LoadGlobalVars_h(void*, void*, void*);
auto Hook_LoadGlobalVars = HOOK(0x00797170, &LoadGlobalVars_h);
int __fastcall LoadGlobalVars_h(void* self, void* edx, void* file) {
  TreeScope s("zCParser::LoadGlobalVars");
  const int result = Hook_LoadGlobalVars(self, edx, file);
  ItemScripts_Forget();
  return result;
}
TREE_V1(0x00703240, InfoUnarchiveT, "oCInfoManager::Unarchive (dialog list)", void*)

void* __fastcall InfoCtorT_h(void*, void*, void*);
auto Hook_InfoCtorT = HOOK(0x007023F0, &InfoCtorT_h);
void* __fastcall InfoCtorT_h(void* self, void* edx, void* p) { TreeScope s("oCInfoManager constructor (dialog list)"); return Hook_InfoCtorT(self, edx, p); }

void __fastcall SetAndWrite_h(void*, void*, int, void*);
auto Hook_SetAndWrite = HOOK(0x004390E0, &SetAndWrite_h);
void __fastcall SetAndWrite_h(void* self, void* edx, int slot, void* info) { TreeScope s("oCSavegameManager::SetAndWriteSavegame"); Hook_SetAndWrite(self, edx, slot, info); }

void __fastcall OpenLoadscreen_h(void*, void*, bool, zStrByVal);
auto Hook_OpenLoadscreen = HOOK(0x006C2690, &OpenLoadscreen_h);
void __fastcall OpenLoadscreen_h(void* self, void* edx, bool b, zStrByVal s) {
  if (!g_loadSign && InSession()) g_loadSign = LoadNotice_Begin() ? 1 : 2;
  if (g_loadSign == 1 && InSession()) {
    // the called function owns its argument
    ((void(__thiscall*)(void*))0x00401160)(&s);
    return;
  }
  TreeScope sc("oCGame::OpenLoadscreen");
  Hook_OpenLoadscreen(self, edx, b, s);
}

void __fastcall oSaveWorld_h(void*, void*, const zSTRING&, int, int, int);
auto Hook_oSaveWorld = HOOK(0x006C4EF0, &oSaveWorld_h);
void __fastcall oSaveWorld_h(void* self, void* edx, const zSTRING& n, int m, int a, int b) { TreeScope s("oCGame::SaveWorld", Z(n)); Hook_oSaveWorld(self, edx, n, m, a, b); }

int __fastcall zSaveWorld_h(void*, void*, const zSTRING&, int, int, int);
auto Hook_zSaveWorld = HOOK(0x00627BB0, &zSaveWorld_h);
int __fastcall zSaveWorld_h(void* self, void* edx, const zSTRING& n, int m, int a, int b) { TreeScope s("zCWorld::SaveWorld", Z(n)); return Hook_zSaveWorld(self, edx, n, m, a, b); }

int __fastcall oLoadWorld_h(void*, void*, const zSTRING&, int);
auto Hook_oLoadWorld = HOOK(0x006C4EA0, &oLoadWorld_h);
int __fastcall oLoadWorld_h(void* self, void* edx, const zSTRING& n, int m) { TreeScope s("oCGame::LoadWorld", Z(n)); return Hook_oLoadWorld(self, edx, n, m); }

int __fastcall zLoadWorld_h(void*, void*, const zSTRING&, int);
auto Hook_zLoadWorld = HOOK(0x006270D0, &zLoadWorld_h);
int __fastcall zLoadWorld_h(void* self, void* edx, const zSTRING& n, int m) { LoadCopy_Join(); TreeScope s("zCWorld::LoadWorld", Z(n)); int r = Hook_zLoadWorld(self, edx, n, m); if (g_optMode[OPT_KeepObjects] != 3) Keep_Purge(); return r; }

int __fastcall LoadBspTree_h(void*, void*, void*, int);
auto Hook_LoadBspTree = HOOK(0x006262A0, &LoadBspTree_h);
int __fastcall LoadBspTree_h(void* self, void* edx, void* file, int a) { TreeScope s("zCWorld::LoadBspTree"); return Hook_LoadBspTree(self, edx, file, a); }

void __fastcall LoadWorldStartup_h(void*, void*, const zSTRING&);
auto Hook_LoadWorldStartup = HOOK(0x006C9C10, &LoadWorldStartup_h);
void __fastcall LoadWorldStartup_h(void* self, void* edx, const zSTRING& n) { TreeScope s("oCGame::LoadWorldStartup", Z(n)); Hook_LoadWorldStartup(self, edx, n); }

void __fastcall LoadWorldStat_h(void*, void*, zStrByVal);
auto Hook_LoadWorldStat = HOOK(0x006CA010, &LoadWorldStat_h);
void __fastcall LoadWorldStat_h(void* self, void* edx, zStrByVal n) { TreeScope s("oCGame::LoadWorldStat", Z(*(const zSTRING*)&n)); Hook_LoadWorldStat(self, edx, n); }

void __fastcall LoadWorldDyn_h(void*, void*, const zSTRING&);
auto Hook_LoadWorldDyn = HOOK(0x006CA280, &LoadWorldDyn_h);
void __fastcall LoadWorldDyn_h(void* self, void* edx, const zSTRING& n) { TreeScope s("oCGame::LoadWorldDyn", Z(n)); Hook_LoadWorldDyn(self, edx, n); }

void __fastcall InitWorldSavegame_h(void*, void*, int&, zSTRING&);
auto Hook_InitWorldSavegame = HOOK(0x006C9530, &InitWorldSavegame_h);
void __fastcall InitWorldSavegame_h(void* self, void* edx, int& a, zSTRING& n) { TreeScope s("oCGame::InitWorldSavegame"); Hook_InitWorldSavegame(self, edx, a, n); }

void __fastcall EnterWorld_h(void*, void*, void*, int, const zSTRING&);
auto Hook_EnterWorld = HOOK(0x006C96F0, &EnterWorld_h);
void __fastcall EnterWorld_h(void* self, void* edx, void* npc, int a, const zSTRING& n) { TreeScope s("oCGame::EnterWorld"); Hook_EnterWorld(self, edx, npc, a, n); }

// ================================================================ engine error messages (faults and fatals only)
int __fastcall Report_h(void*, void*, int, int, const zSTRING&, signed char, unsigned, int, char*, char*);
auto Hook_Report = HOOK(0x0044C8D0, &Report_h);
int __fastcall Report_h(void* self, void* edx, int type, int id, const zSTRING& text, signed char level, unsigned flag, int line, char* file, char* func) {
  if (type >= zERR_TYPE_FAULT) {
    static volatile LONG logged = 0;
    const char* t = Z(text);
    if (IsMainThread()) S.faults++;
    Diag::Crumb("engine %s: %.90s", type == zERR_TYPE_FATAL ? "FATAL" : "error", t);
    LONG n = InterlockedIncrement(&logged);
    if (type == zERR_TYPE_FATAL || n <= 40) Diag::Log("engine %s: %.400s%s", type == zERR_TYPE_FATAL ? "FATAL error" : "error", t, n == 40 ? "  (further engine errors are only counted)" : "");
  }
  return Hook_Report(self, edx, type, id, text, level, flag, line, file, func);
}

// ================================================================ frames
void __fastcall Render_h(void*, void*);
auto Hook_Render = HOOK(0x006C86A0, &Render_h);
// After every load the game calculates the world for half a second (2.5 seconds without the patch of Archolos) and shows nothing:
// oCGame::Render counts the time of its frames until it is over. FastFirstPicture keeps the first steps, in which NPCs near the
// player are put into the world, and leaves out the waiting.
//   game: +144 still waiting, +148 time so far in ms (float)
static const int kWarmUpSteps = 1;
static bool WarmUp(void* self, void* edx) {
  int& waiting = *(int*)((char*)self + 0x144);
  if (!waiting || !g_optOn[OPT_FirstPicture]) return false;
  for (int i = 0; i < kWarmUpSteps && waiting; i++) Hook_Render(self, edx);
  if (waiting) {
    *(float*)((char*)self + 0x148) = 10000.0f;
    Hook_Render(self, edx);
  }
  return true;
}

void __fastcall Render_h(void* self, void* edx) {
  EnsureConfigured();
  Diag::LateInit();
  if (SelfTest_Active()) SelfTest_OnFrame();
  Fixes_OnFrame();
  Stutter_OnFrame(g_sessionCount);
  SoundCache_OnFrame();
  SaveNotice_OnFrame();
  BackgroundSave_OnFrame();
  if (!g_row.open || g_kind != K_NONE) { Hook_Render(self, edx); return; }
  WarmUp(self, edx);
  if (g_loadedAt && !*(int*)((char*)self + 0x144)) {
    Diag::Log("first picture %.0f ms after the end of the load, %.0f ms after its beginning", Ms(Now() - g_loadedAt), Ms(Now() - g_loadedAt) + g_lastSessionMs);
    g_loadedAt = 0;
    Heap_SessionEnd();
    if (Sampler::Active()) Sampler::End("AFTER_LOAD");
  }
  // frames after a load: the first one contains the engine's fixed precache wait, later ones show lazy loading
  int before = g_sessionCount;
  long long t0 = Now();
  Hook_Render(self, edx);
  double ms = Ms(Now() - t0);
  if (g_sessionCount != before) ms -= g_lastSessionMs;     // another plugin loaded or saved inside this frame
  if (!g_row.open) return;
  if (g_row.firstFrameMs < 0) { g_row.firstFrameMs = ms; return; }
  if (ms > g_row.worstFrameMs) g_row.worstFrameMs = ms;
  if (ms > 50.0) g_row.slowFrames++;
  if (++g_row.frames >= 120) FlushRow();
}

int __fastcall MenuRun_h(void*, void*);
auto Hook_MenuRun = HOOK(0x004DB9A0, &MenuRun_h);
int __fastcall MenuRun_h(void* self, void* edx) {
  static bool first = true;
  EnsureConfigured();
  Diag::LateInit();
  if (first) {
    first = false;
    if (Sampler::Active() && !InSession()) Sampler::End("STARTUP");
    Diag::Log("main menu reached");
    Diag::SetPhase("main menu");
  }
  if (SelfTest_Active() && SelfTest_AtMenu()) return 0;    // the caller ignores the result
  return Hook_MenuRun(self, edx);
}

// ================================================================ settings
// They live in Gothic.ini, section [ZFASTSAVELOAD]. zCOption::ReadInt also adds missing keys with their defaults, so
// they show up in the file after the first run.
static void EnsureConfigured() {
  static bool configured = false;
  if (configured || !zoptions) return;
  configured = true;
  if (!SelfTest_Active()) {                 // a test script sets its own switches and must not touch the ini
    auto ini = [](const char* key, int def) { return zoptions->ReadInt(zSTRING("ZFASTSAVELOAD"), key, def); };
    g_profLevel = ini("Profiler", 0);
    g_keepMinFreeMB = ini("KeepResourcesMinFreeMB", 1200);
    g_lowMemoryMB = ini("LowMemoryWarningMB", 250);
    g_stutterMs = ini("StutterLogMs", 0);
    g_saveNotice = ini("SaveNotice", 1) != 0;
    g_worldCacheFile = ini("WorldCacheFile", 1) != 0;
    g_loadNotice = ini("LoadNotice", 1) != 0;
    g_soundCacheMB = ini("SoundCacheMB", 100);
    g_soundCacheMs = ini("SoundCacheMs", 600000);
    g_fixSkyCrash = ini("FixSkyCrash", 1) != 0;
    for (int i = 0; i < OPT_COUNT; i++) { g_optMode[i] = ini(g_optKeys[i], g_optDefault[i]); g_optOn[i] = g_optMode[i] != 0; }
  }
  Diag::Log("settings: %s, profiler %d, KeepResources needs %d MB free address space (%u MB free now)", OptString().c_str(), g_profLevel, g_keepMinFreeMB, FreeVA());
}

static void ReportExtra(Diag::PutFn put) {
  put("options:");
  for (int i = 0; i < OPT_COUNT; i++) put(" %s=%d%s", g_optKeys[i], g_optMode[i], g_optOn[i] ? "" : "(off)");
  put("\r\nsession: %s, resources held: %s\r\n", g_kind == K_NONE ? "none" : KindName(g_kind), g_keeping ? "yes" : "no");
  put("counters: reads %ld, fills %ld, lines %ld, waypoints %ld, map %ld, writes %ld, dialogs %ld\r\n",
      S.readServed, S.readFills, S.lineFast, S.fastWp, S.mapFast, S.writeBuffered, S.infoCount);
}

static void Attach() {
  g_mainThread = GetCurrentThreadId();
  char exe[MAX_PATH]; GetModuleFileNameA(nullptr, exe, MAX_PATH);
  std::string dir = exe; dir = dir.substr(0, dir.find_last_of("\\/") + 1);
  std::string ini = dir + "Gothic.ini";
  Diag::Init(dir + "zFastSaveLoad\\", ZFSL_VERSION);
  Diag::SetReportExtra(&ReportExtra);
  BackgroundSave_SetFallback(&SaveAgain);
  Diag::SetBeforeExit([] { BackgroundSave_Wait(); Stutter_LogTotals(); });
  // zoptions does not exist yet: read the ini directly, so read-ahead already works while the game starts
  g_profLevel = GetPrivateProfileIntA("ZFASTSAVELOAD", "Profiler", 0, ini.c_str());
  for (int i = 0; i < OPT_COUNT; i++) {
    g_optMode[i] = GetPrivateProfileIntA("ZFASTSAVELOAD", g_optKeys[i], g_optDefault[i], ini.c_str());
    g_optOn[i] = g_optMode[i] != 0;
  }
  SelfTest_Init();
  if (g_profLevel) {
    Sampler::Init((dir + "zFastSaveLoad\\prof").c_str());
    Sampler::BeginAsync();
  }
}

void SelfTest_SetProfiler(int level) {
  g_profLevel = level;
  if (level) Sampler::Init((Diag::Dir() + "prof").c_str());
}
int  Sessions() { return g_sessionCount; }
void FinishRow() { FlushRow(); }

} // namespace Gothic_II_Addon

BOOL WINAPI DllMain(HMODULE, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    if (GetGameVersion() != Engine_G2A) return FALSE;
    if (!ZFSL_Active()) return TRUE;   // a zFastSaveLoad_dev.dll is installed next to us: stay inactive
    Gothic_II_Addon::Attach();
  }
  return TRUE;
}
