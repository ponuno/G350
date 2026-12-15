# GR52 Mali draw crash experiments

The guard run on 187896e recorded 1,499 shader pre-draw markers and 1,498
post-draw markers. The same 1280x384 rectangle with flags 111 completed on
guest frame 1402. Frame 1403 completed 13 shader draws before the crash.
The backend counter increments at entry to Execute, whereas rtrace uses the
guest frame index. In this run backend 1404 corresponds to guest 1403.

## Half-scale scene composition on 6e3fe00

The local-depth frame 1856 has a lit 640x360 scene at pair 40 (06AA0000).
Draw 862 produces a uniform downsample at pair 41. Draw 880 produces
zero RGBA before resolve at pair 59. Draw 881 precedes the HUD. All three
bind the pair 40 texture at s5. The board BDA shaders use a 1024x1024
placeholder for image size, including the integer fetch coordinates
and clamp bounds. This can cause out-of-range fetches. Constant UVs or
other inputs could still explain the black frame.

Keep the PR 11 binary and board corpus. From the repo root, use the ZIP
captured from the board. The WSL shader corpus has a different ABI.

```sh
python3 tools/g350/gr52/patch_scene_size.py gr52_shader_samples_board.zip gr52_scene.zip
```

Extract the generated ZIP into a separate directory on GR52. Keep
scene_size/ and hdr_scene.spv beside the runner. Run one mode per process
from this directory. All three inherit boundary-local-depth at 0.5 scale.
Back up runtime_candidate27/logs/gr52_local_depth/ between runs. Wait for
a fresh frame 1856 and both strip success flags before collecting files.
The runner remains offscreen. Its monitor can exit before the game.
Each live run needs its temporary shader links under /tmp until game exit.
If the monitor misses exit, those files may remain until reboot.

1. `sh run_gr52_evicttest.sh boundary-size` corrects five size expressions
   in C352 and one in 38FB for s5 only. Check RGB variation in the pair
   41 destination, both sides of 59, and the final shot.
2. If 59 stays black, `sh run_gr52_evicttest.sh boundary-hdr` replaces
   only 38FB with a direct pixel-coordinate read of s5.
3. If the scene still disappears, `sh run_gr52_evicttest.sh boundary-hdr-final`
   replaces only 040C at the last full-screen pass. Both probes use fixed
   exposure and approximate gamma. Magenta indicates an invalid compact
   slot. The replacements apply by shader hash across frames.

The ZIP builder checks the input hashes before using audited SPIR-V IDs.
Keep generated game modules local. To reproduce the diagnostic module
from this directory with glslangValidator and SPIRV-Tools, run

```sh
glslangValidator -V --target-env vulkan1.1 -Os -o hdr_scene.spv hdr_scene.frag
spirv-val --target-env vulkan1.1 hdr_scene.spv
```

Update the runner digest if the local compiler produces different bytes.

## Local guest textures after 040e511

The combined frame 1856 capture preserved recognizable geometry on all
four targets. All 1015 guest draws used uploaded indices below 64. Yet
1000 had a nonzero fetch address mapped to a fallback. Configured fetches
can be unused. The lighting preview at pair 37 had a single RGB color,
and both previews of pair 59 were black. Remapping an existing binding
cannot recover a texture whose upload was deferred.

From the repo root, refresh both Plume files, rebuild, and deploy the
candidate and runner together. Keep the original spirv_bda.

```sh
cp patches/plume/plume_vulkan.h patches/plume/plume_vulkan.cpp thirdparty/plume/
cmake --build build-g350 --target gtav_fast -j 12
```

Start with `sh run_gr52_evicttest.sh boundary-local`. Look for
`local_textures=true`, `one=1` and `[gr52-local]`. Collect the entire
`runtime_candidate27/logs/gr52_local/` directory, including shots. If
needed, compare separate launches against the existing boundary-mrt run.

| Mode | Guest texture cache | Depth resolves | Output under logs |
| --- | --- | --- | --- |
| boundary-mrt | global slots | skipped | gr52_strip64 |
| boundary-local | local IDs | skipped | gr52_local |
| boundary-mrt-depth | global slots | enabled | gr52_mrt_depth |
| boundary-local-depth | local IDs | enabled | gr52_local_depth |

