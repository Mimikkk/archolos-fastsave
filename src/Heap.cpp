// zFastSaveLoad - FastHeap: a small-block allocator for the time a load takes.
//
// A quick load allocates and frees 10 million small blocks (nearly all strings), a load from the menu 20 million. Gothic2.exe,
// SHW32, vdfs32g and most plugins get them from malloc() in MSVCR100.dll, which passes every call on to the Windows heap.
//
// While a load / save / level change runs, requests of up to 1023 bytes on the main thread are served from here. Everything
// else goes to the original functions. Blocks may be freed at any time and by any thread: free(), realloc(), _msize() and
// _expand() look up in a table whether the address is ours.
//
//  - A freed block is not written to except for its last byte, which is outside the size that was asked for. The Windows heap
//    does not touch freed blocks either; some old code reads an object once more after deleting it.
//  - _msize() returns exactly the size that was asked for: the last byte holds the difference.
//  - Freeing a block twice is noticed and ignored.
//  - FastHeap = 3 checks: freed blocks are filled and tested for writes after free, the unused end of each block is tested
//    for overruns, and blocks are reused in mixed order.
#include <Windows.h>
#include <Union/Hook.h>
#include "DevOverride.h"
#include <ZenGin/zGothicAPI.h>
#include <intrin.h>
#include <cstring>
#include "Common.h"
#include "Diag.h"

HOOKSPACE(zFastSaveLoad_Heap, GetGameVersion() == Engine_G2A && ZFSL_Active());

