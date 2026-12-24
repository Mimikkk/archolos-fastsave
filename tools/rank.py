"""Where does the time of a load go? Ranks profiler dumps (Profiler=1) in milliseconds per load, three ways.

  python -I tools/rank.py deps/gothic-api/ZenGin/Gothic_II_Addon/Names.txt <dump.txt> [dump.txt ...]
Every sample counts once in each ranking:
  objects    the innermost engine step that was running (which kind of object, which phase)
  work       what the processor was doing, by the innermost named function outside the system and string libraries
  functions  the innermost function itself, with its caller
"""
import collections, re, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flame

OBJECTS = [
    ("delete the old world", r"DisposeVobs|DisposeWorld"),
    ("NPCs", r"^oCNpc::Unarchive|^oCNpc::_CreateNewInstance"),
    ("items", r"^oCItem::Unarchive|^oCItem::_CreateNewInstance"),
    ("chests, doors, fires", r"^oCMob\w*::(Unarchive|OnTrigger|PostSave)"),
    ("lights", r"zCVobLight::"),
    ("sounds and zones", r"^zCVobSound|^zCZone|zCBBox3DSorter|zCVobSoundDaytime"),
    ("waypoints", r"^zCWayNet::Unarchive|^zCWaypoint::Unarchive"),
    ("daily routines", r"^oCRtnManager"),
    ("dialog list", r"^oCInfo"),
    ("script variables (SAVEDAT)", r"LoadGlobalVars|^zParserExtender"),
    ("quest log, guilds, missions", r"oCLogManager|oCGuilds|oCMission"),
    ("loading bar and screen", r"ProgressBar|Loadscreen|Vid_Blit"),
    ("static world: mesh and BSP", r"LoadBspTree|zCMesh::LoadMSH|zCMeshOctree|zCBspTree::(Load|Build)"),
    ("start scripts of the world", r"^oCGame::CallScript"),
    ("NPCs into the world", r"^oCGame::NpcInit|^oCGame::EnterWorld"),
    ("other world objects", r"^zCVob::|^zCWorld::Unarc|^oCWorld::Unarchive|^zCWorld::Unarchive"),
    ("copy the save", r"CopyToCurrent|Dir_Copy"),
]
WORK = [
    ("script machine", r"^zCParser::|^zCPar_"),
    ("memory allocation", r"operator new|operator delete|[Mm]alloc|!free|Free_h|_h?realloc|RtlAllocateHeap|RtlFreeHeap|RtlSizeHeap|NewSpan"),
    ("text (zSTRING)", r"^zSTRING|basic_string|operator\+|PickWord|CStringA|toupper|stricmp|strcmp"),
    ("files", r"ReadFile|CreateFile|^zFILE|vdf_|VRead|VSeek|VOpen|zDISK"),
    ("archive decoding", r"Archiver|zCBuffer|ReadBits|ArcLine|BufferLine|RestoreString"),
    ("models, meshes, animations", r"^zCModel|^zCProgMesh|^zCMorph|^oCAni|SearchAni|MeshLoad"),
    ("BSP tree, light, collision", r"^zCBsp|^zTBBox|^zCPolygon|Light|Trace|zCRayCache|zCCollision|RayIntersect"),
    ("object bookkeeping", r"^zCClassDef|^zCObject|^zCTree|^zCArray|^zCSparse|zCVob::|oCWorld::|zCWorld::|VarReset"),
    ("graphics driver", r"dxvk|nvoglv|nvapi|DDRAW|zCRnd|D3D|win32u|USER32"),
]
SYSTEM = re.compile(r"^(ntdll|KERNEL32|KERNELBASE|MSVCR100|ucrtbase|SHW32)!?|^\?")
LOCK = re.compile(r"CriticalSection|SRWLock|WaitForAlert|WaitForSingle|TlsGetValue|FlsGetValue", re.I)


def pick(stack, table):
    for f in reversed(stack):
        for name, rx in table:
            if re.search(rx, f):
                return name
    return "other"


def main():
    names, dumps = sys.argv[1], sys.argv[2:]
    count = collections.Counter
    objects, work, funcs, locks = count(), count(), count(), count()
    total, wall, cross = 0, 0.0, count()
    for d in dumps:
        meta, _, mods, samples = flame.parse_dump(d)
        sym = flame.Symbolizer(names, mods)
        wall += float(meta["wall_ms"])
        for n, frames in samples:
            s = flame.unwind(sym, frames)
            total += n
            o, w = pick(s, OBJECTS), pick(s, WORK)
            objects[o] += n
            work[w] += n
            cross[o, w] += n
            own = next((f for f in reversed(s[:-1]) if not SYSTEM.match(f)), "")
            funcs[s[-1][:60] + "  <-  " + own[:60]] += n
            if LOCK.search(s[-1]):
                locks[s[-1][:44] + "  <-  " + own[:60]] += n
    ms = wall / len(dumps) / total
    print(f"{len(dumps)} dumps, {total} samples, {wall / len(dumps):.0f} ms per load; 1 sample = {ms:.2f} ms per load")
    for title, c, k in (("objects", objects, 30), ("work", work, 20), ("functions", funcs, 45), ("locks and waiting", locks, 14)):
        print(f"\n--- {title}")
        for name, n in c.most_common(k):
            extra = ""
            if c is objects:
                extra = "   " + ", ".join(f"{w} {v * ms:.0f}" for (o, w), v in sorted(cross.items(), key=lambda x: -x[1]) if o == name and v * ms >= 8)[:150]
            print(f"{n * ms:7.1f} ms {100 * n / total:5.1f} %  {name}{extra}")


main()
