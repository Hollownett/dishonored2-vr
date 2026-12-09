# Overnight plan: Virtual Desktop-quality variable spacewarp on SteamVR (2026-12-09)

Status: DRAFT for the user to approve. Nothing in it has been built. Tree is at v1697 (d5f1c86).

## Goal

The mod's variable spacewarp as it runs on Virtual Desktop (VDXR): the game at its own rate, generated frames in the
slots it misses, every frame shown when and where it belongs. The same result on SteamVR and other runtimes. The
design may differ; the result may not.

## What tonight's research found

1. **The two-thread Virtual Desktop layout cannot be copied to SteamVR as it is.** It was run on 2026-11-21 (v1453-v1455,
   STEAMVR-SAFE-SUBMIT.md section 15): SteamVR logged "submitted two left scene textures for a single frame", refused
   5,186 views and never recovered. SteamVR needs every frame call from one thread, in order.
2. **SteamVR keeps its own record of every frame, and I had not been reading it.** `Steam\logs\vrlink_pa_*.json` (per
   session) and `vrlink_aftm_*.csv` (per frame). Copies of tonight's files: `artifacts/claude/steamvr-logs-2026-12-09/`.
3. **SteamVR's record shows the fault.** In the v1697 session's last 35 s of play, 19 % of SteamVR's frames were skipped
   (flag 0x10040): the mod's submit arrived about 10 ms after SteamVR opened the frame, and SteamVR moved on. Good
   frames submit 1.5 ms after the frame opens. The mod's own counter reported 71 skips for the whole session.
