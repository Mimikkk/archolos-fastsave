// zFastSaveLoad - replaced engine functions, part 4: NPCs while a world is deleted and loaded. This is the largest part of
// loading the same save again after dying, and it became slower with every load, because the lists end up scattered in memory.
//
//  FastNpcDelete     oCNpc::GetModel in oCNpc::CleanUp   loads model and animations of sleeping NPCs before deleting them
//                    oCWorld::InsertInLists              walks all world objects for every item of a deleted NPC
//  FastRoutines      oCRtnManager                        walks the daily routines of all NPCs for every NPC
//
// Same rules as in Optimizations.cpp: identical results, one switch each, mode 3 compares with the original.

#include <Windows.h>
#include <intrin.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <algorithm>
#include <deque>
#include <unordered_map>
#include <cstring>
#include <cstdint>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_Npc, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))
#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

static bool Active(OptId o) { return g_optOn[o] && InSession() && IsMainThread(); }

static void EDelete(void* p) { ((void(__cdecl*)(void*))0x00565F60)(p); }
static void* const kNodePool = (void*)0x008D83B4;       // the pool of all zCList nodes: { ?, data +4, next +8 }
static char* NodeAlloc() { return ((char*(__thiscall*)(void*))0x005664E0)(kNodePool); }
static void NodeFree(void* n) { ((void(__thiscall*)(void*, void*))0x00566680)(kNodePool, n); }

// =====================================================================================================
// FastNpcDelete - oCNpc::GetModel (0x00738720), called by oCNpc::CleanUp
// Distant NPCs "sleep" without model, animations and AI; GetModel wakes them up. CleanUp asks for the model only to set
// one of its fields to 0, so deleting the world loaded the model of every sleeping NPC first. KmLib.dll asks as well, to
// see if there is a model at all. Both get a dummy instead. The NPC simply stays asleep, which is a normal state: the rest
// of CleanUp and the destructor check for it.
//   NPC: +C8 visual (0 while asleep), +780 length of the visual's name
// =====================================================================================================
static int g_disposing = 0;                             // inside oCWorld::DisposeVobs

static bool AskedByCleanUp(const unsigned char* caller) {
  static const unsigned char kmLib[] = { 0x85, 0xC0, 0x74, 0x09, 0xB8, 0x10, 0xE4, 0x72, 0x00 };   // if (model) call 0x72E410
  return caller == (const unsigned char*)0x0072E4D7 || memcmp(caller, kmLib, sizeof(kmLib)) == 0;
}

void* __fastcall NpcModel_h(void*, void*);
auto Hook_NpcModel = HOOK(0x00738720, &NpcModel_h);
void* __fastcall NpcModel_h(void* npc, void* edx) {
  if (g_disposing && !AT(void*, npc, 0xC8) && Active(OPT_NpcDelete) && AT(int, npc, 0x780) > 0 && AskedByCleanUp((const unsigned char*)_ReturnAddress())) {
    static char dummy[0x400];                           // CleanUp writes a 0 to +124
    S.npcAsleep++;
    return dummy;
  }
  return Hook_NpcModel(npc, edx);
}

// =====================================================================================================
// FastNpcDelete - oCWorld::InsertInLists (0x007808B0, __fastcall: ecx = world, edx = object)
// A deleted NPC drops what it holds into the world. The lists of all objects and all items are searched for each of these
// items, only to find that it is already there. While NPCs are being deleted, objects enter and leave the two lists only
// through InsertInLists and RemoveFromLists, so their contents are noted once and kept up to date. (Later, DisposeVobs
// empties the lists itself: then the original decides again. It has removed all NPCs by then.)
//   world: +6280 all objects, +6284 NPCs, +6288 items; list: { compare, data, first node }
// =====================================================================================================
static std::unordered_map<void*, int> g_listed;         // 1 = in the list of all objects, 2 = in the list of items
static bool g_listedReady = false;

static int Listed(void* world, void* vob) {
  int r = 0;
  for (int i = 0; i < 2; i++)
    for (char* n = AT(char*, AT(char*, world, i ? 0x6288 : 0x6280), 8); n; n = AT(char*, n, 8)) if (AT(void*, n, 4) == vob) { r |= 1 << i; break; }
  return r;
}

