# GTA V recomp on ROCKNIX / BattleXP G350 (RK3326, Cortex-A35, Mali-G31, 1 GB)

Status: host build complete, AArch64 runtime and game library built from the user's own
Disc 1 + Disc 2 + TU27, device dependencies checked, shader SPIR-V generated on the PC.
The first on-device frame and the memory measurements are the next step.

## Fixed revisions

| Tree | Revision | Note |
|---|---|---|
| `gtav-recomp` | `2a76184f563e4b604a88bea8eeed1334e77f3220` | the revision `gtav-recomp-linux-aarch64.patch` was written for |
| `rexglue-sdk` | `f5337cdc` (v0.10.0) | `rexglue-sdk-gtav-linux.patch` |
| `plume` | `0ce184b` | `plume-gtav.patch` |
| `XenosRecomp` | `990d03b` | `xenosrecomp-gtav.patch` |
| ROCKNIX | 20261201 (official) | kernel 7.1.2, glibc 2.44, 4 KiB pages |

`git apply --check` result: the G350 patch applies to `2a76184`. It does **not** apply
cleanly to tag `v0.5.0` (`24a19cc`): `gtav/src/native/textures.cpp` and
`tools/game_dll/build_game_dll.py` changed upstream. The G350 worktree therefore stays on
`2a76184` until those two hunks are rebased.

## Merged with upstream v0.6.0-linux (branch `g350-v060`, worktree `/home/vasya/gtav-merge`)

The port now sits on `v0.6.0-linux` (base `2a76184`), with the G350 changes re-applied on top:
the set-4 ring path (`.img`/`.ssbo` markers, `SpirvSet4Kind`, texel/SSBO layouts), the 16-vertex-
input limit and the stride-16 64 KB zero stream (Mali), `GTAV_NO_SHADER_PRELOAD`, whole-block
constant swap, the 64 MB default thread stack, `GTAV_FORCE_BC_DECODE`, the texture size clamp and
the own-window WSI/pump in `renderer.cpp`.

v0.6.0 needs newer dependency *patches* than the ones on `2a76184` (the upstream tags ship them):

| Tree | Revision | Patch (from this tree) | Installed to |
|---|---|---|---|
| `rexglue-sdk` | `f5337cdc` (v0.10.0) | `rexglue-sdk-gtav-linux.patch` (mnk context API, `pad_remap`, deferred-list hooks) | `/home/vasya/rexglue-v060/out/install/linux-arm64` |
| `plume` | `0ce184b` | `plume-gtav.patch` (`resetAhead`, `trackedLayout`, `resolveBarriers`, ...) | `/home/vasya/plume-v060` (symlinked as `thirdparty/plume`) |
| `XenosRecomp` | `990d03b` | `xenosrecomp-gtav.patch` | unchanged (`thirdparty/XenosRecomp`) |

`tools/g350/aarch64-toolchain.cmake` now takes the SDK prefix from `GTAV_SDK_PREFIX` (default:
the v0.6.0 install above). Build:

```sh
cmake -S /home/vasya/gtav-merge/gtav -B /home/vasya/gtav-merge/build-merge -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/home/vasya/gtav-merge/tools/g350/aarch64-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="-march=armv8-a -mtune=cortex-a35" \
  -DCMAKE_C_FLAGS="-march=armv8-a -mtune=cortex-a35" \
  -DCMAKE_PREFIX_PATH=/home/vasya/rexglue-v060/out/install/linux-arm64 \
  -DGTAV_FORCE_BC_DECODE=ON -DGTAV_GAME_DLL=ON -DGTAV_LLVM_NM=/usr/bin/llvm-nm-20 \
  -DGTAV_NATIVE_VALIDATION=OFF -DGTAV_XR_BIN=/home/vasya/gtav-g350/build/xenosrecomp/XenosRecomp/XenosRecomp \
  -DREXGPU_XENOS=/home/vasya/rexglue-v060/out/install/linux-arm64/lib/librexgpu-xenos.so
cmake --build /home/vasya/gtav-merge/build-merge -j 8
```

An older SDK (without the mnk context API) still builds: the PC keyboard/mouse support
(`pc_controls.cpp`, `native/controls.cpp`, the vehicle fps switch) is then compiled out
(`-DGTAV_NO_MNK_PC`, detected automatically; force with `-DGTAV_MNK_PC_CONTROLS=OFF`).

## Host build (WSL2 Ubuntu, clang 20, Ninja)

The AArch64 sysroot is a copy of the ROCKNIX userspace with Debian trixie development
headers (glibc 2.41 headers/libs; the device has glibc 2.44, so every symbol resolves).
`aarch64-toolchain.cmake` targets `aarch64-linux-gnu` with
`-march=armv8-a -mtune=cortex-a35 -mno-outline-atomics`, `ld.lld-20`, and the sysroot.

