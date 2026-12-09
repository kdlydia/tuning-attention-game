# Tunnel Colour

A drawing-tablet piece on the two tunnel walks. The pen moves time in the videos, colour comes back with calm attention, and the sound is the walks' own recordings. This branch has v11 in this folder. The piece notices your habits: whatever you keep doing answers less and less, and something new answers fully again. It also has everything from v9 and v10: louder sound, fast movement doesn't take you fast through the tunnels, and rushing brings noise and blur. The fallbacks are `tunnel-v10` (no habits) and `tunnel-v9` (no noise and blur). Main has v7. Earlier versions are in `versions/`, and `VERSIONS.md` says what each one changed.

## Run it

You need MayaFlux (the nightly from 7 Dec 2026 or later) and a drawing tablet with pressure and tilt.

```sh
cd tunnel_colour
cmake --preset release
cmake --build build
./build/TunnelColour
```

Dialogs ask for the two walks: pick `../assets/video/tunnel trip 2.1.mp4`, then `tunnel trip 2.2.mp4` (or set `TUNNEL_WALK_A` and `TUNNEL_WALK_B` to them). A window asks which tablet to use.

- O shows or hides the pen marker. The meters only show with `TUNNEL_DEBUG=1`.
- Space switches between pen time and free time.
- S records 60 s into `media/`.
- `TUNNEL_VOLUME=2 ./build/TunnelColour` plays louder (the default is 1.5).
- `TUNNEL_DEBUG=1 ./build/TunnelColour` prints what the pen is doing every 2 s.

## What changed

- The walks are brought up to a normal level when they load, so you hear them even on laptop speakers.
- Pressing harder brings in walk A played backwards, and a light touch already counts.
- Time never runs faster than the walk was walked. Rushing slows it down and the walk's sound fades with it.
- New in v10: rushing also brings in clashing copies of the walks and blurs the picture outward from the pen. Both clear over a few seconds once you calm down.
- New in v10: the sound glides with the pen instead of jumping.
- New in v11: where you draw, which way you move, how hard you press and how you lean each grow familiar over about a minute. A worn habit gets quieter, less colourful and calmer to look at, until you do something new. Habits are forgotten over about four minutes, and they carry over to the next player.

## What to tell us

- Does rushing sound discordant enough, or too much? Does the blur help or get in the way?
- Do you notice your habits wearing out? Is a minute too fast or too slow?
- Does the sound still jump anywhere, or click?
- Does the picture keep up? With `TUNNEL_DEBUG=1`, "Frame lag detected ... Measured FPS" lines mean it doesn't.
