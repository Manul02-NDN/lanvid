#!/usr/bin/env python3
"""
LanVid desktop / companion app icon family generator.

Same visual language as the LanVid Camera icon (scripts/generate_mobile_icons.py,
mobile/ios_camera/scripts/make_icon.py): Dark Studio Glass tile (#12101B -> #211A36)
with a soft lavender (#8B5CF6) glow, pastel lavender (#DDD6FE) line art and a ruby
(#EF4444) Tally dot where it means "live".

Glyphs:
  monitor   - studio display with a 2x2 multiview grid + Tally dot      (LanVid Monitor)
  sender    - camera body radiating LAN broadcast arcs                   (LanVid Sender)
  intercom  - broadcast headset with boom mic                            (LanVid Intercom)
  control   - three mixer faders with one live (red) fader cap           (LanVid OBS Control Center)
  doctor    - shield with a heartbeat trace                              (LanVid Doctor)

Outputs per glyph into --out:
  <name>.ico            Windows multi-size icon (16, 20, 24, 32, 40, 48, 64, 128, 256)
  <name>_1024.png       1024x1024 RGBA tile (rounded square, transparent corners)
  <name>_1024_full.png  1024x1024 RGB full-bleed (iOS AppIcon: no alpha, iOS masks corners)

Mobile exports (optional):
  --ios-appiconset DIR   writes AppIcon-1024.png + Contents.json (single-size iOS 16+ asset)
  --android-res DIR      writes mipmap-*/ic_launcher(_round).png, adaptive-icon XML and
                         drawable-nodpi foreground/background layers (66% safe zone)

Usage:
  python3 scripts/generate_app_icons.py --out build/icons [monitor sender ...]
  python3 scripts/generate_app_icons.py --out /tmp/ic --ios-appiconset <set> --android-res <res> intercom
"""
from __future__ import annotations

import argparse
import math
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

S = 1024          # master size
SS = 4            # supersampling factor
C = S * SS        # canvas

BG0 = (0x12, 0x10, 0x1B)
BG1 = (0x21, 0x1A, 0x36)
GLOW = (0x8B, 0x5C, 0xF6)
LAV = (0xDD, 0xD6, 0xFE, 255)
LAV_MID = (0xA7, 0x8B, 0xFA, 255)
LAV_DIM = (0x8B, 0x5C, 0xF6, 255)
RUBY = (0xEF, 0x44, 0x44, 255)
INK = (0x16, 0x12, 0x24, 255)


def _u(v: float) -> int:
    """Master-space (0..1024) -> canvas pixels."""
    return int(round(v * SS))


def backdrop(full_bleed: bool) -> Image.Image:
    g = 256
    base = Image.new("RGB", (g, g))
    px = base.load()
    for y in range(g):
        for x in range(g):
            t = min(1.0, max(0.0, (x * 0.35 + y * 0.65) / g))
            px[x, y] = tuple(int(BG0[i] + (BG1[i] - BG0[i]) * t) for i in range(3))
    img = base.resize((C, C), Image.Resampling.BICUBIC)
    glow = Image.new("RGB", (C, C), (0, 0, 0))
    ImageDraw.Draw(glow).ellipse((C * 0.16, C * 0.14, C * 0.84, C * 0.82), fill=GLOW)
    glow = glow.filter(ImageFilter.GaussianBlur(C * 0.13))
    img = ImageChops.screen(img, ImageChops.multiply(glow, Image.new("RGB", (C, C), (105, 105, 105))))
    img = img.convert("RGBA")
    if not full_bleed:
        m = _u(40)
        r = _u(220)
        mask = Image.new("L", (C, C), 0)
        ImageDraw.Draw(mask).rounded_rectangle((m, m, C - m, C - m), radius=r, fill=255)
        img.putalpha(mask)
        # subtle glass rim
        rim = Image.new("RGBA", (C, C), (0, 0, 0, 0))
        ImageDraw.Draw(rim).rounded_rectangle((m, m, C - m, C - m), radius=r,
                                              outline=(0xC4, 0xB5, 0xFD, 70), width=_u(6))
        img = Image.alpha_composite(img, rim)
    return img


