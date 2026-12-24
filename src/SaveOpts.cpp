// zFastSaveLoad - replaced engine functions, part 5: work that is repeated or thrown away while saving.
//
//  FastBufferWrite   zCBuffer::WriteBits               data that does not start at a whole byte is written bit by bit
//  FastLogSave       zLocalizedLogEntries.dll          looks up every log entry among all string constants of the scripts
//  FastNameCompare   Shw32!CStringA::operator<, HasWordI   asks the C library for the locale twice per compared character
//  FastMeshLookup    zCProgMeshProto::Load             builds a file object to get the name of a mesh that is already loaded
//  FastSaveCopy      Dir_Copy (saving)                 copies 24 MB that the same save overwrites a moment later
//  FastFireSave      oCMobFire::PreSave / PostSave     puts out every fire and reads its file again to light it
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

HOOKSPACE(zFastSaveLoad_Save, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

#define HOOK(addr, fn) (Diag::NoteHook(addr), Union::CreateHook(reinterpret_cast<void*>(addr), fn, Union::HookType::Hook_Detours))
#define AT(T, p, off) (*(T*)((char*)(p) + (off)))

static bool Active(OptId o) { return g_optOn[o] && InSession() && IsMainThread(); }

// zSTRING and Union's CStringA share this part of their layout: +08 text, +0C length
static const char* ZText(const void* z) { const char* s = AT(const char*, z, 8); return s ? s : ""; }
static unsigned ZLength(const void* z) { return AT(unsigned, z, 0xC); }

// =====================================================================================================
// FastBufferWrite - zCBuffer::WriteBits (0x00440D80)
// The counterpart of FastBufferRead: after a single bit (a flag) everything behind it is unaligned, and the original then
// copies one bit per round.
//   buffer: +08 data, +0C position in bytes (rounded up), +10 position in bits, +18 capacity in bits,
//           +1C +20 highest position in bytes and bits, +27 error
// =====================================================================================================
static void BitsFrom(unsigned char* data, unsigned pos, const unsigned char* in, unsigned bits) {
  unsigned char* out = data + (pos >> 3);
  const unsigned shift = pos & 7, bytes = bits >> 3, rest = bits & 7;
  if (!shift) memcpy(out, in, bytes);
  else {
    const unsigned low = (1u << shift) - 1;
    unsigned carry = out[0] & low;
    for (unsigned i = 0; i < bytes; i++) {
      unsigned v = carry | ((unsigned)in[i] << shift);
      out[i] = (unsigned char)v;
      carry = v >> 8;
    }
    if (bytes) out[bytes] = (unsigned char)((out[bytes] & ~low) | carry);
  }
  for (unsigned i = 0; i < rest; i++) {
    unsigned at = shift + i;
    unsigned char& b = out[bytes + (at >> 3)];
    const unsigned char bit = (unsigned char)(1u << (at & 7));
    b = (in[bytes] >> i) & 1 ? (unsigned char)(b | bit) : (unsigned char)(b & ~bit);
  }
}

unsigned __fastcall WriteBits_h(void*, void*, const void*, unsigned);
auto Hook_WriteBits = HOOK(0x00440D80, &WriteBits_h);
unsigned __fastcall WriteBits_h(void* buf, void* edx, const void* in, unsigned bits) {
  unsigned& pos = AT(unsigned, buf, 0x10);
  // growing the buffer and the error state stay with the original
  if (!Active(OPT_BufWrite) || AT(bool, buf, 0x27) || pos + bits > AT(unsigned, buf, 0x18)) return Hook_WriteBits(buf, edx, in, bits);
  S.bitWrites++;
  unsigned char* data = AT(unsigned char*, buf, 8);
  if (g_optMode[OPT_BufWrite] == 3) {
    static std::vector<unsigned char> mine;
    const unsigned first = pos >> 3, start = pos, end = (pos + bits + 7) >> 3;
    mine.assign(data + first, data + end);
    mine.push_back(0);
    BitsFrom(mine.data(), start & 7, (const unsigned char*)in, bits);
    unsigned r = Hook_WriteBits(buf, edx, in, bits);
    if (r != bits || pos != start + bits || memcmp(mine.data(), data + first, end - first) != 0)
      if (S.bitWriteBad++ < 20) Diag::Log("!!! FastBufferWrite: %u bits at %u differ", bits, start);
    return r;
  }
  BitsFrom(data, pos, (const unsigned char*)in, bits);
  pos += bits;
  const unsigned bytes = (pos + 7) >> 3;
  AT(unsigned, buf, 0x0C) = bytes;
  if (pos >= AT(unsigned, buf, 0x20)) { AT(unsigned, buf, 0x20) = pos; AT(unsigned, buf, 0x1C) = bytes; }
  return bits;
}

// =====================================================================================================
// FastNameCompare - Shw32!CStringA::operator<
// zParserExtender keeps the script variables of a save in sorted maps. Every step compares two names, and every character
// calls toupper twice, which looks up the locale of the thread each time. The answers are kept in a table.
// =====================================================================================================
static unsigned char g_upper[256];
static bool g_upperReady = false;

static void FillUpper() {
  auto up = (int(__cdecl*)(int))GetProcAddress(GetModuleHandleA("msvcr100.dll"), "toupper");
  if (!up) return;
  for (int c = 0; c < 256; c++) g_upper[c] = (unsigned char)up((signed char)c);
  g_upperReady = true;
}

int __fastcall Less_h(void*, void*, void*);
static auto Hook_Less = Union::CreateHook((void*)GetProcAddress(GetModuleHandleA("shw32.dll"), "??MCStringA@Common@@QBE_NABV01@@Z"), &Less_h, Union::HookType::Hook_Detours);
int __fastcall Less_h(void* a, void* edx, void* b) {
  if (!g_upperReady || !g_optOn[OPT_NameCompare]) return Hook_Less(a, edx, b);
  const unsigned la = ZLength(a), lb = ZLength(b), n = la < lb ? la : lb;
  const unsigned char* x = AT(const unsigned char*, a, 8), * y = AT(const unsigned char*, b, 8);
  int r = la < lb;
  for (unsigned i = 0; i < n; i++) {
    const unsigned char cx = g_upper[x[i]], cy = g_upper[y[i]];
    if (cx != cy) { r = cx < cy; break; }
  }
  if (g_optMode[OPT_NameCompare] == 3 && IsMainThread()) {
    int real = Hook_Less(a, edx, b) & 0xFF;
    if (real != r && S.lessBad++ < 20) Diag::Log("!!! FastNameCompare: '%s' < '%s'", ZText(a), ZText(b));
    r = real;
  }
  return r;
}

// Shw32!CStringA::HasWordI: how often a text contains another one, in capital or small letters. zUtilities and ItemMap ask that
// for the name of every object after a load: 0.1 s before the first picture.
int __fastcall HasWord_h(void*, void*, void*);
static auto Hook_HasWord = Union::CreateHook((void*)GetProcAddress(GetModuleHandleA("shw32.dll"), "?HasWordI@CStringA@Common@@QBEIABV12@@Z"), &HasWord_h, Union::HookType::Hook_Detours);
int __fastcall HasWord_h(void* text, void* edx, void* word) {
  if (!g_upperReady || !g_optOn[OPT_NameCompare]) return Hook_HasWord(text, edx, word);
  const unsigned n = ZLength(text), w = ZLength(word);
  const unsigned char* t = AT(const unsigned char*, text, 8), * p = AT(const unsigned char*, word, 8);
  int count = 0;
  if (n && w && w <= n) {
    const unsigned char first = g_upper[p[0]];
    for (unsigned i = 0; i + w <= n;) {
      unsigned k = 0;
      if (g_upper[t[i]] == first) for (k = 1; k < w && g_upper[t[i + k]] == g_upper[p[k]];) k++;
      if (k == w) { count++; i += w; } else i++;
    }
  }
  if (g_optMode[OPT_NameCompare] == 3 && IsMainThread()) {
    const int real = Hook_HasWord(text, edx, word);
    if (real != count && S.lessBad++ < 20) Diag::Log("!!! FastNameCompare: '%s' in '%s': %d, not %d", ZText(word), ZText(text), real, count);
    return real;
  }
  return count;
}

// =====================================================================================================
// FastLogSave - zLocalizedLogEntries.dll + 14C0
// The plugin of Archolos stores a log entry as the name of the script constant with that text. To find it, it copies and
// compares the text of every string constant, for every entry. The time grows with the player's log. Here the constants are
// sorted into groups once per save, and only the group of an entry is compared, with the same comparison and in the same order.
// Only used if the code of the function is the one that was analysed.
// =====================================================================================================
typedef void* (__stdcall* FindEntryFn)(void* text, void* unused);
static Union::Hook<FindEntryFn>* g_findEntry = nullptr;
static char* g_logPlugin = nullptr;
static std::unordered_map<unsigned, std::vector<void*>> g_constants;
static bool g_constantsReady = false;

// equal for all texts that _mbsicmp may call equal: letters outside ASCII all count as the same
static unsigned FoldHash(const char* s) {
  unsigned h = 2166136261u;
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c >= 0x80) c = 0x80;
    else if (c >= 'A' && c <= 'Z') c += 32;
    h = (h ^ c) * 16777619u;
  }
  return h;
}