void __fastcall InsertInLists_h(void*, void*);
auto Hook_InsertInLists = HOOK(0x007808B0, &InsertInLists_h);
void __fastcall InsertInLists_h(void* world, void* vob) {
  if (IsMainThread()) ListNotes_Add(world, vob);
  if (!g_disposing || !vob || !Active(OPT_NpcDelete) || !AT(void*, AT(char*, world, 0x6284), 8)) { g_listedReady = false; Hook_InsertInLists(world, vob); return; }
  if (!g_listedReady) {
    g_listedReady = true; g_listed.clear(); g_listed.reserve(30000);
    for (int i = 0; i < 2; i++) for (char* n = AT(char*, AT(char*, world, i ? 0x6288 : 0x6280), 8); n; n = AT(char*, n, 8)) g_listed[AT(void*, n, 4)] |= 1 << i;
  }
  auto it = g_listed.find(vob);
  int in = it == g_listed.end() ? 0 : it->second;
  if (g_optMode[OPT_NpcDelete] == 3 && in != Listed(world, vob)) {
    if (S.npcBad++ < 20) Diag::Log("!!! FastNpcDelete: item %p is in lists %d, noted %d", vob, Listed(world, vob), in);
    g_listedReady = false; Hook_InsertInLists(world, vob); return;
  }
  if (in == 3) { S.npcItems++; return; }                // an item, and in both lists: nothing to do
  Hook_InsertInLists(world, vob);
  int now = Listed(world, vob);
  if (now) g_listed[vob] = now;
}

void __fastcall RemoveFromListsN_h(void*, void*);
auto Hook_RemoveFromListsN = HOOK(0x00780990, &RemoveFromListsN_h);
void __fastcall RemoveFromListsN_h(void* world, void* vob) {
  Hook_RemoveFromListsN(world, vob);
  if (g_listedReady && IsMainThread()) g_listed.erase(vob);
}

// =====================================================================================================
// FastRoutines - oCRtnManager
// All daily routine entries of all NPCs are in one list, sorted by start time. Adding an entry walks to its place, and
// finding or removing the entries of one NPC walks all of it. During a session a shadow of the list is kept, with the
// entries of each NPC, the previous node of each node and the last entry of each start time. It is built when it is needed
// and thrown away when a function that is not replaced here changes the list.
//   manager: +1C current node, +20 list { compare, data, first node }, +2C +38 +44 lists of way boxes by x, y, z
//   entry: +00 start hour, +04 start minute, +30 NPC, +38 overlay; way box: +18 NPC
// =====================================================================================================
struct RNode { char* node; RNode* prev, * next; void* npc; int key; };
static const int kKeys = 25 * 60;
struct Shadow {
  bool ready = false, usable = true;
  char* man = nullptr;
  std::deque<RNode> nodes; RNode head;                  // head stands for the list itself: its "next" is the first node
  std::unordered_map<void*, std::vector<RNode*>> npcs;
  RNode* last[kKeys]; unsigned used[(kKeys + 31) / 32];
} static R;

static int KeyOf(const char* entry) {
  int h = AT(int, entry, 0), m = AT(int, entry, 4);
  return h < 0 || h > 24 || m < 0 || m > 59 ? -1 : h * 60 + m;
}
static int KeyAtOrBefore(int k) {
  if (k < 0) return -1;
  int w = k >> 5; unsigned bits = R.used[w] & (0xFFFFFFFFu >> (31 - (k & 31))); unsigned long at;
  for (;;) { if (_BitScanReverse(&at, bits)) return w * 32 + (int)at; if (--w < 0) return -1; bits = R.used[w]; }
}
static int KeyAtOrAfter(int k) {
  if (k >= kKeys) return -1;
  int w = k >> 5; unsigned bits = R.used[w] & (0xFFFFFFFFu << (k & 31)); unsigned long at;
  for (;;) { if (_BitScanForward(&at, bits)) return w * 32 + (int)at; if (++w >= (int)(sizeof(R.used) / 4)) return -1; bits = R.used[w]; }
}
static void Link(RNode* n, RNode* after) {
  n->prev = after; n->next = after->next; after->next = n; if (n->next) n->next->prev = n;
}
static RNode* AfterKey(int k) { int p = KeyAtOrBefore(k); return p < 0 ? &R.head : R.last[p]; }

