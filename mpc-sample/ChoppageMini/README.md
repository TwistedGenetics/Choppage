# Choppage Mini for the Akai MPC Sample

Eight breaks on pads 1-8 that stay in time with each other. They all share one running position, and the pad picks the one you hear: switch on the snare and the other break carries on from its snare, without starting again. For MPC SXL.

## Pages

| Page | K1 | K2 | K3 |
|---|---|---|---|
| 1 PLAY | Switch: IN TIME, SAME SPOT, RESTART | Pads: LATCH, HOLD, ONE SHOT | Volume |
| 2 PADS | Pad: HIT (the one hit last), 1-8 | Bars: AUTO, 1, 2, 4, 8 | Fill: FILL 8 |
| 3 LOAD | Place | Folder | Break |
| 4 CHANCE | Chance | Hits: ALL, KICKS, SNARES, K + S, HATS | Swap: SAME HIT, SAME SPOT |
| 5 SOUND | Sampler: CLEAN, S950, SP-1200, MPC60, S1000, LO-FI | Filter: LOW, OFF, HIGH | Fit: REPITCH, KEEP |
| 6 FX | Stutter | Roll | Akaize |
| 7 PING-PONG | Every: OFF, 1/8, 1/4, 1/2, 1 BAR, 2 BARS | With: LAST, ALL, RANDOM, PAD 1-8 | Odds |
| 8 KITS | Slot 1-32 | Action: LOAD, -, SAVE | Name |
| 9 MOVES | Moves: OFF, LISTEN, LOCK | Length: 1, 2, 4, 8 BARS | Clear: LAST, -, ALL |

- **Switch**: IN TIME keeps every break running silently on the song's bar, also through gaps. SAME SPOT waits where the last break stopped. RESTART starts from the top. With the song stopped, a pad after two bars of silence starts from the top.
- **Pads**: LATCH plays until the same pad again or another. HOLD plays while held; let go with another still held and it goes back to that one. ONE SHOT plays to the break's end.
- **Pads 9-16**, while held: STUTTER, ROLL, REVERSE, TAPE STOP, HALF TIME, AKAIZE, FILTER DIVE, S950 DROP. They are Choppage's.
- **LOAD** shows and changes the pad chosen on page 2: the one you hit last, or a fixed one. Turning Place or Folder only looks; turning Break loads.
- Stretch Sampler's recordings are in the RESAMPLES place, a few seconds after they are saved.
- **Fill**: turn to FILL 8 and leave it there for a moment. Eight breaks in a row from the folder go on the pads, starting with the chosen one.
- **Bars**: AUTO works it out from the length, and a tempo in the file's name helps. If a break runs at double or half speed, set it by hand.
- **Chance**: how often a hit comes from one of the other breaks. SAME HIT swaps a kick for a kick and a snare for a snare. SAME SPOT takes whatever the other break has there.
- **PING-PONG** swaps breaks by itself, on the beat: the pad you hit has the first turn, then the other. With LAST that is the pad you played before it, ALL goes round every loaded pad, RANDOM picks any. Odds: how often the swap happens.
- **MOVES** records the pads, breaks and effects both. LISTEN: hit a pad and it records for Length, then loops what you did; hit another and it records a new take over it. LOCK: the take plays on and your pads are only played over it. OFF: nothing is recorded or played back. Clear LAST goes back to the take before (and again, forward); ALL forgets both. Takes follow the song's bars, and projects and kits keep them. With the song stopped, LOCK starts when you hit a pad.
- **KITS** keep all eight breaks (where they are on the card), the MOVES take and every setting, in 32 slots in the plugin's `data` folder. Pick a Slot, turn Action to LOAD or SAVE and leave it there until it says LOADED or SAVED; go back to "-" before the next one. A break that has gone says MISSING, the rest still load. Keep `data` when you update.
- **Fit**: REPITCH speeds the whole break to the song, pitch and all. KEEP plays each hit at its own pitch, on time.
- A project remembers the WAVs by where they are on the card. Breaks are levelled to the same peak.

## Test checklist

Save your project first.

- [ ] It loads, and pads 1-4 play the demo breaks. Are pads 1-8 the bottom two rows?
- [ ] **Switch on a snare**: the other break carries on from its snare, in time, no click.
- [ ] **LATCH, HOLD, ONE SHOT** each do what they say.
- [ ] **LOAD**: hit a pad, turn Break: that pad changes.
- [ ] Your own breaks run at the right speed (if not: Bars).
- [ ] **CHANCE** at 30 %: now and then a hit from another break, in time.
- [ ] Pads 9-16, and letting go comes back in time.
- [ ] **PING-PONG**: play pad 2, then pad 1, Every 1/2: they take turns in time.
- [ ] **MOVES**: LISTEN, 2 BARS, play some switches: they loop in time. Hit a pad: a new take. Clear LAST: the old one is back.
- [ ] **KITS**: save one, change some breaks, load it back. Is it still there after restarting SXL?
- [ ] Save the project, restart SXL, open it: the same breaks on the same pads.

## CPU

About 1 % of real time on the 64-bit ARM build machine. The MPC Sample itself is not measured.
