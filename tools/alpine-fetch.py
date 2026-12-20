#!/usr/bin/env python3
# download an alpine aarch64 package and verify it against the local APKINDEX:
# size, control-segment sha1 (C: field), then data-segment sha256 (.PKGINFO datahash).
# extracts the data tarball into <outdir>/data. stdlib only.
# usage: alpine-fetch.py <APKINDEX> <package-name> <outdir>
import base64
import hashlib
import io
import re
import sys
import tarfile
import urllib.request
import zlib

BASE = "https://dl-cdn.alpinelinux.org/alpine/latest-stable/main/aarch64"


def index_entry(index, name):
    for block in open(index).read().split("\n\n"):
        f = dict(line.split(":", 1) for line in block.splitlines() if ":" in line)
        if f.get("P") == name:
            return f
    sys.exit(f"{name}: not in index")


def segments(blob):
    out, rest = [], blob
    while rest:
        o = zlib.decompressobj(31)
        o.decompress(rest)
        used = len(rest) - len(o.unused_data)
        out.append(rest[:used])
        rest = o.unused_data
    return out


def main():
    index, name, outdir = sys.argv[1:4]
    e = index_entry(index, name)
    fn = f"{name}-{e['V']}.apk"
    blob = urllib.request.urlopen(f"{BASE}/{fn}").read()
    open(f"{outdir}/{fn}", "wb").write(blob)
    assert len(blob) == int(e["S"]), "size mismatch"
    segs = segments(blob)
    ctl_sha1 = "Q1" + base64.b64encode(hashlib.sha1(segs[1]).digest()).decode()
    assert ctl_sha1 == e["C"], f"control hash mismatch {ctl_sha1} != {e['C']}"
    info = tarfile.open(fileobj=io.BytesIO(segs[1]), mode="r:gz").extractfile(".PKGINFO").read().decode()
    want = re.search(r"^datahash = (\w+)", info, re.M).group(1)
    assert hashlib.sha256(segs[2]).hexdigest() == want, "data hash mismatch"
    with tarfile.open(fileobj=io.BytesIO(segs[2]), mode="r:gz") as t:
        t.extractall(f"{outdir}/data", filter="data")
    print(f"{fn}: verified, extracted to {outdir}/data")


if __name__ == "__main__":
    main()
