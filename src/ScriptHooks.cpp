// zFastSaveLoad - FastScriptHooks: script functions that hang on functions of the engine, without the script machine.
//
// LeGo, a script library, lets scripts hook the engine. Each call of such a hook allocates 8 KB, copies the whole stack of the script
// machine there and back, and runs the script. Two hooks of Archolos are called for every item in a load:
//
//   oCItem::InitByScript                   OCITEM__INITBYSCRIPT_HOOK: "if (itm.magic > 0) { item = itm; MEM_CallByID(itm.magic); };"
//                                          11,000 times. The functions put texts together, see ItemScripts.cpp
//   oCNpcInventory::UnpackItemsInCategory  sets the variable INSIDEUNPACKITEMS at the start and clears it at both ends
//
// Here the condition is checked, and the variable set, by machine code. Only while objects are loaded or deleted, only if the script
// functions are exactly the known ones, and only if nothing else hangs on the same place. Before the scripts of the world start, the
// jumps of the scripts are put back: LeGo reads them.

#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include "Common.h"
#include "Diag.h"

namespace Gothic_II_Addon {

static unsigned g_magic = 0;
static int* g_inside = nullptr;
static void* g_full = nullptr;
static volatile long g_short = 0;

static int g_handler = -1, g_done = 0;
static bool __cdecl Function(void* item) { return ItemScripts_Function(item, *(int*)((char*)item + g_magic), g_handler); }

// 0x711D8F: ESI = the item
static __declspec(naked) void InitByScript_stub() {
  __asm {
    push eax
    mov eax, g_magic
    cmp dword ptr [esi + eax], 0
    pop eax
    jg full
    inc g_short
    // the instruction that the jump has replaced
    mov edx, dword ptr [esi + 0x164]
    push 0x00711D95
    ret
  full:
    pushad
    push esi
    call Function
    add esp, 4
    movzx eax, al
    mov g_done, eax
    popad
    cmp g_done, 0
    je script
    mov edx, dword ptr [esi + 0x164]
    push 0x00711D95
    ret
  script:
    jmp g_full
  }
}
// 0x710A20: start of the function
static __declspec(naked) void UnpackStart_stub() {
  __asm {
    push eax
    mov eax, g_inside
    mov dword ptr [eax], 1
    pop eax
    inc g_short
    mov eax, dword ptr fs:[0]
    push 0x00710A26
    ret
  }
}
// 0x710F4D and 0x710F6C: both ends
static __declspec(naked) void UnpackEnd_stub() {
  __asm {
    push eax
    mov eax, g_inside
    mov dword ptr [eax], 0
    pop eax
    add esp, 0x134
    ret
  }
}

struct Site { unsigned at; const char* function; void* stub; unsigned char original[5]; bool on; };
static Site g_sites[] = {
  { 0x00711D8F, "OCITEM__INITBYSCRIPT_HOOK", (void*)&InitByScript_stub },
  { 0x00710A20, "OCNPCINVENTORY__UNPACKITEMSINCATEGORY_START_HOOK", (void*)&UnpackStart_stub },
  { 0x00710F4D, "OCNPCINVENTORY__UNPACKITEMSINCATEGORY_END_HOOK", (void*)&UnpackEnd_stub },
  { 0x00710F6C, "OCNPCINVENTORY__UNPACKITEMSINCATEGORY_END_HOOK", (void*)&UnpackEnd_stub },
};

static zCPar_Symbol* Symbol(int i) { return i >= 0 && i < parser->symtab.table.GetNum() ? parser->symtab.table[i] : nullptr; }
static bool Named(int i, const char* name) { zCPar_Symbol* s = Symbol(i); return s && s->name.ToChar() && !strcmp(s->name.ToChar(), name); }

// is this byte code the known one? -1 = a number of the symbol table, or of a function, which other versions of the scripts may have elsewhere
static bool SameCode(const unsigned char* code, const short* known, int n) {
  for (int i = 0; i < n; i++) if (known[i] >= 0 && code[i] != known[i]) return false;
  return true;
}
#define ANY -1, -1, -1, -1
static int Number(const unsigned char* code, int at) { return *(const int*)(code + at); }

static bool KnownInitByScript(const unsigned char* c) {
  // push ESI, call _^, push itm, assign, push 0, use itm, push itm.magic, >, jump if zero, push ESI, call _^, push ITEM, assign,
  // use itm, push itm.magic, call MEM_CallByID, return
  static const short known[] = { 0x41, ANY, 0x3D, ANY, 0x43, ANY, 0x4A, 0x40, 0, 0, 0, 0, 0x50, ANY, 0x41, ANY, 0x08, 0x4C, ANY, 0x41, ANY, 0x3D, ANY, 0x43, ANY, 0x4A, 0x50, ANY, 0x41, ANY, 0x3D, ANY, 0x3C };
  if (!SameCode(c, known, (int)std::size(known))) return false;
  const int itm = Number(c, 11), magic = Number(c, 27);
  if (!Named(Number(c, 1), "ESI") || !Named(magic, "OCITEM.MAGIC") || Number(c, 22) != itm) return false;
  if (Number(c, 33) != (int)(c - parser->stack.stack) + (int)std::size(known) - 1) return false;
  zCPar_Symbol* s = Symbol(magic);
  if (s->type != zPAR_TYPE_INT || s->offset < 0x120 || s->offset > 0x340) return false;
  g_magic = s->offset;
  return true;
}
static bool KnownUnpack(const unsigned char* c, int value) {
  // push TRUE / FALSE, push INSIDEUNPACKITEMS, =, return
  static const short known[] = { 0x41, ANY, 0x41, ANY, 0x09, 0x3C };
  if (!SameCode(c, known, (int)std::size(known))) return false;
  zCPar_Symbol* constant = Symbol(Number(c, 1)), * inside = Symbol(Number(c, 6));
  if (!constant || constant->ele != 1 || constant->single_intdata != value || !Named(Number(c, 6), "INSIDEUNPACKITEMS") || inside->type != zPAR_TYPE_INT || inside->ele != 1) return false;
  g_inside = &inside->single_intdata;
  return true;
}

// the jump of LeGo, with this one function behind it
static bool OnlyThisFunction(const Site& s, int function) {
  const unsigned char* p = (const unsigned char*)s.at;
  if (*p != 0xE9) return false;
  const unsigned char* t = p + 5 + *(const int*)(p + 1);
  MEMORY_BASIC_INFORMATION m{};
  if (!VirtualQuery(t, &m, sizeof(m)) || m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
  static const unsigned char start[] = { 0x83, 0xEC, 0x08, 0x60, 0x8B, 0xC4, 0x83, 0xC0, 0x28, 0x89, 0x44, 0x24, 0x0C, 0x68, 0x00, 0x20, 0x00, 0x00, 0xE8 };
  if (memcmp(t, start, sizeof(start)) != 0 || t[0x3A] != 0x68) return false;
  // the list of functions: array, room, number
  const int* list = *(const int**)(t + 0x3B);
  return list && list[2] == 1 && ((const int*)list[0])[0] == function;
}

static void Jump(Site& s, bool on) {
  DWORD old = 0;
  if (!VirtualProtect((void*)s.at, 5, PAGE_EXECUTE_READWRITE, &old)) return;
  if (on) {
    memcpy(s.original, (void*)s.at, 5);
    *(int*)(s.at + 1) = (int)s.stub - (int)(s.at + 5);
  }
  else memcpy((void*)s.at, s.original, 5);
  VirtualProtect((void*)s.at, 5, old, &old);
  FlushInstructionCache(GetCurrentProcess(), (void*)s.at, 5);
  s.on = on;
}

void ScriptHooks_On() {
  if (!g_optOn[OPT_ScriptHooks] || !parser || SessionKind() == K_SAVE) return;
  for (Site& s : g_sites) {
    if (s.on) continue;
    const int index = parser->GetIndex(zSTRING(s.function));
    zCPar_Symbol* f = Symbol(index);
    if (!f || f->type != zPAR_TYPE_FUNC || *(unsigned char*)s.at != 0xE9) continue;
    const unsigned char* code = parser->stack.stack + f->single_intdata;
    const bool known = s.stub == &InitByScript_stub ? KnownInitByScript(code) : KnownUnpack(code, s.stub == &UnpackStart_stub ? 1 : 0);
    if (!known || !OnlyThisFunction(s, index)) {
      static bool told = false;
      if (!told) Diag::Log("FastScriptHooks: %s is not the known one (code %d), it runs as always", s.function, known);
      told = true;
      continue;
    }
    if (s.stub == &InitByScript_stub) g_handler = index;
    if (s.stub == &InitByScript_stub) g_full = (void*)(s.at + 5 + *(int*)(s.at + 1));
    Jump(s, true);
  }
}
void ScriptHooks_Off() {
  for (Site& s : g_sites) if (s.on) Jump(s, false);
  S.hooksShort += g_short;
  g_short = 0;
}
void ScriptHooks_WriteStats(FILE* f) { fprintf(f, "     script hooks without the script machine: %ld\n", S.hooksShort); }

} // namespace Gothic_II_Addon
