# Tunnel Colour: versions

Each version is a standalone copy under `versions/` that builds and runs on its own:

```sh
cd versions/<version>
cmake --preset release && cmake --build build
./build/TunnelColourV<n>
```

Set `TUNNEL_WALK_A` and `TUNNEL_WALK_B` to the two videos to skip the file dialogs. `TUNNEL_DEBUG=1` prints calm, attention and agitation every 2 seconds.

The main folder is always the latest version. For a new trial, copy the main folder to `versions/` under the next number and add an entry here.

Lineage: copied on 25 Nov 2026 from `../tunnel_chimera` (Tunnel Chimera with pen time, sound, the pen overlay and recording), which itself grew from `../tunnel_chimera/attempts/01-pen-time`.

## v1-colour (25 Nov 2026)

The video starts grey, and colour comes back with attention.
- Attention builds with calm: slow, steady, light movement, or resting with the pen in range. Rushing drains it: speed past a slow pace, jerky movement, quick tilting, heavy pressure, scribbling, flicks and taps.
- Calm is judged from smoothed signals, because tilt comes in steps and raw jerk is mostly sensor noise.
- A 16×9 attention map remembers where attention rested.
- All colour decisions are made per pixel in the fragment shader:
  - midtones and edges first;
  - the colour already in the footage (the pixel's own, then its neighbours') brought out;
  - an amber/teal light-to-dark palette that grows with attention;
  - injected ink, laid down where the pen rests, from a palette walked slowly as calm time adds up.
- The pen marker is neutral white.
- The barrel buttons are mapped: button 1 cycles the four shader modes, button 2 swaps the two walks.

## v2-minimal (25 Nov 2026)

Same as v1, with the barrel buttons unmapped and their dots removed from the pen marker.
- **Why:** a visible control invites people to work out its rule instead of exploring with their own movement. That matters most for users with attention difficulties, who are who "tuning attention" is for.
- The picture stays in time-brush mode, with the walks as they start.
- If modes or the second walk come back, they should emerge from the user's tendencies (for example a lean held steadily, or long slow strokes) and develop gradually, not switch on a click.

## v3-subtle (25 Nov 2026)

Same as v2, with control reworked so small, deliberate movements can do as much as large ones, without erratic jumps.
- **Speed against the pen's own noise.** Speed is measured as how many times it is above the position channel's noise floor, on a logarithmic curve. A movement just above the noise already moves time, doubling a movement only adds a step, and big movements saturate.
- **Steady against erratic.** The channel's acceleration, compared with the current speed, says how much the movement is changing. Smooth movement keeps its full effect; twitchy movement is damped, so a frantic hand gains nothing.
- **Tilt and pressure as changes from how they are held.** A baseline follows the held lean and pressure over about 5 s (4 s for pressure). The deviation from it goes through a steep, saturating curve, so a few degrees or a slight change of pressure do most of the work. Holding still lets the baseline catch up.
  - Tilt drives the tilted layers' speed, the tilted voices and the smear and slit direction.
  - Pressure depth is the square root of pressure plus this change, so light touches already reach back in time.
- **Motion amount (how fast pen time runs)** comes from these: compressed steady speed, tilt and pressure changes, and a smaller push per grid crossing, capped at 3× instead of 4×.

## v4-retrace (26 Nov 2026)

Same as v3, and the pen can take time backwards by going back over its own path. There's still no button.
- **Retracing.** The pen's path in range, hovering or touching, is remembered.
  - Moving back along the newest end of the path, within about 3% of the screen height, runs time backwards.
  - Moving onto new ground runs it forwards.
  - A wobble or a corner keeps the current direction, and a change of direction eases through a stop instead of jumping.
- **Only what was seen.** Going back replays the frames already recorded in each walk's 6-second ring, so it reaches back about 4.4 s; the deeper layers need the rest of the ring. Going forwards again replays that stretch before the video moves on.
  - The distance back is measured in the video's own time, so picture and sound stay together even where fast pen time skipped frames.
