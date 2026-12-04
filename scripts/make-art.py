#!/usr/bin/env python3
"""Render the Steam library artwork into art/ (run after changing the design; the PNGs are committed).

  scripts/make-art.py

Needs rsvg-convert. Writes the Steam library images to art/ (cover, wide, hero, logo, icon) and the pictures for the README and
GitHub to docs/ (social.png, cycle.png).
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



def cycle(w, h):
    """The refresh cycle as a strip: one block per step, as wide as the step is long."""
    import random
    steps = [("white", 30, "#f2f2f2"), ("black", 6, "#000000"), ("white", 30, "#f2f2f2"), ("red", 6, "#ff2a2a"),
             ("green", 6, "#1fd655"), ("blue", 6, "#2a55ff"), ("white", 30, "#f2f2f2"), ("noise", 12, None),
             ("bars", 12, None), ("white", 30, "#f2f2f2"), ("grey", 8, "#808080")]
    total = sum(sec for _, sec, _ in steps)
    pad, top, bar_h = 40, 96, 150
    scale = (w - 2 * pad) / total
    rng = random.Random(7)
    out = [f"<rect width='{w}' height='{h}' fill='#0c1c26'/>",
           text(pad, 58, 30, "One refresh cycle, about 3 minutes, repeating", weight=600)]
    x = pad
    for i, (name, sec, color) in enumerate(steps):
        bw = sec * scale
        out.append(f"<clipPath id='c{i}'><rect x='{x:.1f}' y='{top}' width='{bw - 3:.1f}' height='{bar_h}' rx='6'/></clipPath>")
        group = [f"<rect x='{x:.1f}' y='{top}' width='{bw:.1f}' height='{bar_h}' fill='{color or '#000000'}'/>"]
        if name == "noise":
            cell = 6
            for cy in range(top, top + bar_h, cell):
                for cx in range(int(x), int(x + bw), cell):
                    r, g, b = (rng.choice((0, 255)) for _ in range(3))
                    group.append(f"<rect x='{cx}' y='{cy}' width='{cell}' height='{cell}' fill='rgb({r},{g},{b})'/>")
        if name == "bars":
            for k in range(-8, 12):
                bx = x + k * 26
                group.append(f"<polygon points='{bx:.1f},{top} {bx + 13:.1f},{top} {bx + 13 - bar_h / 2:.1f},{top + bar_h} "
                             f"{bx - bar_h / 2:.1f},{top + bar_h}' fill='#f2f2f2'/>")
        out.append(f"<g clip-path='url(#c{i})'>{''.join(group)}</g>")
        narrow = bw < 60   # the short steps sit side by side, so their labels have to be small
        out.append(text(x + (bw - 3) / 2, top + bar_h + 34, 13 if narrow else 19, name, "middle", 400, 0.85))
        out.append(text(x + (bw - 3) / 2, top + bar_h + 58, 13 if narrow else 16, f"{sec} s", "middle", 400, 0.55))
        x += bw
    return "".join(out)


DOCS = {
    # GitHub's social preview size. Also the picture at the top of the README.
    "social.png": (1280, 640, lambda w, h: background(w, h) + pixels(w * 0.22, h / 2, h * 0.56)
                   + text(w * 0.44, h * 0.44, 92, "VR Pixel") + text(w * 0.44, h * 0.61, 92, "Refresher")
                   + text(w * 0.44, h * 0.73, 28, "Retention test and refresh for VR headsets", weight=400, opacity=0.8)),
    "cycle.png": (1280, 330, cycle),
}

for folder, arts in (("art", ARTS), ("docs", DOCS)):
    os.makedirs(os.path.join(ROOT, folder), exist_ok=True)
    for name, (w, h, body) in arts.items():
        svg = f"<svg xmlns='http://www.w3.org/2000/svg' width='{w}' height='{h}'>{body(w, h)}</svg>"
        with tempfile.NamedTemporaryFile("w", suffix=".svg", delete=False) as f:
            f.write(svg)
        try:
            subprocess.run(["rsvg-convert", "-w", str(w), "-h", str(h), "-o", os.path.join(ROOT, folder, name), f.name],
                           check=True)
        finally:
            os.unlink(f.name)
        print(folder + "/" + name)
