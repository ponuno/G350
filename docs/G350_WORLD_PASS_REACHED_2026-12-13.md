# G350: the world colour pass IS reached at a 128-draw cap (dump matches the wrong slot)

Date: 2026-12-13. Frame 3500, `MAX_DRAWS_PER_FRAME=128`, `--gtav_native_dump_rt=0x2D0`, no
`DUMP_ANY`.

## Evidence from commands.txt (the dump frame's own command log)

```
draw prim=4 n=6    idx=false rt=1 [641/0 2D0/14 600/0 480/0] pitch=560 msaa=0 depth=false@000 vs=94835F2B2E4D96BD
draw prim=4 n=522  idx=true  rt=1 [000/1 2D0/14 600/0 480/0] pitch=160 msaa=1 depth=true@020  vs=3959A0DA4045C394
draw prim=4 n=1497 idx=true  rt=1 [000/1 2D0/14 600/0 480/0] pitch=160 msaa=1 depth=true@020  vs=9CD7831F07F2BB73
draw prim=4 n=297  idx=true  rt=1 [000/1 2D0/14 600/0 480/0] ...
```

So within the first 128 draws of the frame the renderer executes real world draws into the scene
colour target **EDRAM base 0x2D0, format 14** (with a depth attachment `020`, MSAA 1, 128x128
viewport / 560x720 surface). This is the pass that was previously assumed to be out of reach — it is
not; 128 draws is enough.

## The remaining defect: the snapshot goes to the wrong attachment

The dump of that same frame wrote `index.txt` with `addr=DDDD0000 fmt=33 160x720` (a depth target) and
shadow targets (fmt 20), never the `2D0/14` colour attachment. `DumpTarget()` is called with
`color[dump_slot]` where `dump_slot` is the first target whose **regs base** matches `dump_rt`; for
these draws rt1 is `2D0` and it is an *MSAA alias* target, so the slot that gets dumped is not the
one the draws actually render into (the msaa alias bookkeeping stores the single-sample target in a
different map entry).

Next fix: dump the resolved/alias target for the matched slot (`msaa_aliases` / the single-sample
target behind `color[dump_slot]`), and log `dump_slot`, its base and format in the snapshot line.

Everything else stands: 128 draws is stable (5100+ frames), 256 hangs the kernel, resolves hang the
driver, and the on-screen viewer shows whatever the dumped colour target contains.
