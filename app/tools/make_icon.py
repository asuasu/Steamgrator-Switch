"""Draws app/icon.jpg, the 256x256 icon the homebrew menu shows: a handheld with Steam's logo on the screen.
The logo is a trademark of Valve Corporation.

usage: py -3 app/tools/make_icon.py [output.jpg]   (needs Pillow)
"""
import pathlib
import re
import sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter

K = 4   # supersampling
N = 256 * K
OUT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[1] / "icon.jpg"
TOP, BOTTOM, DARK, WHITE = (250, 92, 70), (214, 34, 92), (28, 30, 40), (255, 255, 255)
LOGO = """M11.979 0C5.678 0 .511 4.86.022 11.037l6.432 2.658c.545-.371 1.203-.59 1.912-.59.063 0 .125.004.188.006l2.861-4.142V8.91
c0-2.495 2.028-4.524 4.524-4.524 2.494 0 4.524 2.031 4.524 4.527s-2.03 4.525-4.524 4.525h-.105l-4.076 2.911c0 .052.004.105.004.159
0 1.875-1.515 3.396-3.39 3.396-1.635 0-3.016-1.173-3.331-2.727L.436 15.27C1.862 20.307 6.486 24 11.979 24c6.627 0 11.999-5.373
11.999-12S18.605 0 11.979 0z M7.54 18.21l-1.473-.61c.262.543.714.999 1.314 1.25 1.297.539 2.793-.076 3.332-1.375.263-.63.264-1.319
.005-1.949s-.75-1.121-1.377-1.383c-.624-.26-1.29-.249-1.878-.03l1.523.63c.956.4 1.409 1.5 1.009 2.455-.397.957-1.497 1.41-2.454
1.012z M18.955 8.907c0-1.662-1.353-3.015-3.015-3.015-1.665 0-3.015 1.353-3.015 3.015 0 1.665 1.35 3.015 3.015 3.015 1.663 0
3.015-1.35 3.015-3.015z M13.682 8.902c0-1.252 1.013-2.266 2.265-2.266 1.249 0 2.266 1.014 2.266 2.266 0 1.251-1.017 2.265-2.266
2.265-1.253 0-2.265-1.014-2.265-2.265z"""
ARGS = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6, "S": 4, "Z": 0}


def outlines(path):
    """SVG path to polygons, only the commands LOGO uses."""
    tok = re.findall(r"[A-Za-z]|-?(?:\d+\.\d*|\.\d+|\d+)", path)
    out, x, y, i, cmd, ctrl = [], 0.0, 0.0, 0, "", None
    while i < len(tok):
        if tok[i].isalpha():
            cmd = tok[i]
            i += 1
        up, n = cmd.upper(), ARGS[cmd.upper()]
        a = [float(v) for v in tok[i:i + n]]
        i += n
        ox, oy = (x, y) if cmd.islower() else (0, 0)
        if up == "Z":
            x, y = out[-1][0]
        elif up == "H":
            x = ox + a[0]
        elif up == "V":
            y = oy + a[0]
        elif up in "ML":
            x, y = ox + a[0], oy + a[1]
        else:
            p = [(ox + a[j], oy + a[j + 1]) for j in range(0, n, 2)]
            if up == "S":
                p.insert(0, (2 * x - ctrl[0], 2 * y - ctrl[1]) if ctrl else (x, y))
            q = [(x, y)] + p
            for s in range(1, 33):
                t = s / 32
                w = ((1 - t) ** 3, 3 * t * (1 - t) ** 2, 3 * t * t * (1 - t), t ** 3)
                out[-1].append(tuple(sum(w[j] * q[j][c] for j in range(4)) for c in (0, 1)))
            x, y = q[3]
        ctrl = q[2] if up in "CS" else None
        if up == "M":
            out.append([(x, y)])
        elif up in "LHV":
            out[-1].append((x, y))
    return out


def box(*v):
    return [c * K for c in v]


img = Image.new("RGB", (64, 64))
for py in range(64):
    for px in range(64):
        t = (px * 0.37 + py * 0.63) / 63
        img.putpixel((px, py), tuple(round(a + (b - a) * t) for a, b in zip(TOP, BOTTOM)))
img = img.resize((N, N), Image.BICUBIC)

body = Image.new("L", (N, N), 0)
ImageDraw.Draw(body).rounded_rectangle(box(12, 64, 244, 192), 28 * K, fill=255)
shadow = Image.new("L", (N, N), 0)
shadow.paste(body, (0, 8 * K))
img.paste((0, 0, 0), (0, 0), shadow.filter(ImageFilter.GaussianBlur(9 * K)).point(lambda v: v * 120 // 255))
seam = img.copy()
img.paste(DARK, (0, 0), body)
for x in (54, 198):
    strip = box(x, 64, x + 4, 192)
    img.paste(seam.crop(strip), strip[:2])
d = ImageDraw.Draw(img)
d.rounded_rectangle(box(65, 75, 191, 181), 7 * K, fill=WHITE)
d.ellipse(box(21, 84, 45, 108), fill=WHITE)
d.ellipse(box(211, 148, 235, 172), fill=WHITE)
for cx, cy in ((33, 147), (223, 109)):
    for dx, dy in ((0, -11), (0, 11), (-11, 0), (11, 0)):
        d.ellipse(box(cx + dx - 4.8, cy + dy - 4.8, cx + dx + 4.8, cy + dy + 4.8), fill=WHITE)

logo, size = Image.new("L", (N, N), 0), 90
for poly in outlines(LOGO):   # holes: each outline flips what is under it
    m = Image.new("L", (N, N), 0)
    ImageDraw.Draw(m).polygon([((128 + (px / 24 - 0.5) * size) * K, (128 + (py / 24 - 0.5) * size) * K) for px, py in poly], fill=255)
    logo = ImageChops.difference(logo, m)
img.paste(DARK, (0, 0), logo)
img.resize((256, 256), Image.LANCZOS).save(OUT, quality=95, subsampling=0, optimize=True)
print(OUT, OUT.stat().st_size, "bytes")
