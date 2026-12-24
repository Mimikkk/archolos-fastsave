// zFastSaveLoad - replaced engine functions, part 2: repeated and quadratic work while a world is loaded or disposed.
//
//  FastLightCache    zCCache<zCDynVobLightCacheElement>::ClearCache   scans an empty table for every removed object
//  FastProtect       KERNEL32!VirtualProtect           a script unprotects the same writable page 33,000 times per load
//  FastLightPolys    zCVobLight::EndMovement / ThisVobAddedToWorld   polygons in reach of a light, computed 3x per load
//  FastWaypointLoad  zCWayNet::Unarchive               walks the whole waypoint list to append one waypoint
//  FastRayTree       zCMeshOctreeNode::Build           computes every polygon centre again for all 8 children per level
//  FastFileExists    VDFS32G!vdf_fexists             8,000 textures that do not exist, 0.1 ms each
//
// Same rules as in Optimizations.cpp: identical results, one switch each, mode 3 compares with the original.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <cstring>
#include <cstdint>
#include "Common.h"
#include "Diag.h"
#include "WorldCache.h"

HOOKSPACE(zFastSaveLoad_World, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))
#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

// the engine's own allocator: whatever we allocate here is freed by the engine and the other way round
static void* const kNew = (void*)0x00565F50, * const kDelete = (void*)0x00565F60, * const kNewArr = (void*)0x00565F70, * const kDeleteArr = (void*)0x00565F80;
static void* ENew(unsigned n) { return ((void*(__cdecl*)(unsigned))kNew)(n); }
static void EDelete(void* p) { ((void(__cdecl*)(void*))kDelete)(p); }
static void* ENewArr(unsigned n) { return ((void*(__cdecl*)(unsigned))kNewArr)(n); }
static void EDeleteArr(void* p) { ((void(__cdecl*)(void*))kDeleteArr)(p); }

static bool Active(OptId o) { return g_optOn[o] && InSession() && IsMainThread(); }

// =====================================================================================================
// FastLightCache - zCCache<zCVob const*, zCDynVobLightCacheElement>::ClearCache (0x005D6430)
// zCWorld::DisposeVobs clears this cache at its start, and it is called once per object: 88,000 times per load, each time
// looking at all 521 slots through two virtual calls. The table counts its used slots (+24); 0 = nothing to clear.
// =====================================================================================================
void __fastcall ClearLightCache_h(void*, void*);
auto Hook_ClearLightCache = HOOK(0x005D6430, &ClearLightCache_h);
void __fastcall ClearLightCache_h(void* cache, void* edx) {
  if (Active(OPT_LightCache) && AT(int, cache, 0x24) == 0) {
    S.cacheSkipped++;
    if (g_optMode[OPT_LightCache] != 3) return;
    void* table = (char*)cache + 0x10;                  // verify: no slot may be in use
    typedef int*(__thiscall* SlotFn)(void*, unsigned);
    SlotFn slot = (SlotFn)(*(void***)table)[0x18 / 4];
    for (unsigned i = 0, n = AT(unsigned, table, 8); i < n; i++)
      if (*slot(table, i) < 0) { if (S.cacheBad++ < 20) Diag::Log("!!! FastLightCache: the table says it is empty but slot %u is in use", i); break; }
  }
  Hook_ClearLightCache(cache, edx);
}

// =====================================================================================================
// FastProtect - KERNEL32!VirtualProtect
// ASMINT_CALLMYEXTERNAL in the game's scripts (Ikarus) makes the same 10 bytes of the parser's data writable and
// executable before every call it makes. After the first time this changes nothing, but it is a kernel call each time.
// Only answered here: the page asked for last, inside the writable data of Gothic2.exe, with the same protection.
// =====================================================================================================
static const unsigned kDataBegin = 0x0088C000, kDataEnd = 0x00ABD000;
static volatile unsigned g_vpPage = 0;                  // page known to be PAGE_EXECUTE_READWRITE