static void* const kSymbolCount = (void*)0x007A44E0, * const kSymbolAt = (void*)0x007A3EE0;
static void* const kHasFlag = (void*)0x007A1D80, * const kGetText = (void*)0x007A2040;
typedef unsigned(__thiscall* CompareFn)(const void*, const char*);

static void SymbolText(void* sym, zSTRING& out) { ((void(__thiscall*)(void*, void*, int))kGetText)(sym, &out, 0); }

static void ReadConstants(void* table) {
  g_constants.clear();
  zSTRING text;
  const unsigned n = ((unsigned(__thiscall*)(void*))kSymbolCount)(table);
  for (unsigned i = 0; i < n; i++) {
    void* sym = ((void* (__thiscall*)(void*, unsigned))kSymbolAt)(table, i);
    if ((AT(unsigned, sym, 0x20) & 0xF000) != 0x3000 || !((int(__thiscall*)(void*, int))kHasFlag)(sym, 1)) continue;
    SymbolText(sym, text);
    g_constants[FoldHash(ZText(&text))].push_back(sym);
  }
  g_constantsReady = true;
}

void* __stdcall FindEntry_h(void* text, void* unused) {
  static CompareFn compare = (CompareFn)GetProcAddress(GetModuleHandleA("shw32.dll"), "?CompareI@CStringA@Common@@QBEIPBD@Z");
  if (!Active(OPT_LogSave) || !compare) return (*g_findEntry)(text, unused);
  void* parser = AT(void*, g_logPlugin, 0x258B8);
  if (!g_constantsReady) ReadConstants((char*)parser + 0x10);
  void* found = nullptr;
  auto it = g_constants.find(FoldHash(ZText(text)));
  if (it != g_constants.end()) {
    zSTRING value;
    for (void* sym : it->second) {
      SymbolText(sym, value);
      if (compare(text, ZText(&value))) { found = sym; break; }
    }
  }
  S.logFast++;
  if (g_optMode[OPT_LogSave] == 3) {
    void* real = (*g_findEntry)(text, unused);
    if (real != found && S.logBad++ < 20) Diag::Log("!!! FastLogSave: another constant for '%.80s'", ZText(text));
    return real;
  }
  return found;
}

