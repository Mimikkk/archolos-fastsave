// zFastSaveLoad - always-on diagnostics: log, breadcrumbs, crash reports, unclean-exit detection.
//
// How a crash reaches us (Gothic2.exe 2.6):
//   1. The vectored handler sees every exception first and keeps a copy of the last one per thread.
//   2. Main thread: nothing inside the game handles it, so the search reaches WinMain's __except filter
//      (0x00502EA9), which calls zCExceptionHandler::WalkReleaseCallbacks and returns
//      EXCEPTION_CONTINUE_SEARCH. The faulting stack is still intact there -> report from that hook.
//   3. Any thread: the process-wide filter runs (the engine's own zCExceptionHandler::
//      UnhandledExceptionFilter, installed through BugslayerUtil, or ours, installed on the first frame).
// Whichever comes first writes the report; the others are ignored. The game's own crash box still appears.

#include <Windows.h>
#include <Psapi.h>
#include <DbgHelp.h>
#include <intrin.h>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <vector>
#include <functional>
#include <ctime>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include "Diag.h"

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "advapi32.lib")

HOOKSPACE(zFastSaveLoad_Diag, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Diag {

static std::string g_dir;
static char g_version[64] = "?";
static DWORD g_mainTid = 0;
static DWORD g_startTick = 0;
static void (*g_extra)(PutFn) = nullptr;

const std::string& Dir() { return g_dir; }
void SetReportExtra(void (*fn)(PutFn)) { g_extra = fn; }

// ---------------------------------------------------------------- state file (breadcrumbs)
static const int kCrumbs = 64;
struct CrumbRec { DWORD tick, tid; char text[120]; };
struct State {
  DWORD magic, size, pid;
  DWORD exitKind;                 // 0 = running / killed, 1 = clean, 2 = crash report written
  SYSTEMTIME started;
  DWORD startTick, lastTick;
  char version[64];
  char exitText[64];
  char phase[160];
  volatile LONG next;
  CrumbRec crumbs[kCrumbs];
};
static const DWORD kMagic = 0x4C53465A;   // "ZFSL"
static State g_fallback;                  // used if the file cannot be mapped
static State* g_st = &g_fallback;
static void (*g_beforeExit)() = nullptr;
void SetBeforeExit(void (*fn)()) { g_beforeExit = fn; }

void Crumb(const char* fmt, ...) {
  LONG i = InterlockedIncrement(&g_st->next) - 1;
  CrumbRec& c = g_st->crumbs[(unsigned)i % kCrumbs];
  c.tick = GetTickCount(); c.tid = GetCurrentThreadId();
  va_list a; va_start(a, fmt); _vsnprintf(c.text, sizeof(c.text) - 1, fmt, a); va_end(a);
  c.text[sizeof(c.text) - 1] = 0;
  g_st->lastTick = c.tick;
}

void SetPhase(const char* fmt, ...) {
  char buf[160];
  va_list a; va_start(a, fmt); _vsnprintf(buf, sizeof(buf) - 1, fmt, a); va_end(a);
  buf[sizeof(buf) - 1] = 0;
  memcpy(g_st->phase, buf, sizeof(buf));
  Crumb("phase: %s", buf);
}

// ---------------------------------------------------------------- log
// The main thread only adds to this list. Without the thread (while the game starts, in a clone, after the end of the game)
// everything is written at once.
static SRWLOCK g_laterLock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_laterAdded = CONDITION_VARIABLE_INIT, g_laterDone = CONDITION_VARIABLE_INIT;
static std::vector<std::function<void()>> g_later;
static bool g_laterOn = false, g_laterBusy = false;

static DWORD WINAPI LaterThread(void*) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  std::vector<std::function<void()>> work;
  AcquireSRWLockExclusive(&g_laterLock);
  for (;;) {
    while (g_later.empty()) SleepConditionVariableSRW(&g_laterAdded, &g_laterLock, INFINITE, 0);
    work.swap(g_later);
    g_laterBusy = true;
    ReleaseSRWLockExclusive(&g_laterLock);
    for (auto& w : work) w();
    work.clear();
    AcquireSRWLockExclusive(&g_laterLock);
    g_laterBusy = false;
    WakeAllConditionVariable(&g_laterDone);
  }
}

void Later(std::function<void()> work) {
  if (!g_laterOn) { work(); return; }
  AcquireSRWLockExclusive(&g_laterLock);
  g_later.push_back(std::move(work));
  ReleaseSRWLockExclusive(&g_laterLock);
  WakeConditionVariable(&g_laterAdded);
}

void FlushLater() {
  if (!g_laterOn) return;
  AcquireSRWLockExclusive(&g_laterLock);
  // a crash of the writer itself must not hang the game
  for (int i = 0; i < 20 && (g_laterBusy || !g_later.empty()); i++) SleepConditionVariableSRW(&g_laterDone, &g_laterLock, 100, 0);
  ReleaseSRWLockExclusive(&g_laterLock);
}

void EnterClone() { g_st = &g_fallback; g_laterOn = false; }
static void StartLater() { if (HANDLE t = CreateThread(nullptr, 0, LaterThread, nullptr, 0, nullptr)) { CloseHandle(t); g_laterOn = true; } }

// for blocks: everything that was logged before comes first
FILE* OpenLog() { FlushLater(); return g_dir.empty() ? nullptr : fopen((g_dir + "zFastSaveLoad.log").c_str(), "a"); }

void Log(const char* fmt, ...) {
  if (g_dir.empty()) return;
  char text[4096];
  SYSTEMTIME st; GetLocalTime(&st);
  int n = sprintf(text, "%02d:%02d:%02d  ", st.wHour, st.wMinute, st.wSecond);
  va_list a; va_start(a, fmt); _vsnprintf(text + n, sizeof(text) - n - 2, fmt, a); va_end(a);
  text[sizeof(text) - 2] = 0;
  std::string line = std::string(text) + "\n";
  Later([line] {
    FILE* f = fopen((g_dir + "zFastSaveLoad.log").c_str(), "a");
    if (!f) return;
    fputs(line.c_str(), f);
    fclose(f);
  });
  // real problems may be followed by a crash
  if (strncmp(text + n, "!!!", 3) == 0) FlushLater();
}

static void PrintCrumbs(FILE* f, const State& s) {
  LONG n = s.next, first = n > kCrumbs ? n - kCrumbs : 0;
  for (LONG i = first; i < n; i++) {
    const CrumbRec& c = s.crumbs[(unsigned)i % kCrumbs];
    fprintf(f, "    %9.3f s  [%5lu]  %.119s\n", (c.tick - s.startTick) / 1000.0, c.tid, c.text);
  }
}

static ULONGLONG g_unclean = 0;           // start of the previous run in seconds since 1970, if it ended without a report

static void ReportPreviousRun(const State& s) {
  if (s.magic != kMagic || s.size != sizeof(State) || s.exitKind != 0) return;
  SYSTEMTIME utc; FILETIME ft;
  if (TzSpecificLocalTimeToSystemTime(nullptr, &s.started, &utc) && SystemTimeToFileTime(&utc, &ft))
    g_unclean = (((ULONGLONG)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000ull) / 10000000;
  if (FILE* f = OpenLog()) {
    fprintf(f, "!!! The previous run (started %04d-%02d-%02d %02d:%02d:%02d, plugin %.63s) did not exit cleanly and left no crash report:\n"
               "    it was killed, hung, or died without an exception. Last activity after %.1f s, last phase: %.159s\n"
               "    last breadcrumbs:\n",
            s.started.wYear, s.started.wMonth, s.started.wDay, s.started.wHour, s.started.wMinute, s.started.wSecond,
            s.version, (s.lastTick - s.startTick) / 1000.0, s.phase);
    PrintCrumbs(f, s);
    fclose(f);
  }
}

static void CleanExit(const char* how) {
  if (g_st->exitKind != 0) return;
  strncpy(g_st->exitText, how, sizeof(g_st->exitText) - 1);
  g_st->exitKind = 1;
}

// ---------------------------------------------------------------- module list (cached: no loader lock in a crash)
struct Mod { uintptr_t lo, hi; char name[40]; };
static Mod g_mods[256];
static volatile LONG g_modCount = 0;

void RefreshModules() {
  HMODULE h[256]; DWORD need = 0;
  if (!EnumProcessModules(GetCurrentProcess(), h, sizeof(h), &need)) return;
  LONG n = 0;
  for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 256; i++) {
    MODULEINFO mi{}; char path[MAX_PATH] = {};
    if (!GetModuleInformation(GetCurrentProcess(), h[i], &mi, sizeof(mi))) continue;
    GetModuleFileNameA(h[i], path, MAX_PATH);
    const char* base = strrchr(path, '\\');
    Mod& m = g_mods[n++];
    m.lo = (uintptr_t)mi.lpBaseOfDll; m.hi = m.lo + mi.SizeOfImage;
    strncpy(m.name, base ? base + 1 : path, sizeof(m.name) - 1);
  }
  g_modCount = n;
}

unsigned LargestFreeBlockMB() {
  MEMORY_BASIC_INFORMATION mi; SIZE_T best = 0;
  for (uintptr_t a = 0x10000; VirtualQuery((void*)a, &mi, sizeof(mi)); ) {
    if (mi.State == MEM_FREE && mi.RegionSize > best) best = mi.RegionSize;
    uintptr_t next = (uintptr_t)mi.BaseAddress + mi.RegionSize;
    if (next <= a) break;
    a = next;
  }
  return (unsigned)(best >> 20);
}

static const Mod* FindMod(uintptr_t a) {
  for (LONG i = 0; i < g_modCount; i++) if (a >= g_mods[i].lo && a < g_mods[i].hi) return &g_mods[i];
  return nullptr;
}

// ---------------------------------------------------------------- crash report (runs on its own thread, no heap)
struct Crash { const char* via; EXCEPTION_RECORD rec; CONTEXT ctx; DWORD tid; uintptr_t stackBase; };
static Crash g_crash;
static volatile LONG g_crashTaken = 0;
static HANDLE g_crashReq = nullptr, g_crashAck = nullptr;
static HANDLE g_out = INVALID_HANDLE_VALUE;

static void Put(const char* fmt, ...) {
  static char buf[1024];
  va_list a; va_start(a, fmt); int n = _vsnprintf(buf, sizeof(buf) - 1, fmt, a); va_end(a);
  if (n < 0) n = sizeof(buf) - 1;
  DWORD w; WriteFile(g_out, buf, (DWORD)n, &w, nullptr);
}

static const char* ExName(DWORD c) {
  switch (c) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "noncontinuable exception";
    case 0xC0000374: return "heap corruption";
    case 0xE06D7363: return "C++ exception";
    default: return "exception";
  }
}

