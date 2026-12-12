# G350: open driver switch — panfrost/PanVK works, the emulator needs geometryShader

Date: 2026-12-13, end of session.

## What changed

The GPU was always running on the Arm proprietary stack:

* Vulkan ICD `/usr/share/vulkan/icd.d/mali.json` → `/usr/lib/mali/libMaliVulkan.so.1` (blob `g29p1`)
* kernel `mali_kbase r54p3-02eac0` (UK 11.46) — a *different* DDK branch from the userspace blob
* DT node `gpu@ff400000`: `"rockchip,px30-mali", "arm,mali-bifrost"` — taken by `mali_kbase`, whose
  module alias is `of:N*T*Carm,mali-bifrost`

Blacklisting `mali_kbase` (`/etc/modprobe.d/zz-g350-panfrost.conf`) and rebooting makes the open
driver bind:

```
panfrost ff400000.gpu: mali-g31 id 0x7093
[drm] Initialized panfrost 1.4.0 for ff400000.gpu on minor 1
/dev/dri/renderD128
```

and PanVK loads with `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1`:

```
deviceName = Mali-G31 MC1
driverName = panvk
driverInfo = Mesa 26.2.7
apiVersion = 1.0.354
```

The docs' "Vulkan 1.3 for G31" is the Mesa *main* branch; the installed 26.2.7 release reports 1.0 on
Bifrost v7 (the driver clamps per architecture; the ICD json api_version is irrelevant — 1.0/1.1/1.2/
1.3 all report 1.0.354). PanVK on v7 is experimental in this build.

Features on this PanVK: independentBlend, sampleRateShading, depthClamp, bufferDeviceAddress,
storage buffers/images, 256 sampled images — yes; `geometryShader` — **no**; `multiDrawIndirect` — no.

## Why the port did not start on PanVK

```
Vulkan device 'Mali-G31 MC1' doesn't support geometryShader, but vulkan_require_geometry_shader=true
Couldn't choose a compatible Vulkan physical device or initialize a Vulkan logical device
Unable to create graphics provider
```

This is the **emulator's** requirement, not the native renderer's (rect lists have a CPU fallback).
With `--vulkan_require_geometry_shader=false` the device is created, and the run then dies with a
CRASH SIGNAL inside the binary/panvk before the first frame — the next thing to debug (get a stack
trace with symbols; panvk is open, so this is fixable).

## How to revert to the blob

    rm /etc/modprobe.d/zz-g350-panfrost.conf && reboot

## State for the next session

* Work is committed; `handoff/g350` is NOT pushed (no token in this WSL).
* The board is left on panfrost; nothing is running.
* Watchdog/panic settings: `panic=15`, `softlockup_panic=1`, `hung_task_panic=1` (a wedge reboots the
  board itself; they may need re-applying after a reboot).