- **Sound.** The walk sounds play backwards while retracing, at the picture's pace, and go quiet at the furthest point back.
- **Same friction.** Going back runs on the same motion value as going forwards, so erratic movement is damped the same way.
- **Overlay:**
  - The motion bar is measured from the middle: up is forwards, down is retracing.
  - A new blue bar on the right shows how far back you are.
  - The dot on the pen ring turns backwards while retracing.
- **IMU listener,** added after v3:
  - `mayaflux.json` enables only the UDP backend.
  - The program reads the OSC from `tools/witmotion_bridge` on its own UDP endpoint (port 8000), not through MayaFlux's OSC input; see `knowledge/mayaflux/INPUT-NETWORK-STUDY.md`.
  - `TUNNEL_DEBUG` prints the angles, and also the direction, how far back you are and the path length. The IMU drives nothing yet.

## v5-tendencies (26 Nov 2026)

Same as v4, with what the barrel buttons did in v1 brought back as tendencies, and the motion readings recalibrated.

In v1, button 1 cycled four picture modes and button 2 swapped the two walks. From v2 to v4 the picture stayed in time-brush mode. Now each of the other modes builds up while its movement keeps happening and fades over about 10 s after it stops. Nothing switches on a single movement, and several modes can blend at once.
- **Tilt smear:** playing with the lean, away from how the pen is held. The picture streaks along the lean.
- **Slit:** long, straight strokes. A line through the pen, at the lean's angle, splits walk A from walk B, with ripples.
- **Mosaic:** roaming over many of the 4×3 lattice cells. The picture breaks into cells of different times.
- **Time brush:** what's left while none of these holds.
- **Spiral:** circling steadily in one direction. Wiggles and back-and-forth cancel out. It's the kaleidoscope folded around the pen, which used to follow instant curvature. Now it builds over a couple of seconds of circling, gains segments as it grows, turns the way the pen circles, and bends its arms into a spiral.
- **The other walk:** a lean held calmly to one side slowly brings walk B forward in picture and sound; the other side takes it back.

The overlay has a fourth group of bars for these: smear, slit, mosaic, spiral, other walk. `TUNNEL_DEBUG` prints them, with the turn rate, straightness, roaming, curvature, hover and pen rotation.

Recalibration (v3 and v4 read slow movement as almost nothing):
- **Noise floor:** the position channel's floor is the spread of its last few samples, so while the pen moves it mostly measures the movement itself. Speed is now compared with the speed the pen reads while nearly still, learned as it goes. The same applies to tilt.
- **Erratic movement:** measured as how much the velocity wobbles around its recent mean. Circling and smooth strokes stay steady; frantic shaking reads as erratic.
- **Turn rate, curvature and straightness:** taken from the smoothed heading, not the acceleration, which is too noisy at the tablet's rate.
- **Retracing:** uses the corrected floor, so it holds its direction better.

## v6-hum (4 Dec 2026), in progress in the main folder

Not yet copied to `versions/`. The tunnels' own hum is measured, and tape heads that sound in tune with each other become a second way of settling, beside calm movement.
- **Measuring the hum.** At startup each walk's sound is mixed to one channel and resampled to 16 kHz on a worker thread. The SwiftF0 pitch network then measures it on the frame clock, one 8 s chunk at a time without waiting. Its weights are in `data/tensors/swiftf0/`, fetched with `Weave manage . --fetch-assets`. The result is a pitch and a sureness every 16 ms of each walk; frames quieter than about -35 dBFS count as unsure.
- **What each head hears.** Every audible head reads the measured pitch at its own position in its walk (TapSet `position`, new in the 4 Dec nightly) and hears it at its own speed.
- **In tune.** Pairs of heads close to a unison, octave, fifth or fourth (within about 15 cents), weighed by their levels and sureness, build "in tune" over about a second, and it fades over three. Walk A's forward and backward heads always run at the same speed, so that pair is left out. A slight held lean can put the tilt head a fourth, fifth or octave above the main one.
- **Habituation.** The pitch class heard in tune grows familiar over about 25 s and then counts for a quarter as much. It recovers over about a minute and a half.
- **Effects.** Being in tune builds attention, lays ink and attention-map deposits where the pen is, and pulls the ink's hue toward the colour of the pitch class heard. Heads in tune come forward by up to 30% in level. The sound is still only the recordings.
- **Debug.** `TUNNEL_DEBUG` adds a hum line: the measuring progress, the recorded and heard pitch, in tune, effective, familiar, and the per-head lift.