static bool BuildShadow(char* man) {
  static const unsigned char sort[] = { 0x53, 0x55, 0x56, 0x8B, 0xE9, 0x57, 0xB9, 0xB4, 0x83, 0x8D, 0x00 }, less[] = { 0x8B, 0x54, 0x24, 0x04, 0x8B, 0x02, 0x56, 0x8B, 0x74, 0x24, 0x0C };
  R.ready = true; R.usable = false; R.man = man;
  R.nodes.clear(); R.npcs.clear(); memset(R.used, 0, sizeof(R.used));
  R.head = { man + 0x20, nullptr, nullptr, nullptr, -1 };
  if (AT(unsigned, man, 0x20) != 0x00774600 || memcmp((void*)0x007770E0, sort, sizeof(sort)) != 0 || memcmp((void*)0x00774600, less, sizeof(less)) != 0) return false;
  RNode* tail = &R.head;
  for (char* n = AT(char*, man, 0x28); n; n = AT(char*, n, 8)) {
    char* e = AT(char*, n, 4); int k = e ? KeyOf(e) : -1;
    if (k < 0 || k < tail->key) return false;
    R.nodes.push_back({ n, nullptr, nullptr, AT(void*, e, 0x30), k });
    RNode* r = &R.nodes.back(); Link(r, tail); tail = r;
    R.npcs[r->npc].push_back(r); R.last[k] = r; R.used[k >> 5] |= 1u << (k & 31);
  }
  S.rtnBuilds++;
  return R.usable = true;
}
static bool HaveShadow(char* man) {
  if (!Active(OPT_Routines)) return false;
  if (R.ready && (R.man != man || (R.usable && AT(char*, man, 0x28) != (R.head.next ? R.head.next->node : nullptr)))) R.ready = false;
  return R.ready ? R.usable : BuildShadow(man);
}
static void DropShadow() { R.ready = false; }

static bool SameList(const char* what) {                // verify: the shadow must describe the real list
  char* n = AT(char*, R.man, 0x28); RNode* r = R.head.next;
  while (n && r && n == r->node && AT(void*, AT(char*, n, 4), 0x30) == r->npc) { n = AT(char*, n, 8); r = r->next; }
  if (!n && !r) return true;
  if (S.rtnBad++ < 20) Diag::Log("!!! FastRoutines: list differs after %s", what);
  DropShadow();
  return false;
}

// ---------------------------------------------------------------- way boxes: only while the world is deleted, nothing is added then
struct BNode { char* node; BNode* prev, * next; };
struct Boxes {
  bool ready = false, usable = false;
  std::deque<BNode> nodes; BNode head[3];
  struct Three { BNode* n[3] = {}; };
  std::unordered_map<void*, Three> box;
  std::unordered_map<void*, std::vector<void*>> npcs;   // in the order of the x list, last one first
} static B;

