# Faster save/load for Archolos: porting zFastSaveLoad to Gothic II Addon

Proposal based on `gothic-fastsave` (zFastSaveLoad for Gothic I 1.08k), adapted to what Archolos
(*The Chronicles of Myrtana*, Steam app 1467450) actually does.
Every fact below was checked against the installed game on 2026-12-21.

## Status: built and measured (2026-12-21)

The plugin exists and reloads a save three to four times faster; numbers and settings are in [README.md](README.md). The plan below is kept
as written, except for corrected facts. The measurements changed the ranking:

| Item | Outcome |
|---|---|
| `FastFileRead`, `FastLineRead` | On. All 2.7 million text lines of a mainland read plus `SAVEDAT` on F12 compared with the original, 0 mismatches (the other tested worlds contain no text lines) |
| `FastStringMap` | On. The proposal was wrong here: six Archolos worlds **are** BinSafe (see below). 49,627 lookups compared in SEWERS, SILVERMINE and VOLFZACKE, 0 mismatches; ISLAND, ULRYK and ENDGAME were not tested |
| Dialog list sort | On. Same order for all 8,583 dialogs. Small gain: 45 - 58 ms down to 6 - 7 ms |
| `zCRayCache` list (item 7) | On as `FastRayCacheList`. It was the hottest function of an F12: about 0.3 s |
| New: `FastGroundTraces` | On. About 165,000 identical ray traces per F12, about 0.5 s |
| New: `FastInventoryLoad` | On. Replaces the old `FastSkipRemove` with a rule based on reference counts, about 0.2 s |
| `FastWaypoints` | Off, nothing to do: `KmLib.dll` replaces `GetWaypoint` and answers first |
| `KeepResources` | Off, about 1 % on F12, within the noise |
| `FastFileWrite` | Off, only 3 small writes per save |
| `PostLoadDelayMs` | Not built |

Archolos also replaces more of the load path than the table below says. `KmLib.dll` hooks `GetWaypoint`, the waynet's
`Unarchive` and destructor and `ClearGameState`, and patches how `SAVEDAT` is read and written.
`zParserExtender.dll` hooks `LoadGlobalVars`.

A second round, aimed at dying and loading the same save again, brought an F12 from about 3 s to 1.2 - 1.4 s. The biggest parts:

| Item | Outcome |
|---|---|
| `FastNpcDelete` | On. Deleting the old world took 0.52 - 0.65 s, now about 0.15 s: the engine loaded models for 5,724 sleeping NPCs only to delete them |
| `FastRoutines` | On. With `FastNpcDelete` it also stops reloads from getting slower: 1.58 s rose to 1.85 s over 15 loads, now level |
| `FastZoneSort`, `FastBufferRead`, `FastVarReset`, `FastAniSearch`, `FastWords` | On. Together about 0.5 s |
| `FastHeap`, `FastProtect`, `FastWaypointLoad`, `FastLightCache`, `FastLightPolys`, `FastRayTree` | On. The three candidates listed here before (allocation, page protection, waynet) are among them |
| `FastFileExists` | On. About 0.8 s of a menu load |
| Redrawing the loading bar less often | Removed. No measurable gain over 8 rounds, and the bar visibly jumped |
| `KeepResources`, measured again | Still off: 2 - 3 %, within the noise |

What is left of an F12 (about 1.2 s): items (0.16 s, mostly script calls), models and meshes (0.11 s), `zParserExtender`
reading script variables (0.09 s, third-party code), NPCs (0.07 s) and the loading bar (0.07 s). No single large item remains.

## TL;DR

- **The port is feasible.** Archolos' `System\Gothic2.exe` is byte-identical to Steam Gothic II NotR 2.6 (fix).
  It has MD5 `6706198a79022bf704412d6b72dfb45a` and is Large Address Aware.
  Every engine function the G1 plugin hooks has a G2A address in gothic-api `Gothic_II_Addon\Names.txt`.
  The one exception is `zCMesh::Load`, which only the profiler uses.
- **Don't port `FastAniInit` or `FastWorldLists`.** Archolos already ships `GothicEngineImproveLoadSpeed.dll`
  (inside `KM_Plugins.mod`), which hooks `oCAniCtrl_Human::InitAllAnis`, `InitAnimations`,
  `oCWorld::InsertInLists` and `oCWorld::Unarchive`.
