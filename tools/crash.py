"""Add function names to a zFastSaveLoad crash report.

  python -I tools/crash.py                    the newest report in System\\zFastSaveLoad\\crash
  python -I tools/crash.py <report.txt>

Gothic2.exe addresses get names from gothic-api's Names.txt, our own DLL from build\\zFastSaveLoad.map. The map must
belong to the DLL that crashed (compare the build time in the first line of the report), otherwise the names are wrong.
Other DLLs keep "module+offset". The call stack is every return address found on the stack: entries that do not fit
between their neighbours are left over from earlier calls.
"""
import bisect, glob, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CRASH = r"C:\Program Files (x86)\Steam\steamapps\common\TheChroniclesOfMyrtana\System\zFastSaveLoad\crash"
NAMES = os.path.join(ROOT, "deps", "gothic-api", "ZenGin", "Gothic_II_Addon", "Names.txt")
MAP = os.path.join(ROOT, "build", "zFastSaveLoad.map")


def engine_names():
    out = []
    for line in open(NAMES, encoding="latin-1"):
        m = re.match(r"0x([0-9A-Fa-f]{8}) (.*\(.*)", line)
        if m: out.append((int(m.group(1), 16) - 0x400000, re.sub(r"^(public|private|protected): ", "", m.group(2).strip())))
    return sorted(out)


def map_names():
    if not os.path.exists(MAP): return []
    out, base = [], 0x10000000
    for line in open(MAP, encoding="latin-1"):
        m = re.match(r"\s*Preferred load address is ([0-9a-fA-F]+)", line)
        if m: base = int(m.group(1), 16)
        m = re.match(r"\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{8,16})\s+f\b", line)
        if m: out.append((int(m.group(2), 16) - base, undecorate(m.group(1))))
    return sorted(out)


def undecorate(name):
    m = re.match(r"\?+(\w+)@([\w@]*?)@@", name)
    return "::".join(reversed([m.group(1)] + [p for p in m.group(2).split("@") if p])) if m else name


def main():
    if len(sys.argv) > 1: path = sys.argv[1]
    else:
        reports = sorted(glob.glob(os.path.join(CRASH, "*.txt")), key=os.path.getmtime)
        if not reports: sys.exit("no crash reports in " + CRASH)
        path = reports[-1]
    tables = {"gothic2.exe": engine_names(), "zfastsaveload.dll": map_names()}
    print(path)
    for line in open(path, encoding="utf-8", errors="replace"):
        line = line.rstrip()
        m = re.search(r"([0-9A-F]{8})  (\S+)\+([0-9A-F]+)$", line)
        table = tables.get(m.group(2).lower()) if m else None
        if table:
            rva = int(m.group(3), 16)
            i = bisect.bisect_right(table, (rva, chr(0x10FFFF))) - 1
            if i >= 0: line += f"   {table[i][1]} +{rva - table[i][0]:X}"
        print(line)


main()
