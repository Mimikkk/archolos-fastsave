"""Do the scripts have the same state after two loads? Compares dumps of the self-test command "scripts NAME".

  python -I tools/samescripts.py <folder> <A> <B> [<noise A> <noise B>]
Some variables hold addresses, times or random numbers and differ between any two loads. Give a pair of loads with the same
settings as noise: variables that differ there are left out. Exit code 1 if anything else differs.
"""
import sys

sys.stdout.reconfigure(errors="replace")


def variables(name):
    lines = open(f"{sys.argv[1]}/{name}.txt", "rb").read().decode("cp1250", "replace").split("\n")
    return {k: v for k, _, v in (l.partition(":") for l in lines if l)}


def differ(x, y):
    a, b = variables(x), variables(y)
    return {k: (a.get(k), b.get(k)) for k in a.keys() | b.keys() if a.get(k) != b.get(k)}, len(a)


names = sys.argv[2:]
found, count = differ(*names[:2])
noise = {}
for i in range(2, len(names) - 1, 2):
    noise |= differ(names[i], names[i + 1])[0]
rest = {k: v for k, v in found.items() if k not in noise}
# NAME.VARIABLE is a parameter or a local variable: only the rest of the last call of that function
local = [k for k in rest if "." in k.split()[1]]
rest = {k: v for k, v in rest.items() if k not in local}
print(f"{count} variables, {len(found)} differ. Never between equal loads: {len(rest)} global, {len(local)} local")
for k, (a, b) in sorted(rest.items(), key=lambda e: int(e[0].split()[0]))[:40]:
    print("  ", k, "|", (a or "-")[:90], "|", (b or "-")[:90])
bad = bool(rest)
for kind, base in ("code", 0), ("text", 0x401000):
    a, b = (open(f"{sys.argv[1]}/{n}.{kind}", "rb").read() for n in names[:2])
    places = [i for i in range(min(len(a), len(b))) if a[i] != b[i]] if a != b else []
    bad |= a != b
    print({"code": "byte code", "text": "machine code"}[kind], "identical" if a == b else f"{len(places)} bytes differ: " + " ".join(f"{i + base:X}" for i in places[:20]))
sys.exit(bad)
