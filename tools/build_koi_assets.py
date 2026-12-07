#!/usr/bin/env python3
"""
构建中式俯视锦鲤池（Top-Down Chinese Koi Pond）写实素材与打包工具（v2：零白边精抠 + 开阔大池）。

核心抠图工艺直接对齐 tools/pack_realistic_assets.py（海水鱼零白边工艺）：
  1. 高清绿幕抠图后，对躯干边缘做 JPEG 振铃腐蚀 + 去绿溢；
  2. 缩放前后均执行 bleed_edge_colors（从可靠不透明内部像素向外回填半透明/透明 RGB），
     彻底杜绝在深墨潭水上出现白边/灰晕；
  3. 最终贴图执行 alpha-safe 3x3 局部锐化（sharpen_fish_details），保留细腻鳞光。
"""

from __future__ import annotations

import math
import struct
from collections import deque
from pathlib import Path
from typing import List, Tuple

import numpy as np
from PIL import Image, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
RAW_DIR = ROOT / "assets_koi" / "raw"
PREVIEW_DIR = ROOT / "assets_koi" / "preview"
OUT_PAK = ROOT / "spiffs_assets" / "koi_pond.pak"
OUT_PROFILES_H = ROOT / "main" / "koi" / "koi_generated_profiles.h"

TARGET_W = 320
TARGET_H = 240
KOI_W = 112
KOI_H = 36

FMT_RGB565 = 0
FMT_RGB565A8 = 1
FMT_A8 = 2


def rgb_to_rgb565(rgb: np.ndarray) -> np.ndarray:
    r = rgb[:, :, 0].astype(np.uint16)
    g = rgb[:, :, 1].astype(np.uint16)
    b = rgb[:, :, 2].astype(np.uint16)
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def encode_pond_background(rgb: np.ndarray, foreground_alpha: np.ndarray) -> bytes:
    """在屏幕分辨率下量化水域，避免深水渐变出现色带或规则网格。"""
    white = np.random.default_rng(565).standard_normal(rgb.shape[:2])
    # 抑制随机场的低频成分，再按秩转换为均匀的量化阈值。
    neighbors = (np.roll(white, 1, axis=0) + np.roll(white, -1, axis=0)
                 + np.roll(white, 1, axis=1) + np.roll(white, -1, axis=1))
    order = np.argsort((white - neighbors * 0.25).ravel(), kind="stable")
    threshold = np.empty(white.size, dtype=np.float32)
    threshold[order] = (np.arange(white.size, dtype=np.float32) + 0.5) / white.size

    levels = np.array([31, 63, 31], dtype=np.float32)
    scaled = rgb.astype(np.float32) * (levels / 255.0)
    threshold = threshold.reshape(white.shape)
    # 绿通道对亮度贡献较高，反向取阈值避免三通道同时跳阶而放大颗粒。
    quantized = (scaled + np.stack((threshold, 1.0 - threshold, threshold), axis=-1)).astype(np.uint16)
    water = (quantized[:, :, 0] << 11) | (quantized[:, :, 1] << 5) | quantized[:, :, 2]
    packed = np.where(foreground_alpha == 0, water, rgb_to_rgb565(rgb))
    return packed.astype("<u2").tobytes()


def bleed_edge_colors(rgba: np.ndarray, solid_thresh: int = 232, iters: int = 6) -> np.ndarray:
    """复用海水鱼核心工艺：用可靠不透明内部色向外回填半透明边缘与透明区 RGB，彻底消除白边与双线性采色污染。"""
    out = rgba.copy()
    rgb = out[:, :, :3].astype(np.float32)
    alpha = out[:, :, 3]
    valid = alpha >= solid_thresh
    if not np.any(valid):
        return out

    filled_rgb = np.where(valid[:, :, None], rgb, 0.0)
    filled_mask = valid.copy()
    h, w = alpha.shape
    for _ in range(iters):
        need = ~filled_mask
        if not np.any(need):
            break
        acc = np.zeros_like(filled_rgb)
        cnt = np.zeros((h, w), dtype=np.float32)
        p_rgb = np.pad(filled_rgb, ((1, 1), (1, 1), (0, 0)), mode="edge")
        p_msk = np.pad(filled_mask.astype(np.float32), ((1, 1), (1, 1)), mode="constant")
        for dy in range(3):
            for dx in range(3):
                if dy == 1 and dx == 1:
                    continue
                w_dir = 1.0 if (dy == 1 or dx == 1) else 0.7071
                m = p_msk[dy:dy + h, dx:dx + w] * w_dir
                acc += p_rgb[dy:dy + h, dx:dx + w] * m[:, :, None]
                cnt += m
        upd = need & (cnt > 0.0)
        if not np.any(upd):
            break
        filled_rgb[upd] = acc[upd] / cnt[upd, None]
        filled_mask[upd] = True

    replace = (~valid) & filled_mask
    out[:, :, :3][replace] = np.clip(np.rint(filled_rgb[replace]), 0, 255).astype(np.uint8)
    return out


