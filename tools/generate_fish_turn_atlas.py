#!/usr/bin/env python3
"""Build additional U-turn sprites from the existing right-facing fish art.

The real side texture is projected onto a shallow volume reconstructed from
its alpha silhouette. This is an offline approximation, not a new 3D model.
Needs NumPy and Pillow; run from any directory.
"""

import argparse
import struct
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

from fish_pectoral_profiles import components

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "main/fish_turn_atlas.bin"
HEADER = ROOT / "main/gfx/fish_turn_atlas_index.h"
PREVIEW = ROOT / "assets_realistic/turn/species_contact_sheet.png"
ANGLES = tuple(range(30, 91, 12))  # 6 key yaw angles: 30, 42, 54, 66, 78, 90
# Asset ID -> (name, body centroid from tail, broadest half-width / body height).
# Flat discus/tangs/angelfish are thinned to match real lateral compression;
# clownfish (8) now uses the same realistic photo-projection pipeline.
SPECIES = {
    2: ("Neon tetra", .56, .20), 3: ("Freshwater angelfish", .63, .105),
    4: ("Discus", .59, .118), 5: ("Goldfish", .65, .28),
    6: ("Guppy", .61, .20), 7: ("Corydoras", .61, .30),
    8: ("Clownfish", .62, .27),
    9: ("Blue tang", .59, .175), 10: ("Yellow tang", .63, .135),
    11: ("Butterflyfish", .55, .135), 12: ("Boxfish", .60, .42),
    13: ("Cardinalfish", .68, .165), 40: ("Emperor angelfish", .63, .150),
    41: ("Royal gramma", .56, .24), 42: ("Purple firefish", .59, .22),
    43: ("Flame hawkfish", .60, .28),
}


# Per-species dorsal insert traced against the side silhouettes: tailward
# start, apex x, headward end, and fin root y (all normalized to opaque bounds).
# The portion above it is a thin blade, not a continuation of the body hull.
DORSAL_INSERT = {
    2: (.39, .51, .73, .34), 3: (.28, .40, .70, .29),
    4: (.17, .47, .85, .14), 5: (.43, .57, .74, .31),
    6: (.27, .41, .67, .25), 7: (.42, .51, .69, .34),
    8: (.24, .50, .78, .22),
    9: (.23, .54, .87, .14), 10: (.24, .47, .83, .16),
    11: (.18, .42, .82, .14), 12: (.24, .34, .46, .36),
    13: (.35, .52, .75, .36), 40: (.20, .46, .80, .12),
    41: (.30, .63, .81, .23), 42: (.47, .61, .78, .41),
    43: (.25, .61, .85, .20),
}


def smoothstep(value):
    t = np.clip(value, 0, 1)
    return t*t*(3-2*t)


def dorsal_volume(rad, mask, xshape, insert, ss):
    start, apex, end, root = insert
    my = np.where(mask.any(axis=1))[0]
    height = max(1, my[-1]-my[0])
    y = (np.arange(rad.shape[0])[:,None]-my[0])/height
    # The seam follows the back down from the apex toward the ends.
    slope = (xshape-apex) / np.where(xshape < apex, apex-start, end-apex)
    root_y = root + .055 * np.clip(slope*slope, 0, 1)
    lateral = smoothstep((xshape-start)/.067)*smoothstep((end-xshape)/.067)
    along_fin = smoothstep((root_y[None,:]+.025-y)/.09)
    weight = lateral[None,:]*along_fin
    # Feather into the torso at the insertion. A subpixel tip remains so
    # 1x mips don't replace a fine fin with a run of opaque square pixels.
    blade_radius = (.22 + .16*(1-along_fin))*ss
    return rad + weight*(np.minimum(rad,blade_radius)-rad)