In local mode cached guest textures bypass the global slot reserve and
descriptor-pressure eviction. The existing byte-budget eviction remains.
This can increase memory use, upload time and descriptor-set creation.
Local IDs 256–2303 in draws.txt are CPU references for one frame. Only
the value after > goes to a shader. A pair like 318>9 is expected.
limit_misses counts requests beyond 2048 local views. deferred counts
reserve-based deferrals only. Other failures and unresolved cubes can
still yield nulls. The uploaded indices must remain below 64.

Compare `src_range` and `dst_range` in index.txt for pairs 06–13, 28,
37 and 59. Each comma-separated interval covers one stored channel in
RGBA order over finite preview samples before absolute value and clipping.
Only present channels are listed. HDR data above one clips to white in
pairs.ppm, and the preview omits alpha.

## Combined GR52 test after PR 9

On GR52, multiViewport is disabled and maxViewports is 1. In the 1856
capture the one-viewport run showed geometry on all four G-buffer targets
(pairs 06–13). Pair 37 was a uniform color. Draw 733 configured slots
225, 224, 226 and 227 for fetches 7–10, beyond the original 64-entry
guest arrays. Configured fetches alone do not prove shader accesses.
The remapping-only capture had black G-buffer previews.

For a quick test keep the PR 9 binary and original spirv_bda. Deploy only
the updated runner and use `sh run_gr52_evicttest.sh boundary-mrt`. This
forces a single viewport, remaps high guest indices, keeps the boundary
waits and takes the strip and shot in one frame. It reuses the strip64
output path. Archive the previous run first. Check for one=1 in [gr52-vp]
and guest64=true resolve_boundary=true at startup. Save the whole
runtime_candidate27/logs/gr52_strip64 directory as a fresh ZIP along with
the [gr52-vp] line. Check for geometry in 06–13, then compare 28, 37,
39–41, 59 and the live front buffer. The previews can clip HDR values.

For subsequent builds refresh **both** vendored Plume files. The new
device limit applies automatically to every mode, even without the flag.
An updated boundary-strip64 therefore also uses one viewport on GR52.

```sh
cp patches/plume/plume_vulkan.h patches/plume/plume_vulkan.cpp thirdparty/plume/
cmake --build build-g350 --target gtav_fast -j 12
```

Compare PR 9 or later ZIPs with Python 3, one frame per archive.

```sh
python3 tools/g350/gr52/inspect_strip.py gr52_strip_vp.zip gr52_mrt.zip
```

Distinct RGB counts refer to the displayed 160x90 previews. The last
shader is a timeline marker and may have targeted another surface.

## Historical PR 9 comparison on the original binary

The 1856 capture on GR52 had 62 pairs. Pairs 06–13 showed zero sampled
RGB in the four G-buffer targets. Pairs 39 and 40 showed a horizon-like
gradient in EDRAM 2D0, resolved to 06AA0000 (slot 181). Pair 41 wrote a
uniform rectangle into that target. The last source preview (61) matched
37 byte-for-byte, and the renderer selected the live front buffer. These
are downsampled previews. Adjacent pairs can be unrelated passes.

These were the independent tests before the device limit became automatic.

1. `sh run_gr52_evicttest.sh boundary-strip64` combines the working boundary
   with guest64. The previous guest64-only run failed before capture.
   Collect `logs/gr52_strip64/` under runtime_candidate27, including shots.
2. If the scene remains missing, `sh run_gr52_evicttest.sh boundary-strip-vp`
   keeps original guest indices and forces one Vulkan viewport/scissor for
   both pipeline creation and dynamic state. The guest repeats the same
   viewport for each MRT. The attachment count stays unchanged. Collect
   `logs/gr52_strip_vp/`. Check stderr for `[gr52-vp]` in both runs. Without
   multiViewport enabled, Vulkan requires one viewport and scissor.
3. `boundary-strip` still uses the original settings and now logs bindings.

Every strip includes draws.txt, limited to about 4 MiB. Match the cumulative
draw number with index.txt, and match target slots **and generations**.
For example, rt1=300/69/g9 identifies EDRAM base, global slot and allocation
generation. s0=06AA0000/181>4 means fetch 0 names that guest address, the
backend selected global slot 181 and uploaded index 4. /null means no
non-reserved descriptor for that fetch. A configured fetch need not be
sampled by the shader. Compare the draws just before each changed surface,
including mask, depth control, viewport, clip rectangle and shader hashes.
Pair numbers and slot allocations can vary across launches.

