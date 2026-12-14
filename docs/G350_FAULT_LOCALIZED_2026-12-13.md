# G350: the world-transition fault is localized to a single draw — and it is not the draw

Date: 2026-12-13. Board: RK3326, 1 GB, libmali g29p1 + kbase r54p3.

## Method that worked

`GTAV_FLUSH_NEW_FB=1 GTAV_FLUSH_EVERY_DRAW=1 GTAV_FLUSH_FROM_FRAME=<N> GTAV_FLUSH_EXIT=1`

Every draw becomes its own `end()+submit()+bounded wait`. The renderer logs the draw before the
wait and exits (no core, no livelock) at the first submit whose fence does not signal. That keeps
the console alive: the blob otherwise segfaults inside `vkQueueSubmit` on the next submit after a
fault and the board can hang.

Two bugs had to be fixed before the method worked:

1. **Flush state invalidation.** `flush_list` ends the command list, submits and calls `begin()`:
   the pipeline layout, pipeline, descriptor sets, vertex buffers and viewports are gone. The
   backend's cached `DrawState` still claimed they were bound, so the next draw skipped
   `setPipeline` and crashed in `plume::VulkanCommandList::setGraphicsDescriptorSet` on a null
   `activeGraphicsPipelineLayout`. Crash trace (symbolized):
   `DrawImpl -> setGraphicsDescriptorSet -> SIGSEGV`. Fixed with `InvalidateDrawState()` after
   every flush.
2. **Vertex fetch past the copied buffer.** `capture.cpp` takes the vertex-buffer size from the
   guest's 24-bit size field, while GTA V's index buffers regularly reach past it (e.g. 2500
   vertices declared, indices up to 2671). The Xenos fetch returns zeros there; the Mali blob reads
   real memory and reports `JOB_READ_FAULT`. The copies are now padded to the highest index the
   draw actually fetches (zeros for snapshots/inline data, real guest bytes for raw streams).

## Result

    flush after draw 9: frame 2258 vs E7F6A413B57ED4B3 ps A5F6332962DD5894
                        count 148 index false targets 1 depth false ... prim 13
    [error] flush segment unfinished after 2 s (GPU job lost?); last draw: frame 2258 vs E7F6A413B57ED4B3
    [error] flush fault: exiting to keep the device alive

The same draw succeeded at frames 2256 and 2257 with identical bindings. With
`GTAV_NATIVE_SKIP_VS=E7F6A413B57ED4B3` the fault simply moved on (crash in `vkQueueSubmit` at
frame 2279, other shaders `A8BA83E00B031FDE` / `9CD7831F07F2BB73`). So the fault is not a property
of one shader or one draw: it is a property of the frame state during the transition burst.

Correlation: the burst is exactly when `EvictTargets` runs (`released 48 idle targets (~158 MB)`)
and when `MemAvailable` falls under 320 MB. The same picture in every run so far: faults start at
the first frame that does evictions + heavy target creation.

Not yet excluded: target eviction / texturue pool (the deferred-free path), and memory pressure
itself (kbase purging pages of buffers that a job still reads).

## Memory findings (measured, not guessed)

* `SpirvPreload` loaded **3636 files / 103.3 MB** of SPIR-V and created **3618 VkShaderModule**
  objects ahead of use, holding them all: heap 287 MB with 1 draw/frame.
  `GTAV_NO_SHADER_PRELOAD=1` → heap 172 MB (saves ~115 MB).
* Fresh budgets (render scale 0.35, target 24 MB, texture 4 MB, pool 8 MB, pager 256 MB/5 frames
  under pressure): RSS 648-694 MB, `MemAvailable` 318-320 MB at frame 2250 instead of 236.
* Every `replay frame` line now logs `rss`, `avail`, `heap live/arena`.

## Next experiments (in order)

1. Power cycle (the no-eviction run hung the board).
2. Keep eviction but **defer target destruction by 3 frames** instead of relying on the fence
   (cheap: keep a ring of retired targets and destroy the oldest only when the frame counter has
   moved past the number of frames in flight). If faults vanish, eviction was the bug.
3. If they persist, disable eviction for one run with render scale 0.35 and a 512 MB target budget
   (memory now fits after dropping the shader preload) to separate eviction from pressure.
4. Then: return resolves class by class and capture `GTAV_NATIVE_SHOT_DIR` PPMs as evidence.
