// zFastSaveLoad - algorithmic optimizations of the Gothic II Addon (2.6 fix) save/load paths, for Archolos.
//
// Every replacement reproduces the exact behaviour of the original engine function as read from the
// disassembly of Gothic2.exe (addresses below). Each one has a switch in Gothic.ini [ZFASTSAVELOAD].
//
//  FastFileRead   zFILE_VDFS::Read              1-byte / few-byte reads through vdfs32g -> 64 KB read-ahead
//  FastLineRead   zCArchiverGeneric::RestoreStringEOL  one virtual Read per byte -> straight from the read-ahead
//  FastWaypoints  zCWayNet::GetWaypoint         binary search over a linked list -> same search over an array
//  FastStringMap  GETStringMap (97 buckets)     long hash chains in the BinSafe archiver -> shadow hash index
//  FastFileWrite  zFILE_FILE::Write             tiny fwrite calls while saving -> 64 KB write buffer
//  FastInfoSort   oCInfoManager ctor/Unarchive  quadratic sorted-list inserts of all C_INFOs -> one stable sort
//  FastRayCacheList   zCRayCache::~zCRayCache   every destroyed NPC walks the list of all ray caches -> direct unlink
//  FastGroundTraces   zCBspTree::TraceRay       static world traces of unmoved objects are remembered between loads
//  FastInventoryLoad  oCWorld::RemoveFromLists  searches all world objects for items that were never in the world

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <string>
#include <unordered_map>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_Opt, GetGameVersion() == Engine_G2A && ZFSL_Active());

#include "Text.h"
#include <unordered_set>
#include <emmintrin.h>
#include <algorithm>

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))
#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

Stats S{};

// engine string layout: zSTRING = { vtbl, std::string { alloc, char* ptr, size_t len, size_t cap } }
static inline const char* ZPtr(const void* z) { const char* p = AT(const char* const, z, 8); return p ? p : ""; }
static inline unsigned ZLen(const void* z) { return AT(const unsigned, z, 12); }

// =====================================================================================================
// FastWaypoints - zCWayNet::GetWaypoint (0x007B0330, __fastcall: ecx = this, edx = const zSTRING&)
// The original binary-searches wplist (a sorted *linked list*: every probe walks the list from the
// head). Same algorithm, same probes, same side effect (a probe copies its vob name into wp->name),
// but on an array snapshot of the list.
// =====================================================================================================
struct WpCache { void* net = nullptr; void* head = nullptr; std::vector<void*> arr; long calls = 0; };
static WpCache g_wp;

static void NearInvalidate();
static void WpInvalidate() { g_wp.net = nullptr; g_wp.arr.clear(); NearInvalidate(); }

static void WpBuild(void* net) {
  g_wp.arr.clear();
  for (void* node = AT(void*, net, 0x30); node; node = AT(void*, node, 8)) g_wp.arr.push_back(AT(void*, node, 4));
  g_wp.net = net; g_wp.head = AT(void*, net, 0x30); g_wp.calls = 0;
}

typedef void* (__thiscall* StrAssignFn)(void* self, const void* src, unsigned pos, unsigned n);
static const StrAssignFn StrAssign = (StrAssignFn)0x00402DC0;

void* __fastcall GetWaypoint_h(void* net, const void* name);
auto Hook_GetWaypoint = HOOK(0x007B0330, &GetWaypoint_h);
void* __fastcall GetWaypoint_h(void* net, const void* name) {
  if (!g_optOn[OPT_Waypoints] || !IsMainThread()) return Hook_GetWaypoint(net, name);
  if (g_wp.net != net || g_wp.head != AT(void*, net, 0x30) || ++g_wp.calls > 8192) WpBuild(net);
  auto& a = g_wp.arr;
  int n = (int)a.size();
  if (n <= 0) return nullptr;
  const char* q = ZPtr(name); unsigned ql = ZLen(name);
  int lo = 0, hi = n - 1, mid = (lo + hi) / 2;
  for (;;) {
    char* wp = (char*)a[mid];
    if (void* vob = AT(void*, wp, 0x70)) {                        // wp->name = wp->wpvob->GetObjectName()
      const zSTRING& on = ((zCObject*)vob)->GetObjectName();
      StrAssign(wp + 0x60, (const char*)&on + 4, 0, 0xFFFFFFFFu);
    }
    const char* w = ZPtr(wp + 0x5C); unsigned wl = ZLen(wp + 0x5C);
    int c = memcmp(q, w, ql < wl ? ql : wl);
    if (c == 0) c = ql < wl ? -1 : (ql != wl ? 1 : 0);
    else c = c < 0 ? -1 : 1;
    if (hi > lo) {
      if (c > 0) lo = mid + 1;
      else if (c < 0) hi = mid - 1;
      else { S.fastWp++; return wp; }
      mid = (lo + hi) / 2;
    } else {
      S.fastWp++;
      return c == 0 ? wp : nullptr;
    }
  }
}

// =====================================================================================================
// FastNearestWaypoint - zCWayNet::GetNearestWaypoint (0x007AD660, __fastcall: ecx = this, edx = const zVEC3&)
// NPCs and scripts ask for it all the time, and the original walks through all 18,159 waypoints: 4 % of the time while playing.
// Here the coordinates are kept in arrays and compared four at a time. The few waypoints that are (nearly) the nearest are put
// into a list of their own, in the same order, and the original chooses from it.
//   net: +30 list; node: +04 waypoint, +08 next; waypoint: +44 position; distance = |dx| + |dy| + |dz|
// =====================================================================================================
struct NearNode { void* unused; void* waypoint; NearNode* next; };
struct NearCache { void* net = nullptr; void* head = nullptr; DWORD built = 0; int count = 0; std::vector<float> x, y, z; std::vector<void*> wp; };
static NearCache g_near;
static void NearInvalidate() { g_near.net = nullptr; }

static void NearBuild(void* net) {
  NearCache& n = g_near;
  n.x.clear(); n.y.clear(); n.z.clear(); n.wp.clear();
  for (void* node = AT(void*, net, 0x30); node; node = AT(void*, node, 8)) {
    void* wp = AT(void*, node, 4);
    n.wp.push_back(wp);
    n.x.push_back(AT(float, wp, 0x44)); n.y.push_back(AT(float, wp, 0x48)); n.z.push_back(AT(float, wp, 0x4C));
  }
  n.count = (int)n.wp.size();
  // full groups of four: the padding is never the nearest
  while (n.x.size() & 3) { n.x.push_back(1e30f); n.y.push_back(1e30f); n.z.push_back(1e30f); }
  n.net = net; n.head = AT(void*, net, 0x30); n.built = GetTickCount();
}