def sharpen_fish_details(rgba: np.ndarray) -> np.ndarray:
    """复用海水鱼核心工艺：3x3 alpha-safe 细节锐化，仅增强实体内部鳞片与花纹，不触碰轮廓边缘。"""
    rgb = rgba[:, :, :3].astype(np.float32)
    alpha = rgba[:, :, 3].astype(np.float32) / 255.0
    height, width = alpha.shape
    luma = rgb @ np.array([0.2126, 0.7152, 0.7220 * 0.1], dtype=np.float32)
    luma = rgb @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)

    padded_luma = np.pad(luma * alpha, 1)
    padded_alpha = np.pad(alpha, 1)
    weighted_luma = np.zeros_like(luma)
    weight_sum = np.zeros_like(alpha)
    kernel = (1, 2, 1)
    for y, wy in enumerate(kernel):
        for x, wx in enumerate(kernel):
            region = np.s_[y:y + height, x:x + width]
            weighted_luma += (wy * wx) * padded_luma[region]
            weight_sum += (wy * wx) * padded_alpha[region]

    blurred = np.divide(weighted_luma, weight_sum, out=luma.copy(), where=weight_sum > 0)
    interior = np.clip((alpha - 0.86) / 0.14, 0.0, 1.0)
    detail = np.clip((luma - blurred) * 0.75, -20.0, 20.0) * interior
    sharpened = rgba.copy()
    sharpened[:, :, :3] = np.rint(np.clip(rgb + detail[:, :, None], 0, 255)).astype(np.uint8)
    return sharpened


def erode_alpha_mask(alpha_u8: np.ndarray, pixels: int = 2) -> np.ndarray:
    """用最小值滤波精确剥离高清 JPEG 绿幕外沿 1~2px 振铃杂边。"""
    if pixels <= 0:
        return alpha_u8
    img = Image.fromarray(alpha_u8, mode="L")
    for _ in range(pixels):
        img = img.filter(ImageFilter.MinFilter(3))
    return np.asarray(img, dtype=np.uint8)


def chroma_key_green_koi(img: Image.Image) -> np.ndarray:
    """
    高精度绿幕抠图（无反预乘提亮白边！直接以内部本色外扩替代边缘色）。
    """
    arr = np.asarray(img.convert("RGB"), dtype=np.float32)
    h, w, _ = arr.shape
    border = np.concatenate([
        arr[0, :, :], arr[-1, :, :], arr[:, 0, :], arr[:, -1, :]
    ], axis=0)
    bg = np.median(border, axis=0)

    r, g, b = arr[:, :, 0], arr[:, :, 1], arr[:, :, 2]
    max_rb = np.maximum(r, b)
    g_excess = g - max_rb
    bg_excess = float(bg[1] - max(bg[0], bg[2]))

    # 更紧致的阈值：把绿幕过渡区向内收紧，彻底切掉 JPEG 亮绿/灰白振铃
    lo = 6.0
    hi = max(46.0, bg_excess * 0.56)
    alpha = np.clip((hi - g_excess) / (hi - lo), 0.0, 1.0)
    alpha = np.where(alpha < 0.10, 0.0, alpha)
    alpha = np.where(alpha > 0.94, 1.0, alpha)

    # 先做去绿溢（绝不做激进反预乘提亮，避免产生白边！）
    out = arr.copy()
    spill = out[:, :, 1] > max_rb + 1.0
    out[:, :, 1] = np.where(spill, max_rb, out[:, :, 1])

    rgba = np.zeros((h, w, 4), dtype=np.uint8)
    rgba[:, :, :3] = np.clip(out, 0, 255).astype(np.uint8)
    rgba[:, :, 3] = np.clip(alpha * 255.0, 0, 255).astype(np.uint8)
    return rgba