4. **Per session, "app too slow" frames per 1000** (SteamVR's own classification, menus included):

   | Session end | Build | AppSlow | Mispredicted | NotReceived |
   |---|---|---|---|---|
   | 17:42 | v1688 | 117 | 13.0 | 25.7 |
   | 19:17 | v1689 | 48 | 6.4 | 9.4 |
   | 20:42 | v1691 | 21 | 4.1 | 10.0 |
   | 21:12 | v1692 | 36 | 4.2 | 5.6 |
   | 21:43 | v1693 | 45 | 5.2 | 7.8 |
   | 22:11 | v1694 | 59 | 7.2 | 22.8 |
   | 23:03 | v1695 | 60 | 10.3 | 13.8 |
   | 23:25 | v1696 | 85 | 10.3 | 18.2 |
   | 00:03 | v1697 | 83 | 10.0 | 20.3 |

   Build per session is matched by time, not verified. The trend since v1691 is worse, not better: my fixes added work
   in front of the submit (the per-frame redraw, the store copy, the fresh repeat).
5. **Why the submit is late (from the code, not yet measured per stage on the headset).** The send thread calls
   xrWaitFrame, and only after it returns decides what to show: it waits up to half a refresh for a frame that is not
   finished, then sleeps for spacing, then calls xrEndFrame, which itself costs 2.4-3.5 ms on SteamVR. Together that
   passes one refresh (8.3 ms at 120 Hz).
6. **Not explained yet:** whether these skipped frames are the "old frame / different camera angle" flashes. They are the
   largest measured fault and they exist only in the SteamVR path, so they come first. Steam Link also reports frames
   "NotReceived" and "NotDisplayed" (1-2 %), which could look like an old frame; phase 1 separates the two.
7. **Ruled out tonight:** repeated frames (v1696 halved them, no change), the repeat-while-held image theory (v1697, no
   change), the per-frame redraw (same with it off in the lab).

## Design direction

Virtual Desktop's runtime forgives a late submit; SteamVR does not. So the SteamVR send thread must behave the way the
Virtual Desktop result looks: **everything for a slot is finished before the slot opens, and the submit follows
xrWaitFrame at once.**

- The send thread never waits inside a slot. What is finished when xrWaitFrame returns is shown; a frame that is not
  finished goes to the next slot.
- Real frames are scheduled to finish before their slot opens (today: by the middle of it).
- No GPU work in front of the submit: the store copy and the redraw copy move to the slot before.
- The spacing sleep goes; SteamVR's own xrWaitFrame paces the thread.
- Target, measured by SteamVR's own log: submit within 3 ms of the frame opening for 99.5 % of frames; AppSlow under
  5 per 1000 in play.

## General for every runtime, not tuned to SteamVR

- No SteamVR constants in the code: the refresh period, the submit cost, the prediction lead and the safe submit window are
  learned from the runtime while playing. The 3 ms and 54 ms figures in this plan are tonight's measurements, used to
  check the result.
- The mod logs its own submit delay and detects skipped refreshes from the display times the runtime hands back; that
  works on any runtime. Steam Link's logs only cross-check it.
- Paths are chosen by behaviour, not by runtime name. The one name check left (the own GPU device on SteamVR only)
  becomes a capability check with today's fallback.
- Lab cases for a strict runtime (a late submit slips a refresh) and a lenient one, at 72, 90 and 120 Hz.
- Verified only on SteamVR and in the simulator. Other runtimes are untested and the report will say so.
- The Virtual Desktop path is not touched tonight.

## Who does what (to save tokens)

Opus 5.5 is the main session: it orchestrates, decides at every gate, reviews every diff before it is built, and writes
the report. Helpers get narrow, written briefs and never overlap on a file. At most five at once; one at a time may run
a timing lab; none may touch the live game (AGENTS.md).

| Work | Model | Why |
|---|---|---|
| Gate decisions, design of the send thread, review of each change, final report | Opus 5.5 (main) | Judgement; needs the whole picture |
| Phase 1: decode Problem Flags, per-session tables from the saved SteamVR logs | Haiku 5.5 | Mechanical parsing of CSV/JSON against a given spec |
| Phase 1: find and label a pinned-pacer baseline session in older logs | Haiku 5.5 | Search and tabulate |
| Phase 2: the lab's measured SteamVR rule and the skipped-frame metric | Sonnet 5.5 | Contained code change in one test file, with a clear pass condition |
| Phase 2b: the compositor frame-timing reader tool | Sonnet 5.5 | Small standalone program |
| Phase 3: each send-thread change, from a written spec | Sonnet 5.5 | Implementation in game_xr.hpp, one change per brief |
| Lab runs, collecting medians, building and packaging | Haiku 5.5 | Run a given command, return the numbers |
| The log-reading script for the morning test | Haiku 5.5 | Small script from a given format |

Rules for the split:
- Every helper result comes back as numbers or a diff; Opus checks it against the gate before the next step starts.
- A helper that finds something outside its brief reports it and stops; it does not widen the task.
- Launching the game, SteamVR, sims and anything in `%LOCALAPPDATA%\DishonoredVR\build` stays with the main session.
- If a Sonnet change fails its gate twice, Opus takes that piece itself.

## Phases (overnight, standalone)

Each phase has a gate. A failed gate stops that line and is written down; no stacking of unverified fixes.

**Phase 1. Measure before changing (about 1 h, read-only).**
- Decode the Problem Flags bits against the per-session JSON counts.
- From the saved CSVs: distribution of submit delay, what follows a skipped frame, how often "NotReceived / NotDisplayed"
  frames occur and whether they follow a skip.
- Find a pinned-pacer (option D) session in the older logs, as the no-flash baseline in the same metric.
- Gate: a written table "fault type -> rate -> cause". If skipped frames turn out not to be the main fault, stop and
  re-plan around what is.

**Phase 2. Make the lab tell the truth (about 2 h).**
- Replace the lab's SteamVR model with the measured rule: a submit later than X ms after the wait returns slips the
  frame one refresh, and it is shown a refresh late. X, the End cost and the 54 ms prediction lead come from the CSVs.
- Add the same metric SteamVR reports: submit delay per frame, skipped frames per 1000.
- Gate: the lab must reproduce v1697's rates (about 19 % skipped in play, pinned mode near its measured baseline)
  before any design change is judged with it. If it cannot, fall back to phase 2b.

**Phase 2b (needs your OK, see below). Real SteamVR without the headset.**
- SteamVR with its built-in null driver at 120 Hz, the game through the mod's existing simulated-input run, frame
  timing read from SteamVR's compositor (IVRCompositor::GetFrameTiming) by a small reader tool.
- SteamVR's settings file is backed up first and restored at the end; the OpenXR runtime is selected per process
  (XR_RUNTIME_JSON), so your Virtual Desktop setup is not touched.
- Time box 2 h. If it does not run cleanly, drop it and continue with the lab only.

**Phase 3. The redesign of the send thread (about 3-4 h).**
- Decide-before-open: the slot's frame is chosen from what is finished when the wait returns; no in-slot wait.
- Real-frame reservations target the slot's opening; the forecast margin is learned from the measured submit delay.
- Copies and redraws complete in the slot before; nothing but the submit runs between xrWaitFrame and xrEndFrame.
- Per-stage timers in the status (wait return -> begin -> end call -> end done), so the next headset session proves
  or disproves it without guessing.
- One change at a time, each checked in the lab (and on real SteamVR if 2b works) against the phase 2 baseline.
- Gate: skipped frames under 5 per 1000 and submit delay p99.5 under 3 ms in the lab, marker-lab placement no worse
  than v1697, real frame rate within 3 % of v1697.

**Phase 4. Package and report (about 30 min).**
- One launcher, new behaviour as Frame delivery A, v1697 as B.
- A script that reads SteamVR's logs after your session and prints the same table, so the morning test gives numbers.
- A short report: what was measured, what changed, what the gates showed, what is still unproven.

## What I need from you before you sleep

1. **OK to run the game overnight with the simulated runtime** (the existing sim recipe: saves backed up, game lock
   taken, only if Steam's active user is yours and nothing else is running on the desktop).
2. **OK for phase 2b:** start SteamVR with the null driver (no headset), with `steamvr.vrsettings` backed up and
   restored. If you would rather I never touch SteamVR's settings, say so and I stay with the lab.
3. **Leave the PC on, Steam running, no game open.** The headset can be off.

## What I will not do

- No two-thread frame calls on SteamVR (ran on 2026-11-21, broke SteamVR's frame bookkeeping).
- No rate lock: the game keeps its own rate.
- No change to the Virtual Desktop path.
- No change to locomotion, turning, saves or the game config.
- No release, no push. One test launcher in Downloads.

## The crash (separate, not part of this run)

`Dishonored2.exe+0xd1befd`, three physics threads at once, during an execution; the same site as v1685. v1697 writes
the small dump first so the next crash is readable. The open test is still: a few chokes/executions with an empty
`no-hand-body` file in `%LOCALAPPDATA%\DishonoredVR\build`.