void* __fastcall Nearest_h(void*, const float*);
auto Hook_Nearest = HOOK(0x007AD660, &Nearest_h);
void* __fastcall Nearest_h(void* net, const float* pos) {
  // while a world is loaded, waypoints are still moved to the ground
  if (!g_optOn[OPT_NearWaypoint] || !IsMainThread() || InSession() || !AT(void*, net, 0x30)) return Hook_Nearest(net, pos);
  NearCache& n = g_near;
  if (n.net != net || n.head != AT(void*, net, 0x30) || GetTickCount() - n.built > 2000) NearBuild(net);
  const __m128 px = _mm_set1_ps(pos[0]), py = _mm_set1_ps(pos[1]), pz = _mm_set1_ps(pos[2]);
  const __m128 abs = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
  auto distance = [&](int i) {
    __m128 dx = _mm_and_ps(_mm_sub_ps(_mm_loadu_ps(&n.x[i]), px), abs);
    __m128 dy = _mm_and_ps(_mm_sub_ps(_mm_loadu_ps(&n.y[i]), py), abs);
    __m128 dz = _mm_and_ps(_mm_sub_ps(_mm_loadu_ps(&n.z[i]), pz), abs);
    return _mm_add_ps(_mm_add_ps(dx, dy), dz);
  };
  const int size = (int)n.x.size();
  __m128 best = _mm_set1_ps(3e38f);
  for (int i = 0; i < size; i += 4) best = _mm_min_ps(best, distance(i));
  float b[4];
  _mm_storeu_ps(b, best);
  const float least = (std::min)((std::min)(b[0], b[1]), (std::min)(b[2], b[3]));
  // the original adds with another precision: everything within that error is a candidate
  const __m128 limit = _mm_set1_ps(least * 1.00001f + 0.01f);
  static std::vector<NearNode> nodes;
  nodes.clear();
  for (int i = 0; i < size; i += 4) {
    int hit = _mm_movemask_ps(_mm_cmple_ps(distance(i), limit));
    for (int k = 0; hit; k++, hit >>= 1) if ((hit & 1) && i + k < n.count) nodes.push_back({ nullptr, n.wp[i + k], nullptr });
  }
  if (nodes.empty()) return Hook_Nearest(net, pos);
  for (size_t i = 0; i + 1 < nodes.size(); i++) nodes[i].next = &nodes[i + 1];
  // a way net that only consists of the pointer to its list
  void* fakeNet[0x34 / 4] = {};
  fakeNet[0x30 / 4] = nodes.data();
  void* found = Hook_Nearest(fakeNet, pos);
  S.nearFast++;
  if (g_optMode[OPT_NearWaypoint] == 3) {
    void* real = Hook_Nearest(net, pos);
    if (real != found && S.nearBad++ < 20) Diag::Log("!!! FastNearestWaypoint: another waypoint at %.1f %.1f %.1f", pos[0], pos[1], pos[2]);
    return real;
  }
  return found;
}

// anything that may change the waypoint list drops the snapshot
void* __fastcall WnIns1_h(void*, void*, float, float, float);       // returns the new zCWaypoint*
auto Hook_WnIns1 = HOOK(0x007ACFF0, &WnIns1_h);
void* __fastcall WnIns1_h(void* s, void* e, float x, float y, float z) { WpInvalidate(); void* r = Hook_WnIns1(s, e, x, y, z); WpInvalidate(); return r; }
void __fastcall WnIns2_h(void*, void*, void*);
auto Hook_WnIns2 = HOOK(0x007AD100, &WnIns2_h);
void __fastcall WnIns2_h(void* s, void* e, void* a) { WpInvalidate(); Hook_WnIns2(s, e, a); WpInvalidate(); }
void __fastcall WnIns3_h(void*, void*, void*, void*, void*);
auto Hook_WnIns3 = HOOK(0x007AD130, &WnIns3_h);
void __fastcall WnIns3_h(void* s, void* e, void* a, void* b, void* c) { WpInvalidate(); Hook_WnIns3(s, e, a, b, c); WpInvalidate(); }
void __fastcall WnDel_h(void*, void*, void*);
auto Hook_WnDel = HOOK(0x007AD2B0, &WnDel_h);
void __fastcall WnDel_h(void* s, void* e, void* a) { WpInvalidate(); Hook_WnDel(s, e, a); WpInvalidate(); }
void __fastcall WnUnarc_h(void*, void*, void*);
auto Hook_WnUnarc = HOOK(0x007B2200, &WnUnarc_h);
void __fastcall WnUnarc_h(void* s, void* e, void* a) { WpInvalidate(); Hook_WnUnarc(s, e, a); WpInvalidate(); }
void __fastcall WnUnarcOld_h(void*, void*, void*);
auto Hook_WnUnarcOld = HOOK(0x007B16F0, &WnUnarcOld_h);
void __fastcall WnUnarcOld_h(void* s, void* e, void* a) { WpInvalidate(); Hook_WnUnarcOld(s, e, a); WpInvalidate(); }
void __fastcall WnDtor_h(void*, void*);
auto Hook_WnDtor = HOOK(0x007ACDB0, &WnDtor_h);
void __fastcall WnDtor_h(void* s, void* e) { WpInvalidate(); Hook_WnDtor(s, e); }

// =====================================================================================================
// FastFileRead - read-ahead for zFILE_VDFS (every file opened for reading, archived or physical)
// zFILE_VDFS::Read(void*,long) calls vdf_fread for every call; the ASCII archiver reads text one byte at
// a time (72 MB of it in ARCHOLOS_MAINLAND.ZEN). Small reads are served from a 64 KB buffer. Semantics
// kept: return value, vdfResult (+0x2A00), vdfEOF (+0x2A04), Pos(). Any other operation first moves the
// real file position back to the logical one.
// =====================================================================================================
struct RBuf {
  bool active = false, lastFillShort = false;
  int seqSmall = 0;            // consecutive small sequential reads seen while not buffering
  long fillSize = 0;           // grows 4 KB -> 64 KB while the data keeps being consumed sequentially
  long base = 0;               // logical file position of data[0]
  long len = 0, off = 0;
  std::vector<char> data;
};
static SRWLOCK g_rbLock = SRWLOCK_INIT;
static std::unordered_map<void*, RBuf*> g_rb;
static thread_local void* t_rbFile = nullptr;
static thread_local RBuf* t_rbBuf = nullptr;
static const long kRBuf = 64 * 1024, kRSmall = 4096, kRFirst = 4096, kRStartAfter = 4;