def chroma_key_magenta(img: Image.Image) -> np.ndarray:
    arr = np.asarray(img.convert("RGB"), dtype=np.float32)
    h, w, _ = arr.shape
    border = np.concatenate([
        arr[0, :, :], arr[-1, :, :], arr[:, 0, :], arr[:, -1, :]
    ], axis=0)
    bg = np.median(border, axis=0)

    r, g, b = arr[:, :, 0], arr[:, :, 1], arr[:, :, 2]
    m_excess = np.minimum(r, b) - g
    bg_excess = float(min(bg[0], bg[2]) - bg[1])

    lo = 22.0
    hi = max(72.0, bg_excess * 0.45)
    alpha = np.clip((hi - m_excess) / (hi - lo), 0.0, 1.0)
    alpha = np.where(alpha < 0.12, 0.0, alpha)
    alpha = np.where(alpha > 0.94, 1.0, alpha)

    rgba = np.zeros((h, w, 4), dtype=np.uint8)
    rgba[:, :, :3] = np.clip(arr, 0, 255).astype(np.uint8)
    rgba[:, :, 3] = np.clip(alpha * 255.0, 0, 255).astype(np.uint8)
    return rgba


def split_horizontal_rows(rgba: np.ndarray, expected: int = 4) -> List[np.ndarray]:
    alpha = rgba[:, :, 3]
    row_sum = (alpha > 30).sum(axis=1)
    active = row_sum > 20
    segments: List[Tuple[int, int]] = []
    in_seg = False
    start = 0
    for y, val in enumerate(active):
        if val and not in_seg:
            in_seg = True
            start = y
        elif not val and in_seg:
            if y - start >= 30:
                segments.append((start, y))
            in_seg = False
    if in_seg and len(active) - start >= 30:
        segments.append((start, len(active)))

    assert len(segments) == expected, f"Expected {expected} koi rows, found {len(segments)}"
    crops = []
    for y0, y1 in segments:
        strip = rgba[max(0, y0 - 4):min(rgba.shape[0], y1 + 4), :, :]
        col_active = (strip[:, :, 3] > 30).sum(axis=0) > 3
        xs = np.where(col_active)[0]
        x0, x1 = max(0, int(xs[0]) - 4), min(rgba.shape[1], int(xs[-1]) + 5)
        crops.append(strip[:, x0:x1, :])
    return crops


def strip_baked_pectoral_fins(rgba: np.ndarray) -> np.ndarray:
    """
    抹除贴图自带的静态胸鳍/腹鳍突起（方案 A），使躯干肩部保持圆润流畅，
    全权交给程序独立胸鳍根据游动状态进行收起、张开刹车与左右交替划水。
    """
    from scipy.ndimage import gaussian_filter1d, maximum_filter1d, minimum_filter1d

    h, w = rgba.shape[:2]
    a = rgba[:, :, 3]
    yc = (h - 1) * 0.5  # 17.5 for 36px height
    top_hw = np.zeros(w, dtype=np.float32)
    bot_hw = np.zeros(w, dtype=np.float32)
    for x in range(w):
        ys = np.where(a[:, x] > 96)[0]
        if len(ys):
            top_hw[x] = max(0.0, yc - float(ys.min()))
            bot_hw[x] = max(0.0, float(ys.max()) - yc)

    sym_hw = 0.5 * (top_hw + bot_hw)
    opened = minimum_filter1d(sym_hw, size=15)
    env_hw = maximum_filter1d(opened, size=11)
    env_hw = gaussian_filter1d(env_hw, sigma=2.2)

    yy = np.arange(h, dtype=np.float32)
    dist_y = np.abs(yy - yc)
    out = rgba.copy()
    for x in range(44, 93):
        wt = 1.0
        if x < 49:
            wt = (x - 44) / 5.0
        elif x > 88:
            wt = (92 - x) / 4.0
        limit = float(env_hw[x]) + 0.40
        orig_lim = max(float(top_hw[x]), float(bot_hw[x]), limit)
        cur_limit = limit * wt + orig_lim * (1.0 - wt)
        clip_a = np.clip((cur_limit + 0.75 - dist_y) / 1.35, 0.0, 1.0)
        out[:, x, 3] = np.clip(out[:, x, 3].astype(np.float32) * clip_a, 0.0, 255.0).astype(np.uint8)

    return bleed_edge_colors(out, solid_thresh=200, iters=5)


