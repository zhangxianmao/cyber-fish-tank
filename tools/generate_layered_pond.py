#!/usr/bin/env python3
"""
利用真实摄影素材（suzhou_pond_bg.jpg + hardscape_sheet.jpg + bg_planted_tank.jpg）
在 960x720（3x 超采样）下合成方形开阔无边框、四角真实天然假山造景锦鲤池：
  - 水面自然铺满整个方形视窗（~84%~87% 水域，边缘无青砖/石条物理围框）；
  - 四角直接使用真实太湖石/苔石/红枫本身的天然崎岖凹凸轮廓，绝不出现几何圆弧切边；
  - 同步输出像素对齐的四张分层图：
    pond_bg_v3.png / pond_water_mask.png / pond_fg_mask.png / pond_depth.png
"""

from __future__ import annotations

from pathlib import Path
from typing import List, Tuple

import numpy as np
from PIL import Image
from scipy.ndimage import binary_closing, binary_fill_holes, distance_transform_edt, gaussian_filter, label, map_coordinates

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


def keep_corner_component(mask: np.ndarray, corner_y: int, corner_x: int) -> np.ndarray:
    """仅保留连通到指定角落的实体假山主块，消除碎石孤点。"""
    lbl, num = label(mask)
    if num == 0:
        return mask
    # 在角落 24x24 范围内找主连通标号
    y0, y1 = max(0, corner_y - 24), min(mask.shape[0], corner_y + 24)
    x0, x1 = max(0, corner_x - 24), min(mask.shape[1], corner_x + 24)
    vals, counts = np.unique(lbl[y0:y1, x0:x1], return_counts=True)
    best_id = 0
    best_cnt = 0
    for v, c in zip(vals, counts):
        if v > 0 and c > best_cnt:
            best_id = int(v)
            best_cnt = int(c)
    if best_id == 0:
        return np.zeros_like(mask)
    return lbl == best_id


def build_seamless_water_base(suzhou_img: Image.Image) -> np.ndarray:
    """
    彻底洗去 suzhou_pond_bg.jpg 原照片中定格的高频水面波纹、上方/左上方冻结灰白反光与锯齿倒影：
    提取超低频庭院深潭水色场并压平高光，调校为温润纯净的池底渐变（仅隐约保留水下暗苔石柔和体积感），
    将所有动态波纹与高光交给运行时实时三波干涉活水层渲染！
    """
    src = np.asarray(suzhou_img.resize((W, H), Image.Resampling.LANCZOS).convert("RGB"), dtype=np.float32)

    # 1. 对水体提取超低频大尺度水色场（sigma=48 完全洗平一切照片静态波纹与锯齿倒影）
    macro = gaussian_filter(src, sigma=(48.0, 48.0, 0.0))

    # 2. 压平上方 (y < 280) 与左上方 (x < 340, y < 480) 原照片残余的灰蓝天光亮斑，
    #    构建温润均匀的园林墨玉青池底基色
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    nx = (xx - W * 0.5) / (W * 0.5)
    ny = (yy - H * 0.5) / (H * 0.5)
    radial = np.clip(np.sqrt(nx * nx * 0.85 + ny * ny * 0.95), 0.0, 1.2)
    # 浅绿墨青底色：中心幽暗温润 (8, 25, 29)，周边略微通透 (16, 42, 42)
    base_tone = np.zeros((H, W, 3), dtype=np.float32)
    base_tone[:, :, 0] = 8.0 + 7.5 * np.clip(radial, 0.0, 1.0)
    base_tone[:, :, 1] = 25.0 + 17.0 * np.clip(radial, 0.0, 1.0)
    base_tone[:, :, 2] = 29.0 + 13.0 * np.clip(radial, 0.0, 1.0)

    # 只保留 25% 极柔和的宏观色调倾向（压平一切过亮区域），使全池底平滑连贯
    macro_clamped = np.minimum(macro, np.array([22.0, 46.0, 48.0], dtype=np.float32)[None, None, :])
    water = base_tone * 0.72 + macro_clamped * 0.28

    # 3. 隐约保留原图池底 3 处水下青苔暗石的柔和体积轮廓（sigma=7.5 滤掉其表面的高频照片水纹）
    submerged = gaussian_filter(src, sigma=(7.5, 7.5, 0.0))
    # 仅保留绿苔明显高于周围暗水且远离上方/左上方亮蓝反光区的水下苔石体积
    g_dom = submerged[:, :, 1] - np.maximum(submerged[:, :, 0], submerged[:, :, 2]) * 0.92
    in_bed_zone = (xx > 150.0) & (xx < 640.0) & (yy > 165.0) & (yy < 630.0)
    moss_stone_mask = np.clip((g_dom - 4.5) / 10.0, 0.0, 1.0) * in_bed_zone.astype(np.float32)
    moss_stone_mask = gaussian_filter(moss_stone_mask, sigma=10.0) * 0.55
    moss_tone = submerged * np.array([0.75, 0.88, 0.72], dtype=np.float32)[None, None, :]
    water = water * (1.0 - moss_stone_mask[:, :, None]) + moss_tone * moss_stone_mask[:, :, None]

    # 右下红枫树荫下柔和略暗一点，保留幽静层次
    br_shade = np.clip(((xx - 580.0) / 360.0), 0.0, 1.0) * np.clip(((yy - 360.0) / 360.0), 0.0, 1.0)
    water *= (1.0 - 0.18 * br_shade)[:, :, None]

    return np.clip(water, 0, 255)


