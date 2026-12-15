# HANDOFF for ChatGPT — GTA V native renderer optimization on GR52 MINI (RK3562 / Mali-G52)

Date: 2026-12-15
Scope: **performance / frametime optimization** of the working GR52 port. The earlier bring-up
blocker (libmali SIGSEGV during resolves) is already fixed in PR #16–#22; the older
`docs/HANDOFF_CHATGPT_GR52_2026-12-15.md` is historical only (old IP, old crash).

## TL;DR

- Current best mode: **`direct-series`** (bulk compact descriptor sets + pool + chained resolves +
  series). Stable fallback: `direct-pool`.
- World gameplay is running at **~2.4–2.7 FPS**, frametime **~365–425 ms**:
  - `draw` (render-thread CPU recording/descriptor path) **~150–175 ms**
  - `fence` (GPU wait) **~184–205 ms**
  - `resolve_no_fence` ~22–27 ms, `retire` ~12–13 ms, `other_record` ~4–5 ms
  - `sets=416 bulk=416 reused=416 pooled=422`, `compact_ms ~18–24`, `splits/frame=23`,
    `chained=10`, `series=10`
- Target for 3 FPS is ~330 ms/frame. Main remaining work is lowering `draw` (CPU) and/or `fence`
  (GPU/resolve) by ~50–80 ms/frame.
- New work this session:
  1. **Renderer index-slice optimization** — implemented, tested, warm-ish A/B showed a consistent
     ~12 ms/frame total win (`draw` ~-7 ms). Patch is applied in the Windows repo (`main`, uncommitted)
     and in the WSL source tree.
  2. **PGO + LTO workflow** — implemented and exercised end-to-end on the real board up to a
     profile-optimized `gtav_fast` binary. Result is **inconclusive** because the measurement was
     confounded by thermal CPU throttling (see caveat below); PGO patch is applied only in the WSL
     tree, not yet in the Windows repo.
  3. **Native guest-function rewrites** — implemented a safe first subset (`memcpy`/`memset`/D3D
     constant shadow writes, adapted from `gtav-nx`), verified it loads/works, but the timing test
     was also thermally confounded and looked slower. Patch is saved outside the repo; WSL tree
     reverted and board `runtime_candidate27` restored to the index-slice binary.
- **Resolution / text blur finding**: internal 3D/HUD render really is **640×360**
  (`--gtav_native_render_scale=0.5`), upscaled to 1280×720 for present. On top of that the run script
  sets `--gtav_native_texture_max_dim=32`, which nearest-neighbour shrinks every texture >32 px to
  32 px and drops mips — this is why text/fonts/posters are completely blurry while geometry edges
  look relatively crisp. Not fixed/tested yet (quality-vs-perf trade-off).

## Board / run environment

- Board: GR52 MINI, RK3562, 4× Cortex-A53, 1976 MB RAM, Mali-G52 (Bifrost v7), Arm blob
  `g29p1-12eac0`.
- SSH: `root@192.168.0.134` (Wi-Fi IP can change after reboot; USB-NCM fallback `169.254.170.2`),
  password `archr`. From Windows use `C:\home\vasya\lan_run.ps1` and `askpass.exe`
  (`SSH_ASKPASS=C:\home\vasya\askpass.exe`, `DISPLAY=localhost:0`), `scp.exe` for files.
  Current IP is in `C:\home\vasya\gr52_ip.txt`.
