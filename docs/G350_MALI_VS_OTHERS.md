# G350: what makes this Mali different from GPUs the port runs on

Measured on the device (RK3326 / Mali-G31) unless stated otherwise.

## Our stack

| layer | value |
|---|---|
| GPU | Mali-G31 (Bifrost, 1 shader core), ~600 MHz |
| userspace driver | Arm blob `libmali.so.1.10.0`, `g29p1-12eac0` |
| Vulkan ICD | `/usr/lib/mali/libMaliVulkan.so.1`, `api_version 1.3.276`; `vulkaninfo`: 1.3.303, driverVersion 29.1.0, `DRIVER_ID_ARM_PROPRIETARY` |
| kernel | out-of-tree `mali_kbase r54p3-02eac0` (mismatched with the g29p1 userspace) |
| memory | 1 GB total, unified; no dedicated VRAM |

Capabilities that matter (from the earlier `vkenum` run): `bufferDeviceAddress = 1`,
`sparseResidencyBuffer = 0`, `descriptorIndexing = false`, `VK_EXT_external_memory_host` present,
max 256 sampled images per stage.

## What the port needs

Required: `independentBlend`, `sampleRateShading`, `depthClamp`, storage buffers/images, compute.
Optional (fallbacks exist): `geometryShader` (CPU rect expansion), `fillModeNonSolid`,
descriptor indexing, device addresses, sparse residency.

## Driver workarounds already in this tree (each one is a blob defect or limit)

1. An **unused** `SPV_EXT_descriptor_indexing` declaration makes every pipeline fail with
   `VK_ERROR_INITIALIZATION_FAILED` → `strip_descriptor_indexing.py`.
2. `OpImageQuerySize*` in pixel shaders crashes/hangs the blob's shader compiler (behind the PS
   load) → queries replaced by constants or aliased types (`patch_image_query_size.py`,
   `patch_image_query_alias.py`).
3. The blob rejects the wrong descriptor type in set 4 (storage image vs SSBO vs texel buffer):
   the container must match the module's decoration exactly (three layouts in `backend.cpp`).
4. A zero vertex stride is a GPU fault; the dummy stream needs a 4-byte multiple stride.
5. At most 16 vertex attributes (mobile limit); unused inputs must be filled with a dummy stream.
6. A depth-resolve draw (fmt 34 dst from fmt 33 src) **segfaults inside `vkCmdDraw`**
   (libmali +0x19e40f8/+0x199fb1c/+0x3020ec).
7. Resolves into freshly created (new/young) targets fault (`0x42 JOB_READ_FAULT`) — see the
   `GTAV_NATIVE_SKIP_NEW_RESOLVE` / `SKIP_YOUNG_RESOLVE` knobs.
8. A descriptor slot whose view was destroyed **segfaults inside `vkCmdDraw`**; every free must
   null the slot first (`NullDescriptor`).
9. One 1280x720 `CSResolveToMemory` dispatch makes the blob return `DEVICE_LOST`; writebacks must
   be split to <=128x128 tiles.
10. `vkCreateTexture` returns null under GPU memory pressure and the kernel-side OOM notifier kills
    the process; all targets/textures need null guards.
11. After `VK_ERROR_DEVICE_LOST` the blob segfaults on the next submit/wait instead of returning
    the error (we now latch it).
12. Small memory: the world transition needs ~300 MB of render targets on top of the guest's
    ~250 MB and the game's ~120 MB of libraries.

## How the platforms the port is validated on differ

| platform | driver | why it does not hit these |
|---|---|---|
| desktop NVIDIA/AMD/Intel | mature, closed/llvmpipe | immediate-mode GPU; full descriptor indexing/BDA; 8-32 GB; drivers return errors instead of crashing; no tiling-specific resolve path |
| Android Adreno | Snapdragon proprietary / Turnip | tiled too, but far more testing on emulators; 8-12 GB; the port already has Adreno-specific branches |
| Apple | MoltenVK/Metal | a whole separate backend path; the port carries Metal-specific code |
| RK3562 (Mali-G52) | Mesa **PanVK** (Vulkan 1.0, experimental) or libmali GLES only | open-source driver: bugs can be fixed; features are known; tiling still applies |
| RK3326 (ours) | Arm blob g29p1 | closed; kernel/userspace mismatch; bugs 1-11 above are all this blob |

The conclusion is not "Mali is bad" but three concrete properties of *this* stack:

1. **Closed blob with a kernel/userspace version mismatch** — the faults are not fixable, only
   avoidable (skip the draw/resolve that triggers them).
2. **Tile-based rendering** exercises paths a desktop-written renderer does not (in-pass fetch
   resolves, EDRAM tiling, per-tile writebacks), so new defects appear there first.
3. **1 GB unified memory** turns every target/texture cache into a hard budget.

## Consequences for the project

- Fixing the remaining `JOB_READ_FAULT` on this board means finding the specific binding the blob
  cannot handle and avoiding it (as with the depth resolve and the young-target resolve), not
  repairing the driver.
- PanVK on the RK3562 is strategically better: same tiling, but the driver is open and can be
  fixed; it is slower per draw today and Vulkan 1.0-only.
- A platform with a mature driver and >=4 GB (RK3588 with the vendor Vulkan blob, or an x86
  handheld) removes both the driver-defect class and the memory wall.
