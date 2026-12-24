// zFastSaveLoad - replaced engine functions, part 6: text and lookups by name. A third of the time of an F12 goes into strings.
//
//  FastSkip          zCArchiverGeneric::SkipChunk      reads 72 MB of text line by line only to find the end of a block
//  FastClassLookup   zCArchiverGeneric::GetClassDefByString   takes "oCItem:zCVob" apart and searches the class, per object
//  FastSymbolLookup  zCPar_SymbolTable::GetIndex       binary search through all script symbols, comparing names
//  FastUpper         zSTRING::Upper                  one call of the C library per character
//  FastConcat        operator+ of zSTRING            copies the first text, asks for more memory and copies again
//  SetText, FindSpecial: used by FastLineRead and FastBufferRead
//
// Same rules as in Optimizations.cpp: identical results, one switch each, mode 3 compares with the original.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <emmintrin.h>
#include <intrin.h>
#include <vector>
#include <string>
#include <unordered_map>
#include <cstring>
#include "Common.h"
#include "Diag.h"
#include "Text.h"

HOOKSPACE(zFastSaveLoad_Text, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))
#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

static bool Active(OptId o) { return g_optOn[o] && InSession() && IsMainThread(); }
static const char* ZText(const void* z) { const char* s = AT(const char*, z, 8); return s ? s : ""; }
static unsigned ZLength(const void* z) { return AT(unsigned, z, 0xC); }

// =====================================================================================================
// SetText - zstring = text, without giving the old memory back and asking for new memory
//   zSTRING: +08 text, +0C length, +10 capacity; the byte before the text counts the other owners, 0 = only this one
// =====================================================================================================
void SetText(void* z, const char* s, unsigned n) {
  char* p = AT(char*, z, 8);
  if (n && p && p[-1] == 0 && AT(unsigned, z, 0x10) >= n) {
    memcpy(p, s, n);
    p[n] = 0;
    AT(unsigned, z, 0xC) = n;
    return;
  }
  static std::string copy;
  copy.assign(s, n);
  *(zSTRING*)z = copy.c_str();
}

// =====================================================================================================
// FindSpecial - the first character that ends or changes a line, 16 characters at a time
// Only aligned reads: they never touch a page that does not hold at least one byte of the text.
// =====================================================================================================
const char* FindSpecial(const char* p, bool binary) {
  const __m128i lf = _mm_set1_epi8(0x0A), zero = _mm_setzero_si128();
  const __m128i cr = _mm_set1_epi8(binary ? 0x0A : 0x0D), tab = _mm_set1_epi8(binary ? 0x0A : 0x09);
  const char* block = (const char*)((size_t)p & ~(size_t)15);
  unsigned skip = 0xFFFFFFFFu << ((size_t)p & 15);
  for (;; block += 16, skip = 0xFFFFFFFFu) {
    const __m128i v = _mm_load_si128((const __m128i*)block);
    __m128i m = _mm_or_si128(_mm_cmpeq_epi8(v, lf), _mm_cmpeq_epi8(v, zero));
    m = _mm_or_si128(m, _mm_or_si128(_mm_cmpeq_epi8(v, cr), _mm_cmpeq_epi8(v, tab)));
    const unsigned bits = (unsigned)_mm_movemask_epi8(m) & skip;
    unsigned long at;
    if (bits) { _BitScanForward(&at, bits); return block + at; }
  }
}

// =====================================================================================================
// FastSkip - zCArchiverGeneric::SkipChunk (0x00526E00, __fastcall: ecx = archiver, edx = also remove the chunk record)
// A block of a text archive starts with a line "[...]" and ends with a line "[]". To leave one out, the original reads all of
// its lines and counts. Loading a save skips the objects of the original world that way: 2.7 million lines.
// Here the raw bytes are searched. The file is then set to the closing line, which the original reads itself, so that the state
// of the archiver changes in the same way.
//   archiver: +2C file, +24 in memory, +3C binary, +4C open chunks, +B0 something was left out
// A line ends at LF, or at CR (the LF behind it is a line of its own). Tabs do not count, and a NUL ends the text of a line.
// =====================================================================================================
static const int kSkipBlock = 1 << 20;

