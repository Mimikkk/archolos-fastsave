#pragma once
#include <cstdio>
#include <string>

namespace Gothic_II_Addon {
  // Optimization switches from Gothic.ini [ZFASTSAVELOAD]: 0 = off, 1 = on, 2 = A/B (alternates per load / save),
  // 3 = on + verify against the original (slow; not for KeepResources, FastWaypoints, FastFileRead, FastFileWrite, FastInfoSort,
  // FastRayCacheList and FastWaypointLoad).
  enum OptId { OPT_Keep, OPT_KeepLevel, OPT_Waypoints, OPT_FileRead, OPT_LineRead, OPT_StringMap, OPT_FileWrite, OPT_InfoSort,
               OPT_RayCache, OPT_GroundTrace, OPT_InvLoad, OPT_LightCache, OPT_Protect, OPT_LightPolys, OPT_WayLoad, OPT_RayTree, OPT_Heap, OPT_FileExists,
               OPT_ZoneSort, OPT_Buffer, OPT_VarReset, OPT_AniSearch, OPT_Words, OPT_NpcDelete, OPT_Routines,
               OPT_BufWrite, OPT_LogSave, OPT_NameCompare, OPT_MeshLookup, OPT_SaveCopy, OPT_FireSave, OPT_BackSave, OPT_LoadCopy, OPT_Monitors, OPT_NearWaypoint,
               OPT_Skip, OPT_ClassLookup, OPT_SymbolLookup, OPT_ListRemove, OPT_Upper, OPT_KeepObjects, OPT_FirstPicture, OPT_Concat, OPT_ItemScripts, OPT_ScriptHooks, OPT_COUNT };
  extern const char* const g_optKeys[OPT_COUNT];
  extern const char g_optLetters[OPT_COUNT + 1];
  extern int  g_optMode[OPT_COUNT];        // as configured
  extern bool g_optOn[OPT_COUNT];          // effective state, recomputed at every session start

  // A session is one load / save / level change / new game.
  enum Kind { K_NONE, K_LOAD, K_SAVE, K_LEVEL, K_NEW };
  bool IsMainThread();
  bool InSession();
  Kind SessionKind();

  struct Stats {
    long fastWp;
    long readServed, readFills, seekFast, readPosBad;
    long lineFast, lineChecked, lineBad;
    long mapFast, mapRebuild, mapBad;
    long writeBuffered, writeFlushes, writeBad;
    long infoCount, infoFast; unsigned infoHash;     // dialog list after the last rebuild
    long rayFast;                                    // ray caches unlinked without walking the list
    long traceHit, traceMiss, traceBad;              // remembered static world traces
    long invFast, invSlow, invBad;                   // inventory items that skipped the world list search
    long cacheSkipped, cacheBad;                     // light cache clears that had nothing to clear
    long protectSkipped, protectBad;                 // VirtualProtect calls that change nothing
    long lightKnown, lightNew, lightBad;             // polygon sets of lights
    long wayFast, wayCount; unsigned wayHash;        // waypoint list after loading
    long treeFast, treeBad;                          // ray octrees built
    long heapServed, heapMB, heapChecked, heapBad;   // small blocks from our own allocator
    long existFast, existMiss, existBad;               // archive lookups answered from our own name list
    long zoneSorts, zoneCount, zoneBad;              // zones and sounds sorted by position
    long bufLines, bitReads, bitBad;                 // reads from archives in memory
    long varResets, varBad;                          // deleted objects removed from the script variables
    long aniFast, aniBad;                            // animations found by name
    long words, wordBad;                             // words taken from archive lines
    long npcAsleep, npcItems, npcBad;                // NPCs deleted without waking them up, items they dropped
    long rtnFast, rtnBuilds, rtnBad;                 // daily routines of single NPCs
    long bitWrites, bitWriteBad;                     // writes to archives in memory
    long logFast, logBad, lessBad;                   // log entries looked up, wrong name comparisons
    long meshFast, meshBad;                          // meshes that were already loaded
    long copySkipped, firesKept;                     // files not copied, fires not put out while saving
    long copiesLater, copyWaitUs, devicesFast;       // files copied by the worker, time the main thread waited for it
    long nearFast, nearBad;                          // nearest waypoint searches since the last session began
    long skips, skippedKB, skipBad;                  // blocks of text archives that were left out
    long functionsRun, functionsFast, functionsBad;  // functions of items
    long hooksShort;                                 // hooks of scripts
    long itemRun, itemFast, itemBad;                 // item scripts
    long concatBad;                                  // texts put together
    long upperBad;                                   // texts in capital letters
    long classFast, classBad, symbolFast, symbolBad; // classes and script symbols found by name
    long listFast, listBad;                          // items that were in no world list
    long cacheTraces, cacheLights;                   // answers about the static world read from a file
    long kept, keepCollected, keepPurged, keepSame, keepBad;   // objects of the old world that stay
    long faults;                                     // engine errors reported during the session
  };
  extern Stats S;

