"""Does the loaded world depend on the options? Compares saves that were written right after a load, object by object.

  tools\\selftest.ps1 -Script tests\\loaded_state.txt
  python -I tools/savecmp.py results/loaded_state/saves savegame14,savegame16,savegame18 savegame15,savegame17,savegame19

The two lists are the saves with options off and with options on (three each). Two loads of the same save never give
identical files: the engine writes the NPCs in a different order each time, scripts pick zombie skins at random, and
pointers, dates and uninitialized bits get saved. So this counts the parts that are equal within each group but differ
between the groups, for the real off/on split and for every other way to split the saves. If the options have no
effect, the real split looks like the others.
"""
import collections, itertools, os, re, sys

HEAD = re.compile(rb"([ -~\x80-\xff]{0,80})\0((?:[oz]C\w+)(?::[oz]C\w+)*|\xa7|%)\0")
NPC = b"oCNpc:zCVob"


def objects(data):
    """[(name, class, own data)] of a zCArchiver BINARY file; own data = everything up to the next object header"""
    start = data.index(b"END\n", data.index(b"objects ")) + 4
    heads = []
    for m in HEAD.finditer(data, start):
        at = m.start() - 10                                    # header: dword length, word version, dword index
        if at >= start and 10 < int.from_bytes(data[at:at + 4], "little") <= len(data) - at: heads.append((at, m.end(), m.group(1), m.group(2)))
    return [(n, c, data[e:(heads[i + 1][0] if i + 1 < len(heads) else len(data))]) for i, (a, e, n, c) in enumerate(heads)]


def split_npcs(parts):
    """(everything before the first NPC, {(instance, spawn point): its parts}); NPCs that share both are left out"""
    at = [i for i, p in enumerate(parts) if p[1] == NPC]
    if not at: return parts, {}
    found = collections.defaultdict(list)
    for a, b in zip(at, at[1:] + [at[-1] + 27]):
        main = max((p[2] for p in parts[a + 1:min(b, a + 12)] if p[1] == b"%"), key=len, default=b"")
        names = re.findall(rb"[A-Z][A-Z0-9_]{3,60}", main)
        found[tuple(names[:1] + names[-1:])].append([(b"npc", NPC, parts[a][2])] + parts[a + 1:b])
    return parts[:at[0]], {k: v[0] for k, v in found.items() if len(v) == 1}


def rows_of(name, files):
    """[(where, [value in each save])]"""
    if b"\nBINARY\n" not in files[0][:200]:
        lines = [x.split(b"\n") for x in files]
        if len({len(x) for x in lines}) != 1: sys.exit(f"{name}: different number of lines {[len(x) for x in lines]}")
        return [(f"{name} line {i + 1}", list(v)) for i, v in enumerate(zip(*lines))]
    worlds, npcs = zip(*(split_npcs(objects(x)) for x in files))
    if len({tuple(p[:2] for p in w) for w in worlds}) != 1: sys.exit(f"{name}: the object structure of the world differs")
    if len({frozenset(n) for n in npcs}) != 1: sys.exit(f"{name}: not the same NPCs")
    rows = [(f"{name} object {i} {v[0][1].decode('latin-1')} '{v[0][0].decode('latin-1')}'", [p[2] for p in v]) for i, v in enumerate(zip(*worlds))]
    for who in npcs[0]:
        blocks, label = [n[who] for n in npcs], f"{name} NPC {b' at '.join(who).decode()}"
        if len({tuple(p[:2] for p in b) for b in blocks}) == 1: rows += [(f"{label} part {j}", [p[2] for p in v]) for j, v in enumerate(zip(*blocks))]
        else: rows.append((f"{label} structure", [repr([p[:2] for p in b]) for b in blocks]))
    print(f"  {name}: {len(rows)} parts, {len(worlds[0])} world objects and {len(npcs[0])} NPCs")
    return rows


def main():
    if len(sys.argv) != 4: sys.exit(__doc__)
    base, off, on = sys.argv[1], sys.argv[2].split(","), sys.argv[3].split(",")
    if len(off) != len(on) or len(off) < 2: sys.exit("both groups need the same number of saves, at least 2 (better 3)")
    slots = off + on
    names = [sorted(os.listdir(os.path.join(base, s))) for s in slots]
    if any(n != names[0] for n in names): sys.exit("the saves do not contain the same files")
    rows = []
    for name in names[0]:
        files = [open(os.path.join(base, s, name), "rb").read() for s in slots]
        if len(set(files)) == 1: print(f"  {name}: identical")
        else: rows += [r for r in rows_of(name, files) if len(set(r[1])) > 1]
    print(f"{len(rows)} parts vary between the saves. Parts that separate the two groups, for every split:")
    n, real, others = len(slots), None, []
    for g in itertools.combinations(range(n), n // 2):
        if 0 not in g: continue
        h = [i for i in range(n) if i not in g]
        hits = [(w, v) for w, v in rows if len({v[i] for i in g}) == 1 and len({v[i] for i in h}) == 1 and v[g[0]] != v[h[0]]]
        if g == tuple(range(n // 2)): real = hits
        else: others.append(len(hits))
    print(f"  options off / on: {len(real)}\n  other splits:     {sorted(others)}")
    for where, _ in real[:15]: print("     ", where)
    ok = len(real) <= max(sorted(others)[len(others) // 2], 1) * 2
    print("OK: the options make no visible difference" if ok else "CHECK: the off/on split stands out")
    sys.exit(not ok)


main()