def build_pebble_bed_texture(hardscape_img: Image.Image) -> np.ndarray:
    """提取纯粹河卵石做多角度铺贴 + 水波折射，用于四角假山旁浅滩池底。"""
    hs = np.asarray(hardscape_img.convert("RGB"), dtype=np.float32)
    hh, hw = hs.shape[:2]
    y0, y1 = int(hh * 0.74), int(hh * 0.91)
    x0, x1 = int(hw * 0.07), int(hw * 0.25)
    core = Image.fromarray(hs[y0:y1, x0:x1, :].astype(np.uint8), mode="RGB").resize((120, 90), Image.Resampling.LANCZOS)
    core_arr = np.asarray(core, dtype=np.float32)
    ch, cw = core_arr.shape[:2]
    cy, cx = np.mgrid[0:ch, 0:cw].astype(np.float32)
    el = np.clip(1.0 - (((cx - cw * 0.5) / (cw * 0.48)) ** 2 + ((cy - ch * 0.5) / (ch * 0.48)) ** 2), 0.0, 1.0)
    el = np.sqrt(el)
    patch_rgba = np.zeros((ch, cw, 4), dtype=np.uint8)
    patch_rgba[:, :, :3] = np.clip(core_arr, 0, 255).astype(np.uint8)
    patch_rgba[:, :, 3] = np.clip(el * 255.0, 0, 255).astype(np.uint8)
    patch_im = Image.fromarray(patch_rgba, mode="RGBA")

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
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    # 不再叠加固定的正弦折射扭曲（把水波折射晃动留给运行时实时活水波），仅保留水下柔焦与柔和斑驳
    soft_bed = gaussian_filter(bed, sigma=(1.8, 1.8, 0))
    mottle = 0.86 + 0.14 * np.sin(xx * 0.011 + 0.6) * np.cos(yy * 0.014 - 0.3)
    return np.clip(soft_bed * mottle[:, :, None], 0, 255)


