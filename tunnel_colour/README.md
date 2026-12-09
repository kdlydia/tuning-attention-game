# Tunnel Colour

A drawing-tablet piece on the two tunnel walks. The pen moves time in the videos, colour comes back with calm attention, and the sound is the walks' own recordings. This branch has v9 in this folder: v5 (from before LatentFT) with the sound made loud enough to hear, and fast movement no longer taking you fast through the tunnels. Main has v7. Earlier versions are in `versions/`, and `VERSIONS.md` says what each one changed.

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

- The walks were recorded very quietly. They're now brought up to a normal level when they load, so you should hear them clearly, even on laptop speakers.
- Pressing harder brings in walk A played backwards, and a light touch already counts.
- Time never runs faster than the walk was walked. Rushing slows it down, and the sound fades with it. Slow, steady movement keeps going.

## What to tell us

- Is the sound loud enough now, and clean, with no clicks, crackle or dropouts?
- Does rushing feel held back? Does slow, steady movement still feel like it moves?
- Does the picture keep up? With `TUNNEL_DEBUG=1`, "Frame lag detected ... Measured FPS" lines mean it doesn't.
