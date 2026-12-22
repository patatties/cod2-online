# Toujane benchmark (bench.cpp)

A repeatable, scripted benchmark on `mp_toujane` for weighing future performance changes (mod code, DXVK,
TwoFly/Wine, driver settings). The mod itself walks a fixed loop, turns while walking, raises the scoped
sniper scope and fires, and writes per-phase frame-time / present-time / jitter statistics in a
machine-readable form. Everything is driven inside the mod with the engine's own client commands
(`+forward`, `+right`, `+attack`, `toggleads`, `setviewpos`, ...): no OS input is synthesised or captured.

## Recording your own moves

In the main menu, or in a match your own game hosts while nobody else is on it, open the console (`~`) and
type:

```
recordstart peter1
```

That is all. The mod starts your own Toujane server (team deathmatch, cheats on through the game's own
`devmap`, not offered to Steam friends), picks allies and the Scoped Lee-Enfield for you, puts you on the
fixed start and starts recording. Typed in your own match (any map, any mode), it first restarts that match as
this Toujane record server (`recordstart: restarting as your Toujane record server for peter1 ...`). From the
teleport until the recording starts (about 3 s) you are held still (the middle of the screen says
`Get ready - recording peter1 starts in a moment`): walking, firing and turning do nothing yet, so every
recording starts on exactly the same spot. Then the console and the middle of the screen say:

```
Recording peter1 - type recordstop to finish
```

Play your round loop (walk, look around, scope, shoot). Then open the console and type:

```
recordstop
```

```
Saved peter1 (63 s, 3790 frames) to Documents/My Games/CoD2-Online/bench
```

You stay in the game. `recordstart peter2` on that same server records again from the fixed start; leave
the match through the menu when you are done (leaving while recording saves the recording too).

* **Name**: letters, digits, `-` and `_` only (at most 40). Without a name the recording is called
  `rec-YYYYMMDD-HHMMSS`. An existing `bench/<name>.rec` is never overwritten: the new one becomes
  `<name>-2`, `<name>-3`, ...
* **Your own game only, with nobody else on it.** From the main menu, on the record server, or in a match your
  own game hosts with no other player on it (that match ends: it is restarted as the record server). On someone
  else's server, or with other players on your server, `recordstart` changes nothing and says why:
  `recordstart refused: you are on someone else's server` / `recordstart refused: other players are on your
  server` (cheats are never switched on where others play).
* Every answer appears in the middle of the screen (the game's own bold message line) and in the console:
  `Recording ...`, `Saved ...`, `recordstart refused: <reason>`, `recordstop: no recording running`, ... In the
  main menu only the console shows it.
* `recordstop` without a running recording shows `recordstop: no recording running`.
* Your `g_gametype` setting is only switched to `tdm` while the record server starts and is put back as soon
  as it runs; nothing else of your settings changes.

What is recorded: per frame the client's own `CL_CreateCmd` usercmd (the command the game sends to the
server: view angles, buttons, forward/right movement, weapon bytes) plus the view angles, the frame time and
the server-time step. No OS input is read or injected. The file is `bench/<name>.rec` (text, see
"Recording file" below).

## Running the benchmark and replays (environment only)

There are no other console commands: the scripted benchmark and the replays run only from environment
variables set for the game process (that is how the coordinator runs them through TwoFly/Wine on the Mac, and
how the Windows tests run them). With `+map mp_toujane` on the command line and `COD2O_TESTMENU=1` the join
menus answer themselves.

