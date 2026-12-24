// zFastSaveLoad - LoadNotice: no loading screen. The last picture of the game stays, with a small sign in the corner.
//
// While a save is loaded the main thread is busy and cannot draw. The sign is a small transparent window of its own, drawn by
// its own thread, so it turns smoothly all the time. It never gets the focus, and clicks go through it.
// In exclusive full screen no other window can be seen: then the normal loading screen is used.

#include <Windows.h>
#include <shellapi.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <cmath>
#include <string>
#include "Common.h"
#include "Diag.h"

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")

namespace Gothic_II_Addon {

bool g_loadNotice = true;

static HANDLE g_thread = nullptr, g_wake = nullptr;
// 0 = hidden, 1 = loading, 2 = loaded
static volatile LONG g_show = 0;
static volatile LONG g_x = 0, g_y = 0, g_scale = 100;
static bool g_polish = false;

static const int kDots = 10;
static const float kPi2 = 6.2831853f;

struct Canvas {
  int w = 0, h = 0;
  HDC dc = nullptr;
  HBITMAP bitmap = nullptr;
  unsigned* pixels = nullptr;
  HFONT font = nullptr;
  bool Create(int width, int height, int fontSize) {
    w = width; h = height;
    dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&pixels, nullptr, 0);
    font = CreateFontW(-fontSize, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Palatino Linotype");
    if (!dc || !bitmap || !font) return false;
    SelectObject(dc, bitmap);
    SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    return true;
  }
  ~Canvas() { if (dc) DeleteDC(dc); if (bitmap) DeleteObject(bitmap); if (font) DeleteObject(font); }
};

// a round dot with soft edges, as coverage in the blue channel
static void Dot(Canvas& c, float cx, float cy, float r, float light) {
  for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++)
    for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
      if (x < 0 || y < 0 || x >= c.w || y >= c.h) continue;
      const float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
      float a = r + 0.5f - d;
      a = a < 0 ? 0 : a > 1 ? 1 : a;
      const unsigned v = (unsigned)(a * light * 255);
      if (v > (c.pixels[y * c.w + x] & 0xFF)) c.pixels[y * c.w + x] = v;
    }
}