static bool HaveBoxes(char* man) {
  if (!g_disposing) return false;
  if (B.ready) return B.usable;
  B.ready = true; B.usable = false; B.nodes.clear(); B.box.clear(); B.npcs.clear();
  for (int a = 0; a < 3; a++) {
    B.head[a] = { man + 0x2C + a * 12, nullptr, nullptr };
    BNode* tail = &B.head[a];
    for (char* n = AT(char*, B.head[a].node, 8); n; n = AT(char*, n, 8)) {
      B.nodes.push_back({ n, tail, nullptr }); tail->next = &B.nodes.back(); tail = tail->next;
      void* box = AT(void*, n, 4); if (!box) return false;
      BNode*& at = B.box[box].n[a]; if (at) return false;
      at = tail;
      if (a == 0) B.npcs[AT(void*, box, 0x18)].push_back(box);
    }
  }
  for (auto& b : B.box) if (!b.second.n[0] || !b.second.n[1] || !b.second.n[2]) return false;
  for (auto& n : B.npcs) std::reverse(n.second.begin(), n.second.end());
  return B.usable = true;
}
static void RemoveBox(void* npc) {                      // the first box of this NPC
  auto it = B.npcs.find(npc); if (it == B.npcs.end()) return;
  void* box = it->second.back(); it->second.pop_back(); if (it->second.empty()) B.npcs.erase(it);
  auto b = B.box.find(box);
  for (BNode* n : b->second.n) {
    AT(char*, n->prev->node, 8) = AT(char*, n->node, 8); AT(char*, n->node, 8) = nullptr;
    n->prev->next = n->next; if (n->next) n->next->prev = n->prev;
    NodeFree(n->node);
  }
  B.box.erase(b);
  EDelete(box);
}
static bool SameBoxes(const char* what) {
  for (int a = 0; a < 3; a++) {
    char* n = AT(char*, B.head[a].node, 8); BNode* b = B.head[a].next;
    while (n && b && n == b->node) { n = AT(char*, n, 8); b = b->next; }
    if (n || b) { if (S.rtnBad++ < 20) Diag::Log("!!! FastRoutines: way box list %d differs after %s", a, what); B.usable = false; return false; }
  }
  return true;
}
static void ForgetBox(void* npc) {                      // verify: the original has removed it from the real lists
  auto it = B.npcs.find(npc); if (it == B.npcs.end()) return;
  void* box = it->second.back(); it->second.pop_back(); if (it->second.empty()) B.npcs.erase(it);
  auto b = B.box.find(box);
  for (BNode* n : b->second.n) { n->prev->next = n->next; if (n->next) n->next->prev = n->prev; }
  B.box.erase(b);
}

void __fastcall RemoveWayBoxes_h(void*, void*, void*);
auto Hook_RemoveWayBoxes = HOOK(0x00776850, &RemoveWayBoxes_h);
void __fastcall RemoveWayBoxes_h(void* man, void* edx, void* npc) {
  if (!Active(OPT_Routines) || !HaveBoxes((char*)man)) { Hook_RemoveWayBoxes(man, edx, npc); return; }
  if (g_optMode[OPT_Routines] == 3) { Hook_RemoveWayBoxes(man, edx, npc); ForgetBox(npc); SameBoxes("RemoveWayBoxes"); return; }
  RemoveBox(npc);
}

// ---------------------------------------------------------------- entries
void __fastcall RtnInsert_h(void*, void*, void*, void*);
auto Hook_RtnInsert = HOOK(0x00775000, &RtnInsert_h);
void __fastcall RtnInsert_h(void* man, void* edx, void* npc, void* entry) {
  int key;
  if (!npc || !entry || !HaveShadow((char*)man)) { Hook_RtnInsert(man, edx, npc, entry); return; }
  if (AT(int, entry, 0x38) || (key = KeyOf((char*)entry)) < 0) { DropShadow(); Hook_RtnInsert(man, edx, npc, entry); return; }
  RNode* before = AfterKey(key);                        // behind all entries that start at the same time or earlier
  char* node;
  if (g_optMode[OPT_Routines] == 3) {
    Hook_RtnInsert(man, edx, npc, entry);
    node = AT(char*, before->node, 8);
    if (!node || AT(void*, node, 4) != entry) { if (S.rtnBad++ < 20) Diag::Log("!!! FastRoutines: entry at minute %d has another place", key); DropShadow(); return; }
  }
  else {
    node = NodeAlloc();
    if (!node) { DropShadow(); Hook_RtnInsert(man, edx, npc, entry); return; }
    AT(void*, entry, 0x30) = npc;
    AT(void*, node, 4) = entry; AT(char*, node, 8) = AT(char*, before->node, 8); AT(char*, before->node, 8) = node;
  }
  R.nodes.push_back({ node, nullptr, nullptr, npc, key });
  RNode* r = &R.nodes.back(); Link(r, before); R.last[key] = r; R.used[key >> 5] |= 1u << (key & 31);
  std::vector<RNode*>& own = R.npcs[npc];
  size_t at = own.size(); while (at > 0 && own[at - 1]->key > key) at--;
  own.insert(own.begin() + at, r);
  S.rtnFast++;
}