## Locate the first black surface on 100c9ed

Cache, depth and batch variants all reached 1856 with a similar small
lower-left fragment. The cache run still deferred hundreds of lookups.
Use one boundary-strip run with the original spirv_bda. In WSL, from
the repository root, update the vendored Plume source before building.

```sh
cp patches/plume/plume_vulkan.h patches/plume/plume_vulkan.cpp thirdparty/plume/
cmake --build build-g350 --target gtav_fast -j 12
```

Deploy the candidate and runner together. On the board run
`sh run_gr52_evicttest.sh boundary-strip`. This uses the original boundary
settings, including the 32-slot reserve and skipped depth resolves. The
first eligible frame at or after 1856 gets a matching offscreen shot and a
strip. Wait for the [gr52-strip] line and the screenshot file to finish.
Under /storage/roms/gtav/runtime_candidate27/logs collect these files.

- gr52_strip/frame_1856/index.txt
- gr52_strip/frame_1856/pairs.ppm
- shots/native_001856.ppm (unless GTAV_NATIVE_SHOT_DIR overrides it)

Use the actual guest frame from the log if 1856 was skipped. Copy results
before another run as a repeated frame number reuses its filenames.

Each 320x90 row shows two 160x90 previews of entire surfaces just after a
resolve and before its clear. Source is on the left, destination on the
right. Check the guest rectangle and offset for partial copies. Follow
front=true entries and the final live/held selection. A held frame can
differ from the latest live resolve. An intermediate surface may contain
normals, masks, or exposure data rather than a recognizable scene.

The probe uses texture-to-buffer copies, one reusable 8 MiB readback
allocation, and existing boundary waits. It adds barriers and CPU work on
one frame. Up to 96 pairs are kept. Depth, multisampled sources, in-pass
copies and nonzero mip/face indices are excluded. Check the index for
oversize, busy or unsupported pairs. Counts are nearest-neighbour samples
out of 14400 per side. nz excludes alpha, bad marks invalid RGB in magenta,
peak is the largest absolute RGB component. Previews clamp magnitudes to
one, so dark HDR data can look black even when nz is positive. No depth
or alpha conclusions can be drawn from the strip alone.

## Verify shader bounds before testing

On 06cb2be, PSResolve declared 64 sampled images while the backend allocated
256 slots. Both observed source indices (69 and 228) exceed the old shader
bound. Rebuild the native headers with DXC, including when using prebuilt
headers. Check the actual generated shader from the repository root.

```sh
cmake --build build-g350 --target gtav_fast -j 12
python3 tools/g350/gr52/check_texture_heap.py build-g350/native_shaders/native_resolve_ps.h
```

Expect `{256: 1}` for the native header. **Keep the external guest corpus at
its original 64 slots on GR52.** The migrated spirv_bda_256 corpus triggered
a separate compiler crash at frame 0 (+0x1c5457c). The native 256-slot
PSResolve compiled and ran on this same device. The guest crash does not
establish a general driver limit. To audit a copy without modifying it, run
`python3 tools/g350/gr52/check_texture_heap.py spirv_bda`.

## Scene diagnostics after 808d828

On GR52, guest64 crashed at 1376. Boundary reached at least 1994, with
almost black offscreen captures at 1856 and 1984. This is a working
checkpoint for comparison. The crash mechanism is still unknown.

Keep the original spirv_bda and deploy the rebuilt binary and runner together
after the current run. Use one mode per launch. Compare the same part of the
scene, including a capture after frame 2500 if possible.

| Command | Difference from boundary |
| --- | --- |
| `sh run_gr52_evicttest.sh boundary` | Reference with per-frame counters sampled every 30 guest frames. |
| `sh run_gr52_evicttest.sh boundary-cache` | Reserve 8 slots. At 8 or fewer free slots, aim for 12 after retirement. |
| `sh run_gr52_evicttest.sh boundary-depth` | Enable depth resolves. This path previously crashed on Mali, so test separately. |
| `sh run_gr52_evicttest.sh boundary-batch` | Speed experiment. Split on the first shader resolve per frame and after intervening guest draws. May reintroduce the crash. |

