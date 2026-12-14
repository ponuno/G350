# GR52 Mali draw crash experiments

The guard run on 187896e recorded 1,499 shader pre-draw markers and 1,498
post-draw markers. The same 1280x384 rectangle with flags 111 completed on
guest frame 1402. Frame 1403 completed 13 shader draws before the crash.
The backend counter increments at entry to Execute, whereas rtrace uses the
guest frame index. In this run backend 1404 corresponds to guest 1403.

## Verify shader bounds before testing

On 06cb2be, PSResolve declared 64 sampled images while the backend allocated
256 slots. Both observed source indices (69 and 228) exceed the old shader
bound. Rebuild the native headers with DXC, including when using prebuilt
headers. Check the actual generated shader from the repository root.

```sh
cmake --build build-g350 --target gtav_fast -j 12
python3 tools/g350/gr52/check_texture_heap.py build-g350/native_shaders/native_resolve_ps.h
```

Expect `{256: 1}`. External guest modules are separate. Audit a local copy
of the deployed corpus with `python3 tools/g350/gr52/check_texture_heap.py spirv_bda`.
If the report lists 64, use a fresh directory for an optional migration.

```sh
python3 tools/g350/gr52/check_texture_heap.py spirv_bda --output spirv_bda_256
python3 tools/g350/gr52/check_texture_heap.py spirv_bda_256
```

The script only expands fixed 64-element sampled image arrays at set 0 binding 0
with direct SPIR-V decorations. It preserves unrelated constants and sidecars.
Runtime or unknown sizes need separate review. Keep the original directory.
After copying the new directory to the board, select it for one run with
`GTAV_GR52_SPIRV_DIR=/storage/roms/gtav/spirv_bda_256 sh run_gr52_evicttest.sh control`.

## Run one mode per launch

Rebuild gtav_fast and deploy **both** the binary as runtime_candidate27/gtav_fast_candidate
and the updated run_gr52_evicttest.sh to /storage/roms/gtav. Run from that directory
over SSH. Leave offscreen capture enabled to keep Wayland presentation out of the test.

| Command | What changes |
| --- | --- |
| `sh run_gr52_evicttest.sh control` | Test corrected shader bounds and attachment extents first. |
| `sh run_gr52_evicttest.sh single` | Use a separate layout with one sampled image for single-sample color PSResolve draws. |
| `sh run_gr52_evicttest.sh single-transfer` | Transfer eligible regions and use the single-image shader for conversions. |
| `sh run_gr52_evicttest.sh pitch` | Separate pitches for single-sample color base 000 (storage format 0) and depth base 020. |
| `sh run_gr52_evicttest.sh transfer` | Use image copies for compatible single-sample color resolves, preserving the destination outside the rectangle. |
| `sh run_gr52_evicttest.sh snapshot` | Copy bound texture and sampler sets on first write and keep older versions through the frame fence. |
| `sh run_gr52_evicttest.sh serial` | Use a single mutex for backend graphics pipeline creation and indexed and non-indexed draws. |
| `sh run_gr52_evicttest.sh both` | Enable both experiments. |

Try control first. In single mode look for `single_resolve=true` and
`single-source`. The logged src index still identifies the original target.
The isolated shader binds its view directly at index zero. Descriptor sets
stay alive until the frame fence and contribute to the snapshots count.
Check for any remaining `undersized attachment` or pipeline creation errors.

The default is control. All modes force direct command recording while keeping async
compilation enabled. Serial can be very slow. Snapshot adds CPU work and memory use.
If a snapshot set cannot be allocated the diagnostic exits with code 91. The monitor
ends after 30 minutes and does not stop the game. Wait until the game exits or stop it
normally before another launch. Keep the same data, input and cache settings across runs.

## Interpret the results

Keep the matching logs/gr52_guard_MODE_*.log, .err and .trim. Check the startup
[gr52] line in .log to confirm the new binary. In .err the [gr52] line just before
shader-pre-draw records the following fields.

- guest and backend identify the same operation on the two timelines.
- src and dst are sampled descriptor indices. 3 means fallback. The destination
  framebuffer is a separate object. free is immediately allocatable capacity.
- active counts graphics pipeline creation calls at the sample instant. It must
  be zero under serial. pending counts entries in the pipeline job map, including
  completed jobs awaiting collection. The lost draw count can include repeated keys.
- bound_writes counts writes to previously bound sets 0 and 1 this frame. It must
  be zero in snapshot mode. snapshots counts retained copies in this frame.
- A retiring bound resource error in .log identifies a texture or view still
  referenced by the current heap at fence retirement. Snapshot mode also clears
  that slot. This check covers the parked retirement lists only.

Compare the last matching pre/post markers. Repeat any apparent success through
guest frame 2500 and inspect the shot requested after 1800. A changed failure
point alone is inconclusive. Serial changes compiler throughput and timing, and
does not serialize unrelated driver calls. Snapshot covers sets 0 and 1 only.

## Target growth and partial resolves

Both serial and snapshot crashed on eb5936b with sampled indices 69 and 224.
Use control on the new binary first, then pitch and transfer separately.
All modes include the growth, layout retirement and allocation failure fixes.
Pitch mode changes memory use, allocation order and sharing between pitches.
Transfer mode leaves conversions, depth, MSAA, mip chains and cubes on their
existing paths. Look for an rtrace transfer line followed by post-branch.
A later crash on a conversion draw still needs investigation.

The trace prints flags in hexadecimal. 111 selects color slot 1 (0x111 & 7).
Read [gr52-src] in stderr to identify its actual EDRAM base, guest pitch,
host dimensions and generation. Match gen to the first field of new in
[gr52-target]. Both old and new use generation/descriptor/host-size.
Generation numbers are local to the backend instance. A repeated descriptor
number alone does not establish texture identity. Check the log for
undersized attachment warnings. The framebuffer address is the Plume wrapper.
