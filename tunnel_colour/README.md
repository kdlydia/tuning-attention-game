# Tunnel Colour

A drawing-tablet piece on the two tunnel walks. The pen moves time in the videos, colour comes back with calm attention, and the sound is LatentFT renders of the tunnel recording blended with the MIT Infinite Corridor. This branch has v6 in this folder; main has v7. Earlier versions are in `versions/`, and `VERSIONS.md` says what each one changed.

## Run it

You need MayaFlux (the nightly from 4 Dec 2026 or later) and a drawing tablet with pressure and tilt.

```sh
cd tunnel_colour
cmake --preset release
cmake --build build
./build/TunnelColour
```

It finds the walks in `../assets/video` and the LatentFT grid in `../assets/LatentFT/tunnel_corridor_grid` on its own. A window asks which tablet to use.

- O shows or hides the overlay.
- Space switches between pen time and free time.
- S records 60 s into `media/`.
- `TUNNEL_DEBUG=1 ./build/TunnelColour` prints what the pen is doing every 2 s.

## The sound

LatentFT splits how fast a recording changes into 8 bands, from slower than a bar to single attacks, and regenerates whatever is left out. Each render keeps some bands of the tunnel recording and some of the corridor.

- Pressure keeps more bands: hovering keeps only the slowest, a firm press all eight.
- Leaning to one side takes the kept bands from the tunnel, the other side from the corridor. Upright splits them.

For Ash's corridor EQ sets instead, use main (v7).

## What to tell us

- Does the picture keep up? With `TUNNEL_DEBUG=1`, "Frame lag detected ... Measured FPS" lines mean it doesn't.
- Is the sound clean, with no clicks or dropouts?
- How do pressure and lean feel: too slow, too quick, or right?
