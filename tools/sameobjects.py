"""Do two saves hold the same objects in the same order? Compares the world files object by object, for each class.

  python -I tools/sameobjects.py <world A.SAV> <world B.SAV>
Two loads of the same save never give exactly the same world (random numbers of NPCs), so compare a pair of normal loads first.
"""
import collections, re, struct, sys


def load(path):
    d, out = open(path, "rb").read(), []
    for m in re.finditer(rb"%\0([A-Za-z:]{4,60})\0", d):
        start = m.start() - 10
        if start < 120:
            continue
        size, _, number = struct.unpack_from("<IHI", d, start)
        if 20 < size < 200000 and start + size <= len(d) and number < 200000:
            # the four bytes behind an object are the number of its children
            out.append((m[1].split(b":")[0].decode(), number, d[m.end():start + size], d[start + size:start + size + 4]))
    return out


a, b = load(sys.argv[1]), load(sys.argv[2])
print("objects", len(a), len(b), " same classes, numbers and order:", [x[:2] for x in a] == [x[:2] for x in b])
total, differ = collections.Counter(), collections.Counter()
for x, y in zip(a, b):
    total[x[0]] += 1
    differ[x[0]] += x != y
print("differ:", {c: f"{n} of {total[c]}" for c, n in differ.most_common() if n})
print("the same:", {c: n for c, n in total.items() if not differ[c]})
