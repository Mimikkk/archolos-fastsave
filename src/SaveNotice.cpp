// zFastSaveLoad - a small sign in the corner while a save is written, instead of a frozen screen.
//
// A ring of dots turns while the clone works (see BackgroundSave.cpp). "Game saved" only appears after the clone has reported
// that the save is complete, or after the normal save that replaces a failed one.
// The dots and the text use the font of the game, so no texture has to be installed.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <cmath>
#include "Common.h"
#include "Diag.h"

namespace Gothic_II_Addon {

bool g_saveNotice = true;

static const DWORD kLeastTurning = 900, kSavedFor = 2200, kFade = 600;
static const int kDots = 10;

static enum { N_NONE, N_SAVING, N_SAVED } g_state = N_NONE;
static DWORD g_since = 0;
static bool g_finished = false;
static zCView* g_view = nullptr;

// code page 1250, like all texts of the game
static bool Polish();
bool SaveNotice_Polish() { return Polish(); }
static bool Polish() {
  static const bool pl = [] {
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string s = exe;
    for (int i = 0; i < 2; i++) s = s.substr(0, s.find_last_of("/\\"));
    return GetFileAttributesA((s + "/Data/KM_LocalizationPL.mod").c_str()) != INVALID_FILE_ATTRIBUTES;
  }();
  return pl;
}

void SaveNotice_Begin() { g_state = N_SAVING; g_since = GetTickCount(); g_finished = false; }
void SaveNotice_Done() { if (g_state == N_SAVING) g_finished = true; }

// for a new world, and so that the sign is not on the picture of the next save
void SaveNotice_Hide() {
  g_state = N_NONE;
  if (g_view) g_view->ClrPrintwin();
}

static void Dot(int x, int y, const char* text, int light, int alpha) {
  g_view->SetFontColor(zCOLOR((unsigned char)(255 * light / 255), (unsigned char)(225 * light / 255), (unsigned char)(170 * light / 255), (unsigned char)alpha));
  g_view->Print(x, y, text);
}

void SaveNotice_OnFrame() {
  if (g_state == N_NONE || !screen || InSession()) return;
  if (!g_saveNotice) { g_state = N_NONE; return; }
  const DWORD now = GetTickCount();
  if (g_state == N_SAVING && g_finished && now - g_since >= kLeastTurning) { g_state = N_SAVED; g_since = now; }
  const DWORD age = now - g_since;
  if (g_state == N_SAVED && age >= kSavedFor) { SaveNotice_Hide(); return; }
  if (!g_view) {
    g_view = new zCView(0, 0, 8192, 8192);
    g_view->SetFont("FONT_OLD_10_WHITE_HI.TGA");
    screen->InsertItem(g_view);
  }
  g_view->ClrPrintwin();
  int alpha = 255;
  if (g_state == N_SAVED && age > kSavedFor - kFade) alpha = (int)(255 * (kSavedFor - age) / kFade);
  if (g_state == N_SAVING && age < 200) alpha = (int)(255 * age / 200);

  const char* text = g_state == N_SAVING ? (Polish() ? "Zapisywanie..." : "Saving...") : (Polish() ? "Gra zapisana" : "Game saved");
  zSTRING line(text);
  const int width = g_view->FontSize(line), right = 7900, top = 420;
  Dot(right - width, top, text, 255, alpha);
  if (g_state != N_SAVING) return;

  // 8192 units are the whole screen in both directions: correct the ring for the shape of the screen
  const float shape = zrenderer && zrenderer->vid_ydim > 0 ? (float)zrenderer->vid_xdim / zrenderer->vid_ydim : 1.78f;
  const float radius = 95.0f, turn = (now % 1000) / 1000.0f * kDots;
  zSTRING dot(".");
  const int half = g_view->FontSize(dot) / 2;
  for (int i = 0; i < kDots; i++) {
    const float angle = i * 6.2831853f / kDots;
    // the dot at the front of the turn is the brightest, the ones behind it fade away
    float behind = turn - i;
    if (behind < 0) behind += kDots;
    const int light = 40 + (int)(215 * (1.0f - behind / kDots));
    const int x = right - width - 230 + (int)(sinf(angle) * radius) - half, y = top - 20 - (int)(cosf(angle) * radius * shape);
    Dot(x, y, ".", light, alpha * light / 255);
  }
}

} // namespace Gothic_II_Addon
