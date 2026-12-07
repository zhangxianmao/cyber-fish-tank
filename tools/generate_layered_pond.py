#!/usr/bin/env python3
"""
利用真实摄影素材（suzhou_pond_bg.jpg + hardscape_sheet.jpg + bg_planted_tank.jpg）
在 960x720（3x 超采样）下分层合成苏式园林自然式锦鲤池：
  - assets_koi/raw/pond_bg_v3.png      (960x720 RGB 完整背景，无鱼/无静态荷叶)
  - assets_koi/raw/pond_water_mask.png (960x720 灰度：白=可游水域含桥洞，黑=实体驳岸)
  - assets_koi/raw/pond_fg_mask.png    (960x720 灰度：白=桥面/悬挑石檐/红枫枝叶)
  - assets_koi/raw/pond_depth.png      (960x720 灰度：岸边浅水卵石滩 -> 池心深潭)
"""

from __future__ import annotations

from pathlib import Path
from typing import List, Tuple

import numpy as np
from PIL import Image
from scipy.ndimage import distance_transform_edt, gaussian_filter, map_coordinates

ROOT = Path(__file__).resolve().parent.parent
RAW_KOI = ROOT / "assets_koi" / "raw"
RAW_REAL = ROOT / "assets_realistic" / "raw"

W = 960
H = 720


def extract_white_bg_rgba(img: Image.Image, white_thresh: int = 236) -> Image.Image:
    arr = np.asarray(img.convert("RGB"), dtype=np.float32)
    min_c = arr.min(axis=2)
    lum = 0.299 * arr[:, :, 0] + 0.587 * arr[:, :, 1] + 0.114 * arr[:, :, 2]
    sat = arr.max(axis=2) - min_c
    is_bg = (min_c > white_thresh - 18) & (sat < 22)
    alpha = np.clip((white_thresh - lum) / 28.0, 0.0, 1.0)
    alpha = np.where(is_bg & (lum > white_thresh - 4), 0.0, alpha)
    alpha = gaussian_filter(alpha, sigma=0.8)
    alpha = np.where(alpha < 0.08, 0.0, alpha)
    rgba = np.zeros((arr.shape[0], arr.shape[1], 4), dtype=np.uint8)
    rgba[:, :, :3] = np.clip(arr, 0, 255).astype(np.uint8)
    rgba[:, :, 3] = np.clip(alpha * 255.0, 0, 255).astype(np.uint8)
    return Image.fromarray(rgba, mode="RGBA")


def feather_patch_edges(rgba: np.ndarray, border_px: int = 20) -> np.ndarray:
    """对贴片四条矩形边框做柔和距离衰减，彻底杜绝拼接时的直线截断边。"""
    out = rgba.copy()
    h, w = out.shape[:2]
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    d_edge = np.minimum(np.minimum(xx, w - 1 - xx), np.minimum(yy, h - 1 - yy))
    fade = np.clip(d_edge / float(max(1, border_px)), 0.0, 1.0)
    fade = fade * fade * (3.0 - 2.0 * fade)
    out[:, :, 3] = np.clip(out[:, :, 3].astype(np.float32) * fade, 0, 255).astype(np.uint8)
    return out