typedef BOOL(WINAPI* ProtectFn)(void*, SIZE_T, DWORD, DWORD*);
static BOOL RealProtect(void* p, SIZE_T n, DWORD prot, DWORD* old) {   // not the hook's trampoline: Detours calls us before it exists
  static ProtectFn f = (ProtectFn)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "VirtualProtect");
  return f(p, n, prot, old);
}
BOOL WINAPI Protect_h(void*, SIZE_T, DWORD, DWORD*);
static void* ProtectAddress() { return (void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "VirtualProtect"); }
static auto Hook_Protect = Union::CreateHook(ProtectAddress(), &Protect_h, Union::HookType::Hook_Detours);
BOOL WINAPI Protect_h(void* p, SIZE_T n, DWORD prot, DWORD* old) {
  unsigned a = (unsigned)p, page = a & ~0xFFFu;
  bool onePage = n > 0 && n <= 0x1000 && ((a + (unsigned)n - 1) & ~0xFFFu) == page && page >= kDataBegin && page < kDataEnd;
  if (onePage && prot == PAGE_EXECUTE_READWRITE && page == g_vpPage && old && g_optOn[OPT_Protect] && IsMainThread()) {
    S.protectSkipped++;
    if (g_optMode[OPT_Protect] != 3) { *old = PAGE_EXECUTE_READWRITE; return TRUE; }
    BOOL r = RealProtect(p, n, prot, old);
    if (!r || *old != PAGE_EXECUTE_READWRITE) { if (S.protectBad++ < 20) Diag::Log("!!! FastProtect: page %08X had protection %X", page, old ? *old : 0); }
    return r;
  }
  BOOL r = RealProtect(p, n, prot, old);
  DWORD err = GetLastError();
  if (onePage && prot == PAGE_EXECUTE_READWRITE) g_vpPage = r ? page : 0;
  else if (a < kDataEnd && a + n > kDataBegin) g_vpPage = 0;           // anything else in there: forget
  SetLastError(err);
  return r;
}

// =====================================================================================================
// FastLightPolys - zCVobLight::EndMovement (0x006092B0) and zCVobLight::ThisVobAddedToWorld (0x00609530)
// Both build the same thing first: the set of static polygons in reach of a light that is not static, by testing every
// vertex of every polygon in the BSP leaves the light touches. Loading runs this up to 3 times for each of 9,000 lights,
// and the result is the same in every load of that world. The set is remembered under position, range and leaves.
//   light: +30 leaf array, +38 count, +48 +58 +68 position, +144 range, +164 bit 0 static, +168 set { array, alloc, count }
//   set: 97 chains of { polygon, value, chain number, next }, new elements in front
// =====================================================================================================
static const int kChains = 0x61;
struct LightHash { size_t operator()(const LightKey& k) const { unsigned h = 2166136261u; for (unsigned i = 0; i < sizeof(k) / 4; i++) { h = (h ^ ((const unsigned*)&k)[i]) * 0x9E3779B1u; h ^= h >> 15; } return h; } };
static std::unordered_map<LightKey, std::vector<void*>, LightHash> g_lights;   // polygons, last of each chain first
static std::unordered_map<LightKey, std::vector<void*>, LightHash> g_lightOrder;   // see NoteOrder
static const int kTreeOfWorld = 0x1AC;
static volatile bool g_lightsStale = false;

void __fastcall DisposeTreeL_h(void*, void*);
auto Hook_DisposeTreeL = HOOK(0x0052BCD0, &DisposeTreeL_h);
void __fastcall DisposeTreeL_h(void* tree, void* edx) { if (TreeHasPolygons(tree)) g_lightsStale = true; Hook_DisposeTreeL(tree, edx); }

static LightKey KeyOf(void* light) {
  LightKey k; memset(&k, 0, sizeof(k));
  k.pos[0] = AT(unsigned, light, 0x48); k.pos[1] = AT(unsigned, light, 0x58); k.pos[2] = AT(unsigned, light, 0x68);
  k.range = AT(unsigned, light, 0x144); k.leafCount = AT(unsigned, light, 0x38);
  uint64_t h = 14695981039346656037ull; char** leaf = AT(char**, light, 0x30);
  // distances between the leaves: the same in every run of the game
  for (unsigned i = 0; i < k.leafCount; i++) { h = (h ^ (unsigned)(leaf[i] - leaf[0])) * 1099511628211ull; h ^= h >> 29; }
  k.leaves = h;
  return k;
}

