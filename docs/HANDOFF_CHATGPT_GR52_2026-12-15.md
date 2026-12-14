# HANDOFF for ChatGPT — GTA V native renderer on GR52 MINI (RK3562 / Mali-G52) — 2026-12-15

## TL;DR / the one problem to solve

The port boots, loads the game, runs the custom SPIR-V corpus, reaches the world transition
(guest frames 1350+) and executes hundreds of frames with **zero GPU faults**, but it reliably
**SIGSEGVs on the CPU inside the closed Mali blob (`libmali.so.1`, g29p1-12eac0) during
`vkCmdDraw` from `Backend::Impl::Resolve` — or from `BlitTo` when `GTAV_RESOLVE_USE_BLIT=1` is on**.

Exact stack (identical every run):

```
/usr/lib/libmali.so.1(+0x19e5480)     <- faulting instruction: ldrb w0, [x0, #12]; x0 = [x26, #1304]
/usr/lib/libmali.so.1(+0x19a0d1c)      (return address after call to 0x19e5060)
/usr/lib/libmali.so.1(+0x301a50)       (inside internal draw helper called from plume drawInstanced)
gtav_fast_candidate(+0x1b22d4)         Backend::Impl::Resolve -> list->drawInstanced(3,1,0,0)
gtav_fast_candidate(+0x17d3b8)         Backend::Execute
gtav_fast_candidate(+0x158f3c)         Renderer::Present
gtav_fast_candidate(+0x156cf8)         Renderer::ThreadMain
```

`BlitTo` variant stack: `+0x1b54d0` (BlitTo drawInstanced) / `+0x1b2104` (Resolve).

### Strongest lead: descriptor-heap exhaustion (NOT yet verified on hardware)

Right before every crash the log is full of:

```
[warning] [native] texture descriptor heap full (234 cached textures); resource left unbound
...
[warning] [native] texture descriptor heap full (237 cached textures); resource left unbound
```

- The run scripts set **`GTAV_NATIVE_NO_EVICT=1`**, which turns off both target and texture
  eviction (`EvictTargets`, `EvictTextures`, `EvictTexturesOverBudget`).
- `kTextureDescriptors = 256`; during the world transition the cache grows past 237 entries, so
  `AllocDescriptor()` starts returning `kOverflow = 3` for new targets/resolved destinations.
  Slot 3 is then overwritten repeatedly by many resources, and target/resolve descriptors alias.
- Time from first "heap full" warning to the SIGSEGV is consistently ~4–5 seconds in all runs.
- Skipping resolve classes only **delays** the crash (crash is always after ~1450–1850 resolve
  draws): skipping partial resolves moved it to an R16F (`RenderFormat::R16_FLOAT`, index 43)
  resolve; adding `GTAV_NATIVE_SKIP_DST_FMT43=1` moved it to a `fmt 34` resolve at frame 1673.
  Every crash has the same libmali offset and the same faulting instruction.
- A run with eviction enabled (i.e. **without** `GTAV_NATIVE_NO_EVICT=1`, plus `GTAV_RESOLVE_TRACE=1`)
  was launched on the board as `run_gr52_evicttest.sh`, but the board stopped answering SSH right
  after launch, so its result is **unknown** (see "Board state" below).

### Alternative/secondary hypotheses to test if eviction is not enough

1. **Libmali thread-safety race**: `PipelineCompiler` runs 3 worker threads calling
   `device->createGraphicsPipeline()` (which calls into libmali) concurrently with the render thread
   recording/drawing. The crash happens while ~800–1370 pipelines are compiling in the background.
   Test by serializing `createGraphicsPipeline` and `Resolve`'s `drawInstanced` (or all render-thread
   calls) with a mutex, or by running with `--gtav_native_async_pipelines=false` (slow: ~3–10 s per
   pipeline and >1300 pipelines are queued at world entry, so a mutex experiment is much faster).