def build_pond_water_shape() -> Tuple[np.ndarray, np.ndarray]:
    """
    构造不规则苏州园林自然式鱼池轮廓（960x720）：
    - 四周均留有 30~135 px（等效 10~45 px）起伏驳岸；
    - 左侧中上部有太湖石半岛（石矶）探出；
    - 右上角形成宽敞荷叶水湾；
    - 可游水面占约 63%~66%。
    """
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    nx = xx / W
    ny = yy / H

    ang = np.arctan2(ny - 0.50, nx - 0.52)
    wobble = (
        0.024 * np.sin(ang * 5.0 + 0.7)
        + 0.016 * np.cos(ang * 9.0 - 1.2)
        + 0.009 * np.sin(nx * 24.0 + ny * 17.0)
        + 0.006 * np.cos(nx * 37.0 - ny * 29.0)
    )

    e_main = ((nx - 0.51) / 0.440) ** 2 + ((ny - 0.51) / 0.425) ** 2
    e_cove_ur = ((nx - 0.70) / 0.225) ** 2 + ((ny - 0.26) / 0.200) ** 2
    e_cove_ul = ((nx - 0.25) / 0.175) ** 2 + ((ny - 0.22) / 0.145) ** 2
    e_cove_bl = ((nx - 0.23) / 0.190) ** 2 + ((ny - 0.76) / 0.175) ** 2
    e_cove_bm = ((nx - 0.56) / 0.265) ** 2 + ((ny - 0.76) / 0.175) ** 2

    field = np.minimum(e_main, e_cove_ur)
    field = np.minimum(field, e_cove_ul)
    field = np.minimum(field, e_cove_bl)
    field = np.minimum(field, e_cove_bm)

    e_peninsula = ((nx - 0.125) / 0.155) ** 2 + ((ny - 0.435) / 0.135) ** 2
    e_br_rock = ((nx - 0.935) / 0.150) ** 2 + ((ny - 0.915) / 0.175) ** 2
    e_top_jut = ((nx - 0.47) / 0.095) ** 2 + ((ny - 0.03) / 0.095) ** 2
    e_bot_jut = ((nx - 0.74) / 0.105) ** 2 + ((ny - 0.98) / 0.105) ** 2

    is_water = (field + wobble) < 1.0
    is_water &= (e_peninsula - wobble * 1.4) > 1.0
    is_water &= (e_br_rock - wobble * 1.2) > 1.0
    is_water &= (e_top_jut - wobble * 1.1) > 1.0
    is_water &= (e_bot_jut - wobble * 1.1) > 1.0

    margin_noise = 8.0 * np.sin(yy * 0.025 + 0.5) + 6.0 * np.cos(xx * 0.021 - 0.3)
    edge_min = np.minimum(np.minimum(xx, W - 1 - xx), np.minimum(yy, H - 1 - yy))
    is_water &= edge_min > (28.0 + margin_noise)

    mask_f = gaussian_filter(is_water.astype(np.float32), sigma=5.5)
    water_bin = mask_f > 0.5
    return water_bin, mask_f


def build_seamless_water_base(suzhou_img: Image.Image) -> np.ndarray:
    """从 suzhou_pond_bg.jpg 提取完整无石块遮挡的深墨青自然水波基底（保留原水波反光与右下红枫倒影）。"""
    src = np.asarray(suzhou_img.resize((W, H), Image.Resampling.LANCZOS).convert("RGB"), dtype=np.float32)
    water = src.copy()

    # 用中下开阔水面纹理填补左上石区
    patch_ul = np.fliplr(src[220:540, 320:670, :])
    patch_ul_arr = np.asarray(
        Image.fromarray(patch_ul.astype(np.uint8)).resize((350, 320), Image.Resampling.BICUBIC),
        dtype=np.float32,
    )
    yy, xx = np.mgrid[0:320, 0:350].astype(np.float32)
    w_ul = np.clip((310.0 - xx) / 70.0, 0.0, 1.0) * np.clip((290.0 - yy) / 70.0, 0.0, 1.0)
    water[0:320, 0:350, :] = water[0:320, 0:350, :] * (1.0 - w_ul[:, :, None]) + patch_ul_arr * w_ul[:, :, None]

    # 用中部水面纹理填补右上角小石区
    patch_ur = np.flipud(src[150:320, 400:700, :])
    patch_ur_arr = np.asarray(
        Image.fromarray(patch_ur.astype(np.uint8)).resize((300, 170), Image.Resampling.BICUBIC),
        dtype=np.float32,
    )
    yy2, xx2 = np.mgrid[0:170, 0:300].astype(np.float32)
    w_ur = np.clip((xx2 - 15.0) / 55.0, 0.0, 1.0) * np.clip((145.0 - yy2) / 50.0, 0.0, 1.0)
    water[0:170, 660:960, :] = water[0:170, 660:960, :] * (1.0 - w_ur[:, :, None]) + patch_ur_arr * w_ur[:, :, None]

    return np.clip(water, 0, 255)


