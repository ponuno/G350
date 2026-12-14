# G350: the transition is passable; the first world frame after a long GPU idle is the new wall

Date: 2026-12-13. Board: RK3326, 1 GB, libmali g29p1 + kbase r54p3.

## What now works

`GTAV_NATIVE_SKIP_DRAW_FRAMES=a:b` (drop native draws inside a guest-frame window) plus
`GTAV_NATIVE_NO_EVICT=1` plus the tight budgets (scale 0.35, textures 4 MB, no shader preload)
lets the guest run through the whole world transition:

```
replay frame 3300: 0 drawn ... rss 792 MB, avail 180 MB
replay frame 3450: 0 drawn ... rss 825 MB, avail 180 MB
replay frame 3600: 0 drawn ... rss 825 MB, avail 178 MB      <- end of the window
LOWMEM 0                                                     <- no low-memory shrink at all
```

No target/texture releases, no `JOB_READ_FAULT`, no OOM. So the transition content itself is fine;
the fault was the *eviction* path (and the draw burst while resources churn).

## The new wall: resuming draws after the window

Resuming draws at 3600 faults in the first frame — and it is **not** a specific draw:

* the faulting draw changes between runs (frame 2258 `E7F6…`, frame 3601 `9483…`/`9CD7…`/`3959…`);
* skipping the reported shader just moves the fault to the next draw;
* disabling eviction, deferred clears, and changing target row math do not help.

One fix did help: the draw state is frozen while the window drops draws, so on the first drawing
frame the backend reset the cached framebuffers/bindings:

```cpp
RetireFramebuffers();
for (auto*& c : bound_color) c = nullptr;
bound_depth = nullptr;
InvalidateDrawState();
```

With that reset the first world frame executed **15 real world draws** (indexed, depth, 1002/168/384
indices) instead of dying on the first one. The fault then moved into one of the next submits.

Behaviour so far: a *short* window (600..1000) resumes fine, a *long* one (2000..3600, ~13 min of
GPU idle) faults within the first ~15 draws of the resume frame regardless of their content. That
points at the blob's state after a long idle (power/clock/tiler reset), not at our resources — but it
is not proven yet. The 2000..2800 run needed a power cycle (the board hung), so the idle-length
sweep is not finished.

## Other bugs fixed today

* `vkCreateSwapchainKHR` failure (`No compatible surface formats were found`, error -3 under memory
  pressure) returned a null swap chain and the renderer dereferenced it → SIGSEGV. Now logged and
  guarded (`CreateFramebuffers`, the frame loop, the init path).
* Target height was computed as `ceil(y + h) + 1`: a 720-row viewport became a 721-row target, so
  the resolve path (720) and the draw path (721) kept recreating each other at the transition
  (`target … grows 720 -> 721 rows`). Both paths now use `ceil(y + h)`.

## Next steps

1. Power cycle (the last run hung the board).
2. Idle-length sweep: window 2000..2200, 2000..2400, 2000..2600 with the state reset; find whether
   the resume fault depends on the idle length. If it does, keep the GPU busy during the window
   (a 1x1 clear or a tiny blit every frame) instead of dropping all work.
3. If resuming works, capture `GTAV_NATIVE_SHOT_DIR` PPMs — first pictures of the open world.
