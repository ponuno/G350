# G350 port tools

| File | Purpose |
|---|---|
| `g350.sh` | device-side probe/run wrapper (also at the repository root) |
| `aarch64-toolchain.cmake` | Clang 20 cross toolchain for ROCKNIX/Cortex-A35 |
| `gtav-recomp-linux-aarch64.patch` | the port patch (applies to `2a76184`) |
| `rexglue-sdk-g350.patch` | full rexglue-sdk diff (base `f5337cdc`): G350 runtime + zero-copy |
| `diag/` | device-side diagnostics (Vulkan/import tests, pager, run scripts) |
| `install_data.py` | host-side extraction of Disc 1/Disc 2/TU27 into `data/` |
| `compile_shaders.py` | PC-side XenosRecomp + dxc for shader containers dumped on the device |
| `run_measured.sh` | runs the game and samples RSS/PSS/swap/each second |
| `README-original.md` | the original short port README |

Typical flow:

```sh
# PC, from the user's own ISOs and TU27
python3 tools/g350/install_data.py DISC1.iso DISC2.iso tu00000009_00000000 \
    /path/to/data tools/release/expected.txt

# after a device run saved data/shader_cache/*.bin
python3 tools/g350/compile_shaders.py /path/to/data/shader_cache \
    /path/to/data/spirv /tmp/shader-work -j 12

# device
export XDG_RUNTIME_DIR=/run/0-runtime-dir WAYLAND_DISPLAY=wayland-1
sh run_measured.sh /storage/roms/ports/gtav-g350/runtime \
                   /storage/roms/ports/gtav-g350/data
```
