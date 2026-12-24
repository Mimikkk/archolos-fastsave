// zFastSaveLoad - replaced engine functions, part 3: small functions that are called very often, or with slow inner loops.
//
//  FastZoneSort      zCBBox3DSorterBase::Update        sorts all zones and sounds again, with 4 virtual calls per comparison
//  FastBufferRead    zCBuffer::ReadBits,               lines are read one byte at a time from memory,
//                    zCArchiverGeneric::RestoreStringEOL   and unaligned data one bit at a time
//  FastVarReset      zCParser::ResetWithVarReferenceList   3 calls per script variable for every deleted item and NPC
//  FastAniSearch     zCModelPrototype::SearchAniIndex  1.7 million binary searches by name per load
//  FastWords         zSTRING::PickWord                 builds its result with one append per character
//
// Same rules as in Optimizations.cpp: identical results, one switch each, mode 3 compares with the original.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <vector>
#include <string>
#include <unordered_map>
#include <cstring>
#include <cstdint>
#include "Common.h"
#include "Diag.h"
#include "Text.h"

HOOKSPACE(zFastSaveLoad_Loop, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))
#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

static bool Active(OptId o) { return g_optOn[o] && InSession() && IsMainThread(); }

// zSTRING: +00 vtable, +04 allocator, +08 text, +0C length, +10 reserved
static const char* ZText(const void* z) { const char* s = AT(const char*, z, 8); return s ? s : ""; }
static unsigned ZLength(const void* z) { return AT(unsigned, z, 0xC); }

// other plugins may have replaced a small function that is inlined here: then the original has to run
static bool Unchanged(unsigned addr, const unsigned char* code, size_t n) { return memcmp((const void*)addr, code, n) == 0; }

// =====================================================================================================
// FastZoneSort - zCBBox3DSorterBase::Update (0x0063BEF0)
// Adding or removing a zone or sound marks the sorter as unsorted, and the next Update sorts everything again on 3 axes.
// The comparison asks for the box of both objects, twice. Here every box is read once, and the same sort algorithm (the
// quick sort of the C library, so equal positions end up in the same order) runs on the numbers.
//   sorter: +10 +20 +30 { nodes, alloc, count, compare }, +40 sorted; virtual +04 GetBBox(node); node: +00 is lower end
// =====================================================================================================
struct SortKey { float at; void* node; };
static inline void Swap(SortKey* a, SortKey* b) { SortKey t = *a; *a = *b; *b = t; }

static void SortLikeCrt(SortKey* base, int count) {     // qsort of Visual C++ 6 / 7, see 0x007D0F6F
  if (count < 2) return;
  SortKey* loStack[32], * hiStack[32]; int top = 0;
  SortKey* lo = base, * hi = base + count - 1;
  for (;;) {
    bool next = false;
    if (hi - lo + 1 <= 8) {
      for (SortKey* h = hi; h > lo; h--) {
        SortKey* max = lo;
        for (SortKey* p = lo + 1; p <= h; p++) if (p->at > max->at) max = p;
        Swap(max, h);
      }
    }
    else {
      Swap(lo + (hi - lo + 1) / 2, lo);
      SortKey* l = lo, * h = hi + 1;
      for (;;) {
        do l++; while (l <= hi && !(l->at > lo->at));
        do h--; while (h > lo && !(h->at < lo->at));
        if (h < l) break;
        Swap(l, h);
      }
      Swap(lo, h);
      if ((h - lo) * 4 - 1 >= (hi - l) * 4) {           // the original compares byte distances of 4-byte elements
        if (lo + 1 < h) { loStack[top] = lo; hiStack[top++] = h - 1; }
        if (l < hi) { lo = l; next = true; }
      }
      else {
        if (l < hi) { loStack[top] = l; hiStack[top++] = hi; }
        if (lo + 1 < h) { hi = h - 1; next = true; }
      }
    }
    if (next) continue;
    if (--top < 0) return;
    lo = loStack[top]; hi = hiStack[top];
  }
}

