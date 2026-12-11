# G350 LOD / streaming research branch

Branch: `g350-lod` (worktree `/home/vasya/gtav-lod`), forked from `g350` at `1d5ea26`.

## Why

The world transition exceeds the 1 GB board. Two separate consumers were measured:

| consumer | size | controlled by |
|---|---|---|
| host render targets (peak inside one frame) | ~190 MB | our renderer (EDRAM pool / eviction) |
| guest RAM working set | 230-260 MB of the 512 MB | **the game's own streamer / LOD code** |
| Mali GPU memory | 260-350 MB | textures, targets, driver |

The EDRAM pool addresses the first. This branch explores the second: if the game keeps fewer
objects/textures resident (shorter draw distance, coarser LOD), its guest working set shrinks and
so does the physical RAM it touches. It does **not** fix the target-churn peak.

## What we are looking for

GTA V (Xbox 360) has no settings file. The streamer and LOD switch points live in the guest code,
which the recomp keeps as `sub_XXXXXXXX` functions (96 436 of them in `gtav_game.so`, 83 MB of
`.text`). Distances are float constants loaded with `ADRP`+`ADD` from `.text`/`.rodata`.

`tools/g350/lod_scan.py` decodes those pairs and lists float candidates with the containing
function, e.g.:

```
python3 tools/g350/lod_scan.py gtav_game.so --min 10 --max 20000 --out lod_candidates.tsv
```

## Experiment protocol

1. Never patch the deployed `gtav_game.so` in place: copy it to the runtime dir
   (`runtime_candidate27/gtav_game_patched.so` does not work — the runtime loads `gtav_game.so`;
   keep a backup `gtav_game.so.orig` and swap files).
2. Patch one constant at a time (value -> smaller value), run the standard offscreen command
   (`run_trim.sh`), and record:
   - `replay frame` draws/frame at the transition (our stats lines),
   - guest `Pss_Anon` from `smaps_rollup` (the game's working set),
   - `MemAvailable` at the transition,
   - a front PPM (the world must still draw).
3. Keep a result table in this file. A candidate is interesting when guest `Pss_Anon` drops by
   tens of MB and the world still renders.
4. If the patch breaks the world (missing terrain, crashes), revert and mark the candidate as
   load-bearing.

## Candidate heuristics

- Values in the 50-5000 m range referenced from functions near streaming names (none survive
  recompilation, so use xrefs: functions that also touch large buffers / RPF names).
- Constants used together with `1000.0`/`0.1`/`0.5` scale factors.
- Prefer constants referenced once (a tuning knob) over hot constants (math).

## Risks

- The recomp has no debug info: a wrong constant can silently break the streamer and corrupt saves.
- The 360 build may compute distances from a table, not literals; then the scan finds nothing
  useful and the branch needs a different approach (trace the streamer's reads).
- Any patched `gtav_game.so` is versioned to the dumps; regenerate after codegen changes.

## Status

- [x] first `lod_scan.py` run on the current `gtav_game.so`
- [ ] measurement harness (guest Pss before/after) automated
- [ ] first patched constant tested

### First scan result (2026-12-12)

`lod_scan.py` decodes ADRP+ADD/LDR and FMOV literals in the 83 MB `.text`:

```
771 float constants referenced directly (all ranges)
  757 below 1.0          (<1)
    2 in [1, 10)
    9 in [100, 1000)     e.g. 184.231 in sub_827B35B0
    1 in [1k, 10k)       e.g. 4202.27 in sub_8252C4B0
    2 above 10k
```

So the streamer/LOD distances are **not** direct float literals in the code: almost every
referenced constant is a small math value. The tuning values most likely live in `.data` /
`.data.rel.ro` tables (per-level LOD distances) that the streamer reads through a pointer.

Consequence for the branch: the next step is data-driven, not literal-driven:

1. find the streamer structures by tracing reads of the RPF/streaming names from the guest side
   (`GTAV_TRACE_*` hooks can log the guest addresses of large reads), or
2. scan `.data` for arrays of monotonic floats (a LOD distance ladder looks like
   `[d0 < d1 < ... < dn]` with values in the 50-3000 range), and cross-reference them against
   functions that index by LOD level.