2. A blob defect specific to the descriptor slot / view churn when a target grows (targets are
   recreated and descriptor slots are NullDescriptor'd / pushed to `pending_free_descriptors`).
3. Something in push-constant/resolve state for specific formats — less likely now, since the crash
   moved across unrelated resolve types and always occurred after heap exhaustion.

## Hardware and OS (GR52 MINI)

- Device: `AISLPC RG52 MINI`, RK3562, 4x Cortex-A53, 1976 MB RAM, Mali-G52 (Bifrost v7).
- OS: Arch-R (`archr-d222`), kernel `7.3.7` aarch64, kernel driver `mali_kbase`
  (coherent with the userspace blob, unlike G350).
- GPU userspace: `libmali.so.1 -> libmali.so.1.10.0`, Arm blob `g29p1-12eac0`
  (Vulkan ICD `/usr/share/vulkan/icd.d/mali.json` -> `/usr/lib/mali/libMaliVulkan.so.1`,
  Vulkan API 1.3.276 exposed / 1.3.303 reported; device id `0x74021000`).
- Capabilities: `bufferDeviceAddress = true`, `descriptorIndexing = false`,
  `fillModeNonSolid = false`, `geometryShader = false`, `maxBoundDescriptorSets = 7`,
  `maxVertexInputAttributes = 32`, 256 sampled images/stage.
- Required launch flags: `--vulkan_require_fill_mode_non_solid=false
  --vulkan_require_geometry_shader=false`.
- SSH: `root@192.168.0.140` (Wi-Fi, can change after reboot) or USB-NCM `root@169.254.170.2`;
  password `archr`. From Windows use `C:\home\vasya\lan_run.ps1` and `askpass.exe`
  (`SSH_ASKPASS=C:\home\vasya\askpass.exe`).
- **Board state at handoff time**: after launching `run_gr52_evicttest.sh` the board stopped
  answering on 192.168.0.140 (SSH timeout); no reboot/poweroff was issued by the agent. If USB-NCM
  is also dead, the board likely hung (previous GR52 hangs after `DEVICE_LOST` required a physical
  power cycle). The SD card / G350 board is physically disconnected.

## What works on GR52 (verified before this handoff)

- `gtav_fast` (aarch64, built for G350) runs on the Mali blob, creates device, initializes backend,
  loads guest data and reaches the world transition.
- **BDA shader corpus** (built from the GTA V dumps, SSBO patch removed):
  `/storage/roms/gtav/spirv_bda` (3597 files, 170326 live loads). Pipeline:
  `fix_bda_real.py` (OpBitcast -> OpConvertUToPtr, 110654 replacements),
  `repair_spirv_module.py`, `renumber_sets.py`, `strip_descriptor_indexing.py`,
  `tools/g350/patch_image_query_size.py` (13653 replacements in 2079 modules: the blob
  compiler crashes on `OpImageQuerySizeLod`; replaced with constant 1024).
- BDA shaders compile with the blob (`pipe-compiled ... -> 1`); **zero GPU faults** in dmesg.
- World frames reached (frame 1650+ in earlier run; up to 1673 in the last diagnostic run before
  SIGSEGV), ~176–180 pipelines compiled, fps ~0.3–1 because ~1370 pipelines are queued and compiled
  in the background at world entry (very slow: ~25 pipelines in ~80 s with 3 workers).
- Resolve pipeline interface bug fixed: `PSResolve` / `PSDepth` / `PSDepthPack` read
  `TEXCOORD1` at Location 0 while `VSMain` writes it at Location 1 -> blob returned
  `VK_ERROR_INITIALIZATION_FAILED`. Fixed in `native_blit.hlsl` with explicit `[[vk::location(1)]]`
  `ScreenPosIn`; resolve pipelines are now created successfully.
- Resolve draws themselves now execute (ps resolve + depth/blit pipeline creation works); they
  crash only in the situation described above.

## What is NOT working / open

1. **SIGSEGV in libmali during resolve draw** (main blocker; see top).
2. **The game is not visible on the GR52 display**: the SDL window is created
   (`window: 640x480 ... sdl_driver=wayland`, no `SDL_WINDOW_HIDDEN`) but sway's tree contains only
   `archr-launcher` (ES) fullscreen on workspace 1; `swaymsg -t get_tree` shows no window for
   `gtav_fast_candidate` and the process has no wayland fd / the window is not mapped in sway.
   `archr-launcher-session.service` runs sway + ES. Direct windowed present on this blob family
   loses the device on first visible present (documented on G350), so the proven G350 approach was:
   render off-screen with `GTAV_NATIVE_OFFSCREEN_CAPTURE=1` + `logs/shot_request` -> PPM in
   `runtime_candidate27/logs/shots`, then show the newest PPM fullscreen on a separate sway workspace
   with `swayimg -f <ppm>` (and a loop `/tmp/live_show.sh` re-launching the viewer every few s).
   Check `swayimg` availability on GR52; `board_gr52_viewercheck.sh` was written for this in
   `C:\home\vasya` but not run because the board became unreachable.
3. **No new screenshot after the Location-1 fix**: the newest existing PPM
   `native_002688.ppm` (from an older run) is uniformly white (verified by `imgstat2.py`), so there
   is no visual evidence yet of the post-fix render. A `shot_request` was touched on the board during
   the `skip2` run but the run crashed before the next frame%64 shot; no new PPM was produced.
4. **Free gameplay is not yet confirmed.**

## Board-side layout and run scripts

Base: `/storage/roms/gtav`

```
data/game                    extracted game
data/update                  title update
data/user                    user data (bind-mount B13EBABEBABEBABE -> 0000000000000000 needed)
spirv_bda                    patched BDA SPIR-V corpus (3597 files)
runtime_candidate27          gtav_game.so, libs, gtav_fast_candidate (md5 731f3fc5...), logs/shots
logs/                        run logs and stderr traces
run_gr52_bda_nodepth.sh      baseline run (skip depth resolves, trace, NO_EVICT)
run_gr52_resolve_loc.sh      + GTAV_RESOLVE_TRACE=1, GTAV_FLUSH_EVERY_RESOLVE=1
run_gr52_skippart.sh         + GTAV_NATIVE_SKIP_PARTIAL_RESOLVE=1
run_gr52_blittest.sh         + SKIP_PARTIAL + GTAV_RESOLVE_USE_BLIT=1
run_gr52_skip2.sh            + SKIP_PARTIAL + GTAV_NATIVE_SKIP_DST_FMT43=1
run_gr52_evicttest.sh        eviction ENABLED (no NO_EVICT), + GTAV_RESOLVE_TRACE=1  <- result unknown
```

Typical env for runs:

```
export XDG_RUNTIME_DIR=/var/run/0-runtime-dir WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland
export LD_LIBRARY_PATH=$CAND MALI_WAYLAND_AFBC=0 MALLOC_ARENA_MAX=1
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/mali.json
export PLUME_NO_PIPELINE_CACHE=1 PLUME_NO_PIPELINE_CACHE_SEED=1
export GTAV_NATIVE_OFFSCREEN_CAPTURE=1 GTAV_NATIVE_NO_MSAA=1 GTAV_NO_SHADER_PRELOAD=1
export GTAV_NATIVE_SKIP_DEPTH_RESOLVES=1
# NOTE: baseline scripts also export GTAV_NATIVE_NO_EVICT=1 — this is the suspected bug trigger!
```

CLI args (see any `run_gr52_*.sh`): `--headless=true --gtav_native=on --gpu_skip_rendering=true
--gpu_skip_rendering_lag_ms=0 --vulkan_device=0 --window_width=1280 --window_height=720
--gtav_native_async_pipelines=true --gtav_native_render_scale=0.5
--gtav_native_texture_budget_mb=16 --gtav_native_texture_max_dim=32
--gtav_native_buffer_budget_mb=4 --gtav_native_target_budget_mb=768
--gtav_native_target_idle_frames=300 --gtav_native_target_pool_mb=0
--gtav_native_spirv_dir=$SPIRV --gtav_native_compile=false
--gtav_native_save_missing_shaders=true --gtav_native_stats=true --gtav_native_draw_clears=false
--occlusion_query_enable=false --gtav_fps_limit=30 --input_script=$BASE/input_hold.txt
--log_level=info --log_file=$F`.

Screenshot request: create `runtime_candidate27/logs/shot_request` (any content); handled when the
guest frame counter `% 64 == 0`; writes `runtime_candidate27/logs/shots/native_<frame>.ppm`
(1280x720 P6). PPM can be converted/inspected on WSL with `/home/vasya/imgstat2.py` (pure Python,
no PIL needed; outputs PNG + stats + ASCII preview).

Helper scripts in `C:\home\vasya`: `lan_run.ps1` (runs a board-side sh script via SSH),
`board_gr52_*.sh` (status, grep, launch scripts), `gr52_ip.txt` (currently `192.168.0.140`).

## WSL / build side

- Repo: `/home/vasya/gtav-g350`, branch `g350`, remote `handoff` ->
  `https://github.com/ponuno/G350.git` (push previously failed: no credentials; origin/upstream =
  `https://github.com/andrewnakas/gtav-recomp.git`).
- Build (aarch64 cross build already configured): `cmake --build build-g350 -j 12`.
  Binary: `build-g350/gtav_fast` (md5 `731f3fc5...` matches the deployed
  `runtime_candidate27/gtav_fast_candidate`).
- Deploy: copy `build-g350/gtav_fast` -> board
  `/storage/roms/gtav/runtime_candidate27/gtav_fast_candidate` (via
  `scp.exe` with `SSH_ASKPASS=C:\home\vasya\askpass.exe`, or base64).
- Key files:
  - `gtav/src/native/backend.cpp` — backend/renderer; `Backend::Impl::Resolve` around line 7474,
    `Target()` around 3700, `AllocDescriptor()` around 3072, `EvictTextures()` around 3005,
    `EvictTargets()` around 2941, `PipelineCompiler` around 1202.
  - `gtav/src/native/shaders/native_blit.hlsl` — resolve/depth/blit shaders (Location 1 fix).
  - `gtav/src/native/renderer.cpp` — frame recording, offscreen capture, shots, control files.
  - `tools/g350/patch_image_query_size.py`, `repair_spirv_module.py`, `renumber_sets.py`,
    `strip_descriptor_indexing.py`, `strip_bda_remnants.py` — SPIR-V post-processing.
  - Docs: `docs/GR52_BRINGUP_2026-12-15.md`, `docs/G350_MALI_VS_OTHERS.md`,
    `docs/G350_ON_SCREEN_2026-12-13.md`, `docs/G350_FAULT_MATRIX_2026-12-13.md`.
- Board blob copy for offline analysis: `C:\Users\vasya\AppData\Local\Temp\opencode\libmali_gr52.so`
  (md5 `c458908209db5d20ac5c21848ca4f907`, stripped; `aarch64-linux-gnu-objdump` available in WSL;
  fault instruction `0x19e5480: ldrb w0, [x0, #12]`, caller `0x19a0d18: bl 0x19e5060`).

## Changes included in this commit

- `gtav/src/native/shaders/native_blit.hlsl`: explicit `[[vk::location(1)]]` `ScreenPosIn` for
  `PSResolve` / `PSDepth` / `PSDepthPack` (fixes resolve pipeline creation on the blob).
- `gtav/src/native/backend.cpp`: diagnostic tracing (`GTAV_SHADER_TRACE` pipeline dumps,
  `DumpPipelineDesc`, `GTAV_TEST_SPEC/REALDESC/SKIP_SIMPLE/THREAD`), no behavior change to the
  default render path beyond the existing knobs.
- This handoff document.

## Suggested next steps

1. Reconnect to GR52 (Wi-Fi IP may change, or USB-NCM `169.254.170.2`; if dead -> physical power
   cycle). Check `run_gr52_evicttest.sh` outcome/log
   (`/storage/roms/gtav/logs/gr52_evicttest.log` and `.err`):
   - If it survived past frame 1673 with no "texture descriptor heap full" warnings -> root cause
     found; remove `GTAV_NATIVE_NO_EVICT=1` from the GR52 run scripts and gather a screenshot with
     `shot_request` (wait for a frame%64 boundary; crash used to happen around ~frame 1400–1700).
   - If it still crashed or OOM/hung -> check whether the heap-full warnings are gone; then test
     the async-pipeline/thread-safety hypothesis (mutex around `PipelineCompiler::Worker`'s
     `device->createGraphicsPipeline` and `Resolve`/`BlitTo`'s `drawInstanced`, rebuild+deploy).
2. Once resolves are stable: request a shot (`logs/shot_request`), copy newest PPM, inspect with
   `imgstat2.py`. If the picture is black/white, check the resolve destination format/path and
   whether `GTAV_NATIVE_SKIP_DST_FMT43` / partial resolves need a real fix instead of skipping.
3. Show frames on the GR52 screen using the G350 proven method: offscreen render + `swayimg -f`
   on a separate sway workspace (ES `archr-launcher` keeps workspace 1). Check `swayimg` installed;
   if absent, install or use another Wayland image viewer, or run the game as a port through the
   launcher instead of fighting the fullscreen ES session.
4. Commit any new fixes and push branch `g350` to `handoff` (needs GitHub credentials on the PC).