Start with boundary-cache. The old policy blocks new uploads at 32 free
slots and below 64 free slots attempts to recover 128 via LRU. When targets
occupy 224 slots this can empty the cache every frame. The smaller reserve
can cause target overflow, so check for heap-full warnings. It does not
change descriptor lifetime or shader bounds.

Compare `[gr52-scene]` in the .log with the matching PPM. Resident counts
cached guest textures with a real descriptor, excluding resolved surfaces.
Deferred counts blocked lookup attempts, including repeat requests. Depth
draws count completed CPU draw calls for shader depth resolves. Splits and
grouped count restarts and skipped restarts in that frame. These counts
do not establish which texels the GPU sampled.

For another PPM during any running test, use
`touch /storage/roms/gtav/runtime_candidate27/logs/shot_request`.
Wait for the file to be consumed before requesting another capture.

## Earlier command buffer and guest index tests

Start with `sh run_gr52_evicttest.sh guest64`. This preserves the original
guest binaries. When a draw would pass indices above 63, the renderer builds
a local table and rewrites just its upload copy of the 96 texture indices.
The null slots and sampler indices stay unchanged. The Vulkan layout remains
256 entries wide and unused entries reference a fallback view. The extra
allocations and descriptor writes can add time and memory pressure.

If the same crash occurs, run `sh run_gr52_evicttest.sh boundary` separately.
Starting at guest frame 1200 this submits the preceding commands and waits
for their fence **before** each shader resolve. A successful wait resets the
same command buffer and records the resolve with fresh bindings. This can
be slow. An open occlusion query prevents the split. The combined mode
`guest64-boundary` is available if both changes need to be tested together.
These three modes force the original /storage/roms/gtav/spirv_bda directory.

Look in stderr immediately before the failure.

- `[gr52-prefix]` reports cumulative guest draw calls in this frame, the last
  emitted guest VS/PS hashes, how many prepared draws referenced slots >=64
  (high), the maximum original slot (max), compact set allocations (compact)
  and the current query index (-1 means none). These are fetch-table entries,
  not proof that a shader sampled them. Zero hashes mean no guest draw yet.
- `prefix-submit` followed by `prefix-restarted` confirms the prefix fence
  signalled and the command list restarted. Check whether the draw still fails.
- `prefix-not-split` means this resolve was not isolated.
- Exit 90 with no restart means the preceding submission failed to signal
  within 15 seconds or the device was lost. Check the log for device_lost.
  Exit 92 indicates that the callback received a different recording list.
  Timing changes and cache effects can also shift a crash.

## Run one mode per launch

Rebuild gtav_fast and deploy **both** the binary as runtime_candidate27/gtav_fast_candidate
and the updated run_gr52_evicttest.sh to /storage/roms/gtav. Run from that directory
over SSH. Leave offscreen capture enabled to keep Wayland presentation out of the test.

| Command | What changes |
| --- | --- |
| `sh run_gr52_evicttest.sh guest64` | Remap guest draws into the original shader bounds. |
| `sh run_gr52_evicttest.sh boundary` | Fence and restart before shader resolves. |
| `sh run_gr52_evicttest.sh guest64-boundary` | Combine both probes. |
| `sh run_gr52_evicttest.sh control` | Compare with the existing renderer. |
| `sh run_gr52_evicttest.sh single` | Use a separate layout with one sampled image for single-sample color PSResolve draws. |
| `sh run_gr52_evicttest.sh single-transfer` | Transfer eligible regions and use the single-image shader for conversions. |
| `sh run_gr52_evicttest.sh pitch` | Separate pitches for single-sample color base 000 (storage format 0) and depth base 020. |
| `sh run_gr52_evicttest.sh transfer` | Use image copies for compatible single-sample color resolves, preserving the destination outside the rectangle. |
| `sh run_gr52_evicttest.sh snapshot` | Copy bound texture and sampler sets on first write and keep older versions through the frame fence. |
| `sh run_gr52_evicttest.sh serial` | Use a single mutex for backend graphics pipeline creation and indexed and non-indexed draws. |
| `sh run_gr52_evicttest.sh both` | Enable both experiments. |