| variable | what it does |
|---|---|
| `COD2O_BENCH=1` | scripted 41 s loop from the fixed start (phases below) |
| `COD2O_BENCH_TAG=<tag>` | name of the output files (default: local timestamp) |
| `COD2O_BENCH_QUIT=1` | quit the game when the run is done |
| `COD2O_BENCH_SETTLE_MS=<ms>` | settle time after the fixed start before measuring (default 3000) |
| `COD2O_BENCH_SHOTS=1` | back-buffer screenshots during idle/walkturn/zoom/shoot (also on with `COD2ONLINE_TESTMODE=1`) |
| `COD2O_BENCH_REPLAY=<name>` | replay `bench/<name>.rec` from its start pose (version 3; older files: the fixed start) and measure it |
| `COD2O_BENCH_REPLAY_LOOPS=<n>` | repeat the replay n times (fixed start before every loop, default 1) |
| `COD2O_BENCH_RECORD=<name>` | with `COD2O_BENCH=1`: also record the scripted run's input; alone: record from the fixed start until `recordstop` |
| `COD2O_BENCH_RECORD_SECONDS=<n>` | stop such a recording after n seconds |

### Windows (offscreen test, background)

```
tests\run_background_test.ps1 -Mode bench          (scripted loop at 60 fps + replays at 0 and 125)
tests\run_background_test.ps1 -Mode recordstart    (recordstart/recordstop from the main menu and the own
                                                    match, hold, version 3 and version 2 replays)
```

Both use the retail exe offscreen (`COD2ONLINE_TESTMODE=1`, windowed, no sound). Manual Windows run:

```
set COD2O_BENCH=1
set COD2O_BENCH_TAG=win-960x600
set COD2O_TESTMENU=1
CoD2MP_s_retail.exe +set r_fullscreen 0 +set r_customMode 960x600 +set r_swapInterval 0 +map mp_toujane
```

### macOS (TwoFly / Wine)

TwoFly starts the game with `+map mp_toujane` and the variables above in the environment, e.g.

```
COD2O_TESTMENU=1 COD2O_BENCH=1 COD2O_BENCH_TAG=mac-ultrawide COD2O_BENCH_QUIT=1
COD2O_TESTMENU=1 COD2O_BENCH_REPLAY=peter1 COD2O_BENCH_TAG=mac-peter1-1440p COD2O_BENCH_QUIT=1
```

Result files are in `Documents/My Games/CoD2-Online/bench/` (`COD2ONLINE_HOME` overrides the home folder).

### Replays are time-based

A replay does not play one recorded frame per game frame: it follows the game's own clock. Every frame it
takes the server time the game gives its usercmd (`serverTime`, never changed) and applies the input that was
in effect at that time of the recording:

* forward/right movement and held buttons from the recorded frame covering that time;
* view angles interpolated between the two recorded frames around it (the short way round, both the float
  view angles and the 16-bit usercmd angles);
* every recorded button press exactly once (attack, ADS, reload, use, stance ...): a tap that falls inside
  one replay frame is still delivered, two presses inside one replay frame become press, release, press;
  holds last as long as in the recording; weapon changes are delivered once, in order;
* a usercmd with the same `serverTime` as the previous one repeats the previous input (the server never runs
  it, `SV_UserMove` exe `0x004562D6`); recorded frames with a server-time step of 0 are skipped for the same
  reason.

So a recording made at 60 fps (a 60 Hz panel with vsync) replays the same path at 100-800 fps offscreen, and
the other way round. The replay ends when the recording's duration is reached (per loop). At the end it logs
how close it came:

```
bench: replay summary: rec1, 1 loop(s), avg 734.2 fps, com_maxfps 0: duration 41.07 s (recorded 41.07 s, +0.01%),
server time 41073 ms (recorded 41072 ms), attack presses 4 (recorded 4), shots 2 (recorded 2), end pose 18.0 units
from the recorded end (xy 18.0), yaw diff 0.01 deg, pitch diff 0.00 deg (at the recording's end time)
```