def measure_koi_half_widths(rgba: np.ndarray, nodes: int = 16) -> List[float]:
    """按贴图 alpha 逐列测量 16 个渲染节点（从鼻尖 x=111 到尾梢 x=0）的网格半宽。"""
    h, w = rgba.shape[:2]
    a = rgba[:, :, 3] > 18
    yc = h * 0.5
    col_hw = np.zeros(w, dtype=np.float32)
    for x in range(w):
        ys = np.where(a[:, x])[0]
        if len(ys):
            col_hw[x] = max(abs(yc - float(ys.min())), abs(float(ys.max()) + 1.0 - yc))

    half_widths: List[float] = []
    for k in range(nodes):
        s = k / float(nodes - 1)  # 0=head(x=w-1), 1=tail(x=0)
        cx = (1.0 - s) * (w - 1)
        x0 = max(0, int(math.floor(cx - 3.8)))
        x1 = min(w, int(math.ceil(cx + 3.8)) + 1)
        hw = float(np.max(col_hw[x0:x1])) + 1.15
        hw = max(3.5, min(yc, hw))
        half_widths.append(round(hw, 2))
    return half_widths


def write_generated_profiles_header(profiles: List[Tuple[str, List[float]]], out_path: Path) -> None:
    lines = [
        "#pragma once",
        "",
        "// Auto-generated by tools/build_koi_assets.py — do not edit by hand.",
        "namespace koi {",
        "",
        "constexpr int kMeasuredProfileNodes = 16;",
        "",
        "constexpr float kSpeciesHalfV[8][kMeasuredProfileNodes] = {",
    ]
    for name, hws in profiles:
        vals = ", ".join(f"{v:.2f}f" for v in hws)
        lines.append(f"    {{{vals}}},  // {name}")
    lines.extend([
        "};",
        "",
        "}  // namespace koi",
        "",
    ])
    out_path.write_text("\n".join(lines), encoding="utf-8")


def normalize_koi_sprite(crop: np.ndarray, out_w: int = KOI_W, out_h: int = KOI_H) -> np.ndarray:
    """
    海水鱼级零白边标准化：
    1. 高清图先腐蚀 2px 剥掉 JPEG 绿幕外沿振铃（保留半透明尾鳍端轻柔过渡）；
    2. 执行 bleed_edge_colors 把鱼体本色外扩覆盖半透明与透明区；
    3. 预乘 LANCZOS 缩放到 112x36；
    4. 抹除贴图静态胸鳍 + bleed_edge_colors + alpha-safe 细节锐化！
    """
    work = crop.copy()
    h, w = work.shape[:2]

    # 对实体轮廓剥离 2px JPEG 压缩外沿，尾部末端 20% 仅剥离 1px 以保留飘逸尾尖
    a_orig = work[:, :, 3]
    a_erode2 = erode_alpha_mask(a_orig, pixels=2)
    a_erode1 = erode_alpha_mask(a_orig, pixels=1)
    tail_split = int(w * 0.22)
    a_clean = a_erode2.copy()
    a_clean[:, :tail_split] = a_erode1[:, :tail_split]
    work[:, :, 3] = a_clean

    # 缩放前先把实体内部真实色向外回填 8 像素，确保 Lanczos 滤波绝不混合任何绿幕/白边杂色
    work = bleed_edge_colors(work, solid_thresh=228, iters=8)

    # 计算精确躯干脊柱中线
    a = work[:, :, 3].astype(np.float32)
    ys = np.arange(h, dtype=np.float32)[:, None]
    body_mask = a[:, int(w * 0.25):int(w * 0.85)] > 200
    y_mid = float((ys * body_mask).sum() / body_mask.sum()) if body_mask.sum() > 50 else h * 0.5

    half_h = max(y_mid, h - y_mid) + 2.0
    pad_top = int(round(half_h - y_mid))
    pad_bot = int(round(half_h - (h - y_mid)))
    padded = np.zeros((h + pad_top + pad_bot, w, 4), dtype=np.uint8)
    padded[pad_top:pad_top + h, :, :] = work

    # 分别高质量缩放 RGB（已外扩无杂色）与 Alpha，避免预乘反除放大亮噪点！
    ph, pw = padded.shape[:2]
    scale = min((out_w - 4) / pw, (out_h - 4) / ph)
    nw = max(1, int(round(pw * scale)))
    nh = max(1, int(round(ph * scale)))

    rgb_res = np.asarray(
        Image.fromarray(padded[:, :, :3], mode="RGB").resize((nw, nh), Image.Resampling.LANCZOS),
        dtype=np.uint8,
    )
    a_res = np.array(
        Image.fromarray(padded[:, :, 3], mode="L").resize((nw, nh), Image.Resampling.LANCZOS),
        dtype=np.uint8,
        copy=True,
    )
    a_res[a_res < 12] = 0

    canvas = np.zeros((out_h, out_w, 4), dtype=np.uint8)
    ox = (out_w - nw) // 2
    oy = (out_h - nh) // 2
    canvas[oy:oy + nh, ox:ox + nw, :3] = rgb_res
    canvas[oy:oy + nh, ox:ox + nw, 3] = a_res

    # 缩放后再执行一轮 bleed_edge_colors + 抹除贴图胸鳍 + 内部鳞片锐化
    canvas = bleed_edge_colors(canvas, solid_thresh=215, iters=4)
    canvas = strip_baked_pectoral_fins(canvas)
    canvas = sharpen_fish_details(canvas)
    return canvas


