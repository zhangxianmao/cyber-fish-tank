#!/usr/bin/env python3
"""Render a simple volumetric clownfish as two sets of U-turn sprite poses at 1× and 2×.

Run from any directory with Python 3, NumPy and Pillow.
The normal side sprite remains in aquarium.pak. These small RGB565/A8 poses
are compiled into the firmware instead of changing that file's asset format.
"""
from pathlib import Path
import argparse
import numpy as np
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "assets_realistic" / "turn"
HEADER = ROOT / "main" / "gfx" / "clownfish_turn_assets.h"
W, H, SS = 30, 18, 4
ANGLES = tuple(range(18, 91, 12))
FRONT = tuple("HeadOn" if a == 90 else f"Front{a:02}" for a in ANGLES)
REAR = tuple("TailOn" if a == 90 else f"Rear{a:02}" for a in ANGLES)
POSES = tuple(zip(FRONT, ANGLES)) + tuple(zip(REAR, (-a for a in ANGLES)))
PITCH = 0.073  # World units per output pixel, same for every pose.


def body(x, y, z):
    # Compressed oval body with a narrowing tail peduncle and a round snout.
    profile = np.array([
        [-.81, .00, .00, .00], [-.72, .13, .115, -.04],
        [-.53, .23, .195, -.025], [-.24, .40, .33, .01],
        [ .10, .405, .36, .01], [ .40, .325, .30, -.015],
        [ .65, .245, .245, -.035], [ .80, .12, .15, -.045],
        [ .89, .00, .00, -.045],
    ])
    ry = np.interp(x, profile[:, 0], profile[:, 1])
    rz = np.interp(x, profile[:, 0], profile[:, 2])
    cy = np.interp(x, profile[:, 0], profile[:, 3])
    return ((y - cy) / np.maximum(ry, .0001)) ** 2 + (z / np.maximum(rz, .0001)) ** 2 < 1


def ellipsoid(x, y, z, cx, cy, cz, ax, ay, az, slant=0, fold=0):
    xx = (x - cx)
    yy = (y - cy - xx * slant)
    zz = (z - cz - xx * fold)
    return (xx / ax)**2 + (yy / ay)**2 + (zz / az)**2


def render(angle, include_pectoral=True):
    t = np.deg2rad(angle)
    c = round(float(np.cos(t)), 10)
    s = round(float(np.sin(t)), 10)
    yy, uu = np.mgrid[:H * SS, :W * SS].astype(np.float32)
    u = (uu + .5 - W * SS * .5) * (PITCH / SS)
    y = -(yy + .5 - H * SS * .5) * (PITCH / SS)
    # Camera depth positive toward the observer.
    depth = np.linspace(1.32, -1.32, 150, dtype=np.float32)
    d = depth[:, None, None]
    x = u * c + d * s - .13
    z = -u * s + d * c
    shape = x.shape
    y = np.broadcast_to(y, shape)
    parts = np.zeros(shape, np.uint8)
    # Tail, dorsal, anal, two pelvic and two pectoral fins.
    fins = (
        (-.90, -.045, 0, .285, .265, .061, -.14, 0.0),
        (-.24, .348, 0, .39, .215, .026, .29, 0.0),  # thin dorsal blade
        (-.37, -.267, 0, .245, .165, .058, -.24, 0.0),
        (.21, -.248, -.15, .235, .165, .076, .56, -.10),
        (.21, -.248, .15, .235, .165, .076, .56, .10),
        (.20, -.035, -.307, .280, .133, .080, .26, .20),
        (.20, -.035, .307, .280, .133, .080, .26, -.20),
    )
    vals = []
    for i, fin in enumerate(fins, 1):
        q = ellipsoid(x, y, z, *fin)
        vals.append(q)
        if include_pectoral or i not in (6, 7):
            parts[q < 1.] = i
    parts[body(x, y, z)] = 8
    # Fins need to emerge from in front of the cheek rather than disappear in it.
    if include_pectoral:
        for i in (6, 7):
            parts[(vals[i-1] < 1.) & (np.abs(z) > .29)] = i
    parts[ellipsoid(x, y, z, .675, .090, -.214, .083, .080, .055) < 1] = 9
    parts[ellipsoid(x, y, z, .675, .090, .214, .083, .080, .055) < 1] = 9
    hits = parts != 0
    i = np.argmax(hits, axis=0)
    occupancy = np.any(hits, axis=0)
    iy, ix = np.indices(i.shape)
    pick = lambda a: a[i, iy, ix]
    xx, yv, zz = pick(x), pick(y), pick(z)
    source = pick(parts)
    rgb = np.zeros((*i.shape, 3), dtype=float)

    orange = np.array([238., 122., 24.])
    body_shade = np.clip(.95 + .37 * yv + .17 * np.maximum(yv, 0)
                         - .13 * np.abs(zz) + .06 * np.sin(29 * xx + 7 * yv), .68, 1.19)
    rgb[source == 8] = (orange * body_shade[...,None])[source == 8]
    band1 = np.abs(xx - (.49 - .20 * yv + .34*yv*yv)) / .117
    band2 = np.abs(xx - (-.05 + .30 * yv + .036*np.sin(7*yv))) / .125
    band3 = np.abs(xx - (-.688 + .09 * yv)) / .097
    band = np.minimum(np.minimum(band1, band2), band3)
    is_body = source == 8
    rgb[is_body & (band < 1.28)] = [33, 27, 29]
    white = np.array([244., 247., 250.]) * np.clip(.97 + .24 * yv - .10 * np.abs(zz), .80, 1.04)[..., None]
    rgb[is_body & (band < 1)] = white[is_body & (band < 1)]
    lip = (xx > .72) & (np.abs(yv + .074 - .12 * (xx-.80)) < .015)
    rgb[is_body & lip] *= .64

    for n, fin in enumerate(fins, 1):
        idx = source == n
        fx = (xx-fin[0])/fin[3]
        fy = (yv-fin[1]-(xx-fin[0])*fin[6])/fin[4]
        if n == 1:
            edge = np.hypot(fx * .84, fy)
        else:
            edge = np.hypot(fx, fy)
        rays = .90 + .08*np.cos(24*np.arctan2(fy, 1.20 + fx))
        base = np.array([225., 111., 23.]) * np.clip(rays * (.93 + .28 * yv), .65, 1.13)[...,None]
        rgb[idx] = base[idx]
        rgb[idx & (edge > (.77 if n == 1 else .83))] = [35, 29, 31]
        if n == 1:
            rim = 0.8 * fx * fx + fy * fy
            rgb[idx & (fx < .07) & (rim > .52)] = [35, 29, 31]
            rgb[idx & (fx < .02) & (rim > .75)] = [177, 180, 172]

    eye = source == 9
    rgb[eye] = [48, 27, 19]
    eye_iris = eye & ((xx-.72)**2 + (yv-.099)**2 < .057**2)
    rgb[eye_iris] = [20, 14, 15]
    sparkle = eye & ((xx-.72)**2 + (yv-.13)**2 < .015**2)
    rgb[sparkle] = [236, 222, 184]

    packed = np.dstack((np.clip(rgb,0,255), 255*occupancy)).astype(np.uint8)
    return Image.fromarray(packed)


