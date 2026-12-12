# G350: the transition fault — full exclusion matrix (2026-12-13)

Every experiment below uses the same failing window (guest frames ~2100-2300, first world draws),
scale 0.25, textures 4 MB, max dim 8, `GTAV_NO_SHADER_PRELOAD=1`, `MemAvailable` 250-310 MB.

| knob / hypothesis | result |
|---|---|
| `GTAV_NULL_TEXTURES` (no guest textures sampled) | still faults |
| `GTAV_RING_SSBO=0` | still faults |
| `GTAV_NATIVE_SKIP_ALL_RESOLVES=1` | still faults |
| `GTAV_SKIP_INDIRECT=1` (indirect vertex fetch shaders) | still faults |
| `GTAV_NATIVE_NO_EVICT=1` (target + texture caches) | still faults |
| `GTAV_NATIVE_SKIP_ALL_DRAWS=1` | **survives to frame 4050** |
| `GTAV_NATIVE_SKIP_DRAW_FRAMES=2000:3600` (0 draws) | **survives to 3600**, `LOWMEM 0` |
| `--gtav_native_fetch_resolves=false` | still faults |
| `--gtav_native_defer_clears=false` | still faults |
| `--gtav_native_async_pipelines=false` | still faults |
| `GTAV_NO_PIPELINE_WARMUP=1` | still faults (heap −40 MB) |
| `GTAV_SKIP_FEEDBACK=1` (sample of a bound attachment) | no feedback draw exists; still faults |
| target row math `ceil(y+h)` instead of `+1` | still faults (bug fixed anyway) |
| vertex copy padded to the highest fetched index | removed a real OOB class, not this fault |
| 1 GB pressure (`MemAvailable` 250-310, `LOWMEM 0`) | not the trigger any more |

Important correction: the indirect-fetch switch is `GTAV_SKIP_INDIRECT`; earlier runs set
`GTAV_NATIVE_SKIP_INDIRECT`, which nothing reads, so that test had never actually run until today
(it still does not fix the fault).

## What this means

The fault is inside the GPU work of the transition draws: with the same resources and no cache
eviction, zero draws survive indefinitely and one draw per frame kills the job within seconds. All
resource-lifetime and configuration hypotheses are excluded, so the remaining candidates are things
only the shader/job itself can see:

* a descriptor (SSBO/texel buffer/constant ring) whose size is smaller than the address the shader
  computes — Mali does not bounds-check storage buffers, so a bad index is a job fault, not garbage;
* an image view/binding combination the blob mis-programs (three container layouts are already
  special-cased in the backend);
* a tiler render-pass configuration the blob mishandles for a specific target shape/format pair.

kbase's `job_fault` debugfs file holds the faulting address but reading it hangs the kernel (it
froze the board and forced a reboot), so the address must be obtained from the driver's dmesg with a
higher debug level or from `regs_history`, not by reading that file.

## Handoff: next three steps

1. **Keep the GPU side busy during the skip window** and resume in stages (draw one in N frames),
   so the world can be inspected and captured even if some draws still fault.
2. **Add `GTAV_NATIVE_SHOT_FALLBACK`**: when `front` is null (resolves skipped), blit the last
   colour target the frame rendered into, so PPM evidence works without resolves.
3. If neither yields a stable picture on this board: implement **device recreation on
   `DEVICE_LOST`** (tear down and re-create device/backend, continue the guest) — the closed blob
   cannot be fixed, only survived — or move to the RK3562, where PanVK is open and the same tiling
   path can be debugged properly.

## Tooling added today

* `GTAV_NO_PIPELINE_WARMUP=1` — the warmer compiles recorded pipelines on 4 threads; disabling it
  saves ~40 MB of heap (useful on 1 GB regardless).
* `GTAV_SKIP_FEEDBACK=1` + feedback warnings — proves whether a draw samples its own attachment.
* `GTAV_NATIVE_NO_EVICT=1` — disables target and texture eviction (diagnostic).
* `GTAV_NATIVE_SKIP_DRAW_FRAMES=a:b` — drops native draws inside a frame window.
* `GTAV_FLUSH_EVERY_DRAW=1 GTAV_FLUSH_FROM_FRAME=a GTAV_FLUSH_EXIT=1` — submit per draw and stop at
  the first faulted submit (needs `GTAV_FLUSH_NEW_FB=1`).
* `replay frame` log now prints `rss`, `avail`, `heap live/arena`.