(shots = ammo + clip used; end pose = the server-side player position and view angles, taken at the same server
time as the recording's end pose: the replay interpolates between the two server states around it.) The JSON of
a replay has the same numbers in `replay_check`.

What is left over is CoD2's own movement at another step size, not the replay: the server moves the player once
per usercmd and snaps the velocity to whole units each time, so 1-2 ms steps (unlimited fps) move a little
differently than the 16-17 ms steps of a 60 fps recording; over the 41 s loop (walls included) that was 16-45
units at 570-850 fps and 4-7 units at 125 fps. Timing, presses, shots and angles match.

### Recording file

`bench/<name>.rec`, text. Header:

```
cod2o-bench-rec 3
map mp_toujane
start 921.00 1646.00 216.00 0.00 0.00
duration <server ms> <wall ms>
presses <attack presses the server ran>
shots <ammo used, -1 unknown>
end <x y z> <pitch yaw roll> <ms>     (server position and view angles when the recording stopped, and their
                                      server time in ms since the first recorded frame)
startpose <x y z> <pitch yaw roll> <d0 d1 d2>
                                      (server position (feet) and view angles right before the first recorded
                                      frame, and the player's delta_angles then, 16-bit units)
frames <n>
```

then one line per frame: `i dt_ms serverTime_delta_ms viewPitch viewYaw viewRoll cmdA0 cmdA1 cmdA2 buttons
fwd right b8 b9 b1a b1b` (the same line as version 1; version 1 files still replay, without the comparison
values).

`start` is the nominal fixed start. `startpose` (version 3) is where the recording really began; a version 3
replay starts there (see "Fixed start"). Version 1 and 2 files (no `startpose`) replay from the nominal fixed
start, as before.

## Fixed start

Every scripted run, recording and replay first runs the same fixed start on `mp_toujane`:

* team allies and the Scoped Lee-Enfield from the join menus (`recordstart` and `COD2O_TESTMENU=1` answer
  them);
* `give enfield_scope_mp`, `give ammo` (full ammo), `setviewpos 921 1646 216 0` (the replay of a version 3
  recording: its own start pose, below);
* the player is held still from before the teleport until the run (recording, replay loop, scripted phases)
  starts: movement, buttons (fire, aim, jump, crouch, prone) and turning are dropped from the usercmd the game
  sends (`CL_CreateCmd`), and the usercmd and view angles stay at the start angles (pitch 0 / yaw 0). So a
  recording starts exactly on the fixed start (in 0.2.27 the player could walk during the settle: Peter's
  recording began 72 units away while its header said 921 1646 216), and the usercmd angles the server last ran
  are the start angles too: `setviewpos` sets `delta_angles = start - those angles`, and the view is exactly the
  start view in every run (and a recording's usercmd angles mean the same in its replay);
* `EF_TELEPORT_BIT` (`client->ps.eFlags` bit 1) is cleared after the teleport: `setviewpos` leaves the bit set
  in the server player state, and while it is set client movement input is not applied (the player stands
  still); the fixed start also logs `bench: start pose vieworg (...) angles (...)`,
  `bench: fixed start check ok: vieworg (...) near target (921 1646 216), yaw 0.0; server origin (...) ...; player
  held still (N usercmd(s) with input dropped)` and, when a recording starts, `bench: recording start pose: server
  origin (...) view pitch ... yaw ... roll ..., delta_angles ...; N units from the fixed start (921 1646)`.

**Version 3 replays** start where the recording really began: `setviewpos <x> <y> <z + viewheight> <yaw>` from
the `startpose` line (the game puts the feet at `z - viewheight + 1`; the player lands where the recording
began), with the usercmd held at `yaw - recorded delta_angles`, so the replay gets the recording's
`delta_angles` and every recorded view angle means the same view. Every loop logs `bench: replay loop N start
pose: ... -> the recording's start pose` (origin within 0.5 units, yaw within 0.05 deg, same `delta_angles`;
otherwise `NOT the recording's start pose`).

**Cheats.** `give` and `setviewpos` need `sv_cheats`. The fixed start only ever runs on the listen server of
this game, with no other human player on it, on `mp_toujane`; anywhere else it is refused (`bench: fixed start
refused: ...`, nothing sent, no teleport). On the record server cheats are on from `devmap` itself. On a plain
`map` server (the environment runs with `+map mp_toujane`) `sv_cheats` is switched on through the dvar API for
the fixed start only (the console `set` refuses it) and put back right after it
(`bench: sv_cheats restored to 0 after the fixed start`).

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
bench: fixed start: team allies (join menu), weapon enfield_scope_mp, ammo full, setviewpos 921 1646 216 yaw 0 (sv_cheats on for the fixed start only; local listen server, host client 0, no other players)
bench: sv_cheats restored to 0 after the fixed start
bench: fixed start weapon ok: enfield_scope_mp
bench: start pose vieworg (921.0 1646.0 216.4) angles (pitch 0.00 yaw 0.00 roll 0.00) fov 90.40/64.37
bench: fixed start check ok: vieworg (921.0 1646.0 216.4) near target (921 1646 216), yaw 0.0; server origin (921.0 1646.0 156.4) view yaw 0.00 pitch 0.00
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
`r_aaSamples`, `cl_yawspeed`), `start`/`end` pose, `total` stats and `phases[]` with all numbers below,
`game_frame_starts` (the same numbers for the `game_ms` intervals) and `pacing` (Wine vsync pacing state at the
end of the run, e.g. `every vblank, slot 16.667 ms`, or `off (Windows)`).
Use the same tag for a baseline and a candidate and diff the JSON; the header records the resolution and
vsync settings so runs with different settings are not mistaken for code differences.

`bench/bench-<tag>.csv` - one row per measured frame, in order: `t_ms,phase,frame_ms,present_ms,game_ms,pace_ms`
(`t_ms` is cumulative from the start of the measurement). The frame hook is the same observer path as
`framepacing`: `frame_ms` = wall-clock time between two Present calls (QPC ms, render thread), `present_ms` = time
spent inside the real `Present`, `game_ms` = interval between the game's two latest time reads (the `Com_EventLoop`
call in `Com_Frame` that sets `com_frameTime`, measured on every platform: the game-time steps the eye sees, while
`frame_ms` only shows when frames reached `Present`; `0` when no new time read happened since the previous row),
`pace_ms` = the Wine vsync pacer's wait before that Present (`0` on Windows or
with `COD2O_PACING=0`; not included in `present_ms`). Readers that take the columns by name keep working; the
first four columns are unchanged.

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
* **within 10% of the display period** (`within10_period_pct`, with `display_period_ms` = 1000 / display Hz; -1
  when the refresh is unknown) - share of the frame intervals within +-10% of one refresh period. With vsync on
  this is the share of frames that arrived on the display's cadence; Peter's first visible Mac session
  (`bench-peter1`, 60 Hz, vsync on, before the Wine vsync pacing) had 44.9% (23/10 ms alternation), the target
  is > 90%. In the log it is appended to every stats line: `..., within 10% of the 16.67 ms display period 44.9%`.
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

