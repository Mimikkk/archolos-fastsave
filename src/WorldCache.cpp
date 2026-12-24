// zFastSaveLoad - results about the static world that are the same every time, kept in memory and on disk.
//
// Loading a world asks 165,000 times where the ground is below an object, and for every light which polygons it reaches. The
// static world never changes, so FastGroundTraces and FastLightPolys remember the answers while it is loaded. With
// WorldCacheFile they also survive the end of the game: a menu load or level change then starts with them.
//
// File: zFastSaveLoad\world\<hash>.bin. The hash covers the polygons of the world, so a changed world has another file.
// Polygons are stored by their number in the mesh. FastGroundTraces=3 and FastLightPolys=3 check loaded answers as well.

#include <Windows.h>
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <string>
#include <memory>
#include <algorithm>
#include <cstring>
#include "Common.h"
#include "Diag.h"
#include "WorldCache.h"

namespace Gothic_II_Addon {

#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

bool g_worldCacheFile = true;

// ---------------------------------------------------------------- traces: open addressing, no memory per entry
static const unsigned kSlots = 1u << 18, kMost = 200000;
static TraceSlot* g_slots = nullptr;
static unsigned g_used = 0, g_newTraces = 0, g_newLights = 0;
static void* g_tree = nullptr;
static uint64_t g_world = 0;

static unsigned SlotOf(const TraceSlot& k) {
  unsigned h = 2166136261u;
  for (int i = 0; i < 7; i++) { h = (h ^ ((const unsigned*)&k)[i]) * 0x9E3779B1u; h ^= h >> 15; }
  return h & (kSlots - 1);
}

TraceSlot* Trace_Find(const TraceSlot& key, bool* found) {
  unsigned i = SlotOf(key);
  while (g_slots[i].state != T_EMPTY && memcmp(&g_slots[i], &key, 28) != 0) i = (i + 1) & (kSlots - 1);
  *found = g_slots[i].state != T_EMPTY;
  return &g_slots[i];
}

void Trace_Add(TraceSlot* slot, const TraceSlot& value) {
  if (g_used >= kMost) {
    memset(g_slots, 0, kSlots * sizeof(TraceSlot));
    g_used = 0;
    bool found;
    slot = Trace_Find(value, &found);
  }
  *slot = value;
  g_used++;
  g_newTraces++;
}

// ---------------------------------------------------------------- polygons by number
//   mesh: +34 number of polygons, +50 the polygons, one block; tree: +0C mesh, +20 number of leaves
static void* PolygonAt(void* mesh, int i) { return AT(char*, mesh, 0x50) + (size_t)i * sizeof(zCPolygon); }
static int NumberOf(void* mesh, void* poly) {
  if (!poly) return -1;
  const size_t at = (char*)poly - AT(char*, mesh, 0x50);
  const int i = (int)(at / sizeof(zCPolygon));
  if ((char*)poly < AT(char*, mesh, 0x50)) return -2;
  return at % sizeof(zCPolygon) == 0 && i < AT(int, mesh, 0x34) ? i : -2;
}

static uint64_t HashWorld(void* tree) {
  void* mesh = AT(void*, tree, 0x0C);
  if (!mesh || !AT(void*, mesh, 0x50)) return 0;
  uint64_t h = 14695981039346656037ull;
  auto add = [&](unsigned v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; };
  const int n = AT(int, mesh, 0x34);
  add(n); add(AT(int, mesh, 0x38)); add(AT(int, tree, 0x1C)); add(AT(int, tree, 0x20)); add(AT(int, tree, 0x24));
  // polygon: +00 its vertices, +30 how many; vertex: +00 position. The mainland
  // has 1.5 million: a sample is enough to notice another version of a world
  for (int i = 0; i < n; i += 61) {
    void* p = PolygonAt(mesh, i);
    void** v = AT(void**, p, 0);
    for (int k = 0, m = AT(unsigned char, p, 0x30); k < m; k++) { const unsigned* at = (const unsigned*)v[k]; add(at[0]); add(at[1]); add(at[2]); }
  }
  return h ? h : 1;
}

static std::string FileOf(uint64_t world) { char name[40]; sprintf(name, "world\\%016llX.bin", world); return Diag::Dir() + name; }

// ---------------------------------------------------------------- file
struct Head { unsigned magic, version, slotSize, traces, lights, numbers; uint64_t world; };
static const unsigned kMagic = 0x4357465A, kVersion = 1;
struct LightHead { LightKey key; unsigned count; };

static bool ReadCache(void* tree) {
  FILE* f = fopen(FileOf(g_world).c_str(), "rb");
  if (!f) return false;
  Head h{};
  std::vector<TraceSlot> traces;
  std::vector<LightHead> lights;
  std::vector<int> numbers;
  bool ok = fread(&h, sizeof(h), 1, f) == 1 && h.magic == kMagic && h.version == kVersion && h.slotSize == sizeof(TraceSlot) && h.world == g_world &&
            h.traces <= kMost && h.lights <= 100000 && h.numbers <= 50000000;
  if (ok) {
    traces.resize(h.traces); lights.resize(h.lights); numbers.resize(h.numbers);
    ok = fread(traces.data(), sizeof(TraceSlot), h.traces, f) == h.traces && fread(lights.data(), sizeof(LightHead), h.lights, f) == h.lights &&
         fread(numbers.data(), sizeof(int), h.numbers, f) == h.numbers;
  }
  fclose(f);
  void* mesh = AT(void*, tree, 0x0C);
  const int n = AT(int, mesh, 0x34);
  size_t sum = 0;
  for (const LightHead& l : lights) sum += l.count;
  ok = ok && sum == numbers.size();
  for (int i : numbers) ok = ok && i >= 0 && i < n;
  for (const TraceSlot& t : traces) { const int i = (int)(size_t)t.poly; ok = ok && i >= -1 && i < n && (t.state == T_MISS || t.state == T_HIT); }
  if (!ok) { Diag::Log("WorldCacheFile: %s is damaged, ignored", FileOf(g_world).c_str()); return false; }
  for (TraceSlot& t : traces) {
    const int i = (int)(size_t)t.poly;
    t.poly = i < 0 ? nullptr : PolygonAt(mesh, i);
    bool found;
    TraceSlot* s = Trace_Find(t, &found);
    if (!found) { *s = t; g_used++; }
  }
  const int* at = numbers.data();
  std::vector<void*> set;
  for (const LightHead& l : lights) {
    set.clear();
    for (unsigned i = 0; i < l.count; i++) set.push_back(PolygonAt(mesh, *at++));
    Light_FromFile(l.key, set);
  }
  S.cacheTraces = h.traces;
  S.cacheLights = h.lights;
  return true;
}

// called with the first question about a new static world
bool WorldCache_Use(void* tree) {
  if (g_tree == tree) return true;
  // another world is remembered and still exists
  if (g_tree) return false;
  if (!g_slots) g_slots = (TraceSlot*)VirtualAlloc(nullptr, kSlots * sizeof(TraceSlot), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!g_slots) return false;
  if (g_used) memset(g_slots, 0, kSlots * sizeof(TraceSlot));
  g_used = g_newTraces = g_newLights = 0;
  g_tree = tree;
  g_world = g_worldCacheFile ? HashWorld(tree) : 0;
  if (g_world) ReadCache(tree);
  return true;
}

// the static world is about to be deleted
void WorldCache_Drop(void* tree) { if (tree == g_tree) g_tree = nullptr; }
void WorldCache_NewLight() { g_newLights++; }
bool WorldCache_WantsLights() { return g_worldCacheFile; }

void WorldCache_SessionEnd() {
  if (!g_tree || !g_world || InClone() || (g_newTraces < 2000 && g_newLights < 100)) return;
  g_newTraces = g_newLights = 0;
  void* mesh = AT(void*, g_tree, 0x0C);
  auto data = std::make_shared<std::vector<char>>();
  std::vector<char>& d = *data;
  d.reserve(sizeof(Head) + g_used * sizeof(TraceSlot) + (1 << 20));
  d.resize(sizeof(Head));
  auto add = [&](const void* p, size_t n) { d.insert(d.end(), (const char*)p, (const char*)p + n); };
  Head h{ kMagic, kVersion, sizeof(TraceSlot), 0, 0, 0, g_world };
  for (unsigned i = 0; i < kSlots; i++) {
    TraceSlot t = g_slots[i];
    if (t.state == T_EMPTY) continue;
    const int n = NumberOf(mesh, t.poly);
    if (n == -2) continue;
    t.poly = (void*)(size_t)n;
    add(&t, sizeof(t));
    h.traces++;
  }
  std::vector<int> numbers;
  Light_ForFile([&](const LightKey& key, const std::vector<void*>& polys) {
    const size_t before = numbers.size();
    for (void* p : polys) { const int n = NumberOf(mesh, p); if (n < 0) { numbers.resize(before); return; } numbers.push_back(n); }
    LightHead l; memset(&l, 0, sizeof(l)); l.key = key; l.count = (unsigned)polys.size();
    add(&l, sizeof(l));
    h.lights++;
  });
  h.numbers = (unsigned)numbers.size();
  add(numbers.data(), numbers.size() * sizeof(int));
  memcpy(d.data(), &h, sizeof(h));
  const std::string file = FileOf(g_world), dir = Diag::Dir() + "world";
  Diag::Later([data, file, dir] {
    CreateDirectoryA(dir.c_str(), nullptr);
    const std::string temp = file + ".tmp";
    FILE* f = fopen(temp.c_str(), "wb");
    if (!f) return;
    const bool ok = fwrite(data->data(), 1, data->size(), f) == data->size();
    if (fclose(f) == 0 && ok) MoveFileExA(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    else DeleteFileA(temp.c_str());
  });
}

} // namespace Gothic_II_Addon
