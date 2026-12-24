// zFastSaveLoad - FastKeepObjects: reloading a save in the same world keeps the objects that would only be built again.
//
// A world has 100,000 objects. Most of them are decoration, lights and spots that never change, but a reload deletes all of
// them and creates them again from the save, with the same result. Here such an object stays where it is, if
//   - it was created from a save during this visit to the world, and its data in the new save are the same bytes
//   - none of its fields that matter has changed since then (Fingerprint)
//   - nobody else holds a reference to it, and it has no children
//
//   before the old world is deleted   Collect: these objects are taken out of the object tree, so that DisposeVobs does not see
//                                     them. They stay in the BSP tree, with their collision and light data
//   reading an object from the save   ReadObject_h: if there is a kept object with the same data, its bytes are skipped
//   adding it to the world            AddChild_h: only the place in the object tree and in the list of names is new
//   after the world has been read     Purge: kept objects that the save does not contain are deleted
//
// Items are always created again. Their scripts look at the state of the game: the same food heals 15 points after a load from the
// main menu and none after a reload in a game with the hard settings.
//
// Mode 3 creates every object as before and compares it with the one that would have been kept.
//
// Data of an object in a binary archive:
//   header  size (4 bytes, from the start of the header), version (2), number (4), name, class
//   data    fixed part, names, then the visual as an object of its own:
//           header with the name "visual" and the class of the visual (first use) or a section sign (its number is known)
// The number of the visual differs between saves, so it is left out of the comparison. The name of the mesh is part of the data.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <intrin.h>
#include <vector>
#include <string>
#include <unordered_map>
#include <cstring>
#include <cstdint>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_Keep, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))
#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

// Notes are also taken while mode 2 has switched the option off: the next load needs them.
static bool Active() { return g_optMode[OPT_KeepObjects] && SessionKind() == K_LOAD && IsMainThread(); }

// ---------------------------------------------------------------- classes
// name in the archive, class, size of the object
struct KeepClass { const char* name; unsigned length; zCClassDef* def; unsigned size; };
static KeepClass g_classes[3] = { { "zCVob", 5, nullptr, 0 }, { "zCVobSpot:zCVob", 15, nullptr, 0 }, { "zCVobLight:zCVob", 16, nullptr, 0 } };
static const KeepClass* const kLight = &g_classes[2];
static zCClassDef* const kMesh = (zCClassDef*)0x00982B48;

static zCClassDef* ClassOf(void* o) { return ((zCClassDef*(__thiscall*)(void*))(*(void***)o)[0])(o); }

static bool FindClasses() {
  static int state = 0;
  if (!state) {
    state = 1;
    for (KeepClass& c : g_classes) {
      std::string own(c.name);
      own = own.substr(0, own.find(':'));
      zSTRING name(own.c_str());
      c.def = zCClassDef::GetClassDef(name);
      if (!c.def || c.def->classSize < 0x120 || c.def->classSize > 0x400) state = 2;
      else c.size = c.def->classSize;
    }
  }
  return state == 1;
}
static const KeepClass* KeepClassOf(void* vob) {
  zCClassDef* d = ClassOf(vob);
  for (const KeepClass& c : g_classes) if (c.def == d) return &c;
  return nullptr;
}

// ---------------------------------------------------------------- hashes
static inline uint64_t Mix(uint64_t h, unsigned v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }
static uint64_t MixBytes(uint64_t h, const char* p, unsigned n) {
  for (; n >= 4; p += 4, n -= 4) h = Mix(h, *(const unsigned*)p);
  unsigned last = n;
  for (unsigned i = 0; i < n; i++) last = last << 8 | (unsigned char)p[i];
  return Mix(h, last);
}

