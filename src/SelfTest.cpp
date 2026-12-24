// zFastSaveLoad - scripted in-game test driver.
// Only active when the environment variable ZFSL_SELFTEST names a script file (tools\selftest.ps1 sets it).
// One command per line, '#' starts a comment:
//   load N / save N          through CGameManager, like the menu does
//   rawsave N                only writes the save files of slot N, without rendering. Several in a row run in the same
//                            frame, so nothing in the world moves between them (compares options off / on). Directly
//                            after a load it also runs in the same frame: the save shows exactly what was loaded
//   level WORLD.ZEN WP       level change, like a oCTriggerChangeLevel would do
//   wait N                   N rendered frames
//   die                      kills the player, like losing a fight (then load again: the usual way to play)
//   inventory                opens and closes the inventory (its small world is disposed of when it closes)
//   stutter N                sets StutterLogMs
//   beam WP                  moves the player to a waypoint: loads what is around it
//   sound NAME               loads a sound file like a dialog does, and logs the time
//   lowmem N                 sets LowMemoryWarningMB
//   opts V                   set every optimization to V (0 / 1); opt KEY V sets a single one
//   profile 0|1              sampling profiler
//   sample 1 / sample 0      sampling profiler while playing; "sample 1 slow" keeps only frames slower than "stutter"
//   log TEXT                 note in the log
//   crash / crashthread      write to address 0 (tests the crash reports)
//   quit                     leave the game normally
#include <Windows.h>
#include <Union/Hook.h>
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <string>
#include <fstream>
#include <sstream>
#include "Common.h"
#include "Diag.h"
#include "Sampler.h"

namespace Gothic_II_Addon {

void SelfTest_SetProfiler(int level);
int  Sessions();
void FinishRow();

struct Cmd { std::string op, a, b; };
static std::vector<Cmd> g_cmds;
static size_t g_pc = 0;
static bool g_active = false;
static int g_wait = 0;
static int g_levelFrom = -1;       // session count when a level change was requested

bool SelfTest_Active() { return g_active; }

void SelfTest_Init() {
  char path[MAX_PATH] = {};
  if (!GetEnvironmentVariableA("ZFSL_SELFTEST", path, MAX_PATH)) return;
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    std::istringstream is(line);
    Cmd c; is >> c.op;
    if (c.op == "log") std::getline(is >> std::ws, c.a); else is >> c.a >> c.b;
    g_cmds.push_back(c);
  }
  g_active = !g_cmds.empty();
  Diag::Log("SELFTEST script %s: %u commands", path, (unsigned)g_cmds.size());
}

static bool Configure(const Cmd& c) {        // commands that need no running game
  if (c.op == "opts") { for (int i = 0; i < OPT_COUNT; i++) g_optMode[i] = atoi(c.a.c_str()); }
  else if (c.op == "opt") { for (int i = 0; i < OPT_COUNT; i++) if (c.a == g_optKeys[i]) g_optMode[i] = atoi(c.b.c_str()); }
  else if (c.op == "profile") SelfTest_SetProfiler(atoi(c.a.c_str()));
  else if (c.op == "log") Diag::Log("SELFTEST %s", c.a.c_str());
  else if (c.op == "stutter") g_stutterMs = atoi(c.a.c_str());
  else return false;
  // outside a session the switches apply at once (reads during level streaming etc.)
  for (int i = 0; i < OPT_COUNT; i++) g_optOn[i] = g_optMode[i] != 0;
  return true;
}

static void Quit() {
  FinishRow();
  gameMan->exitGame = TRUE; gameMan->exitSession = TRUE;
}

// The first load happens from the main menu: pretend the player picked the slot in the load menu.
bool SelfTest_AtMenu() {
  while (g_pc < g_cmds.size() && Configure(g_cmds[g_pc])) g_pc++;
  if (g_pc >= g_cmds.size() || g_cmds[g_pc].op != "load" || !gameMan || !gameMan->menu_load_savegame) return false;
  int slot = atoi(g_cmds[g_pc++].a.c_str());
  Diag::Log("SELFTEST load %d from the main menu", slot);
  gameMan->menu_load_savegame->m_selSlot = slot;
  zoptions->WriteString(zSTRING("INTERNAL"), "menuAction", zSTRING("SAVEGAME_LOAD"), 0);
  return true;
}