void __fastcall ZoneUpdate_h(void*, void*, void*);
auto Hook_ZoneUpdate = HOOK(0x0063BEF0, &ZoneUpdate_h);
void __fastcall ZoneUpdate_h(void* sorter, void* edx, void* object) {
  static const unsigned char code[] = { 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x8B, 0x07 };
  static std::vector<SortKey> keys[3];                  // main thread only
  bool mine = Active(OPT_ZoneSort) && AT(int, sorter, 0x40) == 0 && Unchanged(0x0063B1B0, code, sizeof(code));
  for (int d = 0; mine && d < 3; d++) mine = AT(unsigned, sorter, 0x1C + d * 16) == 0x0063B1B0;
  if (!mine) { Hook_ZoneUpdate(sorter, edx, object); return; }
  typedef const float*(__thiscall* BoxFn)(void*, void*);
  BoxFn box = (BoxFn)(*(void***)sorter)[1];
  for (int d = 0; d < 3; d++) {
    void** nodes = AT(void**, sorter, 0x10 + d * 16); int n = AT(int, sorter, 0x18 + d * 16);
    keys[d].resize(n);
    for (int i = 0; i < n; i++) { const float* b = box(sorter, nodes[i]); keys[d][i] = { AT(int, nodes[i], 0) ? b[d] : b[d + 3], nodes[i] }; }
    SortLikeCrt(keys[d].data(), n);
    if (g_optMode[OPT_ZoneSort] != 3) for (int i = 0; i < n; i++) nodes[i] = keys[d][i].node;
  }
  S.zoneSorts++; S.zoneCount = AT(int, sorter, 0x18);
  if (g_optMode[OPT_ZoneSort] == 3) {
    ((void(__thiscall*)(void*))0x0063BD30)(sorter);     // zCBBox3DSorterBase::Sort
    for (int d = 0; d < 3; d++) {
      void** nodes = AT(void**, sorter, 0x10 + d * 16);
      for (size_t i = 0; i < keys[d].size(); i++)
        if (nodes[i] != keys[d][i].node) { if (S.zoneBad++ < 20) Diag::Log("!!! FastZoneSort: axis %d differs at %u of %u", d, (unsigned)i, (unsigned)keys[d].size()); break; }
    }
  }
  AT(int, sorter, 0x40) = 1;
  Hook_ZoneUpdate(sorter, edx, object);
}

// =====================================================================================================
// FastBufferRead - zCBuffer::ReadBits (0x00441180), and zCArchiverGeneric::RestoreStringEOL for archives in memory
// Packed objects are read from a zCBuffer. If the position is not at a whole byte, the original copies bit by bit.
//   buffer: +08 data, +0C position in bytes (rounded up), +10 position in bits
// =====================================================================================================
static void BitsTo(unsigned char* out, const unsigned char* data, unsigned pos, unsigned bits) {
  const unsigned char* in = data + (pos >> 3); unsigned shift = pos & 7, bytes = bits >> 3, rest = bits & 7;
  if (!shift) for (unsigned i = 0; i < bytes; i++) out[i] = in[i];
  else for (unsigned i = 0; i < bytes; i++) out[i] = (unsigned char)((in[i] >> shift) | (in[i + 1] << (8 - shift)));
  if (rest) {                                           // the upper bits of the last byte keep their value
    unsigned v = in[bytes] >> shift; if (shift + rest > 8) v |= in[bytes + 1] << (8 - shift);
    unsigned mask = (1u << rest) - 1;
    out[bytes] = (unsigned char)((out[bytes] & ~mask) | (v & mask));
  }
}

unsigned __fastcall ReadBits_h(void*, void*, void*, unsigned);
auto Hook_ReadBits = HOOK(0x00441180, &ReadBits_h);
unsigned __fastcall ReadBits_h(void* buf, void* edx, void* out, unsigned bits) {
  if (!Active(OPT_Buffer)) return Hook_ReadBits(buf, edx, out, bits);
  unsigned& pos = AT(unsigned, buf, 0x10); const unsigned char* data = AT(const unsigned char*, buf, 8);
  S.bitReads++;
  if (g_optMode[OPT_Buffer] == 3) {
    static std::vector<unsigned char> mine;             // main thread only
    mine.assign((unsigned char*)out, (unsigned char*)out + ((bits + 7) >> 3));
    BitsTo(mine.data(), data, pos, bits);
    unsigned r = Hook_ReadBits(buf, edx, out, bits);
    if (memcmp(mine.data(), out, mine.size()) != 0 && S.bitBad++ < 20) Diag::Log("!!! FastBufferRead: %u bits differ", bits);
    return r;
  }
  if (((pos | bits) & 7) == 0) memcpy(out, data + AT(unsigned, buf, 0xC), bits >> 3);
  else BitsTo((unsigned char*)out, data, pos, bits);
  pos += bits;
  AT(unsigned, buf, 0xC) = (pos + 7) >> 3;
  return bits;
}

