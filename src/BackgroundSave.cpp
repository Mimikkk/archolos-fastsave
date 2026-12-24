// zFastSaveLoad - BackgroundSave: the game goes on while the save is written.
//
// Windows can clone a running process (ntdll!RtlCloneUserProcess, what fork is on other systems). The clone starts with the
// same memory, but both sides get their own copy of a page as soon as one of them writes to it. So the clone holds the world
// exactly as it was at the moment of saving, and writes it with the normal functions of the engine while the player goes on.
//
//   game   empties the slot, copies the files of other worlds and plugins (CopyFromCurrent), clones itself, goes on
//   clone  runs the rest of oCGame::WriteSavegame and ends itself with the exit code kDone
//
// Rules for the clone: it has only this one thread, no window and no graphics device. It must not draw, and it must never
// return to the game loop. Everything that touches the save folders waits for it first. If it fails or hangs, the game saves
// again in the normal way.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <cstdio>
#include <vector>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_Background, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

struct CloneInfo { ULONG length; HANDLE process, thread; DWORD processId, threadId; BYTE image[256]; };
typedef LONG(NTAPI* CloneFn)(ULONG flags, void* processSecurity, void* threadSecurity, HANDLE debugPort, CloneInfo* info);
typedef LONG(NTAPI* TerminateFn)(HANDLE process, LONG code);

static const LONG kIsClone = 297;
static const DWORD kDone = 77, kFailed = 78;
static const DWORD kTimeout = 30000;

static bool g_isClone = false;
static HANDLE g_process = nullptr;
static int g_slot = 0;
static DWORD g_started = 0;
static void (*g_saveAgain)(int slot) = nullptr;

bool InClone() { return g_isClone; }
bool BackgroundSave_Running() { return g_process != nullptr; }
void BackgroundSave_SetFallback(void (*saveAgain)(int)) { g_saveAgain = saveAgain; }