static bool ReadSet(void* light, std::vector<void*>& out) {
  out.clear();
  void** chain = AT(void**, light, 0x168);
  if (AT(int, light, 0x170) != kChains || !chain) return false;
  for (int i = 0; i < kChains; i++) {
    size_t first = out.size();
    for (void* n = chain[i]; n; n = AT(void*, n, 12)) { if (AT(int, n, 8) != i || AT(void*, n, 4)) return false; out.push_back(AT(void*, n, 0)); }
    std::reverse(out.begin() + first, out.end());
  }
  return true;
}

static void FillSet(void* light, const std::vector<void*>& polys) {
  void**& chain = AT(void**, light, 0x168); int& alloc = AT(int, light, 0x16C); int& count = AT(int, light, 0x170);
  for (int i = 0; i < count; i++)
    for (void* n = chain[i]; n; ) { void* next = AT(void*, n, 12); EDelete(n); n = next; }
  if (alloc < kChains || !chain) {
    void* old = chain;
    chain = (void**)ENewArr(kChains * 4); alloc = kChains;
    if (old) EDeleteArr(old);
  }
  count = kChains;
  memset(chain, 0, kChains * 4);
  for (void* p : polys) {
    unsigned i = ((unsigned)p >> 4) % kChains;
    char* n = (char*)ENew(16);
    AT(void*, n, 0) = p; AT(int, n, 4) = 0; AT(int, n, 8) = (int)i; AT(void*, n, 12) = chain[i];
    chain[i] = n;
  }
}

// Returns true if the set is filled from memory. Otherwise the original has to run and *store says whether to remember its result.
static bool LightFromMemory(void* light, LightKey& key, bool& store) {
  store = false;
  if (g_lightsStale) { g_lightsStale = false; g_lights.clear(); g_lightOrder.clear(); }
  // the first light may come before the first ground trace: read the file now. +B8 world, +1AC of the world: tree
  if (void* world = AT(void*, light, 0xB8)) { void* tree = (char*)world + kTreeOfWorld; if (TreeHasPolygons(tree)) WorldCache_Use(tree); }
  key = KeyOf(light);
  auto it = g_lights.find(key);
  if (it != g_lights.end() && g_optMode[OPT_LightPolys] != 3) { FillSet(light, it->second); S.lightKnown++; return true; }
  store = true;
  return false;
}
// The same polygons in the order in which the original adds them: leaf by leaf. Needed for the file, because the chains of a set
// depend on addresses. leaf: +1C polygons, +20 count
static void NoteOrder(void* light, const LightKey& key, const std::vector<void*>& polys) {
  std::unordered_set<void*> left(polys.begin(), polys.end());
  std::vector<void*>& order = g_lightOrder[key];
  order.clear();
  for (unsigned i = 0; i < key.leafCount && !left.empty(); i++) {
    void* leaf = AT(void**, light, 0x30)[i];
    void** p = AT(void**, leaf, 0x1C);
    for (int k = 0, n = AT(int, leaf, 0x20); k < n; k++) if (left.erase(p[k])) order.push_back(p[k]);
  }
}
void Light_FromFile(const LightKey& key, const std::vector<void*>& polys) {
  if (g_lightsStale) { g_lightsStale = false; g_lights.clear(); g_lightOrder.clear(); }
  g_lightOrder[key] = polys;
  std::vector<void*> chains = polys;
  std::stable_sort(chains.begin(), chains.end(), [](void* a, void* b) { return ((unsigned)a >> 4) % kChains < ((unsigned)b >> 4) % kChains; });
  g_lights[key] = std::move(chains);
}
void Light_ForFile(std::function<void(const LightKey&, const std::vector<void*>&)> each) { for (auto& kv : g_lightOrder) each(kv.first, kv.second); }

static void LightStore(void* light, const LightKey& key) {
  static std::vector<void*> now;
  if (!ReadSet(light, now)) return;
  auto it = g_lights.find(key);
  if (it == g_lights.end()) {
    if (g_lights.size() >= 60000) g_lights.clear();
    g_lights.emplace(key, now); S.lightNew++;
    if (WorldCache_WantsLights()) { NoteOrder(light, key, now); WorldCache_NewLight(); }
    return;
  }
  S.lightKnown++;                                       // verify: the original has just built the set again
  if (it->second != now) {
    if (S.lightBad++ < 20) Diag::Log("!!! FastLightPolys: %u polygons remembered, the original found %u", (unsigned)it->second.size(), (unsigned)now.size());
    it->second = now;
  }
}

