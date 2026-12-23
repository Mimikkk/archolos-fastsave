// zFastSaveLoad - protection against two crashes that are not caused by loading itself (GitHub issue #1).
//
//  LowMemoryWarningMB  the game is a 32-bit process. When its address space runs out, saving and loading crash in the
//                      engine (zCBuffer does not check its allocation). A message on the screen tells the player in time.
//  FixSkyCrash         zCPolygon::ClipToFrustum copies vertices into a table of 8,199 entries without checking for its end.
//                      Behind the table is its own counter, so an overflow leads to writes to random addresses.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_Fixes, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))

int g_lowMemoryMB = 250;                 // 0 = no warning
bool g_fixSkyCrash = true;

// ---------------------------------------------------------------- low memory warning
static const unsigned kNeedBlockMB = 50;                // a save needs one block of 25 MB
static const DWORD kCheckEvery = 5000, kRepeatAfter = 120000;

void Fixes_OnFrame() {
  static DWORD lastCheck = 0, lastWarning = 0;
  static bool warned = false;
  DWORD now = GetTickCount();
  if (g_lowMemoryMB <= 0 || InSession() || now - lastCheck < kCheckEvery) return;
  lastCheck = now;
  MEMORYSTATUSEX m{ sizeof(m) }; GlobalMemoryStatusEx(&m);
  unsigned freeMB = (unsigned)(m.ullAvailVirtual >> 20);
  if (freeMB >= 2u * g_lowMemoryMB) return;             // plenty: do not walk the address space
  unsigned block = Diag::LargestFreeBlockMB();
  if (freeMB >= (unsigned)g_lowMemoryMB && block >= kNeedBlockMB) return;
  if (warned && now - lastWarning < kRepeatAfter) return;
  warned = true; lastWarning = now;
  Diag::Log("!!! low memory: %u MB of address space free, largest block %u MB (limit %d MB). Save and restart the game", freeMB, block, g_lowMemoryMB);
  if (screen) {
    static zCOLOR red(255, 80, 60, 255);
    screen->PrintTimedCXY(zSTRING("Low memory: save and restart the game"), 10000.0f, &red);
  }
}

// ---------------------------------------------------------------- sky crash
// The counters are reset by zCPolygon::PrepareRendering once per zCWorld::Render. Doing the same when the table is nearly
// full is safe for memory: everything that still points into it points to static memory. Polygons that were clipped but not
// drawn yet can be wrong for one frame.
static int& s_numClipFeat = *(int*)0x00921334;
static const int kClipFeatLimit = 7800;                 // of 8,199: one polygon needs far less than the rest

int __fastcall ClipToFrustum_h(void*, int);
auto Hook_ClipToFrustum = HOOK(0x005B7B20, &ClipToFrustum_h);
int __fastcall ClipToFrustum_h(void* poly, int planes) {
  if (g_fixSkyCrash && s_numClipFeat >= kClipFeatLimit) {
    static long count = 0;
    if (++count <= 5) Diag::Log("table of clipped vertices was full (%d) and has been reset, the original would have crashed soon%s", s_numClipFeat, count == 5 ? "  (not logged any more)" : "");
    ((void(__cdecl*)())0x005B79F0)();                   // zCPolygon::PrepareRendering
  }
  return Hook_ClipToFrustum(poly, planes);
}

} // namespace Gothic_II_Addon