namespace Gothic_II_Addon {

// Plain data only: blocks are still freed while the process exits, after the destructors of this DLL have run.
static const int kClasses = 64;                         // class c: blocks of (c + 1) * 16 bytes for requests of 16c .. 16c + 15
static const unsigned kSpan = 0x10000, kChunk = 0x100000;
static unsigned char g_owner[0x10000];                  // for every 64 KB of address space: class + 1, 0 = not ours
struct Pool { char** free; int top, cap; char* next, * end; };
static Pool g_pool[kClasses];
static char* g_chunk, * g_chunkEnd;
static volatile bool g_serve = false;
static bool g_check = false, g_ready = false;
static DWORD g_thread = 0;
static SRWLOCK g_remoteLock = SRWLOCK_INIT;             // blocks freed by other threads, handed back at the next chance
static char** g_remote; static volatile int g_remoteN; static int g_remoteCap;
static unsigned g_pick = 0;

static HANDLE CrtHeap() { static HANDLE h = ((HANDLE(__cdecl*)())GetProcAddress(GetModuleHandleA("msvcr100.dll"), "_get_heap_handle"))(); return h; }
static void* Crt(const char* name) { return (void*)GetProcAddress(GetModuleHandleA("msvcr100.dll"), name); }
static __forceinline DWORD ThreadId() { return __readfsdword(0x24); }

void* __cdecl Malloc_h(size_t);
void  __cdecl Free_h(void*);
void* __cdecl Realloc_h(void*, size_t);
size_t __cdecl Msize_h(void*);
void* __cdecl Expand_h(void*, size_t);
#define CRT_HOOK(name, fn) Union::CreateHook(Crt(name), fn, Union::HookType::Hook_Detours)
static auto Hook_Malloc = CRT_HOOK("malloc", &Malloc_h);
static auto Hook_Free = CRT_HOOK("free", &Free_h);
static auto Hook_Realloc = CRT_HOOK("realloc", &Realloc_h);
static auto Hook_Msize = CRT_HOOK("_msize", &Msize_h);
static auto Hook_Expand = CRT_HOOK("_expand", &Expand_h);
static bool g_readySet = (g_ready = true);              // until here the functions below do what the originals do themselves

// ---------------------------------------------------------------- blocks
static __forceinline unsigned char& Last(char* p, int c) { return (unsigned char&)p[c * 16 + 15]; }   // 0..15 = unused bytes, more = free
static const unsigned char kFree = 0xFF, kFreeFilled = 0xDD, kTail = 0xFD;

static bool GrowList(char**& list, int& cap) {
  int n = cap ? cap * 2 : 4096;
  void* p = Hook_Realloc(list, n * sizeof(char*));      // too large for us, so this is always a block of the Windows heap
  if (!p) return false;
  list = (char**)p; cap = n;
  return true;
}

static void PushFree(char* p, int c) {
  Pool& q = g_pool[c];
  if (q.top == q.cap && !GrowList(q.free, q.cap)) return;    // out of memory: the block is lost, nothing else
  q.free[q.top++] = p;
}

static void TakeRemote() {
  if (!g_remoteN) return;
  AcquireSRWLockExclusive(&g_remoteLock);
  for (int i = 0; i < g_remoteN; i++) PushFree(g_remote[i], g_owner[(unsigned)g_remote[i] >> 16] - 1);
  g_remoteN = 0;
  ReleaseSRWLockExclusive(&g_remoteLock);
}

static __declspec(noinline) char* NewSpan(int c) {
  TakeRemote();
  Pool& q = g_pool[c];
  if (q.top) return q.free[--q.top];
  if (g_chunk == g_chunkEnd) {
    g_chunk = (char*)VirtualAlloc(nullptr, kChunk, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    g_chunkEnd = g_chunk ? g_chunk + kChunk : nullptr;
    if (!g_chunk) return nullptr;
    S.heapMB++;
  }
  char* s = g_chunk; g_chunk += kSpan;
  g_owner[(unsigned)s >> 16] = (unsigned char)(c + 1);
  unsigned size = (c + 1) * 16;
  q.next = s + size; q.end = s + kSpan / size * size;
  return s;
}

// ---------------------------------------------------------------- check mode
static void HeapBad(const char* what, char* p, int c) {
  if (S.heapBad++ < 20) Diag::Log("!!! FastHeap: %s, block %p of %d bytes: %08X %08X %08X %08X", what, p, (c + 1) * 16, ((unsigned*)p)[0], ((unsigned*)p)[1], ((unsigned*)p)[2], ((unsigned*)p)[3]);
}
static char* CheckedTake(int c) {
  Pool& q = g_pool[c];
  if (!q.top) return nullptr;
  int i = (int)((g_pick = g_pick * 1664525u + 1013904223u) >> 8) % q.top;     // mixed order: a freed block rests for a while
  char* p = q.free[i]; q.free[i] = q.free[--q.top];
  if (Last(p, c) == kFreeFilled) {
    S.heapChecked++;
    for (int k = 0; k < c * 16 + 15; k++) if ((unsigned char)p[k] != kFreeFilled) { HeapBad("written after free", p, c); break; }
  }
  return p;
}
static void CheckedFree(char* p, int c, unsigned unused) {
  for (int k = c * 16 + 15 - (int)unused; k < c * 16 + 15; k++) if ((unsigned char)p[k] != kTail) { HeapBad("written past its end", p, c); break; }
  memset(p, kFreeFilled, (c + 1) * 16);
}

// ---------------------------------------------------------------- the replaced functions
void* __cdecl Malloc_h(size_t n) {
  if (n < kClasses * 16 && g_serve && ThreadId() == g_thread) {
    int c = (int)(n >> 4);
    Pool& q = g_pool[c];
    char* p;
    if (g_check && (p = CheckedTake(c)) != nullptr) {}
    else if (q.top) p = q.free[--q.top];
    else if (q.next != q.end) { p = q.next; q.next += (c + 1) * 16; }
    else p = NewSpan(c);
    if (p) {
      unsigned unused = 15 - (n & 15);
      if (g_check) memset(p + n, kTail, unused);
      Last(p, c) = (unsigned char)unused;
      S.heapServed++;
      return p;
    }
  }
  if (!g_ready) return HeapAlloc(CrtHeap(), 0, n ? n : 1);
  return Hook_Malloc(n);
}

void __cdecl Free_h(void* block) {
  int c = g_owner[(unsigned)block >> 16];
  if (!c) {
    if (g_ready) Hook_Free(block); else if (block) HeapFree(CrtHeap(), 0, block);
    return;
  }
  char* p = (char*)block; c--;
  unsigned char unused = Last(p, c);
  if (unused > 15) {
    static volatile LONG logged = 0;
    if (InterlockedIncrement(&logged) <= 20) Diag::Log("!!! FastHeap: block %p of %d bytes freed twice (ignored)", p, (c + 1) * 16);
    return;
  }
  if (g_check) CheckedFree(p, c, unused); else Last(p, c) = kFree;
  if (ThreadId() == g_thread) { PushFree(p, c); return; }
  AcquireSRWLockExclusive(&g_remoteLock);
  if (g_remoteN < g_remoteCap || GrowList(g_remote, g_remoteCap)) g_remote[g_remoteN++] = p;
  ReleaseSRWLockExclusive(&g_remoteLock);
}

size_t __cdecl Msize_h(void* block) {
  int c = g_owner[(unsigned)block >> 16];
  if (!c) return g_ready ? Hook_Msize(block) : HeapSize(CrtHeap(), 0, block);
  return c * 16 - 1 - Last((char*)block, c - 1);
}

void* __cdecl Expand_h(void* block, size_t n) {
  int c = g_owner[(unsigned)block >> 16];
  if (!c) return g_ready ? Hook_Expand(block, n) : nullptr;
  if ((int)(n >> 4) != c - 1) return nullptr;           // cannot grow in place: a normal answer of _expand
  if (g_check) memset((char*)block + n, kTail, 15 - (n & 15));
  Last((char*)block, c - 1) = (unsigned char)(15 - (n & 15));
  return block;
}

void* __cdecl Realloc_h(void* block, size_t n) {
  if (!g_owner[(unsigned)block >> 16]) {
    if (g_ready) return Hook_Realloc(block, n);         // realloc(NULL, n) calls malloc, which comes back to us
    return block ? HeapReAlloc(CrtHeap(), 0, block, n) : HeapAlloc(CrtHeap(), 0, n ? n : 1);
  }
  if (n == 0) { Free_h(block); return nullptr; }
  if (Expand_h(block, n)) return block;
  void* fresh = Malloc_h(n);
  if (!fresh) return nullptr;
  size_t old = Msize_h(block);
  memcpy(fresh, block, old < n ? old : n);
  Free_h(block);
  return fresh;
}

// ---------------------------------------------------------------- sessions
void Heap_SessionBegin() {
  g_thread = GetCurrentThreadId();
  g_check = g_optOn[OPT_Heap] && g_optMode[OPT_Heap] == 3;
  TakeRemote();
  g_serve = g_optOn[OPT_Heap];
}
// the only thread of a cloned process has a new number
void Heap_EnterClone() { g_thread = GetCurrentThreadId(); }
void Heap_SessionEnd() { g_serve = false; g_check = false; }

} // namespace Gothic_II_Addon