// The plugin is loaded after us: look for it at the first session.
static void HookLogPlugin() {
  static bool tried = false;
  if (tried) return;
  tried = true;
  char* base = (char*)GetModuleHandleA("ZLOCALIZEDLOGENTRIES.DLL");
  if (!base) return;
  static const unsigned char head[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68 };
  static const unsigned char loop[] = { 0x8B, 0xF8, 0x8B, 0x47, 0x20, 0x25, 0x00, 0xF0, 0x00, 0x00, 0x3D, 0x00, 0x30, 0x00, 0x00 };
  auto dos = (IMAGE_DOS_HEADER*)base; auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
  if (nt->OptionalHeader.SizeOfImage < 0x258BC || memcmp(base + 0x14C0, head, sizeof(head)) || memcmp(base + 0x1558, loop, sizeof(loop))) {
    Diag::Log("FastLogSave: unknown version of zLocalizedLogEntries.dll, not used");
    return;
  }
  g_logPlugin = base;
  g_findEntry = new Union::Hook<FindEntryFn>(Union::CreateHook((void*)(base + 0x14C0), (FindEntryFn)&FindEntry_h, Union::HookType::Hook_Detours));
}

// =====================================================================================================
// FastMeshLookup - zCProgMeshProto::Load (0x005C7180, __cdecl)
// To look up "NW_CHEST.3DS" among the loaded meshes, the original takes the name apart and puts it together again with a zPATH,
// which creates a whole file object. For a plain ASCII name with one dot the result is the name in capital letters.
// =====================================================================================================
static bool PlainName(const char* s) {
  int dots = 0;
  const char* first = s;
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c <= 0x20 || c >= 0x80 || c == '\\' || c == '/' || c == ':') return false;
    if (c == '.' && (s == first || ++dots > 1 || !s[1])) return false;
  }
  return dots == 1;
}

