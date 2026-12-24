// zFastSaveLoad - FastItemScripts: one run of the script for each kind of item.
//
// oCItem::InitByScript runs the script of its instance for every single item: 8,500 times in a load, for a few hundred kinds. The
// script only fills the fields of C_ITEM (0x20C bytes at +120), so the fields of the first one are copied to the others.
//
// Scripts may look at variables: what was kept is thrown away at the start of every load and when the variables of the save are
// read. It is only used for an item whose fields are as they were before the first run: empty, or with the name of the kind in +124.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <intrin.h>
#include <memory>
#include <unordered_map>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_ItemScripts, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

static const int kFields = 0x120, kSize = 0x20C;
// the texts of C_ITEM: 0x14 bytes each, relative to the item
static const int kTexts[] = { 0x124, 0x138, 0x20C, 0x220, 0x234, 0x24C, 0x274, 0x288, 0x29C, 0x2B0, 0x2C4, 0x2D8, 0x2EC };

struct ItemKind {
  // numbers only: the places of texts are 0
  unsigned char before[kSize], after[kSize];
  zSTRING nameBefore;
  zSTRING texts[std::size(kTexts)];
};
// two for each instance: with and without a name before the script runs
static std::unordered_map<int, std::unique_ptr<ItemKind>> g_kinds;

// the same for the functions of FastScriptHooks, with all texts before them
struct ItemFunction : ItemKind { int function; zSTRING textsBefore[std::size(kTexts)]; };
static std::unordered_map<int, std::unique_ptr<ItemFunction>> g_functions;

void ItemScripts_Forget() { g_kinds.clear(); g_functions.clear(); }

// the numbers, and whether all texts but the name are empty
static bool Numbers(void* item, unsigned char* out) {
  memcpy(out, (char*)item + kFields, kSize);
  bool empty = true;
  for (int t : kTexts) {
    empty &= t == kTexts[0] || *(unsigned*)((char*)item + t + 0xC) == 0;
    memset(out + (t - kFields), 0, 0x14);
  }
  return empty;
}

static bool SameText(zSTRING& a, zSTRING& b) { return a.Length() == b.Length() && (!a.Length() || !memcmp(a.ToChar(), b.ToChar(), a.Length())); }

int __fastcall CreateInstance_h(void*, void*, int, void*);
static auto Hook_CreateInstance = Union::CreateHook((void*)0x00792FA0, &CreateInstance_h, Union::HookType::Hook_Detours);
int __fastcall CreateInstance_h(void* self, void* edx, int index, void* fields) {
  if ((unsigned)_ReturnAddress() != 0x00711CA0 || !g_optOn[OPT_ItemScripts] || !InSession() || !IsMainThread() || SessionKind() == K_SAVE) return Hook_CreateInstance(self, edx, index, fields);
  // the item itself: the class C_ITEM of the scripts starts at +120
  char* item = (char*)fields;
  unsigned char now[kSize];
  const bool empty = Numbers(item, now);
  zSTRING& name = *(zSTRING*)(item + kTexts[0]);
  const int key = index * 2 + (name.Length() > 0);
  auto it = g_kinds.find(key);
  const bool known = it != g_kinds.end() && empty && memcmp(now, it->second->before, kSize) == 0 && SameText(name, it->second->nameBefore);
  if (known && g_optMode[OPT_ItemScripts] != 3) {
    ItemKind& k = *it->second;
    char keep[std::size(kTexts)][0x14];
    for (size_t i = 0; i < std::size(kTexts); i++) memcpy(keep[i], item + kTexts[i], 0x14);
    memcpy(item + kFields, k.after, kSize);
    for (size_t i = 0; i < std::size(kTexts); i++) {
      memcpy(item + kTexts[i], keep[i], 0x14);
      if (k.texts[i].Length() > 0 || i == 0) *(zSTRING*)(item + kTexts[i]) = k.texts[i];
    }
    // the script variable of this instance points at the last item, as after a real run
    zCPar_Symbol* symbol = parser->symtab.table[index];
    symbol->SetOffset((int)fields);
    zCPar_Symbol::SetUseInstance(symbol);
    S.itemFast++;
    return 1;
  }
  const zSTRING nameBefore = name;
  const int result = Hook_CreateInstance(self, edx, index, fields);
  S.itemRun++;
  if (!result) return result;
  unsigned char after[kSize];
  Numbers(item, after);
  if (known) {
    ItemKind& k = *it->second;
    bool same = memcmp(after, k.after, kSize) == 0;
    for (size_t i = 0; i < std::size(kTexts); i++) {
      same &= SameText(*(zSTRING*)(item + kTexts[i]), k.texts[i]);
    }
    if (!same && S.itemBad++ < 20) {
      int at = 0;
      while (at < kSize && after[at] == k.after[at]) at++;
      Diag::Log("!!! FastItemScripts: %s differs at +%X", parser->symtab.table[index]->name.ToChar(), at + kFields);
    }
  }
  else if (empty && it == g_kinds.end()) {
    auto k = std::make_unique<ItemKind>();
    k->nameBefore = nameBefore;
    memcpy(k->before, now, kSize);
    memcpy(k->after, after, kSize);
    for (size_t i = 0; i < std::size(kTexts); i++) k->texts[i] = *(zSTRING*)(item + kTexts[i]);
    g_kinds.emplace(key, std::move(k));
  }
  return result;
}

// =====================================================================================================
// Part of FastScriptHooks: 4,400 items have a function in OCITEM.MAGIC, which OCITEM__INITBYSCRIPT_HOOK calls. Those functions put the
// texts of an item together from variables ("Restores health: 5"). One run for each instance in a load, as above.
// =====================================================================================================

