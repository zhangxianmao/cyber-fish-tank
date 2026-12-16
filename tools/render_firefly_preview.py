#!/usr/bin/env python3
"""
《草间微光》写实萤火虫草地 — Mac 端光学仿真渲染与预览工具 (v2 精修版)

在 960x720 (3x 超采样) 构建低机位入夜写实草地三层结构：
  1. 远景：入夜不久的灰蓝天光 + 失焦远方树线（看得见但看不清）
  2. 中景：高低错落、自然弯垂的野生草地，草尖带微弱暮色余光（无串珠状噪点）
  3. 前景：独立分离的贴镜软焦草叶遮挡层 (RGBA 8-bit 软焦 Alpha)，一眼可辨三层景深

再降采样到 320x240，执行离线静态蓝噪声固定抖动转 RGB565（消色带且无棋盘网格感），输出：
  - assets_firefly/preview/01_bg_only_rgb565.png               (阶段① 纯底图 3x 像素清晰预览)
  - assets_firefly/preview/01_bg_only_320x240.png              (阶段① 原生 320x240 RGB565 图)
  - assets_firefly/preview/02_single_firefly_3blades_strip.png (阶段② 一虫穿三叶关键帧 + 5x 局部特写)
  - assets_firefly/preview/03_ten_second_sample.webp           (阶段② 10 秒核心样片 30FPS 动图)
  - assets_firefly/preview/03_ten_second_sample.gif            (阶段② 10 秒核心样片 15FPS 通用动图)
  - assets_firefly/preview/04_rgb565_dither_and_layers_qc.png  (RGB565 抖动对比 + 前景草遮挡层质检)
  - assets_firefly/preview/05_flock_moments_preview.png        (阶段③ 14 只虫随机瞬间三联预览)
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from pathlib import Path
from typing import List, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy.ndimage import gaussian_filter

ROOT = Path(__file__).resolve().parent.parent
OUT_RAW = ROOT / "assets_firefly" / "raw"
OUT_PREVIEW = ROOT / "assets_firefly" / "preview"

# 目标硬件分辨率 & 3x 渲染超采样分辨率
W, H = 320, 240
SCALE = 3
RW, RH = W * SCALE, H * SCALE


# ---------------------------------------------------------------------------
# 离线静态蓝噪声固定抖动矩阵 (320x240 固定不变，消 RGB565 暗部色带且无 Bayer 网格感)
# ---------------------------------------------------------------------------

def build_static_blue_noise_mask(h: int, w: int, seed: int = 20261208) -> np.ndarray:
    """生成零均值、[-0.5, 0.5] 均匀分布的静态高通蓝噪声掩膜（离线固定，不逐帧变化）。"""
    rng = np.random.default_rng(seed)
    white = rng.normal(0.0, 1.0, size=(h, w)).astype(np.float32)
    # 减去低频分量，保留自然细密的高频蓝噪声，避免大块斑驳和规则网格
    hp = white - gaussian_filter(white, sigma=1.35, mode="wrap")
    # 秩映射为均匀分布 [-0.5, 0.5]，保证量化误差完全无偏
    order = np.argsort(hp.ravel())
    ranks = np.empty_like(order, dtype=np.float32)
    ranks[order] = np.linspace(-0.5, 0.5, hp.size, dtype=np.float32)
    return ranks.reshape(h, w)


STATIC_DITHER_MASK = build_static_blue_noise_mask(H, W)


def quantize_rgb565_preview(rgb_float: np.ndarray, dither: bool = True, strength: float = 0.88) -> np.ndarray:
    """
    将 [H, W, 3] (0..255 float) 转为 RGB565 并还原为等效 8-bit 展示图。
    采用离线静态蓝噪声固定抖动：暗部草叶和天空渐变平滑无色带，也没有 Bayer 棋盘纹。
    """
    arr = rgb_float.astype(np.float32).copy()
    if dither:
        mask = STATIC_DITHER_MASK * strength
        # 三通道采用轻微循环位移的同一份静态蓝噪声，进一步打散亮度相关性
        m_r = mask
        m_g = np.roll(mask, shift=(17, 29), axis=(0, 1))
        m_b = np.roll(mask, shift=(41, 11), axis=(0, 1))
        arr[:, :, 0] += m_r * (255.0 / 31.0)
        arr[:, :, 1] += m_g * (255.0 / 63.0)
        arr[:, :, 2] += m_b * (255.0 / 31.0)

    arr = np.clip(arr, 0.0, 255.0)
    r5 = np.rint(arr[:, :, 0] * 31.0 / 255.0).astype(np.uint8)
    g6 = np.rint(arr[:, :, 1] * 63.0 / 255.0).astype(np.uint8)
    b5 = np.rint(arr[:, :, 2] * 31.0 / 255.0).astype(np.uint8)

    r8 = (r5 << 3) | (r5 >> 2)
    g8 = (g6 << 2) | (g6 >> 4)
    b8 = (b5 << 3) | (b5 >> 2)
    return np.stack([r8, g8, b8], axis=-1).astype(np.uint8)


def value_noise_1d(length: int, scale: float, seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    n_pts = max(4, int(length / scale) + 3)
    ctrl = rng.uniform(0.0, 1.0, size=n_pts)
    x = np.linspace(0.0, n_pts - 2, length, dtype=np.float32)
    idx = np.floor(x).astype(np.int32)
    t = x - idx
    s = t * t * (3.0 - 2.0 * t)
    return ctrl[idx] * (1.0 - s) + ctrl[idx + 1] * s


def smooth_noise_2d(h: int, w: int, sigma: float, seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    n = rng.normal(0.0, 1.0, size=(h, w)).astype(np.float32)
    f = gaussian_filter(n, sigma=sigma)
    std = float(np.std(f)) + 1e-6
    return f / std


# ---------------------------------------------------------------------------
# 草叶几何渲染（优雅自然弯弧、根到尖渐变、草尖朝天微弱暮色余光）
# ---------------------------------------------------------------------------

def sample_cubic_bezier(
    p0: Tuple[float, float],
    p1: Tuple[float, float],
    p2: Tuple[float, float],
    p3: Tuple[float, float],
    n: int,
) -> np.ndarray:
    t = np.linspace(0.0, 1.0, n, dtype=np.float32)[:, None]
    u = 1.0 - t
    return (
        (u ** 3) * np.array(p0, dtype=np.float32)
        + 3.0 * (u ** 2) * t * np.array(p1, dtype=np.float32)
        + 3.0 * u * (t ** 2) * np.array(p2, dtype=np.float32)
        + (t ** 3) * np.array(p3, dtype=np.float32)
    )


def draw_blade_rgba(
    img: Image.Image,
    p0: Tuple[float, float],
    p1: Tuple[float, float],
    p2: Tuple[float, float],
    p3: Tuple[float, float],
    base_width: float,
    tip_width: float,
    base_color: Tuple[int, int, int],
    tip_color: Tuple[int, int, int],
    rim_color: Tuple[int, int, int] | None = None,
    rim_strength: float = 0.0,
    segments: int = 18,
    alpha: int = 255,
) -> None:
    """绘制自然弯曲锥形野草叶，支持拱弧下垂与草尖暮色天光余光。"""
    pts = sample_cubic_bezier(p0, p1, p2, p3, segments + 1)
    draw = ImageDraw.Draw(img, "RGBA")

    tangents = np.zeros_like(pts)
    tangents[0] = pts[1] - pts[0]
    tangents[-1] = pts[-1] - pts[-2]
    tangents[1:-1] = pts[2:] - pts[:-2]
    norms = np.linalg.norm(tangents, axis=1, keepdims=True) + 1e-6
    tangents /= norms
    normals = np.stack([-tangents[:, 1], tangents[:, 0]], axis=1)

    t_vals = np.linspace(0.0, 1.0, segments + 1, dtype=np.float32)
    # 中段略饱满，向叶尖平滑收细
    widths = base_width * ((1.0 - t_vals) ** 0.78) + tip_width * (t_vals ** 0.78)
    widths[-1] = max(0.35, tip_width * 0.4)

    left_edge = pts + normals * (widths[:, None] * 0.5)
    right_edge = pts - normals * (widths[:, None] * 0.5)

    for i in range(segments):
        tm = (t_vals[i] + t_vals[i + 1]) * 0.5
        tip_mix = tm ** 1.28
        r = int(np.clip(base_color[0] * (1.0 - tip_mix) + tip_color[0] * tip_mix, 0, 255))
        g = int(np.clip(base_color[1] * (1.0 - tip_mix) + tip_color[1] * tip_mix, 0, 255))
        b = int(np.clip(base_color[2] * (1.0 - tip_mix) + tip_color[2] * tip_mix, 0, 255))

        poly = [
            (float(left_edge[i, 0]), float(left_edge[i, 1])),
            (float(left_edge[i + 1, 0]), float(left_edge[i + 1, 1])),
            (float(right_edge[i + 1, 0]), float(right_edge[i + 1, 1])),
            (float(right_edge[i, 0]), float(right_edge[i, 1])),
        ]
        draw.polygon(poly, fill=(r, g, b, alpha))

        # 仅当草叶表面朝向天空（y 法线偏上）且位于草中上段时，反射微弱灰蓝天光
        if rim_color is not None and rim_strength > 0.0 and tm > 0.30:
            upper_edge = left_edge if normals[i, 1] < 0 else right_edge
            # 越接近水平弯垂的草弧，顶面越容易承接天空漫反射余光
            up_factor = float(np.clip(abs(normals[i, 1]) * 0.85 + 0.25, 0.25, 1.0))
            rim_a = int(np.clip(alpha * rim_strength * up_factor * ((tm - 0.30) / 0.70) ** 1.05, 0, 255))
            if rim_a > 5:
                draw.line(
                    [
                        (float(upper_edge[i, 0]), float(upper_edge[i, 1])),
                        (float(upper_edge[i + 1, 0]), float(upper_edge[i + 1, 1])),
                    ],
                    fill=(rim_color[0], rim_color[1], rim_color[2], rim_a),
                    width=max(1, int(round(widths[i] * 0.22))),
                )


def draw_wispy_plume(
    img: Image.Image,
    p0: Tuple[float, float],
    p1: Tuple[float, float],
    p2: Tuple[float, float],
    p3: Tuple[float, float],
    stem_col: Tuple[int, int, int],
    tip_col: Tuple[int, int, int],
    rng: np.random.Generator,
    scale: float = 1.0,
) -> None:
    """绘制自然纤细的野草羽状细芒（细丝而非圆珠点），模拟真实乡野芒草/狗尾草。"""
    pts = sample_cubic_bezier(p0, p1, p2, p3, 20)
    draw = ImageDraw.Draw(img, "RGBA")
    for i in range(len(pts) - 1):
        draw.line(
            [(float(pts[i, 0]), float(pts[i, 1])), (float(pts[i + 1, 0]), float(pts[i + 1, 1]))],
            fill=(*stem_col, 210),
            width=max(1, int(round(1.4 * scale))),
        )
    # 顶部 30% 发出极细斜向小芒丝
    for i in range(13, len(pts) - 1):
        x, y = float(pts[i, 0]), float(pts[i, 1])
        tx = float(pts[i + 1, 0] - pts[i, 0])
        ty = float(pts[i + 1, 1] - pts[i, 1])
        t_len = math.hypot(tx, ty) + 1e-5
        tx, ty = tx / t_len, ty / t_len
        t = (i - 13) / 6.0
        for side in (-1.0, 1.0):
            ang = math.atan2(ty, tx) + side * float(rng.uniform(0.28, 0.58))
            flen = (1.0 - 0.5 * t) * float(rng.uniform(7.0, 13.0)) * scale
            ex = x + math.cos(ang) * flen
            ey = y + math.sin(ang) * flen
            draw.line([(x, y), (ex, ey)], fill=(*tip_col, int(rng.integers(110, 175))), width=1)


# ---------------------------------------------------------------------------
# 1. 构建入夜不久的写实草地底图 (远景天空 + 失焦树线 + 错落中景草地)
# ---------------------------------------------------------------------------

def build_background_hr() -> np.ndarray:
    """在 960x720 构建没有虫也像真实固定夜摄相机的入夜草地底图 (float32, 0..255)。"""
    yy, xx = np.mgrid[0:RH, 0:RW].astype(np.float32)
    nx = xx / RW
    ny = yy / RH
    nx_1d = np.linspace(0.0, 1.0, RW, dtype=np.float32)

    # --- 层 1A: 入夜不久的灰蓝天空（比首版略微清透一点，让远树线轮廓清晰可读） ---
    # 顶部暗灰蓝 (20, 31, 50) -> 地平线柔和暮色灰蓝 (52, 69, 90)
    sky_t = np.clip((ny / 0.45) ** 1.12, 0.0, 1.0)
    # 偏右中地平线留极淡的入夜余晖亮度（不带浮夸晚霞橘红，纯粹灰蓝明度过渡）
    horiz_glow = 1.0 + 0.11 * np.exp(-(((nx - 0.68) / 0.42) ** 2))
    sky_r = (19.0 + (48.0 - 19.0) * sky_t) * horiz_glow
    sky_g = (30.0 + (65.0 - 30.0) * sky_t) * horiz_glow
    sky_b = (49.0 + (88.0 - 49.0) * sky_t) * horiz_glow

    # 极淡、低对比的高空薄暮雾层纹理
    cloud_n = smooth_noise_2d(RH, RW, sigma=42.0, seed=101)
    cloud_w = np.clip(1.0 - ny / 0.44, 0.0, 1.0) * 2.1
    sky = np.stack(
        [
            sky_r + cloud_n * cloud_w * 0.7,
            sky_g + cloud_n * cloud_w * 0.85,
            sky_b + cloud_n * cloud_w * 1.1,
        ],
        axis=-1,
    )

    # --- 层 1B: 远景失焦树线（左高、中右微低透气、右侧再微起，看得见但看不清） ---
    macro_slope = 0.365 - 0.052 * np.cos(nx_1d * math.pi * 1.08) + 0.030 * np.sin(nx_1d * math.pi * 1.95)
    canopy_low = value_noise_1d(RW, scale=110.0, seed=205) * 0.072
    canopy_mid = value_noise_1d(RW, scale=38.0, seed=206) * 0.034
    canopy_hi = value_noise_1d(RW, scale=14.0, seed=207) * 0.015
    treeline_y = (macro_slope - canopy_low - canopy_mid - canopy_hi) * RH

    # 更远处隐约一层淡雾远林
    far_ridge_y = treeline_y - (15.0 + value_noise_1d(RW, scale=160.0, seed=209) * 20.0)
    far_ridge_mask = np.clip((yy - far_ridge_y[None, :]) / 12.0, 0.0, 1.0)
    far_ridge_mask = gaussian_filter(far_ridge_mask, sigma=5.2)
    far_ridge_col = np.array([30.0, 42.0, 58.0], dtype=np.float32)
    canvas = sky * (1.0 - far_ridge_mask[:, :, None] * 0.55) + far_ridge_col[None, None, :] * (
        far_ridge_mask[:, :, None] * 0.55
    )

    # 主远景失焦树线（比天空明显压暗，保持灰青树影质感 + 真实镜头散景失焦）
    tree_mask = (yy >= treeline_y[None, :]).astype(np.float32)
    foliage_tex = smooth_noise_2d(RH, RW, sigma=5.0, seed=215)
    edge_band = np.exp(-(((yy - treeline_y[None, :]) / 10.0) ** 2))
    tree_mask = np.clip(tree_mask + edge_band * foliage_tex * 0.26, 0.0, 1.0)
    tree_mask = gaussian_filter(tree_mask, sigma=4.4)

    tree_depth = np.clip((yy - treeline_y[None, :]) / 110.0, 0.0, 1.0)
    tree_tex = smooth_noise_2d(RH, RW, sigma=13.0, seed=220)
    tree_col = np.zeros((RH, RW, 3), dtype=np.float32)
    tree_col[:, :, 0] = 19.0 - 5.5 * tree_depth + tree_tex * 2.0
    tree_col[:, :, 1] = 28.0 - 7.5 * tree_depth + tree_tex * 2.5
    tree_col[:, :, 2] = 38.0 - 11.5 * tree_depth + tree_tex * 2.8

    canvas = canvas * (1.0 - tree_mask[:, :, None]) + tree_col * tree_mask[:, :, None]

    # --- 层 1C: 远草坡 + 林脚微薄暮气（拉开远树与中景草地距离） ---
    meadow_horizon = (0.470 + 0.022 * np.sin(nx_1d * math.pi * 1.45 - 0.3) + 0.010 * value_noise_1d(RW, 140.0, 301)) * RH
    mist_band = np.exp(-(((yy - meadow_horizon[None, :]) / 34.0) ** 2)) * 0.24
    mist_col = np.array([34.0, 48.0, 61.0], dtype=np.float32)
    canvas = canvas * (1.0 - mist_band[:, :, None]) + mist_col[None, None, :] * mist_band[:, :, None]

    ground_mask = np.clip((yy - meadow_horizon[None, :]) / 22.0, 0.0, 1.0)
    ground_mask = gaussian_filter(ground_mask, sigma=3.2)
    g_depth = np.clip((yy - meadow_horizon[None, :]) / (RH - meadow_horizon[None, :] + 1.0), 0.0, 1.0)
    g_macro = smooth_noise_2d(RH, RW, sigma=26.0, seed=310)
    g_fine = smooth_noise_2d(RH, RW, sigma=6.5, seed=311)

    ground_col = np.zeros((RH, RW, 3), dtype=np.float32)
    ground_col[:, :, 0] = 18.0 - 7.5 * (g_depth ** 0.85) + g_macro * 2.6 + g_fine * 1.4
    ground_col[:, :, 1] = 30.0 - 12.0 * (g_depth ** 0.85) + g_macro * 3.8 + g_fine * 2.1
    ground_col[:, :, 2] = 32.0 - 16.5 * (g_depth ** 0.85) + g_macro * 2.8 + g_fine * 1.5

    # 右侧中深处微微留出柔和草坡开阔感（呼应十秒样片后半段右侧远光）
    right_pocket = np.exp(-(((nx - 0.74) / 0.17) ** 2 + ((ny - 0.56) / 0.14) ** 2))
    ground_col[:, :, 0] += right_pocket * 3.0
    ground_col[:, :, 1] += right_pocket * 4.5
    ground_col[:, :, 2] += right_pocket * 5.0

    canvas = canvas * (1.0 - ground_mask[:, :, None]) + ground_col * ground_mask[:, :, None]

    # --- 层 2: 分 4 个景深子层渲染错落自然的野生草地（自然弯垂、高低起伏、打破齐平草墙） ---
    rng = np.random.default_rng(202612)

    # 水平方向自然起伏包络：左侧与左中草丛稍丰茂，中右偏低露出远坡与树线，最右再微高
    def meadow_height_envelope(x_norm: float) -> float:
        env = 0.92 + 0.20 * math.exp(-(((x_norm - 0.18) / 0.22) ** 2))
        env -= 0.28 * math.exp(-(((x_norm - 0.69) / 0.20) ** 2))
        env += 0.14 * math.exp(-(((x_norm - 0.95) / 0.14) ** 2))
        return float(np.clip(env, 0.58, 1.18))

    depth_layers = [
        # (名称, 数量, y基线范围, 高度范围, 宽范围, 模糊sigma, 根色, 尖色, 余光色, 余光强度, 细芒概率)
        (
            "far_grass",
            250,
            (0.51, 0.65),
            (42, 96),
            (2.2, 4.2),
            2.3,
            (15, 26, 29),
            (31, 47, 54),
            (54, 72, 86),
            0.28,
            0.03,
        ),
        (
            "mid_back_grass",
            280,
            (0.62, 0.80),
            (68, 152),
            (3.0, 5.8),
            1.1,
            (12, 23, 22),
            (29, 48, 46),
            (58, 78, 88),
            0.40,
            0.05,
        ),
        (
            "mid_focus_grass",
            270,
            (0.75, 0.98),
            (95, 225),
            (3.8, 7.4),
            0.42,
            (10, 20, 17),
            (28, 49, 42),
            (64, 86, 94),
            0.54,
            0.05,
        ),
        (
            "near_mid_grass",
            145,
            (0.92, 1.08),
            (105, 235),
            (4.5, 8.2),
            0.90,
            (9, 17, 14),
            (23, 40, 33),
            (52, 70, 78),
            0.38,
            0.02,
        ),
    ]

    for (
        _name,
        count,
        y_range,
        h_range,
        w_range,
        blur_sigma,
        base_c,
        tip_c,
        rim_c,
        rim_str,
        plume_prob,
    ) in depth_layers:
        layer_img = Image.new("RGBA", (RW, RH), (0, 0, 0, 0))
        n_clumps = max(12, count // 13)
        clump_xs = rng.uniform(-0.04, 1.04, size=n_clumps) * RW
        clump_ys = rng.uniform(y_range[0], y_range[1], size=n_clumps) * RH

        for _ in range(count):
            if rng.random() < 0.74:
                cid = int(rng.integers(0, n_clumps))
                x0 = float(clump_xs[cid] + rng.normal(0.0, 28.0))
                y0 = float(clump_ys[cid] + rng.normal(0.0, 15.0))
            else:
                x0 = float(rng.uniform(-20.0, RW + 20.0))
                y0 = float(rng.uniform(y_range[0] * RH, y_range[1] * RH))

            h_env = meadow_height_envelope(x0 / RW)
            blade_h = float(rng.uniform(h_range[0], h_range[1]) * h_env)

            # 更丰富的自然姿态：约 35% 草叶明显拱弧弯垂，打破垂直线条整齐感
            dir_sign = 1.0 if rng.random() < 0.62 else -1.0
            if rng.random() < 0.38:
                # 优雅弯垂长草
                lean = dir_sign * blade_h * float(rng.uniform(0.38, 0.78))
                p0 = (x0, y0)
                p1 = (x0 + lean * 0.16, y0 - blade_h * 0.56)
                p2 = (x0 + lean * 0.62, y0 - blade_h * 1.02)
                p3 = (x0 + lean, y0 - blade_h * float(rng.uniform(0.76, 0.94)))
            else:
                # 自然微弯斜伸野草
                lean = dir_sign * blade_h * float(rng.uniform(0.08, 0.36))
                p0 = (x0, y0)
                p1 = (x0 + lean * 0.22, y0 - blade_h * 0.38)
                p2 = (x0 + lean * 0.64, y0 - blade_h * 0.74)
                p3 = (x0 + lean, y0 - blade_h)

            bw = float(rng.uniform(w_range[0], w_range[1]))
            tw = bw * float(rng.uniform(0.09, 0.20))

            dry_shift = rng.uniform(-1.0, 1.0)
            tone_j = rng.uniform(0.84, 1.20)
            bc = (
                int(np.clip((base_c[0] + dry_shift * 3.0) * tone_j, 4, 255)),
                int(np.clip((base_c[1] + dry_shift * 1.5) * tone_j, 6, 255)),
                int(np.clip((base_c[2] - dry_shift * 2.0) * tone_j, 5, 255)),
            )
            tc = (
                int(np.clip((tip_c[0] + dry_shift * 4.5) * tone_j, 8, 255)),
                int(np.clip((tip_c[1] + dry_shift * 2.5) * tone_j, 12, 255)),
                int(np.clip((tip_c[2] - dry_shift * 2.5) * tone_j, 10, 255)),
            )

            draw_blade_rgba(
                layer_img,
                p0,
                p1,
                p2,
                p3,
                base_width=bw,
                tip_width=tw,
                base_color=bc,
                tip_color=tc,
                rim_color=rim_c,
                rim_strength=rim_str * float(rng.uniform(0.55, 1.15)),
                segments=14,
                alpha=248,
            )

            if rng.random() < plume_prob and blade_h > 92.0:
                sp_col = (
                    int(np.clip(tc[0] + 12, 0, 255)),
                    int(np.clip(tc[1] + 14, 0, 255)),
                    int(np.clip(tc[2] + 12, 0, 255)),
                )
                draw_wispy_plume(
                    layer_img,
                    p0,
                    p1,
                    p2,
                    p3,
                    stem_col=bc,
                    tip_col=sp_col,
                    rng=rng,
                    scale=max(0.65, bw / 5.5),
                )

        arr = np.asarray(layer_img, dtype=np.float32)
        a = arr[:, :, 3:4] / 255.0
        rgb_pm = arr[:, :, :3] * a
        if blur_sigma > 0.05:
            rgb_pm = gaussian_filter(rgb_pm, sigma=(blur_sigma, blur_sigma, 0.0))
            a = gaussian_filter(a, sigma=(blur_sigma, blur_sigma, 0.0))
        a = np.clip(a, 0.0, 1.0)
        canvas = canvas * (1.0 - a) + rgb_pm

    # 极轻微的自然镜头暗角 + 静帧暗部微单传感器质感
    vx = (nx - 0.5) * 2.0
    vy = (ny - 0.5) * 2.0
    vignette = 1.0 - 0.13 * np.clip(vx * vx * 0.65 + vy * vy * 0.85, 0.0, 1.5)
    canvas *= vignette[:, :, None]

    grain = np.random.default_rng(777).normal(0.0, 1.25, size=(RH, RW, 1)).astype(np.float32)
    canvas += grain

    return np.clip(canvas, 0.0, 255.0)


# ---------------------------------------------------------------------------
# 2. 构建独立前景软焦草叶遮挡层 (三片核心近景遮挡叶清晰可辨、柔焦真实)
# ---------------------------------------------------------------------------

def build_foreground_grass_hr() -> np.ndarray:
    """
    独立构建前景软焦草叶遮挡层，返回 [RH, RW, 4] float32 (RGB 0..255, A 0..1)。
    三片核心近景草叶位于左下方至中左 (x≈48..162, y≈86..240)，自然宽弧软焦，
    与中景拉开明暗与焦平面层级，虫从背面飞过时光核被草叶实打实截断。
    """
    mid_near_img = Image.new("RGBA", (RW, RH), (0, 0, 0, 0))
    very_near_img = Image.new("RGBA", (RW, RH), (0, 0, 0, 0))

    # --- 核心三片前景软焦遮挡草叶 ---
    # 叶片 1（左下方草尖参照：优雅向右上微弯，第 1 次闪光在它右侧草尖旁亮起）
    draw_blade_rgba(
        mid_near_img,
        p0=(50 * SCALE, 248 * SCALE),
        p1=(54 * SCALE, 206 * SCALE),
        p2=(62 * SCALE, 166 * SCALE),
        p3=(74 * SCALE, 128 * SCALE),
        base_width=10.5 * SCALE,
        tip_width=1.2 * SCALE,
        base_color=(6, 12, 11),
        tip_color=(14, 24, 22),
        rim_color=(42, 58, 68),
        rim_strength=0.45,
        segments=22,
        alpha=255,
    )

    # 叶片 2（核心主遮挡宽草叶：贴镜失焦，第 2 次闪光正中穿过它背面被截断！）
    # 在 y≈143 高度时，草叶中心大约在 x≈115，宽度约 8.5px (320px 尺度)，刚好能正面截断光核！
    draw_blade_rgba(
        very_near_img,
        p0=(95 * SCALE, 248 * SCALE),
        p1=(102 * SCALE, 198 * SCALE),
        p2=(116 * SCALE, 142 * SCALE),
        p3=(136 * SCALE, 88 * SCALE),
        base_width=15.0 * SCALE,
        tip_width=1.6 * SCALE,
        base_color=(5, 10, 10),
        tip_color=(11, 19, 18),
        rim_color=(36, 52, 62),
        rim_strength=0.38,
        segments=24,
        alpha=255,
    )

    # 叶片 3（中偏左第三片柔和反向弯草叶：与叶片 2 形成自然交叉呼吸感）
    draw_blade_rgba(
        mid_near_img,
        p0=(154 * SCALE, 248 * SCALE),
        p1=(149 * SCALE, 196 * SCALE),
        p2=(142 * SCALE, 146 * SCALE),
        p3=(129 * SCALE, 104 * SCALE),
        base_width=11.0 * SCALE,
        tip_width=1.2 * SCALE,
        base_color=(6, 12, 11),
        tip_color=(14, 25, 22),
        rim_color=(42, 60, 68),
        rim_strength=0.42,
        segments=22,
        alpha=255,
    )

    # --- 左右底角辅助前景软焦草（不遮挡右侧深处观察窗 x≈210..265） ---
    aux_mid_near = [
        ((14, 248), (20, 210), (30, 174), (45, 142), 9.5, 1.1),
        ((34, 248), (30, 212), (23, 182), (12, 154), 7.8, 1.0),
        ((178, 248), (183, 218), (190, 192), (200, 168), 7.5, 0.9),
        ((274, 248), (268, 206), (260, 168), (249, 134), 9.2, 1.1),
        ((296, 248), (302, 202), (309, 160), (318, 122), 10.2, 1.2),
    ]
    for p0, p1, p2, p3, bw, tw in aux_mid_near:
        draw_blade_rgba(
            mid_near_img,
            (p0[0] * SCALE, p0[1] * SCALE),
            (p1[0] * SCALE, p1[1] * SCALE),
            (p2[0] * SCALE, p2[1] * SCALE),
            (p3[0] * SCALE, p3[1] * SCALE),
            base_width=bw * SCALE,
            tip_width=tw * SCALE,
            base_color=(6, 11, 10),
            tip_color=(14, 24, 21),
            rim_color=(38, 54, 62),
            rim_strength=0.35,
            segments=18,
            alpha=255,
        )

    aux_very_near = [
        ((-6, 248), (4, 196), (17, 148), (34, 108), 15.0, 1.6),
        ((304, 248), (294, 196), (282, 148), (267, 108), 13.8, 1.5),
    ]
    for p0, p1, p2, p3, bw, tw in aux_very_near:
        draw_blade_rgba(
            very_near_img,
            (p0[0] * SCALE, p0[1] * SCALE),
            (p1[0] * SCALE, p1[1] * SCALE),
            (p2[0] * SCALE, p2[1] * SCALE),
            (p3[0] * SCALE, p3[1] * SCALE),
            base_width=bw * SCALE,
            tip_width=tw * SCALE,
            base_color=(4, 9, 9),
            tip_color=(10, 18, 17),
            rim_color=(30, 44, 52),
            rim_strength=0.28,
            segments=20,
            alpha=255,
        )

    def blur_premul(img: Image.Image, sigma: float) -> Tuple[np.ndarray, np.ndarray]:
        arr = np.asarray(img, dtype=np.float32)
        a = arr[:, :, 3:4] / 255.0
        rgb_pm = arr[:, :, :3] * a
        rgb_pm = gaussian_filter(rgb_pm, sigma=(sigma, sigma, 0.0))
        a = gaussian_filter(a, sigma=(sigma, sigma, 0.0))
        return rgb_pm, np.clip(a, 0.0, 1.0)

    rgb1, a1 = blur_premul(mid_near_img, sigma=3.0)
    rgb2, a2 = blur_premul(very_near_img, sigma=5.2)

    rgb_out_pm = rgb1 * (1.0 - a2) + rgb2
    a_out = np.clip(a1 * (1.0 - a2) + a2, 0.0, 1.0)
    rgb_straight = np.where(a_out > 1e-4, rgb_out_pm / np.maximum(a_out, 1e-4), 0.0)
    return np.concatenate([np.clip(rgb_straight, 0.0, 255.0), a_out], axis=-1)


def downsample_bg_and_fg(bg_hr: np.ndarray, fg_hr: np.ndarray) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    bg_img = Image.fromarray(np.clip(bg_hr, 0, 255).astype(np.uint8), mode="RGB")
    bg_320 = np.asarray(bg_img.resize((W, H), Image.Resampling.LANCZOS), dtype=np.float32)

    fg_a = fg_hr[:, :, 3:4]
    fg_pm = fg_hr[:, :, :3] * fg_a
    fg_pm_320 = fg_pm.reshape(H, SCALE, W, SCALE, 3).mean(axis=(1, 3))
    fg_a_320 = fg_a.reshape(H, SCALE, W, SCALE, 1).mean(axis=(1, 3))
    return bg_320, fg_pm_320, np.clip(fg_a_320, 0.0, 1.0)


# ---------------------------------------------------------------------------
# 3. 写实萤火虫光核模型 & 生物闪光节律
# ---------------------------------------------------------------------------

def flash_envelope(dt_since_start: float, rise: float = 0.085, hold: float = 0.045, decay: float = 0.30) -> float:
    if dt_since_start < 0.0:
        return 0.0
    if dt_since_start < rise:
        u = dt_since_start / rise
        return float(u * u * (3.0 - 2.0 * u))
    dt1 = dt_since_start - rise
    if dt1 < hold:
        return 1.0
    dt2 = dt1 - hold
    val = math.exp(-dt2 / (decay * 0.42))
    return float(val) if val > 0.012 else 0.0


def render_firefly_glow(
    frame: np.ndarray,
    x: float,
    y: float,
    intensity: float,
    depth_tier: str,
) -> None:
    if intensity <= 0.012:
        return

    if depth_tier == "far":
        core_sigma = 0.72
        halo_sigma = 1.9
        core_gain = 170.0 * intensity
        halo_gain = 22.0 * intensity
        radius = 7
    elif depth_tier == "near":
        core_sigma = 1.25
        halo_sigma = 3.8
        core_gain = 235.0 * intensity
        halo_gain = 44.0 * intensity
        radius = 14
    else:  # 'mid'
        core_sigma = 0.88
        halo_sigma = 2.45
        core_gain = 222.0 * intensity
        halo_gain = 32.0 * intensity
        radius = 10

    x0 = max(0, int(math.floor(x)) - radius)
    x1 = min(W, int(math.ceil(x)) + radius + 1)
    y0 = max(0, int(math.floor(y)) - radius)
    y1 = min(H, int(math.ceil(y)) + radius + 1)
    if x0 >= x1 or y0 >= y1:
        return

    yy, xx = np.mgrid[y0:y1, x0:x1].astype(np.float32)
    d2 = (xx - x) ** 2 + (yy - y) ** 2

    core = np.exp(-d2 / (2.0 * core_sigma * core_sigma))
    halo = np.exp(-d2 / (2.0 * halo_sigma * halo_sigma))

    # 565nm 真实生物淡黄绿冷光
    core_col = np.array([0.92, 1.00, 0.62], dtype=np.float32)
    halo_col = np.array([0.66, 0.86, 0.34], dtype=np.float32)

    add = (core[:, :, None] * core_gain) * core_col[None, None, :] + (
        halo[:, :, None] * halo_gain
    ) * halo_col[None, None, :]

    patch = frame[y0:y1, x0:x1, :] + add
    frame[y0:y1, x0:x1, :] = np.where(patch > 220.0, 220.0 + (patch - 220.0) * 0.35, patch)
    frame[y0:y1, x0:x1, :] = np.clip(frame[y0:y1, x0:x1, :], 0.0, 255.0)


def composite_frame(
    bg_320: np.ndarray,
    fg_pm_320: np.ndarray,
    fg_a_320: np.ndarray,
    bugs: List[Tuple[float, float, float, str]],
) -> np.ndarray:
    order = {"far": 0, "mid": 1, "near": 2}
    frame = bg_320.copy()
    for x, y, inten, tier in sorted(bugs, key=lambda b: order.get(b[3], 1)):
        if tier != "near":
            render_firefly_glow(frame, x, y, inten, tier)

    # 盖回前景软焦草遮挡层：草叶先截断中景和远景的光核！
    frame = frame * (1.0 - fg_a_320) + fg_pm_320

    for x, y, inten, tier in bugs:
        if tier == "near":
            render_firefly_glow(frame, x, y, inten, tier)

    return np.clip(frame, 0.0, 255.0)


# ---------------------------------------------------------------------------
# 4. 精准校准的「十秒核心样片」单虫穿三叶轨迹
# ---------------------------------------------------------------------------

def eval_main_firefly_pos(t: float) -> Tuple[float, float]:
    """
    主角虫连续飞行曲线（暗期也在沿同一条曲线飞行）：
      - t=1.22s -> (75.5, 171.5)  叶片 1 右侧空隙草尖旁，第一次完整初闪
      - t=4.14s -> (111.0, 145.5) 紧贴叶片 2 左缘，第二次亮起（右侧软晕开始被叶片 2 吃掉）
      - t=4.46s -> (117.0, 142.8) 钻进叶片 2 正背面，亮核被软焦草叶正面截断！
      - t=4.84s -> (124.2, 139.8) 刚离开叶片 2 右缘，重新露头并进入短暂尾衰（无拖尾）
      - t=6.20s -> 暗飞穿过叶片 3 背面
      - t=8.45s -> (171.0, 125.0) 中上方草间再轻闪一次
    """
    u = float(np.clip(t / 10.0, 0.0, 1.0))
    # 轻微自然加速掠过叶片 2（仍保持缓慢自然飘飞，约 16 px/s）
    ax = 58.0 + 135.0 * u + 3.4 * math.sin(t * 0.92 + 0.25)
    ay = 181.5 - 66.5 * (u ** 0.88) - 4.0 * math.sin(t * 1.05 - 0.5) + 2.0 * math.cos(t * 0.6)
    return ax, ay


def eval_ten_second_sample(t: float) -> List[Tuple[float, float, float, str]]:
    bugs: List[Tuple[float, float, float, str]] = []
    ax, ay = eval_main_firefly_pos(t)

    # 第二次闪光完整覆盖“进叶左缘 -> 草叶背面截断 -> 穿出叶右缘尾衰”
    a_inten = max(
        flash_envelope(t - 1.12, rise=0.085, hold=0.055, decay=0.34) * 0.96,
        flash_envelope(t - 4.04, rise=0.090, hold=0.520, decay=0.46) * 1.00,
        flash_envelope(t - 8.35, rise=0.085, hold=0.045, decay=0.30) * 0.85,
    )
    if a_inten > 0.012:
        bugs.append((ax, ay, a_inten, "mid"))

    # 右侧深处远景弱光虫 B
    bx = 228.0 + 11.0 * (t / 10.0) + 1.6 * math.sin(t * 0.7)
    by = 136.0 - 7.0 * (t / 10.0) + 1.4 * math.cos(t * 0.85)
    b_inten = flash_envelope(t - 6.72, rise=0.10, hold=0.075, decay=0.38) * 0.66
    if b_inten > 0.012:
        bugs.append((bx, by, b_inten, "far"))

    return bugs


# ---------------------------------------------------------------------------
# 5. 14 只虫独立状态机 (仅用于静态多时刻克制感预览)
# ---------------------------------------------------------------------------

@dataclass
class FireflyAgent:
    x: float
    y: float
    vx: float
    vy: float
    tier: str
    phase_timer: float
    dark_period: float
    rise: float
    hold: float
    decay: float
    peak: float
    wobble_seed: float


def simulate_flock_snapshots(
    bg_320: np.ndarray,
    fg_pm_320: np.ndarray,
    fg_a_320: np.ndarray,
    snapshot_times: List[float],
) -> List[Tuple[float, np.ndarray, int]]:
    rng = np.random.default_rng(915)
    agents: List[FireflyAgent] = []
    tiers = ["far"] * 5 + ["mid"] * 8 + ["near"] * 1
    for tier in tiers:
        if tier == "far":
            y0 = float(rng.uniform(116, 154))
            spd = float(rng.uniform(3.5, 6.5))
            peak = float(rng.uniform(0.50, 0.68))
        elif tier == "near":
            y0 = float(rng.uniform(160, 208))
            spd = float(rng.uniform(8.0, 12.0))
            peak = float(rng.uniform(0.84, 0.96))
        else:
            y0 = float(rng.uniform(126, 198))
            spd = float(rng.uniform(5.5, 9.5))
            peak = float(rng.uniform(0.78, 0.98))

        ang = float(rng.uniform(-0.7, 0.7))
        if rng.random() < 0.5:
            ang = math.pi - ang
        dark_p = float(rng.uniform(3.4, 6.8))
        agents.append(
            FireflyAgent(
                x=float(rng.uniform(22, W - 22)),
                y=y0,
                vx=math.cos(ang) * spd,
                vy=math.sin(ang) * spd * 0.45,
                tier=tier,
                phase_timer=float(rng.uniform(0.0, dark_p)),
                dark_period=dark_p,
                rise=float(rng.uniform(0.075, 0.11)),
                hold=float(rng.uniform(0.035, 0.065)),
                decay=float(rng.uniform(0.24, 0.38)),
                peak=peak,
                wobble_seed=float(rng.uniform(0.0, 100.0)),
            )
        )

    dt = 1.0 / 30.0
    t = 0.0
    max_t = max(snapshot_times) + 0.05
    snaps: List[Tuple[float, np.ndarray, int]] = []
    next_idx = 0

    while t <= max_t and next_idx < len(snapshot_times):
        for a in agents:
            a.vx += math.sin(t * 0.65 + a.wobble_seed) * 1.6 * dt
            a.vy += math.cos(t * 0.85 + a.wobble_seed * 1.3) * 1.4 * dt
            max_spd = 7.0 if a.tier == "far" else (11.5 if a.tier == "near" else 9.5)
            spd = math.hypot(a.vx, a.vy)
            if spd > max_spd:
                a.vx *= max_spd / spd
                a.vy *= max_spd / spd
            a.x += a.vx * dt
            a.y += a.vy * dt

            if a.x < -12:
                a.x = W + 10
            elif a.x > W + 12:
                a.x = -10
            y_min = 108 if a.tier == "far" else 118
            y_max = 160 if a.tier == "far" else 222
            if a.y < y_min:
                a.vy += 4.5 * dt
            elif a.y > y_max:
                a.vy -= 4.5 * dt

            a.phase_timer += dt
            if a.phase_timer >= a.dark_period + a.rise + a.hold + a.decay * 1.6:
                a.phase_timer = 0.0
                a.dark_period = float(rng.uniform(3.2, 6.8))

        if t >= snapshot_times[next_idx] - 1e-4:
            bugs = []
            for a in agents:
                val = flash_envelope(a.phase_timer, a.rise, a.hold, a.decay) * a.peak
                if val > 0.02:
                    bugs.append((a.x, a.y, val, a.tier))
            comp = composite_frame(bg_320, fg_pm_320, fg_a_320, bugs)
            q = quantize_rgb565_preview(comp, dither=True)
            snaps.append((snapshot_times[next_idx], q, len(bugs)))
            next_idx += 1

        t += dt

    return snaps


# ---------------------------------------------------------------------------
# 6. 评审图版排版 & 导出
# ---------------------------------------------------------------------------

def load_font(size: int) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    for path in [
        "/System/Library/Fonts/PingFang.ttc",
        "/System/Library/Fonts/STHeiti Light.ttc",
        "/System/Library/Fonts/Helvetica.ttc",
    ]:
        if Path(path).exists():
            try:
                return ImageFont.truetype(path, size)
            except Exception:
                pass
    return ImageFont.load_default()


def upscale_nearest(arr_uint8: np.ndarray, factor: int) -> Image.Image:
    im = Image.fromarray(arr_uint8, mode="RGB")
    return im.resize((im.width * factor, im.height * factor), Image.Resampling.NEAREST)


def build_single_firefly_strip(
    bg_320: np.ndarray,
    fg_pm_320: np.ndarray,
    fg_a_320: np.ndarray,
) -> Image.Image:
    keyframes = [
        (1.22, "t=1.22s | 左下草尖旁初闪"),
        (2.60, "t=2.60s | 熄灭暗飞（零残影）"),
        (4.14, "t=4.14s | 稍高再亮·贴近前景叶缘"),
        (4.46, "t=4.46s | 钻入草叶背面·光核被截断"),
        (4.84, "t=4.84s | 穿出叶缘·重新露头尾衰"),
        (6.86, "t=6.86s | 右侧深处·远景弱光"),
    ]

    pad = 16
    hdr = 42
    cap_h = 26
    fw, fh = W, H
    cols, rows = 3, 2

    crop_w, crop_h = 54, 42
    zoom = 5
    zw, zh = crop_w * zoom, crop_h * zoom

    total_w = pad * (cols + 1) + fw * cols
    top_h = hdr + rows * (fh + cap_h + pad)
    bot_hdr = 34
    total_h = top_h + bot_hdr + zh + cap_h + pad * 2

    board = Image.new("RGB", (total_w, total_h), (14, 16, 20))
    draw = ImageDraw.Draw(board)
    f_title = load_font(18)
    f_sub = load_font(13)

    draw.text(
        (pad, 10),
        "《草间微光》阶段② 核心验证：一只虫穿过三片草叶（320×240 蓝噪声固定抖动 RGB565）",
        fill=(215, 224, 232),
        font=f_title,
    )

    cached_frames = {}
    for idx, (ts, label) in enumerate(keyframes):
        bugs = eval_ten_second_sample(ts)
        comp = composite_frame(bg_320, fg_pm_320, fg_a_320, bugs)
        q = quantize_rgb565_preview(comp, dither=True)
        cached_frames[ts] = q

        r = idx // cols
        c = idx % cols
        ox = pad + c * (fw + pad)
        oy = hdr + r * (fh + cap_h + pad)
        board.paste(Image.fromarray(q, mode="RGB"), (ox, oy))
        draw.rectangle([ox - 1, oy - 1, ox + fw, oy + fh], outline=(46, 54, 66), width=1)
        draw.text((ox + 2, oy + fh + 5), label, fill=(176, 188, 200), font=f_sub)

    # 下半部：3 处 5x 局部特写，精准居中对准叶片 2 遮挡全过程！
    draw.text(
        (pad, top_h + 6),
        "局部 5× 像素特写（同一视窗连看：贴近前景草叶 → 正面被草叶截断光核 → 穿出叶缘尾衰）",
        fill=(200, 214, 222),
        font=f_sub,
    )

    # 固定同一视窗 (x=90..144, y=122..164)，直接看光点从左向右钻过第 2 片主草叶背后！
    fixed_win = (90, 122)
    zoom_specs = [
        (4.14, fixed_win, "特写 A (t=4.14s)：刚抵叶左缘，右侧软晕开始被吃掉"),
        (4.46, fixed_win, "特写 B (t=4.46s)：草叶正背后，光核被实打实截断"),
        (4.84, fixed_win, "特写 C (t=4.84s)：刚出叶右缘，重新露头并尾衰"),
    ]
    z_gap = (total_w - pad * 2 - zw * 3) // 2
    zy = top_h + bot_hdr
    for i, (ts, (cx0, cy0), zcap) in enumerate(zoom_specs):
        q = cached_frames[ts]
        crop = q[cy0 : cy0 + crop_h, cx0 : cx0 + crop_w, :]
        z_im = upscale_nearest(crop, zoom)
        zx = pad + i * (zw + z_gap)
        board.paste(z_im, (zx, zy))
        draw.rectangle([zx - 1, zy - 1, zx + zw, zy + zh], outline=(62, 74, 88), width=1)
        draw.text((zx + 2, zy + zh + 5), zcap, fill=(176, 188, 200), font=f_sub)

    return board


def build_qc_board(bg_320: np.ndarray, fg_pm_320: np.ndarray, fg_a_320: np.ndarray) -> Image.Image:
    sample_bugs = eval_ten_second_sample(4.16)
    comp = composite_frame(bg_320, fg_pm_320, fg_a_320, sample_bugs)

    im_24 = np.clip(comp, 0, 255).astype(np.uint8)
    im_565_raw = quantize_rgb565_preview(comp, dither=False)
    im_565_dither = quantize_rgb565_preview(comp, dither=True)

    a_vis = np.zeros((H, W, 3), dtype=np.uint8)
    alpha_u8 = np.clip(fg_a_320[:, :, 0] * 255.0, 0, 255).astype(np.uint8)
    a_vis[:, :, 0] = (alpha_u8 * 0.25).astype(np.uint8)
    a_vis[:, :, 1] = alpha_u8
    a_vis[:, :, 2] = (alpha_u8 * 0.55).astype(np.uint8)
    a_im = Image.fromarray(a_vis, mode="RGB")
    ad = ImageDraw.Draw(a_im)
    traj = [eval_main_firefly_pos(k * 0.1) for k in range(0, 101, 2)]
    ad.line(traj, fill=(245, 220, 95), width=1)
    for ts_mark in (1.22, 4.14, 4.46, 4.84, 8.45):
        ax, ay = eval_main_firefly_pos(ts_mark)
        col = (255, 110, 110) if abs(ts_mark - 4.46) < 0.05 else (255, 255, 160)
        ad.ellipse([ax - 3, ay - 3, ax + 3, ay + 3], outline=col, width=1)

    panels = [
        (Image.fromarray(im_24), "1) 24-bit 浮点合成参考图（无量化）"),
        (Image.fromarray(im_565_raw), "2) 直接转 RGB565（无抖动：天空与暗部明显色带）"),
        (Image.fromarray(im_565_dither), "3) 离线静态蓝噪声固定抖动 RGB565（无网格、无色带）"),
        (a_im, "4) 前景软焦草 Alpha 层 + 单虫路径（红圈=被叶片2截断）"),
    ]

    pad = 16
    hdr = 38
    cap_h = 26
    total_w = pad * 3 + W * 2
    total_h = hdr + (H + cap_h + pad) * 2 + pad

    board = Image.new("RGB", (total_w, total_h), (14, 16, 20))
    draw = ImageDraw.Draw(board)
    f_title = load_font(16)
    f_sub = load_font(12)
    draw.text((pad, 10), "《草间微光》RGB565 暗部蓝噪声抖动对比 & 前景遮挡层路径检查", fill=(215, 224, 232), font=f_title)

    for idx, (pim, cap) in enumerate(panels):
        r, c = idx // 2, idx % 2
        ox = pad + c * (W + pad)
        oy = hdr + r * (H + cap_h + pad)
        board.paste(pim, (ox, oy))
        draw.rectangle([ox - 1, oy - 1, ox + W, oy + H], outline=(46, 54, 66), width=1)
        draw.text((ox + 2, oy + H + 5), cap, fill=(176, 188, 200), font=f_sub)

    return board


def export_ten_second_animations(
    bg_320: np.ndarray,
    fg_pm_320: np.ndarray,
    fg_a_320: np.ndarray,
) -> None:
    fps = 30
    duration_sec = 10.0
    n_frames = int(fps * duration_sec)
    frames_2x: List[Image.Image] = []

    for i in range(n_frames):
        t = i / float(fps)
        bugs = eval_ten_second_sample(t)
        comp = composite_frame(bg_320, fg_pm_320, fg_a_320, bugs)
        q = quantize_rgb565_preview(comp, dither=True)
        frames_2x.append(upscale_nearest(q, 2))

    webp_path = OUT_PREVIEW / "03_ten_second_sample.webp"
    frames_2x[0].save(
        webp_path,
        save_all=True,
        append_images=frames_2x[1:],
        duration=int(round(1000.0 / fps)),
        loop=0,
        lossless=True,
        method=4,
    )

    gif_frames = frames_2x[::2]
    gif_path = OUT_PREVIEW / "03_ten_second_sample.gif"
    gif_frames[0].save(
        gif_path,
        save_all=True,
        append_images=gif_frames[1:],
        duration=int(round(1000.0 / (fps // 2))),
        loop=0,
        optimize=True,
    )
    print(f"Saved animations: {webp_path.name} ({webp_path.stat().st_size // 1024} KB), "
          f"{gif_path.name} ({gif_path.stat().st_size // 1024} KB)")


def build_flock_preview_strip(
    bg_320: np.ndarray,
    fg_pm_320: np.ndarray,
    fg_a_320: np.ndarray,
) -> Image.Image:
    snaps = simulate_flock_snapshots(bg_320, fg_pm_320, fg_a_320, [3.2, 11.4, 24.8])
    pad = 16
    hdr = 38
    cap_h = 26
    total_w = pad * 4 + W * 3
    total_h = hdr + H + cap_h + pad

    board = Image.new("RGB", (total_w, total_h), (14, 16, 20))
    draw = ImageDraw.Draw(board)
    f_title = load_font(16)
    f_sub = load_font(12)
    draw.text(
        (pad, 10),
        "阶段③ 虫群观感预览：14 只独立状态机常驻，随机瞬间同屏仅见 1–3 个微光",
        fill=(215, 224, 232),
        font=f_title,
    )

    for idx, (ts, q, cnt) in enumerate(snaps):
        ox = pad + idx * (W + pad)
        oy = hdr
        board.paste(Image.fromarray(q, mode="RGB"), (ox, oy))
        draw.rectangle([ox - 1, oy - 1, ox + W, oy + H], outline=(46, 54, 66), width=1)
        note = f"t={ts:.1f}s | 当前亮起 {cnt} 只" + ("（自然全暗间隙）" if cnt == 0 else "")
        draw.text((ox + 2, oy + H + 5), note, fill=(176, 188, 200), font=f_sub)

    return board


def main() -> None:
    OUT_RAW.mkdir(parents=True, exist_ok=True)
    OUT_PREVIEW.mkdir(parents=True, exist_ok=True)

    print("1/5 Building 960x720 twilight meadow background (v2)...")
    bg_hr = build_background_hr()

    print("2/5 Building 960x720 soft-focus foreground grass occlusion layer (v2)...")
    fg_hr = build_foreground_grass_hr()

    Image.fromarray(np.clip(bg_hr, 0, 255).astype(np.uint8), mode="RGB").save(OUT_RAW / "meadow_bg_960x720.png")
    fg_rgba_u8 = np.concatenate(
        [
            np.clip(fg_hr[:, :, :3], 0, 255).astype(np.uint8),
            np.clip(fg_hr[:, :, 3:4] * 255.0, 0, 255).astype(np.uint8),
        ],
        axis=-1,
    )
    Image.fromarray(fg_rgba_u8, mode="RGBA").save(OUT_RAW / "meadow_fg_960x720.png")

    print("3/5 Downsampling to 320x240 & generating Stage-1 pure background RGB565...")
    bg_320, fg_pm_320, fg_a_320 = downsample_bg_and_fg(bg_hr, fg_hr)
    bg_only_comp = composite_frame(bg_320, fg_pm_320, fg_a_320, [])
    bg_only_rgb565 = quantize_rgb565_preview(bg_only_comp, dither=True)

    Image.fromarray(bg_only_rgb565, mode="RGB").save(OUT_PREVIEW / "01_bg_only_320x240.png")
    upscale_nearest(bg_only_rgb565, 3).save(OUT_PREVIEW / "01_bg_only_rgb565.png")

    print("4/5 Rendering Stage-2 single-firefly 3-blades strip, QC board & 10s animations...")
    strip = build_single_firefly_strip(bg_320, fg_pm_320, fg_a_320)
    strip.save(OUT_PREVIEW / "02_single_firefly_3blades_strip.png")

    qc = build_qc_board(bg_320, fg_pm_320, fg_a_320)
    qc.save(OUT_PREVIEW / "04_rgb565_dither_and_layers_qc.png")

    export_ten_second_animations(bg_320, fg_pm_320, fg_a_320)

    print("5/5 Rendering Stage-3 flock restraint preview...")
    flock_board = build_flock_preview_strip(bg_320, fg_pm_320, fg_a_320)
    flock_board.save(OUT_PREVIEW / "05_flock_moments_preview.png")

    print("Done! All v2 previews saved to:", OUT_PREVIEW)


if __name__ == "__main__":
    main()