// Returns the position of the closing line, or -1. *lines = something is in front of it
static long FindClosing(void* file, long start, bool* lines) {
  typedef long(__thiscall* ReadFn)(void*, void*, long);
  static std::vector<char> buffer;
  buffer.resize(kSkipBlock + 16);
  // what is known about the line that has just begun: 0 = nothing yet, 1 = it starts with "[", 2 = does not matter
  int state = 0, depth = 1;
  long lineAt = start, base = start;
  const __m128i lf = _mm_set1_epi8(0x0A), cr = _mm_set1_epi8(0x0D);
  for (;;) {
    // more than 4 KB at a time goes straight to the archive, past the read-ahead buffer
    long n = ((ReadFn)(*(void***)file)[0xCC / 4])(file, buffer.data(), kSkipBlock);
    if (n <= 0) return -1;
    const char* p = buffer.data(), * end = p + n;
    while (p < end) {
      if (state == 2) {
        // the rest of this line does not matter: search for its end
        while (end - p >= 16) {
          const __m128i v = _mm_loadu_si128((const __m128i*)p);
          const unsigned bits = (unsigned)_mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(v, lf), _mm_cmpeq_epi8(v, cr)));
          unsigned long at;
          if (bits) { _BitScanForward(&at, bits); p += at; break; }
          p += 16;
        }
        while (p < end && *p != 0x0A && *p != 0x0D) p++;
        if (p == end) break;
        p++;
        state = 0;
        lineAt = base + (long)(p - buffer.data());
        continue;
      }
      const char c = *p;
      if (c == 0x09) { p++; continue; }
      if (c == 0x0A || c == 0x0D) {
        // an empty line, or only "["
        if (state == 1) depth++;
        p++;
        state = 0;
        lineAt = base + (long)(p - buffer.data());
        continue;
      }
      if (state == 0) { state = c == '[' ? 1 : 2; p++; continue; }
      if (c == ']') { if (--depth == 0) { *lines = lineAt != start; return lineAt; } }
      else depth++;
      state = 2;
    }
    base += n;
  }
}

typedef long(__thiscall* PosFn)(void*);
typedef int(__thiscall* SeekFn)(void*, long);
static long FilePos(void* f) { return ((PosFn)(*(void***)f)[0xA8 / 4])(f); }
static void FileSeek(void* f, long p) { ((SeekFn)(*(void***)f)[0xAC / 4])(f, p); }

void __fastcall SkipChunk_h(void*, int);
auto Hook_SkipChunk = HOOK(0x00526E00, &SkipChunk_h);
void __fastcall SkipChunk_h(void* arc, int forget) {
  void* file = AT(void*, arc, 0x2C);
  if (!Active(OPT_Skip) || AT(int, arc, 0x4C) <= 0 || AT(int, arc, 0x3C) || AT(int, arc, 0x24) || !file) { Hook_SkipChunk(arc, forget); return; }
  const long start = FilePos(file);
  bool lines = false;
  const long at = FindClosing(file, start, &lines);
  if (at < 0) { FileSeek(file, start); Hook_SkipChunk(arc, forget); return; }
  if (g_optMode[OPT_Skip] == 3) {
    FileSeek(file, at);
    // the position behind the closing line, by the engine's own line reader
    zSTRING line;
    ((void(__fastcall*)(void*, void*))(*(void***)arc)[0x15C / 4])(arc, &line);
    const long mine = FilePos(file);
    FileSeek(file, start);
    Hook_SkipChunk(arc, forget);
    if (FilePos(file) != mine && S.skipBad++ < 20) Diag::Log("!!! FastSkip: block at %ld ends at %ld, not at %ld", start, FilePos(file), mine);
  } else {
    FileSeek(file, at);
    Hook_SkipChunk(arc, forget);
    if (lines) AT(int, arc, 0xB0) = 1;
  }
  S.skips++;
  S.skippedKB += (at - start) >> 10;
}

// =====================================================================================================
// FastUpper - zSTRING::Upper (0x0046AB00, __thiscall)
// For text in memory of its own that is plain ASCII, 16 characters at a time. Other letters depend on the code page: original.
// =====================================================================================================
static bool UpperAscii(char* p, unsigned n) {
  unsigned i = 0;
  for (; i + 16 <= n; i += 16) if (_mm_movemask_epi8(_mm_loadu_si128((const __m128i*)(p + i)))) return false;
  for (; i < n; i++) if (p[i] & 0x80) return false;
  const __m128i before = _mm_set1_epi8('a' - 1), behind = _mm_set1_epi8('z' + 1), bit = _mm_set1_epi8(0x20);
  for (i = 0; i + 16 <= n; i += 16) {
    __m128i v = _mm_loadu_si128((const __m128i*)(p + i));
    const __m128i lower = _mm_and_si128(_mm_cmpgt_epi8(v, before), _mm_cmplt_epi8(v, behind));
    _mm_storeu_si128((__m128i*)(p + i), _mm_sub_epi8(v, _mm_and_si128(lower, bit)));
  }
  for (; i < n; i++) if (p[i] >= 'a' && p[i] <= 'z') p[i] -= 0x20;
  return true;
}