def extract_botanical_grid(rgba: np.ndarray) -> List[Tuple[str, np.ndarray, int]]:
    h, w, _ = rgba.shape
    specs = [
        ("lotus_large", 0, 0, 38),
        ("lotus_medium", 0, 1, 32),
        ("lotus_small", 0, 2, 24),
        ("water_lily", 1, 0, 34),
        ("maple_large", 1, 1, 16),
        ("maple_small", 1, 2, 13),
    ]
    cell_h = h // 2
    cell_w = w // 3
    results = []
    for name, row, col, target_sz in specs:
        y0, y1 = row * cell_h, (row + 1) * cell_h
        x0, x1 = col * cell_w, (col + 1) * cell_w
        cell = rgba[y0:y1, x0:x1, :].copy()

        # 先剥离 2px 洋红 JPEG 外沿并只保留最大连通主叶/花朵，消除底边 1px 孤立杂点
        from scipy.ndimage import label as nd_label
        cell[:, :, 3] = erode_alpha_mask(cell[:, :, 3], pixels=2)
        lbl, num = nd_label(cell[:, :, 3] > 20)
        if num > 1:
            sizes = np.bincount(lbl.ravel())
            sizes[0] = 0
            keep_lbl = int(np.argmax(sizes))
            cell[:, :, 3] = np.where(lbl == keep_lbl, cell[:, :, 3], 0)
        cell = bleed_edge_colors(cell, solid_thresh=230, iters=6)

        mask = cell[:, :, 3] > 20
        ys, xs = np.where(mask)
        assert len(ys) > 20, f"Empty botanical cell {name}"
        crop = cell[max(0, ys.min() - 2):min(cell.shape[0], ys.max() + 3),
                    max(0, xs.min() - 2):min(cell.shape[1], xs.max() + 3), :]
        ch, cw = crop.shape[:2]
        scale = (target_sz - 2) / max(ch, cw)
        nw = max(1, int(round(cw * scale)))
        nh = max(1, int(round(ch * scale)))

        rgb_res = np.asarray(
            Image.fromarray(crop[:, :, :3], mode="RGB").resize((nw, nh), Image.Resampling.LANCZOS),
            dtype=np.float32,
        )
        a_res = np.array(
            Image.fromarray(crop[:, :, 3], mode="L").resize((nw, nh), Image.Resampling.LANCZOS),
            dtype=np.uint8,
            copy=True,
        )
        a_res[a_res < 16] = 0

        if name.startswith("lotus"):
            rgb_res *= np.array([0.80, 0.84, 0.80], dtype=np.float32)[None, None, :]
        elif name == "water_lily":
            g_dom = (rgb_res[:, :, 1] > rgb_res[:, :, 0] + 10.0) & (rgb_res[:, :, 1] > rgb_res[:, :, 2] + 10.0)
            rgb_res = np.where(g_dom[:, :, None], rgb_res * 0.82, rgb_res * 0.92)

        out = np.zeros((target_sz, target_sz, 4), dtype=np.uint8)
        ox = (target_sz - nw) // 2
        oy = (target_sz - nh) // 2
        out[oy:oy + nh, ox:ox + nw, :3] = np.clip(rgb_res, 0, 255).astype(np.uint8)
        out[oy:oy + nh, ox:ox + nw, 3] = a_res
        out = bleed_edge_colors(out, solid_thresh=215, iters=3)
        results.append((name, out, target_sz))
    return results


