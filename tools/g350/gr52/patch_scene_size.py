"""Generate half-scale s5 overrides from the two known GR52 BDA modules."""
import argparse
import hashlib
from pathlib import Path
import struct
import zipfile

# SHA-256 pins the audited IDs. Each selected uint2 replaces a size query
# for shared + 20 (s5). Leave other 1024 placeholders in these shaders alone.
MODULES = {
    "ps_C3525981588539C8.spv": (
        "711ce00625bce33e55c67a280b9809b10d63d07174467121e5eb5cdf65841e75",
        12, 41, 619, {114, 129, 155, 179, 203}),
    "ps_38FB93E8DA3AC4FB.spv": (
        "71e91a087070211c3d8c0dce4f4a95c88364d48b1fd68a6858f5a877177127de",
        15, 72, 781, {149}),
}


def patch(name, data):
    digest, uint, vec, old, ids = MODULES[name]
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"{name}: expected GR52 board BDA module {digest}")
    words = list(struct.unpack(f"<{len(data)//4}I", data))
    width = words[3]  # module ID bound
    words[3] += 2
    pos = 5
    insert = None
    changed = set()
    while pos < len(words):
        count, op = divmod(words[pos], 65536)
        if op == 54 and insert is None:  # OpFunction
            insert = pos
        if op == 80 and words[pos+2] in ids:  # OpCompositeConstruct
            if count != 5 or words[pos+1:pos+5] != [vec, words[pos+2], old, old]:
                raise ValueError(f"{name}: unexpected size expression")
            words[pos+3:pos+5] = [width, width+1]
            changed.add(words[pos+2])
        pos += count
    if changed != ids or insert is None:
        raise ValueError(f"{name}: missing s5 queries")
    # Two OpConstant definitions before the first function.
    words[insert:insert] = [0x4002B, uint, width, 640, 0x4002B, uint, width+1, 360]
    return struct.pack(f"<{len(words)}I", *words)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board_zip", type=Path)
    parser.add_argument("output_zip", type=Path)
    args = parser.parse_args()
    with zipfile.ZipFile(args.board_zip) as source:
        paths = {Path(p).name: p for p in source.namelist()}
        modules = {n: patch(n, source.read(paths[n])) for n in MODULES}
    with zipfile.ZipFile(args.output_zip, "x", zipfile.ZIP_DEFLATED) as out:
        for name, blob in modules.items():
            out.writestr("scene_size/" + name, blob)
            print(name, hashlib.sha256(blob).hexdigest())
        for name in ("run_gr52_evicttest.sh", "hdr_scene.spv", "skip_772.spv", "hdr_detail.spv"):
            out.write(Path(__file__).with_name(name), name)