// The line reader for archives in memory. Text mode: a line ends at LF (consumed) or CR (consumed, a following LF stays),
// tabs are dropped. Binary mode: ends at NUL or LF. The text is appended in pieces of 5000 characters, each up to its first NUL.
static const char* BufferLine(const char* p, bool binary, std::string& acc) {
  acc.clear();
  bool cut = false; int n = 0;                          // a NUL drops the rest of its piece
  char c = *p++;
  if (c == 0x0A || (binary && !c)) return p;
  for (;;) {
    if (!binary && c == 0x0D) return p;
    if (binary || c != 0x09) {
      if (!c) cut = true;
      if (!cut) acc += c;
      if (++n == 5000) { n = 0; cut = false; }
    }
    c = *p++;
    if (c == 0x0A || (binary && !c)) return p;
  }
}

void __fastcall ArcLine_h(void*, void*);
auto Hook_ArcLine = HOOK(0x00525300, &ArcLine_h);
void __fastcall ArcLine_h(void* arc, void* str) {
  void* buf = AT(void*, arc, 0x30);
  if (!AT(int, arc, 0x24) || !buf || !Active(OPT_Buffer) || (AT(unsigned, buf, 0x10) & 7) || AT(unsigned, buf, 0x10) >> 3 != AT(unsigned, buf, 0xC)) { Hook_ArcLine(arc, str); return; }
  static std::string acc;                               // main thread only
  const char* data = AT(const char*, buf, 8);
  const bool binary = AT(int, arc, 0x3C) != 0;
  if (g_optMode[OPT_Buffer] != 3) {
    const char* p = data + AT(unsigned, buf, 0xC);
    if (!binary) while (*p == 0x09) p++;
    const char* stop = FindSpecial(p, binary);
    if (stop - p < 5000 && (binary || *stop == 0x0A || *stop == 0x0D)) {
      SetText(str, p, (unsigned)(stop - p));
      S.bufLines++;
      const unsigned next = (unsigned)(stop + 1 - data);
      AT(unsigned, buf, 0x10) = next * 8; AT(unsigned, buf, 0xC) = next;
      return;
    }
  }
  unsigned end = (unsigned)(BufferLine(data + AT(unsigned, buf, 0xC), AT(int, arc, 0x3C) != 0, acc) - data);
  S.bufLines++;
  if (g_optMode[OPT_Buffer] == 3) {
    Hook_ArcLine(arc, str);
    if (ZLength(str) != acc.size() || memcmp(ZText(str), acc.data(), acc.size()) != 0 || AT(unsigned, buf, 0x10) != end * 8)
      if (S.bitBad++ < 20) Diag::Log("!!! FastBufferRead: line '%.100s', the original read '%.100s'", acc.c_str(), ZText(str));
    return;
  }
  *(zSTRING*)str = acc.c_str();
  AT(unsigned, buf, 0x10) = end * 8; AT(unsigned, buf, 0xC) = end;
}

