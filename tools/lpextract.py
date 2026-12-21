#!/usr/bin/env python3
# list or copy logical partitions out of an android dynamic-partition image
# (the "super" partition, liblp format). reads only.
#   lpextract.py <super> list
#   lpextract.py <super> <name> <out.img>
import struct, sys

GEOMETRY_MAGIC = 0x616C4467
HEADER_MAGIC = 0x414C5030
RESERVED = 4096
GEOMETRY_SIZE = 4096
SECTOR = 512


def tables(f):
    f.seek(RESERVED)
    g = f.read(GEOMETRY_SIZE)
    magic, _, = struct.unpack_from('<II', g, 0)
    if magic != GEOMETRY_MAGIC:
        sys.exit('no liblp geometry')
    # primary metadata slot 0 follows the two geometry copies
    base = RESERVED + 2 * GEOMETRY_SIZE
    f.seek(base)
    h = f.read(256)
    magic, major, minor, hsize = struct.unpack_from('<IHHI', h, 0)
    if magic != HEADER_MAGIC:
        sys.exit('no liblp metadata header')
    tsize = struct.unpack_from('<I', h, 44)[0]
    desc = [struct.unpack_from('<III', h, 80 + 12 * i) for i in range(4)]
    f.seek(base + hsize)
    t = f.read(tsize)
    parts = []
    off, n, esz = desc[0]
    for i in range(n):
        e = t[off + i * esz: off + (i + 1) * esz]
        name = e[:36].split(b'\0')[0].decode()
        attrs, first, count, group = struct.unpack_from('<IIII', e, 36)
        parts.append((name, first, count))
    exts = []
    off, n, esz = desc[1]
    for i in range(n):
        sectors, ttype, data, src = struct.unpack_from('<QIQI', t, off + i * esz)
        exts.append((sectors, ttype, data))
    return parts, exts


def main():
    with open(sys.argv[1], 'rb') as f:
        parts, exts = tables(f)
        if sys.argv[2] == 'list':
            for name, first, count in parts:
                size = sum(exts[i][0] for i in range(first, first + count)) * SECTOR
                print(f'{name:24} {size / 2**20:10.1f} MiB  {count} extent(s)')
            return
        part = next((p for p in parts if p[0] == sys.argv[2]), None)
        if not part:
            sys.exit('no partition ' + sys.argv[2])
        with open(sys.argv[3], 'wb') as out:
            for i in range(part[1], part[1] + part[2]):
                sectors, ttype, data = exts[i]
                if ttype != 0:      # only linear extents carry data
                    out.write(b'\0' * sectors * SECTOR)
                    continue
                f.seek(data * SECTOR)
                left = sectors * SECTOR
                while left:
                    b = f.read(min(left, 16 << 20))
                    out.write(b)
                    left -= len(b)


main()
