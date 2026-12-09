# Tunnel Colour

A drawing-tablet piece on the two tunnel walks. The pen moves time in the videos, colour comes back with calm attention, and the sound is the walks' own recordings. This branch has v10 in this folder: v9 (louder, and fast movement doesn't take you fast through the tunnels) plus noise and blur when you rush. If that's too much, the `tunnel-v9` branch is the same without them. Main has v7. Earlier versions are in `versions/`, and `VERSIONS.md` says what each one changed.

## Run it

You need MayaFlux (the nightly from 7 Dec 2026 or later) and a drawing tablet with pressure and tilt.

```sh
cd tunnel_colour
cmake --preset release
cmake --build build
./build/TunnelColour
```

Dialogs ask for the two walks: pick `../assets/video/tunnel trip 2.1.mp4`, then `tunnel trip 2.2.mp4` (or set `TUNNEL_WALK_A` and `TUNNEL_WALK_B` to them). A window asks which tablet to use.

- O shows or hides the overlay.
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

## What to tell us

- Does rushing sound discordant enough, or too much? Does the blur help or get in the way?
- Does the sound still jump anywhere, or click?
- Does the picture keep up? With `TUNNEL_DEBUG=1`, "Frame lag detected ... Measured FPS" lines mean it doesn't.