  // Optimizations.cpp
  void Opt_SessionBegin();
  void Opt_SessionEnd();
  void ListNotes_Clear();                  // before a world is disposed of
  void ListNotes_Add(void* world, void* vob);
  void Opt_WriteStats(FILE* f);
  // The inventory and item previews use small worlds of their own and dispose of them when they close. Such a tree has no
  // polygons, so nothing that is remembered about the real world becomes invalid. (An empty tree still has one leaf.)
  //   zCBspTree: +0C mesh, +10 polygons, +14 nodes, +20 number of leaves
  inline bool TreeHasPolygons(const void* tree) {
    const unsigned* t = (const unsigned*)tree;
    return t[0x0C / 4] || t[0x10 / 4] || t[0x14 / 4] || t[0x20 / 4];
  }

  // WorldOpts.cpp
  void WorldOpts_SessionBegin();
  void WorldOpts_WriteStats(FILE* f);

  // LoopOpts.cpp
  void LoopOpts_SessionBegin();
  void LoopOpts_WriteStats(FILE* f);
  void LoopOpts_ForgetModel(void* proto);

  // NpcOpts.cpp
  void NpcOpts_SessionBegin();
  void NpcOpts_WriteStats(FILE* f);

  // SaveOpts.cpp
  void SaveOpts_SessionBegin();
  void SaveOpts_SessionEnd();
  void SaveOpts_WriteStats(FILE* f);
  void SaveOpts_CopyBegin();
  void SaveOpts_CopyEnd();

  // BackgroundSave.cpp
  bool InClone();                          // this process is the clone that writes a save
  bool BackgroundSave_Start(int slot, void (*work)(void*), void* arg);
  bool BackgroundSave_Running();
  void BackgroundSave_Wait();
  void BackgroundSave_OnFrame();
  void BackgroundSave_SetFallback(void (*saveAgain)(int slot));

  // SaveNotice.cpp
  extern bool g_saveNotice;
  void SaveNotice_Begin();
  void SaveNotice_Done();                  // the save is complete
  void SaveNotice_Hide();
  void SaveNotice_OnFrame();

  bool SaveNotice_Polish();                // the game is installed in Polish

  // LoadNotice.cpp
  extern bool g_loadNotice;
  bool LoadNotice_Begin();                 // true = do not show the loading screen
  void LoadNotice_End();

  // LoadCopy.cpp
  void LoadCopy_Begin();
  void LoadCopy_End();
  void LoadCopy_Join();                    // before the files in "current" are opened
  void LoadCopy_JoinFor(void* file);       // zFILE that is about to be opened: only waits if it is one of the copied files
  bool LoadCopy_Collecting();
  bool LoadCopy_Take(const std::string& from, const std::string& to);
  void LoadCopy_SessionBegin();
  void LoadCopy_SessionEnd();
  void LoadCopy_WriteStats(FILE* f);

  // Stutter.cpp
  extern int g_stutterMs, g_soundCacheMB, g_soundCacheMs;
  void Stutter_OnFrame(int sessions);
  void Stutter_LogTotals();
  void SoundCache_OnFrame();

  // WorldCache.cpp, see also WorldCache.h
  extern bool g_worldCacheFile;

  // ItemScripts.cpp
  void ItemScripts_Forget();
  bool ItemScripts_Function(void* item, int function, int handler);
  void ItemScripts_WriteStats(FILE* f);

  // ScriptHooks.cpp
  void ScriptHooks_On();
  void ScriptHooks_Off();
  void ScriptHooks_WriteStats(FILE* f);

  // KeepVobs.cpp
  void Keep_Collect(void* world);          // before DisposeVobs
  void Keep_Purge();
  void Keep_Forget(void* object, void* classDef);          // an object is deleted
  void Keep_SessionEnd();
  void Keep_WorldGone();
  void Keep_WriteStats(FILE* f);

  // TextOpts.cpp
  void TextOpts_WriteStats(FILE* f);

  // Heap.cpp
  void Heap_EnterClone();
  void Heap_SessionBegin();
  void Heap_SessionEnd();

  // Fixes.cpp
  extern int g_lowMemoryMB;
  extern bool g_fixSkyCrash;
  void Fixes_OnFrame();

  // SelfTest.cpp: scripted runs, only active when the environment variable ZFSL_SELFTEST names a script
  void SelfTest_Init();
  bool SelfTest_Active();
  bool SelfTest_AtMenu();                  // true = the menu must not open, a load was requested
  void SelfTest_OnFrame();
}