def tally(d: ImageDraw.ImageDraw, layer: Image.Image, cx: float, cy: float, r: float) -> Image.Image:
    halo = Image.new("RGBA", layer.size, (0, 0, 0, 0))
    ImageDraw.Draw(halo).ellipse((_u(cx - r * 1.9), _u(cy - r * 1.9), _u(cx + r * 1.9), _u(cy + r * 1.9)),
                                 fill=(0xEF, 0x44, 0x44, 120))
    halo = halo.filter(ImageFilter.GaussianBlur(_u(r * 0.7)))
    layer = Image.alpha_composite(layer, halo)
    d = ImageDraw.Draw(layer)
    d.ellipse((_u(cx - r), _u(cy - r), _u(cx + r), _u(cy + r)), fill=RUBY)
    d.ellipse((_u(cx - r * 0.45), _u(cy - r * 0.62), _u(cx - r * 0.02), _u(cy - r * 0.2)),
              fill=(255, 255, 255, 150))
    return layer


def glyph_monitor(layer: Image.Image) -> Image.Image:
    d = ImageDraw.Draw(layer)
    x0, y0, x1, y1 = 196, 250, 828, 664
    d.rounded_rectangle((_u(x0), _u(y0), _u(x1), _u(y1)), radius=_u(48), outline=LAV, width=_u(34))
    gap = 18
    ix0, iy0, ix1, iy1 = x0 + 52, y0 + 52, x1 - 52, y1 - 52
    mx, my = (ix0 + ix1) / 2, (iy0 + iy1) / 2
    tiles = [(ix0, iy0, mx - gap / 2, my - gap / 2), (mx + gap / 2, iy0, ix1, my - gap / 2),
             (ix0, my + gap / 2, mx - gap / 2, iy1), (mx + gap / 2, my + gap / 2, ix1, iy1)]
    fills = [LAV_DIM, LAV_MID, LAV_MID, LAV_DIM]
    for (a, b, c, e), f in zip(tiles, fills):
        d.rounded_rectangle((_u(a), _u(b), _u(c), _u(e)), radius=_u(16), fill=f)
    # stand
    d.rounded_rectangle((_u(470), _u(664), _u(554), _u(744)), radius=_u(8), fill=LAV)
    d.rounded_rectangle((_u(360), _u(736), _u(664), _u(782)), radius=_u(23), fill=LAV)
    return tally(d, layer, 790, 262, 62)


def glyph_sender(layer: Image.Image) -> Image.Image:
    d = ImageDraw.Draw(layer)
    # camera body
    d.rounded_rectangle((_u(170), _u(400), _u(600), _u(720)), radius=_u(56), outline=LAV, width=_u(34))
    d.rounded_rectangle((_u(250), _u(352), _u(400), _u(420)), radius=_u(18), fill=LAV)
    cx, cy, r = 385, 560, 104
    d.ellipse((_u(cx - r), _u(cy - r), _u(cx + r), _u(cy + r)), outline=LAV_MID, width=_u(30))
    d.ellipse((_u(cx - 44), _u(cy - 44), _u(cx + 44), _u(cy + 44)), fill=LAV_DIM)
    d.ellipse((_u(cx - 30), _u(cy - 34), _u(cx - 6), _u(cy - 10)), fill=(255, 255, 255, 170))
    # broadcast arcs
    ox, oy = 640, 560
    for i, rr in enumerate((95, 175, 255)):
        col = LAV if i < 2 else LAV_MID
        d.arc((_u(ox - rr), _u(oy - rr), _u(ox + rr), _u(oy + rr)), start=-48, end=48,
              fill=col, width=_u(34))
    return tally(d, layer, 566, 352, 52)