// Fields of an object that decide how it behaves. Left out: when it was last drawn and collected (+28 +2C), its leaves of the BSP
// tree (+30), the bounding sphere, which is calculated when it is needed (+94), objects that touch it (+A4), its light color
// (+E4 to +F7 and two flags that say that it is out of date).
// "twin" compares two different objects: then the addresses of the lists of a light are left out.
static uint64_t Fingerprint(const void* vob, const KeepClass& c, bool twin = false) {
  uint64_t h = 1469598103934665603ull;
  auto range = [&](unsigned from, unsigned to) { for (unsigned i = from; i < to; i += 4) h = Mix(h, AT(const unsigned, vob, i)); };
  // name: +18 text, +1C length
  if (const unsigned n = AT(const unsigned, vob, 0x1C)) h = MixBytes(h, AT(const char* const, vob, 0x18), n);
  range(0x3C, 0x94);
  range(0xB0, 0xE4);
  range(0xF8, 0x104);
  // flags; the other bits of these words are never set and contain anything
  h = Mix(h, AT(const unsigned, vob, 0x104) & 0x3FF);
  h = Mix(h, (AT(const unsigned, vob, 0x108) & 3) | (AT(const unsigned, vob, 0x10C) & 15) << 4 | (AT(const unsigned, vob, 0x110) & 3) << 8 | (AT(const unsigned, vob, 0x114) & 0x7F) << 16);
  range(0x118, 0x120);
  // a light changes its color while it is animated: +140 color, +158 position in the animation
  // +120 and +12C are its lists of ranges and colors { array, alloc, count }
  if (&c == kLight) {
    for (unsigned list : { 0x120u, 0x12Cu }) {
      if (!twin) h = Mix(h, AT(const unsigned, vob, list));
      const unsigned n = AT(const unsigned, vob, list + 8);
      h = MixBytes(h, AT(const char* const, vob, list), n < 1000 ? n * 4 : 0);
    }
    range(0x138, 0x140); range(0x144, 0x158); range(0x15C, 0x164);
    h = Mix(h, AT(const unsigned, vob, 0x164) & 0x0001FF3F);
  }
  else range(0x120, c.size);
  return h;
}

// Things that a kept object must not have: +04 references, +C0 AI, +C4 own matrix, +FC event manager, +E0 rigid body
static bool Simple(const void* vob) {
  if (AT(int, vob, 4) != 1 || AT(void*, vob, 0xC0) || AT(void*, vob, 0xC4) || AT(void*, vob, 0xE0) || AT(void*, vob, 0xFC)) return false;
  void* visual = AT(void*, vob, 0xC8);
  return !visual || ClassOf(visual) == kMesh;
}

// ---------------------------------------------------------------- data in the archive
//   archiver: +24 in memory, +30 buffer, +3C binary, +50 objects by number { array, alloc, count }
//   buffer: +08 data, +0C position in bytes, +10 position in bits
struct Chunk { const char* start; unsigned size, number; const KeepClass* cls; uint64_t hash; unsigned visualNumber; bool newVisual; };

static bool ReadChunk(void* arc, Chunk& c) {
  void* buf = AT(void*, arc, 0x30);
  if (!AT(int, arc, 0x24) || !AT(int, arc, 0x3C) || !buf || AT(unsigned, buf, 0x10) != AT(unsigned, buf, 0xC) * 8) return false;
  const char* p = AT(const char*, buf, 8) + AT(unsigned, buf, 0xC);
  c.start = p;
  c.size = *(const unsigned*)p;
  c.number = *(const unsigned*)(p + 6);
  if (c.size < 0x60 || c.size > 4096 || p[10] != '%' || p[11] || p[12] != 'z') return false;
  c.cls = nullptr;
  for (const KeepClass& k : g_classes) if (memcmp(p + 12, k.name, k.length + 1) == 0) c.cls = &k;
  if (!c.cls) return false;
  const char* data = p + 12 + c.cls->length + 1, * end = p + c.size;
  c.newVisual = false;
  c.visualNumber = 0;
  const char* visual = nullptr;
  for (const char* q = data + 0x57 + 10; q + 8 < end; q++) if (*q == 'v' && memcmp(q, "visual", 7) == 0) { visual = q - 10; break; }
  uint64_t h = Mix(1099511628211ull, (unsigned)(c.cls - g_classes) << 16 | *(const unsigned short*)(p + 4));
  if (!visual) { c.hash = MixBytes(h, data, (unsigned)(end - data)); return true; }
  const char* cls = visual + 17;
  // size, number, "visual", class: a mesh has no data of its own
  const unsigned size = *(const unsigned*)visual;
  c.visualNumber = *(const unsigned*)(visual + 6);
  if (memcmp(cls, "zCProgMeshProto", 16) == 0) c.newVisual = true;
  else if (cls[0] != (char)0xA7 || cls[1]) return false;
  if (size != 17 + (c.newVisual ? 16u : 2u) || visual + size > end) return false;
  h = MixBytes(h, data, (unsigned)(visual - data));
  c.hash = MixBytes(h, visual + size, (unsigned)(end - visual - size));
  return true;
}

// ---------------------------------------------------------------- objects
struct Known { uint64_t data; uint64_t print; };
static std::unordered_map<void*, Known> g_known;         // created from a save or kept; print = 0: created in this load
static std::vector<void*> g_new;
static std::unordered_multimap<uint64_t, void*> g_pool;  // taken out of the tree, waiting for the save
static void* g_world = nullptr;
static void* g_given = nullptr;                          // the kept object that ReadObject_h has just returned
static std::unordered_map<void*, void*> g_twins;         // mode 3: new object -> the one that would have been kept