static RBuf* RB(void* f, bool create) {
  if (t_rbFile == f) return t_rbBuf;
  AcquireSRWLockExclusive(&g_rbLock);
  RBuf* b = nullptr;
  auto it = g_rb.find(f);
  if (it != g_rb.end()) b = it->second;
  else if (create) { b = new RBuf(); g_rb[f] = b; }
  ReleaseSRWLockExclusive(&g_rbLock);
  if (b) { t_rbFile = f; t_rbBuf = b; }
  return b;
}

long __fastcall VRead_h(void*, void*, void*, long);
auto Hook_VRead = HOOK(0x0044ABF0, &VRead_h);
int __fastcall VSeek_h(void*, void*, long);
auto Hook_VSeek = HOOK(0x00449490, &VSeek_h);
long __fastcall VPos_h(void*, void*);
auto Hook_VPos = HOOK(0x00449A50, &VPos_h);

static void RDrop(RBuf* b) { b->active = false; b->len = b->off = 0; b->lastFillShort = false; b->seqSmall = 0; b->fillSize = kRFirst; }
static void RSync(void* f) {
  RBuf* b = RB(f, false);
  if (!b || !b->active) return;
  if (b->off < b->len) Hook_VSeek(f, nullptr, b->base + b->off);
  RDrop(b);
}
static void RRelease(void* f) {
  RBuf* b = RB(f, false);
  if (!b) return;
  RDrop(b);
  std::vector<char>().swap(b->data);
}

long __fastcall VRead_h(void* f, void* edx, void* dst, long n) {
  bool vdfMode = *(volatile bool*)0x008C34C4 && AT(long, f, 0x29FC) >= 0;   // s_vdfsInitialized && handle
  if (!vdfMode || n <= 0 || n > kRSmall || !g_optOn[OPT_FileRead]) {
    RSync(f);
    return Hook_VRead(f, edx, dst, n);
  }
  RBuf* b = RB(f, true);
  if (!b->active) {
    // Only start buffering after a few small sequential reads: patterns like "read a header, seek
    // elsewhere" (script symbols at startup) would otherwise read whole blocks for nothing.
    if (++b->seqSmall < kRStartAfter) return Hook_VRead(f, edx, dst, n);
    b->base = Hook_VPos(f, nullptr);
    b->len = b->off = 0; b->lastFillShort = false; b->active = true; b->fillSize = kRFirst;
    if (b->data.size() != (size_t)kRBuf + 16) b->data.resize(kRBuf + 16);
  }
  long done = 0;
  while (done < n) {
    if (b->off >= b->len) {
      if (b->lastFillShort) break;                      // real end of file reached
      if (b->len) b->fillSize = b->fillSize * 2 > kRBuf ? kRBuf : b->fillSize * 2;   // previous block fully used
      b->base += b->len; b->off = 0;
      if (b->base != Hook_VPos(f, nullptr)) {   // moved behind our back: must never happen, so make it visible
        if (!S.readPosBad++) Diag::Log("!!! FastFileRead: the file position was changed from outside the hooked functions, restoring it");
        Hook_VSeek(f, nullptr, b->base);
      }
      long r = Hook_VRead(f, edx, b->data.data(), b->fillSize);
      S.readFills++;
      if (r < 0) { RDrop(b); return done ? done : r; }
      b->len = r; b->lastFillShort = r < b->fillSize;
      if (r == 0) break;
    }
    long take = b->len - b->off;
    if (take > n - done) take = n - done;
    memcpy((char*)dst + done, b->data.data() + b->off, take);
    b->off += take; done += take;
  }
  AT(long, f, 0x2A00) = done;
  AT(bool, f, 0x2A04) = done < n;
  S.readServed++;
  return done;
}

int __fastcall VSeek_h(void* f, void* edx, long pos) {
  RBuf* b = RB(f, false);
  if (b && b->active && b->len && pos >= b->base && pos <= b->base + b->len) {
    // The archiver jumps back and forth between chunk headers and data all the time: stay inside the buffer.
    // Same visible result as a successful original Seek: vdfResult = 0, EOF cleared, return 0.
    b->off = pos - b->base;
    AT(long, f, 0x2A00) = 0; AT(bool, f, 0x2A04) = false;
    S.seekFast++;
    return 0;
  }
  if (b) RDrop(b);
  return Hook_VSeek(f, edx, pos);
}
long __fastcall VPos_h(void* f, void* edx) {
  RBuf* b = RB(f, false);
  if (b && b->active) return b->base + b->off;
  return Hook_VPos(f, edx);
}
int __fastcall VReadStr_h(void*, void*, void*);
auto Hook_VReadStr = HOOK(0x0044AA80, &VReadStr_h);
int __fastcall VReadStr_h(void* f, void* e, void* s) { RSync(f); return Hook_VReadStr(f, e, s); }
int __fastcall VReadChars_h(void*, void*, char*);
auto Hook_VReadChars = HOOK(0x0044A8D0, &VReadChars_h);
int __fastcall VReadChars_h(void* f, void* e, char* s) { RSync(f); return Hook_VReadChars(f, e, s); }
int __fastcall VReset_h(void*, void*);
auto Hook_VReset = HOOK(0x00449400, &VReset_h);
int __fastcall VReset_h(void* f, void* e) { if (RBuf* b = RB(f, false)) RDrop(b); return Hook_VReset(f, e); }
int __fastcall VOpen1_h(void*, void*, const zSTRING&, bool);
auto Hook_VOpen1 = HOOK(0x00448D30, &VOpen1_h);
int __fastcall VOpen1_h(void* f, void* e, const zSTRING& p, bool w) { RRelease(f); return Hook_VOpen1(f, e, p, w); }
int __fastcall VOpen2_h(void*, void*, bool);
auto Hook_VOpen2 = HOOK(0x00449120, &VOpen2_h);
int __fastcall VOpen2_h(void* f, void* e, bool w) { LoadCopy_JoinFor(f); RRelease(f); return Hook_VOpen2(f, e, w); }

// zCArchiverGeneric::RestoreStringEOL (0x00525300, __fastcall: ecx = archiver, edx = zSTRING&)
// In ASCII file mode (binaryMode == 0, no cbuffer) it reads the line one byte per virtual Read call.
// Same algorithm here, but bytes come straight out of the read-ahead buffer; when it is empty we fall back
// to the virtual Read (which refills it). Original rules: stop at LF (consumed) or CR (consumed, the
// following LF stays in the stream), tabs are dropped, the text is appended in 5000-byte pieces via
// strlen (so a NUL cuts the rest of its piece).
void __fastcall RestoreStringEOL_h(void*, zSTRING*);
auto Hook_RestoreStringEOL = HOOK(0x00525300, &RestoreStringEOL_h);