// =====================================================================================================
// FastVarReset - zCParser::ResetWithVarReferenceList (0x00796BC0)
// Every deleted item and NPC is searched in all script variables of its class and removed from them.
//   parser: +10 symbol table { +08 symbols, +10 count }; list: { indices, alloc, count }
//   symbol: +1C object, +20 bits 12-15 type (7 = instance)
// =====================================================================================================
struct VarTable { const int* idx = nullptr; int n = 0; char** syms = nullptr; std::vector<void**> vars; };
static bool g_varsStale = false;
void __fastcall VarReset_h(void*, void*, void*, void*);
auto Hook_VarReset = HOOK(0x00796BC0, &VarReset_h);
void __fastcall VarReset_h(void* parser, void* edx, void* list, void* object) {
  static const unsigned char getSymbol[] = { 0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x7C }, getAdr[] = { 0x8B, 0x41, 0x1C, 0xC3 }, setAdr[] = { 0x8B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x1C };
  if (!Active(OPT_VarReset) || !Unchanged(0x007A3EE0, getSymbol, sizeof(getSymbol)) || !Unchanged(0x007A1DC0, getAdr, sizeof(getAdr)) || !Unchanged(0x007A2F20, setAdr, sizeof(setAdr))) {
    Hook_VarReset(parser, edx, list, object); return;
  }
  const int* idx = AT(const int*, list, 0); int n = AT(int, list, 8);
  char** syms = AT(char**, parser, 0x18); int count = AT(int, parser, 0x20);
  S.varResets++;
  if (g_optMode[OPT_VarReset] == 3) {
    static std::vector<unsigned> before;                // main thread only
    before.clear();
    for (int i = 0; i < n; i++) {
      char* s = idx[i] >= 0 && idx[i] < count ? syms[idx[i]] : nullptr;
      before.push_back(!s ? 0 : (AT(unsigned, s, 0x20) & 0xF000) == 0x7000 && AT(void*, s, 0x1C) == object ? 0 : AT(unsigned, s, 0x1C));
    }
    Hook_VarReset(parser, edx, list, object);
    for (int i = 0; i < n; i++) {
      char* s = idx[i] >= 0 && idx[i] < count ? syms[idx[i]] : nullptr;
      if (s && AT(unsigned, s, 0x1C) != before[i]) { if (S.varBad++ < 20) Diag::Log("!!! FastVarReset: variable %d differs", idx[i]); break; }
    }
    return;
  }
  // The addresses of the variables of every class are kept for the session: one memory access per variable instead of four.
  static std::unordered_map<void*, VarTable> tables;
  if (g_varsStale) { g_varsStale = false; tables.clear(); }
  VarTable& t = tables[list];
  if (t.idx != idx || t.n != n || t.syms != syms) {
    t.idx = idx; t.n = n; t.syms = syms;
    t.vars.clear();
    for (int i = 0; i < n; i++) {
      char* s = idx[i] >= 0 && idx[i] < count ? syms[idx[i]] : nullptr;
      if (s && (AT(unsigned, s, 0x20) & 0xF000) == 0x7000) t.vars.push_back(&AT(void*, s, 0x1C));
    }
  }
  for (void** v : t.vars) if (*v == object) *v = nullptr;
}

// =====================================================================================================
// FastAniSearch - zCModelPrototype::SearchAniIndex (0x00589FC0)
// Every human NPC looks up about 800 animations by name. A hash table per model answers that; it is built from the sorted
// list and used as long as the list has the same address and length. A hit is checked against the list, and anything
// unusual (duplicate names, unsorted list) goes to the original.
//   prototype: +48 animations, +50 count; animation: +24 name
// =====================================================================================================
struct AniTable { void** list = nullptr; int count = 0; bool usable = false; unsigned mask = 0; std::vector<std::pair<unsigned, int>> slots; };
static std::unordered_map<void*, AniTable> g_aniTables;
static void* g_aniLast = nullptr; static AniTable* g_aniLastTable = nullptr;

static unsigned HashText(const char* s, unsigned n) {
  unsigned h = 2166136261u ^ n;
  for (; n >= 4; n -= 4, s += 4) { h = (h ^ *(const unsigned*)s) * 0x9E3779B1u; h ^= h >> 15; }
  for (; n; n--, s++) h = (h ^ (unsigned char)*s) * 16777619u;
  return h ^ (h >> 13);
}
static int CompareText(const void* a, const void* b) {  // like the original: bytes first, then length
  unsigned x = ZLength(a), y = ZLength(b); int r = memcmp(ZText(a), ZText(b), x < y ? x : y);
  return r ? r : x < y ? -1 : x > y;
}
static void* AniName(void* ani) { return (char*)ani + 0x24; }

static void BuildAniTable(AniTable& t, void** list, int count) {
  t.list = list; t.count = count; t.usable = false;
  unsigned size = 16; while (size < (unsigned)count * 2) size *= 2;
  t.mask = size - 1; t.slots.assign(size, { 0, -1 });
  for (int i = 0; i < count; i++) {
    if (!list[i] || (i && CompareText(AniName(list[i - 1]), AniName(list[i])) >= 0)) return;
    unsigned h = HashText(ZText(AniName(list[i])), ZLength(AniName(list[i]))), at = h & t.mask;
    while (t.slots[at].second >= 0) at = (at + 1) & t.mask;
    t.slots[at] = { h, i };
  }
  t.usable = true;
}

void LoopOpts_ForgetModel(void* proto) {                // a model prototype is deleted
  if (g_aniTables.empty() || !IsMainThread()) return;
  g_aniTables.erase(proto); g_aniLast = nullptr;
}