Still to do:
- Measuring takes about 1.5 s of GPU time per 8 s chunk, so about 70 s for walk A and 95 s for walk B. Cache each walk's measurement on disk so it runs only once.
- Check the measured hum on both walks: how much is pitched, and at what pitches.
- Optional listening panel in a second window: the hum of each walk as device plots that can be zoomed and panned, with the heads' positions, and in tune over time.
- Then the player's voice through the mic (Earshot), with headphones.

## v6-latentft (4 Dec 2026)

Same as v5, with a LatentFT layer as the main sound. LatentFT (Wang & Huang, ICLR 2026) splits how fast a recording changes into 8 bands, from slower than a bar to attacks, and regenerates whatever is left out. 44 renders of 30 s, all from one seed so they line up, come from `../latentft/render_pen_grid.py` (original tunnel audio at 2:45, Infinite Corridor walkthrough at 1:00) and play together, looping.
- **Pressure** keeps more of the timescales: hovering leaves only the slowest band, a firm press keeps all eight. It builds over about a second and settles back over about five once released.
- **A lean held to one side** takes the kept timescales from the tunnel, the other side from the corridor; upright splits them. It follows over about three seconds.
- The four renders nearest that point sound, crossfaded at equal power. The walk tape heads stay, at 0.3 of their level, so the picture keeps its own sound.
- The grid is found above the source folder, or set `TUNNEL_LATENTFT` to `latentft/renders/grid`. `TUNNEL_DEBUG` prints the bands kept and the tunnel share.

## v7-latentft-eq (4 Dec 2026)

