# Presenting the GLOSA interview (Thu 17 Dec)

15 minutes in total: **7.5 min presentation and live demo**, then 7.5 min questions.
The 7.5 includes the demo, and the demo is what runs over, so keep to this plan.

## Before the interview

1. Plug both boards into the laptop that runs the demo.
2. Start everything with one command, from this folder:
   - Windows: `present.bat COM5 COM4` (junction port first, then car port)
   - Mac: `./present.sh /dev/cu.<junction> /dev/cu.<car>`

   This starts the dashboard on the real boards **with MQTT**, records the run to
   `demo-live.jsonl` (a backup you can replay), and opens the slides.
   To rehearse with no boards: `present.bat demo`.
3. **Start the boards at least 5 minutes early.** The car needs a few full light
   cycles to learn the junction. If it has already learned it, "the car predicts
   green" is instant in the demo instead of something we wait for.
4. Press **F** for fullscreen. Check the live slide shows the dashboard.

## The running order (about 6:30–7:30)

| # | Slide | Time | What to do |
|---|---|---|---|
| 1 | Video | 0:00–0:30 | No greeting. Play it. When the title appears, ask "You're stopped at a light. How long until it goes green?", let them guess, then "You can't tell. This car can." |
| 2 | GLOSA today | 0:30–1:00 | It exists and works, but only where the city connected its lights. |
| 3 | Ours | 1:00–1:40 | Three cards, then junction memory as the next step. |
| 4 | What's on the desk | 1:40–2:20 | Violet board runs the junction, orange board is the car. |
| 5 | **Live demo** | 2:20–6:50 | See below. |
| 6 | Close | 6:50–7:10 | "You had to guess. Our car learns it, and next time it already knows." |

Everything after the close (A0–A7) is for questions only. Don't present it.

## The demo, in this order

1. **Press the crossing button first** (the interrupt). Nothing happens until the
   current phase ends, so don't wait in silence:
2. **While it waits, talk through the car's countdown**: it learned the cycle from
   two light sensors and is advising a speed to arrive on green.
3. **Broadcast off**: the blue link fades, the card says "Learned by the car", and
   the countdown keeps going.
4. **Engineering tab, Load on**: misses stay at 0. Say the core line here: "Real-time
   work runs on one core, everything with a radio on the other, so a hog on the
   lights' core still can't make it late."

Say which requirement each moment shows (interrupt, prediction, communication,
real-time priorities).

## Keys

| Key | Does |
|---|---|
| ← → or Space | Previous / next slide |
| F | Fullscreen |
| N | Speaker notes (the script and timing for each slide) |
| M | Hide the demo moments list on the live slide |
| L | Reload the live dashboard |
| B | Hide the "Spec / Ours" labels in the corners |

## If something goes wrong

- **Live slide shows "start the dashboard"**: the dashboard isn't running. Rerun the
  launcher, or press L once it's up.
- **A board dies**: replay a recorded run instead:
  `python host\server.py --replay demo-live.jsonl`
- **Running long**: skip moment 3 (broadcast off) and say it in one sentence.

Do one timed run-through with the real boards before the interview, reading the
notes (N) out loud.
