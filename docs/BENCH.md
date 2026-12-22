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
server: view angles, buttons, forward/right movement, weapon bytes) plus the view angles, the frame time, the
server-time step and the position the server moved you to with it. No OS input is read or injected. The file is `bench/<name>.rec` (text, see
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
| `COD2O_BENCH_REPLAY=<name>` | replay `bench/<name>.rec` from its start pose (version 3 and 4; older files: the fixed start) and measure it |
| `COD2O_BENCH_REPLAY_LOOPS=<n>` | repeat the replay n times (fixed start before every loop, default 1) |
| `COD2O_BENCH_RECORD=<name>` | with `COD2O_BENCH=1`: also record the scripted run's input; alone: record from the fixed start until `recordstop` |
| `COD2O_BENCH_RECORD_SECONDS=<n>` | stop such a recording after n seconds |
| `COD2O_BENCH_SCRIPT=moves` | with `COD2O_BENCH=1`: the 31 s movement script instead of the phases (walk, strafe, turn, jump, crouch, prone, zoom, shots, walls, with mouse-like view changes): input for the replay tests, not a benchmark. `=turret`: 7 s on the machine gun `peter1` uses |
| `COD2O_BENCH_REPLAY_TIMEBASED=1` | diagnosis only: the old time-based replay (below); never use it to compare performance |
| `COD2O_BENCH_REPLAY_FREE_FRAMES=1` | diagnosis only: the recorded usercmds, not held to their server frames |

### Windows (offscreen test, background)

```
tests\run_background_test.ps1 -Mode bench          (scripted loop at 60 fps + replays at 0 and 125)
tests\run_background_test.ps1 -Mode recordstart    (recordstart/recordstop from the main menu and the own
                                                    match, hold, version 4, 3 and 2 replays)
tests\run_background_test.ps1 -Mode replayexact    (movement script at 60 fps, replays at 30, 60, 125, 250 and 0,
                                                    and the old replay as the counter-check)
tests\run_background_test.ps1 -Mode replayfile -ReplayRec <file.rec>   (that recording at 60, 125 and 0)
```

All use the retail exe offscreen (`COD2ONLINE_TESTMODE=1`, windowed, no sound). Manual Windows run:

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

### Replays are command-exact

The server moves the player once per usercmd: `Pmove` runs over `cmd.serverTime - ps.commandTime` and rounds the
velocity to whole units at the end of every step. The path therefore depends on how the time is cut into usercmds,
not only on the input. A client makes one usercmd per frame, so the same input at another frame rate takes another
path: a few units on open ground, and a different route altogether once a wall, a jump or a doorway is involved (the
replays of `peter1` on the Mac ended 24 to 1600 units from the recorded end).

So a replay sends **the recorded usercmds themselves**, each with its recorded time step, buttons, angles,
movement and weapon, whatever the frame rate:

* every client frame sends the recorded usercmds whose time has come: none on a fast frame, several on a slow
  one (all of them, in order; at most 96 per frame, the rest on the next one). Their `serverTime` is the start of the
  replay plus the recorded time, never the frame's own time;
* a frame without a usercmd takes back the slot the game had reserved for it; its packet only repeats usercmds the
  server has already run, so the server does not move the player in that frame;
* the first usercmd of every packet goes over the wire in full. The stock game leaves out what did not change since
  the client's last snapshot, but the server fills the gaps from the player's state at that moment, so a stock server
  now and then runs a usercmd with an old view angle or button. In `peter1` that hit 5 to 10 of 5142 usercmds,
  different ones at every frame rate: enough to end 1612 units apart. Recording does the same, so a version 4 file
  holds what the server ran;
* the usercmds fall between the same server frames as in the recording. The server also moves the player in its own
  frames (every 50 ms): a mounted machine gun puts the player behind it, damage slows the player down. A usercmd is only sent once its
  server frame has run, and right before the server runs its next frame it first runs the usercmds that belong before it.
  The start of the replay waits up to 50 ms for the right point between two server frames. `sv_fps` must be the one of
  the recording (20, the default; the log says so if it is not);
* the server's first step starts from the recorded player state (below), so the first usercmd does what it did in the
  recording;
* the picture stays smooth: for the client's own prediction only, the usercmds that still wait for their server frame
  and a display command at the frame's own time are added (the next recorded usercmd cut off at that moment, view angles
  interpolated). They are never sent from there.