void* __cdecl MeshLoad_h(void*);
auto Hook_MeshLoad = HOOK(0x005C7180, &MeshLoad_h);
void* __cdecl MeshLoad_h(void* name) {
  if (!Active(OPT_MeshLookup) || !name || !PlainName(ZText(name))) return Hook_MeshLoad(name);
  static zSTRING key;
  key = ZText(name);
  key.Upper();
  typedef void* (__thiscall* SearchFn)(void*, const void*);
  // zCClassDef::SearchHashTable of zCProgMeshProto
  void* found = ((SearchFn)0x005AADE0)((void*)0x00982B48, &key);
  if (!found) return Hook_MeshLoad(name);
  S.meshFast++;
  if (g_optMode[OPT_MeshLookup] == 3) {
    void* real = Hook_MeshLoad(name);
    if (real != found && S.meshBad++ < 20) Diag::Log("!!! FastMeshLookup: another mesh for %s", ZText(name));
    return real;
  }
  // the caller gets a reference, like from the original
  AT(int, found, 4)++;
  return found;
}

// =====================================================================================================
// FastSaveCopy - zFILE_FILE::FileCopy (0x004476D0) while oCSavegameManager::CopyFromCurrent runs
// A save starts with a copy of the folder "current". Two of its files are written again right after that: the world the player
// is in and SAVEDAT.SAV. The other files (other worlds, files of plugins) are copied as before.
// =====================================================================================================
struct StringByValue { char raw[sizeof(zSTRING)]; };
static bool g_copying = false;
static std::vector<std::string> g_skipped;

static bool WrittenLater(const char* path) {
  const char* name = strrchr(path, '\\');
  name = name ? name + 1 : path;
  if (_stricmp(name, "SAVEDAT.SAV") == 0) return true;
  if (!ogame || !ogame->GetGameWorld()) return false;
  std::string world = ZText(&((oCWorld*)ogame->GetGameWorld())->worldName);
  return !world.empty() && _stricmp(name, (world + ".SAV").c_str()) == 0;
}

int __fastcall FileCopy_h(void*, void*, StringByValue, int);
auto Hook_FileCopy = HOOK(0x004476D0, &FileCopy_h);
int __fastcall FileCopy_h(void* file, void* edx, StringByValue target, int overwrite) {
  if (LoadCopy_Collecting()) {
    // the full Windows paths of both files
    zFILE_FILE to(*(const zSTRING*)&target);
    zSTRING source = ((zFILE_FILE*)file)->GetFullPath(), goal = to.GetFullPath();
    std::string from = ZText(&source), into = ZText(&goal);
    if (!LoadCopy_Take(from, into)) return Hook_FileCopy(file, edx, target, overwrite);
    ((void(__thiscall*)(void*))0x00401160)(&target);
    return 1;
  }
  if (!g_copying || !Active(OPT_SaveCopy) || !WrittenLater(ZText(&target))) return Hook_FileCopy(file, edx, target, overwrite);
  g_skipped.push_back(ZText(&target));
  S.copySkipped++;
  // the called function owns its argument
  ((void(__thiscall*)(void*))0x00401160)(&target);
  return 1;
}

void SaveOpts_CopyBegin() { g_copying = InSession(); }
void SaveOpts_CopyEnd() { g_copying = false; }