`tests\run_background_test.ps1 -Mode recordstart` (retail exe, no `+map`, no `COD2O_TESTMENU`):
`+recordstart wintest` -> `recordstart: client state 0, server running 0 ... -> start own record server`,
`g_gametype dm -> tdm`, `own record server is up (devmap mp_toujane, g_gametype tdm, sv_cheats 1, not advertised)`,
`g_gametype restored to dm`, menus `serverinfo_tdm` (close) / team (allies) / `weapon_british`
(`enfield_scope_mp`), `fixed start ... (sv_cheats already on: devmap; local listen server, host client 0, no other
players)`, `fixed start check ok`. With `COD2O_BENCH_TEST_SETTLE_INPUT=1` (walking, firing and turning fed into
every held usercmd) the recording still starts on the fixed start: `bench: recording start pose: server origin
(921.00 1646.00 156.12) view pitch 0.00 yaw 0.00 roll 0.00, delta_angles 0 0 0; 0.00 units from the fixed start
(921 1646); player input held back during the fixed start: 245 usercmd(s)`. On screen (console + centre line,
back-buffer screenshots): `Get ready - recording wintest starts in a moment`, `Recording wintest - type recordstop to
finish`; `recordstop` (rcon) -> `Saved wintest (7 s, 432 frames) to ...\bench`, `wintest.rec` version 3 with
`startpose 921.00 1646.00 156.12 0.00 0.00 0.00 0 0 0`. `recordstart wintest` again on the record server ->
`record on the own record server`, `recordstart: back to the start for wintest-2 ...`, `Saved wintest-2`;
`recordstop` without a recording -> `recordstop: no recording running`. Replays (`+map mp_toujane`, 125 fps):
`wintest` twice -> `replay loop 1 start pose: ... 0.09 units, yaw 0.00 deg off -> the recording's start pose`
(loop 2 the same), `sv_cheats restored to 0 after the fixed start`, end pose 0.1 units; a copy moved to where
Peter's 0.2.27 recording began (`startpose 993.20 1630.20 156.00 0.00 12.50 0.00 0 2275 0`) -> `setviewpos 993.20
1630.20 216.00 yaw 12.50`, loop start `server origin (993.20 1630.20 156.16) view yaw 12.50 ..., delta_angles 0 2275
0: 0.16 units`, end pose 0.0 units from the moved end; a version 2 copy -> `replay starts from the fixed start
(version 2 recording: no start pose)`, end pose 0.2 units. In the player's own match (`+map mp_toujane`,
`g_gametype dm`, spawned, then `recordstart wintest3`): `... other players 0 -> restart as the own record server
(own listen server, nobody else on it)`, on screen `recordstart: restarting as your Toujane record server for
wintest3 ...`, the record server comes up as a new server (`sv_serverid 16 -> 32`), the player's `g_gametype dm` is
back, recording start 0.00 units from the fixed start, `Recording wintest3 ...`; a second `recordstart` -> on
screen `recordstart refused: already recording wintest3 - type recordstop first`; `Saved wintest3 (11 s, 659
frames)`.

`tests\run_background_test.ps1 -Mode bench`: scripted run recorded at `com_maxfps 60` (62.3 fps, 2559 frames,
41.05 s, 4 attack presses, 2 shots: the bolt-action skips presses while it reloads), replayed time-based (since
version 3 both replays start on the recording's own start pose; 2026-12-22 again: end pose 30.4 units at
unlimited fps, 6.2 units at 125 fps):

| replay | avg fps | duration (recorded 41.05 s) | presses | shots | end pose (same server time) |
|---|---|---|---|---|---|
| `com_maxfps 0` | 847.2 | 41.05 s (-0.01%) | 4 / 4 | 2 / 2 | 28.8 units, yaw 0.00 deg |
| `com_maxfps 125` | 124.7 | 41.05 s (-0.01%) | 4 / 4 | 2 / 2 | 6.7 units, yaw 0.00 deg |

Other runs gave 16.1 / 18.0 / 21.7 / 45.0 units at unlimited fps and 3.8 / 5.1 / 5.9 units at 125 fps (the
step-size effect above). Fixed start in every run: `vieworg (921.0 1646.0 216.1-216.4)`, yaw 0.0 (the
resting height differs a fraction of a unit with the frame rate).

Not verified: a Mac/Wine run of this version, a recording with real player input after the hold (the tests
record no input, simulated input during the hold, or the scripted loop), a live refusal on someone else's server
or with other players on the server (connecting to another server needs a CD key the test machine does not have;
the self-test covers those rules).

## Function-level profile of a run

Add `COD2O_PROFILE=1 COD2O_PROFILE_MS=2 COD2O_PROFILE_DUMP=1` to any run above: every main-thread sample (address,
up to 12 return addresses, x87/SSE control words) goes to `<home>\profile\profile-<COD2O_BENCH_TAG>.csv` next to the
usual `profile:` lines; the format is in docs/FIXES.md "Main-thread profiler". The `bench: phase` lines in
`cod2online.log` give the time span of each phase (`t_ms` in the CSV counts from the sampler start, logged as
`profile: sampler started`). A/B of the SSE culling (fix 38) on a Mac: the same run with `COD2O_SSECULL=0` and
without it. A/B of both SSE ports (fixes 38 and 39): A with `COD2O_SSECULL=0 COD2O_SSEFX=0` (all x87), B with the
defaults (both on under Wine), alternating A B A B A B; `COD2O_SSEFX=0` alone isolates the FX part.