void Keep_Forget(void* o, void* cls) {
  if (g_known.empty() || !IsMainThread()) return;
  for (const KeepClass& c : g_classes) if (c.def == cls) { g_known.erase(o); return; }
}

// tree node: +00 parent, +04 first child, +08 next, +0C previous, +10 object
static void Unlink(char* n) {
  char* next = AT(char*, n, 8), * before = AT(char*, n, 0xC), * parent = AT(char*, n, 0);
  if (before) AT(char*, before, 8) = next; else if (parent) AT(char*, parent, 4) = next;
  if (next) AT(char*, next, 0xC) = before;
  AT(char*, n, 0) = AT(char*, n, 8) = AT(char*, n, 0xC) = nullptr;
}
// new children are always the first ones, like in zCTree::AddChild
static void Link(char* n, char* parent) {
  char* next = AT(char*, parent, 4);
  AT(char*, n, 0) = parent; AT(char*, n, 0xC) = nullptr; AT(char*, n, 8) = next;
  AT(char*, parent, 4) = n;
  if (next) AT(char*, next, 0xC) = n;
}
static void NameOut(void* world, void* vob) { if (AT(unsigned, vob, 0x1C)) ((void(__thiscall*)(void*, void*))0x00628100)(world, vob); }
static void NameIn(void* world, void* vob) { if (AT(unsigned, vob, 0x1C)) ((void(__thiscall*)(void*, void*))0x00627FE0)(world, vob); }

static void CollectBelow(char* parent, void* world) {
  for (char* n = AT(char*, parent, 4); n;) {
    char* next = AT(char*, n, 8);
    void* vob = AT(void*, n, 0x10);
    if (AT(char*, n, 4)) CollectBelow(n, world);
    else if (vob && AT(void*, vob, 0x24) == n && AT(void*, vob, 0xB8) == world) {
      auto it = g_known.find(vob);
      const KeepClass* c = it == g_known.end() ? nullptr : KeepClassOf(vob);
      if (c && it->second.print && Simple(vob) && (Fingerprint(vob, *c) | 1) == it->second.print) {
        Unlink(n);
        NameOut(world, vob);
        g_pool.emplace(it->second.data, vob);
      }
    }
    n = next;
  }
}

// The world stays, only its objects are about to be deleted
void Keep_Collect(void* world) {
  Keep_Purge();
  if (!Active() || !g_optOn[OPT_KeepObjects] || g_known.empty() || !FindClasses() || !ogame || ogame->GetGameWorld() != world || !TreeHasPolygons((char*)world + 0x1AC)) return;
  g_world = world;
  g_pool.reserve(g_known.size());
  // +24 root of the object tree
  CollectBelow((char*)world + 0x24, world);
  S.keepCollected = (long)g_pool.size();
}

// objects that nobody asked for go the normal way
void Keep_Purge() {
  g_given = nullptr;
  if (g_pool.empty()) return;
  for (auto& kv : g_pool) {
    Link(AT(char*, kv.second, 0x24), (char*)g_world + 0x24);
    NameIn(g_world, kv.second);
    S.keepPurged++;
    // oCWorld::RemoveVob
    ((void(__thiscall*)(void*, void*))0x007800C0)(g_world, kv.second);
  }
  g_pool.clear();
}

// The fast way for a kept object without children: what zCWorld::UnarcTraverseVobs, ReadObject and AddVobAsChild do for it.
// Behind the data of an object is the number of its children.
//   009A4370 objects so far; 009A4390 { array, alloc, count } the objects of this load, for PostLoad, which is empty for them
void __fastcall Traverse_h(void*, void*, void*);
auto Hook_Traverse = HOOK(0x00626570, &Traverse_h);

static void* Take(void* arc, const Chunk& c, int refs) {
  auto it = g_pool.find(c.hash);
  if (it == g_pool.end()) return nullptr;
  void** list = AT(void**, arc, 0x50);
  const unsigned count = AT(unsigned, arc, 0x58);
  void* vob = it->second, * visual = AT(void*, vob, 0xC8);
  if (ClassOf(vob) != c.cls->def || c.number >= count || list[c.number] || (c.newVisual && (!visual || c.visualNumber >= count || list[c.visualNumber]))) return nullptr;
  g_pool.erase(it);
  // like in the original, the list of objects holds a reference
  list[c.number] = vob;
  AT(int, vob, 4) += refs;
  if (c.newVisual) { list[c.visualNumber] = visual; AT(int, visual, 4)++; }
  void* buf = AT(void*, arc, 0x30);
  AT(unsigned, buf, 0xC) += c.size;
  AT(unsigned, buf, 0x10) = AT(unsigned, buf, 0xC) * 8;
  S.kept++;
  return vob;
}

