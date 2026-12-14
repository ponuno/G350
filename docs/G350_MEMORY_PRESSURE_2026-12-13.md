# G350: the world-transition failure is memory pressure, not (only) a GPU fault

Date: 2026-12-12/13. Board: RK3326, 1 GB, libmali g29p1 + kbase r54p3.

## What the instrumentation showed

1. `GTAV_FLUSH_NEW_FB=1 GTAV_FLUSH_EVERY_DRAW=1 GTAV_FLUSH_FROM_FRAME=2100 GTAV_FLUSH_EXIT=1`
   submits and waits after every draw from frame 2100 and exits at the first faulted submit.
   Result: **no faulted submit at all**. The last logged draw is frame 2209, and then the process
   disappears with no log line, no `DEVICE_LOST`, no crash handler output.
2. `dmesg` in the same window is a wall of `systemd-journald: Under memory pressure, flushing caches`.
3. The backend's own low-memory detector fired 20 times:
   `[native] low memory: caches shrink to half their budgets` (trigger: `MemAvailable < 320 MB`).

So the process is killed while it is still inside a normal, successful submit stream. The kill is
not a Vulkan error: it is the kernel/Mali OOM path (the blob's notifier kills the process instead of
returning `VK_ERROR_OUT_OF_DEVICE_MEMORY`), which is why there is no SIGSEGV, no crash handler and
no `DEVICE_LOST` latch. The earlier `JOB_READ_FAULT` storms start in the same window, so they are
best explained as the same pressure (reclaimed/purged GPU pages) rather than as a bad binding.

## Budget at the time of the failure

    --gtav_native_target_budget_mb=96
    --gtav_native_target_idle_frames=120
    --gtav_native_target_pool_mb=192     (recycled target textures kept alive)
    --gtav_native_texture_budget_mb=8
    --gtav_native_buffer_budget_mb=1
    --gtav_native_render_scale=0.5
    GTAV_GUEST_PAGEOUT_MB=32 / 30 frames

Peak: guest ~250 MB + guest page cache + libs ~120 MB + OS ~175 MB + targets ~77 MB + target pool
(up to 192 MB) + textures + staging (writeback buffer 8 MB) + pipeline caches.

## Change under test

    --gtav_native_target_budget_mb=40
    --gtav_native_target_idle_frames=30
    --gtav_native_target_pool_mb=32
    --gtav_native_texture_budget_mb=6
    GTAV_GUEST_PAGEOUT_MB=96 / 30 frames
    + GTAV_NATIVE_SHOT_DIR=/storage/logs/shots GTAV_SHOT_SECS=10   (PPM evidence)

and every `replay frame` log line now carries `rss <MB>, avail <MB>` so the peak is measured, not
guessed.

## Consequence for the plan

* Chasing `JOB_READ_FAULT` by bisecting draws/targets cannot converge while the board is inside the
  OOM path: the same run draws 1 or 688 draws per frame depending on how much got reclaimed.
* The renderer must keep the *whole* footprint (guest + GPU + staging) under ~700 MB, or refuse work
  (skip draws/targets) before the driver kills the process.
* If the reduced budgets let the transition pass, the next step is to bring resolves back class by
  class and check the PPM frames in `/storage/logs/shots/`.