// Does this function only calculate? It may read variables and call other functions of that sort, but nothing of the engine,
// which could look at the player or at the world.
static bool OnlyCalculates(int function, int depth = 0) {
  static std::unordered_map<int, bool> known;
  auto it = known.find(function);
  if (it != known.end()) return it->second;
  auto& table = parser->symtab.table;
  if (depth > 6 || function < 0 || function >= table.GetNum() || table[function]->type != zPAR_TYPE_FUNC || (table[function]->flags & zPAR_FLAG_EXTERNAL)) return false;
  // functions by the place of their code
  static std::unordered_map<int, int> byPlace;
  if (byPlace.empty()) for (int i = 0; i < table.GetNum(); i++) if (table[i]->type == zPAR_TYPE_FUNC && !(table[i]->flags & zPAR_FLAG_EXTERNAL)) byPlace.emplace(table[i]->single_intdata, i);
  const unsigned char* code = parser->stack.stack;
  int at = table[function]->single_intdata, furthest = 0;
  bool fine = true;
  while (fine && at >= 0 && at < parser->stack.stacksize - 5) {
    const int here = at;
    const unsigned char op = code[at++];
    const int number = *(const int*)(code + at);
    if (op == 61) {
      auto target = byPlace.find(number);
      const char* name = target == byPlace.end() ? nullptr : table[target->second]->name.ToChar();
      // these three are known to be harmless: they put texts together, partly with functions of the engine
      const bool text = name && (!strncmp(name, "CS", 2) && name[2] >= '2' && name[2] <= '9' && !name[3] || !strcmp(name, "I2S"));
      fine = text || (target != byPlace.end() && OnlyCalculates(target->second, depth + 1));
      at += 4;
    }
    else if (op == 62) fine = false;
    else if (op == 75 || op == 76) { if (number > furthest) furthest = number; at += 4; }
    else if (op == 64 || op == 65 || op == 67 || op == 80) at += 4;
    else if (op == 245) at += 5;
    else if (op == 60) { if (here >= furthest) break; }
    else if (op > 33 && op != 70 && op != 71 && op != 72 && op != 73 && op != 74) fine = false;
  }
  known[function] = fine;
  return fine;
}

static void RunHandler(void* item, int handler) {
  // as LeGo does it: the register as a variable, and the stack of the script machine as it was
  static zCPar_Symbol* esi = parser->GetSymbol(zSTRING("ESI"));
  int& depth = *(int*)0x00AB6118;
  static int keep[2048];
  const int before = depth, old = esi->single_intdata;
  memcpy(keep, (void*)0x00AB4118, before * 4);
  esi->single_intdata = (int)item;
  parser->CallFunc(handler);
  esi->single_intdata = old;
  memcpy((void*)0x00AB4118, keep, before * 4);
  depth = before;
}

// true = done, false = the hook of the scripts has to run
bool ItemScripts_Function(void* object, int function, int handler) {
  static bool running = false;
  if (running || !InSession() || !IsMainThread() || (unsigned)*(int*)0x00AB6118 > 2048 || !OnlyCalculates(function)) return false;
  char* item = (char*)object;
  unsigned char now[kSize], after[kSize];
  Numbers(item, now);
  auto text = [&](size_t i) -> zSTRING& { return *(zSTRING*)(item + kTexts[i]); };
  const int instance = *(int*)(item + 0x330);
  auto it = g_functions.find(instance);
  bool known = it != g_functions.end() && it->second->function == function && !memcmp(now, it->second->before, kSize);
  for (size_t i = 0; known && i < std::size(kTexts); i++) known = SameText(text(i), it->second->textsBefore[i]);
  if (known && g_optMode[OPT_ScriptHooks] != 3) {
    ItemFunction& k = *it->second;
    char keep[std::size(kTexts)][0x14];
    for (size_t i = 0; i < std::size(kTexts); i++) memcpy(keep[i], item + kTexts[i], 0x14);
    memcpy(item + kFields, k.after, kSize);
    for (size_t i = 0; i < std::size(kTexts); i++) {
      memcpy(item + kTexts[i], keep[i], 0x14);
      if (!SameText(text(i), k.texts[i])) text(i) = k.texts[i];
    }
    S.functionsFast++;
    return true;
  }
  auto k = std::make_unique<ItemFunction>();
  k->function = function;
  memcpy(k->before, now, kSize);
  for (size_t i = 0; i < std::size(kTexts); i++) k->textsBefore[i] = text(i);
  running = true;
  RunHandler(item, handler);
  running = false;
  S.functionsRun++;
  Numbers(item, after);
  memcpy(k->after, after, kSize);
  for (size_t i = 0; i < std::size(kTexts); i++) k->texts[i] = text(i);
  if (known) {
    bool same = !memcmp(after, it->second->after, kSize);
    for (size_t i = 0; i < std::size(kTexts); i++) same &= SameText(text(i), it->second->texts[i]);
    if (!same && S.functionsBad++ < 20) Diag::Log("!!! FastScriptHooks: %s gives another result", parser->symtab.table[function]->name.ToChar());
  }
  else if (it == g_functions.end()) g_functions.emplace(instance, std::move(k));
  return true;
}

void ItemScripts_WriteStats(FILE* f) {
  fprintf(f, "     functions of items: run=%ld copied=%ld BAD=%ld\n", S.functionsRun, S.functionsFast, S.functionsBad);
  fprintf(f, "     item scripts: run=%ld copied=%ld BAD=%ld\n", S.itemRun, S.itemFast, S.itemBad); }

} // namespace Gothic_II_Addon