static void Draw(Canvas& c, bool loaded, float turn, float strength) {
  memset(c.pixels, 0, c.w * c.h * 4);
  const wchar_t* text = loaded ? (g_polish ? L"Załadowano" : L"Loaded") : (g_polish ? L"Ładowanie..." : L"Loading...");
  RECT r{ 0, 0, c.w, c.h };
  SetTextColor(c.dc, RGB(255, 255, 255));
  SIZE size{};
  GetTextExtentPoint32W(c.dc, text, (int)wcslen(text), &size);
  r.left = c.w - size.cx - 6;
  DrawTextW(c.dc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
  GdiFlush();
  if (!loaded) {
    const float radius = c.h * 0.27f, cx = r.left - c.h * 0.55f, cy = c.h * 0.5f;
    for (int i = 0; i < kDots; i++) {
      float behind = turn * kDots - i;
      while (behind < 0) behind += kDots;
      const float angle = i * kPi2 / kDots;
      Dot(c, cx + sinf(angle) * radius, cy - cosf(angle) * radius, c.h * 0.042f, 0.12f + 0.88f * (1 - behind / kDots));
    }
  }
  // coverage -> color with a dark edge, so that it can be read on a bright sky. Colors are multiplied by the opacity
  static std::vector<unsigned char> cover;
  cover.resize(c.w * c.h);
  for (int i = 0; i < c.w * c.h; i++) cover[i] = (unsigned char)(c.pixels[i] & 0xFF);
  for (int y = 0; y < c.h; y++)
    for (int x = 0; x < c.w; x++) {
      const int i = y * c.w + x;
      unsigned edge = 0;
      for (int dy = -1; dy <= 2; dy++) for (int dx = -1; dx <= 2; dx++) {
        const int nx = x - dx, ny = y - dy;
        if (nx >= 0 && ny >= 0 && nx < c.w && ny < c.h && cover[ny * c.w + nx] > edge) edge = cover[ny * c.w + nx];
      }
      const float a = cover[i] / 255.0f, shade = edge / 255.0f * 0.75f;
      const float all = (a + shade * (1 - a)) * strength, ink = a * strength;
      c.pixels[i] = (unsigned)(all * 255) << 24 | (unsigned)(ink * 255) << 16 | (unsigned)(ink * 225) << 8 | (unsigned)(ink * 170);
    }
}

static DWORD WINAPI NoticeThread(void*) {
  WNDCLASSA wc{};
  wc.lpfnWndProc = DefWindowProcA;
  wc.hInstance = GetModuleHandleA(nullptr);
  wc.lpszClassName = "zFastSaveLoadNotice";
  RegisterClassA(&wc);
  HWND window = nullptr;
  Canvas* canvas = nullptr;
  for (;;) {
    if (!g_show) {
      if (window) { DestroyWindow(window); window = nullptr; }
      delete canvas; canvas = nullptr;
      WaitForSingleObject(g_wake, INFINITE);
      continue;
    }
    if (!window) {
      const int h = 64 * g_scale / 100;
      canvas = new Canvas();
      if (!canvas->Create(h * 6, h, h * 45 / 100)) { InterlockedExchange(&g_show, 0); continue; }
      window = CreateWindowExA(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, "", WS_POPUP,
                               g_x - h * 6, g_y, h * 6, h, nullptr, nullptr, wc.hInstance, nullptr);
      if (!window) { InterlockedExchange(&g_show, 0); continue; }
    }
    const DWORD begin = GetTickCount();
    DWORD loadedAt = 0;
    bool visible = false;
    while (g_show) {
      MSG m;
      while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
      const DWORD now = GetTickCount();
      const bool loaded = g_show == 2;
      if (loaded && !loadedAt) loadedAt = now;
      float strength = (now - begin) / 150.0f;
      if (loaded) {
        const DWORD age = now - loadedAt;
        if (age > 1400) { InterlockedCompareExchange(&g_show, 0, 2); break; }
        strength = age > 900 ? (1400 - age) / 500.0f : 1;
      }
      Draw(*canvas, loaded, (now % 1000) / 1000.0f, strength > 1 ? 1 : strength);
      POINT from{ 0, 0 };
      SIZE size{ canvas->w, canvas->h };
      BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
      UpdateLayeredWindow(window, nullptr, nullptr, &size, canvas->dc, &from, 0, &blend, ULW_ALPHA);
      if (!visible) { visible = true; ShowWindow(window, SW_SHOWNOACTIVATE); }
      Sleep(15);
    }
  }
}

// true = the sign is shown, and the loading screen is not needed
bool LoadNotice_Begin() {
  if (!g_loadNotice) return false;
  HWND game = GetActiveWindow();
  if (!game) game = GetForegroundWindow();
  DWORD pid = 0;
  if (!game || !GetWindowThreadProcessId(game, &pid) || pid != GetCurrentProcessId()) return false;
  QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
  if (SHQueryUserNotificationState(&state) == S_OK && state == QUNS_RUNNING_D3D_FULL_SCREEN) return false;
  RECT r{};
  if (!GetClientRect(game, &r) || r.bottom < 200) return false;
  POINT corner{ r.right, 0 };
  ClientToScreen(game, &corner);
  g_x = corner.x - r.right * 35 / 1000;
  g_y = corner.y + r.bottom * 28 / 1000;
  g_scale = r.bottom * 100 / 1080;
  g_polish = SaveNotice_Polish();
  if (!g_thread) {
    g_wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, NoticeThread, nullptr, 0, nullptr);
    if (!g_thread) return false;
  }
  InterlockedExchange(&g_show, 1);
  SetEvent(g_wake);
  return true;
}

void LoadNotice_End() { InterlockedCompareExchange(&g_show, 2, 1); }

} // namespace Gothic_II_Addon
