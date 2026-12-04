#!/usr/bin/env python3
"""Render the Steam library artwork into art/ (run after changing the design; the PNGs are committed).

  scripts/make-art.py

Needs rsvg-convert. Writes cover.png (600x900), wide.png (920x430), hero.png (1920x620), logo.png (900x200)
and icon.png (256x256).
"""
import os, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = "font-family='Noto Sans, DejaVu Sans, sans-serif'"
RGB = ("#ff5a5f", "#3ddc84", "#4d8dff")


def background(w, h):
    return f"""<defs><linearGradient id='g' x1='0' y1='0' x2='1' y2='1'>
<stop offset='0' stop-color='#17414b'/><stop offset='0.5' stop-color='#0c1c26'/><stop offset='1' stop-color='#05070c'/>
</linearGradient></defs><rect width='{w}' height='{h}' fill='url(#g)'/>"""


def pixels(cx, cy, size, n=4):
    """A patch of LCD pixels (red, green and blue stripes), brightest along one diagonal: a refresh passing over."""
    cell = size / n
    gap = cell * 0.14
    stripe = (cell - gap) / 3
    out = []
    for row in range(n):
        for col in range(n):
            distance = abs((row + col) - (n - 1))
            opacity = max(0.22, 1.0 - 0.3 * distance)
            x0 = cx - size / 2 + col * cell + gap / 2
            y0 = cy - size / 2 + row * cell + gap / 2
            for k, color in enumerate(RGB):
                out.append(f"<rect x='{x0 + k * stripe:.1f}' y='{y0:.1f}' width='{stripe * 0.82:.1f}' "
                           f"height='{cell - gap:.1f}' rx='{stripe * 0.2:.1f}' fill='{color}' fill-opacity='{opacity:.2f}'/>")
    return "".join(out)


def text(x, y, size, s, anchor="start", weight=700, opacity=1.0):
    return (f"<text x='{x}' y='{y}' text-anchor='{anchor}' {FONT} font-weight='{weight}' font-size='{size}' "
            f"fill='#ffffff' fill-opacity='{opacity}'>{s}</text>")


ARTS = {
    "cover.png": (600, 900, lambda w, h: background(w, h) + pixels(w / 2, h * 0.36, w * 0.56)
                  + text(w / 2, h * 0.70, 62, "VR Pixel", "middle") + text(w / 2, h * 0.78, 62, "Refresher", "middle")
                  + text(w / 2, h * 0.85, 26, "Retention test and refresh", "middle", 400, 0.8)),
    "wide.png": (920, 430, lambda w, h: background(w, h) + pixels(w * 0.21, h / 2, h * 0.62)
                 + text(w * 0.42, h * 0.46, 66, "VR Pixel") + text(w * 0.42, h * 0.64, 66, "Refresher")
                 + text(w * 0.42, h * 0.77, 25, "Retention test and refresh", weight=400, opacity=0.8)),
    "hero.png": (1920, 620, lambda w, h: background(w, h) + f"<g opacity='0.35'>{pixels(w * 0.78, h / 2, h * 0.8, 5)}</g>"),
    "logo.png": (900, 200, lambda w, h: pixels(h / 2, h / 2, h * 0.86) + text(h * 1.12, h * 0.66, 76, "VR Pixel Refresher")),
    "icon.png": (256, 256, lambda w, h: background(w, h) + pixels(w / 2, h / 2, w * 0.76)),
}

os.makedirs(os.path.join(ROOT, "art"), exist_ok=True)
for name, (w, h, body) in ARTS.items():
    svg = f"<svg xmlns='http://www.w3.org/2000/svg' width='{w}' height='{h}'>{body(w, h)}</svg>"
    with tempfile.NamedTemporaryFile("w", suffix=".svg", delete=False) as f:
        f.write(svg)
    try:
        subprocess.run(["rsvg-convert", "-w", str(w), "-h", str(h), "-o", os.path.join(ROOT, "art", name), f.name], check=True)
    finally:
        os.unlink(f.name)
    print("art/" + name)
