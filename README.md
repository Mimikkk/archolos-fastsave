# gothic-union-fastsave

Also on [Nexus Mods](https://www.nexusmods.com/gothic2/mods/193).

Union plugin for *The Chronicles of Myrtana: Archolos*, *Gothic II: Night of the Raven* and *Gothic I*: faster loading and saving.
This repository also has a script that sets up some useful plugins for Archolos.

[![Loading without the plugin (left) and with it (right)](docs/demo.webp)](docs/demo.mp4)

Archolos without the plugin on the left, with it on the right, in real time: load from the menu 10.0 s → 2.3 s, reload (F12) 7.5 s → 1.6 s,
entering the sewers 3.3 s → 0.9 s. Version 1.5.0 on a laptop (i5-12500H) while the screen was recorded. Click for the video with sound.

- **zFastSaveLoad** (`src/`): Union plugin that makes reloading a save three to four times faster, with a log, metrics and crash reports. See below.
- [PROPOSAL.md](PROPOSAL.md): the plan it was built from, and what the measurements changed about it.
- [tools/install-plugins.ps1](tools/install-plugins.ps1): installs and configures the Union plugins below.

## zFastSaveLoad

It works with three games:

| Game | File | |
|---|---|---|
| *The Chronicles of Myrtana: Archolos* | `zFastSaveLoad-<version>-Gothic2-Archolos.zip` | what it was made and measured for; the tables below are about it |
| *Gothic II: Night of the Raven* (2.6) | the same file | loads, saves, level changes and dying were compared with the original without a difference. The gain was not measured |
| *Gothic I* (1.08k_mod) | `zFastSaveLoad-<version>-Gothic1.zip` | an older and smaller plugin (`src/gothic1`), before in the repository [gothic-fastsave](https://github.com/Mimikkk/gothic-fastsave), with its own [settings and results](https://github.com/Mimikkk/gothic-fastsave#readme) (in Polish) |

Gothic I and II need [Union](https://worldofplayers.ru/threads/40376/) installed first, Archolos already has it. The file goes to `System\Autorun\` in the
folder of the game. For Gothic I build with CMake and `-DENGINE=G1`, in a folder of its own.

### Install

Download the package for your game from the [latest release](https://github.com/Mimikkk/gothic-union-fastsave/releases/latest), close the game and unpack it into the folder of the game. The file ends up at
`System\Autorun\zFastSaveLoad.dll`.

To build it yourself for Archolos instead (about a minute), you need:
- **The Chronicles of Myrtana: Archolos** from Steam. It already contains Union, which loads the plugin.
- **Git**
- **Visual Studio 2022** (Community or just the Build Tools) with the workload *Desktop development with C++*, which includes CMake and Ninja.

Close the game, then run in PowerShell:

```powershell
git clone --recurse-submodules https://github.com/Mimikkk/gothic-union-fastsave.git
cd gothic-union-fastsave
powershell -ExecutionPolicy Bypass -File tools\dev.ps1
```

This builds `build\zFastSaveLoad.dll` and copies it to `System\Autorun\` in the game folder. Visual Studio is
found automatically. If Steam is not in its default folder, change `$Archolos` in `tools\common.ps1` first.

- **Check that it works:** start the game and load a save. `System\zFastSaveLoad\zFastSaveLoad.log` then has an entry for that load.
- **Update:** replace the DLL with the one from the new release, or `git pull --recurse-submodules`, then run `tools\dev.ps1` again.
- **Uninstall:** run `tools\dev.ps1 -Remove`, or delete the DLL. The plugin does not change the save format.

### Results

All numbers are from Archolos. Measured on 2026-12-21 with one mid-game mainland save. The PC was busy with other programs, so single loads can take
twice as long:

| | Options off | Options on |
|---|---|---|
| Reload the same save (F12, or after dying) | 3.8 - 5.3 s | 1.2 - 1.6 s |
| Load from the main menu | 6.7 - 10.0 s | 2.4 - 3.5 s |
| Level change to the mainland | 6.0 / 6.7 s | 3.0 / 3.6 s |
| Level change to the sewers | 1.9 / 2.1 s | 1.1 / 1.1 s |
| Save | 0.45 - 0.49 s | 0.41 - 0.42 s (with `FastFileWrite` on as well) |

Version 1.2, measured on 2026-12-24 on a laptop (i5-12500H) with an early mainland save:

| | Version 1.1 | Version 1.2 |
|---|---|---|
| Save: how long the game stands still | 0.72 - 1.04 s | 0.05 - 0.14 s, the rest is written in the background in 0.5 - 1.5 s |
| Reload the same save, new load options off / on | 2.23 s | 2.08 s (median of 8 each) |
| CPU time of the main thread while playing | 28.4 s | 27.2 s (the same tour through five places) |

Version 1.3 against 1.2 on the same laptop, both run alternately three times (median):

| | Version 1.2 | Version 1.3 |
|---|---|---|
| Load from the main menu | 3.6 s | 2.0 s |
| Reload the same save (F12) | 1.60 s | 1.49 s |
| Level change to the mainland | 4.6 s | 2.2 s |
| Level change to the sewers | 0.86 s | 0.80 s |

Version 1.4: time from the start of the load until the first picture of the world. "Without" is the same build
with `FastFirstPicture`, `FastKeepObjects` and `FastConcat` switched off. Run alternately three times (median):

| | Without | With |
|---|---|---|
| Reload the same save (F12) | 1.91 s | 1.28 s |
| Level change to the mainland | 2.86 s | 2.43 s |
| Level change to the sewers | 1.12 s | 0.66 s |

Version 1.5 against 1.4, measured in the same way:

| | 1.4 | 1.5 |
|---|---|---|
| Reload the same save (F12) | 1.26 s | 1.11 s |
| Level change to the mainland | 2.37 s | 2.23 s |
| Level change to the sewers, load from the main menu | 0.68 s, 2.04 s | no difference |

There is no loading screen any more, but the game still stands still during that time: the last picture stays, with a turning
ring and "Loading..." in the corner.

The first load of a world after installing takes about 1 s longer: it fills the file of `WorldCacheFile`.

Dying and reloading 40 times in a row: 1.25 s per load at the start, 1.37 s at the end. Memory grows by 1 - 2 MB per load,
also with all options off. In most runs it also jumps once by 70 - 110 MB, seen only with the options on; it does not add up.

Not tested: the worlds Island, Ulryk and Endgame.

**The renderer matters:** one player measured 14 s per reload with the GD3D11 version `X17.8-dev3` (2021) and 3.7 s with
`X17.8-rev'SK9` (2025), see [issue #1](https://github.com/Mimikkk/gothic-union-fastsave/issues/1). If your loads are much slower
than the table, look at the `renderer:` lines in the log and try a newer GD3D11 or another renderer.

**Known problem:** in 2 of about 80 test runs the game got stuck while closing (once for 22 s, once until it was killed after
75 s). The cause is unknown and the last 30 runs closed normally. The next start logs what the stuck run did last.

### Settings

`System\Gothic.ini`, section `[ZFASTSAVELOAD]`; the keys appear after the first start. Edit them while the game is closed.
0 = off, 1 = on, 2 = alternate per load (for measuring), 3 = on and compare every result with the original (slow, marked V).

| Key | Default | What it speeds up |
|---|---|---|
| `FastFileRead` | 1 | Tiny file reads are served from a 64 KB buffer (147 million of them when the mainland is read) |
| `FastLineRead` (V) | 1 | Text lines are read from that buffer instead of one engine call per byte |
| `FastStringMap` (V) | 1 | Property names in BinSafe worlds (sewers, silver mine, ...) |
| `FastInfoSort` | 1 | Builds the list of 8,583 dialogs with one sort: 45 - 58 ms down to 6 - 7 ms |
| `FastRayCacheList` | 1 | Removing NPCs no longer walks the list of all ray caches |
| `FastGroundTraces` (V) | 1 | Remembers where the ground is below objects while the world stays the same (about 12 MB) |
| `FastInventoryLoad` (V) | 1 | Inventory items are no longer searched among all world objects |
| `FastLightCache` (V) | 1 | An empty table is no longer scanned for each of 88,000 removed objects |
| `FastProtect` (V) | 1 | 33,000 calls per load that make an already writable page writable. Also while playing |
| `FastLightPolys` (V) | 1 | Polygons in reach of a light are computed once instead of three times per load |
| `FastWaypointLoad` | 1 | Appending one of 18,159 waypoints no longer walks the whole list |
| `FastRayTree` (V) | 1 | Polygon centres are computed once while the ray trees are built (menu load, level change) |
| `FastHeap` (V) | 1 | Own allocator for small blocks while loading: 6 million blocks per F12 |
| `FastFileExists` (V) | 1 | 8,000 lookups of textures that do not exist (menu load) |
| `FastZoneSort` (V) | 1 | Sorts 2,670 zones and sounds 142 times per load, on prepared keys |
| `FastBufferRead` (V) | 1 | 840,000 lines and unaligned data are read from memory in one piece |
| `FastVarReset` (V) | 1 | Script variables of the 13,000 deleted items and NPCs |
| `FastAniSearch` (V) | 1 | Looks up animations by name in a table |
| `FastWords` (V) | 1 | Splits text into words without appending single characters |
| `FastNpcDelete` (V) | 1 | 5,700 sleeping NPCs are deleted without loading their models first. V does not cover that skipped step |
| `FastRoutines` (V) | 1 | Daily routines are found per NPC instead of walking the routines of all NPCs |
| `BackgroundSave` | 1 | The game clones itself, and the clone writes the save while you go on playing. If that fails, the save is written again in the normal way |
| `FastBufferWrite` (V) | 1 | Saving: 4 million writes that do not start at a whole byte were done bit by bit |
| `FastLogSave` (V) | 1 | Saving: log entries are found in an index instead of searching all script constants for each one. The time grew with the length of your log |
| `FastSaveCopy` | 1 | Saving: does not copy the two files that the same save overwrites |
| `FastFireSave` | 1 | Saving: burning fires are left out of the save instead of being put out and loaded again (141 times) |
| `FastNameCompare` (V) | 1 | Name comparisons of `zParserExtender.dll` |
| `FastMeshLookup` (V) | 1 | 56,000 lookups of meshes that are already loaded |
| `FastLoadCopy` | 1 | Another thread copies the save while the old world is deleted. Gain within the noise (about 40 ms) |
| `FastMonitorLookup` | 1 | Playing: the NVIDIA driver asks Windows for all monitors for every picture |
| `FastNearestWaypoint` (V) | 1 | Playing: the nearest of 18,159 waypoints |
| `SaveNotice` | 1 | A turning ring with "Saving..." and then "Game saved" in the corner |
| `SoundCacheMB`, `SoundCacheMs` | 100, 600000 | Sounds stay in memory. With 4 GB of memory or more the engine only keeps 20 MB for 10 seconds, and reads and decodes a dialog line again (4 - 17 ms) |
| `StutterLogMs` | 0 | Frames slower than this (for example 25) go to `stutter.csv`, with the time spent on textures, models, sounds and NPCs |
| `WorldCacheFile` | 1 | Keeps the results of `FastGroundTraces` and `FastLightPolys` in `zFastSaveLoad\world\` (8.5 MB for the mainland), so that a menu load and a level change start with them. A changed world gets a new file; the folder can be deleted at any time |
| `FastSkip` (V) | 1 | 72 MB of text that a load leaves out were read line by line. Now searched with SIMD (menu load, level change) |
| `FastListRemove` (V) | 1 | Items of new NPCs are no longer searched in the lists of all 28,000 objects (level change) |
| `FastClassLookup` (V) | 1 | The class of each of 140,000 objects |
| `FastSymbolLookup` (V) | 1 | Script symbols by name, also while playing |
| `FastUpper` (V) | 1 | Capital letters, 16 at a time |
| `LoadNotice` | 1 | No loading screen: the last picture stays, with a turning ring and "Loading...", then "Loaded". In exclusive full screen the normal loading screen is used |
| `FastFirstPicture` | 1 | After a load the game calculated half a second of the world without showing it. Now it only takes the first steps |
| `FastKeepObjects` (V) | 1 | A reload in the same world keeps 53,000 decorations, lights and spots that are the same in the save |
| `FastConcat` (V) | 1 | Texts are put together with one request for memory |
| `FastItemScripts` (V) | 1 | The script of an item runs once for each kind of item in a load instead of for every item. Gain about 1 % |
| `FastScriptHooks` (V) | 1 | Script functions that LeGo hangs on every item (11,000 times): a condition is checked by machine code, and texts of items are put together once for each kind. Only while loading, and only if the scripts are exactly the known ones |
| `KeepResources` | 0 | Works, but gains only 1 - 3 % on F12, within the noise |
| `KeepResourcesOnChangeLevel` | 0 | No gain, uses more memory |
| `FastWaypoints` | 0 | Nothing to do: Archolos' own `KmLib.dll` answers these lookups first |
| `FastFileWrite` | 0 | Nothing to do: only 3 small writes per save |
| `KeepResourcesMinFreeMB` | 1200 | `KeepResources` is skipped below this much free address space |
| `LowMemoryWarningMB` | 250 | Shows a message when less address space than this is free, or no block of 50 MB: the game would soon crash while saving or loading. 0 = off |
| `FixSkyCrash` | 1 | Resets the engine's table of clipped vertices before it overflows (crashes in `zCPolygon::ClipToFrustum` / `ClipToPlane`) |
| `Profiler` | 0 | 1 = sampling profiler, view the dumps with `tools\flame.py` |

### Log, metrics and crash reports

Everything is in `System\zFastSaveLoad\`:
- `zFastSaveLoad.log`: one block per load or save with the time of each engine step, plus warnings. `!!!` marks real problems.
- `metrics.csv`: one row per load or save.
- `stutter.csv`: one row per slow frame, only with `StutterLogMs`.
- `crash\*.txt` and `*.dmp`: report and minidump of a crash. `python -I tools\crash.py` adds function names to the newest one.
- If the game was killed or crashed without a report, the next start logs what it was doing last, and what Windows recorded
  about it. Some crashes (`0xC0000409`) end the process at once, so the plugin cannot write a report for them.

A crash while the plugins are still being loaded, before the log is open, is not reported.

### Tests in the real game

`tools\selftest.ps1` runs a script inside the game. It copies your saves and ini files first and puts them back afterwards.

| Script in `tests\` | Checks |
|---|---|
| `defaults.txt` | Menu load, save, load, level change, F12 and quit with the default settings |
| `retry.txt` | Dies and loads the same save 14 times: load times must stay the same and memory must not grow |
| `inventory.txt` | Opening the inventory between two loads must not slow down the second one |
| `heap.txt` | Memory safety: looks for writes to freed blocks while dying, loading and changing levels |
| `verify.txt`, `levels.txt` | Compares fast and original results: menu load, F12, sewers, silver mine, Volfzacke's world |
| `loaded_state.txt` | Whether the loaded world is the same with options off and on; evaluate with `tools\savecmp.py` |
| `scripts.txt`, `scripts_levels.txt` | Whether the scripts are the same with the options off and on: all 234,000 variables, the byte code and the machine code of the game; compare with `tools\samescripts.py` |
| `marathon.txt` | 115 loads, saves and level changes in a row, with dying in between |
| `keep_state.txt` | Whether a world with kept objects is the same as one that was read completely; compare with `tools\sameobjects.py` |
| `f12_ab.txt`, `levels_ab.txt`, `keep.txt` | Timings with options off and on |
| `save_verify.txt` | The save options against the original, and the same moment saved with the options off and on; compare with `tools\samesave.py` |
| `background.txt`, `background_stress.txt` | Saves in the background, with loads, level changes and quitting while a save is still running |
| `verify_all.txt` | Every option marked V against the original, also while playing |
| `stutter.txt`, `stutter_places.txt` | What makes single frames slow |
| `play_off.txt`, `play_on.txt`, `ab_new_load.txt`, `ab_loadcopy.txt` | Timings with options off and on |
| `bench.txt` | Menu load, F12, level changes and a save, to compare two versions |
| `rank.txt` | Profiles for `tools\rank.py`, which ranks where the time of a load goes |
| `level_verify.txt`, `cache_verify.txt`, `heap17.txt` | World lists, the world cache file and the own heap against the original |
| `memory_off.txt` | Memory over several level changes with options off |
| `crash_main.txt`, `crash_thread.txt` | Crash reports (run with `-ExpectCrash`). The game's crash window overwrites the clipboard |

## Union plugins

Union ships with Archolos (UNION 1.0m in `System\Shw32.dll` and `Data\Union.vdf`, identical to the Workshop build),
so it needs no installation. The script copies three plugin VDFs from your Gothic II Workshop downloads into
`Archolos\Data\`. It then adds their settings to `System\Gothic.ini`, mirroring your Gothic II configuration.

| Plugin | File | Keys |
|---|---|---|
| Item locator (Hedin's Union Vob Locator) | `Hedin_Union_Vob_Locator.vdf` | `=` on/off, `-` switch mode, `;` max distance |
| Map locator (ItemMap, Sefaris) | `ItemMapPlugin.vdf` | open any map; `Shift+]` opens it without a map item |
| zUtilities (Franisz) | `zUtilities.vdf` | **`Z` cycles game speed 1.0× / 2.5×**; `F10` quick save, `F12` quick load (slots 15–20) |

All three ship a Union options menu (normally Options → Union). It is untested whether it shows up in Archolos' customized menus.
If it doesn't, edit the `[ZUTILITIES]`, `[UNION_VOB_LOCATOR]` and `[ITEMMAP]` sections while the game is closed.

```powershell
tools\install-plugins.ps1           # install (game must be closed; Gothic.ini is backed up first)
tools\install-plugins.ps1 -Remove   # remove the VDFs again
```

Existing sections in `Gothic.ini` are never overwritten, so re-running the script keeps your in-game changes.

Not installed on purpose:
- **zMiscUtils:** its `PostLoadDelay=750` would undo Archolos' own 500 ms post-load setting.
- **Union_FpsImprover (`GothicEngineImprover.dll`):** likely the same family as the `GothicEngineImproveLoadSpeed.dll`
  Archolos already bundles. Two copies hooking the same engine functions is not worth the risk.
