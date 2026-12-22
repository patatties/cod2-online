# Toujane benchmark (bench.cpp)

A repeatable, scripted benchmark on `mp_toujane` for weighing future performance changes (mod code, DXVK,
TwoFly/Wine, driver settings). The mod itself walks a fixed loop, turns while walking, raises the scoped
sniper scope and fires, and writes per-phase frame-time / present-time / jitter statistics in a
machine-readable form. Everything is driven inside the mod with the engine's own client commands
(`+forward`, `+right`, `+attack`, `toggleads`, `setviewpos`, ...): no OS input is synthesised or captured.

## Running

### Windows (offscreen test, background)

```
work\test-bench.cmd bench
```

Runs `tests\run_background_test.ps1 -Mode bench` with the retail exe (`+map mp_toujane`, `960x600`,
windowed, offscreen `COD2ONLINE_TESTMODE=1`, `COD2O_TESTMENU=1`). The script checks the log, JSON, CSV, the
record/replay run and the screenshots (`bench_win1_idle/walkturn/zoom/shoot.bmp`).

Manual Windows run (an in-game console works too):

```
set COD2O_BENCH=1
set COD2O_BENCH_TAG=win-960x600
set COD2O_TESTMENU=1
CoD2MP_s_retail.exe +set r_fullscreen 0 +set r_customMode 960x600 +set r_swapInterval 0 +map mp_toujane
```

Without `COD2O_TESTMENU=1`, join a local server on Toujane yourself and open the console (`~`):

```
cod2o_bench win-960x600          (scripted loop; fixes the start pose first)
```

### macOS (TwoFly / Wine)

TwoFly starts the game into Toujane as usual (Play > Multiplayer > local server, `mp_toujane`). Open the
in-game console (`~`) and type:

```
cod2o_bench mac-<tag>            (scripted loop; e.g. cod2o_bench mac-ultrawide)
```

The mod puts the player on the fixed start, runs the 41 s loop and writes the files below. Type `quit` after
the log says `bench: run done`, or pass `COD2O_BENCH_QUIT=1` in the environment TwoFly starts the game with
so the game quits by itself. The same works purely with environment variables (exact names below) if the
game is started with them set:

```
COD2O_BENCH=1
COD2O_BENCH_TAG=mac-ultrawide
COD2O_BENCH_QUIT=1               (optional: quit after the run)
COD2O_BENCH_SETTLE_MS=3000       (optional, default 3000 ms after the fixed start before measuring)
COD2O_BENCH_SHOTS=1              (optional: back-buffer screenshots during idle/walkturn/zoom/shoot,
                                  also on when COD2ONLINE_TESTMODE=1)
```