- **Archolos' hot spots differ from G1's.** Four facts drive the plan:
  - `ARCHOLOS_MAINLAND.ZEN` contains **72 MB of text** (vob tree plus waynet) that is read one byte at a time.
  - `SAVEDAT.SAV` is **forced to ASCII** by `zArcholos.patch`.
  - The waynet has **about 18k waypoints**, searched through a linked list.
  - The dialog list holds **8,583 C_INFO entries**, inserted in quadratic time on load.

## What Archolos already does (don't duplicate it)

| Where | What | Consequence for the port |
|---|---|---|
| `KM_Plugins.mod` → `GothicEngineImproveLoadSpeed.dll` | Hooks `InitAllAnis`, `InitAnimations`, `InsertInLists`, `oCWorld::Unarchive` | Skip `FastAniInit` and `FastWorldLists`. Revisit only if the profiler still shows them hot. |
| `zArcholos.patch` [Force no critical sections for VDFS operations] | Zeroes the VDFS lock pointer (`0x008C34C8`) | Each 1-byte `Read` is cheaper than in G1 but still a virtual call into `vdf_fread`. Read-ahead still pays. |
| `zArcholos.patch` [Force no res thread] + SystemPack `ZNORESTHREAD=1` | No resource-loader thread | All loading is on the main thread, the same model the G1 plugin assumes. |
| `zArcholos.patch` [LowerPrecachingTime] | Post-load precache wait cut from 2500 ms (`0x008399F8`) to **500 ms** (`0x0083157C`) | Don't add zMiscUtils `PostLoadDelay=750`: it would make loads *slower* or have no effect. |
| `zArcholos.patch` [SaveSavedatASCII] | `SAVEDAT.SAV` written as ASCII (2.4 MB in the current save) | Every F12 parses 2.4 MB of text byte by byte. Keep the format and make parsing faster. |
| `Gothic.ini` `playLogoVideos=0`, [DisableSplashScreenOnStartup] | Startup already trimmed | Nothing to gain from the G1 startup tip. |

## Archolos facts that drive the ranking

| Item | Value |
|---|---|
| World save `ARCHOLOS_MAINLAND.SAV` | 21.4 MB, `zCArchiverGeneric BINARY`, **140,469 objects** |
| `SAVEDAT.SAV` | 2.4 MB, ASCII |
| `SCRPTSAVE.SAV` | 2 KB LeGo PermMem (negligible) |
| `ARCHOLOS_MAINLAND.ZEN` (KM_Worlds.mod) | 242 MB ASCII archive: 170 MB binary mesh/BSP, **67.6 MB text vob tree, 4.6 MB text waynet**, 2.68M text lines |
| Waynet | about 18k `zCWaypoint` references, 40k edges |
| Scripts (`GOTHIC.DAT`) | 22,047 instances: **8,583 C_INFO**, 5,909 C_NPC, 4,254 C_ITEM |
| VDF/MOD archives | Not compressed, so no decompression cost |
| Format of the worlds | Mainland is ASCII. **SILVERMINE, ISLAND, VOLFZACKE, SEWERS, ULRYK and ENDGAME are BinSafe**, so `FastStringMap` matters for level changes. World saves are BINARY |

G1 baseline from your own `zFastSaveLoad.log` (Edition Final):

| G1 operation | I/O calls | Note |
|---|---|---|
| Load from main menu (static `WORLD.ZEN` parsed) | 17.8M `zFILE_VDFS::Read`, 892 ms inside Read | `LoadWorldStat` alone took 1415 ms of 3513 ms |
| F12 in-game load (static world kept) | 2.0M `zFILE_VDFS::Read` | The static ZEN is **not** re-read when you stay in the same world |
| Save | 2.0M `zFILE_FILE::Write` | |

Applied to Archolos, this means:
- **Load from menu, and every level change:** about 72M+ one-byte reads of the main ZEN's text (roughly 4× G1).
- **F12 in the same world:** the 21 MB binary save plus 2.4 MB of ASCII `SAVEDAT`.

## Proposed work, in order

### Phase 0: port the profiler first (no behaviour change)

Port the call tree and sampling profiler using the mapped addresses. Main roots:

| Function | G1 | G2A |
|---|---|---|
| `oCGame::WriteSavegame` | `0x0063AD80` | `0x006C5250` |
| `oCGame::LoadSavegame` | `0x0063C2A0` | `0x006C67D0` |
| `oCGame::LoadGame` | `0x0063C070` | `0x006C65A0` |
| `oCGame::ChangeLevel` | `0x0063CD60` | `0x006C7290` |
| `oCGame::LoadWorldStat` / `LoadWorldDyn` | `0x0063F590` / `0x0063F800` | `0x006CA010` / `0x006CA280` |
| `oCGame::Render` (frame watch) / `zCMenu::Render` (startup end) | `0x0063DBE0` / `0x004D0DA0` | `0x006C86A0` / `0x004DDC20` |
| `zCParser::SaveGlobalVars` / `LoadGlobalVars` | `0x006ED5C0` / `0x006ED8C0` | `0x00796C40` / `0x00797170` |

`tools/flame.py` works unchanged with `Gothic_II_Addon\Names.txt`.
Profile four scenarios: F12 in the same world, load from the main menu, save, and a level change (Mainland → Sewers → back).
Profile them with the three new plugins installed, because that is how the game will be played.

### Phase 1: direct ports (A/B switchable, same `[ZFASTSAVELOAD]` keys as G1)

**1. `FastFileRead`, then `FastLineRead`.** Expected to be the biggest win for menu loads and level changes, and a moderate one for F12.
- **What it hooks:**

  | Function | G2A |
  |---|---|
  | `zFILE_VDFS::Read(void*,long)` | `0x0044ABF0` |
  | `Seek` | `0x00449490` |
  | `Pos` | `0x00449A50` |
  | `Read(zSTRING&)` | `0x0044AA80` |
  | `Read(char*)` | `0x0044A8D0` |
  | `Reset` | `0x00449400` |
  | `Open` ×2 | `0x00448D30`, `0x00449120` |
  | `Close` | `0x004493A0` |
  | `Size` | `0x00449410` |
  | `s_vdfsInitialized` | `0x008C34C4` |
  | `zCArchiverGeneric::RestoreStringEOL` | `0x00525300` |

- **Offsets to re-derive for G2A** (G1 values given):
  - `zFILE_VDFS`: handle `+0x29FC`, `vdfResult` `+0x2A00`, `vdfEOF` `+0x2A04`.
  - Archiver: file `+0x2C`, `binaryMode` `+0x3C`, `cbuffer` `+0x24`.
- `FastLineRead` was experimental in G1. For Archolos it matters (2.68M lines), so add a **verify mode**.
  Read each line via the fast path, seek back, read it again with the original, compare, and log any mismatch.
  Enable the fast path by default only after a clean run over all Archolos worlds and saves.

**2. `FastWaypoints`.** About 18k waypoints, against a few thousand in G1.
- Disassembly of `zCWayNet::GetWaypoint` at `0x007B0330` shows the **same algorithm and offsets** as G1:
  `wplist` at `+0x30`, node `next` at `+8`, data at `+4`, `wp->wpvob` at `+0x70`.
  It counts the list twice, then walks from the head on every probe.
- **Invalidation hooks:**

  | Function | G2A |
  |---|---|
  | `InsertWaypoint` ×3 | `0x007ACFF0`, `0x007AD100`, `0x007AD130` |
  | `DeleteWaypoint` | `0x007AD2B0` |
  | `Unarchive` | `0x007B2200` |
  | `UnarchiveOldFormat` | `0x007B16F0` |
  | `~zCWayNet` | `0x007ACDB0` |
  | string assign | `0x00402DC0` |

- Still to verify: the waypoint name fields (`+0x5C` / `+0x60` in G1).
- Keep the G1 rule: no `HasWaypoint` shortcut, and no change to `SortWpList` comparisons (it has side effects).

**3. `KeepResources`.** Applies to F12 and level changes.
- **Class defs:**

  | Class def | G2A |
  |---|---|
  | `zCTexture` | `0x0099B2F8` |
  | `zCProgMeshProto` | `0x00982B48` |
  | `zCModelMeshLib` | `0x008D8B38` |
  | `zCSoundFX` | `0x0099ADC0` |

- **Hooks:** `zCClassDef::ObjectDeleted` `0x005AAFD0`, `~zCModelPrototype` `0x00588A10`.
- **New risk: memory.** The process is 32-bit (LAA, so 4 GB) and Archolos ships 1.2 GB of textures.
  Holding the old world's resources while the new one loads raises peak memory.
  Add a guard that skips keeping when private bytes are above a threshold (e.g. 2.8 GB), and log the peak.
  Keep `KeepResourcesOnChangeLevel=0` until peaks are known.