static void Forget(RNode* r) {                          // removes a node from the shadow
  if (R.last[r->key] == r) {
    if (r->prev != &R.head && r->prev->key == r->key) R.last[r->key] = r->prev; else { R.last[r->key] = nullptr; R.used[r->key >> 5] &= ~(1u << (r->key & 31)); }
  }
  r->prev->next = r->next; if (r->next) r->next->prev = r->prev;
}

static bool CurrentNode(char*& cur) {                   // first entry that has not started yet, or the first one if all have
  if (!ogame) return false;
  void* timer = ((void*(__thiscall*)(void*))0x006C2C80)(ogame);          // oCGame::GetWorldTimer
  if (!timer) return false;
  typedef int(__thiscall* LaterFn)(void*, int, int);
  static unsigned time = 0; static int from = -1;       // the same time gives the same border
  if (from < 0 || time != AT(unsigned, timer, 0)) {
    time = AT(unsigned, timer, 0);
    for (from = 0; from < kKeys && ((LaterFn)0x00781110)(timer, from / 60, from % 60); from++) {}   // oCWorldTimer::IsLater
  }
  int k = KeyAtOrAfter(from);
  RNode* r = k < 0 ? R.head.next : AfterKey(k - 1)->next;
  cur = r ? r->node : nullptr;
  return true;
}

void __fastcall RemoveRoutine_h(void*, void*, void*);
auto Hook_RemoveRoutine = HOOK(0x00775EF0, &RemoveRoutine_h);
void __fastcall RemoveRoutine_h(void* man, void* edx, void* npc) {
  if (!HaveShadow((char*)man)) { Hook_RemoveRoutine(man, edx, npc); return; }
  bool boxes = HaveBoxes((char*)man), check = g_optMode[OPT_Routines] == 3;
  auto it = R.npcs.find(npc);
  S.rtnFast++;
  if (check) {
    Hook_RemoveRoutine(man, edx, npc);
    if (it != R.npcs.end()) { for (RNode* r : it->second) Forget(r); R.npcs.erase(it); }
    if (boxes) { ForgetBox(npc); SameBoxes("RemoveRoutine"); }
    char* cur;
    if (SameList("RemoveRoutine") && CurrentNode(cur) && cur != AT(char*, man, 0x1C) && S.rtnBad++ < 20) Diag::Log("!!! FastRoutines: another current entry");
    return;
  }
  if (it != R.npcs.end()) {
    for (RNode* r : it->second) {
      char* node = r->node, * entry = AT(char*, node, 4), * next = AT(char*, node, 8), * cur = AT(char*, man, 0x1C);
      if (cur && AT(char*, cur, 4) == entry) AT(char*, man, 0x1C) = next;
      AT(char*, r->prev->node, 8) = next; AT(char*, node, 8) = nullptr;
      Forget(r);
      NodeFree(node);
      ((void(__thiscall*)(void*))0x007744A0)(entry);    // oCRtnEntry::~oCRtnEntry
      EDelete(entry);
    }
    R.npcs.erase(it);
  }
  if (boxes) RemoveBox(npc);
  else {                                                // the original with an empty list: only looks for a way box
    char* first = AT(char*, man, 0x28), * cur = AT(char*, man, 0x1C);
    AT(char*, man, 0x28) = nullptr;
    Hook_RemoveRoutine(man, edx, npc);
    AT(char*, man, 0x28) = first; AT(char*, man, 0x1C) = cur;
  }
  char* cur;
  if (CurrentNode(cur)) AT(char*, man, 0x1C) = cur;
}