def build_pebble_bed_texture(hardscape_img: Image.Image) -> np.ndarray:
    """
    提取纯粹小卵石（避开顶部绿草）并用旋转+多尺度叠合消除对称重复感，
    模拟清澈浅水区水底自然分布的鹅卵石层。
    """
    hs = np.asarray(hardscape_img.convert("RGB"), dtype=np.float32)
    hh, hw = hs.shape[:2]
    # 仅取纯鹅卵石核心区域（y=74%~91%, x=7%~25%，完全不含顶部绿苔与白边）
    y0, y1 = int(hh * 0.74), int(hh * 0.91)
    x0, x1 = int(hw * 0.07), int(hw * 0.25)
    core = Image.fromarray(hs[y0:y1, x0:x1, :].astype(np.uint8), mode="RGB").resize((120, 90), Image.Resampling.LANCZOS)
    core_arr = np.asarray(core, dtype=np.float32)
    # 羽化边缘便于错位拼贴不留接缝
    ch, cw = core_arr.shape[:2]
    cy, cx = np.mgrid[0:ch, 0:cw].astype(np.float32)
    el = np.clip(1.0 - (((cx - cw * 0.5) / (cw * 0.48)) ** 2 + ((cy - ch * 0.5) / (ch * 0.48)) ** 2), 0.0, 1.0)
    el = np.sqrt(el)
    patch_rgba = np.zeros((ch, cw, 4), dtype=np.uint8)
    patch_rgba[:, :, :3] = np.clip(core_arr, 0, 255).astype(np.uint8)
    patch_rgba[:, :, 3] = np.clip(el * 255.0, 0, 255).astype(np.uint8)
    patch_im = Image.fromarray(patch_rgba, mode="RGBA")

    # 铺满随机方向与尺度的小卵石瓦片（绝不镜像网格重复）
    rng = np.random.default_rng(7711)
    canvas = Image.new("RGBA", (W, H), (44, 52, 46, 255))
    for gy in range(-40, H + 40, 48):
        for gx in range(-40, W + 40, 56):
            ox = gx + int(rng.integers(-18, 19))
            oy = gy + int(rng.integers(-16, 17))
            sc = float(rng.uniform(0.75, 1.25))
            rot = float(rng.uniform(-180.0, 180.0))
            st = patch_im.resize((int(cw * sc), int(ch * sc)), Image.Resampling.BILINEAR).rotate(
                rot, expand=True, resample=Image.Resampling.BILINEAR
            )
            canvas.alpha_composite(st, (ox - st.width // 2, oy - st.height // 2))

    bed = np.asarray(canvas.convert("RGB"), dtype=np.float32)

    # 水波折射扭曲 + 低对比柔化（像沉在水下的卵石而非画在表面）
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    dx = 3.5 * np.sin(yy * 0.042 + xx * 0.017) + 1.8 * np.cos(yy * 0.085)
    dy = 3.5 * np.cos(xx * 0.038 - yy * 0.019)
    ry = np.clip(yy + dy, 0, H - 1)
    rx = np.clip(xx + dx, 0, W - 1)
    warped = np.zeros_like(bed)
    for c in range(3):
        warped[:, :, c] = map_coordinates(bed[:, :, c], [ry, rx], order=1, mode="reflect")
    warped = gaussian_filter(warped, sigma=(1.4, 1.4, 0))
    # 压低卵石反差并加入大尺度水底斑驳变化
    mottle = 0.85 + 0.15 * np.sin(xx * 0.011 + 0.6) * np.cos(yy * 0.014 - 0.3)
    return np.clip(warped * mottle[:, :, None], 0, 255)


def build_rock_patches(
    suzhou_img: Image.Image, hardscape_img: Image.Image, planted_img: Image.Image
) -> Tuple[Image.Image, List[Image.Image]]:
    """
    提取苏州园林风格写实太湖石/苔石/蕨类灌木贴片（彻底去掉所有矩形边和蜂窝异色石）。
    """
    sz_rgb = np.asarray(suzhou_img.resize((W, H), Image.Resampling.LANCZOS).convert("RGB"), dtype=np.float32)
    pl_rgb = np.asarray(planted_img.resize((W, H), Image.Resampling.LANCZOS).convert("RGB"), dtype=np.float32)

    # 1. 原图左上角多孔太湖石+蕨类（对贴片底缘/右缘额外羽化，绝无直边截断！）
    ul_crop = sz_rgb[0:255, 0:275, :]
    r, g, b = ul_crop[:, :, 0], ul_crop[:, :, 1], ul_crop[:, :, 2]
    lum = 0.299 * r + 0.587 * g + 0.114 * b
    ul_mask = ((lum > 46.0) | ((g > b + 10.0) & (g > 36.0))).astype(np.float32)
    ul_mask = gaussian_filter(ul_mask, sigma=2.0)
    ul_mask = np.clip((ul_mask - 0.25) / 0.55, 0.0, 1.0)
    yy, xx = np.mgrid[0:ul_crop.shape[0], 0:ul_crop.shape[1]].astype(np.float32)
    # 仅羽化右侧和下侧边缘（保留左上贴屏幕顶边）
    fade_rb = np.clip((268.0 - xx) / 36.0, 0.0, 1.0) * np.clip((248.0 - yy) / 36.0, 0.0, 1.0)
    ul_mask *= fade_rb
    ul_rgba = np.zeros((ul_crop.shape[0], ul_crop.shape[1], 4), dtype=np.uint8)
    ul_rgba[:, :, :3] = np.clip(ul_crop, 0, 255).astype(np.uint8)
    ul_rgba[:, :, 3] = np.clip(ul_mask * 255.0, 0, 255).astype(np.uint8)
    ul_hero = Image.fromarray(ul_rgba, mode="RGBA")

    patches: List[Image.Image] = []

    # 2. 从原图左上/右上太湖石与蕨类提取多块纯石心（全四周柔和椭圆羽化，零直边）
    for (y0, y1, x0, x1) in [(16, 148, 16, 156), (92, 218, 28, 185), (14, 132, 108, 224)]:
        sub = sz_rgb[y0:y1, x0:x1, :]
        sh, sw = sub.shape[:2]
        py, px = np.mgrid[0:sh, 0:sw].astype(np.float32)
        el = ((px - sw * 0.5) / (sw * 0.44)) ** 2 + ((py - sh * 0.5) / (sh * 0.44)) ** 2
        a = np.clip((1.0 - el) / 0.38, 0.0, 1.0)
        rgba = np.zeros((sh, sw, 4), dtype=np.uint8)
        rgba[:, :, :3] = np.clip(sub, 0, 255).astype(np.uint8)
        rgba[:, :, 3] = np.clip(a * 255.0, 0, 255).astype(np.uint8)
        patches.append(Image.fromarray(rgba, mode="RGBA"))

    # 3. 从 bg_planted_tank.jpg 左右两侧提取青苔石+翠蕨丛（压暗调色融入阴天园林）
    for (y0, y1, x0, x1) in [(175, 440, 20, 220), (310, 560, 740, 945), (340, 565, 10, 200)]:
        sub = pl_rgb[y0:y1, x0:x1, :] * np.array([0.60, 0.66, 0.56], dtype=np.float32)[None, None, :]
        sh, sw = sub.shape[:2]
        py, px = np.mgrid[0:sh, 0:sw].astype(np.float32)
        el = ((px - sw * 0.5) / (sw * 0.44)) ** 2 + ((py - sh * 0.5) / (sh * 0.44)) ** 2
        a = np.clip((1.0 - el) / 0.40, 0.0, 1.0)
        rgba = np.zeros((sh, sw, 4), dtype=np.uint8)
        rgba[:, :, :3] = np.clip(sub, 0, 255).astype(np.uint8)
        rgba[:, :, 3] = np.clip(a * 255.0, 0, 255).astype(np.uint8)
        patches.append(Image.fromarray(rgba, mode="RGBA").resize((155, 130), Image.Resampling.LANCZOS))

    # 4. 从 hardscape_sheet 提取灰青太湖石与青苔卵石组（调暗成阴天园林石色，不用蜂窝黄石！）
    hs = extract_white_bg_rgba(hardscape_img)
    hw, hh = hs.size
    for bx0, by0, bx1, by1, tint in [
        (0, 0, int(hw * 0.33), int(hh * 0.50), (0.50, 0.54, 0.52)),
        (0, int(hh * 0.50), int(hw * 0.33), hh, (0.52, 0.58, 0.48)),
    ]:
        sub = hs.crop((bx0, by0, bx1, by1))
        arr = np.asarray(sub, dtype=np.float32)
        arr[:, :, 0] *= tint[0]
        arr[:, :, 1] *= tint[1]
        arr[:, :, 2] *= tint[2]
        ys, xs = np.where(arr[:, :, 3] > 20)
        crop = arr[ys.min():ys.max() + 1, xs.min():xs.max() + 1, :]
        crop = feather_patch_edges(np.clip(crop, 0, 255).astype(np.uint8), border_px=12)
        im = Image.fromarray(crop, mode="RGBA")
        im = im.resize((175, int(175 * im.height / max(1, im.width))), Image.Resampling.LANCZOS)
        patches.append(im)

    return ul_hero, patches


def build_granite_bridge_layer(hardscape_img: Image.Image) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """
    制作左下角古朴雅致的风化青石板平桥（细腻颗粒花岗质感、平缓边线、接缝暗槽、桥下水影）。
    """
    hs = np.asarray(hardscape_img.convert("RGB"), dtype=np.float32)
    # 选取均匀细碎灰青石纹，大幅压低纹理对比度并与细颗粒噪点混合
    tex_src = hs[170:290, 120:240, :]
    top_r = np.hstack([tex_src, np.fliplr(tex_src)])
    bot_r = np.hstack([np.flipud(tex_src), np.flipud(np.fliplr(tex_src))])
    tex_tile = np.vstack([top_r, bot_r])
    tex_big = np.asarray(
        Image.fromarray(tex_tile.astype(np.uint8)).resize((400, 400), Image.Resampling.BICUBIC),
        dtype=np.float32,
    )
    rng = np.random.default_rng(42)
    grain = rng.normal(0.0, 5.5, size=(400, 400, 1)).astype(np.float32)
    # 中性偏暖青灰古石色调（luminance ~ 76..92，稳重不抢鱼）
    tex_mean = tex_big.mean(axis=(0, 1), keepdims=True)
    tex_subtle = tex_mean + (tex_big - tex_mean) * 0.28 + grain
    tex_stone = tex_subtle * np.array([0.46, 0.50, 0.48], dtype=np.float32)[None, None, :] + 18.0

    p0 = np.array([42.0, 496.0], dtype=np.float32)
    p1 = np.array([342.0, 684.0], dtype=np.float32)
    vec = p1 - p0
    length = float(np.linalg.norm(vec))
    u_dir = vec / length
    v_dir = np.array([-u_dir[1], u_dir[0]], dtype=np.float32)

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    dx = xx - p0[0]
    dy = yy - p0[1]
    u = dx * u_dir[0] + dy * u_dir[1]
    v = dx * v_dir[0] + dy * v_dir[1]

    # 细腻的微弧古石板边界（仅低频微起伏 0.9 px，绝无高频锯齿）
    edge_chip = 1.0 * np.sin(u * 0.028 + 0.5) + 0.6 * np.cos(u * 0.062)
    half_w = 24.5 + edge_chip
    in_u = (u >= -10.0) & (u <= length + 10.0)
    dist_edge = half_w - np.abs(v)
    alpha = np.clip((dist_edge + 1.4) / 2.8, 0.0, 1.0) * in_u.astype(np.float32)

    tu = np.mod((u + 200.0) * 1.15, 399.0)
    tv = np.mod((v + 120.0) * 1.25, 399.0)
    b_rgb = np.zeros((H, W, 3), dtype=np.float32)
    for c in range(3):
        b_rgb[:, :, c] = map_coordinates(tex_stone[:, :, c], [tv, tu], order=1, mode="wrap")

    # 顶部受天光微亮、边沿柔和倒角暗影 + 两道石板横向拼缝 + 缝边点缀暗苔
    top_light = np.clip(1.06 - v * 0.005, 0.85, 1.12)
    edge_ao = 0.68 + 0.32 * np.clip(dist_edge / 5.5, 0.0, 1.0)
    seam1 = np.exp(-((u - length * 0.34) / 1.8) ** 2)
    seam2 = np.exp(-((u - length * 0.67) / 1.8) ** 2)
    seam_shade = 1.0 - 0.50 * np.maximum(seam1, seam2)
    moss = np.clip((np.abs(v) - (half_w - 6.0)) / 6.0, 0.0, 1.0) * np.clip(
        0.4 + 0.6 * np.sin(u * 0.045 + 1.0) * np.cos(u * 0.09), 0.0, 1.0
    )
    b_rgb *= (top_light * edge_ao * seam_shade)[:, :, None]
    b_rgb[:, :, 0] = b_rgb[:, :, 0] * (1.0 - 0.38 * moss) + 42.0 * (0.38 * moss)
    b_rgb[:, :, 1] = b_rgb[:, :, 1] * (1.0 - 0.38 * moss) + 68.0 * (0.38 * moss)
    b_rgb[:, :, 2] = b_rgb[:, :, 2] * (1.0 - 0.38 * moss) + 36.0 * (0.38 * moss)

    # 桥底投射到下方水面的宽柔阴影
    dx_s = xx - (p0[0] + 10.0)
    dy_s = yy - (p0[1] + 14.0)
    us = dx_s * u_dir[0] + dy_s * u_dir[1]
    vs = dx_s * v_dir[0] + dy_s * v_dir[1]
    shadow_raw = ((us >= -4.0) & (us <= length + 4.0) & (np.abs(vs) <= 34.0)).astype(np.float32)
    shadow_soft = gaussian_filter(shadow_raw, sigma=10.5) * 0.68

    return np.clip(b_rgb, 0, 255), alpha, shadow_soft


def main() -> None:
    suzhou_img = Image.open(RAW_KOI / "suzhou_pond_bg.jpg")
    hardscape_img = Image.open(RAW_REAL / "hardscape_sheet.jpg")
    planted_img = Image.open(RAW_REAL / "bg_planted_tank.jpg")

    print("1/5 Building natural Suzhou garden shoreline geometry...")
    water_bin, _ = build_pond_water_shape()
    print(f"    Water area ratio = {float(water_bin.mean()) * 100:.1f}%")

    dist_in_water = distance_transform_edt(water_bin).astype(np.float32)
    dist_on_land = distance_transform_edt(~water_bin).astype(np.float32)

    print("2/5 Synthesizing water surface + shallow pebble bed -> deep jade pond gradient...")
    water_base = build_seamless_water_base(suzhou_img)
    pebbles = build_pebble_bed_texture(hardscape_img)

    depth_norm = np.clip(0.08 + 0.92 * (dist_in_water / 118.0) ** 0.85, 0.0, 1.0)
    depth_norm = np.where(water_bin, depth_norm, 0.0)
    pond_depth_u8 = np.clip(np.rint(depth_norm * 255.0), 0, 255).astype(np.uint8)

    # 浅水区清晰柔和地透出翠青浅水卵石，向池心平顺过渡为深墨青水面波纹
    shallow_vis = np.exp(-((dist_in_water / 68.0) ** 1.55)) * 0.54
    pebble_tinted = pebbles * np.array([0.58, 0.72, 0.62], dtype=np.float32)[None, None, :]
    shallow_tint = np.array([26.0, 62.0, 58.0], dtype=np.float32)[None, None, :]
    water_toned = water_base * (1.0 - 0.42 * shallow_vis[:, :, None]) + shallow_tint * (0.42 * shallow_vis[:, :, None])
    water_with_bed = water_toned * (1.0 - shallow_vis[:, :, None]) + pebble_tinted * shallow_vis[:, :, None]

    # 紧贴岸石入水线 5~7 px 处的微弱水际暗影（不压暗浅滩卵石带，保持浅亮深暗的层次！）
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    ao_jitter = 1.0 + 0.25 * np.sin(xx * 0.04 + yy * 0.03)
    shore_ao = 1.0 - 0.36 * np.exp(-((dist_in_water / (5.5 * ao_jitter)) ** 1.5))
    water_final = water_with_bed * shore_ao[:, :, None]

    print("3/5 Compositing realistic Taihu/moss/fern shoreline banks (zero straight seams)...")
    ul_hero, patches = build_rock_patches(suzhou_img, hardscape_img, planted_img)

    # 陆地深苔石底色（天然湿润暗苔石色，绝不出现卵石网格底）
    rng = np.random.default_rng(20261208)
    land_noise = gaussian_filter(rng.normal(0.0, 1.0, (H, W)).astype(np.float32), sigma=6.0)
    land_base = np.zeros((H, W, 3), dtype=np.float32)
    land_base[:, :, 0] = 28.0 + land_noise * 8.0
    land_base[:, :, 1] = 35.0 + land_noise * 10.0
    land_base[:, :, 2] = 24.0 + land_noise * 6.0
    land_canvas = Image.fromarray(np.clip(land_base, 0, 255).astype(np.uint8), mode="RGB").convert("RGBA")

    # 沿驳岸全区密集错落铺贴羽化真石块与青苔蕨类（外围延伸到 -30..W+30 保证无空缝）
    cand_y, cand_x = np.where(dist_on_land >= 2.0)
    order = rng.permutation(len(cand_x))
    placed: List[Tuple[float, float]] = []
    for idx in order:
        cx, cy = float(cand_x[idx]), float(cand_y[idx])
        if cx > 815 and cy > 580:
            continue
        min_sep = 42.0 if dist_on_land[int(cy), int(cx)] < 55.0 else 58.0
        if all((cx - px) ** 2 + (cy - py) ** 2 > min_sep ** 2 for px, py in placed):
            placed.append((cx, cy))
            p_im = patches[int(rng.integers(0, len(patches)))]
            sc = float(rng.uniform(0.75, 1.25))
            rot = float(rng.uniform(-180.0, 180.0))
            nw = max(24, int(round(p_im.width * sc)))
            nh = max(24, int(round(p_im.height * sc)))
            st = p_im.resize((nw, nh), Image.Resampling.BILINEAR).rotate(
                rot, expand=True, resample=Image.Resampling.BILINEAR
            )
            land_canvas.alpha_composite(st, (int(cx - st.width // 2), int(cy - st.height // 2)))

    # 左上角叠加原图完整多孔太湖石+蕨类（羽化了底/右缘）
    land_canvas.alpha_composite(ul_hero, (0, 0))
    # 左侧石矶半岛叠加一块全羽化真太湖石核心（无直边）
    pen_patch = patches[1].resize((185, 155), Image.Resampling.LANCZOS).rotate(
        -28, expand=True, resample=Image.Resampling.BICUBIC
    )
    land_canvas.alpha_composite(pen_patch, (42, 235))

    # 合成：陆地驳岸 vs 水面
    sz_full = np.asarray(suzhou_img.resize((W, H), Image.Resampling.LANCZOS).convert("RGB"), dtype=np.float32)
    land_arr = np.asarray(land_canvas.convert("RGB"), dtype=np.float32)
    water_alpha = np.clip((dist_in_water - dist_on_land + 2.5) / 5.0, 0.0, 1.0)
    bg_comp = land_arr * (1.0 - water_alpha[:, :, None]) + water_final * water_alpha[:, :, None]

    # 右下红枫石角与红枫枝叶自然融入
    r_sz, g_sz, b_sz = sz_full[:, :, 0], sz_full[:, :, 1], sz_full[:, :, 2]
    lum_sz = 0.299 * r_sz + 0.587 * g_sz + 0.114 * b_sz
    in_br = (xx > 710) & (yy > 470)
    br_maple = in_br & (r_sz > g_sz + 6.0) & (r_sz > 28.0)
    br_rock = (xx > 755) & (yy > 560) & ((lum_sz > 40.0) | ((g_sz > b_sz + 8.0) & (g_sz > 34.0)))
    br_fg_mask = gaussian_filter((br_maple | br_rock).astype(np.float32), sigma=1.6)
    br_fg_mask = np.clip((br_fg_mask - 0.15) / 0.70, 0.0, 1.0)
    bg_comp = bg_comp * (1.0 - br_fg_mask[:, :, None]) + sz_full * br_fg_mask[:, :, None]

    print("4/5 Placing granite slab bridge & mossy stone abutments in lower-left corner...")
    bridge_rgb, bridge_alpha, bridge_shadow = build_granite_bridge_layer(hardscape_img)
    water_only_shadow = bridge_shadow * water_alpha
    bg_comp = bg_comp * (1.0 - water_only_shadow[:, :, None]) + np.array([4.0, 10.0, 12.0])[None, None, :] * water_only_shadow[:, :, None]
    bg_comp = bg_comp * (1.0 - bridge_alpha[:, :, None]) + bridge_rgb * bridge_alpha[:, :, None]

    # 在石板桥两端桥头压上不规则太湖石块衔接（让桥头嵌入左右驳岸，无生硬圆球感）
    abut_l = Image.fromarray(np.clip(bg_comp, 0, 255).astype(np.uint8), mode="RGB").convert("RGBA")
    stone_l = patches[1].resize((115, 92), Image.Resampling.LANCZOS).rotate(28, expand=True)
    stone_r = patches[6].resize((125, 86), Image.Resampling.LANCZOS).rotate(-16, expand=True)
    abut_l.alpha_composite(stone_l, (-16, 442))
    abut_l.alpha_composite(stone_r, (282, 646))
    bg_comp = np.asarray(abut_l.convert("RGB"), dtype=np.float32)

    print("5/5 Generating pixel-aligned water_mask, fg_mask, and pond_depth...")
    water_mask_u8 = np.clip(np.rint(water_alpha * 255.0), 0, 255).astype(np.uint8)

    shore_overhang = ((~water_bin) & (dist_on_land <= 28.0)) | (water_bin & (dist_in_water <= 2.5))
    shore_fg = gaussian_filter(shore_overhang.astype(np.float32), sigma=1.8)
    shore_fg = np.where(dist_on_land > 32.0, 0.0, shore_fg)
    shore_fg = np.clip(shore_fg * np.clip(1.0 - dist_in_water / 5.0, 0.0, 1.0), 0.0, 1.0)

    fg_mask = np.maximum(bridge_alpha, br_fg_mask)
    fg_mask = np.maximum(fg_mask, shore_fg * 0.92)
    fg_mask_u8 = np.clip(np.rint(fg_mask * 255.0), 0, 255).astype(np.uint8)
    fg_mask_u8[fg_mask_u8 < 12] = 0

    Image.fromarray(np.clip(bg_comp, 0, 255).astype(np.uint8), mode="RGB").save(RAW_KOI / "pond_bg_v3.png")
    Image.fromarray(water_mask_u8, mode="L").save(RAW_KOI / "pond_water_mask.png")
    Image.fromarray(fg_mask_u8, mode="L").save(RAW_KOI / "pond_fg_mask.png")
    Image.fromarray(pond_depth_u8, mode="L").save(RAW_KOI / "pond_depth.png")
    print(f"Done! Saved 4 refined 960x720 assets to {RAW_KOI}")


if __name__ == "__main__":
    main()
