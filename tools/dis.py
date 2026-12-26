"""Disassemble an engine function (by name or address) from Gothic2.exe (G2A) or GothicMod.exe (G1).

  python -I tools/dis.py g2a "zCWayNet::GetWaypoint"
  python -I tools/dis.py g1 0x00706730
Call/jump targets that are known symbols are replaced by their names (from gothic-api Names.txt), so the
G1 and G2A listings of one function can be diffed to spot changed struct offsets.
"""
import glob, os, re, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STEAM = r"C:\Program Files (x86)\Steam\steamapps\common"
ENGINES = {
    "g2a": (STEAM + r"\TheChroniclesOfMyrtana\System\Gothic2.exe", "Gothic_II_Addon"),
    "g1": (STEAM + r"\Gothic\system\GothicMod.exe", "Gothic_I_Classic"),
}
DUMPBIN = sorted(glob.glob("C:/Program Files*/Microsoft Visual Studio/*/*/VC/Tools/MSVC/*/bin/Hostx*/x86/dumpbin.exe"))[-1]

def names(api):
    path = os.path.join(ROOT, "deps", "gothic-api", "ZenGin", api, "Names.txt")
    if not os.path.exists(path):  # before the submodules exist, fall back to the G1 project's checkout
        path = os.path.join(os.path.expanduser("~"), "gothic-fastsave", "deps", "gothic-api", "ZenGin", api, "Names.txt")
    out = []
    for line in open(path, encoding="latin1"):
        m = re.match(r"0x([0-9A-Fa-f]{8}) (.*)", line.strip())
        if m: out.append((int(m.group(1), 16), m.group(2)))
    out.sort()
    return out

def short(n):
    m = re.search(r"(\w+(?:<[^>]*>)?::~?\w+|\b\w+)\s*\(", n)
    return m.group(1) if m else n.split()[-1][:60]

def main():
    eng, what = sys.argv[1], sys.argv[2]
    exe, api = ENGINES[eng]
    syms = names(api)
    if what.lower().startswith("0x"):
        start = int(what, 16)
    else:
        hits = [a for a, n in syms if what in n]
        if not hits: sys.exit(f"no symbol matching {what!r}")
        start = hits[0]
    end = min((a for a, n in syms if a > start), default=start + 0x400)
    end = min(end, start + int(sys.argv[3], 16) if len(sys.argv) > 3 else end)
    byaddr = dict(syms)
    out = subprocess.run([DUMPBIN, "/nologo", "/disasm", f"/range:{start:#x},{end:#x}", exe], capture_output=True, text=True).stdout
    for line in out.splitlines():
        m = re.match(r"\s+([0-9A-F]{8}): (?:[0-9A-F]{2} )+\s*(.*)", line)
        if not m: continue
        addr, ins = int(m.group(1), 16), m.group(2)
        def rep(mm):
            v = int(mm.group(1), 16)
            return f"<{short(byaddr[v])}>" if v in byaddr else mm.group(0)
        ins = re.sub(r"\b([0-9A-F]{6,8})h?\b", rep, ins)
        print(f"{addr - start:5X}  {ins}")

main()