- Board base: `/storage/roms/gtav`
  - `runtime_candidate27/` — baseline runtime. At handoff:
    - `gtav_fast_candidate` md5 `cb31448f3fcbb462e7a99903966cac81` (PR #22 + index-slice)
    - `gtav_game.so` md5 `fca130cfddad7d8746ac19b378855f91` (original; `.orig` backup also present)
  - `runtime_pgo/` — separate runtime copy currently holding the PGO USE `gtav_fast_candidate`
    (md5 `4ac8b61eead3e7261590d9f3e890f922`); `gtav_game.so` same as baseline.
  - `gr52_scene/` — runner directory:
    - `run_gr52_evicttest.sh` — main runner (`sh run_gr52_evicttest.sh direct-series`)
    - `run_pgo_generate.sh` — runner copy with `CAND=runtime_pgo`,
      `LLVM_PROFILE_FILE=/storage/roms/gtav/pgo/profraw/%p_%m.profraw`, `GTAV_PGO_DUMP_SECS=210`
    - `run_pgo_use.sh` — runner copy with `CAND=runtime_pgo` (no profile env)
    - `hdr_detail.spv`, `skip_772.spv`, `scene_size/` — shader overlay files; digest checks must pass.
  - `logs/gr52_guard_<mode>_<timestamp>_<pid>.log` and `.err` — run logs.
  - `pgo/profraw/` — collected profile file(s).
- Launch/run loop used:
  ```sh
  cd /storage/roms/gtav/gr52_scene
  setsid sh run_gr52_evicttest.sh direct-series > /storage/roms/gtav/direct_series_outer.out 2>&1 < /dev/null &
  ```
  Poll scripts on Windows: `C:\home\vasya\board_gr52_series_poll.sh`,
  `board_gr52_killgame.sh`, `board_gr52_therm.sh`.
  The runner moves the game window by `app_id="^gtav_fast_candidate$"` + `title="^GTA V$"` to
  workspace `gr52-game` fullscreen (Sway). It can occasionally fail at startup with
  `vkCreateSwapchainKHR failed 0xFFFFFFFD`; retry usually works.
- Screenshot: `grim /tmp/x.png` over SSH with `XDG_RUNTIME_DIR=/var/run/0-runtime-dir`,
  `WAYLAND_DISPLAY=wayland-1`, `SWAYSOCK=/var/run/0-runtime-dir/sway-ipc.0.sock`; then scp.
  Latest images: `C:\home\vasya\gr52_indexslice_series.png`,
  `gr52_native_series.png`, `gr52_pgo_series.png` (all 1280×720, no new artifacts).
- **Always stop the game after a capture**: `board_gr52_killgame.sh` (or
  `pkill -9 -f 'gtav_fast_candidate --game'`). User asked to ignore temperature for now ("это
  временно"), but see measurement caveat.

## Launch flags (in `run_gr52_evicttest.sh`)

For `direct|direct-fast|direct-bulk|direct-chain|direct-pool|direct-series`, the runner sets:
`GTAV_GR52_TIMING=1`, `GTAV_GR52_BATCH_RESOLVES=1`, `GTAV_GR52_TRANSFER=1`, and per mode:
- `direct-bulk|direct-chain|direct-pool|direct-series`: `GTAV_GR52_BULK_SETS=1`
- `direct-chain|direct-pool|direct-series`: `GTAV_GR52_CHAIN=1`
- `direct-pool|direct-series`: `GTAV_GR52_POOL_SETS=1`
- `direct-series`: `GTAV_GR52_SERIES=1`

Common CLI flags worth knowing:
```
--window_width=1280 --window_height=720 --gtav_native_async_pipelines=true
--gtav_native_record_thread=false --gtav_native_render_scale=0.5
--gtav_native_texture_budget_mb=16 --gtav_native_texture_max_dim=32
--gtav_native_buffer_budget_mb=4 --gtav_native_target_budget_mb=768
--gtav_native_target_idle_frames=300 --gtav_native_target_pool_mb=0
--gtav_native_spirv_dir="$SPIRV" --gtav_native_compile=false
--gtav_native_save_missing_shaders=true --gtav_native_stats=true
--gtav_native_draw_clears=false --occlusion_query_enable=false --gtav_fps_limit=30
--input_script=$BASE/input_hold.txt --log_level=info --log_file=$F
```
The fixed input script makes the run deterministic in guest behavior. World transition starts
around guest frame ~1300–1620 depending on startup speed; full scene has 416 sets/split 23 by
guest ~1750–2000. Use matching guest frame windows when comparing logs.

Metrics in log:
- `[gr52-budget] guest=N ms/frame total=... gap=... retire=... setup=... draw=... resolve_no_fence=... fence=... other_record=... acquire=... tail=...`
- `[gr52-sets] guest=N sets=... bulk=... compact_ms=... draw_ms=... reused=... pooled=...`
- `[gr52-time] guest=N frames=30 splits/frame=... fence_ms/frame=...`
- `[gr52-scene] guest=N ... splits=... grouped=... chained=... series=...`
- `[native] fps=... avg=...ms ...` emitted periodically on the guest frame thread.
- `[gr52-scene]`/`replay frame` target list sizes are **guest dimensions**; host render targets are
  scaled by `0.5` (see resolution section).

## Repo / build state

### Windows repo (source of truth for commits/PRs)
`C:\Users\vasya\Documents\G350rep`, branch `main`, HEAD `9005ab3` (PR #22).
Currently **uncommitted**:
- `gtav/src/native/backend.cpp` — index-slice optimization (see below), applied from
  `C:\home\vasya\subagent_render\gr52-index-slice.patch`.
No other repo modifications at handoff. Everything else (generated binaries, shaders, logs, game
data) stays outside the repo per project rules.

### WSL build mirror
`/home/vasya/gtav-g350` (branch `g350`, separate history; has the accumulated GR52 working tree).
Current state:
- contains index-slice in `gtav/src/native/backend.cpp` (same code as Windows patch);
- contains **PGO patch applied** (`gtav/CMakeLists.txt`, `gtav/src/pgo_dump.cpp`,
  `tools/game_dll/build_game_dll.py`, `tools/game_dll/pgo_game_runtime.cpp`) from
  `C:\home\vasya\subagent_pgo\pgo.patch`;
- native rewrites patch was **reverted**;
- existing build dir: `/home/vasya/gtav-g350/build-g350` (aarch64 cross build, Ninja, clang 20,
  toolchain `/mnt/c/home/vasya/aarch64-toolchain.cmake`). Note: a stale
  `build-g350/CMakeFiles/gtav.dir/src/native/native_rewrites.cpp.o` may remain in the build dir from
  the temporary native test; it is not linked, but a clean rebuild is recommended before relying on
  the next binary.
  Build: `cmake --build build-g350 --target gtav_fast -j 12`.
  The pre-link step regenerates `build-g350/game_interface/gtav_game.exports` and stub.
- PGO work tree: `/home/vasya/gtav-pgo/`
  - `build-generate/gtav_fast` — instrumented (md5 `0ea6636ead61db0e4a2f066598eb5367`, ~4.7 MB)
  - `build-use/gtav_fast` — PGO USE (md5 `4ac8b61eead3e7261590d9f3e890f922`, ~3.5 MB)
  - `profile/raw/51392_14866153909998397002_0.profraw` — raw profile (504 KB)
  - `profile/merged.profdata` — merged profile (447 KB, 3428 functions, 3428 front-end functions;
    sha256 `a921b92ee3879012add2c9c6f74558822aa47a7afab32f74c2ef2d3c082277d5`)
- Temporary binaries in `C:\Users\vasya\AppData\Local\Temp\opencode\`:
  `gtav_fast_indexslice` (md5 `cb31448f3fcbb462e7a99903966cac81`),
  `gtav_fast_pgo_gen`, `gtav_fast_pgo_use`.

### Subagent deliverables (outside repo)
- `C:\home\vasya\subagent_render\gr52-index-slice.patch` + `README.md`
- `C:\home\vasya\subagent_pgo\pgo.patch` + `configure_pgo_generate.sh`,
  `collect_profile.sh`, `merge_profile.sh`, `configure_pgo_use.sh`, `README.md`,
  `RISKS_AND_ROLLBACK.md`, bundled `toolchain/lib/linux/libclang_rt.profile-aarch64.a`,
  complete files under `files/`.
- `C:\home\vasya\subagent_native\native_rewrites_tu27.patch` + `README.md`,
  complete files under `files/`.
- Helper deploy scripts in `C:\home\vasya`: `push_indexslice.ps1`, `push_native.ps1`,
  `deploy_pgo_gen.ps1`, plus `board_gr52_*.sh` probes.
- Local logs/screenshots in `C:\home\vasya`:
  `gr52_pr22_directseries.log` (PR #22 baseline),
  `gr52_indexslice_directseries.log` (first index-slice run),
  `gr52_native_directseries.log` (+native rewrites),
  `gr52_pgo_directseries.log` (+PGO USE on runtime_pgo),
  `gr52_indexslice_control2.log` (second index-slice run, throttled),
  `gr52_pgo_series.png`, `gr52_indexslice_series.png`, `gr52_native_series.png`,
  `pgo_profraw/`, `cmp_budget.py` (pair comparator).

## Work done this session

### 1. Renderer optimization: bounded index-max scan (`gtav/src/native/backend.cpp`)

Hot path finding: `DrawImpl` for indexed draws computed `fetch_max_v` by walking the **entire**
bound index buffer (`for k in 0..ib_bytes`), even though the draw only consumes `[start, start+count)`
indices (`d.start`, `d.count`, `first_index/count` passed to `drawIndexedInstanced`). GTA V binds
large shared index buffers, so this was O(index buffer size) per indexed draw.

Change (from subagent `subagent_render`):
- scan only the draw's index slice `[start, start + count)`; fall back to the old full-buffer scan
  for out-of-range/inline/snapshot draws;
- env escape hatch **`GTAV_GR52_INDEX_SCAN_FULL=1`** restores the original full scan (read once at
  process start) for A/B / rollback;
- output/rendering semantics unchanged (only vertex padding range possibly shrinks).

Measured A/B (paired by matching guest frame, `direct-series`, PR #22 baseline vs index-slice):
- mean total frametime: **388.4 ms → 376.0 ms (−12.4 ms)**; mean `draw`: **158.1 → 150.7 ms
  (−7.4 ms)**; mean `fence`: 189.2 → 184.0 ms (−5 ms); 22+ paired samples, improvement in almost
  every pair;
- FPS ~2.4–2.6 → ~2.5–2.7;
- screenshot normal (1280×720, 83033 unique colors, same scene as PR #22 capture).
- Caveat: later control run of the exact same binary (`cb31448f...`) on a thermal-throttled board
  was much slower (`draw ~219 ms`, total ~490 ms). See "measurement caveat" below; the A/B pair
  above was from the earlier part of the session before throttling. Still, the patch was applied
  and should remain the new baseline.

### 2. PGO workflow (profile-guided optimization)

Implemented by `subagent_pgo`, opt-in `GTAV_PGO=GENERATE/USE` covering `gtav` (renderer) + `plume`
+ `gtav_recomp` when present; also optional game library instrumentation via
`tools/game_dll/build_game_dll.py --pgo-generate/--pgo-use` (`PGO_GAME=1`; not run on board yet).

What was built/run:
- `configure_pgo_generate.sh` built `/home/vasya/gtav-pgo/build-generate/gtav_fast` (4.7 MB,
  instrumented) with `GTAV_PGO=GENERATE` and bundled aarch64 profile runtime
  `libclang_rt.profile-aarch64.a`.
- Deployed to `/storage/roms/gtav/runtime_pgo/gtav_fast_candidate`, launched via
  `run_pgo_generate.sh direct-series` with `LLVM_PROFILE_FILE=/storage/roms/gtav/pgo/profraw/%p_%m.profraw`
  and `GTAV_PGO_DUMP_SECS=210`. Log showed `[pgo] profile written (0)`; raw profile 504 KB.
- Merged with `llvm-profdata-20 merge -sparse --failure-mode=all` → `merged.profdata` 447 KB.
- `configure_pgo_use.sh` built `/home/vasya/gtav-pgo/build-use/gtav_fast`
  (`-fprofile-instr-use=...`, no profile sections, 3.5 MB), deployed to `runtime_pgo`, run with
  `run_pgo_use.sh direct-series`.
- Measured USE run (guest frames 1623–2163): mean total ~441 ms / draw ~187 ms vs cooling baseline
  373–376 ms, but that whole run was at 84–84.6 °C and likely CPU-throttled (`scaling_cur_freq`
  seen as 1.2–1.8 GHz vs max 2.016 GHz), so **do not trust this comparison**. It needs one clean
  cooled A/B (cold start, matching `scaling_cur_freq`/`cooling_device1=0`) before deciding to keep
  or revert PGO.
- `RISKS_AND_ROLLBACK.md` notes LTO not enabled by default (risky for ~100 MB generated code and
  direct `ld.lld` link in `build_game_dll.py`); PGO_GAME=0 used here (renderer+Plume only).
- Reference from `gtav-nx`: their docs report PGO+LTO gave render thread 30.9→24.6 ms,
  game thread 29.8→24.6 ms (+9.2% FPS); profiles must be retrained after hot-path code changes.

### 3. Native guest-function rewrites (first subset)

Implemented by `subagent_native` from `gtav-nx` `gtav_native_rewrites.cpp`, for our TU27 image:
- guest `memcpy`: `sub_8378DEF8`, `sub_83773B60`
- guest `memset`: `sub_8378D940`, `sub_8378DAE0` (128-byte memset)
- D3D shadow constant writes: `sub_83811EF0` (VS, bank 120, dirty at dev+0),
  `sub_83811FC8` (PS, bank 376, dirty at dev+8), routed through existing hooks in
  `gtav/src/native/d3d_hooks.cpp`.
- Safety: 32-bit wrap + `PhysicalHostOffset` flat-range checks, `GuestPtr`, overlap fallback,
  CRT-global validation (`0x839D5DAC==1`, `0x839D5DA8==16`), big-endian 64-bit dirty OR via
  `__builtin_bswap64`; cvars `gtav_native_rewrites` (master), `gtav_nr_memcpy`, `gtav_nr_memset`,
  `gtav_nr_d3d_consts`, `gtav_nr_check` (differential verification every Nth call per thread,
  default 0; CLI `--gtav_nr_check=N` or env `REX_GTAV_NR_CHECK=N`), `gtav_nr_check_delay`.
- All six symbols verified in generated/default and generated/aarch64 trees; bodies/ABI match TU27.
- **Important deployment constraint**: existing `gtav_game.so` did not export
  `__imp__sub_8378DEF8`, `__imp__sub_83773B60`, `__imp__sub_8378D940`, `__imp__sub_8378DAE0`.
  `gtav_fast` build regenerates `build-g350/game_interface/gtav_game.exports`; then `gtav_game.so`
  must be re-linked with that version script, e.g.:
  ```sh
  /usr/bin/ld.lld-20 -shared -soname gtav_game.so -Bsymbolic -z now -z relro -z noexecstack \
    --hash-style=gnu -O1 --version-script=build-g350/game_interface/gtav_game.exports \
    -o build-g350/gtav_game.so @/home/vasya/gta-data/runtime/link.rsp
  ```
  (reuses existing `/home/vasya/gta-data/runtime/obj-linux-aarch64/*.o` objects; ~100 MB output).
  Deploy both binaries together or loader fails on undefined symbols.
- Tested on board: ran without load errors/warnings; `grep native-rewrites` count = 0; screenshot
  normal (1280×720, 82671 unique colors). Timing looked worse (+20 ms draw) but thermal confound;
  not re-tested cleanly. WSL tree reverted, board `runtime_candidate27` restored to original
  `gtav_game.so` (`fca130cf...`) and index-slice `gtav_fast` (`cb31448f...`).
- Suggested next step: clean A/B on equal thermal state; also run `--gtav_nr_check=256` for one
  short startup/world pass to validate differential checker; if neutral/positive, extend to more
  `gtav-nx` natives (culling/HiZ, animation, audio) only after profiling where CPU goes.

## Measurement caveat (thermal throttling)

The board's `soc-thermal` hits 85 °C trip (`trip_point_2_temp=85000`) and the kernel's
`cpufreq-cpu0` cooling device reduces CPU frequency (max scaling dropped 2.016 → 1.8 → 1.2 GHz;
observed `scaling_cur_freq` ~1.2 GHz during throttled runs). The same binary ran ~376 ms/frame
when cool vs ~490 ms/frame when throttled. User said to ignore temperature for now, but for any
A/B comparison prefer:
- monitoring `scaling_cur_freq`, `scaling_max_freq`, `cooling_device1/cur_state` alongside frames
  (added to `board_gr52_series_poll.sh`), or
- compare only frames with matching freq states, and/or stop shortly after reaching the scene.
`C:\home\vasya\gr52_indexslice_control2.log` is the throttled same-binary control.
`C:\home\vasya\board_gr52_therm.sh` prints cpufreq/cooling/trip data.

## Experiment #1 — segment profiling / chain limits / inline submit (implemented + tested)

Implemented in the Windows repo (uncommitted), also built/deployed in WSL as `runtime_exp1`
(`gtav_fast_candidate` md5 `f9078be5723d8282aca1b023a28c3cb7`):

- **`GTAV_GR52_SEGMENT_PROFILE=1`**: `backend.h` gains `Backend::SegmentInfo` and
  `SetFlushCallback(..., const SegmentInfo&)`; `Resolve`/flush call sites fill guest frame, segment
  id, cumulative draws, src/dst format names, host size, reason. `renderer.cpp` flush callback
  measures:
  - `queue_ms` — push into Submitter -> Submitter worker starts the job (time from `l->end()` to wait
    for job start);
  - `submit_ms` — duration of `queue_cmd_->executeCommandLists`;
  - `wait_ms` — `waitForCommandFenceTimeout` duration (the old `fence` budget component);
  - `record_ms` — time since previous segment's `l->begin()` (CPU recording between flushes).
  - Logs `[gr52-segment] guest=N id=N draws=N src=... dst=... size=WxH queue_ms=... submit_ms=...
    wait_ms=... record_ms=... mode=async|inline` and per-frame
    `[gr52-segment-frame] guest=N segments=N record_total_ms=... record_between_ms=... queue_ms=...
    submit_ms=... wait_ms=...`.
- **Stage B knobs**: `GTAV_GR52_CHAIN_LIMIT` (default 4), `GTAV_GR52_SERIES_LIMIT` (default 4),
  `GTAV_GR52_SERIES_DRAW_LIMIT` (default 64) parsed in `Backend::Impl::Init` and logged as
  `[gr52] limits chain= series= series_draw=`. `SceneStats::CanChain` takes the chain limit; the
  `join`/`chain` conditions in `Resolve` use the new limits while preserving generation,
  bound_writes, active_query, young, MSAA, depth, subresource checks.
- **Stage C knob**: `GTAV_GR52_INLINE_SEGMENT_SUBMIT=1` submits intermediate flush segments directly
  from the render thread after `submitter_.Drain()` (serializes queue access and preserves order of
  previously queued jobs); the final frame submit still goes through Submitter.
- New paired GPU timestamp labels around flushes (`segment N end` / `segment N begin`) were added
  when `--gtav_native_pass_gpu_times=true` is enabled. **Caution**: the first attempt to run with
  `--gtav_native_pass_gpu_times=true` on 2026-12-15 left the board unreachable (empty log) and needed
  a physical power cycle; the next run without that flag was stable. Treat GPU timestamp mode as
  suspect on the Mali blob until retested separately.

### Stage A baseline profile (direct-series, limits 4/4/64, guest 1750–1936)

Log: `C:\home\vasya\gr52_exp1_profile_baseline.log` (screenshot `gr52_exp1_profile.png`).
`[gr52-budget]` means over `guest>=1700`: total 376.6 ms, draw 150.1, resolve_no_fence 26.2,
fence 181.8; FPS ~2.6. `[gr52-segment-frame]` means over guest>=1750: **23 segments/frame**,
record_total 364.7 ms, record_between 170.4 ms, queue 7.2 ms, submit 10.4 ms, wait 183.0 ms.
Per-flush averages over 187 frames (draws column is cumulative `draws_this_frame`, so burden is in
the delta since the previous segment):

| id | src -> dst | host size | wait avg ms | record avg ms |
|---:|---|---|---:|---:|
| 0 | R8G8B8A8_UNORM -> R8G8B8A8_UNORM | 128x128 | 12.5 | 8.9 |
| 1–5 | R8G8B8A8_UNORM -> R8G8B8A8_UNORM | 128x128 | 2.6–4.0 | 2.0–8.6 |
| 6–9 | R8G8B8A8_UNORM -> R8G8B8A8_UNORM | 512x256 | 1.5–1.9 | 0.8–0.9 |
| **10** | **D32_FLOAT_S8X24 -> R32_FLOAT** | **640x360** | **40.0 (max 75.8)** | **60.4** |
| 11–12 | R16G16_SNORM -> R16_FLOAT | 256x256 | 8.2–12.0 | 5.7–8.4 |
| 13–14 | R16G16_SNORM -> R16_FLOAT | 128x128 | 5.3–5.9 | 6.8–7.0 |
| **15** | **R8G8B8A8_UNORM -> R8_UNORM** | **320x180** | **23.2 (max 52.9)** | **13.1** |
| 16–18 | R16G16B16A16_FLOAT -> R16G16B16A16_UNORM | 640x360 | 4.9–11.0 | 1.4–9.1 |
| 19–21 | R16G16B16A16_FLOAT -> R16G16B16A16_FLOAT | 320/160/320 | 4.1–7.5 | 3.1–4.2 |
| 22 | R16G16B16A16_FLOAT -> R8G8B8A8_UNORM | 640x360 | 10.8 | 9.0 |

Top costs: depth resolve id 10 (~40 ms wait + ~60 ms record of the preceding ~270 draws), id 15
(~23 ms wait), id 0 (~12.5 ms wait), and the R16F series ids 11–14. `queue+submit` is ~18 ms/frame
combined; `record_between + wait` (~353 ms) is the dominant serialized CPU/GPU pair.

### Stage B limit sweep (sequentially on GR52, `run_exp1.sh`, logs in `C:\home\vasya\gr52_exp1_suite_*.log`)

| case | chain / series / draw | splits | chained | series | total ms (guest>=1700) | draw | fence |
|---|---|---:|---:|---:|---:|---:|---:|
| A baseline | 4 / 4 / 64 | 23 | 10 | 10 | 376.6 | 150.1 | 181.8 |
| B | 4 / 8 / 64 | 23 | 10 | 10 | 383.9 | 155.5 | 187.1 |
| C | 4 / 8 / 128 | 21 | 10 | 12 | 395.3 | 162.8 | 191.7 |
| D | 8 / 8 / 128 | 20 | 11 | 12 | 381.0 | 156.0 | 184.7 |
| E | 8 / 16 / 128 | 20 | 11 | 12 | 398.7 | 166.4 | 191.6 |

Results: `series_limit` 8→16 and `chain_limit` 4→8 only move splits 23→20 (chained 11, series 12);
draw limit 128 gives the first 2-split drop, chain limit 8 one more. No stable total/fence win is
visible; B–E ran sequentially on a hot/throttled board (CPU/GPU scaling dropped during the sweep),
so these timings are confounded — but the split counters are deterministic and show the current
chain/series conditions leave many resolves unjoinable for other reasons (generation, draw-count,
bound_writes, small-resolve eligibility), so simply raising limits will not reach 15–18 splits.
Next step for split reduction would need relaxing the actual eligibility/grouping logic or
asynchronous segment recording (double buffering within a frame).

### Stage C inline submit smoke test

Log: `C:\home\vasya\gr52_exp1_inline.log` (screenshot `gr52_exp1_inline.png`), run with
`GTAV_GR52_INLINE_SEGMENT_SUBMIT=1` + `GTAV_GR52_SEGMENT_PROFILE=1` (limits default). It ran
stably with no device loss. Per-segment log shows `mode=inline`, `queue_ms≈0.00` (Submitter drain
is instant; baseline queue was ~7 ms/frame), `submit_ms` 12–19 ms/frame (comparable to baseline
10 ms/frame) and wait ~185 ms/frame. Total was ~406 ms vs 376 baseline, but the run was heavily
CPU-throttled (`maxf` dropped to 1.2–1.4 GHz, `draw` 169 ms), so no clean performance conclusion;
inline removes submitter wake-up latency only (~5–7 ms/frame) and preserves fence/GPU ordering.

## EXP2 Stage A — potential overlap analysis (from `gr52_exp1_profile_baseline.log`)

Script: `C:\home\vasya\exp2_stage_a.py`; analyzed 186 complete frames (`guest 1750–1935`, 23
segments each). Formula:
`potential_overlap_ms = sum(min(segment[i].wait_ms, segment[i+1].record_ms))`, i.e. pairing the
fence wait of flush/segment `i` with the CPU recording time that produces the next segment `i+1`.

- **Mean potential overlap: 82.38 ms/frame** (median 81.43, min 62.49, max 112.00).
- Frame (self) wait total mean 183.0 ms, record total 170.4 ms — enough headroom to bring
  376.6 ms/frame toward ~295–300 ms if fully hidden (dependencies and driver limits ignored).
- Top boundaries by average overlap:

| boundary i -> i+1 | avg wait_i | avg next_record | avg overlap | next resolve |
|---:|---:|---:|---:|---|
| 16 -> 17 | 10.97 | 9.13 | **8.83** | R16G16B16A16_FLOAT -> R16G16B16A16_UNORM 640x360 |
| 11 -> 12 | 12.03 | 8.38 | **8.23** | R16G16_SNORM -> R16_FLOAT 256x256 |
| 15 -> 16 | 23.18 | 6.48 | **6.48** | R16G16B16A16_FLOAT -> R16G16B16A16_UNORM 640x360 |
| 12 -> 13 | 8.24 | 6.79 | 6.22 | R16G16_SNORM -> R16_FLOAT 128x128 |
| 10 -> 11 | 39.91 | 5.69 | 5.69 | R16G16_SNORM -> R16_FLOAT 256x256 |
| 21 -> 22 | 5.61 | 8.97 | 5.59 | R16G16B16A16_FLOAT -> R8G8B8A8_UNORM 640x360 |
| 13 -> 14 | 5.90 | 7.01 | 5.51 | R16G16_SNORM -> R16_FLOAT 128x128 |
| 14 -> 15 | 5.33 | 13.15 | 5.33 | R8G8B8A8_UNORM -> R8_UNORM 320x180 |
| 0 -> 1 | 12.51 | 4.85 | 4.80 | R8G8B8A8 -> R8G8B8A8 128x128 |
| 18 -> 19 | 4.86 | 4.17 | 3.91 | R16G16B16A16_FLOAT -> R16G16B16A16_FLOAT 320x180 |

- **Boundary before segment 10**: i=9 has wait 1.52 ms, next_record (id 10 = the 270-draw segment)
  60.36 ms, so overlap is only **1.52 ms**. The 60 ms recording of segment 10 happens while the
  previous GPU wait is tiny; the 39.9 ms wait of id 10 can only overlap with id 11's 5.69 ms record.
  So the heavy 270-draw/60 ms stretch is a serialization point; double-buffering the existing
  resolve boundaries alone hides min(wait_i, record_{i+1}) as tabulated, not the full 60 ms.
- Full per-boundary table in `C:\home\vasya\exp2_stage_a_result.txt` (generated by the script).

## Resolution / visual-quality note (relevant to optimization trade-offs)

- Confirmed by code: `--gtav_native_render_scale=0.5` scales all single-sampled color/depth targets
  with guest pitch ≥ `gtav_native_scaled_target_min` (default 640) to half size:
  `backend.cpp:4035-4037` (`scale = !msaa && pitch >= min_pitch ? rs : 1.0`),
  `backend.cpp:4066-4072` creates host texture `Sz(width,scale) × Sz(height,scale)`; world
  targets (pitch 1280, msaa 0) → **640×360**; resolve destination/front target also 640×360
  (`backend.cpp:8200`); present blits to 1280×720 swapchain with a linear sampler
  (`renderer.cpp:1703`, `backend.cpp:3694`).
- The `[native] caches: ... [2D0 1280x720 ... 3 MB]` line prints **guest** `t.width/height`
  (`backend.cpp:2935`), not host size — do not read it as proof of native 720p. Use
  `GTAV_TARGET_DBG=2D0` for `targetdbg 2D0 ... host 640x360 scale 0.500`.
- Text blur is made much worse by `--gtav_native_texture_max_dim=32` in the runner:
  `ClampTextureToMaxDim()` (`textures.cpp:458-483`) nearest-neighbour shrinks every non-volume
  texture larger than 32 px (by larger side) to ≤32 px and drops mipmaps. With 695 cached textures
  total cache is only **2 MB** in logs; font/UI/sign textures (256–512 px) become mush. Also HUD
  glyphs drawn at 640×360 then upscaled are inherently soft.
- Candidate quality experiments (not yet run): set `--gtav_native_texture_max_dim=0` or 256 and
  raise `--gtav_native_texture_budget_mb` (currently 16) — with memory monitoring (runtime avail
  ~480–500 MB; `runtime_candidate27` RSS ~1.28–1.3 GB); separately test `render_scale=0.75/1.0`
  to measure GPU cost. Keep current 32 clamp/16 MB if frametime/headroom is the priority, but be
  aware it is a deliberate quality sacrifice from bring-up, not a fundamental limit.

## Next optimization ideas (ranked starting points)

1. **Profile/break down `draw` (~150–175 ms)** — `compact_ms` is only ~18–24 ms; the rest is
   `DrawImpl` recording + resource lookups + conversions + Plume calls. Index-slice removed one
   O(IB) scan; look for other repeated scans/maps/allocations in `backend.cpp` hot path
   (`DrawImpl`, `Buffer`/texture/pipeline/sampler/target lookups, `Convert`/vertex fetch for
   indexed streams, command/descriptor state). Existing `buffer_memo` direct-mapped cache is a
   pattern to extend carefully to other lookups. Instrument phases with counters/timers before
   changing hot state; keep output identical and add env toggles for A/B.
2. **`fence` (~184–205 ms), 23 splits / 10 chained / 10 series** — GPU wait dominates half the
   frame. See whether resolve count/barriers/grouping or target formats can be reduced further
   without semantic changes; consider GPU timestamp diagnostics (`gtav_native_pass_gpu_times`).
   Also check whether target/texture budgets and `render_scale` choices are the intended perf
   trade-off.
3. **PGO clean A/B** — using existing `subagent_pgo` scripts/worktree. If native+Plume PGO helps,
   consider instrumenting `gtav_game.so` too (`PGO_GAME=1`, full rebuild of ~400 generated TUs)
   and retraining after any hot code changes; keep LTO off unless evaluated separately. Then
   integrate `pgo.patch` into Windows repo if adopted.
4. **Native rewrites clean A/B** — reapply `native_rewrites_tu27.patch`, rebuild + relink
   `gtav_game.so`, deploy both, run `--gtav_nr_check=256` once for validation, then A/B timing at
   equal thermal state; only then port more `gtav-nx` natives (culling/HiZ, animation, audio).
5. **gtav-nx ideas transferable to our Vulkan/plume port** (mined from
   `/home/vasya/gtav-nx`, deko3d-specific code is not portable):
   - PGO + LTO (biggest claimed win), small-block allocator for small `new/delete`, lock-free
     render-object lookup, per-thread scratch/command pools, cached target candidates;
   - density/LOD/shadow cascade script calls (`gtav_density.cpp` uses game script functions),
     ambient traffic off, lower internal resolution;
   - thread roles/priorities (mostly Scheduling; test cheaply, low priority on 4× A53);
   - do NOT copy: deko3d tiled cache/GPFIFO/barriers/DKSH, `pacman_vblank_display_sync`
     (measurably worse), 2 frames ahead (no win), Switch priorities.
6. **Code hygiene before pushing**: clean out stale `native_rewrites.cpp.o` from `build-g350`,
   decide index-slice commit/PR (already applied in Windows repo), decide PGO patch adoption,
   rebuild clean binary, retest `direct-series`, and verify screenshot/artifacts. Remember game
   dumps/generated binaries/game-derived shaders stay outside git; patches/tools/docs/logs can be
   committed.

## Useful commands (Windows side)

```powershell
# Run a board-side script through SSH (helper handles askpass/IP)
powershell -NoProfile -File C:\home\vasya\lan_run.ps1 -ScriptPath C:\home\vasya\board_gr52_series_poll.sh

# Launch direct-series via runner
powershell -NoProfile -File C:\home\vasya\lan_run.ps1 -ScriptPath C:\home\vasya\board_gr52_launch_series.sh

# Poll log / budget / temp+freq / screenshot / kill
powershell -NoProfile -File C:\home\vasya\lan_run.ps1 -ScriptPath C:\home\vasya\board_gr52_series_poll.sh
powershell -NoProfile -File C:\home\vasya\lan_run.ps1 -ScriptPath C:\home\vasya\board_gr52_killgame.sh
powershell -NoProfile -File C:\home\vasya\lan_run.ps1 -ScriptPath C:\home\vasya\board_gr52_therm.sh

# Compare budget samples from two logs (paired within 15 guest frames)
python C:\home\vasya\cmp_budget.py C:\home\vasya\gr52_pr22_directseries.log C:\home\vasya\gr52_indexslice_directseries.log
```

WSL build:
```bash
cd /home/vasya/gtav-g350
cmake --build build-g350 --target gtav_fast -j 12
```

Deploy examples: `C:\home\vasya\push_indexslice.ps1` / `push_native.ps1` / `deploy_pgo_gen.ps1`
(scp with `SSH_ASKPASS=C:\home\vasya\askpass.exe`, `DISPLAY=localhost:0`; base64-encode shell via
SSH).