int __fastcall SearchAni_h(void*, void*);
auto Hook_SearchAni = HOOK(0x00589FC0, &SearchAni_h);
int __fastcall SearchAni_h(void* proto, void* name) {
  if (!Active(OPT_AniSearch)) return Hook_SearchAni(proto, name);
  void** list = AT(void**, proto, 0x48); int count = AT(int, proto, 0x50);
  if (count < 8 || !list) return Hook_SearchAni(proto, name);
  if (proto != g_aniLast) { g_aniLastTable = &g_aniTables[proto]; g_aniLast = proto; }
  AniTable& t = *g_aniLastTable;
  if (t.list != list || t.count != count) {
    // while a model is being loaded the list grows with every search: wait until it stays the same
    bool settled = t.list == list && t.count == -count;
    if (!settled) { t.list = list; t.count = -count; t.usable = false; return Hook_SearchAni(proto, name); }
    BuildAniTable(t, list, count);
  }
  if (!t.usable) return Hook_SearchAni(proto, name);
  const char* s = ZText(name); unsigned n = ZLength(name), h = HashText(s, n);
  int found = -1;
  for (unsigned at = h & t.mask; t.slots[at].second >= 0; at = (at + 1) & t.mask)
    if (t.slots[at].first == h) {
      void* have = AniName(list[t.slots[at].second]);
      if (ZLength(have) == n && memcmp(ZText(have), s, n) == 0) { found = t.slots[at].second; break; }
    }
  S.aniFast++;
  if (g_optMode[OPT_AniSearch] == 3) {
    int real = Hook_SearchAni(proto, name);
    if (real != found) { if (S.aniBad++ < 20) Diag::Log("!!! FastAniSearch: %.60s: %d, the original found %d", s, found, real); return real; }
  }
  return found;
}

// =====================================================================================================
// FastWords - zSTRING::PickWord (0x0046AF80)
// Word number n of a text, used for every value and object header in an archive. Characters of "single" are words of their
// own, characters of "skip" separate words. The original appends the word character by character.
// =====================================================================================================
static bool PickRange(const void* self, unsigned n, const void* single, const void* skip, const char*& from, const char*& to) {
  const char* t = ZText(self); int len = AT(int, self, 0xC);
  const char* a = ZText(single), * b = ZText(skip); unsigned an = ZLength(single), bn = ZLength(skip);
  auto in = [](const char* set, unsigned cnt, char c) { for (unsigned i = 0; i < cnt; i++) if (set[i] == c) return true; return false; };
  bool word = false;
  for (int i = 0; i < len; i++) {
    char c = t[i]; bool start;
    if (in(b, bn, c)) { word = false; continue; }
    if (in(a, an, c)) { start = --n == 0; if (!start) word = false; }
    else if (!word) { word = true; start = --n == 0; }
    else continue;
    if (!start) continue;
    from = to = t + i;
    if (in(a, an, c)) { to++; return true; }
    while (*to && !in(b, bn, *to) && !in(a, an, *to)) to++;
    return true;
  }
  return false;
}

void* __fastcall PickWord_h(void*, void*, void*, unsigned, void*, void*);
auto Hook_PickWord = HOOK(0x0046AF80, &PickWord_h);
void* __fastcall PickWord_h(void* self, void* edx, void* result, unsigned n, void* single, void* skip) {
  if (!Active(OPT_Words)) return Hook_PickWord(self, edx, result, n, single, skip);
  static std::string word;                              // main thread only
  const char* from = "", * to = from;
  PickRange(self, n, single, skip, from, to);
  word.assign(from, to - from);
  S.words++;
  if (g_optMode[OPT_Words] == 3) {
    void* r = Hook_PickWord(self, edx, result, n, single, skip);
    if (ZLength(r) != word.size() || memcmp(ZText(r), word.data(), word.size()) != 0)
      if (S.wordBad++ < 20) Diag::Log("!!! FastWords: word is '%.60s', the original has '%.60s'", word.c_str(), ZText(r));
    return r;
  }
  return ((void*(__thiscall*)(void*, const char*))0x004010C0)(result, word.c_str());   // zSTRING::zSTRING(char const*)
}

// =====================================================================================================
void LoopOpts_SessionBegin() { g_varsStale = true; g_aniTables.clear(); g_aniLast = nullptr; }

void LoopOpts_WriteStats(FILE* f) {
  fprintf(f, "     zone sorts: %ld of %ld entries BAD=%ld  buffer: lines=%ld reads=%ld BAD=%ld  variable resets: %ld BAD=%ld  animation searches: %ld (%u models) BAD=%ld  words: %ld BAD=%ld\n",
          S.zoneSorts, S.zoneCount, S.zoneBad, S.bufLines, S.bitReads, S.bitBad, S.varResets, S.varBad, S.aniFast, (unsigned)g_aniTables.size(), S.aniBad, S.words, S.wordBad);
}

} // namespace Gothic_II_Addon
