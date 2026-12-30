#!/usr/bin/env python3
"""Draws Sensus app icons (app_pane.png, icon.png, mini.png, tile.png)
with a dual-dial 12.3" DIM <-> IHU bidirectional telemetry link motif."""
import math
import os
from PIL import Image, ImageDraw

OUT = os.path.dirname(os.path.abspath(__file__))
BG = (10, 16, 24, 255)
CYAN = (52, 208, 235, 255)
GOLD = (245, 179, 36, 255)
ICE = (230, 240, 252, 255)


def draw_icon(n: int, tile: bool):
    k = 8 * n
    im = Image.new("RGBA", (k, k), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    if tile:
        d.rounded_rectangle([0, 0, k - 1, k - 1], k // 8, fill=BG)
    else:
        m0 = int(0.08 * k)
        d.ellipse([m0, m0, k - m0, k - m0], fill=(14, 22, 34, 238))

    w_arc = max(6, k // 22)
    # Left & right SPA DIM gauge rings
    r = k * 0.25
    cy = k * 0.50
    lx, rx = k * 0.31, k * 0.69
    d.arc([lx - r, cy - r, lx + r, cy + r], start=130, end=395, fill=ICE, width=w_arc)
    d.arc([rx - r, cy - r, rx + r, cy + r], start=145, end=410, fill=CYAN, width=w_arc)

    # Needles
    for cx, deg, col in ((lx, 305, GOLD), (rx, 330, GOLD)):
        ang = math.radians(deg)
        d.line(
            [cx, cy, cx + math.cos(ang) * r * 0.78, cy + math.sin(ang) * r * 0.78],
            fill=col,
            width=max(6, k // 24),
        )
        hc = r * 0.14
        d.ellipse([cx - hc, cy - hc, cx + hc, cy + hc], fill=col)

    # Bidirectional link bars in center
    y1, y2 = k * 0.42, k * 0.58
    x0, x1 = k * 0.41, k * 0.59
    bw = max(5, k // 28)
    d.line([x0, y1, x1, y1], fill=GOLD, width=bw)
    d.line([x0, y2, x1, y2], fill=CYAN, width=bw)
    return im.resize((n, n), Image.LANCZOS)


for name, sz, is_tile in (("app_pane", 84, False), ("icon", 84, False), ("mini", 80, False), ("tile", 176, True)):
    draw_icon(sz, is_tile).save(os.path.join(OUT, name + ".png"))
    print(f"icons/{name}.png ({sz}x{sz})")
