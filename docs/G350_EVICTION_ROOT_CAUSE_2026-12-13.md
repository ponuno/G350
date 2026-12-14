# G350: the transition fault is caused by render-target eviction (proved)

Date: 2026-12-13. Board: RK3326, 1 GB, libmali g29p1 + kbase r54p3.

## Experiment

New knob `GTAV_NATIVE_SKIP_DRAW_FRAMES=a:b` drops native draws (and therefore the target creation
they do) inside a guest-frame window; the guest keeps emulating and streaming. Combined with
`--gtav_native_target_budget_mb=512 --gtav_native_target_idle_frames=300
--gtav_native_target_pool_mb=0` (eviction effectively off) this gives a clean A/B on eviction.

| configuration | last frame reached | target cache | outcome |
|---|---|---|---|
| draws on, eviction on (budget 40, pool 32, aged) | 2250 | `released 48 idle targets (~158 MB)` | JOB_READ_FAULT at the release |
| draws off in 2000..2800, eviction on | 2700 | `released 48 idle targets (~158 MB)` at 2700 | JOB_READ_FAULT |
| draws off in 2000..3000, **eviction off** | **3000+** | no release lines | passed the transition |
| draws on again at 3001 (same run) | 3002 | — | JOB_READ_FAULT from slot 1 during the resume |

The second row is the decisive one: with **zero draws** the run still dies exactly at a target-cache
release. The third row shows that removing eviction lets the same guest frames run to the end of a
1000-frame window without a single job fault. Draws, shaders, textures, indirect draws, ring and
resolves are therefore all innocent.

## What eviction does that can fault a job

`EvictTargets()` (backend.cpp):
1. nulls the target's descriptor and queues the descriptor index for reuse,
2. retires the views and framebuffers,
3. returns the texture to the pool or to the per-slot deferred-free list.

The deferred frees are per frame slot (`SwapFrameState`) and are released after that slot's fence,
and the pool now refuses textures retired less than `kFramesInFlight` frames ago, so neither can
hand a destroyed image to the GPU. What is left is the descriptor/state side: the same descriptor
index is rewritten for a new texture while a frame in flight still binds it, and the command buffers
of the in-flight frames were recorded against the previous texture (layout/format/desc set contents).
On this blob that shows up as `JOB_READ_FAULT` (job status 0x42) rather than a validation error.

## Resume behaviour

At frame 3001 the world draws start again; the backend reports
`frame 3002 lost draws: 88 pipelines compiling` (the shader preload is off, so the first world frame
compiles ~88 pipelines, ~17 ms each on this driver) and the job fault returns during that burst.
Memory at that point: RSS 800 MB, `MemAvailable` 171 MB, heap 207 MB live.

So the next two things to fix, in order:
1. **Safe eviction**: rewrite descriptor sets per frame (or keep a per-slot copy of the set) so a
   frame in flight never sees an index that now belongs to another texture, and do not evict a
   target that the present path still samples. Until then: eviction off.
2. **Resume without a compile burst**: pre-create the world's pipelines during the skip window
   (`gtav_native_async_pipelines` already warms 100; the burst needs ~600) or keep the preload on
   for the run and pay its 115 MB only while draws are skipped.

With eviction off and the skip window the guest reaches 3000+ on 1 GB; that is the first
configuration where the world transition itself is no longer the blocker.