def build_pectoral_fin_sprite(w: int = 22, h: int = 14) -> np.ndarray:
    ss = 4
    sw, sh = w * ss, h * ss
    yy, xx = np.mgrid[0:sh, 0:sw].astype(np.float32)
    ox, oy = sw * 0.72, sh * 0.14
    dx = (ox - xx) / (sw * 0.68)
    dy = (yy - oy) / (sh * 0.80)

    r = np.hypot(dx * 0.85, dy * 1.05)
    ang = np.arctan2(dy, dx)

    ang_norm = (ang - 0.10) / 1.85
    in_sector = (ang_norm >= 0.0) & (ang_norm <= 1.0)
    sin_ang = np.maximum(0.0, np.sin(np.clip(ang_norm, 0.0, 1.0) * math.pi))
    max_r = 0.96 * (sin_ang ** 0.42) * (1.0 - 0.22 * np.clip(ang_norm, 0.0, 1.0))
    edge_soft = np.clip((max_r - r) / 0.16, 0.0, 1.0) * in_sector.astype(np.float32)
    root_soft = np.clip((r - 0.04) / 0.10, 0.0, 1.0)

    rays = 0.5 + 0.5 * np.cos(ang_norm * 9.0 * 2.0 * math.pi)
    ray_highlight = (rays ** 2.2) * np.clip(1.0 - r * 0.45, 0.25, 1.0)

    base_alpha = edge_soft * root_soft * (0.72 - 0.42 * np.clip(r / np.maximum(max_r, 0.05), 0.0, 1.0))
    alpha = np.clip(base_alpha + edge_soft * ray_highlight * 0.20, 0.0, 0.86)
    leading_bone = np.exp(-((ang_norm - 0.08) / 0.06) ** 2) * edge_soft * 0.28
    alpha = np.clip(alpha + leading_bone, 0.0, 0.90)

    lum = np.clip(212.0 + 34.0 * ray_highlight + 20.0 * leading_bone - 28.0 * r, 168.0, 250.0)
    rgba_hi = np.zeros((sh, sw, 4), dtype=np.uint8)
    rgba_hi[:, :, 0] = lum.astype(np.uint8)
    rgba_hi[:, :, 1] = np.clip(lum - 2.0, 0, 255).astype(np.uint8)
    rgba_hi[:, :, 2] = np.clip(lum - 6.0, 0, 255).astype(np.uint8)
    rgba_hi[:, :, 3] = np.clip(alpha * 255.0, 0, 255).astype(np.uint8)

    img = Image.fromarray(rgba_hi, mode="RGBA").resize((w, h), Image.Resampling.LANCZOS)
    return np.asarray(img, dtype=np.uint8)


