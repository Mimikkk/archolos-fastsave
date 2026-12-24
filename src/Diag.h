#pragma once
#include <Windows.h>
#include <string>
#include <functional>

// Always-on diagnostics. Everything lives in System\zFastSaveLoad\:
//   zFastSaveLoad.log   one block per load / save, warnings, crash notices
//   state.bin           memory-mapped breadcrumbs: they survive a crash or a killed process, and the next
//                       start reports them if the previous run did not exit cleanly
//   crash\*.txt, *.dmp  crash report and minidump
namespace Diag {
  void Init(const std::string& dir, const char* version);   // DllMain
  void LateInit();                                          // first menu / frame: exception filter, module list
  const std::string& Dir();

  void Log(const char* fmt, ...);        // one timestamped line
  void Later(std::function<void()> work); // file I/O that the game must not wait for, in order, on a thread of its own
  void FlushLater();                     // waits until all of it is done
  FILE* OpenLog();                       // for multi-line blocks
  void Crumb(const char* fmt, ...);      // breadcrumb only (cheap, no file I/O)
  void SetPhase(const char* fmt, ...);   // what the game is doing right now
  void EnterClone();                     // breadcrumbs of a cloned process must not go into the file of the game
  void SetBeforeExit(void (*fn)());      // runs when the player leaves the game
  void RefreshModules();
  unsigned LargestFreeBlockMB();         // walks the address space: some milliseconds at most

  void NoteHook(unsigned addr);          // remembers what was at the address before we hook it
  void ReportHooks();                    // logs hooks that are missing or shared with another module

  typedef void (*PutFn)(const char* fmt, ...);
  void SetReportExtra(void (*fn)(PutFn put));   // options / counters for the crash report (must not allocate)
}