def glyph_intercom(layer: Image.Image) -> Image.Image:
    d = ImageDraw.Draw(layer)
    cx = 512
    # headband
    d.arc((_u(cx - 300), _u(196), _u(cx + 300), _u(796)), start=180, end=360, fill=LAV, width=_u(40))
    # ear cups
    for sx in (-1, 1):
        x = cx + sx * 300
        d.rounded_rectangle((_u(x - 82), _u(450), _u(x + 82), _u(700)), radius=_u(60), fill=LAV)
        d.rounded_rectangle((_u(x - 46), _u(492), _u(x + 46), _u(658)), radius=_u(36), fill=LAV_DIM)
    # boom mic from left cup
    pts = []
    for k in range(0, 41):
        t = k / 40
        a = math.radians(75 * t)
        pts.append((cx - 300 + 255 * (1 - math.cos(a)), 640 + 180 * math.sin(a)))
    d.line([(_u(x), _u(y)) for x, y in pts], fill=LAV_MID, width=_u(28), joint="curve")
    ex, ey = pts[-1]
    d.rounded_rectangle((_u(ex - 10), _u(ey - 40), _u(ex + 96), _u(ey + 40)), radius=_u(40), fill=LAV)
    return layer


def glyph_control(layer: Image.Image) -> Image.Image:
    d = ImageDraw.Draw(layer)
    xs = (322, 512, 702)
    caps = (560, 400, 620)
    for i, (x, cy) in enumerate(zip(xs, caps)):
        d.rounded_rectangle((_u(x - 17), _u(220), _u(x + 17), _u(804)), radius=_u(17), fill=LAV_DIM)
        for t in range(6):
            ty = 250 + t * 106
            d.line((_u(x - 58), _u(ty), _u(x - 36), _u(ty)), fill=LAV_MID, width=_u(8))
        col = RUBY if i == 1 else LAV
        if i == 1:
            halo = Image.new("RGBA", layer.size, (0, 0, 0, 0))
            ImageDraw.Draw(halo).rounded_rectangle((_u(x - 110), _u(cy - 70), _u(x + 110), _u(cy + 70)),
                                                   radius=_u(50), fill=(0xEF, 0x44, 0x44, 110))
            layer = Image.alpha_composite(layer, halo.filter(ImageFilter.GaussianBlur(_u(30))))
            d = ImageDraw.Draw(layer)
        d.rounded_rectangle((_u(x - 78), _u(cy - 44), _u(x + 78), _u(cy + 44)), radius=_u(22), fill=col)
        d.line((_u(x - 50), _u(cy), _u(x + 50), _u(cy)), fill=INK, width=_u(10))
    return layer


def glyph_doctor(layer: Image.Image) -> Image.Image:
    d = ImageDraw.Draw(layer)
    cx = 512
    top, bot = 206, 830
    shield = [(cx, top), (cx + 280, top + 80), (cx + 262, 520), (cx + 150, 720), (cx, bot),
              (cx - 150, 720), (cx - 262, 520), (cx - 280, top + 80)]
    d.polygon([(_u(x), _u(y)) for x, y in shield], fill=(0x8B, 0x5C, 0xF6, 70))
    d.line([(_u(x), _u(y)) for x, y in shield + [shield[0]]], fill=LAV, width=_u(34), joint="curve")
    trace = [(300, 520), (410, 520), (458, 420), (520, 640), (572, 470), (604, 520), (724, 520)]
    d.line([(_u(x), _u(y)) for x, y in trace], fill=LAV, width=_u(36), joint="curve")
    for x, y in (trace[0], trace[-1]):
        d.ellipse((_u(x - 18), _u(y - 18), _u(x + 18), _u(y + 18)), fill=LAV)
    return layer


GLYPHS = {
    "monitor": glyph_monitor,
    "sender": glyph_sender,
    "intercom": glyph_intercom,
    "control": glyph_control,
    "doctor": glyph_doctor,
}
ICO_SIZES = [(16, 16), (20, 20), (24, 24), (32, 32), (40, 40), (48, 48), (64, 64), (128, 128), (256, 256)]