In single mode look for `single_resolve=true` and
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
Previous tests used control, pitch and transfer separately.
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

## Detail loss after pair 37

For the 8c9f0ae hdr-final capture, compare the character in pair 37 with
pair 39. Draw 772 uses the first full-screen RGB write to the same target
and binds the resolved scene at s2. Its pixel shader occurs once in this
frame. To isolate its contribution, place skip_772.spv and the updated
runner beside the existing hdr_scene.spv and run
`sh run_gr52_evicttest.sh boundary-hdr-early`. This retains hdr-final
and discards fragments of ps_1A4A7DB0275E9875 across the run. Check pairs
37, 39, 40 and 61 against hdr-final. Other effects may disappear too.
Use the same capture directory and stop the process after capture.
Rebuild skip_772.frag with the same glslang options as hdr_scene.frag.

## Base color detail probe

Place hdr_detail.spv and the updated runner beside skip_772.spv from PR 13.
Run `sh run_gr52_evicttest.sh boundary-hdr-detail` and archive the same
gr52_local_depth directory after capture. Compare the floor, lettering,
counter and character edges with hdr-early. At frame 1856 draw 881,
s2 maps to slot 30 (pairs 08/11), while s9 maps to a smaller surface at
the same guest address. The probe mixes the s2 base color into dim HDR
pixels as an approximation. Expect possible incorrect lighting or ghosting
if the binding or alignment changes. The stock postprocessing remains bypassed.

```sh
glslangValidator -V --target-env vulkan1.1 -Os -DGR52_DETAIL -o hdr_detail.spv hdr_scene.frag
spirv-val --target-env vulkan1.1 hdr_detail.spv
```

## Arch-R display check over SSH

With the game stopped, run `sh show_gr52_frame.sh` from the directory
containing the script. It opens the saved local-depth shot at frame 1856
on a temporary Sway workspace for 20 seconds. An optional first argument
selects a different PPM and a second sets the timeout in seconds (1–300).
Use the same account as the compositor. GR52_RUNTIME_DIR, GR52_DISPLAY
and GR52_SWAYSOCK override the Arch-R session defaults. The script needs
swaymsg and one of swayimg, mpv with wlshm, or ffplay with Wayland SDL.
An installed viewer may lack PPM support. Keep the terminal output if
the picture fails to appear. No game settings are changed.

This checks the display session independently of Vulkan. The HDR runner
still suppresses swapchain presentation with GTAV_NATIVE_OFFSCREEN_CAPTURE.
A successful still image does not establish live presentation.

## Direct Wayland on Arch-R

Keep hdr_detail.spv and skip_772.spv beside the runner. From SSH run
`sh run_gr52_evicttest.sh direct` with ES on workspace 1. This keeps the
SDK headless while the native Vulkan window presents. The runner matches
the exact app_id gtav_fast_candidate and title GTA V, moves the window
to gr52-game, focuses it and enables fullscreen. The launch PID is used
for process management only. Verify the window is visible and focused
before comparing FPS. A covered window can stall presentation and give
misleadingly high frame rates.
It waits for game exit. Ctrl+C requests termination. On exit it returns
to workspace 1 if gr52-game still has focus. The input_hold script remains
enabled for comparable runs. Check temperatures during the test.

Compare with `sh run_gr52_evicttest.sh direct-fast` in a separate run.
This enables existing transfer copies where compatible and groups adjacent
shader resolves without intervening guest draws. Keep the baseline if
images regress or the driver faults. No speedup is assumed.

Both modes work with the PR 14 candidate. Rebuild and deploy gtav_fast
for optional [gr52-time] lines in the game log. Compare matching world
frames across runs using FPS, [gr52-scene] and the 30-frame mean fence
wait and split count. Wait time includes queued work and submitter delays.
It overlaps existing resolve timing and does not measure recoverable
synchronization overhead alone. The final frame fence is excluded.

### Frame budget for visible direct runs

Rebuild gtav_fast and run direct-fast with the window visible. Keep the
game log for three consecutive [gr52-budget] samples in the world. The
runner already exports GTAV_GR52_TIMING. Each sample covers 30 intervals
between render-thread submissions. Check for presentation stalls before
comparing windows. The first interval is omitted.