void __fastcall Traverse_h(void* world, void* arc, void* parent) {
  Chunk c;
  // every eighth object moves the loading bar: that is left to the original
  if (parent && !g_pool.empty() && (*(int*)0x009A4370 & 7) && world == g_world && Active() && g_optMode[OPT_KeepObjects] != 3 &&
      ReadChunk(arc, c) && *(const int*)(c.start + c.size) == 0) {
    if (void* vob = Take(arc, c, 1)) {
      ++*(int*)0x009A4370;
      void* buf = AT(void*, arc, 0x30);
      AT(unsigned, buf, 0xC) += 4;
      AT(unsigned, buf, 0x10) = AT(unsigned, buf, 0xC) * 8;
      Link(AT(char*, vob, 0x24), (char*)parent);
      NameIn(world, vob);
      return;
    }
  }
  Hook_Traverse(world, arc, parent);
}

void* __fastcall ReadObject_h(void*, void*);
auto Hook_ReadObject = HOOK(0x00526DF0, &ReadObject_h);
void* __fastcall ReadObject_h(void* arc, void* object) {
  // only the objects of the tree, read by zCWorld::UnarcTraverseVobs
  Chunk c;
  if (object || _ReturnAddress() != (void*)0x006266B0 || !Active() || !FindClasses() || !ReadChunk(arc, c)) return Hook_ReadObject(arc, object);
  if (g_optMode[OPT_KeepObjects] != 3) {
    // one reference for the list of objects and one for the caller
    if (void* vob = Take(arc, c, 2)) return g_given = vob;
  } else {
    auto it = g_pool.find(c.hash);
    if (it != g_pool.end()) {
      void* old = it->second, * made = Hook_ReadObject(arc, object);
      g_pool.erase(it);
      // under another number, so that no other object finds it
      g_pool.emplace(~c.hash, old);
      if (made) { g_known[made] = { c.hash, 0 }; g_new.push_back(made); g_twins[made] = old; }
      return made;
    }
  }
  void* made = Hook_ReadObject(arc, object);
  if (made) { g_known[made] = { c.hash, 0 }; g_new.push_back(made); }
  return made;
}

void* __fastcall AddChild_h(void*, void*, void*, void*);
auto Hook_AddChild = HOOK(0x0077FE30, &AddChild_h);
void* __fastcall AddChild_h(void* world, void* edx, void* vob, void* parent) {
  if (!vob || vob != g_given) return Hook_AddChild(world, edx, vob, parent);
  g_given = nullptr;
  char* node = AT(char*, vob, 0x24);
  Link(node, (char*)parent);
  NameIn(world, vob);
  return node;
}

// ---------------------------------------------------------------- the end of a load
static void Compare(void* made, void* old) {
  const KeepClass* c = KeepClassOf(made);
  if (!c || Fingerprint(made, *c, true) == Fingerprint(old, *c, true)) { S.keepSame++; return; }
  if (S.keepBad++ >= 20) return;
  char text[300];
  int n = 0;
  for (unsigned i = 0x3C; i < c->size && n < 220; i += 4)
    if ((i < 0x94 || i >= 0xB0) && (i < 0xE4 || i >= 0xF8) && AT(unsigned, made, i) != AT(unsigned, old, i)) n += sprintf(text + n, " +%X %08X/%08X", i, AT(unsigned, made, i), AT(unsigned, old, i));
  Diag::Log("!!! FastKeepObjects: a new %s differs from the kept one (new/kept):%s", c->name, n ? text : "");
}

// the save has been read and the scripts have run
void Keep_SessionEnd() {
  if (SessionKind() != K_LOAD) { g_new.clear(); return; }
  for (auto& kv : g_twins) if (g_known.count(kv.first)) Compare(kv.first, kv.second);
  g_twins.clear();
  Keep_Purge();
  for (void* vob : g_new) {
    auto it = g_known.find(vob);
    if (it == g_known.end()) continue;
    const KeepClass* c = KeepClassOf(vob);
    if (c) it->second.print = Fingerprint(vob, *c) | 1;
  }
  g_new.clear();
}

// another world: nothing of this one can be kept
void Keep_WorldGone() { Keep_Purge(); g_known.clear(); g_new.clear(); }

void Keep_WriteStats(FILE* f) {
  fprintf(f, "     objects kept: %ld of %ld, not in the save: %ld  compared: %ld BAD=%ld\n", S.kept, S.keepCollected, S.keepPurged, S.keepSame, S.keepBad);
}

} // namespace Gothic_II_Addon