Result files are in `Documents/My Games/CoD2-Online/bench/` (or `%USERPROFILE%\Documents\My Games\CoD2-Online\bench\`
on Windows; `COD2ONLINE_HOME` overrides the home folder).

### Recording your own moves and replaying them

`cod2o_bench_record <tag>` (or `COD2O_BENCH_RECORD=<tag>`) first fixes the start pose, then records the
client's own `CL_CreateCmd` usercmd stream per frame: view angles (pitch/yaw/roll), `cmd.angles`, buttons,
`forwardmove`/`rightmove`, the remaining command bytes, the frame dt and the `serverTime` delta. Play your
normal round loop (walk, look around, scope, shoot); stop with `cod2o_bench_record_stop` in the console, or
set `COD2O_BENCH_RECORD_SECONDS=<n>` as a safety limit. The result is `<home>/bench/<tag>.rec` (text,
versioned header `cod2o-bench-rec 1`, `map`, `start`, `frames`, then one line per frame).

`cod2o_bench_replay <tag>` (or `COD2O_BENCH_REPLAY=<tag>`) applies the same fixed start and feeds the
recorded frames back into the same client command path (setting view angles, forwardmove/rightmove,
buttons and the recorded `serverTime` deltas directly; no OS input). The whole replay is measured as one
`replay` phase plus a per-second line; `COD2O_BENCH_REPLAY_LOOPS=<n>` repeats it (default 1). A replay runs
frame-for-frame from the recorded clock, so its length and frame count match the recording within a few
frames.

For recording with the scoped sniper: pick the **Scoped Lee-Enfield** in the join weapon menu (allies /
British). The fixed start sends `give enfield_scope_mp` and `give ammo` and checks that this weapon is the
active one; when another weapon is active the log shows `bench: fixed start weapon check FAILED` — the
engine's `give` cannot replace an occupied primary slot, so choose the sniper in the menu and start the
record command right after spawning.

## Fixed start

Every scripted run, record and replay first runs the same fixed start on `mp_toujane`:

* team allies (the test hook answers the join menus; in manual play pick allies in the team menu);
* `give enfield_scope_mp`, `give ammo` (full ammo);
* `setviewpos 921 1646 216 0` with `sv_cheats` set (via the dvar API; the console `set` refuses it);
* viewangles set to pitch 0 / yaw 0;
* `EF_TELEPORT_BIT` (`client->ps.eFlags` bit 1) is cleared after the teleport: `setviewpos` leaves the bit set
  in the server player state, and while it is set client movement input is not applied (the player stands
  still); the fixed start also logs `bench: start pose vieworg (...) angles (...)` and
  `bench: fixed start check ok: vieworg (...) near target (921 1646 216), yaw 0.0`.

The target `(921 1646 216)` is a Toujane spawn point with open ground in front (the loop walks, strafes and
walks back without hitting a wall).

## Phases (41 s of measuring after the settle time)

| phase | time | what it does |
|---|---|---|
| `idle` | 3 s | standing, no keys (screenshot) |
| `walk` | 4 s | `+forward` |
| `strafe_r` | 2 s | `+moveright` |
| `strafe_l` | 2 s | `+moveleft` |
| `turn` | 4 s | `+right`, `cl_yawspeed 90` (360 deg/4 s), standing |
| `walkturn` | 6 s | `+forward` + `+right`, `cl_yawspeed 60` (screenshot) |
| `zoom` | 3 s | `toggleads` (scoped sniper), slow `+right` at 20 deg/s from 1 s (screenshot) |
| `shoot` | 7 s | in scope: 3 shots (`+attack` 160 ms each, bolt reload between), then `leaveads` and a hip burst (screenshot) |
| `walkback` | 4 s | `+back` |
| `walkturn2` | 6 s | `+forward` + `+right`, `cl_yawspeed 60` |

The phase table is a constant in `src/mod/bench.cpp` (`kPhases`); changing it changes both the scripted
run and the baseline, so keep the names/durations stable for A/B comparisons. The exact keys are the
engine's own client commands (`toggleads`/`leaveads` are the right-mouse bind in the stock configs).
The shoot markers are `bench: shoot: scoped shot 1..3` and `bench: shoot: hip burst start`.

## Output

`cod2online.log` (home folder):

```
bench: fixed start: team allies (join menu), weapon enfield_scope_mp, ammo full, setviewpos 921 1646 216 yaw 0 (sv_cheats set)
bench: fixed start weapon ok: enfield_scope_mp
bench: start pose vieworg (921.0 1646.0 216.4) angles (pitch 0.00 yaw 0.00 roll 0.00) fov 90.40/64.37
bench: fixed start check ok: vieworg (921.0 1646.0 216.4) near target (921 1646 216), yaw 0.0
bench: phase idle: 3.00 s, 2082 frames: avg 693.5 fps (1.44 ms), 1% low 267.4 fps (3.74 ms), median 1.36 p95 2.01 p99 2.86 max 9.16 ms, >33ms 0 >50ms 0 >100ms 0, present median 0.42 p95 0.58 max 2.82 ms, jitter stddev 0.36 ms, >10% 552, hitches 29
...
bench: phase shoot pose vieworg (...) angles (pitch 0.00 yaw -550.17) fov 90.40, minfov 17.96 maxfov 90.40, yawrange 0.0
bench: summary: 40.99 s, 32397 frames: avg 790.3 fps (1.27 ms), 1% low 303.3 fps (3.30 ms), median 1.23 p95 1.76 p99 2.57 max 10.55 ms, >33ms 0 >50ms 0 >100ms 0, present median 0.42 p95 0.57 max 4.52 ms, jitter stddev 0.35 ms, >10% 17714, hitches 416
bench: wrote ...\bench\bench-win1.json
bench: wrote ...\bench\bench-win1.csv (32397 frames)
```

`bench/bench-<tag>.json` - version 1 summary: timestamp, `mod_version`, map, `mode` (`scripted` / `record` /
`replay`), `platform` (`windows` / `wine`, plus `wine_version`), `settle_ms`, `resolution`
(`backbuffer_width/height`, `fullscreen`, `r_mode`, `r_customMode`), `dvars` (`r_swapInterval`,
`presentation_interval_requested/effective` hex, `display_hz`, `com_maxfps`, `r_smp_backend`,
`r_aaSamples`, `cl_yawspeed`), `start`/`end` pose, `total` stats and `phases[]` with all numbers below.
Use the same tag for a baseline and a candidate and diff the JSON; the header records the resolution and
vsync settings so runs with different settings are not mistaken for code differences.

`bench/bench-<tag>.csv` - one row per measured frame, in order: `t_ms,phase,frame_ms,present_ms` (`t_ms` is
cumulative from the start of the measurement). The frame hook is the same observer path as `framepacing`:
frame time = wall-clock time between presents (QPC ms), present time = time spent inside `Present` (ms).

## Numbers

* **avg fps / avg ms** - 1000 / mean frame interval; the plain throughput number, but a single slow frame
  barely moves it.
* **1% low fps / low ms** - mean of the slowest 1% frames (`ceil(frames/100)` at least 1); the "worst
  sustained" number players feel as stutter.
* **median / p95 / p99 / max ms** - sorted frame-interval percentiles with linear interpolation between
  ranks; median is the typical frame, p99 the worst 1% boundary, max the single worst interval.
* **>33ms / >50ms / >100ms** - frames slower than 30 / 20 / 10 fps (durational hitches).
* **present median / p95 / max ms** - time spent inside `Present`: how much of each frame is the swap/present
  itself (vsync wait or DXVK/MoltenVK present cost). A large present share with a small frame time means
  present-bound or vsync-throttled; rising present times on the same frame rate point at the present path.
* **jitter stddev ms** - standard deviation of frame intervals; lower is smoother.
* **>10%** - frames whose interval deviates more than 10% from the phase median (count; compare with the
  phase's `frames`).
* **hitches** - frames whose interval is more than 2x the phase median (a frame that took twice as long as
  usual or more).
* **minfov / maxfov / yawrange** in `bench: phase ... pose` lines prove that the phase did what it should:
  `zoom` drops minfov below 45 deg (sniper scope, ~18 deg at 960x600), `turn`/`walkturn`/`walkturn2` show a
  yaw range of ~360 deg, `walk`/`strafe`/`walkback` move the vieworg.

## Comparing two runs

```
python - <<'PY'
import json,sys
a=json.load(open(sys.argv[1])); b=json.load(open(sys.argv[2]))
print(a['tag'], 'vs', b['tag'])
for pa,pb in zip(a['phases'],b['phases']):
    print(f"{pa['name']:9} avg {pa['avg_fps']:7.1f} -> {pb['avg_fps']:7.1f} fps | "
          f"1% {pa['low1_fps']:6.1f} -> {pb['low1_fps']:6.1f} | p95 {pa['p95_ms']:5.2f} -> {pb['p95_ms']:5.2f} ms | "
          f">33ms {pa['over33']:4d} -> {pb['over33']:4d} | hitches {pa['hitches']:4d} -> {pb['hitches']:4d}")
PY bench-base.json bench-candidate.json
```

Store baselines outside the repo or attach them to the PR; compare runs with the same resolution, vsync
(`r_swapInterval`), `com_maxfps`, `r_aaSamples` and `r_smp_backend` (all in the JSON). A change is an
improvement only if the phase(s) it targets improve without a worse `hitches`/`>33ms` count elsewhere.

## Verified on Windows (offscreen, 960x600, 2026-12-22)

`tests\run_background_test.ps1 -Mode bench`: scripted run `bench-win1` (10 phases, 41 s, ~32k frames) and
record/replay `bench-win1-replay` (32410 frames from 32407 recorded). Fixed start both runs:
`vieworg (921.0 1646.0 216.4) angles (pitch 0.00 yaw 0.00)`. Markers: `turn` yaw range 359.9 deg,
`walkturn` 359.8 deg, `zoom` minfov 17.96 deg, three scoped shots + hip burst; `walk` moved ~178 units.
Replay end pose `(708.2, 1813.9, 208.4)`, scripted `(677.9, 1820.3, 208.7)`: 31.0 units apart, yaw diff
0.0 deg after 41 s. Screenshots: `bench_win1_zoom.bmp` (scope visible, fov 18 deg), `bench_win1_shoot.bmp`
(ammo 8|60 after the scoped shots), `bench_win1_walkturn.bmp` (turned view).

Not verified: a Mac/Wine run (no Mac in this session) and a manual real-input recording (the record/replay
test records and replays the scripted run's own usercmd stream; Peter's recorded play uses the same path).