The following wall times in ms/frame sum to total within rounding.

- gap covers time from the previous submission through entry into slot
  retirement, including producer delays, pacing and any skipped frames.
- retire covers Retire(slot), and setup covers preparation before recording.
- draw includes guest draw handling, cache work and driver calls.
- resolve_no_fence excludes intermediate fence waits. fence matches the
  same window in [gr52-time]. Keep per-draw flush diagnostics off.
- other_record covers remaining recording work, including clears.
- acquire covers swapchain acquisition. tail covers submission and final
  display preparation outside acquisition.

These intervals measure the render thread. GPU work overlaps CPU work.
Do not add hitch counters, cache misses or GPU timestamps to this total.

### Bulk compact-set writes

Refresh all three Plume files before building. The descriptor set virtual
interface changed, so rebuild its consumers together.

```sh
cp patches/plume/{plume_render_interface.h,plume_vulkan.h,plume_vulkan.cpp} thirdparty/plume/
cmake --build build-g350 --target gtav_fast -j 12
```

Deploy the candidate and runner together. Keep the existing detail shaders.
Compare visible direct-fast and direct-bulk runs on this same binary.
The latter enables GTAV_GR52_BULK_SETS. It writes the identical 256 slots
in one Vulkan update per newly allocated compact set, including the null
tail. Other layouts and unsupported implementations retain scalar writes.

Compare [gr52-sets] samples at the same guest frames. bulk should equal
sets in direct-bulk and be zero in direct-fast. compact_ms includes index
mapping, set allocation and initialization. It is part of draw_ms. Both
are single-frame values sampled every 30 frames. Compare [gr52-budget]
averages separately and check the visible scene for rendering changes.

### Bounded rectangle chains

Rebuild gtav_fast with PR 19 Plume files and deploy the updated runner.
Run `sh run_gr52_evicttest.sh direct-chain` with the same shaders as
direct-bulk. This experimental mode adds GTAV_GR52_CHAIN. From guest
frame 1600 it can omit up to four intermediate submissions per segment
when a single three-vertex rectangle separates eligible color shader
resolves. The first split remains mandatory outside an active query.
A new destination, depth, MSAA, multiple subresources, bound heap writes
since the last split, or a diagnostic capture prevent the new grouping.
Existing zero-draw grouping and transfer copies remain enabled.

Compare visible gameplay at frames 1790–1850 against direct-bulk.
The chained field in [gr52-scene] counts omitted submissions due to
this new rule. Check total time and retire alongside fence and draw.
Keep the log and stderr if the original Mali draw crash returns.
Use direct-bulk to disable the experiment without rebuilding.

### Reuse compact descriptor sets after frame completion

Rebuild gtav_fast with the PR 19 Plume files and deploy the updated runner.
Run `sh run_gr52_evicttest.sh direct-pool` to add GTAV_GR52_POOL_SETS to
direct-chain. Each frame slot retains up to 512 compact sets, including
their Vulkan layouts and pools. Excess allocations use normal retirement.
Only FrameComplete resets the cursor. Every checkout rewrites all 256
entries. The pool retains its high-water allocation until backend shutdown.

On visible world frames compare [gr52-sets] reused (checkouts from previous
frames), pooled (retained capacity), sets and compact_ms. Compare total,
draw, retire, fence and available RAM with direct-chain. Check for stale
textures, especially across scene changes. Switch back to direct-chain
to disable reuse. Keep startup failures separate from world measurements.

### Small R16F resolve series

Rebuild gtav_fast and deploy the runner. Run
`sh run_gr52_evicttest.sh direct-series` with the direct-pool shaders.
GTAV_GR52_SERIES allows up to four joins within 64 guest draws of a
split for repeated 128 or 256 square R16G16_SNORM to R16_FLOAT conversions
from the same source generation. This targets pairs 14–27 of the archived
frame 1856. The existing chain eligibility checks still apply.

Compare [gr52-scene] series, chained and splits with direct-pool, plus
total, fence, retire and draw on visible frames. Check shadows and lighting.
The series counter counts joins, not the number of source textures.
Switch back to direct-pool if the Mali fault returns or visuals regress.
