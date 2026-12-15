# Demo script: the 15-minute interview

Thursday 17 December, recorded on MS Teams. 15 minutes for slides, a live
demo, a code walkthrough and questions, and any of us can be asked about any
line. The plan below leaves a third of the time for questions.

Who says what is ours to agree; the split below is a suggestion. Whoever is
not talking drives the dashboard or holds the camera on the boards.

## Before the call (30 min ahead)

- [ ] Both boards flashed from `main`, powered, on the ports you expect
      (`[System.IO.Ports.SerialPort]::GetPortNames()`).
- [ ] Dashboard running and **recording** a backup:
      `python host\server.py --junction COM5 --car COM4 --record interview.jsonl`
- [ ] Junction **started** at least 3 cycles (2 minutes) before the call, so
      the car is already warm: `cycles` ≥ 3 and a countdown on the card.
- [ ] Broadcast **on**, load **off**, mode normal, 4 approaches.
- [ ] LDR tubes seated; room lights as they will be during the call.
- [ ] A phone or webcam pointed at the breadboards, so the examiners can see
      real lamps as well as the dashboard. Test it in Teams.
- [ ] Teams screen share set to the browser window, not the whole screen.
- [ ] Slides open in a second window.
- [ ] **Backup ready:** if hardware fails, stop the server and run
      `python host\server.py --replay interview.jsonl` (or a recording from
      the capture session). Say that it is a replay. `--demo` is the last
      resort.
- [ ] `docs/CODE_WALKTHROUGH.md` open in the editor, ready to jump to files.

## Running order

| Time | Who | What | Where |
|---|---|---|---|
| 0:00 | A | Who we are, the problem in one sentence: a driver can't see when a red will turn green, and the systems that tell them only work at junctions connected to the internet | Slides |
| 0:45 | A | The animation: what our car unit does for a driver | Slides |
| 1:30 | A | Real-world uses: where this matters (one slide) | Slides |
| 2:00 | B | Architecture: two boards, what runs where, the core split | Slides |
| 3:00 | B | **Live demo**, moments 1–4 below | Camera + dashboard |
| 8:00 | C | Tasks and priorities, ISR design, protocol | Slides, then code |
| 10:00 | C | Timing evidence and the resource summary | Slides |
| 11:00 | All | Questions | — |

## Demo moments

Each one is a requirement being met in front of them, so say which.

**1. The junction runs and the button works** (ISRs, real-time control).
Show the lamps cycling N → E → S → W on camera and on the Junction map.
Press the crossing button mid-green. "Crossing requested" appears; after the
current amber and all-red the walk light goes green for 6 s and the buzzer
beeps. Say: the ISR only sends a task notification; the 50 ms debounce
happens in a priority-8 task.

**2. The car predicts** (sensor interface, inter-task queues).
Point at the countdown card and the car's LEDs: green blinking faster as
South green approaches, beeps in the last 3 s, and the car on the map
arriving at the stop line just as it turns green. Say: the car learned this
by watching two LDRs; nothing told it the cycle.

**3. Broadcast off, the key moment** (innovation, connected mode).
Card says **Told by the junction**, a blue link runs to the car. Press
**Broadcast** (off). The link fades, the card flips to **Learned by the car**,
and the countdown barely moves. Say: the car kept learning the whole time it
was being told the answer, so the fallback is instant. Press **Broadcast** on
again.

**4. Load on** (timing evidence, priorities).
Switch to the **Engineering** tab. Point at the Timing card: missed deadlines
0, the period chart flat on 10 ms. Press **Load** (on). Press **Task stats**:
`load` now takes core 1's spare time. The period chart does not move and
misses stay at 0. Press **Load** off. Say: a lower-priority hog on the same
core cannot disturb the control loop, and the loop only uses a tiny fraction
of its 10 ms (quote `exec max` from the resource slide).

**If there is time, pick one:**

- **Host disconnect** (requirement 6). Stop the server (Ctrl+C). The lamps
  keep cycling on camera. Start it again; the badges go green within a
  second or two.
- **Never green.** Engineering → Approaches **2**. South drops out; within a
  cycle or two the car says it doesn't know rather than counting down to a
  green that is never coming. Set it back to **4**.
- **Reset car.** Press the car's button: confidence drops to 0 and it starts
  learning again. Only do this if there are 3 minutes left, because it takes
  2 cycles (80 s) to be useful again.

## If something goes wrong

| Problem | What to do |
|---|---|
| A board's badge goes red | Say so, keep going on the other board. Check the USB cable after the call, not during it |
| Card never says "Told by the junction" | Carry on: show the learned mode, which is the actual innovation, and explain the broadcast from the slide |
| Car has no countdown (cold model) | It needs 2 cycles. Do the load test first, then come back to it |
| Everything fails | `--replay` the recording, and say it is a recording of the same boards |
| A question you can't answer | Say which file the answer lives in and offer to look. Don't guess |
