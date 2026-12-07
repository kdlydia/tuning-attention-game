# Tunnel Colour

A drawing-tablet piece on the two tunnel walks. The pen moves time in the videos, colour comes back with calm attention, and the sound is the walks' own recordings. This branch has v5 in this folder, from before LatentFT; main has v7. Earlier versions are in `versions/`, and `VERSIONS.md` says what each one changed.

## Run it

You need MayaFlux (the nightly from 4 Dec 2026 or later) and a drawing tablet with pressure and tilt.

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
- `TUNNEL_DEBUG=1 ./build/TunnelColour` prints what the pen is doing every 2 s.

## The sound

The walks' own recordings, following the pen's time, and played backwards when the pen goes back over its path. Holding a lean calmly to one side for a while brings in the other walk. `VERSIONS.md` (v1 to v5) says what each movement does.

## What to tell us

- Does the picture keep up? With `TUNNEL_DEBUG=1`, "Frame lag detected ... Measured FPS" lines mean it doesn't.
- Is the sound clean, with no clicks or dropouts?
- How do pressure and lean feel: too slow, too quick, or right?