static void FastLine(void* file, std::string& acc) {
  typedef long(__thiscall* ReadFn)(void*, void*, long);
  ReadFn vread = (ReadFn)(*(void***)file)[0xCC / 4];
  static char piece[5001];
  int n = 0;
  auto getc = [&](char* c) -> bool {
    RBuf* b = RB(file, false);
    if (b && b->active && b->off < b->len) {
      *c = b->data[b->off++];
      AT(long, file, 0x2A00) = 1; AT(bool, file, 0x2A04) = false;
      S.readServed++;
      return true;
    }
    return vread(file, c, 1) == 1;
  };
  auto flush = [&]() { piece[n] = 0; acc.append(piece, strlen(piece)); n = 0; };
  char c;
  if (getc(&c) && c != 0x0A) {
    for (;;) {
      if (c == 0x0D) break;
      if (c != 0x09) { piece[n++] = c; if (n == 5000) flush(); }
      if (!getc(&c) || c == 0x0A) break;
    }
  }
  flush();
}

// FastLineRead=3: read the line both ways and compare text, end position and EOF flag. The original's result is used.
static void VerifiedLine(void* arc, void* file, zSTRING* str) {
  long p0 = VPos_h(file, nullptr);
  std::string acc;
  FastLine(file, acc);
  long p1 = VPos_h(file, nullptr); bool eof1 = AT(bool, file, 0x2A04);
  RBuf* b = RB(file, false);
  VSeek_h(file, nullptr, p0);
  Hook_RestoreStringEOL(arc, str);
  long p2 = VPos_h(file, nullptr); bool eof2 = AT(bool, file, 0x2A04);
  S.lineChecked++;
  if (ZLen(str) != acc.size() || memcmp(ZPtr(str), acc.data(), acc.size()) != 0 || p1 != p2 || eof1 != eof2) {
    if (S.lineBad++ < 20)
      Diag::Log("!!! FastLineRead mismatch at %ld: '%.200s' vs original '%.200s', end %ld vs %ld, eof %d vs %d", p0, acc.c_str(), ZPtr(str), p1, p2, eof1, eof2);
  }
}

void __fastcall RestoreStringEOL_h(void* arc, zSTRING* str) {
  void* file = AT(void*, arc, 0x2C);
  if (!g_optOn[OPT_FileRead] || !g_optOn[OPT_LineRead] || !IsMainThread() || AT(int, arc, 0x3C) != 0 || AT(int, arc, 0x24) != 0 || !file) {
    Hook_RestoreStringEOL(arc, str);
    return;
  }
  if (g_optMode[OPT_LineRead] == 3) { VerifiedLine(arc, file, str); return; }
  // a whole line in the buffer without anything special in it: no copy in between
  if (RBuf* b = RB(file, false); b && b->active && b->off < b->len) {
    const char* p = b->data.data() + b->off, * end = b->data.data() + b->len;
    while (p < end && *p == 0x09) p++;
    // the vector is always larger than the text in it: there is a stop byte behind the last block
    b->data[b->len] = 0;
    const char* stop = FindSpecial(p, false);
    if (stop < end && (*stop == 0x0A || *stop == 0x0D) && stop - p < 5000) {
      SetText(str, p, (unsigned)(stop - p));
      const long used = (long)(stop + 1 - b->data.data()) - b->off;
      b->off += used;
      AT(long, file, 0x2A00) = 1; AT(bool, file, 0x2A04) = false;
      S.readServed += used;
      S.lineFast++;
      return;
    }
  }
  static std::string acc;                 // main thread only: keeps its capacity between lines
  acc.clear();
  FastLine(file, acc);
  SetText(str, acc.data(), (unsigned)strlen(acc.c_str()));
  S.lineFast++;
}

// =====================================================================================================
// FastFileWrite - write buffer for zFILE_FILE::Write(void*,long) during a session (saving, and the old
// world written into "current" on a level change)
// Positions: Pos() = position at buffer start + buffered bytes. Every other operation flushes first.
// =====================================================================================================
struct WBuf { bool active = false; long base = 0; std::vector<char> data; size_t len = 0; };
static std::unordered_map<void*, WBuf> g_wb;
static const size_t kWBuf = 64 * 1024, kWSmall = 4096;

long __fastcall FWrite_h(void*, void*, const void*, long);
auto Hook_FWrite = HOOK(0x00444430, &FWrite_h);
long __fastcall FPos_h(void*, void*);
auto Hook_FPos = HOOK(0x004442A0, &FPos_h);

static long g_wbCount = 0;   // number of files with buffered data (main thread only)
static bool WFlush(void* f) {
  if (!g_wbCount || !IsMainThread()) return true;
  auto it = g_wb.find(f);
  if (it == g_wb.end() || !it->second.active) return true;
  WBuf& b = it->second;
  b.active = false; g_wbCount--;
  bool ok = true;
  if (b.len) {
    long w = Hook_FWrite(f, nullptr, b.data.data(), (long)b.len);
    ok = w == (long)b.len; S.writeFlushes++;
    if (!ok) { S.writeBad++; Diag::Log("!!! FastFileWrite: only %ld of %u bytes written (disk full?)", w, (unsigned)b.len); }
  }
  b.len = 0;
  return ok;
}
static void WFlushAll() {
  if (g_wb.empty() || !IsMainThread()) return;
  std::vector<void*> fs; for (auto& kv : g_wb) fs.push_back(kv.first);
  for (void* f : fs) WFlush(f);
  g_wb.clear();
}

long __fastcall FWrite_h(void* f, void* edx, const void* src, long n) {
  if (!InSession() || n <= 0 || (size_t)n > kWSmall || !g_optOn[OPT_FileWrite] || !IsMainThread()) {
    WFlush(f);
    return Hook_FWrite(f, edx, src, n);
  }
  WBuf& b = g_wb[f];
  if (!b.active) { b.base = Hook_FPos(f, nullptr); b.len = 0; b.active = true; g_wbCount++; if (b.data.size() != kWBuf) b.data.resize(kWBuf); }
  if (b.len + n > kWBuf && !WFlush(f)) return Hook_FWrite(f, edx, src, n);
  if (!b.active) { b.base = Hook_FPos(f, nullptr); b.len = 0; b.active = true; g_wbCount++; }
  memcpy(b.data.data() + b.len, src, n);
  b.len += n;
  S.writeBuffered++;
  return n;
}
long __fastcall FPos_h(void* f, void* edx) {
  if (!g_wbCount || !IsMainThread()) return Hook_FPos(f, edx);
  auto it = g_wb.find(f);
  if (it != g_wb.end() && it->second.active) return it->second.base + (long)it->second.len;
  return Hook_FPos(f, edx);
}