def render(name: str, full_bleed: bool) -> Image.Image:
    bg = backdrop(full_bleed)
    art = GLYPHS[name](Image.new("RGBA", (C, C), (0, 0, 0, 0)))
    # soft drop shadow under the line art for depth on the glass
    sh = Image.new("RGBA", (C, C), (0, 0, 0, 0))
    sh.putalpha(art.getchannel("A").point(lambda a: a * 0.55))
    sh = ImageChops.offset(sh, 0, _u(10)).filter(ImageFilter.GaussianBlur(_u(12)))
    out = Image.alpha_composite(Image.alpha_composite(bg, sh), art)
    return out.resize((S, S), Image.Resampling.LANCZOS)


def render_glyph_only(name: str) -> Image.Image:
    art = GLYPHS[name](Image.new("RGBA", (C, C), (0, 0, 0, 0)))
    return art.resize((S, S), Image.Resampling.LANCZOS)


def export_ios(name: str, appiconset: Path) -> None:
    import json
    appiconset.mkdir(parents=True, exist_ok=True)
    render(name, full_bleed=True).convert("RGB").save(appiconset / "AppIcon-1024.png")
    (appiconset / "Contents.json").write_text(json.dumps({
        "images": [{"filename": "AppIcon-1024.png", "idiom": "universal", "platform": "ios", "size": "1024x1024"}],
        "info": {"author": "xcode", "version": 1}}, indent=2) + "\n")
    catalog = appiconset.parent / "Contents.json"
    if not catalog.exists():
        catalog.write_text(json.dumps({"info": {"author": "xcode", "version": 1}}, indent=2) + "\n")


def export_android(name: str, res: Path) -> None:
    dens = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
    tile = render(name, full_bleed=False)
    for d, px in dens.items():
        out = res / f"mipmap-{d}"
        out.mkdir(parents=True, exist_ok=True)
        small = tile.resize((px, px), Image.Resampling.LANCZOS)
        small.save(out / "ic_launcher.png")
        circle = Image.new("L", (px * 4, px * 4), 0)
        ImageDraw.Draw(circle).ellipse((px * 0.16, px * 0.16, px * 3.84, px * 3.84), fill=255)
        rnd = render(name, full_bleed=True).resize((px, px), Image.Resampling.LANCZOS)
        rnd.putalpha(circle.resize((px, px), Image.Resampling.LANCZOS))
        rnd.save(out / "ic_launcher_round.png")
    nodpi = res / "drawable-nodpi"
    nodpi.mkdir(parents=True, exist_ok=True)
    backdrop(full_bleed=True).resize((432, 432), Image.Resampling.LANCZOS).save(nodpi / "ic_launcher_background.png")
    fg = Image.new("RGBA", (432, 432), (0, 0, 0, 0))
    g = render_glyph_only(name).resize((288, 288), Image.Resampling.LANCZOS)   # 66% safe zone
    fg.alpha_composite(g, (72, 72))
    fg.save(nodpi / "ic_launcher_foreground.png")
    anydpi = res / "mipmap-anydpi-v26"
    anydpi.mkdir(parents=True, exist_ok=True)
    xml = ('<?xml version="1.0" encoding="utf-8"?>\n'
           '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
           '    <background android:drawable="@drawable/ic_launcher_background" />\n'
           '    <foreground android:drawable="@drawable/ic_launcher_foreground" />\n'
           '    <monochrome android:drawable="@drawable/ic_launcher_foreground" />\n'
           '</adaptive-icon>\n')
    for n in ("ic_launcher.xml", "ic_launcher_round.xml"):
        (anydpi / n).write_text(xml)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--ios-appiconset")
    ap.add_argument("--android-res")
    ap.add_argument("names", nargs="*", default=list(GLYPHS))
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    for n in a.names:
        tile = render(n, full_bleed=False)
        tile.save(out / f"{n}_1024.png")
        tile.save(out / f"{n}.ico", sizes=ICO_SIZES)
        render(n, full_bleed=True).convert("RGB").save(out / f"{n}_1024_full.png")
        if a.ios_appiconset:
            export_ios(n, Path(a.ios_appiconset))
        if a.android_res:
            export_android(n, Path(a.android_res))
        print(f"{n}: ok")


if __name__ == "__main__":
    main()
