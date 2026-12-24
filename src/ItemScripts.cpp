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

void ItemScripts_Forget() { g_kinds.clear(); }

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

void ItemScripts_WriteStats(FILE* f) { fprintf(f, "     item scripts: run=%ld copied=%ld BAD=%ld\n", S.itemRun, S.itemFast, S.itemBad); }

} // namespace Gothic_II_Addon
