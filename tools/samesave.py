"""Are two saves of the same moment identical? Compares every file byte by byte, without the date in the file headers.

  python -I tools/samesave.py results/save_verify/saves/savegame13 results/save_verify/saves/savegame14
For saves that were written in the same frame (see "rawsave" in src/SelfTest.cpp). Exit code 1 if anything differs.
"""
import os, re, sys

DATE = re.compile(rb"(date )[^\r\n]*")


def main():
    a, b = sys.argv[1], sys.argv[2]
    names = sorted(set(os.listdir(a)) | set(os.listdir(b)))
    bad = 0
    for n in names:
        pa, pb = os.path.join(a, n), os.path.join(b, n)
        if not (os.path.exists(pa) and os.path.exists(pb)):
            print(f"{n}: only in one save")
            bad += 1
            continue
        x, y = (DATE.sub(rb"\1", open(p, "rb").read(), count=1) for p in (pa, pb))
        diff = abs(len(x) - len(y)) + sum(1 for i in range(min(len(x), len(y))) if x[i] != y[i]) if x != y else 0
        first = next((i for i in range(min(len(x), len(y))) if x[i] != y[i]), None) if diff else None
        print(f"{n}: {'identical' if not diff else f'{diff} bytes differ, first at {first}'} ({len(x)} bytes)")
        bad += bool(diff)
    sys.exit(1 if bad else 0)


main()