def initializer(name, ctype, pixels, size_expression):
    def fmt(x):
        return f"0x{int(x):04X}" if ctype == "uint16_t" else str(int(x))
    rows = ["    " + ", ".join(map(fmt,pixels[i:i+12])) + "," for i in range(0,len(pixels),12)]
    return f"inline constexpr {ctype} {name}[{size_expression}] = {{\n" + "\n".join(rows) + "\n};\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Compare regenerated files without changing them")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    header = (
        "// Generated by tools/generate_clownfish_turn.py. Do not edit.\n"
        "#pragma once\n\n#include <cstdint>\n\nnamespace gfx::clownfish_turn {\n"
        "inline constexpr int kWidth = 30;\ninline constexpr int kHeight = 18;\n"
        "inline constexpr int kHiResWidth = kWidth * 2;\ninline constexpr int kHiResHeight = kHeight * 2;\n"
        "inline constexpr int kFrameCount = 7;\n"
        "inline constexpr int kFirstYawDeg = 18;\n"
        "inline constexpr int kYawStepDeg = 12;\n"
        "struct View { const uint16_t* rgb565; const uint8_t* alpha; };\n\n"
    )
    sheet = Image.new("RGB", (len(ANGLES)*128, 216), "#172a32")
    labels = ImageDraw.Draw(sheet)
    for j, (name, yaw) in enumerate(POSES):
        # Both mips are independently filtered from the 120×72 raster, not
        # from each other. In particular, never upscale the small PNG.
        raster = render(yaw)
        for factor, suffix, dims in (
            (1, "", "kWidth * kHeight"), (2, "HiRes", "kHiResWidth * kHiResHeight")
        ):
            w, h = W * factor, H * factor
            sprite = raster.resize((w, h), Image.Resampling.LANCZOS)
            pixel = np.asarray(sprite).reshape(-1, 4).copy()
            # Drop almost-transparent ringing and color noise where clear.
            pixel[pixel[:, 3] < 6] = 0
            sprite = Image.fromarray(pixel.reshape(h, w, 4))
            rgb = pixel[:, :3].astype(np.uint16)
            rgb565 = ((rgb[:, 0] >> 3) << 11) | ((rgb[:, 1] >> 2) << 5) | (rgb[:, 2] >> 3)
            key = name + suffix
            header += initializer("k" + key + "Rgb", "uint16_t", rgb565, dims)
            header += initializer("k" + key + "Alpha", "uint8_t", pixel[:, 3], dims)
            header += f"inline constexpr View k{key}{{k{key}Rgb, k{key}Alpha}};\n\n"
            path = OUT / (name + ("@2x" if factor == 2 else "") + ".png")
            if args.check:
                assert np.array_equal(np.asarray(Image.open(path)), np.asarray(sprite)), path
            else:
                sprite.save(path)
            if factor == 2:
                large = sprite.resize((W * 4, H * 4), Image.Resampling.NEAREST)
                row, col = divmod(j, len(ANGLES))
                sheet.paste(large, (4 + col * 128, 6 + row * 106), large)
                labels.text((12 + col * 128, 83 + row * 106), f"{name} / {yaw:+d}°", fill="#ffffff")
    for name, sequence in (("Front", FRONT), ("Rear", REAR)):
        for suffix in ("", "HiRes"):
            views = ", ".join(f"k{view}{suffix}" for view in sequence)
            header += f"inline constexpr View k{name}{suffix}Frames[kFrameCount] = {{{views}}};\n"
    header += "inline constexpr View kFrontQuarter = kFront54;\n"
    header += "inline constexpr View kRearQuarter = kRear54;\n\n"
    header += "}  // namespace gfx::clownfish_turn\n"
    if args.check:
        assert HEADER.read_text() == header, HEADER
        assert np.array_equal(np.asarray(Image.open(OUT / "contact_sheet.png")), np.asarray(sheet))
    else:
        HEADER.write_text(header)
        sheet.save(OUT / "contact_sheet.png")


if __name__ == "__main__":
    main()