static DWORD WINAPI CrashThreadProc(void*) { *(volatile int*)0 = 2; return 0; }

// Called at the start of oCGame::Render: the same place other plugins use for quick saves.
// Write_Savegame renders a frame for the thumbnail before it saves: commands must not start from inside a command.
static void RunCommands();
void SelfTest_OnFrame() {
  static bool running = false;
  if (running) return;
  running = true;
  RunCommands();
  running = false;
}

static void RunCommands() {
  if (g_wait > 0) { g_wait--; return; }
  if (g_levelFrom >= 0) {
    if (Sessions() == g_levelFrom) return;     // level change still pending
    g_levelFrom = -1;
  }
  while (g_pc < g_cmds.size()) {
    if (Configure(g_cmds[g_pc])) { g_pc++; continue; }
    const std::string op = g_cmds[g_pc].op;
    bool loadThenSave = op == "load" && g_pc + 1 < g_cmds.size() && g_cmds[g_pc + 1].op == "rawsave";
    if (op != "rawsave" && !loadThenSave) break;
    int slot = atoi(g_cmds[g_pc++].a.c_str());
    Diag::Log("SELFTEST %s %d", op.c_str(), slot);
    if (loadThenSave) gameMan->Read_Savegame(slot); else ogame->WriteSavegame(slot, TRUE);
  }
  if (g_pc >= g_cmds.size()) return;
  const Cmd c = g_cmds[g_pc++];
  if (c.op == "wait") { g_wait = atoi(c.a.c_str()); return; }
  Diag::Log("SELFTEST %s %s %s", c.op.c_str(), c.a.c_str(), c.b.c_str());
  if (c.op == "load") gameMan->Read_Savegame(atoi(c.a.c_str()));
  else if (c.op == "save") gameMan->Write_Savegame(atoi(c.a.c_str()));
  else if (c.op == "level") { g_levelFrom = Sessions(); ogame->TriggerChangeLevel(zSTRING(c.a.c_str()), zSTRING(c.b.c_str())); }
  else if (c.op == "die") { if (oCNpc::player) { oCNpc::player->SetAttribute(NPC_ATR_HITPOINTS, 0); oCNpc::player->DoDie(nullptr); } }
  else if (c.op == "inventory") { if (oCNpc::player) { oCNpc::player->OpenInventory(0); oCNpc::player->CloseInventory(); } }
  else if (c.op == "beam") { if (oCNpc::player) oCNpc::player->BeamTo(zSTRING(c.a.c_str())); }
  else if (c.op == "sound") {
    LARGE_INTEGER a, b, f;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    zCSoundFX* s = zsound ? zsound->LoadSoundFX(zSTRING(c.a.c_str())) : nullptr;
    int handle = s ? zsound->PlaySound(s, 0) : -1;
    QueryPerformanceCounter(&b);
    Diag::Log("SELFTEST sound %s: %.2f ms, handle %d", c.a.c_str(), (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart, handle);
    if (s) s->Release();
  }
  else if (c.op == "sample") { if (atoi(c.a.c_str())) { SelfTest_SetProfiler(1); SelfTest_SetProfiler(0); Sampler::SlowFramesOnly(c.b == "slow"); Sampler::Begin(); } else Sampler::End("PLAY"); }
  else if (c.op == "lowmem") g_lowMemoryMB = atoi(c.a.c_str());
  else if (c.op == "crash") *(volatile int*)0 = 1;
  else if (c.op == "crashthread") CloseHandle(CreateThread(nullptr, 0, CrashThreadProc, nullptr, 0, nullptr));
  else if (c.op == "quit") Quit();
  else Diag::Log("SELFTEST unknown command");
}

} // namespace Gothic_II_Addon
