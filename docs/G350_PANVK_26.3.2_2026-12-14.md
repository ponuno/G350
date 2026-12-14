# G350: cross-building PanVK 26.3.2 (2026-12-14)

Goal: replace the packaged Mesa 26.2.7 PanVK with a newer driver to attack the remaining
`TILE_RANGE_FAULT`s coming from guest pixel shaders that read `gl_FragCoord`.

Result: **Mesa 26.3.2 PanVK for aarch64 builds and runs on the board**, but the board's USB
gadget dropped before screenshots could be compared. This document is the exact recipe.

## Why 26.3.2 was not a simple package update

- Arch-R repo-stable has 26.2.7-3 (installed, newest); repo-dev is older (26.1.3).
- Upstream 26.3.2's `src/panfrost/libpan` compiles internal OpenCL shaders with `mesa_clc`,
  so a cross build needs a **native x86 `mesa_clc`** (CLC -> LLVM -> LLVMSPIRVLib -> SPIRV-Tools).
  Building `mesa_clc` for aarch64 is the dead end that stopped the first attempt.

## Host toolchain used (all under /home/vasya, no root)

| Component | Version | Notes |
|---|---|---|
| LLVM / clang | 20.1.8 | Ubuntu packages, shared LLVM |
| LLVMSPIRVLib | 20.1.11 | `libllvmspirvlib-20-dev` extracted to `hostdeps/`; needed a `.pc` with a working prefix (`mk_llvmspirv_pc.sh`) |
| clang headers | 20.1.8 | `libclang-common-20-dev` + `libclang-20-dev` extracted to `hostdeps/` |
| SPIRV-Tools | git master | Ubuntu's is too old (needs KhronosGroup/SPIRV-Tools#5534) |
| bison / flex | 3.8.2 / 2.6.4 | extracted from debs |
| wayland-scanner | 1.26.90 | built from wayland git (`build_wlscanner5.sh`) |

Why a 1.26 scanner while the board has libwayland 1.23.1: wayland-protocols 1.49 (Mesa's
subproject) XML does not validate against the 1.24 DTD bundled in Ubuntu's scanner. The shim
`wayland-scanner-shim.sh` executes the 1.26 binary but reports `1.23.1`, because Mesa's
`unstable-wayland` module insists scanner version == target wayland-client version. The
generated code only uses stable libwayland-client ABI.

Gotchas found the hard way:

1. `-fuse-ld=lld` must **not** be in `c_args`/`cpp_args` (only link args). With it, every meson
   header check fails with `-Werror,-Wunused-command-line-argument`, so `HAVE_ENDIAN_H` is not
   defined and `u_format_gen.h` fails with undeclared `PIPE_FORMAT_GR88_UNORM`.
2. The sysroot glibc has `struct timespec`; add `-DHAVE_STRUCT_TIMESPEC`.
3. `mesa_clc` computes its resource dir from the loaded `libclang-cpp.so` path. Because
   `llvm-config --libdir` points to `/home/vasya/llvm-lib`, symlink `clang/20` there
   (`fix_resdir.sh`), otherwise OpenCL compilation fails with `opencl-c-base.h not found`.
4. `mesa_clc` and `vtn_bindgen2` are only built with `-Dinstall-mesa-clc=true` (no driver uses
   CLC in the native build).

## Build steps

```sh
# host tools
bash tools/g350/mesa-cross/get_hostdeps_persist.sh
bash tools/g350/mesa-cross/get_clang_headers.sh
bash tools/g350/mesa-cross/build_wlscanner5.sh
bash tools/g350/mesa-cross/mk_llvmspirv_pc.sh
bash tools/g350/mesa-cross/mk_wlscanner_pc.sh
bash tools/g350/mesa-cross/update_wlshim.sh

# native mesa_clc (x86)
bash tools/g350/mesa-cross/mesa_native_setup.sh     # meson setup build-native -Dinstall-mesa-clc=true
bash tools/g350/mesa-cross/mesa_clc_build5.sh       # ninja src/compiler/{clc/mesa_clc,spirv/vtn_bindgen2}

# aarch64 panvk
bash tools/g350/mesa-cross/mesa_cross_setup_wl.sh   # -Dmesa-clc=system -Dplatforms=wayland
bash tools/g350/mesa-cross/mesa_cross_build.sh      # -> build-panvk/src/panfrost/vulkan/libvulkan_panfrost.so
bash tools/g350/mesa-cross/stage_2632_stripped.sh   # 120 MB -> 20 MB for the slow USB link
```

`mesa_cross_setup_wl.sh` exports `PKG_CONFIG_PATH_FOR_BUILD=/home/vasya/pc`; when
cross-compiling, meson looks up build-machine dependencies (the wayland scanner) through that
variable, not `PKG_CONFIG_PATH`.

## Patches in this repository

- `patches/mesa-26.3.2_panvk_empty_query_pool.patch` — `vkCreateQueryPool(queryCount = 0)` is
  legal; PanVK asserted `query_count > 0` and rexglue creates an empty pool.
- `patches/mesa-26.3.2_cl_list_no_panfrost.patch` — lets `with_driver_using_cl` ignore panvk.
  Not needed with `-Dmesa-clc=system` (that path sets `with_clc = false` anyway), kept for
  reference.
- `patches/plume_query_pool_timestamp_guard.patch` — `thirdparty/plume` is gitignored; the
  renderer created a timestamp query pool unconditionally, and PanVK v7 correctly rejects
  `VK_QUERY_TYPE_TIMESTAMP` (it reports `timestampComputeAndGraphics = false`). The guard returns
  `nullptr` and the existing `gpu_times_` checks degrade to CPU timing.

## Deploy on the board

```
/storage/panvk/libvulkan_panfrost_2632.so        # the built driver
/storage/panvk/panfrost263.json                  # ICD pointing at it
```

Environment required by the run script (`tools/g350/runs/run_panvk_2632.sh`):

```
VK_ICD_FILENAMES=/storage/panvk/panfrost263.json
PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1
MESA_VK_VERSION_OVERRIDE=1.0
```

`MESA_VK_VERSION_OVERRIDE=1.0` matters: PanVK v7 now advertises Vulkan 1.3, but rexglue loads
every core-1.3 entry point (dynamic rendering, maintenance4) when `apiVersion >= 1.3` and panvk
v7 returns NULL for them, so device creation fails with
`Failed to get all Vulkan device function pointers`.

## Observed result (2026-12-14, 16:49 board time)

- Game starts on the new driver, swap chain 640x480 created, pipelines compile.
- `replay frame 1950`: 1 drawn, 0 new pipelines, rss 617 MB, avail 256 MB; process alive.
- `dmesg`: 68 `TILE_RANGE_FAULT` up to that point (stock 26.2.7 reached ~199 by frame 2100).
- The USB-NCM gadget then dropped (host: `USB\VID_0000&PID_0002` descriptor error), so no
  screenshots were taken and the fault count at frame 2600+ is unknown.

## Next

1. After the board is re-plugged: rerun `run_panvk_2632.sh`, let it pass frame 2600, capture two
   `logs/shot_request` screenshots and compare hashes with the stock-driver white frame
   (`7b0a6fe7...`).
2. Count `TILE_RANGE_FAULT` at the same frame number on both drivers to decide whether the
   FragCoord lowering actually changed.
3. If faults persist, the next step is a guarded "no timestamp / no empty pool" release build of
   the driver plus a targeted look at `pan_nir_lower_fs_inputs.c` and the tiler job setup.
