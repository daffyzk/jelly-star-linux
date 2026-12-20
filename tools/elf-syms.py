#!/usr/bin/env python3
# dump data symbols from a relocatable aarch64 kernel module (.ko) without dependencies.
# usage: elf-syms.py module.ko [regex]
# prints: name, section, size, hex bytes. read-only, stdlib only.
import re
import struct
import sys


def main():
    path = sys.argv[1]
    pat = re.compile(sys.argv[2]) if len(sys.argv) > 2 else None
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 2:
        sys.exit("not an elf64 file")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    secs = []
    for i in range(shnum):
        name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from(
            "<IIQQQQIIQQ", data, shoff + i * shentsize)
        secs.append(dict(name=name, type=typ, off=off, size=size, link=link, entsize=entsize))
    shstr = secs[shstrndx]

    def cstr(base, o):
        end = data.index(b"\0", base + o)
        return data[base + o:end].decode(errors="replace")

    for s in secs:
        s["n"] = cstr(shstr["off"], s["name"])
    symtab = next(s for s in secs if s["type"] == 2)
    strtab = secs[symtab["link"]]
    rows = []
    for i in range(symtab["size"] // 24):
        st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from(
            "<IBBHQQ", data, symtab["off"] + i * 24)
        if st_info & 0xF != 1 or st_shndx == 0 or st_shndx >= len(secs):
            continue  # objects only
        name = cstr(strtab["off"], st_name)
        if pat and not pat.search(name):
            continue
        sec = secs[st_shndx]
        if sec["type"] == 8:  # nobits (bss)
            raw = b""
        else:
            raw = data[sec["off"] + st_value:sec["off"] + st_value + st_size]
        rows.append((sec["n"], st_value, name, st_size, raw))
    for sec, off, name, size, raw in sorted(rows):
        print(f"{name}\t{sec}+0x{off:x}\t{size}\t{raw.hex(' ')}")


if __name__ == "__main__":
    main()