// Every archive starts with the name of the Windows user. That is a question to another process, so the game asks before.
static char g_user[257] = {};
BOOL WINAPI UserName_h(char*, DWORD*);
static auto Hook_UserName = Union::CreateHook((void*)GetProcAddress(LoadLibraryA("advapi32.dll"), "GetUserNameA"), &UserName_h, Union::HookType::Hook_Detours);
BOOL WINAPI UserName_h(char* out, DWORD* size) {
  if (!g_isClone) return Hook_UserName(out, size);
  const DWORD need = (DWORD)strlen(g_user) + 1;
  if (!out || *size < need) { *size = need; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
  memcpy(out, g_user, need);
  *size = need;
  return TRUE;
}

// Windows keeps some data (time zone, folders) in memory that all processes share. A clone does not get it, and GetLocalTime
// would crash. The game copies it before, and the clone puts the copy at the same address.
static char* g_shared = nullptr;
static std::vector<char> g_sharedCopy;

static void CopyShared() {
  // PEB: +4C ReadOnlySharedMemoryBase
  char* base = *(char**)(__readfsdword(0x30) + 0x4C);
  MEMORY_BASIC_INFORMATION m{};
  g_sharedCopy.clear();
  g_shared = base;
  for (char* p = base; base && VirtualQuery(p, &m, sizeof(m)) && m.AllocationBase == base; p += m.RegionSize) {
    const size_t at = g_sharedCopy.size();
    g_sharedCopy.resize(at + m.RegionSize);
    if (m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) memcpy(&g_sharedCopy[at], p, m.RegionSize);
  }
}

static void RestoreShared() {
  MEMORY_BASIC_INFORMATION m{};
  if (g_sharedCopy.empty() || !VirtualQuery(g_shared, &m, sizeof(m)) || m.State != MEM_FREE) return;
  if (VirtualAlloc(g_shared, g_sharedCopy.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == g_shared) memcpy(g_shared, g_sharedCopy.data(), g_sharedCopy.size());
}

// Scripts of the game run machine code from normal memory. The game is allowed to, but this permission is not inherited.
static void AllowScriptCode() {
  typedef LONG(NTAPI* SetFn)(HANDLE, ULONG, void*, ULONG);
  static SetFn set = (SetFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSetInformationProcess");
  // ProcessExecuteFlags, MEM_EXECUTE_OPTION_ENABLE
  ULONG flags = 2;
  if (set) set(GetCurrentProcess(), 0x22, &flags, sizeof(flags));
}

static TerminateFn Terminate() { static TerminateFn f = (TerminateFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtTerminateProcess"); return f; }

// The clone cannot write a normal crash report (that needs a second thread): log the place and the return addresses.
// It may be unable to open files, so the text goes through shared memory and the game writes it to the log.
struct Note { char text[2000]; };
static Note* g_note = nullptr;

static void CreateNote() {
  if (g_note) return;
  HANDLE m = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Note), nullptr);
  if (m) g_note = (Note*)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Note));
}

static int LogFault(EXCEPTION_POINTERS* ep) {
  const EXCEPTION_RECORD& r = *ep->ExceptionRecord;
  char stack[600] = {};
  int n = 0;
  const DWORD* p = (const DWORD*)ep->ContextRecord->Esp;
  for (int i = 0; i < 400 && n < 560; i++) {
    MEMORY_BASIC_INFORMATION m{};
    DWORD a = p[i];
    if (a < 0x00401000 || !VirtualQuery((void*)a, &m, sizeof(m)) || m.State != MEM_COMMIT || !(m.Protect & 0xF0)) continue;
    n += sprintf(stack + n, " %08lX", a);
  }
  HANDLE probe = CreateFileA((Diag::Dir() + "clone.tmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  DWORD error = probe == INVALID_HANDLE_VALUE ? GetLastError() : 0;
  if (g_note) sprintf(g_note->text, "probe %lu, exception %08lX at %08X (address %08X), code addresses on the stack:%s", error,
            r.ExceptionCode, (unsigned)r.ExceptionAddress, r.NumberParameters > 1 ? (unsigned)r.ExceptionInformation[1] : 0, stack);
  return EXCEPTION_EXECUTE_HANDLER;
}

static bool Run(void (*work)(void*), void* arg) {
  __try { work(arg); return true; }
  __except (LogFault(GetExceptionInformation())) { return false; }
}

// true = a clone is writing the save. The clone itself never returns from here.
bool BackgroundSave_Start(int slot, void (*work)(void*), void* arg) {
  static CloneFn clone = (CloneFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlCloneUserProcess");
  if (!clone || !Terminate()) return false;
  CreateNote();
  DWORD size = sizeof(g_user);
  if (!g_user[0] && !Hook_UserName(g_user, &size)) return false;
  if (g_note) g_note->text[0] = 0;
  CopyShared();
  // the writer thread must not hold a lock at the moment of the copy
  Diag::FlushLater();
  CloneInfo info{};
  info.length = sizeof(info);
  LONG status = clone(0, nullptr, nullptr, nullptr, &info);
  if (status == kIsClone) {
    g_isClone = true;
    RestoreShared();
    AllowScriptCode();
    Diag::EnterClone();
    bool ok = Run(work, arg);
    Terminate()(GetCurrentProcess(), ok ? kDone : kFailed);
  }
  if (status < 0) {
    Diag::Log("BackgroundSave: Windows could not clone the game (%08lX), saving normally", status);
    return false;
  }
  CloseHandle(info.thread);
  g_process = info.process;
  g_slot = slot;
  g_started = GetTickCount();
  SaveNotice_Begin();
  return true;
}

static void Finish(bool hung) {
  DWORD code = 0, ms = GetTickCount() - g_started;
  if (hung) TerminateProcess(g_process, kFailed);
  WaitForSingleObject(g_process, 5000);
  GetExitCodeProcess(g_process, &code);
  CloseHandle(g_process);
  g_process = nullptr;
  if (code == kDone) { SaveNotice_Done(); Diag::Log("save slot %d was written in the background, done after %lu ms", g_slot, ms); return; }
  Diag::Log("!!! BackgroundSave: the save of slot %d %s (exit code %lX after %lu ms), saving again in the normal way", g_slot, hung ? "hung" : "failed", code, ms);
  if (g_note && g_note->text[0]) Diag::Log("    %s", g_note->text);
  if (g_saveAgain) g_saveAgain(g_slot);
}

// before anything reads or changes the save folders
void BackgroundSave_Wait() {
  if (!g_process || g_isClone) return;
  DWORD waited = GetTickCount() - g_started, left = waited < kTimeout ? kTimeout - waited : 0;
  Finish(WaitForSingleObject(g_process, left) != WAIT_OBJECT_0);
}

void BackgroundSave_OnFrame() {
  if (!g_process) return;
  bool ended = WaitForSingleObject(g_process, 0) == WAIT_OBJECT_0;
  if (ended || GetTickCount() - g_started > kTimeout) Finish(!ended);
}

} // namespace Gothic_II_Addon
