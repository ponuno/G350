#!/usr/bin/env python3
"""Lay out the GTA V recomp data tree from the user's own Xbox 360 discs.

This is a host-side helper for the G350 port. It reads the upstream
tools/release/expected.txt manifest and copies only the listed files, so the
result matches what the player-side installer would produce:

  DATA/game    Disc 2 files + TU27 default.xexp
  DATA/update  TU27 update.rpf
  DATA/user    0000000000000000/545408A7/00000002/<four Disc 1 STFS packages>
  DATA/spirv   empty (shaders are compiled separately)
  DATA/logs    empty

usage: install_data.py DISC1_ISO DISC2_ISO TU_STFS DATA_DIR EXPECTED_TXT
"""
import hashlib
import os
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "scripts"))
import xiso  # noqa: E402
import stfs_extract  # noqa: E402

CHUNK = 16 << 20
TITLE = "545408A7"
PART_DIR = "content/0000000000000000/%s/00000002/" % TITLE


def load_expected(path):
    out = {"disc2": {}, "part": {}, "tu": {}, "gen": {}}
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            kind, size, sha, rel = line.split(None, 3)
            out[kind][rel] = (int(size), sha)
    return out


def digest(f, base, entry, dest, expected):
    size, sha = expected
    if entry[2] != size:
        raise SystemExit("size mismatch for %s: manifest %d, disc %d" % (dest, size, entry[2]))
    h = hashlib.sha256()
    remaining = size
    f.seek(base + entry[1] * xiso.SECTOR)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    tmp = dest + ".part"
    t0 = time.time()
    with open(tmp, "wb") as o:
        while remaining:
            chunk = f.read(min(CHUNK, remaining))
            if not chunk:
                raise SystemExit("short read: " + dest)
            h.update(chunk)
            o.write(chunk)
            remaining -= len(chunk)
    if h.hexdigest() != sha:
        os.unlink(tmp)
        raise SystemExit("sha256 mismatch: " + dest)
    os.replace(tmp, dest)
    print("  %8.1f MiB  %s  (%.1fs)" % (size / 2**20, dest, time.time() - t0), flush=True)


def copy_iso_tree(iso, manifest, dest_root, keep_prefix=None):
    with open(iso, "rb") as f:
        base, items = xiso.entries(f)
        files = {p: (p, start, length, False) for p, start, length, is_dir in items if not is_dir}
        for rel, expected in sorted(manifest.items()):
            if keep_prefix and not rel.startswith(keep_prefix):
                continue
            if rel not in files:
                raise SystemExit("missing in ISO: " + rel)
            digest(f, base, files[rel], os.path.join(dest_root, *rel.split("/")), expected)


def copy_tu(tu, manifest, data_dir):
    s = stfs_extract.Stfs(tu)
    items = dict(s.paths(s.entries()))
    wanted = {}
    for rel in manifest:
        for prefix in ("disc002/", "", "disc001/"):
            if prefix + rel in items:
                wanted[rel] = items[prefix + rel]
                break
        else:
            raise SystemExit("TU is missing " + rel)
    for rel, e in wanted.items():
        size, sha = manifest[rel]
        if e["size"] != size:
            raise SystemExit("TU size mismatch: " + rel)
        dest = os.path.join(data_dir, "game" if rel == "default.xexp" else "update", rel)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        tmp = dest + ".part"
        h = hashlib.sha256()
        remaining = size
        with open(tmp, "wb") as o:
            for b in s.blocks(e["start"], e["blocks"], e["contiguous"]):
                if remaining <= 0:
                    break
                s.f.seek(s.offset(b))
                chunk = s.f.read(min(stfs_extract.BLOCK, remaining))
                h.update(chunk)
                o.write(chunk)
                remaining -= len(chunk)
        if remaining or h.hexdigest() != sha:
            os.unlink(tmp)
            raise SystemExit("TU sha256 mismatch: " + rel)
        os.replace(tmp, dest)
        print("  %8.1f MiB  %s" % (size / 2**20, dest), flush=True)


def copy_partitions(iso, manifest, data_dir):
    with open(iso, "rb") as f:
        base, items = xiso.entries(f)
        files = {p: (p, start, length, False) for p, start, length, is_dir in items if not is_dir}
        for n in range(4):
            pkg = "%s0000000%d" % (TITLE, n)
            rel = PART_DIR + pkg
            if rel not in files:
                raise SystemExit("Disc 1 is missing " + rel)
            start, length = files[rel][1], files[rel][2]
            fd, tmp = tempfile.mkstemp(prefix=pkg + "-", suffix=".stfs", dir="/tmp")
            os.close(fd)
            try:
                remaining = length
                f.seek(base + start * xiso.SECTOR)
                with open(tmp, "wb") as o:
                    while remaining:
                        chunk = f.read(min(CHUNK, remaining))
                        if not chunk:
                            raise SystemExit("short read: " + rel)
                        o.write(chunk)
                        remaining -= len(chunk)
                print("  unpacking %s (%.1f MiB)" % (pkg, length / 2**20), flush=True)
                s = stfs_extract.Stfs(tmp)
                for path, e in s.paths(s.entries()):
                    out_rel = pkg + "/" + path
                    expected = manifest.get(out_rel)
                    if expected is None:
                        continue
                    size, sha = expected
                    if e["dir"] or e["size"] != size:
                        raise SystemExit("partition entry mismatch: " + out_rel)
                    dest = os.path.join(data_dir, "user", "0000000000000000", TITLE, "00000002",
                                        pkg, *path.split("/"))
                    os.makedirs(os.path.dirname(dest), exist_ok=True)
                    h = hashlib.sha256()
                    remaining = size
                    with open(dest + ".part", "wb") as o:
                        for b in s.blocks(e["start"], e["blocks"], e["contiguous"]):
                            if remaining <= 0:
                                break
                            s.f.seek(s.offset(b))
                            chunk = s.f.read(min(stfs_extract.BLOCK, remaining))
                            h.update(chunk)
                            o.write(chunk)
                            remaining -= len(chunk)
                    if remaining or h.hexdigest() != sha:
                        raise SystemExit("partition sha256 mismatch: " + out_rel)
                    os.replace(dest + ".part", dest)
                    print("  %8.1f MiB  %s" % (size / 2**20, out_rel), flush=True)
            finally:
                os.unlink(tmp)


def main():
    if len(sys.argv) != 6:
        raise SystemExit(__doc__)
    disc1, disc2, tu, data_dir, expected_txt = sys.argv[1:]
    exp = load_expected(expected_txt)
    os.makedirs(os.path.join(data_dir, "game"), exist_ok=True)
    os.makedirs(os.path.join(data_dir, "update"), exist_ok=True)
    os.makedirs(os.path.join(data_dir, "user"), exist_ok=True)
    os.makedirs(os.path.join(data_dir, "spirv"), exist_ok=True)
    os.makedirs(os.path.join(data_dir, "logs"), exist_ok=True)

    print("[1/3] Disc 2 game files", flush=True)
    copy_iso_tree(disc2, exp["disc2"], os.path.join(data_dir, "game"))
    print("[2/3] Title Update 27", flush=True)
    copy_tu(tu, exp["tu"], data_dir)
    print("[3/3] Disc 1 install partitions", flush=True)
    copy_partitions(disc1, exp["part"], data_dir)
    print("DONE", flush=True)


if __name__ == "__main__":
    main()