def build_natural_corner_rockeries(
    suzhou_img: Image.Image, hardscape_img: Image.Image, planted_img: Image.Image
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """
    直接使用真实摄影石块自身的凹凸自然轮廓拼出四角假山（完全无几何圆弧截边）：
    返回 (rock_rgb, rock_alpha, solid_rock_bin, maple_fg_alpha)
    """
    sz_rgb = np.asarray(suzhou_img.resize((W, H), Image.Resampling.LANCZOS).convert("RGB"), dtype=np.float32)
    hs_rgba = extract_white_bg_rgba(hardscape_img)
    hw, hh = hs_rgba.size

    # 提取 3 种真实独立石块素材（均自带天然崎岖外轮廓）：
    # A. 灰青太湖石
    rock_gray = hs_rgba.crop((0, 0, int(hw * 0.33), int(hh * 0.50)))
    rg_arr = np.asarray(rock_gray, dtype=np.float32)
    rg_arr[:, :, :3] *= np.array([0.52, 0.57, 0.56])[None, None, :]
    ys, xs = np.where(rg_arr[:, :, 3] > 20)
    rock_gray_im = Image.fromarray(np.clip(rg_arr[ys.min():ys.max() + 1, xs.min():xs.max() + 1], 0, 255).astype(np.uint8), mode="RGBA")

    # B. 青苔河卵石堆
    rock_moss = hs_rgba.crop((0, int(hh * 0.50), int(hw * 0.33), hh))
    rm_arr = np.asarray(rock_moss, dtype=np.float32)
    rm_arr[:, :, :3] *= np.array([0.54, 0.62, 0.50])[None, None, :]
    ys2, xs2 = np.where(rm_arr[:, :, 3] > 20)
    rock_moss_im = Image.fromarray(np.clip(rm_arr[ys2.min():ys2.max() + 1, xs2.min():xs2.max() + 1], 0, 255).astype(np.uint8), mode="RGBA")

    # C. 原图左上角多孔太湖石+蕨类（紧扣原图太湖石自然边缘，只保留左上连通主块，绝不出现矩形切割线）
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    r_sz, g_sz, b_sz = sz_rgb[:, :, 0], sz_rgb[:, :, 1], sz_rgb[:, :, 2]
    lum_sz = 0.299 * r_sz + 0.587 * g_sz + 0.114 * b_sz

    in_ul = (xx < 305) & (yy < 285)
    ul_raw = in_ul & (
        (lum_sz > 86.0)
        | ((g_sz > b_sz + 14.0) & (g_sz > 46.0))
        | ((xx < 155) & (yy < 165) & (lum_sz > 52.0))
    )
    ul_closed = keep_corner_component(
        binary_fill_holes(binary_closing(ul_raw, structure=np.ones((9, 9), dtype=bool))),
        10, 10,
    )
    ul_alpha = np.clip(gaussian_filter(ul_closed.astype(np.float32), sigma=1.3), 0.0, 1.0)
    ul_alpha[ul_alpha < 0.08] = 0.0

    # D. 原图右上角真实苔石 + 青苔卵石贴片
    in_ur = (xx > 730) & (yy < 105)
    ur_raw = in_ur & ((lum_sz > 50.0) | ((g_sz > b_sz + 12.0) & (g_sz > 40.0)) | ((xx > 880) & (yy < 45)))
    ur_closed = keep_corner_component(
        binary_fill_holes(binary_closing(ur_raw, structure=np.ones((5, 5), dtype=bool))),
        10, W - 10,
    )
    ur_alpha = np.clip(gaussian_filter(ur_closed.astype(np.float32), sigma=1.3), 0.0, 1.0)
    ur_alpha[ur_alpha < 0.08] = 0.0

    # E. 原图右下角苔石尖 + 红枫枝叶
    in_br = (xx > 730) & (yy > 480)
    br_maple_raw = in_br & (r_sz > g_sz + 6.0) & (r_sz > 28.0)
    br_rock_raw = (xx > 770) & (yy > 575) & ((lum_sz > 44.0) | ((g_sz > b_sz + 10.0) & (g_sz > 36.0)) | ((xx > 880) & (yy > 660)))
    br_rock_closed = keep_corner_component(
        binary_fill_holes(binary_closing(br_rock_raw, structure=np.ones((7, 7), dtype=bool))),
        H - 10, W - 10,
    )
    br_rock_alpha = np.clip(gaussian_filter(br_rock_closed.astype(np.float32), sigma=1.3), 0.0, 1.0)
    br_maple_alpha = np.clip(gaussian_filter((br_maple_raw | br_rock_closed).astype(np.float32), sigma=1.2), 0.0, 1.0)
    br_maple_alpha[br_maple_alpha < 0.08] = 0.0

    # 用 RGBA 画布把左上、右上、左下、右下的真实天然假山自然叠合在一起
    canvas = Image.new("RGBA", (W, H), (0, 0, 0, 0))

    # 放入左上原生多孔太湖石
    ul_layer = np.zeros((H, W, 4), dtype=np.uint8)
    ul_layer[:, :, :3] = np.clip(sz_rgb, 0, 255).astype(np.uint8)
    ul_layer[:, :, 3] = np.clip(ul_alpha * 255.0, 0, 255).astype(np.uint8)
    canvas.alpha_composite(Image.fromarray(ul_layer, mode="RGBA"))

    # 放入右上原生苔石 + 一块青苔卵石扩展右上假山角（确保顶住右上角顶点）
    ur_layer = np.zeros((H, W, 4), dtype=np.uint8)
    ur_layer[:, :, :3] = np.clip(sz_rgb, 0, 255).astype(np.uint8)
    ur_layer[:, :, 3] = np.clip(ur_alpha * 255.0, 0, 255).astype(np.uint8)
    canvas.alpha_composite(Image.fromarray(ur_layer, mode="RGBA"))
    ur_moss = rock_moss_im.resize((175, 126), Image.Resampling.LANCZOS).rotate(14, expand=True, resample=Image.Resampling.BICUBIC)
    canvas.alpha_composite(ur_moss, (802, -26))
    ur_gray = rock_gray_im.resize((145, 118), Image.Resampling.LANCZOS).rotate(22, expand=True, resample=Image.Resampling.BICUBIC)
    canvas.alpha_composite(ur_gray, (846, -42))

    # 左下角：天然灰青太湖石 + 青苔卵石堆交叠构成左下假山（凹凸不平，绝无圆弧感！）
    bl_gray = rock_gray_im.resize((190, 165), Image.Resampling.LANCZOS).rotate(-22, expand=True, resample=Image.Resampling.BICUBIC)
    bl_moss = rock_moss_im.resize((165, 116), Image.Resampling.LANCZOS).rotate(18, expand=True, resample=Image.Resampling.BICUBIC)
    canvas.alpha_composite(bl_gray, (-42, 548))
    canvas.alpha_composite(bl_moss, (58, 622))

    # 右下角：仅固体苔石尖进 rock_canvas（红枫叶片单独保留在 fg_alpha）
    br_layer = np.zeros((H, W, 4), dtype=np.uint8)
    br_layer[:, :, :3] = np.clip(sz_rgb, 0, 255).astype(np.uint8)
    br_layer[:, :, 3] = np.clip(br_rock_alpha * 255.0, 0, 255).astype(np.uint8)
    canvas.alpha_composite(Image.fromarray(br_layer, mode="RGBA"))

    rock_rgba = np.asarray(canvas, dtype=np.float32)
    rock_rgb = rock_rgba[:, :, :3]
    rock_alpha = rock_rgba[:, :, 3] / 255.0
    solid_rock_bin = binary_fill_holes(rock_alpha > 0.42)

    return rock_rgb, rock_alpha, solid_rock_bin, br_maple_alpha


def main() -> None:
    suzhou_img = Image.open(RAW_KOI / "suzhou_pond_bg.jpg")
    hardscape_img = Image.open(RAW_REAL / "hardscape_sheet.jpg")
    planted_img = Image.open(RAW_REAL / "bg_planted_tank.jpg")

    print("1/4 Building natural 4-corner rockeries with real rock silhouettes...")
    rock_rgb, rock_alpha, solid_rock_bin, br_maple_alpha = build_natural_corner_rockeries(
        suzhou_img, hardscape_img, planted_img
    )
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    in_bounds = (xx >= 6.0) & (xx < W - 6.0) & (yy >= 6.0) & (yy < H - 6.0)
    water_nav_bin = (~solid_rock_bin) & in_bounds
    print(f"    Navigable water area ratio = {float(water_nav_bin.mean()) * 100:.1f}%")

    dist_from_rock = distance_transform_edt(~solid_rock_bin).astype(np.float32)

    print("2/4 Synthesizing expansive water surface + corner shallow pebble transition...")
    water_base = build_seamless_water_base(suzhou_img)
    pebbles = build_pebble_bed_texture(hardscape_img)

    depth_norm = np.clip(0.14 + 0.86 * (dist_from_rock / 100.0) ** 0.85, 0.0, 1.0)
    depth_norm = np.where(~solid_rock_bin, depth_norm, 0.0)
    pond_depth_u8 = np.clip(np.rint(depth_norm * 255.0), 0, 255).astype(np.uint8)

    shallow_vis = np.exp(-((dist_from_rock / 68.0) ** 1.55)) * 0.48
    pebble_tinted = pebbles * np.array([0.52, 0.66, 0.58], dtype=np.float32)[None, None, :]
    shallow_tint = np.array([18.0, 48.0, 46.0], dtype=np.float32)[None, None, :]
    water_toned = water_base * (1.0 - 0.35 * shallow_vis[:, :, None]) + shallow_tint * (0.35 * shallow_vis[:, :, None])
    water_with_bed = water_toned * (1.0 - shallow_vis[:, :, None]) + pebble_tinted * shallow_vis[:, :, None]

    # 假山入水线处极轻微立体投影（仅 6~8 px 贴紧岩脚）
    shore_ao = 1.0 - 0.42 * np.exp(-((dist_from_rock / 7.0) ** 1.5))
    water_final = water_with_bed * shore_ao[:, :, None]

    # 4x4 有序 Bayer 抖动（幅度 ±1.2）消除 RGB565 深潭大面积平滑渐变色带
    bayer4 = (np.array([
        [0, 8, 2, 10],
        [12, 4, 14, 6],
        [3, 11, 1, 9],
        [15, 7, 13, 5],
    ], dtype=np.float32) / 16.0 - 0.5) * 2.4
    bayer_tile = np.tile(bayer4, (H // 4 + 1, W // 4 + 1))[:H, :W]
    water_final = np.clip(water_final + bayer_tile[:, :, None], 0, 255)

    print("3/4 Compositing corner rockeries & overhanging maple branches onto pond...")
    bg_comp = water_final * (1.0 - rock_alpha[:, :, None]) + rock_rgb * rock_alpha[:, :, None]

    sz_full = np.asarray(suzhou_img.resize((W, H), Image.Resampling.LANCZOS).convert("RGB"), dtype=np.float32)
    bg_comp = bg_comp * (1.0 - br_maple_alpha[:, :, None]) + sz_full * br_maple_alpha[:, :, None]

    print("4/4 Generating pixel-aligned water_mask, fg_mask, and pond_depth...")
    water_nav_soft = gaussian_filter(water_nav_bin.astype(np.float32), sigma=1.1)
    water_mask_u8 = np.clip(np.rint(water_nav_soft * 255.0), 0, 255).astype(np.uint8)

    # 前景层：四角天然实体假山（整个假山都在角上面积很小，直接入 fg_mask 保证零漏边）+ 右下悬垂红枫枝叶
    fg_mask = np.maximum(rock_alpha, br_maple_alpha)
    fg_mask_u8 = np.clip(np.rint(fg_mask * 255.0), 0, 255).astype(np.uint8)
    fg_mask_u8[fg_mask_u8 < 12] = 0

    Image.fromarray(np.clip(bg_comp, 0, 255).astype(np.uint8), mode="RGB").save(RAW_KOI / "pond_bg_v3.png")
    Image.fromarray(water_mask_u8, mode="L").save(RAW_KOI / "pond_water_mask.png")
    Image.fromarray(fg_mask_u8, mode="L").save(RAW_KOI / "pond_fg_mask.png")
    Image.fromarray(pond_depth_u8, mode="L").save(RAW_KOI / "pond_depth.png")
    print(f"Done! Saved natural 4-corner pond assets to {RAW_KOI}")


if __name__ == "__main__":
    main()