void* __fastcall Upper_h(void*, void*);
auto Hook_Upper = HOOK(0x0046AB00, &Upper_h);
void* __fastcall Upper_h(void* z, void* edx) {
  char* p = AT(char*, z, 8);
  const unsigned n = ZLength(z);
  // the byte before the text: 0 or FF = this string is the only owner
  if (!g_optOn[OPT_Upper] || !n || !p || (p[-1] != 0 && p[-1] != (char)0xFF)) return Hook_Upper(z, edx);
  if (g_optMode[OPT_Upper] == 3 && IsMainThread()) {
    std::string mine(p, n);
    const bool ascii = UpperAscii(&mine[0], n);
    void* r = Hook_Upper(z, edx);
    if (ascii && (ZLength(z) != n || memcmp(ZText(z), mine.data(), n) != 0) && S.upperBad++ < 20) Diag::Log("!!! FastUpper: '%s'", mine.c_str());
    return r;
  }
  if (!UpperAscii(p, n)) return Hook_Upper(z, edx);
  p[-1] = (char)0xFF;
  return z;
}

// =====================================================================================================
// FastConcat - operator+ (0x004045C0 two zSTRINGs, 0x00404710 text + zSTRING, 0x00404880 zSTRING + text; all __cdecl)
// Names of animations, objects and files are put together all the time. Here the memory for the result is requested once, with the
// size that the original chooses in the end: length | 31, plus a counter of owners in front and a NUL behind.
// =====================================================================================================
static void* Concat(void* r, const char* a, unsigned na, const char* b, unsigned nb) {
  const unsigned n = na + nb;
  AT(unsigned, r, 0) = 0x0082E6F0;
  AT(unsigned, r, 4) = 0;
  if (!n) { AT(char*, r, 8) = nullptr; AT(unsigned, r, 0xC) = AT(unsigned, r, 0x10) = 0; return r; }
  const unsigned room = n | 31;
  // the engine's operator new: the engine will free it
  char* p = ((char*(__cdecl*)(unsigned))0x00565F50)(room + 2);
  p[0] = 0;
  memcpy(p + 1, a, na);
  memcpy(p + 1 + na, b, nb);
  p[1 + n] = 0;
  AT(char*, r, 8) = p + 1; AT(unsigned, r, 0xC) = n; AT(unsigned, r, 0x10) = room;
  return r;
}

typedef void*(__cdecl* ConcatFn)(void*, const void*, const void*);
static void* CheckConcat(ConcatFn original, void* r, const void* x, const void* y, const char* a, unsigned na, const char* b, unsigned nb) {
  std::string mine(a, na);
  mine.append(b, nb);
  original(r, x, y);
  if ((ZLength(r) != mine.size() || memcmp(ZText(r), mine.data(), mine.size()) != 0) && S.concatBad++ < 20) Diag::Log("!!! FastConcat: '%s'", mine.c_str());
  return r;
}
static bool ConcatOn() { return g_optOn[OPT_Concat]; }

void* __cdecl ConcatZZ_h(void*, const void*, const void*);
auto Hook_ConcatZZ = HOOK(0x004045C0, &ConcatZZ_h);
void* __cdecl ConcatZZ_h(void* r, const void* x, const void* y) {
  if (!ConcatOn() || !x || !y) return Hook_ConcatZZ(r, x, y);
  if (g_optMode[OPT_Concat] == 3 && IsMainThread()) return CheckConcat(Hook_ConcatZZ, r, x, y, ZText(x), ZLength(x), ZText(y), ZLength(y));
  return Concat(r, ZText(x), ZLength(x), ZText(y), ZLength(y));
}
void* __cdecl ConcatCZ_h(void*, const void*, const void*);
auto Hook_ConcatCZ = HOOK(0x00404710, &ConcatCZ_h);
void* __cdecl ConcatCZ_h(void* r, const void* x, const void* y) {
  if (!ConcatOn() || !x || !y) return Hook_ConcatCZ(r, x, y);
  const unsigned n = (unsigned)strlen((const char*)x);
  if (g_optMode[OPT_Concat] == 3 && IsMainThread()) return CheckConcat(Hook_ConcatCZ, r, x, y, (const char*)x, n, ZText(y), ZLength(y));
  return Concat(r, (const char*)x, n, ZText(y), ZLength(y));
}
void* __cdecl ConcatZC_h(void*, const void*, const void*);
auto Hook_ConcatZC = HOOK(0x00404880, &ConcatZC_h);
void* __cdecl ConcatZC_h(void* r, const void* x, const void* y) {
  if (!ConcatOn() || !x || !y) return Hook_ConcatZC(r, x, y);
  const unsigned n = (unsigned)strlen((const char*)y);
  if (g_optMode[OPT_Concat] == 3 && IsMainThread()) return CheckConcat(Hook_ConcatZC, r, x, y, ZText(x), ZLength(x), (const char*)y, n);
  return Concat(r, ZText(x), ZLength(x), (const char*)y, n);
}

