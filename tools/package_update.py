#!/usr/bin/env python3
"""A release's files for the updater (platform/switch/nx_update.cpp), made locally: nothing is uploaded.

    python package_update.py <ctr-nx.nro> <tag> <out folder>

Checks the NRO holds the updater's marker and carries <tag> as its NACP version, then writes <out>/ctr-nx.nro and
<out>/update-info.txt ("CTRNXUP1 <tag> <size> <sha256>"; tags such as 1.0 or 1.0.1): the generic package "ctr-nx/<tag>/" of the GitLab release
tagged <tag>. Only the NRO goes there: never the BIN, the disc data or the saves.
"""
import hashlib
import os
import re
import shutil
import struct
import sys

MARKER = b"CTRNX-UPDATER-1"


def nacp_version(data: bytes) -> str:
    if data[16:20] != b"NRO0":
        raise SystemExit("not an NRO")
    base = struct.unpack_from("<I", data, 24)[0]
    if data[base:base + 4] != b"ASET":
        raise SystemExit("the NRO has no asset section")
    offset, length = struct.unpack_from("<QQ", data, base + 24)
    nacp = data[base + offset:base + offset + length]
    return nacp[0x3060:0x3070].split(b"\0", 1)[0].decode("ascii")


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    nro, tag, out = sys.argv[1:]
    if not re.fullmatch(r"\d{1,4}\.\d{1,4}(\.\d{1,4})?", tag):
        raise SystemExit(f"tag {tag!r}: <major>.<minor>[.<patch>], nothing after (a release: 1.0, 1.0.1)")
    data = open(nro, "rb").read()
    if MARKER not in data:
        raise SystemExit("the NRO does not hold the updater's marker")
    version = nacp_version(data)
    if version != tag:
        raise SystemExit(f"the NRO says {version!r}, the tag is {tag!r}: set CTR_NX_VERSION in platform/switch/CMakeLists.txt")
    if len(data) > 64 << 20:
        raise SystemExit("larger than the updater accepts (64 MB)")
    os.makedirs(out, exist_ok=True)
    shutil.copyfile(nro, os.path.join(out, "ctr-nx.nro"))
    digest = hashlib.sha256(data).hexdigest()
    with open(os.path.join(out, "update-info.txt"), "w", newline="\n") as f:
        f.write(f"CTRNXUP1 {tag} {len(data)} {digest}\n")
    print(f"{out}: ctr-nx.nro ({len(data)} bytes, SHA-256 {digest}), update-info.txt")
    return 0


if __name__ == "__main__":
    sys.exit(main())