Same as v6, with Ash's LatentFT Timescale EQ analyses in place of the tunnel and corridor grid: the Infinite Corridor Walkthrough (20 s from 1:50) and the Relaxing Walking Tour (30 s from 0:28), 27 renders each from the mono model, seed 0 (`../latentft/ash/`, from the game repo's `assets/LatentFT`). Each render keeps a set of the 8 bands: all of them, the slowest 1 to 7, the fastest 1 to 7, each one alone, each one left out.
- **Pressure** keeps more of the bands, from one to all eight, following in about 0.3 s and settling back in about 0.7 s (v6 took 1 s and 5 s, which felt laggy).
- **A lean to one side**, followed in about 1 s, takes them from the slow end of the axis (the bars and phrases), the other side from the fast end (the attacks). With one band kept, the lean sweeps that band across the axis, so each timescale can be heard alone.
- **The other walk** (v5's tendency) moves between the two recordings with the picture: walk A with the Walkthrough, walk B with the tour.
- At start MayaFlux's file reader logs "Current position size 2 doesn't match available channel count 1" once per mono FLAC (108 lines): it expects two channels, finds one and resets. Harmless.
- Set `TUNNEL_LATENTFT_A` and `TUNNEL_LATENTFT_B` to other EQ folders to swap them.

In the game repo (`tuning-attention-game/tunnel_colour`), v6 and v7 find the walks in `assets/video` and the LatentFT renders in `assets/LatentFT` without any variables; the grid v6 plays is there as `tunnel_corridor_grid`, in FLAC.

## Back to v5 (7 Dec 2026)

The main folder went back to v5-tendencies, and v8 builds on it. LatentFT can't run live, and the pre-rendered layer added little that the pen could feel while it cost frames and memory (about 27 fps and 4.5 GB on the new laptop). v6 and v7 stay in `versions/`.

## v8-louder (8 Dec 2026)

Same as v5, made audible for the final demo. The class said the sound was too quiet even at full volume, and pressure barely showed.
- **Why it was quiet.** The walks were recorded at about -35 LUFS, 20 dB below normal listening level. The main taps play them at 0.5 and 0.3, and MayaFlux averages each speaker channel over its sources, which halved both walks again. The old mix came out near -44 LUFS.
- **Levelled at load.** Each walk's sound goes through a level follower (up in about 20 ms, down over about a second, at most 24 dB of gain) and a soft clip, so both come out near -17 LUFS. Doors and steps no longer clip.
- **Summed, not averaged.** The two speaker channels sum the walks at their own levels. MayaFlux's output soft limit still holds the peaks.
- **Volume.** Every tap is scaled by 1.5. Set `TUNNEL_VOLUME` to change it for the room. In free time the piece now plays at -17.4 LUFS, peaks -3.1 dBFS (measured).
- **Pressure as felt.** The picture and the backwards voice take the square root of pressure, so a light touch already widens the brush, deepens the time near the pen and brings in walk A played backwards. Calm still reads the pressure itself.
- The sound is still the tape heads: slow pen movement plays it slower and lower, and the tunnels' hum (most of their energy is below 150 Hz) then drops under what laptop speakers can play. A speaker with some bass helps.

## v9-slower (8 Dec 2026)

Same as v8, and moving fast no longer moves you fast through the tunnels. The piece is about tuning attention, not travel.
- **No faster than walked.** Pen time eases toward the walk's own pace (the tanh of motion) instead of reaching 3×. Small, steady movement keeps about the pace it had.
- **Rushing holds it back.** The agitation that rushing builds (speed past a slow pace, jerks, quick tilts, heavy pressure, scribbling, flicks, taps; up in about a second, fading over three) slows pen time to a fifth. Picture and sound slow together, the sound quietens as it slows, and the colour drains as before. Moving on needs a settled hand.
- The walks also last longer: walk A's 4:40 can't run out in a couple of minutes of fast drawing.

## v10-rush (8 Dec 2026)

Same as v9, and rushing now turns into noise and blur instead of only slowing down. If it's too much, v9 is the fallback.
- **Rush voices.** Five more taps of the two walks at fixed speeds that clash with the walk and with each other: walk A at 1.06, -0.94 and 1.41, walk B at 1.89 and 0.84, on the left, the right or both. Each comes in up to 0.3 × volume as agitation goes from 0.15 to 0.85, and fades as agitation falls, over about 3 s once the hand settles. Rushing also slows and quietens the walk itself, so fast movement sounds discordant and calm brings the walk back.
- **Rush blur.** Over the same range of agitation the picture smears outward from the pen: nine samples of the current frames along the line from the pen, mixed in up to 75%.
- **Smoother sound.** Voice speeds and levels glide toward the pen's pace over 0.2 s. Before, they were set straight from each frame's pace, which spikes with tilt changes and cell crossings, so the sound jumped.
- Not yet tried with the tablet.

## v11-habits (9 Dec 2026)

Same as v10, and the piece now notices habits and wears them out, as Awareness Through Movement asks you to notice yours.
- **Habits.** Four kinds of pen state are remembered: where on the tablet (8 × 5 cells), which way the pen moves or whether it rests (8 headings and still), how hard it presses (hover and 5 steps), and how it leans (5 × 5). Whatever you keep doing grows familiar over about a minute, up to 0.8, and is forgotten over about four. novelty is 1 minus how familiar the present state is, smoothed over 1.5 s.
- **What a worn habit does.** Calm in it builds attention and lays ink at 0.3 of the rate, the looks build to 0.4, and the walk voices play at 0.45 (about 7 dB down). Something new answers fully again. Rushing is not softened.
- **Carried over.** The memory lasts for as long as the program runs, so the next player finds the last one's habits already worn.
- **Meters hidden.** They only show with `TUNNEL_DEBUG=1`, which also prints novelty and familiarity. O still shows or hides the pen marker.
- Not yet tried with the tablet.