// =====================================================================================================
// a small table from a text to a value
// =====================================================================================================
static unsigned HashText(const char* s, unsigned n) {
  unsigned h = n * 0x9E3779B1u;
  for (; n >= 4; s += 4, n -= 4) { h = (h ^ *(const unsigned*)s) * 0x85EBCA6Bu; h ^= h >> 15; }
  for (; n; s++, n--) h = (h ^ (unsigned char)*s) * 0x9E3779B1u;
  return h ^ h >> 13;
}

// =====================================================================================================
// FastClassLookup - zCArchiverGeneric::GetClassDefByString (0x00525BC0, __fastcall)
// There are only some dozen different texts. Classes are registered when the game starts and stay where they are.
// =====================================================================================================
struct ClassEntry { std::string name; void* def; };
static ClassEntry g_classes[256];

void* __fastcall ClassByString_h(void*, void*);
auto Hook_ClassByString = HOOK(0x00525BC0, &ClassByString_h);
void* __fastcall ClassByString_h(void* arc, void* name) {
  const unsigned n = ZLength(name);
  if (!Active(OPT_ClassLookup) || !n) return Hook_ClassByString(arc, name);
  const char* s = ZText(name);
  ClassEntry& e = g_classes[HashText(s, n) & 255];
  if (e.def && e.name.size() == n && memcmp(e.name.data(), s, n) == 0) {
    S.classFast++;
    if (g_optMode[OPT_ClassLookup] != 3) return e.def;
    void* real = Hook_ClassByString(arc, name);
    if (real != e.def && S.classBad++ < 20) Diag::Log("!!! FastClassLookup: another class for '%s'", e.name.c_str());
    return real;
  }
  void* def = Hook_ClassByString(arc, name);
  if (def) { e.name.assign(s, n); e.def = def; }
  return def;
}

// =====================================================================================================
// FastSymbolLookup - zCPar_SymbolTable::GetIndex(zSTRING const&) (0x007A3B60)
// Remembers the answers of the original. An answer is only used if the symbol still has that name.
//   table: +08 symbols, +10 count; symbol: +00 name
// =====================================================================================================
struct SymbolEntry { void* table; unsigned hash; int index; };
static SymbolEntry g_symbols[32768];
static void** const kCurrentTable = (void**)0x00AB6428;

int __fastcall SymbolIndex_h(void*, void*, void*);
auto Hook_SymbolIndex = HOOK(0x007A3B60, &SymbolIndex_h);
int __fastcall SymbolIndex_h(void* table, void* edx, void* name) {
  if (!g_optOn[OPT_SymbolLookup] || !IsMainThread()) return Hook_SymbolIndex(table, edx, name);
  const char* s = ZText(name);
  const unsigned n = ZLength(name), h = HashText(s, n);
  SymbolEntry& e = g_symbols[h & 32767];
  if (e.table == table && e.hash == h && (unsigned)e.index < AT(unsigned, table, 0x10)) {
    const void* sym = AT(void**, table, 8)[e.index];
    if (sym && ZLength(sym) == n && memcmp(ZText(sym), s, n) == 0) {
      S.symbolFast++;
      // the original also remembers the table it was called for
      if (g_optMode[OPT_SymbolLookup] != 3) { *kCurrentTable = table; return e.index; }
      int real = Hook_SymbolIndex(table, edx, name);
      if (real != e.index && S.symbolBad++ < 20) Diag::Log("!!! FastSymbolLookup: '%s' is %d, not %d", s, real, e.index);
      return real;
    }
  }
  int index = Hook_SymbolIndex(table, edx, name);
  if (index >= 0) e = { table, h, index };
  return index;
}

// =====================================================================================================
void TextOpts_WriteStats(FILE* f) {
  fprintf(f, "     blocks left out: %ld (%ld KB) BAD=%ld  class lookups: fast=%ld BAD=%ld  symbol lookups: fast=%ld BAD=%ld  upper case BAD=%ld  put together BAD=%ld\n",
          S.skips, S.skippedKB, S.skipBad, S.classFast, S.classBad, S.symbolFast, S.symbolBad, S.upperBad, S.concatBad);
}

} // namespace Gothic_II_Addon