void __fastcall LightMoved_h(void*, void*, int);
auto Hook_LightMoved = HOOK(0x006092B0, &LightMoved_h);
void __fastcall LightMoved_h(void* light, void* edx, int hint) {
  if (!Active(OPT_LightPolys) || (AT(unsigned char, light, 0x164) & 1) || !hint) { Hook_LightMoved(light, edx, hint); return; }
  void* col = ((void*(__thiscall*)(void*))0x0061E650)(light);           // zCVob::GetCollisionObject, creates it like the original
  if (!(AT(unsigned char, col, 0x88) & 3)) { Hook_LightMoved(light, edx, hint); return; }
  LightKey key; bool store;
  if (LightFromMemory(light, key, store)) { ((void(__thiscall*)(void*, int))0x0061E0D0)(light, hint); return; }   // zCVob::EndMovement
  Hook_LightMoved(light, edx, hint);
  if (store) LightStore(light, key);
}
void __fastcall LightAdded_h(void*, void*, void*);
auto Hook_LightAdded = HOOK(0x00609530, &LightAdded_h);
void __fastcall LightAdded_h(void* light, void* edx, void* world) {
  if (!Active(OPT_LightPolys) || (AT(unsigned char, light, 0x164) & 1)) { Hook_LightAdded(light, edx, world); return; }
  LightKey key; bool store;
  if (LightFromMemory(light, key, store)) { ((void(__thiscall*)(void*, void*))0x00601C80)(light, world); return; }   // zCVob::ThisVobAddedToWorld
  Hook_LightAdded(light, edx, world);
  if (store) LightStore(light, key);
}

// =====================================================================================================
// FastWaypointLoad - zCWayNet::Unarchive (0x007B2200)
// Each waypoint is inserted by walking the list until compare(new, element) < 0. KmLib.dll replaces the comparison with
// one that always answers 1, so the waypoint goes to the end - after walking the whole list. While the list is loaded,
// compare() answers -1 here, so it goes to the front instead, and afterwards all waypoints that asked compare() are moved
// to the end in the order they came. Half of them never ask: another plugin replaces zCListSort::InsertSort, which is used
// for the right end of each way, with one that always inserts in front. Those keep their place.
// Only done if the comparison really is "return 1" and the list starts empty.
//   way net: +28 compare function, +30 first node { +4 waypoint, +8 next }
// =====================================================================================================
static std::unordered_set<void*> g_wayCompared;
static int __cdecl WpAlwaysLess(void* added, void*) { g_wayCompared.insert(added); return -1; }

static bool AlwaysOne(DWORD fn) {
  const unsigned char* p = (const unsigned char*)fn;
  for (int i = 0; i < 4 && *p == 0xE9; i++) p += 5 + *(const int*)(p + 1);
  static const unsigned char mov[] = { 0xB8, 1, 0, 0, 0, 0xC3 };
  return memcmp(p, mov, sizeof(mov)) == 0;
}