// The next two only read the list and skip the entries of other NPCs: they get a list with just the entries of this one.
struct OwnList {
  char* man, * first; char nodes[64][12]; bool on;
  OwnList(void* m, void* npc) : man((char*)m), first(nullptr), on(false) {
    if (!HaveShadow(man)) return;
    auto it = R.npcs.find(npc);
    size_t n = it == R.npcs.end() ? 0 : it->second.size();
    if (n > 64) return;
    if (g_optMode[OPT_Routines] == 3) {
      size_t i = 0; bool same = true;
      for (char* x = AT(char*, man, 0x28); x; x = AT(char*, x, 8)) if (AT(void*, AT(char*, x, 4), 0x30) == npc) { same = same && i < n && it->second[i]->node == x; i++; }
      if (!same || i != n) { if (S.rtnBad++ < 20) Diag::Log("!!! FastRoutines: NPC has %u entries, remembered %u", (unsigned)i, (unsigned)n); DropShadow(); return; }
    }
    for (size_t i = 0; i < n; i++) { AT(void*, nodes[i], 0) = nullptr; AT(void*, nodes[i], 4) = AT(void*, it->second[i]->node, 4); AT(char*, nodes[i], 8) = i + 1 < n ? nodes[i + 1] : nullptr; }
    first = AT(char*, man, 0x28); on = true;
    AT(char*, man, 0x28) = n ? nodes[0] : nullptr;
    S.rtnFast++;
  }
  ~OwnList() { if (on) AT(char*, man, 0x28) = first; }
};

int __fastcall FindRoutine_h(void*, void*, void*, void*, void*);
auto Hook_FindRoutine = HOOK(0x00775580, &FindRoutine_h);
int __fastcall FindRoutine_h(void* man, void* edx, void* npc, void* now, void* next) { OwnList own(man, npc); return Hook_FindRoutine(man, edx, npc, now, next); }

void __fastcall CreateWayBoxes_h(void*, void*, void*);
auto Hook_CreateWayBoxes = HOOK(0x00776960, &CreateWayBoxes_h);
void __fastcall CreateWayBoxes_h(void* man, void* edx, void* npc) { B.ready = false; OwnList own(man, npc); Hook_CreateWayBoxes(man, edx, npc); }

// ---------------------------------------------------------------- everything else that changes the list
#define DROP1(addr, NAME) \
  void __fastcall NAME##_h(void*, void*, void*); auto Hook_##NAME = HOOK(addr, &NAME##_h); \
  void __fastcall NAME##_h(void* man, void* edx, void* a) { if (IsMainThread()) { DropShadow(); B.ready = false; } Hook_##NAME(man, edx, a); if (IsMainThread()) DropShadow(); }
DROP1(0x00775E70, RtnRemoveEntry)
DROP1(0x00776330, RtnRemoveOverlay)
DROP1(0x00776080, RtnCheckConsistency)
void __fastcall ReadRoutine_h(void*, void*, void*, void*);
auto Hook_ReadRoutine = HOOK(0x00775BD0, &ReadRoutine_h);
void __fastcall ReadRoutine_h(void* man, void* edx, void* arc, void* npc) { if (IsMainThread()) { DropShadow(); B.ready = false; } Hook_ReadRoutine(man, edx, arc, npc); if (IsMainThread()) DropShadow(); }

// =====================================================================================================
void __fastcall DisposeVobsN_h(void*, void*);
auto Hook_DisposeVobsN = HOOK(0x00780BD0, &DisposeVobsN_h);
void __fastcall DisposeVobsN_h(void* world, void* edx) {
  ListNotes_Clear();
  bool m = IsMainThread();
  if (m) { g_disposing++; g_listedReady = false; B.ready = false; }
  Hook_DisposeVobsN(world, edx);
  if (m) { g_disposing--; g_listedReady = false; B.ready = false; g_listed.clear(); }
}

void NpcOpts_SessionBegin() { DropShadow(); B.ready = false; g_listedReady = false; }

void NpcOpts_WriteStats(FILE* f) {
  fprintf(f, "     deleted NPCs left asleep: %ld, their items: %ld BAD=%ld  routines: fast=%ld shadow lists=%ld BAD=%ld\n", S.npcAsleep, S.npcItems, S.npcBad, S.rtnFast, S.rtnBuilds, S.rtnBad);
}

} // namespace Gothic_II_Addon