// every other zFILE_FILE / zFILE_VDFS operation flushes pending writes first
#define FLUSH_HOOK0(addr, NAME, R) \
  R __fastcall NAME##_h(void*, void*); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  R __fastcall NAME##_h(void* f, void* e) { WFlush(f); return Hook_##NAME(f, e); }
#define FLUSH_HOOK1(addr, NAME, R, T) \
  R __fastcall NAME##_h(void*, void*, T); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  R __fastcall NAME##_h(void* f, void* e, T a) { WFlush(f); return Hook_##NAME(f, e, a); }
#define FLUSH_HOOK2(addr, NAME, R, T1, T2) \
  R __fastcall NAME##_h(void*, void*, T1, T2); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  R __fastcall NAME##_h(void* f, void* e, T1 a, T2 b) { WFlush(f); return Hook_##NAME(f, e, a, b); }

FLUSH_HOOK0(0x00443FC0, FFlushBuffer, long)
FLUSH_HOOK0(0x00444010, FClose, int)
FLUSH_HOOK0(0x00444260, FReset, int)
FLUSH_HOOK0(0x00444270, FAppend, void)
FLUSH_HOOK0(0x00444290, FEof, bool)
FLUSH_HOOK0(0x004438A0, FSize, long)
FLUSH_HOOK1(0x004442B0, FSeek, int, long)
FLUSH_HOOK1(0x004442D0, FWriteCStr, int, const char*)
FLUSH_HOOK1(0x00444410, FWriteZStr, int, const void*)
FLUSH_HOOK1(0x00444650, FReadChar, int, char*)
FLUSH_HOOK1(0x00444670, FReadCStr, int, char*)
FLUSH_HOOK1(0x004446B0, FReadZStr, int, void*)
FLUSH_HOOK2(0x004448A0, FReadRaw, long, void*, long)
FLUSH_HOOK1(0x00443730, FGetStats, int, void*)
int __fastcall VClose_h(void*, void*);
auto Hook_VClose = HOOK(0x004493A0, &VClose_h);
int __fastcall VClose_h(void* f, void* e) { WFlush(f); if (IsMainThread()) g_wb.erase(f); RRelease(f); return Hook_VClose(f, e); }
long __fastcall VSize_h(void*, void*);
auto Hook_VSize = HOOK(0x00449410, &VSize_h);
long __fastcall VSize_h(void* f, void* e) { WFlush(f); return Hook_VSize(f, e); }

// =====================================================================================================
// FastStringMap - GETStringMap<unsigned long> used by zCArchiverBinSafe (every Archolos world except the
// mainland is BinSafe). The map has a fixed 97 buckets and the bucket numbers are stored in the file, so
// its layout must not change. We keep a shadow index key -> node next to it. Nodes: +0 next, +8 value,
// +0C GECString* (first dword = char*), +10 data. Lookups compare with _mbscmp (== strcmp, SBCS).
// =====================================================================================================
struct Shadow { void* buckets = nullptr; unsigned count = 0; std::unordered_map<std::string, void*> idx; };
static std::unordered_map<void*, Shadow> g_sm;

static inline const char* NodeKey(void* node) { void* gs = AT(void*, node, 0x0C); return gs ? *(const char**)gs : nullptr; }
static inline unsigned HashBucket(const char* k, unsigned size) { unsigned h = 0; for (; *k; k++) h = h * 33 + (int)(signed char)*k; return size ? h % size : 0; }

static Shadow* ShadowFor(void* map) {
  void** buckets = AT(void**, map, 4);
  unsigned size = AT(unsigned, map, 8), count = AT(unsigned, map, 0x0C);
  Shadow& sh = g_sm[map];
  if (sh.buckets == buckets && sh.count == count) return &sh;
  sh.idx.clear(); sh.buckets = buckets; sh.count = count;
  S.mapRebuild++;
  if (buckets)
    for (unsigned b = 0; b < size; b++)
      for (void* n = buckets[b]; n; n = *(void**)n) {
        const char* k = NodeKey(n);
        if (k && HashBucket(k, size) == b) sh.idx.emplace(k, n);   // first in chain wins, like the original walk
      }
  return &sh;
}
static void ShadowAdd(void* map, void* node, unsigned bucket) {
  auto it = g_sm.find(map);
  if (it == g_sm.end()) return;
  Shadow& sh = it->second;
  unsigned size = AT(unsigned, map, 8);
  const char* k = NodeKey(node);
  if (!k || sh.buckets != AT(void*, map, 4) || sh.count + 1 != AT(unsigned, map, 0x0C)) { g_sm.erase(it); return; }
  sh.count++;
  if (HashBucket(k, size) == bucket) sh.idx[k] = node;                // new node is the chain head
}

void* __fastcall SmGetElement_h(void*, void*, const char*, unsigned*, unsigned);
auto Hook_SmGetElement = HOOK(0x00521A20, &SmGetElement_h);
void* __fastcall SmGetElement_h(void* map, void* edx, const char* key, unsigned* bucket, unsigned value) {
  if (value != 0xFFFFFFFFu || !key || !g_optOn[OPT_StringMap] || !IsMainThread()) return Hook_SmGetElement(map, edx, key, bucket, value);
  unsigned size = AT(unsigned, map, 8);
  *bucket = HashBucket(key, size);
  if (!AT(void*, map, 4)) return nullptr;
  Shadow* sh = ShadowFor(map);
  S.mapFast++;
  auto it = sh->idx.find(key);
  void* node = it == sh->idx.end() ? nullptr : it->second;
  if (g_optMode[OPT_StringMap] == 3) {
    unsigned b = 0; void* real = Hook_SmGetElement(map, edx, key, &b, value);
    if (real != node || b != *bucket) { if (S.mapBad++ < 20) Diag::Log("!!! FastStringMap mismatch: '%.100s' node %p bucket %u, original %p bucket %u", key, node, *bucket, real, b); *bucket = b; return real; }
  }
  return node;
}

unsigned __fastcall SmLookup_h(void*, void*, const char*, unsigned**, unsigned);
auto Hook_SmLookup = HOOK(0x00521800, &SmLookup_h);
unsigned __fastcall SmLookup_h(void* map, void* edx, const char* key, unsigned** data, unsigned value) {
  if (value != 0xFFFFFFFFu || !key || !g_optOn[OPT_StringMap] || !IsMainThread()) return Hook_SmLookup(map, edx, key, data, value);
  if (!AT(void*, map, 4)) return 0xFFFFFFFFu;
  Shadow* sh = ShadowFor(map);
  S.mapFast++;
  auto it = sh->idx.find(key);
  if (g_optMode[OPT_StringMap] == 3) {
    unsigned* d = nullptr; unsigned real = Hook_SmLookup(map, edx, key, &d, value);
    bool same = it == sh->idx.end() ? real == 0xFFFFFFFFu : real == AT(unsigned, it->second, 8) && d == AT(unsigned*, it->second, 0x10);
    if (!same) { if (S.mapBad++ < 20) Diag::Log("!!! FastStringMap lookup mismatch: '%.100s'", key); if (d) *data = d; return real; }
  }
  if (it == sh->idx.end()) return 0xFFFFFFFFu;
  *data = AT(unsigned*, it->second, 0x10);
  return AT(unsigned, it->second, 8);
}