static void WaypointFingerprint(void* net) {            // order of the waypoints by name, logged for off / on comparisons
  unsigned h = 2166136261u; long count = 0;
  for (char* n = AT(char*, net, 0x30); n; n = AT(char*, n, 8), count++) {
    char* wp = AT(char*, n, 4); if (!wp) continue;
    const char* s = AT(const char*, wp, 0x64); unsigned len = AT(unsigned, wp, 0x68);
    for (unsigned i = 0; s && i < len; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    h = (h ^ 0xFFu) * 16777619u;
  }
  S.wayCount = count; S.wayHash = h;
}

void __fastcall WayLoad_h(void*, void*, void*);
auto Hook_WayLoad = HOOK(0x007B2200, &WayLoad_h);
void __fastcall WayLoad_h(void* net, void* edx, void* arc) {
  DWORD& cmp = AT(DWORD, net, 0x28);
  DWORD before = cmp;
  if (!Active(OPT_WayLoad) || AT(void*, net, 0x30) || !AlwaysOne(before)) {
    Hook_WayLoad(net, edx, arc);
    if (InSession() && IsMainThread()) WaypointFingerprint(net);
    return;
  }
  g_wayCompared.clear();
  cmp = (DWORD)&WpAlwaysLess;
  Hook_WayLoad(net, edx, arc);
  cmp = before;
  char* back = nullptr;                                 // the compared ones, newest first in the list: turned around here
  char** link = &AT(char*, net, 0x30);
  for (char* n = *link; n; ) {
    char* next = AT(char*, n, 8);
    if (g_wayCompared.count(AT(void*, n, 4))) { AT(char*, n, 8) = back; back = n; }
    else { *link = n; link = &AT(char*, n, 8); }
    n = next;
  }
  *link = back;
  g_wayCompared.clear();
  S.wayFast++;
  WaypointFingerprint(net);
}

// =====================================================================================================
// FastRayTree - zCMeshOctreeNode::Build (0x0053B550), built for a BSP leaf the first time a ray enters it
// A node takes the polygons whose centre is in its box; with too many it splits its cube into 8 and hands all of them to
// each child. The original computes every centre again in each of the 8 children on every level. Here the centres are
// computed once (by the engine's own GetCenter) and each level sorts its polygons into the children in one pass.
//   node: +00 children[8], +20 box min, +2C box max, +38 bit 0 root, 1 has children, 2 leaf, +3C polygons { array, alloc, count }
//   polygon: +00 vertex array, +30 number of vertices; vertex: +00 position
// The original computes in x87 registers and stores floats after each operation (or compares only), which gives the same
// bits as float arithmetic.
// =====================================================================================================
struct TreeBuild {
  void** polys; int limit;
  std::vector<float> c;                                 // x, y, z of every centre
  std::vector<int> idx; std::vector<unsigned char> mask;
};
static const float kPad = 0.01f;

static void TreeLeaf(char* node, TreeBuild& b, const int* in, int n) {
  float* box = (float*)(node + 0x20);
  node[0x38] |= 4;
  void** arr = (void**)ENewArr(n * 4);
  for (int i = 0; i < n; i++) arr[i] = b.polys[in[i]];
  AT(void**, node, 0x3C) = arr; AT(int, node, 0x40) = n; AT(int, node, 0x44) = n;
  for (int i = 0; i < n; i++) {
    float** v = AT(float**, arr[i], 0);
    for (int j = AT(unsigned char, arr[i], 0x30) - 1; j >= 0; j--) {
      const float* p = v[j];
      for (int a = 0; a < 3; a++) { if (p[a] > box[3 + a]) box[3 + a] = p[a]; if (p[a] < box[a]) box[a] = p[a]; }
    }
    for (int a = 0; a < 3; a++) { box[a] = box[a] - kPad; box[3 + a] = box[3 + a] + kPad; }
  }
}

// b.idx[first .. first + n) = polygons whose centre is inside this node's box
static void TreeNode(char* node, TreeBuild& b, size_t first, int n) {
  if (n == 0) { node[0x38] |= 4; return; }
  if (n * 3 <= b.limit) { TreeLeaf(node, b, &b.idx[first], n); return; }
  node[0x38] |= 2;
  float* box = (float*)(node + 0x20);
  float dx = box[3] - box[0], dy = box[4] - box[1], dz = box[5] - box[2];
  float size = dx > dy ? dx : dy; if (!(size > dz)) size = dz;
  size *= 0.5f;
  float edge[3][3];
  for (int a = 0; a < 3; a++) for (int i = 0; i < 3; i++) edge[a][i] = (float)i * size + box[a];
  char* child[8];
  for (int k = 7; k >= 0; k--) {
    char* ch = child[k] = (char*)ENew(0x48);
    memset(ch, 0, 0x48);
    AT(char*, node, k * 4) = ch;
    float* cb = (float*)(ch + 0x20); int at[3] = { k >> 2, (k >> 1) & 1, k & 1 };
    for (int a = 0; a < 3; a++) { cb[a] = edge[a][at[a]]; cb[3 + a] = edge[a][at[a] + 1]; }
  }
  // one pass: bit k = the centre is inside child k (borders belong to both sides)
  size_t maskAt = b.mask.size(); b.mask.resize(maskAt + n);
  {
    unsigned char* m = &b.mask[maskAt]; const int* in = &b.idx[first]; const float* c = b.c.data();
    static const unsigned char side[3][2] = { { 0x0F, 0xF0 }, { 0x33, 0xCC }, { 0x55, 0xAA } };
    for (int i = 0; i < n; i++) {
      const float* p = c + in[i] * 3; unsigned char r = 0xFF;
      for (int a = 0; a < 3; a++) {
        unsigned char lo = p[a] >= edge[a][0] && p[a] <= edge[a][1] ? side[a][0] : 0, hi = p[a] >= edge[a][1] && p[a] <= edge[a][2] ? side[a][1] : 0;
        r &= lo | hi;
      }
      m[i] = r;
    }
  }
  size_t top = b.idx.size();
  for (int k = 0; k < 8; k++) {
    b.idx.resize(top + n);
    const unsigned char* m = &b.mask[maskAt]; const int* in = &b.idx[first]; int* out = &b.idx[top]; int cnt = 0;
    for (int i = 0; i < n; i++) { out[cnt] = in[i]; cnt += (m[i] >> k) & 1; }
    b.idx.resize(top + cnt);
    TreeNode(child[k], b, top, cnt);
  }
  b.idx.resize(top); b.mask.resize(maskAt);
  for (int k = 0; k < 8; k++) {
    const float* cb = (const float*)(child[k] + 0x20);
    for (int a = 0; a < 3; a++) { if (cb[a] < box[a]) box[a] = cb[a]; if (cb[3 + a] > box[3 + a]) box[3 + a] = cb[3 + a]; }
  }
}

static void TreeRoot(char* node, void* polyArray, int limit) {
  static TreeBuild b;                                   // main thread only: keeps its memory between trees
  ((void(__thiscall*)(void*, void*))0x0053B280)(node, polyArray);        // zCMeshOctreeNode::EnlargeBox
  int n = AT(int, polyArray, 8);
  b.polys = AT(void**, polyArray, 0); b.limit = limit;
  b.c.resize((size_t)n * 3 + 3); b.idx.clear(); b.mask.clear();
  const float* box = (const float*)(node + 0x20);
  for (int i = 0; i < n; i++) {
    float* c = &b.c[i * 3];
    ((void*(__thiscall*)(void*, float*))0x005BA2F0)(b.polys[i], c);      // zCPolygon::GetCenter
    if (c[0] >= box[0] && c[0] <= box[3] && c[1] >= box[1] && c[1] <= box[4] && c[2] >= box[2] && c[2] <= box[5]) b.idx.push_back(i);
  }
  TreeNode(node, b, 0, (int)b.idx.size());
}

static bool SameTree(const char* a, const char* b) {
  if (memcmp(a + 0x20, b + 0x20, 24) != 0 || ((a[0x38] ^ b[0x38]) & 6) || AT(int, a, 0x44) != AT(int, b, 0x44)) return false;
  if (AT(int, a, 0x44) && memcmp(AT(void*, a, 0x3C), AT(void*, b, 0x3C), AT(int, a, 0x44) * 4) != 0) return false;
  for (int k = 0; k < 8; k++) {
    const char* x = AT(char*, a, k * 4), * y = AT(char*, b, k * 4);
    if (!x != !y || (x && !SameTree(x, y))) return false;
  }
  return true;
}

void __fastcall TreeBuild_h(void*, void*, void*, int);
auto Hook_TreeBuild = HOOK(0x0053B550, &TreeBuild_h);
void __fastcall TreeBuild_h(void* node, void* edx, void* polys, int limit) {
  static bool inOriginal = false;                       // the original calls itself for every child
  if (inOriginal || !Active(OPT_RayTree) || !(AT(unsigned char, node, 0x38) & 1)) { Hook_TreeBuild(node, edx, polys, limit); return; }
  if (g_optMode[OPT_RayTree] == 3) {
    char mine[0x48]; memcpy(mine, node, sizeof(mine));
    TreeRoot(mine, polys, limit);
    inOriginal = true; Hook_TreeBuild(node, edx, polys, limit); inOriginal = false;
    if (!SameTree(mine, (char*)node) && S.treeBad++ < 20) Diag::Log("!!! FastRayTree: different tree for %d polygons", AT(int, polys, 8));
    ((void(__thiscall*)(void*))0x0053B1E0)(mine);       // zCMeshOctreeNode::~zCMeshOctreeNode
  }
  else TreeRoot((char*)node, polys, limit);
  S.treeFast++;
}

// =====================================================================================================
// FastFileExists - VDFS32G!vdf_fexists
// The first load asks for 16,000 head textures (HUM_HEAD_V*_C*) and half of them do not exist. For a missing file the
// library makes 450 allocations and asks Windows as well. After some misses in the texture folder its names are read once
// from the library's own list of archive contents, for the rest of the session. Only for that folder, and only if it does
// not exist outside the archives.
// =====================================================================================================
static const char kTexFolder[] = "_WORK\\DATA\\TEXTURES\\_COMPILED\\";
static const size_t kTexLen = sizeof(kTexFolder) - 1;
static std::unordered_set<std::string> g_texNames;
static int g_texMisses = 0;                             // in this session; the list is read after kTexStart of them
static enum { TEX_NONE, TEX_READY, TEX_UNUSABLE } g_texState = TEX_NONE;
static const int kTexStart = 50;

static HMODULE Vdfs() { return GetModuleHandleA("vdfs32g.dll"); }
int __cdecl FileExists_h(const char*, int);
static auto Hook_FileExists = Union::CreateHook((void*)GetProcAddress(Vdfs(), "vdf_fexists"), &FileExists_h, Union::HookType::Hook_Detours);

static void ReadTextureNames() {
  g_texState = TEX_UNUSABLE;
  if (Hook_FileExists("\\_WORK\\DATA\\TEXTURES\\_COMPILED", 2)) return;   // there may be loose files
  auto list = (int(__cdecl*)(char***))GetProcAddress(Vdfs(), "vdf_filelist_virtual");
  auto release = (void(__cdecl*)(void*))GetProcAddress(GetModuleHandleA("shw32.dll"), (const char*)259);   // its operator delete
  if (!list || !release) return;
  char** names = nullptr;
  int n = list(&names);
  if (!names) return;
  g_texNames.clear();
  for (int i = 0; i < n; i++) {
    const char* s = names[i]; if (*s == '\\') s++;
    if (_strnicmp(s, kTexFolder, kTexLen) == 0) {
      std::string name = s + kTexLen;
      for (char& c : name) c = (char)toupper((unsigned char)c);
      g_texNames.insert(std::move(name));
    }
    release(names[i]);
  }
  release(names);
  if (g_texNames.size() > 100) g_texState = TEX_READY;
}

int __cdecl FileExists_h(const char* name, int flags) {
  if (flags != 3 || !name || g_texState == TEX_UNUSABLE || !Active(OPT_FileExists)) return Hook_FileExists(name, flags);
  const char* s = *name == '\\' ? name + 1 : name;
  if (_strnicmp(s, kTexFolder, kTexLen) != 0) return Hook_FileExists(name, flags);
  if (g_texState == TEX_NONE) {
    int r = Hook_FileExists(name, flags);
    if (!r && ++g_texMisses >= kTexStart) ReadTextureNames();
    return r;
  }
  static std::string key;                               // main thread only
  key.clear();
  for (s += kTexLen; *s; s++) {
    if (*s == '\\' || *s == '/' || (unsigned char)*s > 126) return Hook_FileExists(name, flags);
    key += (char)toupper((unsigned char)*s);
  }
  int r = g_texNames.count(key) ? 1 : 0;
  S.existFast++; if (!r) S.existMiss++;
  if (g_optMode[OPT_FileExists] == 3) {
    int real = Hook_FileExists(name, flags);
    if (real != r) { if (S.existBad++ < 20) Diag::Log("!!! FastFileExists: %s: %d, the library says %d", name, r, real); return real; }
  }
  return r;
}

// =====================================================================================================
void WorldOpts_SessionBegin() { g_vpPage = 0; g_texState = TEX_NONE; g_texMisses = 0; std::unordered_set<std::string>().swap(g_texNames); }

void WorldOpts_WriteStats(FILE* f) {
  fprintf(f, "     light cache: skipped=%ld BAD=%ld  protect calls: skipped=%ld BAD=%ld  light polygons: remembered=%ld new=%ld BAD=%ld\n"
             "     waypoints: count=%ld order=%08X fast=%ld  ray trees: fast=%ld BAD=%ld  small blocks: %ld (new memory %ld MB) checked=%ld BAD=%ld\n"
             "     file lookups: fast=%ld of them missing=%ld BAD=%ld\n",
          S.cacheSkipped, S.cacheBad, S.protectSkipped, S.protectBad, S.lightKnown, S.lightNew, S.lightBad,
          S.wayCount, S.wayHash, S.wayFast, S.treeFast, S.treeBad, S.heapServed, S.heapMB, S.heapChecked, S.heapBad, S.existFast, S.existMiss, S.existBad);
}

} // namespace Gothic_II_Addon