Nothing the client computes gets into the usercmds: mouse, keys, gun kick and weapon choice are overwritten by the
recorded values (the recorded angles already hold the recoil).

Every replay proves itself: a hook on the call with which the server runs a usercmd (`SV_UserMove`, exe `0x004562E2`)
compares each one with the recording and follows the player:

```
bench: replay loop 1 starts from the recorded player state: server origin (921.0000 1646.0000 156.1250), was (921.0000 1646.0000 156.1466), first step 16 ms
bench: replay loop 1 checkpoint 5 s (5007 ms): server origin (1094.875 1676.395 156.125) view yaw -12.23 pitch -9.09; recorded (1094.875 1676.395 156.125): 0.000 units
bench: replay loop 1 end pose at 31153 ms (the recording's end): server origin (271.125 2100.875 35.743) view yaw -140.45 pitch -6.19: 0.000 units from the recorded end
bench: replay loop 1: the server ran 1945 of 1945 recorded usercmds: 0 different, 0 missing, 0 not recorded, 0 in another server frame, 3 attack presses; client frames with 0 / 1+ usercmds due 246 / 1700, most in one frame 2, run right before a server frame 240; picture between two usercmds: a new position in 1040 of 1040 walking frames; largest distance from the recorded path 0.000 units (at 14055 ms)
bench: replay summary: moves60, 1 loop(s), command-exact, avg 62.4 fps, com_maxfps 60: duration 31.16 s (recorded 31.15 s, +0.02%), server time 31153 ms (recorded 31153 ms), attack presses 3 (recorded 3), shots 3 (recorded 3), end pose 0.000 units from the recorded end (xy 0.000), yaw diff 0.00 deg, pitch diff 0.00 deg (at the recording's end time)
```

**Only compare performance between replays that say `0 different, 0 missing, 0 not recorded, 0 in another server frame`.** (Shots = ammo +
clip used. The JSON has the same numbers in `replay_check`: `method`, `usercmds_different`, `usercmds_missing`,
`usercmds_not_recorded`, `usercmds_other_server_frame`, `max_path_distance`, `end_origin`, `checkpoints`.)

What is not the same as playing live at that frame rate: the server runs as many usercmds per second as the
recording has (62 for one made at 60 fps), not one per rendered frame.

**Older recordings.** The usercmds of every version hold everything the network carries, so all of them replay
command-exactly, and every replay of one file takes the same path at every frame rate. What the older files do not hold
cannot be exact against the *recording*:

| file | start of the replay | not known, so possibly different from the recording |
|---|---|---|
| version 4 | the recorded player state | - |
| version 3 | recorded position (rounded to 0.01) and view, standing still | which server frame each usercmd ran in (a fixed pattern is used: matters on a mounted gun and after damage), time step of the first usercmd (the second one's is used), height below 0.01, clip contents, speed if the player was still moving, the rare usercmds the recording's server ran with an old angle or button |
| version 1, 2 | the nominal fixed start, standing still | as version 3, and where the recording really started: a recording that began elsewhere (0.2.27 let the player walk before the `Recording` line, `peter1` started about 72 units away) takes its own, repeatable route |

**The old, time-based replay** (0.2.27 and before; `COD2O_BENCH_REPLAY_TIMEBASED=1`) sent one usercmd per rendered
frame with the input in effect at that time. Timing, presses and angles matched, the path did not. It is only kept as
the counter-check of the tests.

### Recording file

`bench/<name>.rec`, text. Header:

```
cod2o-bench-rec 4
map mp_toujane
start 921.00 1646.00 216.00 0.00 0.00
duration <server ms> <wall ms>
presses <attack presses the server ran>
shots <ammo used, -1 unknown>
end <x y z> <pitch yaw roll> <ms>     (server position and view angles after the last usercmd of the file, and
                                      its server time in ms since the first one)
startpose <x y z> <pitch yaw roll> <d0 d1 d2>
                                      (server position (feet) and view angles right before the first recorded
                                      frame, and the player's delta_angles then, 16-bit units)
startstate <25 hex words>             (version 4: the player state right before the server ran the first usercmd, raw
                                      32-bit values; order below)
ammo <index>:<count> ...              (version 4: non-zero ps.ammo and ps.ammoclip entries then)
clip <index>:<count> ...
frames <n>
```

then one line per frame: `i dt_ms serverTime_delta_ms viewPitch viewYaw viewRoll cmdA0 cmdA1 cmdA2 buttons
fwd right b8 b9 b1a b1b`, the same line as version 1, and since version 4 `serverX serverY serverZ serverFrame`: the
server's player position (feet) after it ran that usercmd, and the server frame it ran in (`level.time` then, in ms
relative to the `serverTime` of the first usercmd). A frame with a time step of 0 has none of these: the server never runs
a usercmd that is not newer than the last one. In version 4 the time step of frame 0 is the first usercmd's own step
(older files: 0), and frames the server had not run yet when the recording stopped are left out, so `end`, `shots`,
`presses` and the last frame belong together.

