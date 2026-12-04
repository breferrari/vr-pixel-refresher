# vr-pixel-refresher

A pixel refresher and retention test for VR headsets.

It fills both eyes, edge to edge, with slowly changing full-field colour, pixel noise and drifting bars.
A flat video or a virtual cinema screen can't do that inside a headset: they only cover part of the panel.

**Status: early.** Built and started on a Steam Frame (SteamOS, ARM64). Not yet tried on other headsets.

## What it can and can't do

- **LCD image retention** (a faint ghost of a static image, for example after a menu sat on screen for days) is
  normally temporary. Time with the panel off is the main cure. Exercising the pixels with changing content is the
  usual way to help it along. There is no guarantee, and the evidence is anecdotal.
- **OLED burn-in** is permanent wear. This tool does not undo it.
- The **test mode** shows plain grey and colour fields, so you can see whether you have retention, watch it fade
  over days, and photograph it for a support ticket.

## Why these patterns

What display makers and the research say about LCD image persistence:

- The ghost comes from ions that drift and get trapped at the alignment layer while a static image is shown. They leave
  a small residual voltage behind. It fades as the trapped charge dissipates, which is why it is reversible.
- Apple's (archived) guidance: show an all-white field over the whole screen for about as long as the static image
  was shown. LG's manuals: a white image for several hours or days. MicroTouch: alternate full white and full black.
- Powering the display off for hours also lets it relax.
- Random noise comes from stuck-pixel tools such as JScreenFix. No manufacturer recommends it for persistence.

So the default `wash` cycle (6 minutes) is three quarters plain white, with black, the primaries, a little noise and
drifting bars mixed in, and a grey field at the end of each cycle for checking progress. Expect hours, not minutes.

Sources: [Wikipedia: Image persistence](https://en.wikipedia.org/wiki/Image_persistence),
[Apple: avoiding image persistence](https://support.apple.com/en-us/HT201786),
[LG manual: image persistence](https://www.manualslib.com/manual/93261/Lg-23lx2r.html?page=32),
[MicroTouch: LCD image retention](https://help.microtouch.com/lcd-image-retention-/-burn-in),
[JScreenFix](https://jscreenfix.com/).

## Safety

- The default `wash` mode only fades slowly between colours. `noise` flickers at pixel level, and `bars` moves
  slowly. **Do not look at the noise pattern if you are sensitive to flicker.**
- You don't have to wear the headset while it runs, as long as its displays stay on when it is off your head.
- It always stops by itself (30 minutes by default, 24 hours at most), so it can't become a static image itself.

## Use

```
vr-pixel-refresher                       # wash: colour fades, noise, bars, repeating, for 30 minutes
vr-pixel-refresher --mode test           # uniform fields; trigger steps to the next one
vr-pixel-refresher --mode noise --minutes 10
vr-pixel-refresher --brightness 0.5
vr-pixel-refresher --probe               # print what the OpenXR runtime reports, show nothing
```

Controls: trigger or A = next pattern, menu or B = quit. Ctrl+C in the terminal also quits.

## Build

Needs a C++17 compiler, CMake 3.20+, Ninja, the Vulkan headers and loader, `glslc`, and an OpenXR runtime
(SteamVR, Monado, ...). The OpenXR SDK is downloaded by CMake.

```
cmake -S . -B build -G Ninja
cmake --build build
./build/bin/vr-pixel-refresher --probe
```

The binary and `libopenxr_loader.so.1` end up in `build/bin/` and must stay together.

## How it works

OpenXR with Vulkan (`XR_KHR_vulkan_enable2`), no window. Each eye gets one full-screen triangle; a small fragment
shader draws the pattern. The layer is submitted in head-locked (`VIEW`) space, so the compositor has nothing to
reproject and the field stays glued to the display.

The runtime still applies its lens distortion, so panel pixels outside the visible lens area are not reached.

## License

MIT