**4. `FastFileWrite`.** Applies to saving: 21 MB of binary world plus 2.4 MB of ASCII `SAVEDAT`.
- **Hooks:**

  | Function | G2A |
  |---|---|
  | `zFILE_FILE::Write(void*,long)` | `0x00444430` |
  | `Pos` | `0x004442A0` |
  | `FlushBuffer` | `0x00443FC0` |
  | `Close` | `0x00444010` |
  | `Reset` | `0x00444260` |
  | `Append` | `0x00444270` |
  | `Eof` | `0x00444290` |
  | `Size` | `0x004438A0` |
  | `Seek` | `0x004442B0` |
  | `Write(char*)` | `0x004442D0` |
  | `Write(zSTRING)` | `0x00444410` |
  | `ReadChar` | `0x00444650` |
  | `Read(char*)` | `0x00444670` |
  | `Read(zSTRING&)` | `0x004446B0` |
  | `Read(void*,long)` | `0x004448A0` |
  | `GetStats` | `0x00443730` |

- **Check:** save the same game state with the option off and on. The files must be byte-identical apart from the date line.

### Phase 2: Archolos-specific additions

**5. Dialog list sort (`oCInfoManager` constructor, `0x007023F0`).** This is new.
- Disassembly shows a sorted linked-list insert inlined into the constructor.
  For each of the **8,583** infos it walks from the head and calls `CompareInfos` (`0x007026F0`, compares `info+0x20`)
  through the list's function pointer (`call [list+4]`).
  It inserts after every element that compares `>= 0`, which makes it a stable sort costing O(n²).
  When priorities tie or ascend (the common case), every insert walks the whole list: up to about 37M indirect calls and pointer hops per run.
  The profiler must confirm that the constructor runs on F12 (in G1 it took about 4% of a load).
- **Fix:** hook `CompareInfos`. While the constructor runs on the main thread, it returns `-1`, so every insert becomes O(1) at the head.
  After the constructor returns, reverse the list (restoring creation order) and stable-sort it once with the real `CompareInfos`.
  The result has exactly the order the original builds.
- **Check:** dump the info order to the log with the option off and on. The two must be identical.

**6. Optional `PostLoadDelayMs`.** Archolos waits 500 ms after every load, during which the precache loop in `oCGame::Render` runs.
Exposing it (e.g. 250 ms) saves a fixed amount per load. The risk is visible pop-in, or NPCs not yet settled when the screen appears.
Leave it off by default and let you judge it in-game.

**7. Smaller G1 leftovers:**
- `zCRayCache::~zCRayCache` (`0x005D3170`) unlinks linearly from a global list.
- Parsing chunk headers (`ReadChunkStart` → `PickWord`): Archolos' text vob tree makes this larger than in G1.
- Allocations in zParserExtender (bundled in `Union.vdf`).

### Not proposed

- **`FastListHints` / `FastSkipRemove`:** experimental, and they overlap with Archolos' `InsertInLists` hook.
- **Changing any file format** (binary `SAVEDAT`, re-saving ZENs as binary): Archolos chose ASCII `SAVEDAT` deliberately.
  Saves must stay loadable without the plugin, and modifying `KM_Worlds.mod` would break with every Archolos update.

## Porting approach

- **One codebase:** per-engine address tables (G1 / G2A) and one `HOOKSPACE` per engine.
  gothic-api already builds G2A (`GOTHIC_API_G2A`), and the `DllMain` engine check becomes `Engine_G1 || Engine_G2A`.
- **Settings:** `[ZFASTSAVELOAD]` in `Archolos\System\Gothic.ini`. As in G1, edit them only while the game is closed.
- **Install:** `System\Autorun\zFastSaveLoad.dll` (Archolos has no Workshop) or a `Data\zFastSaveLoad.vdf`.
  The `_dev.dll` precedence rule carries over unchanged.
- **Coexistence:** Union chains detours with Archolos' own plugin and the three installed plugins.
  The G1 rule still applies: never call `Hook::Disable()`.

## Measurement protocol

- `Profiler=1`, all options in A/B mode (`=2`), the same save slot, at least 5 runs per scenario, median reported.
- Scenarios: F12 in the same world, load from the main menu, save, level change Mainland → Sewers → Mainland.
- Each option must pass its correctness check (byte-identical saves, identical dialog order, the `FastLineRead` verify run)
  before it defaults to `1`.