unsigned __fastcall SmSetAt_h(void*, void*, const char*, unsigned*);
auto Hook_SmSetAt = HOOK(0x00521400, &SmSetAt_h);
unsigned __fastcall SmSetAt_h(void* map, void* edx, const char* key, unsigned* data) {
  unsigned before = AT(unsigned, map, 0x0C);
  unsigned r = Hook_SmSetAt(map, edx, key, data);
  if (!IsMainThread()) return r;   // the shadow notices the changed count and rebuilds
  if (AT(unsigned, map, 0x0C) == before + 1 && key) {
    unsigned b = HashBucket(key, AT(unsigned, map, 8));
    void** buckets = AT(void**, map, 4);
    if (buckets) ShadowAdd(map, buckets[b], b);
  }
  return r;
}

unsigned __fastcall SmSetAtForce_h(void*, void*, const char*, unsigned*, unsigned, unsigned);
auto Hook_SmSetAtForce = HOOK(0x005215B0, &SmSetAtForce_h);
unsigned __fastcall SmSetAtForce_h(void* map, void* edx, const char* key, unsigned* data, unsigned bucket, unsigned value) {
  unsigned before = AT(unsigned, map, 0x0C);
  unsigned r = Hook_SmSetAtForce(map, edx, key, data, bucket, value);
  if (!IsMainThread()) return r;
  void** buckets = AT(void**, map, 4);
  if (AT(unsigned, map, 0x0C) == before + 1 && buckets && bucket < AT(unsigned, map, 8))
    ShadowAdd(map, buckets[bucket], bucket);
  return r;
}

void __fastcall SmRemoveAll_h(void*, void*, bool);
auto Hook_SmRemoveAll = HOOK(0x00521700, &SmRemoveAll_h);
void __fastcall SmRemoveAll_h(void* map, void* edx, bool b) { bool m = IsMainThread(); if (m) g_sm.erase(map); Hook_SmRemoveAll(map, edx, b); if (m) g_sm.erase(map); }

// zCArchiverBinSafe::Close frees its string map: drop the shadow so a new map at the same address
// can never be confused with it.
void __fastcall BsClose_h(void*, void*);
auto Hook_BsClose = HOOK(0x0051C440, &BsClose_h);
void __fastcall BsClose_h(void* arc, void* edx) {
  void* map = AT(void*, arc, 0x98);
  Hook_BsClose(arc, edx);
  if (map && IsMainThread()) g_sm.erase(map);
}

// =====================================================================================================
// FastInfoSort - oCInfoManager's dialog list (8,583 C_INFOs in Archolos)
// The list is { +04 compare function, +08 data, +0C first node }, nodes are { +04 oCInfo*, +08 next }.
// Both the constructor (0x007023F0, every ClearGameState) and Unarchive (0x00703240) have InsertSort
// inlined: the new node goes behind every element e with compare(new, e) >= 0, i.e. a stable ascending
// sort by oCInfo::nr (+0x20) that walks the list from its head each time. A save stores the list already
// sorted, so Unarchive always walks all of it: ~37 million indirect calls.
// Here compare() answers "smaller" while the list is being built, so every insert ends at the head. The
// list then holds the infos in reverse creation order; reversing it and stable-sorting it by nr gives
// exactly the order the original builds (nr ascending, ties in creation order).
// =====================================================================================================
static const DWORD kCompareInfos = 0x007026F0;
static DWORD* const kCtorCompareImm = (DWORD*)0x00702435;   // "mov [ebp+4], offset CompareInfos" in the constructor

static int __cdecl CompareAlwaysLess(void*, void*) { return -1; }

