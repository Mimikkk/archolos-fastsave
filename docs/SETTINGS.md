# Settings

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
