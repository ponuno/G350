#!/usr/bin/env python3
"""Compile dumped G350 shader containers to SPIR-V on the PC.

The G350 cannot run XenosRecomp/dxc (x86-64 tools, small RAM). Run the game
with --gtav_native_compile=false --gtav_native_save_missing_shaders=true, pull
DATA/shader_cache/*.bin here, then:

  python3 tools/g350/compile_shaders.py DATA/shader_cache DATA/spirv WORK_DIR -j 12

It uses tools/native/shader_census.py for the base shaders and reproduces the
runtime's kVariants (the _tiles2 shader) from the translated HLSL.
"""
import argparse
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
XR = ROOT / "build/xenosrecomp/XenosRecomp/XenosRecomp"
DXC_DIR = ROOT / "thirdparty/XenosRecomp/thirdparty/dxc-bin"
DXC = DXC_DIR / "bin/x64/dxc-linux"

# Keep in sync with gtav/src/native/shader_compiler.cpp kVariants.
VARIANTS = [
    {
        "shader": "ps_D258EBE32001470C",
        "suffix": "_tiles2",
        "find": "r0.y = select(r0.y > 0.0, c255.x, c255.y);",
        "replace": "r0.y = c255.x;",
        "find2": "oC0.z = select(r0.w > 0.0, r1.x, c255.z);",
        "replace2": "oC0.z = select(r0.w > 0.0, max(r1.x, 0.0625), c255.z);",
    },
]


def compile_hlsl(hlsl, out, pixel):
    args = [str(DXC), "-T", "ps_6_0" if pixel else "vs_6_0", "-HV", "2021",
            "-all-resources-bound", "-spirv", "-fvk-use-dx-layout",
            "-Wno-ignored-attributes", "-Qstrip_debug"]
    if not pixel:
        args.append("-fvk-invert-y")
    args += ["-Fo", str(out), str(hlsl)]
    env = dict(os.environ, LD_LIBRARY_PATH=str(DXC_DIR / "lib/x64"))
    return subprocess.run(args, env=env).returncode == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cache")
    ap.add_argument("spirv")
    ap.add_argument("work")
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count())
    a = ap.parse_args()
    cache, spirv, work = map(pathlib.Path, (a.cache, a.spirv, a.work))
    spirv.mkdir(parents=True, exist_ok=True)
    work.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ, GTAV_XR=str(XR))
    rc = subprocess.run([sys.executable, str(ROOT / "tools/native/shader_census.py"),
                         str(cache), str(work), "-j", str(a.jobs)], env=env).returncode
    if rc:
        print("shader_census failed", rc, file=sys.stderr)
        return rc

    made = 0
    for f in (work / "spirv").glob("*.spv"):
        shutil.copy2(f, spirv / f.name)
        made += 1
    for f in (work / "spirv").glob("*.indirect"):
        shutil.copy2(f, spirv / f.name)

    for v in VARIANTS:
        hlsl = work / "hlsl" / (v["shader"] + ".hlsl")
        if not hlsl.exists():
            continue
        text = hlsl.read_text()
        for find, repl in ((v["find"], v["replace"]), (v.get("find2"), v.get("replace2"))):
            if not find:
                continue
            if text.count(find) != 1:
                print("variant %s: line not found once: %s" % (v["shader"], find), file=sys.stderr)
                return 1
            text = text.replace(find, repl)
        out_hlsl = work / "hlsl" / (v["shader"] + v["suffix"] + ".hlsl")
        out_hlsl.write_text(text)
        pixel = v["shader"].startswith("ps_")
        out_spv = spirv / (v["shader"] + v["suffix"] + ".spv")
        if not compile_hlsl(out_hlsl, out_spv, pixel):
            print("variant compile failed:", v["shader"] + v["suffix"], file=sys.stderr)
            return 1
        print("variant", out_spv.name)
        made += 1

    print("compiled/copied %d SPIR-V files to %s" % (made, spirv))
    return 0


if __name__ == "__main__":
    sys.exit(main())
