# G350: device recreation on a lost job (implemented) and why it has not triggered yet

Date: 2026-12-13. Board: RK3326, 1 GB, libmali g29p1 + kbase r54p3.

## Implemented

* `plume::RenderCommandQueue::isDeviceLost()` — the backend's loss latch becomes queryable.
* `Backend::Shutdown()` and `Backend::LastColorTarget(list, &descriptor)` (the latter transitions the
  colour target the frame wrote last to SHADER_READ for a blit).
* `Renderer::CreateDeviceObjects()` — the whole GPU-object setup extracted from `Init()` so the first
  device and a re-created one go through the same path.
* `Renderer::RecreateDevice(why)` — drains the submit/present workers (bounded, 3 s each), drops the
  backend, lists, fences, swap chain and device, then re-creates everything. If a worker is stuck in
  the lost driver it stops the process instead of destroying objects under it.
* `Retire()` now waits 3 s for a frame fence (was unbounded) and on a timeout raises the recreation
  request; every submit lambda checks `isDeviceLost()` first, so the blob is never submitted into
  after a loss (that submit is what segfaults).
* PPM evidence without resolves: `GTAV_NATIVE_OFFSCREEN_CAPTURE` used to return before the screenshot
  block (so `GTAV_NATIVE_SHOT_DIR` wrote nothing in every run so far). The offscreen path now records
  the blit of the front buffer — or, when resolves are off, of `Backend::LastColorTarget()` — into a
  readback buffer and writes the PPM, waiting for that submit's fence.
* `GTAV_NATIVE_MAX_DRAWS_PER_FRAME=N` — issue at most N native draws per frame so a frame completes
  before the draw that faults the blob (diagnostic to obtain a picture).

Build: `build-g350/gtav_fast`, md5 `5c2e6bb629079a04f2d58f9c85d7b637`.

## Verified on the device (2026-12-13, 06:41) — full chain

```
frame 1800..2250 .. 2361             <- with --gtav_native_record_thread=true
frame 2361 lost draws: 352 pipelines compiling
replay thread stuck in the driver for 30 s; last draw: frame 2361 vs E7F6… count 160 prim 13
device lost (stuck replay thread): re-creating the Vulkan device (a worker is stuck: leaking…)
using Mali-G31 / device caps / init: swap chain 640x480      <- new device up, twice
third device loss: not enough memory to quarantine another device; stopping   (clean exit 94)
```

* The 30 s `DeferredCommandList::FinishTimeout` detects a replay thread blocked inside the driver
  and triggers the recreation from the render thread — the requested mechanism works.
* Two device re-creations completed (`3x using Mali-G31`, `2x device re-created`).
* The process stops cleanly at the third loss instead of hanging or crashing the board.
* No PPM yet: the guest never reaches a shot frame *after* a frame completes (shots at multiples of
  150; the loss is at 2361, the next shot would be 2400).

A bug found on the way, worth naming: `waitForCommandFenceTimeout()` (ours) does not reset the fence
the way plume's unbounded `waitForCommandFence()` does, so every later submit re-signalled a signaled
fence and the blob answered with `DEVICE_LOST` at frame 3. `RenderCommandQueue::resetCommandFence()`
now exists and `Retire()`, the flush path and the offscreen screenshot path call it. That is why the
same build reached frame 2361 instead of dying at frame 3.


    [warning] device lost (lost job): re-creating the Vulkan device
    (process alive 7 minutes later; no SIGSEGV, no board hang)
    vkQueueSubmit: DEVICE_LOST latched; further submissions are skipped   <- the new device faulted too

So the recovery path works: the loss is detected through the driver's latch, the device and every
object are re-created, and the process keeps running. Two things had to be fixed for that:

* the pipeline warmer's four worker threads held the old device and crashed in `std::set<std::string>`
  right after the teardown (`PipelineWarmer::Start` worker). The warmer is now opt-in
  (`GTAV_PIPELINE_WARMUP=1`) — it also costs ~40 MB of heap on a 1 GB board.
* `Retire()`'s fence wait is 120 s (was 3 s): a transition frame legitimately takes 20-40 s here, so
  a short timeout destroyed a *healthy* device at frame 3. Only `isDeviceLost()` triggers recovery.

After the re-creation the same world content faults the fresh device again, so frames stop (submits
are skipped by the latch) but the console stays alive — which is the expected behaviour for a
deterministically bad binding: recovery turns a crash into "no picture", it does not fix the binding.

## Why it does not trigger yet

The failure on this board is not a fence that never signals: the render thread **hangs inside a
driver call while recording**, before any submit:

    replay frame 2550: 0 drawn ... rss 808 MB, avail 180 MB     (skip window ends at 2600)
    ... (log stops; renderer state 1 on frame 2170 in an earlier run)
    mali: t6xx: GPU fault 0x42 from job slot 0/1

`Retire()` never runs for that frame, so `RecreateDevice` is never reached. A watchdog thread cannot
fix it either: the thread is blocked inside libmali and must not keep using the device; the only safe
option would be to abandon it and run a fresh device from another thread, which the single-threaded
renderer does not support today.

Memory at the same moment is also at the wall again (RSS 808 MB, `MemAvailable` 180 MB), and at least
one of these runs ended with a silent kill (no `JOB_READ_FAULT` in dmesg), i.e. the Mali OOM notifier,
not a Vulkan error.

## Next steps

1. Run the frame recording on `--gtav_native_record_thread=true` (the DeferredCommandList already
   exists) and give `DeferredCommandList::Finish()` a timeout. Then the render thread can detect a
   stuck replay thread, call `RecreateDevice` and abandon the old one.
2. Alternatively make a watchdog that watches `last recorded frame` and recreates the device from a
   *second* thread while the renderer is restarted around it (a "renderer host" thread).
3. Keep the memory below ~650 MB RSS at all times (`render_scale` 0.2, texture budget 2 MB) so the
   silent OOM kill cannot be confused with the GPU fault.