```sh
# SDK: host tools + AArch64 runtime
cmake -S rexglue-sdk -B rexglue-sdk/out/build/linux-arm64 -G "Ninja Multi-Config" \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/aarch64-toolchain.cmake -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=$PWD/rexglue-sdk/out/install/linux-arm64 \
  -DREXGLUE_ENABLE_TRACY=OFF -DSDL_WAYLAND=ON -DSDL_X11=OFF -DSDL_KMSDRM=OFF \
  -DSDL_ALSA=ON -DSDL_PULSEAUDIO=OFF -DSDL_PIPEWIRE=OFF -DSDL_TESTS=OFF
cmake --build rexglue-sdk/out/build/linux-arm64 --config Release -j 12
cmake --install rexglue-sdk/out/build/linux-arm64 --config Release

# gtav_fast (no game code inside), for AArch64
cmake -S gtav -B build-g350 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/aarch64-toolchain.cmake -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="-march=armv8-a -mtune=cortex-a35" \
  -DCMAKE_CXX_FLAGS="-march=armv8-a -mtune=cortex-a35" \
  -DCMAKE_PREFIX_PATH=$PWD/rexglue-sdk/out/install/linux-arm64 \
  -DGTAV_GAME_DLL=ON -DGTAV_FORCE_BC_DECODE=ON
cmake --build build-g350 -j 12
```

Codegen and the game library (codegen output is copied first because the build script
replaces `gtav_pch.h`):

```sh
cp -a data/build/generated/default data/build/generated-aarch64
python3 tools/game_dll/build_game_dll.py /usr/bin data/build/generated-aarch64 \
  build-g350/game_interface runtime --linux-aarch64 --simde rexglue-sdk/thirdparty/simde -j 12
```

Codegen check against `tools/release/expected.txt`: 811/811 `gen` hashes match.

`readelf` results: `gtav_fast`, `gtav_game.so`, `librexruntime.so` and
`librexgpu-xenos.so` are ELF64 AArch64; interpreter `/lib/ld-linux-aarch64.so.1`;
highest required symbol is `GLIBC_2.38` (device 2.44). `ldd` on the device resolves every
dependency (`libX11-xcb`, `libxcb`, `libwayland-client`, `libstdc++`, `libgcc_s`, `libc`);
the local `libstdc++.so.6`/`libgcc_s.so.1` are shipped next to `gtav_fast` because the
build sysroot is older than the device.

## Device probe (ROCKNIX 20261201)

- `RK3326`, 4 cores, 981 MB RAM, 56 GB `/storage` (41.6 GB free), no swap configured,
  `/dev/shm` 490 MB, page size 4096.
- Vulkan instance 1.4.359 with `VK_KHR_wayland_surface`, `VK_KHR_swapchain`.
- ICD: ARM Mali blob `libMaliVulkan.so.1`, Mali-G31, API 1.3.303, driver g29p1-12eac0.
- `textureCompressionBC=false`, `textureCompressionETC2=true`,
  `textureCompressionASTC_LDR=true`; no `descriptorIndexing`,
  `shaderSampledImageArrayNonUniformIndexing`, `descriptorBindingPartiallyBound`,
  `runtimeDescriptorArray`; `sparseBinding=false`.
- Sway session: `XDG_RUNTIME_DIR=/run/0-runtime-dir`, `WAYLAND_DISPLAY=wayland-1`.
- `vkcube` selects the Mali-G31 Wayland WSI and runs; `grim` can capture the output.

This is why the build uses `-DGTAV_FORCE_BC_DECODE=ON`, render scale 0.5, and the 96/32 MiB
texture/buffer budgets.

## Shaders

Shaders are game-derived and are **not** in the repository. They were generated on the PC
from the same installed data with `gtav_fast` + XenosRecomp + dxc, then copied to
`data/spirv`: 3618 `.spv` files and 48 `.indirect` markers (the complete expected set),
including the `ps_D258EBE32001470C_tiles2.spv` variant.

On the device the runtime runs with `--gtav_native_compile=false`; any shader that is still
missing is written to `data/shader_cache/<name>.bin` because the run script also passes
`--gtav_native_save_missing_shaders=true`. Pull those `.bin` files and run
`tools/g350/compile_shaders.py CACHE DATA/spirv WORK -j N` on the PC; it uses the same
XenosRecomp/dxc arguments and reproduces the runtime variants.

## Run

```sh
cd /storage/roms/ports/gtav-g350
export XDG_RUNTIME_DIR=/run/0-runtime-dir WAYLAND_DISPLAY=wayland-1
sh run_measured.sh /storage/roms/ports/gtav-g350/runtime \
                   /storage/roms/ports/gtav-g350/data
```

`run_measured.sh` writes `data/logs/run-<stamp>.log` and
`data/logs/monitor-<stamp>.csv` (VmRSS, VmSwap, Pss when available, MemAvailable, SwapFree,
`/dev/shm`, `pgmajfault`, `pswpin`, `pswpout` once per second).

The external data tree is the output of `tools/g350/install_data.py` from the user's own
Disc 1/Disc 2 ISOs and the TU27 STFS package: `data/game`, `data/update`, `data/user`
with the four `545408A7...` install partitions. It is 16.4 GiB and stays outside the
repository.