def process_layered_pond(
    bg_path: Path, water_mask_path: Path, fg_mask_path: Path, depth_path: Path
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """
    处理像素级对齐的四张苏式园林鱼池分层素材：
    - 输出 320x240 背景 RGB (bg_u8) 与前景 RGBA (fg_rgba)；
    - 输出 160x120 有符号欧氏距离场 SDF (uint8: 128=岸线, 每 1 屏 px = 2.0)；
    - 输出 80x60 池底深度图 depth_mask (uint8: 0=极浅岸边, 255=池心深潭)。
    """
    from scipy.ndimage import distance_transform_edt

    bg_img = Image.open(bg_path).convert("RGB").resize((TARGET_W, TARGET_H), Image.Resampling.LANCZOS)
    bg_u8 = np.asarray(bg_img, dtype=np.uint8)

    fg_m = Image.open(fg_mask_path).convert("L").resize((TARGET_W, TARGET_H), Image.Resampling.LANCZOS)
    fg_alpha = np.asarray(fg_m, dtype=np.uint8).copy()
    fg_alpha[fg_alpha < 12] = 0
    fg_rgba = np.zeros((TARGET_H, TARGET_W, 4), dtype=np.uint8)
    fg_rgba[:, :, :3] = bg_u8
    fg_rgba[:, :, 3] = fg_alpha

    # 160x120（每格 2x2 屏幕像素）有符号欧氏距离场
    wm_160 = Image.open(water_mask_path).convert("L").resize((160, 120), Image.Resampling.BILINEAR)
    is_water = np.asarray(wm_160, dtype=np.uint8) >= 128
    # distance_transform_edt 计算格距，乘以 2.0 换算为 320x240 屏幕像素距离
    d_water_px = distance_transform_edt(is_water).astype(np.float32) * 2.0
    d_land_px = distance_transform_edt(~is_water).astype(np.float32) * 2.0
    sdf_px = d_water_px - d_land_px
    sdf_u8 = np.clip(np.rint(128.0 + sdf_px * 2.0), 0, 255).astype(np.uint8)

    # 80x60 池底深度图
    dm_80 = Image.open(depth_path).convert("L").resize((80, 60), Image.Resampling.BILINEAR)
    depth_u8 = np.asarray(dm_80, dtype=np.uint8)

    return bg_u8, fg_rgba, sdf_u8, depth_u8


def save_preview_composite(
    bg_rgb: np.ndarray,
    fg_rgba: np.ndarray,
    sdf_mask: np.ndarray,
    fin_rgba: np.ndarray,
    kois: List[Tuple[str, np.ndarray]],
    botanicals: List[Tuple[str, np.ndarray, int]],
) -> None:
    PREVIEW_DIR.mkdir(parents=True, exist_ok=True)

    # 每次构建都刷新 160x120 有符号距离场（用红色标出 128 岸线等值线）与胸鳍预览图
    sdf_vis = np.stack([sdf_mask, sdf_mask, sdf_mask], axis=-1).astype(np.uint8)
    shore_band = (sdf_mask >= 124) & (sdf_mask <= 132)
    sdf_vis[shore_band] = [255, 80, 60]
    Image.fromarray(sdf_vis, mode="RGB").save(PREVIEW_DIR / "water_mask_check.png")
    Image.fromarray(fin_rgba, mode="RGBA").save(PREVIEW_DIR / "pectoral_fin_check.png")

    # 8 品种放大 2 倍放在纯黑深水底上检验：任何 1px 白边或残余胸鳍都会无所遁形
    sheet = Image.new("RGB", (KOI_W * 4 + 40, KOI_H * 8 + 60), (8, 20, 24))
    for idx, (_, rgba) in enumerate(kois):
        col = idx // 4
        row = idx % 4
        im = Image.fromarray(rgba, mode="RGBA").resize((KOI_W * 2, KOI_H * 2), Image.Resampling.NEAREST)
        sheet.paste(im, (12 + col * (KOI_W * 2 + 16), 12 + row * (KOI_H * 2 + 12)), im)
    sheet.save(PREVIEW_DIR / "koi_8species_check.png")

    # 输出前景遮挡范围检验图（半透明蓝绿标出非前景覆盖区域）
    vis = bg_rgb.astype(np.float32).copy()
    a = (fg_rgba[:, :, 3:4].astype(np.float32) / 255.0)
    water_tint = np.array([15.0, 75.0, 115.0], dtype=np.float32)[None, None, :]
    vis = vis * a + (vis * 0.60 + water_tint * 0.40) * (1.0 - a)
    Image.fromarray(np.clip(vis, 0, 255).astype(np.uint8)).save(PREVIEW_DIR / "fg_mask_check.png")

    comp = Image.fromarray(bg_rgb, mode="RGB").convert("RGBA")
    # 绘入多条锦鲤（展示在方形开阔池及右上/左下荷花荷叶下游动效果）
    for k_idx, cx, cy, sc, deg in [
        (0, 152, 108, 0.58, -14),
        (4, 212, 148, 0.55, 168),
        (2, 74, 174, 0.53, 24),   # 左下荷叶湾附近
        (3, 236, 60, 0.54, -155), # 右上荷花湾荷叶下穿过
        (6, 178, 198, 0.50, 12),
        (7, 134, 152, 0.52, -8),
    ]:
        k_im = Image.fromarray(kois[k_idx][1], mode="RGBA")
        kw = int(round(k_im.width * sc))
        kh = int(round(k_im.height * sc))
        k_im = k_im.resize((kw, kh), Image.Resampling.LANCZOS).rotate(deg, expand=True, resample=Image.Resampling.BICUBIC)
        comp.alpha_composite(k_im, (cx - k_im.width // 2, cy - k_im.height // 2))

    # 绘入右上角与左下角假山旁的动态荷花与荷叶（位于鱼上层、假山前景下层）
    bot_map = {name: Image.fromarray(rgba, mode="RGBA") for name, rgba, _ in botanicals}
    for b_name, bx, by in [
        ("lotus_large", 232, 46),
        ("lotus_medium", 264, 66),
        ("water_lily", 252, 34),
        ("lotus_small", 206, 30),
        ("water_lily", 282, 92),
        ("lotus_medium", 78, 198),
        ("water_lily", 62, 178),
        ("lotus_small", 104, 214),
    ]:
        b_im = bot_map[b_name]
        comp.alpha_composite(b_im, (bx - b_im.width // 2, by - b_im.height // 2))

    comp.alpha_composite(Image.fromarray(fg_rgba, mode="RGBA"), (0, 0))
    comp.convert("RGB").save(PREVIEW_DIR / "pond_composite_preview.png")


def pack_koi_assets(entries: List[Tuple[int, int, int, int, bytes]], out_path: Path) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    header_size = 8
    entry_size = 16
    table_end = header_size + len(entries) * entry_size
    cur_offset = (table_end + 3) & ~3

    table_bytes = bytearray()
    payload_chunks = bytearray(cur_offset - table_end)

    for asset_id, w, h, fmt, data in entries:
        table_bytes += struct.pack("<HHHBBII", asset_id, w, h, fmt, 0, cur_offset, len(data))
        payload_chunks += data
        cur_offset += len(data)
        pad = (4 - (cur_offset & 3)) & 3
        if pad:
            payload_chunks += b"\x00" * pad
            cur_offset += pad

    header = struct.pack("<4sHH", b"KOIP", 2, len(entries))
    out_path.write_bytes(header + bytes(table_bytes) + bytes(payload_chunks))
    print(f"Packed {len(entries)} koi pond assets -> {out_path} ({out_path.stat().st_size / 1024:.1f} KB)")


def encode_rgba565a8(rgba: np.ndarray) -> bytes:
    rgb565 = rgb_to_rgb565(rgba[:, :, :3])
    alpha = rgba[:, :, 3]
    return rgb565.astype("<u2").tobytes() + alpha.astype(np.uint8).tobytes()


def main() -> None:
    print("1/4 Processing layered Suzhou garden pond (160x120 SDF + depth map)...")
    bg_rgb, fg_rgba, sdf_mask, depth_mask = process_layered_pond(
        RAW_DIR / "pond_bg_v3.png",
        RAW_DIR / "pond_water_mask.png",
        RAW_DIR / "pond_fg_mask.png",
        RAW_DIR / "pond_depth.png",
    )

    print("2/4 Extracting & zero-fringe normalizing 8 top-down koi species...")
    sheet1 = chroma_key_green_koi(Image.open(RAW_DIR / "koi_sheet_1.jpg"))
    sheet2 = chroma_key_green_koi(Image.open(RAW_DIR / "koi_sheet_2.jpg"))
    crops1 = split_horizontal_rows(sheet1, expected=4)
    crops2 = split_horizontal_rows(sheet2, expected=4)

    koi_names = [
        "kohaku", "sanke", "showa", "tancho",
        "yamabuki", "platinum", "asagi", "karasu",
    ]
    kois: List[Tuple[str, np.ndarray]] = []
    profiles: List[Tuple[str, List[float]]] = []
    for name, crop in zip(koi_names, crops1 + crops2):
        norm = normalize_koi_sprite(crop, KOI_W, KOI_H)
        hws = measure_koi_half_widths(norm, nodes=16)
        kois.append((name, norm))
        profiles.append((name, hws))
        print(f"    - {name}: raw={crop.shape[1]}x{crop.shape[0]} -> {KOI_W}x{KOI_H}, hw={hws}")

    write_generated_profiles_header(profiles, OUT_PROFILES_H)
    print(f"    Saved half-width profiles -> {OUT_PROFILES_H}")

    print("3/4 Extracting zero-fringe botanical sprites & pectoral fin...")
    bot_rgba = chroma_key_magenta(Image.open(RAW_DIR / "botanical_sheet.jpg"))
    botanicals = extract_botanical_grid(bot_rgba)
    fin_rgba = build_pectoral_fin_sprite(22, 14)

    save_preview_composite(bg_rgb, fg_rgba, sdf_mask, fin_rgba, kois, botanicals)
    print(f"    Saved previews -> {PREVIEW_DIR}")

    print("4/4 Packing spiffs_assets/koi_pond.pak ...")
    entries: List[Tuple[int, int, int, int, bytes]] = []
    entries.append((0, TARGET_W, TARGET_H, FMT_RGB565, encode_pond_background(bg_rgb, fg_rgba[:, :, 3])))
    entries.append((1, TARGET_W, TARGET_H, FMT_RGB565A8, encode_rgba565a8(fg_rgba)))
    entries.append((2, 160, 120, FMT_A8, sdf_mask.astype(np.uint8).tobytes()))
    for idx, (_, rgba) in enumerate(kois):
        entries.append((3 + idx, KOI_W, KOI_H, FMT_RGB565A8, encode_rgba565a8(rgba)))
    entries.append((11, 22, 14, FMT_RGB565A8, encode_rgba565a8(fin_rgba)))
    for idx, (_, rgba, sz) in enumerate(botanicals):
        entries.append((12 + idx, sz, sz, FMT_RGB565A8, encode_rgba565a8(rgba)))
    entries.append((18, 80, 60, FMT_A8, depth_mask.astype(np.uint8).tobytes()))

    pack_koi_assets(entries, OUT_PAK)


if __name__ == "__main__":
    main()