// =====================================================================================================
// FastFireSave - oCMobFire::PreSave (0x00722C00) and PostSave (0x00722D40)
// The flames below a burning fire must not be saved. The original deletes them and creates them again from a small world file,
// 141 times per save in the harbour. The archiver leaves out everything below an object with "dontWriteIntoArchive".
// The functions are called through the table of virtual functions, and that is where they are replaced: a script of Archolos
// writes to the first byte of PreSave when a world starts. A level change calls PreSave as well, but then it deletes the world
// and never calls PostSave: only real saves are handled here.
//   fire: +1F4 burning, +1FC was burning, +25C flames; object: +B8 world, +114 bit 4 dontWriteIntoArchive
// =====================================================================================================
static std::unordered_map<void*, void*> g_fires;

static void** const kFireTable = (void**)0x0083D19C;
static void* const kFirePre = (void*)0x00722C00, * const kFirePost = (void*)0x00722D40;
// both functions start with "push esi"; anything else means that they were switched off or replaced
static bool FireCodeUnchanged() { return *(unsigned char*)kFirePre == 0x56 && *(unsigned char*)kFirePost == 0x56; }

void __fastcall FirePre_h(void* fire, void* edx) {
  void* flames = AT(void*, fire, 0x25C);
  if (Active(OPT_FireSave) && SessionKind() == K_SAVE && FireCodeUnchanged() && flames && AT(void*, flames, 0xB8) && AT(int, fire, 0x1F4) == 1 && !(AT(unsigned char, flames, 0x114) & 0x10)) {
    AT(unsigned char, flames, 0x114) |= 0x10;
    g_fires[fire] = flames;
    S.firesKept++;
    return;
  }
  ((void(__fastcall*)(void*, void*))kFirePre)(fire, edx);
}

void __fastcall FirePost_h(void* fire, void* edx) {
  auto it = g_fires.find(fire);
  if (it == g_fires.end()) { ((void(__fastcall*)(void*, void*))kFirePost)(fire, edx); return; }
  AT(unsigned char, it->second, 0x114) &= ~0x10;
  AT(int, fire, 0x1FC) = 1;
  g_fires.erase(it);
}

static void HookFires() {
  void** pre = kFireTable + 0x120 / 4, ** post = kFireTable + 0x124 / 4;
  if (*pre != kFirePre || *post != kFirePost) return;
  DWORD old;
  if (!VirtualProtect(pre, 8, PAGE_READWRITE, &old)) return;
  *pre = (void*)&FirePre_h;
  *post = (void*)&FirePost_h;
  VirtualProtect(pre, 8, old, &old);
}

// Scripts of the game patch single bytes of engine functions while a world starts. That would break a hook at the same place.
static void CheckHooks() {
  static bool reported = false;
  for (unsigned a : { 0x00440D80u, 0x005C7180u, 0x004476D0u, 0x00526E00u, 0x00525BC0u, 0x007A3B60u, 0x00526DF0u, 0x0077FE30u })
    if (*(unsigned char*)a != 0xE9 && !reported) { reported = true; Diag::Log("!!! the hook at %08X was overwritten by someone else", a); }
}

// =====================================================================================================
void SaveOpts_SessionBegin() {
  FillUpper();
  HookLogPlugin();
  HookFires();
  CheckHooks();
  g_constantsReady = false;
  g_skipped.clear();
}

void SaveOpts_SessionEnd() {
  std::unordered_map<unsigned, std::vector<void*>>().swap(g_constants);
  g_constantsReady = false;
  for (auto& kv : g_fires) AT(unsigned char, kv.second, 0x114) &= ~0x10;
  if (!g_fires.empty()) { Diag::Log("!!! FastFireSave: %u fires were not handled after the save", (unsigned)g_fires.size()); g_fires.clear(); }
}

void SaveOpts_WriteStats(FILE* f) {
  fprintf(f, "     buffer writes: %ld BAD=%ld  log entries: fast=%ld BAD=%ld  name compares BAD=%ld  meshes known: %ld BAD=%ld  copies skipped: %ld  fires kept: %ld\n",
          S.bitWrites, S.bitWriteBad, S.logFast, S.logBad, S.lessBad, S.meshFast, S.meshBad, S.copySkipped, S.firesKept);
}

} // namespace Gothic_II_Addon