`startstate`, in this order (floats as their bits): `origin` x y z, `velocity` x y z, `oldVelocity` x y, `bobCycle`
(these nine are put back before a replay's first usercmd), `pm_type`, `pm_flags`, `pm_time`, `weaponTime`,
`weaponDelay`, `gravity`, `leanf`, `speed`, `groundEntityNum`, `eFlags`, `weapon`, `weaponstate`, `fWeaponPosFrac`,
`viewHeightTarget`, `viewHeightCurrent`, `aimSpreadScale` (these are only compared: `...; differs from the
recording: ...` in the log).

`start` is the nominal fixed start. `startpose` (since version 3) is where the recording really began; the replay starts
there (see "Fixed start"). Version 1 and 2 files (no `startpose`) replay from the nominal fixed start. Versions 1 to 3
still load; a mod older than version 4 refuses a version 4 file.

## Fixed start

Every scripted run, recording and replay first runs the same fixed start on `mp_toujane`:

* team allies and the Scoped Lee-Enfield from the join menus (`recordstart` and `COD2O_TESTMENU=1` answer
  them);
* `give enfield_scope_mp`, `give ammo` (full ammo), `setviewpos 921 1646 216 0` (the replay of a version 3 or 4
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
  origin (...) view pitch ... yaw ... roll ..., delta_angles ...; N units from the fixed start (921 1646)`;
* the run starts when the settle time is over and the player is at rest: standing, not moving, weapon ready, not
  zoomed (waits at most 6 s longer; matters before loop 2 and later, when the last loop ended prone or with the bolt
  still running).

The teleport leaves the player at a resting height that differs by up to 0.4 units with the frame rate. Right before
the server runs a replay's first usercmd the mod therefore writes the exact start state into the player state
(`bench: replay loop N starts from ...`): `startstate`, ammo and clips of a version 4 file; the `startpose` position of a
version 3 file or 921 1646 156.125 (the ground at the fixed start) for older ones, standing still. Loop 2 and later get
loop 1's ammo and clips.

**Version 3 and 4 replays** start where the recording really began: `setviewpos <x> <y> <z + viewheight> <yaw>` from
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

`tests\run_background_test.ps1 -Mode recordstart` (retail exe, no `+map`, no `COD2O_TESTMENU`):
`+recordstart wintest` -> `recordstart: client state 0, server running 0 ... -> start own record server`,
`g_gametype dm -> tdm`, `own record server is up (devmap mp_toujane, g_gametype tdm, sv_cheats 1, not advertised)`,
`g_gametype restored to dm`, menus `serverinfo_tdm` (close) / team (allies) / `weapon_british`
(`enfield_scope_mp`), `fixed start ... (sv_cheats already on: devmap; local listen server, host client 0, no other
players)`, `fixed start check ok`. With `COD2O_BENCH_TEST_SETTLE_INPUT=1` (walking, firing and turning fed into
every held usercmd) the recording still starts on the fixed start: `bench: recording start pose: server origin
(921.00 1646.00 156.19) view pitch 0.00 yaw 0.00 roll 0.00, delta_angles 0 0 0; 0.00 units from the fixed start
(921 1646); player input held back during the fixed start: 245 usercmd(s)`. On screen (console + centre line,
back-buffer screenshots): `Get ready - recording wintest starts in a moment`, `Recording wintest - type recordstop to
finish`; `recordstop` (rcon) -> `Saved wintest (7 s, 434 frames) to ...\bench`, `wintest.rec` version 4 with
`startpose 921.00 1646.00 156.19 0.00 0.00 0.00 0 0 0`. `recordstart wintest` again on the record server ->
`record on the own record server`, `recordstart: back to the start for wintest-2 ...`, `Saved wintest-2`;
`recordstop` without a recording -> `recordstop: no recording running`. Replays (`+map mp_toujane`, 125 fps):
`wintest` twice -> `replay loop 1 start pose: ... 0.00 units, yaw 0.00 deg off -> the recording's start pose`
(loop 2 0.14), `sv_cheats restored to 0 after the fixed start`, path and end pose 0.000 units in both loops; a version 3
copy moved to where
Peter's 0.2.27 recording began (`startpose 993.20 1630.20 156.00 0.00 12.50 0.00 0 2275 0`) -> `setviewpos 993.20
1630.20 216.00 yaw 12.50`, loop start `server origin (993.20 1630.20 156.15) view yaw 12.50 ..., delta_angles 0 2275
0: 0.15 units`, end pose 0.000 units horizontally from the moved end (0.187 in height: the copy starts that much lower); a version 2 copy -> `replay starts from the fixed start
(version 2 recording: no start pose)`, end pose 0.062 units (height only: this recording started 0.062 above the ground,
which version 2 does not hold). In the player's own match (`+map mp_toujane`,
`g_gametype dm`, spawned, then `recordstart wintest3`): `... other players 0 -> restart as the own record server
(own listen server, nobody else on it)`, on screen `recordstart: restarting as your Toujane record server for
wintest3 ...`, the record server comes up as a new server (`sv_serverid 16 -> 32`), the player's `g_gametype dm` is
back, recording start 0.00 units from the fixed start, `Recording wintest3 ...`; a second `recordstart` -> on
screen `recordstart refused: already recording wintest3 - type recordstop first`; `Saved wintest3 (11 s, 660
frames)`.

`-Mode replayexact`: the movement script (31.2 s: walk, strafe, turn while walking, two jumps, crouch, prone, zoom,
three shots, a run against walls, mouse-like pitch and yaw changes all the way) recorded at `com_maxfps 60` (`moves60`,
1945 usercmds, 0 reached the server changed). Distances in units from the recording:

| replay of `moves60` | avg fps | usercmds the server ran / recorded | client frames with 0 / 1+ due | end pose | whole path, at most | checkpoints 5, 10, .. 30 s | presses | shots |
|---|---|---|---|---|---|---|---|---|
| `com_maxfps 30` | 30.3 | 1945 / 1945 | 342 / 602 | 0.000 | 0.000 | all 0.000 | 3/3 | 3/3 |
| `com_maxfps 60` | 62.4 | 1945 / 1945 | 246 / 1700 | 0.000 | 0.000 | all 0.000 | 3/3 | 3/3 |
| `com_maxfps 125` (two loops) | 124.6 | 1945 / 1945 | 2028 / 1856 | 0.000 | 0.000 | all 0.000 | 3/3 | 3/3 |
| `com_maxfps 250` | 248.6 | 1945 / 1945 | 5810 / 1934 | 0.000 | 0.000 | all 0.000 | 3/3 | 3/3 |
| `com_maxfps 0` | 825.8 | 1945 / 1945 | 23819 / 1945 | 0.000 | 0.000 | all 0.000 | 3/3 | 3/3 |
| recorded at `com_maxfps 0`, replayed at 30 | 30.2 | 24468 / 24468 (up to 33 a frame) | 305 / 637 | 0.000 | 0.000 | all 0.000 | 3/3 | 3/3 |
| old time-based replay, 30 | 30.2 | - | - | 0.008 | 71.735 | 0.524 10.262 33.649 9.683 6.302 16.477 | 3/3 | 3/3 |
| old time-based replay, 125 | 124.3 | - | - | 0.000 | 34.819 | 0.042 5.129 10.580 20.178 20.606 2.127 | 3/3 | 3/3 |
| old time-based replay, 250 | 247.9 | - | - | 0.000 | 31.955 | 12.700 9.960 0.249 16.765 12.769 17.741 | 3/3 | 3/3 |

The script ends in a corner between walls, which pulls every path to the same end point: for the old replay look at the
path and the checkpoints, not at the end pose. Between two usercmds the picture keeps moving: at 250 fps 3898 of 3898
walking frames had a new position, at 826 fps 12785 of 12803. That 342 frames had nothing to send at 30 fps is
right: their usercmds had already run right before a server frame (1017 of the 1945 did).

The same mode also records a run on the mounted machine gun where Peter used it (`gun60`, 7 s at 60 fps, 436
usercmds), because the server's own frames move the player there:

| replay of `gun60` | avg fps | usercmds | in another server frame | end pose | whole path, at most | presses |
|---|---|---|---|---|---|---|
| `com_maxfps 30` | 30.3 | 436 / 436 | 0 | 0.000 | 0.000 | 1/1 |
| `com_maxfps 125` (four loops) | 124.6 | 436 / 436 | 0 | 0.000 | 0.000 | 1/1 |
| `com_maxfps 250` | 246.6 | 436 / 436 | 0 | 0.000 | 0.000 | 1/1 |
| `com_maxfps 0` | 836.7 | 436 / 436 | 0 | 0.000 | 0.000 | 1/1 |
| not held to the server frames (`COD2O_BENCH_REPLAY_FREE_FRAMES=1`), 125, four loops | 124.2 | 436 / 436 | 436 | 0.000 | 11.757 in each loop | 1/1 |

`-Mode replayfile` with Peter's `peter1.rec` (version 2, recorded at 60 fps with vsync, 85.7 s):

| replay of `peter1` | avg fps | usercmds | end pose (server origin) | from the recorded end | presses | shots |
|---|---|---|---|---|---|---|
| `com_maxfps 60` | 62.4 | 5142 / 5142 | 52.548 1409.891 -7.493 | 2.084 | 23/23 | 10/10 |
| `com_maxfps 125` | 124.4 | 5142 / 5142 | 52.548 1409.891 -7.493 | 2.084 | 23/23 | 10/10 |
| `com_maxfps 0` | 757.3 | 5142 / 5142 | 52.548 1409.891 -7.493 | 2.084 | 23/23 | 10/10 |
| `com_maxfps 30` | 30.2 | 5142 / 5142 | 52.548 1409.891 -7.493 | 2.084 | 23/23 | 10/10 |
| `com_maxfps 250` | 244.6 | 5142 / 5142 | 52.548 1409.891 -7.493 | 2.084 | 23/23 | 10/10 |
| `com_maxfps 125` again | 124.4 | 5142 / 5142 | 52.548 1409.891 -7.493 | 2.084 | 23/23 | 10/10 |
| old time-based replay, 60 | 62.0 | - | 2387.570 825.840 58.003 | 2409.408 | 23/23 | 9/10 |
| old time-based replay, 125 | 124.4 | - | 1551.477 878.997 5.361 | 1591.906 | 23/23 | 10/10 |

Command-exact: end poses 0.000 and all 17 checkpoints 0.000 units apart between the six runs. The old replay: end poses
839, checkpoints up to 1028 units apart, and another result in every test run (an earlier one the same day ended 42.6 and
42.4 units from the recorded end). The distance to the recorded end (2.084) cannot be guaranteed: the file does not hold
where the recording started.

`-Mode bench`: the scripted 41 s run recorded at 60 fps (`rec1.rec`, 2561 usercmds), replayed at `com_maxfps 0` (689 fps) and
125: 2561 of 2561 usercmds, path and end pose 0.000 units, 4/4 presses, 2/2 shots.

Not verified: a Mac/Wine run of this version, a version 4 recording of a real player (the tests record console-command
movement and simulated view changes; the only real player's recording is `peter1`, version 2), a live refusal on someone else's server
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