static bool PokeCode(DWORD* at, DWORD value) {
  DWORD old;
  if (!VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
  *at = value;
  VirtualProtect(at, 4, old, &old);
  FlushInstructionCache(GetCurrentProcess(), at, 4);
  return true;
}

static void InfoResort(void* man) {
  static std::vector<char*> nodes;
  nodes.clear();
  for (char* n = AT(char*, man, 0x0C); n; n = AT(char*, n, 8)) nodes.push_back(n);
  std::reverse(nodes.begin(), nodes.end());
  std::stable_sort(nodes.begin(), nodes.end(), [](char* a, char* b) { return AT(int, AT(char*, a, 4), 0x20) < AT(int, AT(char*, b, 4), 0x20); });
  char** link = &AT(char*, man, 0x0C);
  for (char* n : nodes) { *link = n; link = &AT(char*, n, 8); }
  *link = nullptr;
}

// Order fingerprint over (nr, script instance): the self-test compares it between option off and on.
static void InfoFingerprint(void* man) {
  unsigned h = 2166136261u; long cnt = 0;
  for (char* n = AT(char*, man, 0x0C); n; n = AT(char*, n, 8)) {
    char* info = AT(char*, n, 4);
    if (!info) continue;
    h = (h ^ AT(unsigned, info, 0x20)) * 16777619u; h = (h ^ AT(unsigned, info, 0x50)) * 16777619u;
    cnt++;
  }
  S.infoCount = cnt; S.infoHash = h;
}

void* __fastcall InfoCtor_h(void*, void*, void*);
auto Hook_InfoCtor = HOOK(0x007023F0, &InfoCtor_h);
void* __fastcall InfoCtor_h(void* man, void* edx, void* parser) {
  if (!g_optOn[OPT_InfoSort] || !IsMainThread() || *kCtorCompareImm != kCompareInfos || !PokeCode(kCtorCompareImm, (DWORD)&CompareAlwaysLess)) {
    void* r = Hook_InfoCtor(man, edx, parser);
    InfoFingerprint(man);
    return r;
  }
  void* r = Hook_InfoCtor(man, edx, parser);
  PokeCode(kCtorCompareImm, kCompareInfos);
  AT(DWORD, man, 4) = kCompareInfos;
  InfoResort(man);
  S.infoFast++;
  InfoFingerprint(man);
  return r;
}

void __fastcall InfoUnarchive_h(void*, void*, void*);
auto Hook_InfoUnarchive = HOOK(0x00703240, &InfoUnarchive_h);
void __fastcall InfoUnarchive_h(void* man, void* edx, void* arc) {
  // only a savegame archive replaces the list; for any other archive the original returns without touching it
  typedef int(__thiscall* InSaveGameFn)(void*);
  bool rebuilds = ((InSaveGameFn)(*(void***)arc)[0x100 / 4])(arc) != 0;
  DWORD cmp = AT(DWORD, man, 4);
  if (!rebuilds || !g_optOn[OPT_InfoSort] || !IsMainThread() || cmp != kCompareInfos) {
    Hook_InfoUnarchive(man, edx, arc);
    InfoFingerprint(man);
    return;
  }
  AT(DWORD, man, 4) = (DWORD)&CompareAlwaysLess;
  Hook_InfoUnarchive(man, edx, arc);
  AT(DWORD, man, 4) = cmp;
  InfoResort(man);
  S.infoFast++;
  InfoFingerprint(man);
}

// =====================================================================================================
// FastRayCacheList - zCRayCache::~zCRayCache (0x005D3170)
// All ray caches (6 per character) are in one singly linked list { +0 first element, +4 next }, anchor 0x00982E78.
// New ones are pushed at the head; the destructor is the only place that unlinks and it always walks the whole list.
// Here the address of the pointer to each cache is remembered, so it is unlinked directly. The original destructor
// still does everything else, it just sees a list that is already finished.
// =====================================================================================================
static void** const kRayAnchor = (void**)0x00982E78;
static std::unordered_map<void*, void**> g_rcSlot;      // ray cache -> the pointer that points to it
static volatile bool g_rcStale = true;                  // a cache was destroyed without us

static void RcIndex() {                                 // new caches are in front: stop at the first one that is still right
  for (void** p = kRayAnchor; *p; p = &AT(void*, *p, 4)) {
    void**& slot = g_rcSlot[*p];
    if (slot == p) break;
    slot = p;
  }
}

void __fastcall RayCacheDtor_h(void*, void*);
auto Hook_RayCacheDtor = HOOK(0x005D3170, &RayCacheDtor_h);
void __fastcall RayCacheDtor_h(void* self, void* edx) {
  if (!g_optOn[OPT_RayCache] || !InSession() || !IsMainThread()) { g_rcStale = true; Hook_RayCacheDtor(self, edx); return; }
  if (g_rcStale) { g_rcSlot.clear(); g_rcStale = false; }
  auto it = g_rcSlot.find(self);
  if (it == g_rcSlot.end() || *it->second != self) { RcIndex(); it = g_rcSlot.find(self); }
  if (it == g_rcSlot.end() || *it->second != self) { g_rcStale = true; Hook_RayCacheDtor(self, edx); return; }
  void** slot = it->second; void* next = AT(void*, self, 4);
  *slot = next;
  g_rcSlot.erase(it);
  if (next) g_rcSlot[next] = slot;
  static void* placeholder[2] = {};
  void* head = *kRayAnchor;
  if (head) { *kRayAnchor = placeholder; Hook_RayCacheDtor(self, edx); *kRayAnchor = head; }
  else {                                                // it was the last one: the original also frees shared data then
    AT(void*, self, 4) = nullptr; *kRayAnchor = self;
    Hook_RayCacheDtor(self, edx);
  }
  S.rayFast++;
}

// =====================================================================================================
// FastGroundTraces - zCBspTree::TraceRay (0x00532550) for traces that ignore objects
// Every object that is added to the world looks for the ground below it (zCVob::CalcGroundPoly, CheckAutoUnlink).
// Loading a save in the same world repeats the same traces against the same static polygons, so the results are kept
// until the static world is disposed. The key is the exact bits of start and end point plus the flags.
// Not remembered: traces that also look for objects (no VOB_IGNORE), that depend on textures (POLY_IGNORE_TRANSP), or
// that use a ray cache.
// =====================================================================================================
struct TraceKey {
  void* tree; int flags; unsigned p[6];
  bool operator==(const TraceKey& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};
struct TraceHash { size_t operator()(const TraceKey& k) const { unsigned h = 2166136261u; for (unsigned i = 0; i < sizeof(k) / 4; i++) { h = (h ^ ((const unsigned*)&k)[i]) * 0x9E3779B1u; h ^= h >> 15; } return h; } };
struct TraceResult { int hit; void* poly; unsigned at[3]; };
static std::unordered_map<TraceKey, TraceResult, TraceHash> g_traces;
static const size_t kMaxTraces = 200000;                // about 12 MB
static const int kTrVobIgnore = 1 << 1, kTrIgnoreTransp = 1 << 8;

static volatile bool g_tracesStale = false;

void __fastcall DisposeTree_h(void*, void*);
auto Hook_DisposeTree = HOOK(0x0052BCD0, &DisposeTree_h);
void __fastcall DisposeTree_h(void* tree, void* edx) {
  if (TreeHasPolygons(tree)) g_tracesStale = true;      // the remembered polygons are about to be freed
  Hook_DisposeTree(tree, edx);
}

int __fastcall TreeTrace_h(void*, void*, const float*, const float*, int, float*, void**, void*);
auto Hook_TreeTrace = HOOK(0x00532550, &TreeTrace_h);
int __fastcall TreeTrace_h(void* tree, void* edx, const float* from, const float* to, int flags, float* at, void** poly, void* vobs) {
  if (!InSession() || !g_optOn[OPT_GroundTrace] || !(flags & kTrVobIgnore) || (flags & kTrIgnoreTransp) || *(void**)0x008D7EBC || !IsMainThread() || !TreeHasPolygons(tree))
    return Hook_TreeTrace(tree, edx, from, to, flags, at, poly, vobs);
  if (g_tracesStale) { g_tracesStale = false; g_traces.clear(); }
  TraceKey k; k.tree = tree; k.flags = flags; memcpy(k.p, from, 12); memcpy(k.p + 3, to, 12);
  auto it = g_traces.find(k);
  if (it != g_traces.end() && g_optMode[OPT_GroundTrace] != 3) {
    const TraceResult& r = it->second;
    if (vobs) AT(int, vobs, 8) = 0;
    memcpy(at, r.at, 12); *poly = r.poly;
    S.traceHit++;
    return r.hit;
  }
  int hit = Hook_TreeTrace(tree, edx, from, to, flags, at, poly, vobs);
  TraceResult r; r.hit = hit; r.poly = *poly; memcpy(r.at, at, 12);
  if (it != g_traces.end()) {                           // verify: the real result is used and compared
    S.traceHit++;
    const TraceResult& o = it->second;
    if (o.hit != r.hit || o.poly != r.poly || memcmp(o.at, r.at, 12) != 0) {
      if (S.traceBad++ < 20) Diag::Log("!!! FastGroundTraces mismatch: flags %X from %.3f %.3f %.3f: hit %d poly %p, remembered hit %d poly %p", flags, from[0], from[1], from[2], r.hit, r.poly, o.hit, o.poly);
      it->second = r;
    }
    return hit;
  }
  S.traceMiss++;
  if (g_traces.size() >= kMaxTraces) g_traces.clear();
  g_traces.emplace(k, r);
  return hit;
}

// =====================================================================================================
// FastInventoryLoad - oCWorld::RemoveFromLists (0x00780990, __fastcall: ecx = world, edx = vob)
// While an inventory is loaded, oCNpcInventory::Insert "removes" each new item from the world. That walks the lists of
// all objects and all items, but the item was created a moment ago and is in neither. How we know: at this point it has
// the reference it was created with, one from the archiver's object table (ReadObject) and usually one from the
// inventory. An item is always in both world lists or in none and each holds a reference too, so an item with up to
// 3 references is in no list.
// =====================================================================================================
static int g_invDepth = 0;
static void* const kItemClass = (void*)0x00AB1168;      // oCItem::classDef

void __fastcall InvUnarchive_h(void*, void*, void*);
auto Hook_InvUnarchive = HOOK(0x0070D550, &InvUnarchive_h);
void __fastcall InvUnarchive_h(void* inv, void* edx, void* arc) {
  bool m = IsMainThread();
  if (m) g_invDepth++;
  Hook_InvUnarchive(inv, edx, arc);
  if (m) g_invDepth--;
}

static bool InWorldLists(void* world, void* vob) {
  for (unsigned off : { 0x6280u, 0x6288u })             // voblist, voblist_items
    for (char* n = AT(char*, AT(char*, world, off), 8); n; n = AT(char*, n, 8)) if (AT(void*, n, 4) == vob) return true;
  return false;
}

void __fastcall RemoveFromLists_h(void*, void*);
auto Hook_RemoveFromLists = HOOK(0x00780990, &RemoveFromLists_h);

// =====================================================================================================
// FastListRemove - also oCWorld::RemoveFromLists, for items that are in no list
// When scripts fill the inventories of new NPCs, every item is "removed from the world" although it never was in it. Each time
// the lists of all 28,000 objects and items are searched to the end: 0.9 s of a level change. During a session the objects in
// the lists are noted once, and every insertion is added. What is not in the notes is in no list, and then the original has
// no effect. An object that is noted by mistake only costs a search.
// Only InsertInLists, RemoveFromLists, DisposeVobs and the destructor of the world change these lists.
// =====================================================================================================
static std::unordered_set<void*> g_inLists;
static void* g_inListsWorld = nullptr;
void ListNotes_Clear() { g_inListsWorld = nullptr; }
void ListNotes_Add(void* world, void* vob) { if (g_inListsWorld == world) g_inLists.insert(vob); }

static bool InNoList(void* world, void* vob) {
  if (g_inListsWorld != world) {
    g_inLists.clear();
    for (unsigned off : { 0x6280u, 0x6288u })
      for (char* n = AT(char*, AT(char*, world, off), 8); n; n = AT(char*, n, 8)) g_inLists.insert(AT(void*, n, 4));
    g_inListsWorld = world;
  }
  return g_inLists.find(vob) == g_inLists.end();
}

void __fastcall RemoveFromLists_h(void* world, void* vob) {
  if (g_invDepth && vob && g_optOn[OPT_InvLoad] && IsMainThread()) {
    typedef void*(__thiscall* ClassFn)(void*);
    int refs = AT(int, vob, 4);
    if (refs >= 2 && refs <= 3 && !AT(void*, vob, 0xB8) && ((ClassFn)(*(void***)vob)[0])(vob) == kItemClass) {
      if (g_optMode[OPT_InvLoad] != 3 || !InWorldLists(world, vob)) { S.invFast++; return; }
      if (S.invBad++ < 20) Diag::Log("!!! FastInventoryLoad: item %p with %d references is in a world list", vob, refs);
    }
    else S.invSlow++;
  }
  if (vob && g_optOn[OPT_ListRemove] && InSession() && IsMainThread() && AT(int, vob, 4) > 0) {
    typedef void*(__thiscall* ClassFn)(void*);
    if (((ClassFn)(*(void***)vob)[0])(vob) == kItemClass && InNoList(world, vob)) {
      S.listFast++;
      if (g_optMode[OPT_ListRemove] != 3 || !InWorldLists(world, vob)) return;
      if (S.listBad++ < 20) Diag::Log("!!! FastListRemove: item %p is in a world list, but was not noted", vob);
    }
  }
  Hook_RemoveFromLists(world, vob);
  if (g_inListsWorld == world && IsMainThread()) g_inLists.erase(vob);
}

// =====================================================================================================
void Opt_SessionBegin() { S = Stats{}; ListNotes_Clear(); WorldOpts_SessionBegin(); LoopOpts_SessionBegin(); NpcOpts_SessionBegin(); SaveOpts_SessionBegin(); LoadCopy_SessionBegin(); Heap_SessionBegin(); }

void Opt_SessionEnd() {
  WFlushAll();
  g_sm.clear();
  SaveOpts_SessionEnd();
  LoadCopy_SessionEnd();
  Heap_SessionEnd();
}

void Opt_WriteStats(FILE* f) {
  fprintf(f, "  -- read: served=%ld fills=%ld seeks in buffer=%ld badpos=%ld  lines: fast=%ld checked=%ld BAD=%ld  waypoint lookups=%ld  string map: fast=%ld rebuilds=%ld BAD=%ld\n"
             "     write: buffered=%ld flushes=%ld failed=%ld  dialogs: count=%ld order=%08X fast rebuilds=%ld  engine errors=%ld\n"
             "     ray caches=%ld  ground traces: remembered=%ld new=%ld BAD=%ld  inventory items: fast=%ld slow=%ld BAD=%ld\n",
          S.readServed, S.readFills, S.seekFast, S.readPosBad, S.lineFast, S.lineChecked, S.lineBad, S.fastWp, S.mapFast, S.mapRebuild, S.mapBad,
          S.writeBuffered, S.writeFlushes, S.writeBad, S.infoCount, S.infoHash, S.infoFast, S.faults,
          S.rayFast, S.traceHit, S.traceMiss, S.traceBad, S.invFast, S.invSlow, S.invBad);
  WorldOpts_WriteStats(f);
  LoopOpts_WriteStats(f);
  NpcOpts_WriteStats(f);
  SaveOpts_WriteStats(f);
  LoadCopy_WriteStats(f);
  TextOpts_WriteStats(f);
  fprintf(f, "     list removals: fast=%ld BAD=%ld\n", S.listFast, S.listBad);
}

} // namespace Gothic_II_Addon
