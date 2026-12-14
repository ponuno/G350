# GR52 Mali draw crash experiments

The guard run on 187896e recorded 1,499 shader pre-draw markers and 1,498
post-draw markers. The same 1280x384 rectangle with flags 111 completed on
guest frame 1402. Frame 1403 completed 13 shader draws before the crash.
The backend counter increments at entry to Execute, whereas rtrace uses the
guest frame index. In this run backend 1404 corresponds to guest 1403.

## Run one mode per launch

Rebuild gtav_fast and deploy **both** the binary as runtime_candidate27/gtav_fast_candidate
and the updated run_gr52_evicttest.sh to /storage/roms/gtav. Run from that directory
over SSH. Leave offscreen capture enabled to keep Wayland presentation out of the test.

| Command | What changes |
| --- | --- |
| `sh run_gr52_evicttest.sh control` | Trace the existing guard path with the new binary. |
| `sh run_gr52_evicttest.sh snapshot` | Copy bound texture and sampler sets on first write and keep older versions through the frame fence. |
| `sh run_gr52_evicttest.sh serial` | Use a single mutex for backend graphics pipeline creation and indexed and non-indexed draws. |
| `sh run_gr52_evicttest.sh both` | Enable both experiments. |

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