def unpack_fish(path):
    data = path.read_bytes()
    magic, ver, count = struct.unpack_from("<4sHH", data)
    if (magic, ver) != (b"AQPK", 1):
        raise ValueError("Unexpected aquarium asset format")
    out = {}
    for i in range(count):
        aid, w, h, fmt, mip, off, size = struct.unpack_from("<HHHBBII", data, 8 + 16 * i)
        if aid not in SPECIES:
            continue
        if fmt != 1 or mip not in (0, 1) or size != w * h * 3 or off + size > len(data):
            raise ValueError(f"Invalid source sprite: {aid}/{mip}")
        rgb = np.frombuffer(data, "<u2", w*h, off).astype(np.uint32)
        a = np.frombuffer(data, "u1", w*h, off+2*w*h)
        out[aid, mip] = Image.fromarray(np.stack(
            [(rgb >> 11)*255//31, ((rgb >> 5)&63)*255//63, (rgb&31)*255//31, a],
            axis=1).reshape(h, w, 4).astype(np.uint8), "RGBA")
    if set(out) != {(aid, mip) for aid in SPECIES for mip in (0, 1)}:
        raise ValueError("One or more fish sources are missing")
    return out


def make_volume(image, width, height, centroid, breadth, dorsal):
    ss = 4
    w, h = width * ss, height * ss
    rgba = np.asarray(image.resize((w, h), Image.Resampling.BICUBIC))
    mask = rgba[:, :, 3] >= 120
    real = np.where(mask.max(axis=0))[0]
    tail, nose = real[0], real[-1]
    xshape = (np.arange(w) - tail) / max(1, nose - tail)
    top = np.argmax(mask, axis=0)
    bottom = h - 1 - np.argmax(mask[::-1], axis=0)
    local_h = np.maximum(1, bottom - top + 1)
    center = (top + bottom) / 2
    body_h = np.percentile(local_h[real], 82)
    u = np.clip(1 - ((xshape - centroid) / np.where(xshape < centroid,
                centroid * .94, (1 - centroid) * 1.03)) ** 2, 0, 1)
    # The tail and dorsal/ventral extrema taper down to a thin surface.
    thickness = np.maximum(.57 * ss, body_h * breadth * np.sqrt(u))
    yy = np.arange(h)[:, None]
    vertical = np.clip(1 - ((yy-center)/(local_h*.52))**2, 0, 1)
    rad = np.where(mask, thickness * (.12 + .88 * np.sqrt(vertical)), 0.0).astype(np.float32)
    # Eye anchors on the convex part of the head. Side and moderate yaw
    # primarily inherit the real eye from the texture; the frontal projection
    # needs both eyes because one side image contains only one of them.
    ex = int(tail + (nose-tail)*.84)
    ey = int(np.clip(center[ex] - min(body_h, local_h[ex])*.13, 0, h-1))
    if rad[ey,ex] <= 0:
        ey = int(center[ex])
    eye = (ex - (w-1)*.5, ey, float(rad[ey,ex])*.82, max(1.8, min(w,h)*.025))
    return rgba, dorsal_volume(rad, mask, xshape, dorsal, ss).astype(np.float32), eye, xshape


def render(volume, width, height, angle):
    src, rad, eye, xshape = volume
    h, w = rad.shape
    theta = np.radians(angle)
    c, s = np.cos(theta), np.sin(theta)
    # For each pixel, first intersection from the camera with the symmetric
    # volume. Ray steps are 1/3 output high-res pixel in world coordinates.
    u = np.arange(w, dtype=np.float32) - (w-1)*.5
    span = int(np.hypot(w*.5, float(rad.max()))) + 2
    depth = np.arange(span, -span-1, -.67, dtype=np.float32)[:, None]
    xp = u[None, :] * c + depth*s + (w-1)*.5
    zp = -u[None, :] * s + depth*c
    # 背离视角(Rear/TailOn)给尾部增加轻柔 S 弯，打破 90° 后视笔直硬片感。
    if angle < -48:
        rear_w = min(1.0, (-angle - 48.0) / 42.0)
        y_norm = np.linspace(-1.0, 1.0, h, dtype=np.float32)[:, None, None]
        tail_bend = (1.6 * rear_w * np.sin(y_norm * 2.4 + 0.5)) * (w / 120.0)
        tail_mask = smoothstep((0.34 - xshape) / 0.20)
        indices0 = np.floor(xp + .5).astype(np.int32).clip(0, w - 1)
        zp_eff = zp[None, :, :] - tail_bend * tail_mask[indices0][None, :, :]
    else:
        zp_eff = zp[None, :, :]
    indices = np.floor(xp+.5).astype(np.int32)
    xc = indices.clip(0, w-1)
    hull = rad[:, xc]
    valid = (indices >= 0) & (indices < w)
    hits = (hull >= abs(zp_eff)) & (hull > 0) & valid[None,:,:]
    visible = hits.any(axis=1)
    hit = hits.argmax(axis=1)
    cy, cx = np.indices((h,w))
    xx = xp[hit,cx]
    zz = zp[hit,cx]
    # Interpolate in x at the intersection. Alpha-weight RGB to keep the
    # transparency exterior from darkening fin edges.
    left = np.floor(xx).astype(np.int32)
    frac = (xx-left)[:,:,None]
    aa = src[cy,left.clip(0,w-1)].astype(np.float32)
    bb = src[cy,(left+1).clip(0,w-1)].astype(np.float32)
    a = aa[:,:,3:4]*(1-frac)
    b = bb[:,:,3:4]*frac
    rgb = (aa[:,:,:3]*a+bb[:,:,:3]*b)/np.maximum(a+b,1)
    # 柔和余弦曲面着色，避免中轴 zz=0 出现尖锐亮脊线。
    rz = rad[cy, xc[hit,cx]]
    lateral = np.clip(np.abs(zz)/np.maximum(rz,1),0,1)
    curve_shade = 1.0 - min(abs(s), 1.0) * (0.14 * (lateral ** 1.6) + (0.06 if angle < 0 else -0.015))
    rgb *= curve_shade[:,:,None]
    # 高偏航角(>=66°)对正中拼缝附近 2~3 px 做横向柔化，消除左右镜像竖缝感。
    if abs(angle) >= 66:
        seam_w = min(1.0, (abs(angle) - 60.0) / 30.0)
        center_dist = np.abs(cx - (w - 1) * 0.5)
        seam_mask = np.clip(1.0 - center_dist / max(3.0, w * 0.045), 0.0, 1.0) * seam_w * visible
        alpha_f = np.where(visible, np.clip((a + b)[:, :, 0], 0, 255), 0.0)
        blur_rgb = np.zeros_like(rgb)
        blur_w = np.zeros((h, w), dtype=np.float32)
        for off, wt in ((-2, 0.15), (-1, 0.25), (0, 0.20), (1, 0.25), (2, 0.15)):
            sx_i = np.clip(cx + off, 0, w - 1)
            aw = alpha_f[cy, sx_i] * wt
            blur_rgb += rgb[cy, sx_i] * aw[:, :, None]
            blur_w += aw
        blur_rgb /= np.maximum(blur_w[:, :, None], 1.0)
        rgb = rgb * (1.0 - seam_mask[:, :, None]) + blur_rgb * seam_mask[:, :, None]
    if angle > 54:
        eye_x, eye_y, eye_z, radius = eye
        strength = min(1, (angle-54)/24) * 0.82
        # 柔和侧生瞳孔 + 淡虹膜过渡环，消除贴纸黑点感。
        for side in (-1,1):
            screen_x = eye_x*c - side*eye_z*s + (w-1)*.5
            dx = (cx-screen_x) / radius
            dy = (cy-eye_y) / (radius*1.10)
            dist = np.hypot(dx, dy)
            iris = np.clip((1.35 - dist) * 1.4, 0, 1) * (strength * 0.35) * visible
            rgb = rgb * (1 - iris[:,:,None]) + (rgb * 0.55 + np.array([28., 26., 24.])) * iris[:,:,None]
            pupil = np.clip((0.96 - dist) * 2.1, 0, 1) * strength * visible
            rgb = rgb*(1-pupil[:,:,None]) + np.array([20.,19.,24.])*pupil[:,:,None]
            glint = np.clip((.48-np.hypot(dx+.22,dy+.28))*2.0,0,1)*pupil
            rgb = rgb*(1-glint[:,:,None]) + np.array([218.,222.,218.])*glint[:,:,None]
    out = np.zeros((h,w,4),np.uint8)
    out[:,:,:3] = np.clip(rgb,0,255).astype(np.uint8)
    out[:,:,3] = np.where(visible,np.clip((a+b)[:,:,0],0,255),0).astype(np.uint8)
    original = Image.fromarray(out)
    return [original.resize((width*m,height*m), Image.Resampling.LANCZOS) for m in (1,2)]


def pack(sprite):
    pixels = np.asarray(sprite).reshape(-1,4).copy()
    pixels[pixels[:,3]<6] = 0
    rgb = pixels[:,:3].astype(np.uint16)
    rgb565 = ((rgb[:,0]>>3)<<11) | ((rgb[:,1]>>2)<<5) | (rgb[:,2]>>3)
    payload = rgb565.astype("<u2").tobytes() + pixels[:,3].tobytes()
    return payload + bytes(len(payload) % 2)


def generate():
    sources = unpack_fish(ROOT/"spiffs_assets/aquarium.pak")
    blob = bytearray()
    index = ["// Generated by tools/generate_fish_turn_atlas.py. Do not edit.",
             "#pragma once", "", "namespace gfx::fish_turn_atlas {",
             "inline constexpr Entry kIndex[] = {"]
    sheet = Image.new("RGB", (620, 27+len(SPECIES)*67), "#182b33")
    labels = ImageDraw.Draw(sheet)
    labels.text((9,7),"Source side     |     toward camera: 30 / 54 / 90 deg     |     away: 54 / 90 deg",fill="white")
    for row,(aid,(name,coord,breadth)) in enumerate(SPECIES.items()):
        width,height = sources[aid,0].size
        volume = make_volume(sources[aid,1],width,height,coord,breadth,DORSAL_INSERT[aid])
        base, _, _ = components(sources[aid,1],aid)
        rig_volume = make_volume(base,width,height,coord,breadth,DORSAL_INSERT[aid])
        poses = []
        for sgn in (1,-1):
            for a in ANGLES:
                small,_ = render(volume,width,height,sgn*a)
                _,large = render(rig_volume,width,height,sgn*a)
                poses.append((small,large))
        offset = len(blob)
        for tier in (0,1):
            for pose in poses:
                blob.extend(pack(pose[tier]))
        index.append(f"    {{{aid}, {width}, {height}, {offset}u}},  // {name}")
        y = 27 + row*67
        labels.text((9,y+3),name,fill="#efefef")
        for n,img in enumerate([sources[aid,1]]+[poses[i][1] for i in (0,2,5,8,11)]):
            img = img.copy()
            img.thumbnail((77,64))
            x = 117 + n*83
            sheet.paste(img,(x+(78-img.width)//2,y+(64-img.height)//2),img)
    index += ["};", f"inline constexpr unsigned kPayloadBytes = {len(blob)}u;",
              "}  // namespace gfx::fish_turn_atlas", ""]
    return bytes(blob), "\n".join(index), sheet


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    blob,index,preview = generate()
    if args.check:
        assert DATA.read_bytes() == blob
        assert HEADER.read_text() == index
        assert np.array_equal(np.asarray(Image.open(PREVIEW)),np.asarray(preview))
    else:
        DATA.write_bytes(blob)
        HEADER.write_text(index)
        preview.save(PREVIEW)
    print(f"{len(SPECIES)} species × {len(ANGLES)*2} poses × 2 resolutions, {len(blob):,} packed bytes")


if __name__ == "__main__":
    main()