static void PutAddr(const char* prefix, uintptr_t a, const char* suffix) {
  const Mod* m = FindMod(a);
  if (m) Put("%s%08X  %s+%X%s", prefix, (unsigned)a, m->name, (unsigned)(a - m->lo), suffix);
  else Put("%s%08X  (no module)%s", prefix, (unsigned)a, suffix);
}

static bool IsReturnAddress(uintptr_t v) {   // preceded by a CALL instruction?
  __try {
    const uint8_t* p = (const uint8_t*)v;
    if (p[-5] == 0xE8) return true;
    for (int n = 2; n <= 7; n++) if (p[-n] == 0xFF && (p[-n + 1] & 0x38) == 0x10) return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {}
  return false;
}

static void PutStack() {
  int shown = 0;
  __try {
    for (uintptr_t p = g_crash.ctx.Esp & ~3u; p + 4 <= g_crash.stackBase && shown < 80; p += 4) {
      uintptr_t v = *(const uintptr_t*)p;
      if (!FindMod(v) || !IsReturnAddress(v)) continue;
      PutAddr("  ", v, "\r\n"); shown++;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) { Put("  (stack unreadable from here)\r\n"); }
}

// Keep the newest `keep` files of one kind so that dumps cannot fill the disk.
static void Prune(const char* pattern, int keep) {
  for (;;) {
    char path[MAX_PATH]; _snprintf(path, MAX_PATH - 1, "%scrash\\%s", g_dir.c_str(), pattern); path[MAX_PATH - 1] = 0;
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(path, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    int n = 0; char oldest[MAX_PATH] = {};
    do { n++; if (!oldest[0] || strcmp(fd.cFileName, oldest) < 0) strcpy(oldest, fd.cFileName); } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (n <= keep) return;
    _snprintf(path, MAX_PATH - 1, "%scrash\\%s", g_dir.c_str(), oldest);
    if (!DeleteFileA(path)) return;
  }
}

static void WriteReport() {
  SYSTEMTIME st; GetLocalTime(&st);
  char base[MAX_PATH], path[MAX_PATH];
  _snprintf(base, MAX_PATH - 1, "%scrash\\%04d%02d%02d_%02d%02d%02d", g_dir.c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  base[MAX_PATH - 1] = 0;
  _snprintf(path, MAX_PATH - 1, "%s.txt", base); path[MAX_PATH - 1] = 0;
  g_out = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  const CONTEXT& c = g_crash.ctx; const EXCEPTION_RECORD& r = g_crash.rec;
  uintptr_t at = (uintptr_t)r.ExceptionAddress;
  if (g_out != INVALID_HANDLE_VALUE) {
    Put("zFastSaveLoad %s crash report, %04d-%02d-%02d %02d:%02d:%02d, %.1f s after start\r\n", g_version,
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, (GetTickCount() - g_startTick) / 1000.0);
    Put("%s (%08X) on %s thread %lu, caught by %s\r\n", ExName(r.ExceptionCode), r.ExceptionCode,
        g_crash.tid == g_mainTid ? "the main" : "a background", g_crash.tid, g_crash.via);
    PutAddr("at ", at, "\r\n");
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2)
      Put("%s address %08X\r\n", r.ExceptionInformation[0] == 1 ? "writing" : r.ExceptionInformation[0] == 8 ? "executing" : "reading", (unsigned)r.ExceptionInformation[1]);
    Put("eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X eip=%08X\r\n",
        c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp, c.Esp, c.Eip);
    MEMORYSTATUSEX ms{ sizeof(ms) }; GlobalMemoryStatusEx(&ms);
    PROCESS_MEMORY_COUNTERS_EX pm{}; pm.cb = sizeof(pm);
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof(pm));
    Put("private memory %u MB (peak %u MB), free address space %u MB, largest free block %u MB\r\n", (unsigned)(pm.PrivateUsage >> 20), (unsigned)(pm.PeakPagefileUsage >> 20), (unsigned)(ms.ullAvailVirtual >> 20), LargestFreeBlockMB());
    Put("phase: %.159s\r\n", g_st->phase);
    if (g_extra) { __try { g_extra(&Put); } __except (EXCEPTION_EXECUTE_HANDLER) { Put("(options unavailable)\r\n"); } }
    Put("\r\npossible call stack (return addresses on the stack, may contain stale ones; tools\\crash.py adds names):\r\n");
    PutAddr("  ", c.Eip, "\r\n");
    PutStack();
    Put("\r\nbreadcrumbs, newest last:\r\n");
    LONG n = g_st->next, first = n > kCrumbs ? n - kCrumbs : 0;
    for (LONG i = first; i < n; i++) {
      const CrumbRec& b = g_st->crumbs[(unsigned)i % kCrumbs];
      Put("  %9.3f s  [%5lu]  %.119s\r\n", (b.tick - g_st->startTick) / 1000.0, b.tid, b.text);
    }
    Put("\r\nmodules:\r\n");
    for (LONG i = 0; i < g_modCount; i++) Put("  %08X-%08X  %s\r\n", (unsigned)g_mods[i].lo, (unsigned)g_mods[i].hi, g_mods[i].name);
    FlushFileBuffers(g_out);
    CloseHandle(g_out);
  }
  g_st->exitKind = 2;
  _snprintf(g_st->exitText, sizeof(g_st->exitText) - 1, "crash %08X", r.ExceptionCode);

  _snprintf(path, MAX_PATH - 1, "%s.dmp", base); path[MAX_PATH - 1] = 0;
  HANDLE d = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (d != INVALID_HANDLE_VALUE) {
    EXCEPTION_POINTERS ep{ &g_crash.rec, &g_crash.ctx };
    MINIDUMP_EXCEPTION_INFORMATION mei{ g_crash.tid, &ep, FALSE };
    auto type = (MINIDUMP_TYPE)(MiniDumpWithDataSegs | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    static HMODULE dbg = GetModuleHandleA("dbghelp.dll");
    typedef BOOL(WINAPI* DumpFn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
    auto dump = dbg ? (DumpFn)GetProcAddress(dbg, "MiniDumpWriteDump") : nullptr;
    BOOL ok = dump && dump(GetCurrentProcess(), GetCurrentProcessId(), d, type, &mei, nullptr, nullptr);
    CloseHandle(d);
    if (!ok) DeleteFileA(path);
  }
  Prune("*.dmp", 5); Prune("*.txt", 20);

  // the log line goes last: it uses the CRT, whose heap may be what is broken
  char log[MAX_PATH]; _snprintf(log, MAX_PATH - 1, "%szFastSaveLoad.log", g_dir.c_str()); log[MAX_PATH - 1] = 0;
  g_out = CreateFileA(log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (g_out != INVALID_HANDLE_VALUE) {
    Put("%02d:%02d:%02d  !!! CRASH: %s, phase: %.159s\r\n", st.wHour, st.wMinute, st.wSecond, ExName(r.ExceptionCode), g_st->phase);
    PutAddr("          at ", at, "\r\n");
    Put("          report: %s.txt\r\n", base);
    CloseHandle(g_out);
  }
}

static DWORD WINAPI CrashThread(void*) {
  WaitForSingleObject(g_crashReq, INFINITE);
  __try { WriteReport(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
  SetEvent(g_crashAck);
  return 0;
}

static void ReportCrash(const char* via, const EXCEPTION_RECORD* rec, const CONTEXT* ctx) {
  if (!g_crashReq || InterlockedExchange(&g_crashTaken, 1)) return;
  g_crash.via = via; g_crash.rec = *rec; g_crash.ctx = *ctx; g_crash.tid = GetCurrentThreadId();
  g_crash.stackBase = (uintptr_t)((NT_TIB*)NtCurrentTeb())->StackBase;
  SetEvent(g_crashReq);
  WaitForSingleObject(g_crashAck, 30000);   // never hang the game's own crash handling for good
}

// ---------------------------------------------------------------- hook audit
struct HookNote { unsigned addr; uint8_t before[5]; };
static HookNote g_hooks[160];            // zero-initialised: usable during static initialisation of the other files
static int g_hookCount = 0;

void NoteHook(unsigned addr) {
  if (g_hookCount >= 160) return;
  HookNote& h = g_hooks[g_hookCount++];
  h.addr = addr; memcpy(h.before, (const void*)addr, 5);
}

static const char* JumpOwner(const uint8_t* code, uintptr_t addr) {
  if (code[0] != 0xE9) return nullptr;
  int32_t rel; memcpy(&rel, code + 1, 4);
  const Mod* m = FindMod(addr + 5 + rel);
  return m ? m->name : "generated code";
}

void ReportHooks() {
  const Mod* self = FindMod((uintptr_t)&ReportHooks);
  int bad = 0;
  for (int i = 0; i < g_hookCount; i++) {
    const HookNote& h = g_hooks[i];
    const char* now = JumpOwner((const uint8_t*)h.addr, h.addr);
    const char* before = JumpOwner(h.before, h.addr);
    if (!now) { Log("!!! hook at %08X is not in place", h.addr); bad++; }
    else if (!self || strcmp(now, self->name) != 0) Log("function %08X is also hooked by %s, which runs before us", h.addr, now);
    if (before && self && strcmp(before, self->name) != 0) Log("function %08X was already hooked by %s, which runs after us", h.addr, before);
  }
  Log("%d hooks checked, %d missing", g_hookCount, bad);
}

// ---------------------------------------------------------------- exception sources
struct LastException { DWORD tick; bool valid; EXCEPTION_RECORD rec; CONTEXT ctx; };
static thread_local LastException t_last;
static volatile LONG g_faultCrumbs = 0;

static LONG CALLBACK Vectored(EXCEPTION_POINTERS* ep) {
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  bool cpp = code == 0xE06D7363;
  bool fault = (code & 0xF0000000) == 0xC0000000;
  if (!cpp && !fault) return EXCEPTION_CONTINUE_SEARCH;
  t_last.rec = *ep->ExceptionRecord; t_last.ctx = *ep->ContextRecord; t_last.tick = GetTickCount(); t_last.valid = true;
  // Handled faults are normal (IsBadReadPtr probes etc.), so only the first few leave a breadcrumb.
  if (fault && code != EXCEPTION_STACK_OVERFLOW && InterlockedIncrement(&g_faultCrumbs) <= 32) {
    uintptr_t a = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    const Mod* m = FindMod(a);
    Crumb("first-chance %08X at %s+%X", code, m ? m->name : "?", (unsigned)(m ? a - m->lo : a));
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

static LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
static LONG WINAPI TopFilter(EXCEPTION_POINTERS* ep) {
  ReportCrash("the process filter", ep->ExceptionRecord, ep->ContextRecord);
  return g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

#define DHOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))

long __stdcall EngineFilter_h(EXCEPTION_POINTERS*);
auto Hook_EngineFilter = DHOOK(0x004C88C0, &EngineFilter_h);
long __stdcall EngineFilter_h(EXCEPTION_POINTERS* ep) {
  if (ep) ReportCrash("the engine's filter", ep->ExceptionRecord, ep->ContextRecord);
  return Hook_EngineFilter(ep);
}

// zCExceptionHandler::WalkReleaseCallbacks: called from WinMain's __except filter (crash) and from libExit (normal exit).
void __cdecl WalkRelease_h();
auto Hook_WalkRelease = DHOOK(0x004C9120, &WalkRelease_h);
void __cdecl WalkRelease_h() {
  uintptr_t caller = (uintptr_t)_ReturnAddress();
  if (caller >= 0x00502EA9 && caller < 0x00502EB4) {
    if (t_last.valid) ReportCrash("WinMain's exception filter", &t_last.rec, &t_last.ctx);
  }
  Hook_WalkRelease();
}

// CGameManager::Done: the game loop has ended on purpose. It usually ends in _exit and never returns, so the exit
// counts as clean from here on. A crash during shutdown still writes its report.
void __fastcall GmDone_h(void*, void*);
auto Hook_GmDone = DHOOK(0x004254E0, &GmDone_h);
void __fastcall GmDone_h(void* self, void* edx) {
  if (g_beforeExit) g_beforeExit();
  SetPhase("shutting down");
  CleanExit("CGameManager::Done");
  Log("game closed by the player");
  FlushLater();
  g_laterOn = false;
  Hook_GmDone(self, edx);
}

// ---------------------------------------------------------------- init
void Init(const std::string& dir, const char* version) {
  g_dir = dir; g_mainTid = GetCurrentThreadId(); g_startTick = GetTickCount();
  strncpy(g_version, version, sizeof(g_version) - 1);
  CreateDirectoryA(dir.c_str(), nullptr);
  CreateDirectoryA((dir + "crash").c_str(), nullptr);

  std::string log = dir + "zFastSaveLoad.log";
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (GetFileAttributesExA(log.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 2 * 1024 * 1024)
    MoveFileExA(log.c_str(), (log + ".old").c_str(), MOVEFILE_REPLACE_EXISTING);

  SYSTEMTIME st; GetLocalTime(&st);
  if (FILE* f = OpenLog()) {
    fprintf(f, "\n##### %04d-%02d-%02d %02d:%02d:%02d  zFastSaveLoad %s started (pid %lu) #####\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, g_version, GetCurrentProcessId());
    fclose(f);
  }

  HANDLE f = CreateFileA((dir + "state.bin").c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f != INVALID_HANDLE_VALUE) {
    if (HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READWRITE, 0, sizeof(State), nullptr)) {
      if (void* v = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(State))) g_st = (State*)v;
      CloseHandle(m);
    }
    CloseHandle(f);
  }
  ReportPreviousRun(*g_st);
  memset(g_st, 0, sizeof(State));
  g_st->magic = kMagic; g_st->size = sizeof(State); g_st->pid = GetCurrentProcessId();
  g_st->started = st; g_st->startTick = g_st->lastTick = g_startTick;
  strncpy(g_st->version, g_version, sizeof(g_st->version) - 1);
  SetPhase("starting up");

  g_crashReq = CreateEventA(nullptr, FALSE, FALSE, nullptr);
  g_crashAck = CreateEventA(nullptr, TRUE, FALSE, nullptr);
  if (HANDLE t = CreateThread(nullptr, 0, CrashThread, nullptr, 0, nullptr)) CloseHandle(t);
  AddVectoredExceptionHandler(0, Vectored);
}

// Some crashes never reach a handler inside the process (fail fast, 0xC0000409, and hangs). Windows records them, so the
// next start looks there. Own thread: the event log service can be slow.
static DWORD WINAPI PreviousRunThread(void*) {
  HANDLE log = OpenEventLogA(nullptr, "Application");
  if (!log) return 0;
  static DWORD buf[0x10000 / 4];
  DWORD got = 0, need = 0; int found = 0;
  const DWORD until = (DWORD)time(nullptr) - (GetTickCount() - g_startTick) / 1000;   // start of this run
  for (bool more = true; more && ReadEventLogA(log, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_BACKWARDS_READ, 0, buf, sizeof(buf), &got, &need); )
    for (char* p = (char*)buf; p < (char*)buf + got; p += ((EVENTLOGRECORD*)p)->Length) {
      const EVENTLOGRECORD& r = *(EVENTLOGRECORD*)p;
      if (r.TimeGenerated < g_unclean) { more = false; break; }
      if (r.TimeGenerated > until) continue;
      const char* source = p + sizeof(EVENTLOGRECORD);
      bool crash = !strcmp(source, "Application Error"), hang = !strcmp(source, "Application Hang");
      if (!crash && !hang) continue;
      const char* str[8] = {}; const char* q = p + r.StringOffset;
      for (int i = 0; i < 8 && i < r.NumStrings; i++) { str[i] = q; q += strlen(q) + 1; }
      if (!str[0] || _stricmp(str[0], "Gothic2.exe") != 0) continue;
      if (crash && str[7]) Log("Windows recorded a crash of the previous run: exception %.20s at %.60s+%.20s", str[6], str[3], str[7]);
      else Log("Windows recorded that the previous run %s", crash ? "crashed" : "stopped responding");
      if (++found >= 5) { more = false; break; }
    }
  CloseEventLog(log);
  if (!found) Log("Windows recorded no crash of the previous run");
  return 0;
}

// GD3D11 has no version resource, but its version is in the DLL as text: "X17.8-dev17 (Sep 15 2024) ...".
static void Gd3d11Version(HMODULE h, char (&out)[64]) {
  MODULEINFO mi{};
  if (!GetModuleInformation(GetCurrentProcess(), h, &mi, sizeof(mi))) return;
  __try {
    const char* p = (const char*)mi.lpBaseOfDll; const char* end = p + mi.SizeOfImage - sizeof(out);
    for (; p < end; p++)
      if (p[0] == 'X' && p[1] == '1' && isdigit((unsigned char)p[2]) && p[3] == '.' && isdigit((unsigned char)p[4]) && p[5] == '-') {
        for (int i = 0; i < 40 && p[i] >= ' ' && p[i] < 127; i++) { out[i] = p[i]; if (p[i] == ')') break; }
        break;
      }
  } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// The renderer has a large influence on the loading time, so its version belongs in the log.
static void LogRenderer() {
  HMODULE h[256]; DWORD need = 0;
  if (!EnumProcessModules(GetCurrentProcess(), h, sizeof(h), &need)) return;
  char win[MAX_PATH] = {}; UINT winLen = GetWindowsDirectoryA(win, MAX_PATH);
  bool own = false;
  for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 256; i++) {
    char path[MAX_PATH] = {};
    if (!GetModuleFileNameA(h[i], path, MAX_PATH - 1) || _strnicmp(path, win, winLen) == 0) continue;   // not the ones of Windows
    const char* base = strrchr(path, '\\'); base = base ? base + 1 : path;
    bool gd3d11 = strstr(path, "\\GD3D11\\") && !_strnicmp(base, "g2a", 3);
    if (!gd3d11 && _stricmp(base, "ddraw.dll") && _strnicmp(base, "dxvk", 4) && _stricmp(base, "d3d9.dll") && _stricmp(base, "d3d11.dll")) continue;
    own = true;
    std::string name, version; DWORD zero = 0, size = GetFileVersionInfoSizeA(path, &zero);
    std::string info(size, 0);
    struct { WORD lang, page; } *tr = nullptr; UINT n = 0;
    if (size && GetFileVersionInfoA(path, 0, size, &info[0]) && VerQueryValueA(&info[0], "\\VarFileInfo\\Translation", (void**)&tr, &n) && n >= 4) {
      auto get = [&](const char* key) { char q[80], *v = nullptr; UINT l = 0; sprintf(q, "\\StringFileInfo\\%04x%04x\\%s", tr->lang, tr->page, key); return VerQueryValueA(&info[0], q, (void**)&v, &l) && l ? std::string(v) : std::string(); };
      name = get("ProductName"); version = get("ProductVersion"); if (version.empty()) version = get("FileVersion");
    }
    if (gd3d11) { name = "GD3D11"; char v[64] = {}; Gd3d11Version(h[i], v); version = v; }
    WIN32_FILE_ATTRIBUTE_DATA fa{}; GetFileAttributesExA(path, GetFileExInfoStandard, &fa);
    Log("renderer: %s  %.60s %.60s (%lu bytes)", base, name.empty() ? "no version information" : name.c_str(), version.c_str(), fa.nFileSizeLow);
  }
  if (!own) Log("renderer: the DirectX of Windows, no replacement");
}

void LateInit() {
  static bool done = false;
  if (done) return;
  done = true;
  char sys[MAX_PATH] = {}; GetSystemDirectoryA(sys, MAX_PATH);   // SysWOW64 for this 32-bit process
  if (!GetModuleHandleA("dbghelp.dll")) LoadLibraryA((std::string(sys) + "\\dbghelp.dll").c_str());
  RefreshModules();
  ReportHooks();
  LogRenderer();
  if (g_unclean) if (HANDLE t = CreateThread(nullptr, 0, PreviousRunThread, nullptr, 0, nullptr)) CloseHandle(t);
  g_prevFilter = SetUnhandledExceptionFilter(TopFilter);
  if (g_prevFilter == TopFilter) g_prevFilter = nullptr;
  StartLater();
}

} // namespace Diag
