# vr-pixel-refresher

![VR Pixel Refresher](docs/social.png)

A pixel refresher and retention test for VR headsets.

It fills both eyes, edge to edge, with slowly changing full-field colour, pixel noise and drifting bars.
A flat video or a virtual cinema screen can't do that inside a headset: they only cover part of the panel.

**Status: early.** Built for and tested on a Steam Frame (SteamOS, ARM64). Other OpenXR headsets should work when built
from source, but nobody has tried yet.

## Install on a Steam Frame

In Desktop Mode, open Konsole and run:

```
curl -fsSL https://raw.githubusercontent.com/breferrari/vr-pixel-refresher/main/install.sh | bash
```

No password, nothing system-wide, nothing restarts. It downloads the latest release into
`~/.local/share/vr-pixel-refresher` and adds **VR Pixel Refresher** to your Steam library. Open it there, in the headset.

Run the same line again to update. Uninstall: `bash ~/.local/share/vr-pixel-refresher/uninstall.sh`.

## The menu

```
REFRESH
  Pattern      Mixed (recommended)
  Duration     30 minutes
  Brightness   100%
  > Start

CHECK
  Test fields

  Quit
```

| Row | Choices |
|---|---|
| Pattern | **Mixed** (the cycle described below), **Mixed, no noise** (the same without the flickering step), **White only** (what display makers recommend), **Noise only** (random on/off subpixels, like an untuned TV; flickers strongly) |
| Duration | 30 minutes, 1, 2 or 4 hours |
| Brightness | 100, 75, 50 or 25 % |
| Start | Runs the chosen pattern, then comes back to the menu |
| Test fields | Plain grey, white, red, green, blue and black fields for spotting retention |

Controls: **stick or D-pad** moves up and down and changes a value sideways, **trigger or A** selects. While a pattern
runs, trigger or A skips to the next step and B goes back to the menu. A strip of text shows what is running for the
first few seconds. The menu closes the app by itself after three idle minutes.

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

So the refresh cycle (about 3 minutes, repeating) is two thirds plain white in 30-second stretches, with short black,
red, green, blue, noise and drifting-bar steps in between, and a grey field at the end of each cycle for checking
progress. Expect hours, not minutes.

![One refresh cycle: white, black, white, red, green, blue, white, noise, bars, white, grey](docs/cycle.png)

Sources: [Wikipedia: Image persistence](https://en.wikipedia.org/wiki/Image_persistence),
[Apple: avoiding image persistence](https://support.apple.com/en-us/HT201786),
[LG manual: image persistence](https://www.manualslib.com/manual/93261/Lg-23lx2r.html?page=32),
[MicroTouch: LCD image retention](https://help.microtouch.com/lcd-image-retention-/-burn-in),
[JScreenFix](https://jscreenfix.com/).

## Safety

- The default `wash` mode only fades slowly between colours. `noise` flickers at pixel level, and `bars` moves
  slowly. **Do not look at the noise pattern if you are sensitive to flicker.**
- You don't have to wear the headset while it runs, as long as its displays stay on when it is off your head.
- It always stops by itself (4 hours at most from the menu, 24 from the command line), and the menu closes when
  left alone, so the tool can't become a static image itself.

## Command line

The same program also runs from a terminal. With any of `--mode`, `--minutes`, `--brightness` or `--no-noise` it runs
one pattern without the menu (`wash` unless `--mode` says otherwise):

```
vr-pixel-refresher --mode wash --minutes 60    # the refresh cycle for an hour
vr-pixel-refresher --mode test                 # uniform fields; trigger steps to the next one
vr-pixel-refresher --mode noise --minutes 10
vr-pixel-refresher --mode wash --no-noise --brightness 0.5
vr-pixel-refresher --probe                     # print what the OpenXR runtime reports, show nothing
```

Without the menu, B quits. Ctrl+C in the terminal also quits.

## Build

Needs a C++17 compiler, CMake 3.20+, Ninja, the Vulkan headers and loader, `glslc`, and an OpenXR runtime
(SteamVR, Monado, ...). The OpenXR SDK is downloaded by CMake.

```
cmake -S . -B build -G Ninja
cmake --build build
./build/bin/vr-pixel-refresher --probe
./build/bin/vr-pixel-refresher           # opens the menu
```

The binary and `libopenxr_loader.so.1` end up in `build/bin/` and must stay together.

## How it works

OpenXR with Vulkan (`XR_KHR_vulkan_enable2`), no window. Each eye gets one full-screen triangle; a small fragment
shader draws the pattern. The Steam Frame controllers are used through their own OpenXR profile
(`XR_VALVE_frame_controller_interaction`) when the runtime offers it. The menu is a quad layer drawn with the same triangle and scissor rectangles, using a
public-domain 8x8 bitmap font (`third_party/font8x8_basic.h`). The layer is submitted in head-locked (`VIEW`) space, so the compositor has nothing to
reproject and the field stays glued to the display. It renders at whatever refresh rate the runtime gives it and
never changes that setting.

The runtime still applies its lens distortion, so panel pixels outside the visible lens area are not reached.

On the Steam Frame, the library entry starts `launch.sh`. SteamVR hides its dashboard by itself only for apps it
starts through its own launcher, so the script asks it to (`vrcmd --hidedashboard`) once the app's view is on screen.
Without that the app would come up behind the dashboard's "Resume Game" page.

## License

MIT
