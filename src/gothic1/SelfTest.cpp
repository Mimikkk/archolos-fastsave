// The same scripted test driver as in Gothic II (..\SelfTest.cpp), with the commands that make sense here. Only active when the
// environment variable ZFSL_SELFTEST names a script file. One command per line:
//   new / load N / save N / wait FRAMES / beam WAYPOINT / waypoints / level WORLD.ZEN WAYPOINT / quit
#include <Windows.h>
#include <Union/Hook.h>
#include <ZenGin/zGothicAPI.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include "Common.h"

namespace Gothic_I_Classic {

struct TestCommand { std::string op, a, b; };
static std::vector<TestCommand> g_commands;
static size_t g_next = 0;
static int g_waiting = 0;

static void TestLog(const std::string& text) {
  static const std::string folder = [] { char exe[MAX_PATH] = {}; GetModuleFileNameA(nullptr, exe, MAX_PATH); std::string s = exe; return s.substr(0, s.find_last_of("/\\") + 1) + "zFastSaveLoad"; }();
  CreateDirectoryA(folder.c_str(), nullptr);
  if (FILE* f = fopen((folder + "/zFastSaveLoad.log").c_str(), "a")) { fprintf(f, "%10lu  SELFTEST %s\n", GetTickCount(), text.c_str()); fclose(f); }
}

bool SelfTest_Active() {
  static const bool active = [] {
    char path[MAX_PATH] = {};
    if (!GetEnvironmentVariableA("ZFSL_SELFTEST", path, MAX_PATH)) return false;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
      std::istringstream is(line);
      TestCommand c;
      if (is >> c.op && c.op[0] != '#') { is >> c.a >> c.b; g_commands.push_back(c); }
    }
    return !g_commands.empty();
  }();
  return active;
}

// The first load or the new game starts in the main menu: as if the player had chosen it there
bool SelfTest_AtMenu() {
  if (!SelfTest_Active() || g_next >= g_commands.size() || !gameMan) return false;
  const TestCommand c = g_commands[g_next];
  if (c.op != "new" && (c.op != "load" || !gameMan->menu_load_savegame)) return false;
  g_next++;
  TestLog(c.op + " " + c.a + " from the main menu");
  if (c.op == "load") gameMan->menu_load_savegame->m_selSlot = atoi(c.a.c_str());
  zoptions->WriteString(zSTRING("INTERNAL"), "menuAction", zSTRING(c.op == "new" ? "NEW_GAME" : "SAVEGAME_LOAD"), 0);
  return true;
}

// at the start of oCGame::Render
void SelfTest_OnFrame() {
  static bool running = false;
  if (!SelfTest_Active() || running || g_next >= g_commands.size()) return;
  if (g_waiting > 0) { g_waiting--; return; }
  const TestCommand c = g_commands[g_next++];
  if (c.op == "wait") { g_waiting = atoi(c.a.c_str()); return; }
  running = true;
  TestLog(c.op + " " + c.a + " " + c.b);
  if (c.op == "load") gameMan->Read_Savegame(atoi(c.a.c_str()));
  else if (c.op == "save") gameMan->Write_Savegame(atoi(c.a.c_str()));
  else if (c.op == "beam") { if (oCNpc::player) oCNpc::player->BeamTo(zSTRING(c.a.c_str())); }
  else if (c.op == "level") ogame->TriggerChangeLevel(zSTRING(c.a.c_str()), zSTRING(c.b.c_str()));
  else if (c.op == "waypoints") {
    std::string all;
    for (auto* l = ogame->GetGameWorld()->wayNet->wplist.next; l; l = l->next) all += std::string(l->data->name.ToChar()) + " ";
    TestLog(all);
  }
  else if (c.op == "quit") gameMan->exitGame = TRUE;
  else TestLog("!!! unknown command");
  running = false;
}

} // namespace Gothic_I_Classic
