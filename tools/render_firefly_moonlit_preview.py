#!/usr/bin/env python3
"""
《草间微光》v2 方向：清冷静谧月夜版（月亮 + 流动薄云 + 随风摇摆草浪 + 灵动萤火虫）
Mac 端 320x240 RGB565 光学仿真渲染与动图预览脚本

画面层次（由远及近）：
  1. 深邃静谧夜空 + 极淡微星（被云遮挡）
  2. 写实清冷月亮（月海明暗肌理 + 柔和大气月晕）
  3. 双层视差缓慢流动的夜云（过月时自然透出冷银光边，月亮明度随之柔和呼吸）
  4. 远景失焦暗树线（受月光微勾脊线轮廓，看得见但看不清）
  5. 中景随晚风波浪轻摆的野生草地（悬臂草浪 + 逐帧真实弯曲的高草尖，草尖承接清冷月光）
  6. 16 只三层景深（远/中/近）独立节律的暖黄绿萤火虫（同屏错落亮起 2-5 只，暗期继续飞）
  7. 独立前景贴镜软焦草叶（随风逐帧摇曳，实时动态截断背面萤火虫光核）

所有帧均经离线静态蓝噪声固定抖动转 RGB565，确保暗部与月晕在 16-bit 屏上顺滑无色带。
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from pathlib import Path
from typing import List, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy.ndimage import gaussian_filter, map_coordinates

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "assets_firefly" / "preview_moonlit"

W, H = 320, 240
SCALE = 2  # 动态前景/高草逐帧 2x 超采样 (640x480) 兼顾丝滑抗锯齿与生成速度
RW, RH = W * SCALE, H * SCALE
STATIC_SCALE = 3  # 静态基础草海/远树 3x 超采样
SRW, SRH = W * STATIC_SCALE, H * STATIC_SCALE

# 10 秒无缝循环动画参数（20 FPS = 200 帧，在 Mac 上流畅、体积适中、循环无跳变）
DURATION_SEC = 10.0
FPS = 20
N_FRAMES = int(DURATION_SEC * FPS)

# 月亮位置（偏右上方黄金构图点，既照亮远树与草尖，又给左侧留出大面积流云与萤火空间）
MOON_X = 244.0
MOON_Y = 44.0
MOON_R = 11.5


# ---------------------------------------------------------------------------
# 1. 离线静态蓝噪声固定抖动 -> RGB565 预览
# ---------------------------------------------------------------------------

def build_static_blue_noise_mask(h: int, w: int, seed: int = 20261209) -> np.ndarray:
    rng = np.random.default_rng(seed)
    white = rng.normal(0.0, 1.0, size=(h, w)).astype(np.float32)
    hp = white - gaussian_filter(white, sigma=1.35, mode="wrap")
    order = np.argsort(hp.ravel())
    ranks = np.empty_like(order, dtype=np.float32)
    ranks[order] = np.linspace(-0.5, 0.5, hp.size, dtype=np.float32)
    return ranks.reshape(h, w)


DITHER_R = build_static_blue_noise_mask(H, W, seed=20261209)
DITHER_G = np.roll(DITHER_R, shift=(17, 29), axis=(0, 1))
DITHER_B = np.roll(DITHER_R, shift=(41, 11), axis=(0, 1))


def quantize_rgb565_preview(rgb_float: np.ndarray, dither: bool = True, strength: float = 0.90) -> np.ndarray:
    arr = rgb_float.astype(np.float32).copy()
    if dither:
        arr[:, :, 0] += DITHER_R * (strength * 255.0 / 31.0)
        arr[:, :, 1] += DITHER_G * (strength * 255.0 / 63.0)
        arr[:, :, 2] += DITHER_B * (strength * 255.0 / 31.0)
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


def seamless_fbm_cloud_tile(h: int, w: int, seed: int) -> np.ndarray:
    """生成水平方向严格无缝循环的分形夜云密度图 [h, w] (0..1)，支持丝滑慢飘无接缝。"""
    rng = np.random.default_rng(seed)
    acc = np.zeros((h, w), dtype=np.float32)
    # 水平拉伸比纵向大，呈现真实夜空舒展层积云形态
    octaves = [
        ((10.0, 34.0), 0.50),
        ((5.5, 16.0), 0.28),
        ((2.8, 7.5), 0.14),
        ((1.4, 3.5), 0.08),
    ]
    for (sy, sx), weight in octaves:
        n = rng.normal(0.0, 1.0, size=(h, w)).astype(np.float32)
        f = gaussian_filter(n, sigma=(sy, sx), mode=("reflect", "wrap"))
        f = (f - f.mean()) / (f.std() + 1e-6)
        acc += f * weight

    acc = (acc - np.percentile(acc, 18)) / (np.percentile(acc, 97) - np.percentile(acc, 18) + 1e-6)
    return np.clip(acc, 0.0, 1.0)


# ---------------------------------------------------------------------------
# 2. 夜空底色、写实月亮、微星与流动双层夜云
# ---------------------------------------------------------------------------

class MoonlitSkyRenderer:
    def __init__(self) -> None:
        yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
        self.xx = xx
        self.yy = yy
        ny = yy / H

        # 深邃寂静黑夜天空：天顶深墨靛蓝 (5, 9, 20) -> 地平线冷青蓝 (19, 31, 49)
        sky_t = np.clip((ny / 0.56) ** 1.25, 0.0, 1.0)
        self.base_sky = np.zeros((H, W, 3), dtype=np.float32)
        self.base_sky[:, :, 0] = 5.0 + (18.0 - 5.0) * sky_t
        self.base_sky[:, :, 1] = 9.5 + (30.0 - 9.5) * sky_t
        self.base_sky[:, :, 2] = 20.0 + (49.0 - 20.0) * sky_t

        # 距月亮的距离场（用于清冷大气月晕 + 云层银边前向散射）
        self.moon_dist = np.hypot(xx - MOON_X, yy - MOON_Y)
        # 宽广柔和的清冷大气散射晕
        self.sky_moon_glow = (
            np.exp(-((self.moon_dist / 58.0) ** 1.45)) * 18.0
            + np.exp(-((self.moon_dist / 22.0) ** 1.6)) * 28.0
        )

        # --- 写实月亮盘面（在 4x 超采样子块上渲染月海肌理与轻微盈亏暗边，抗锯齿极其自然） ---
        s = 4
        m_pad = int(MOON_R + 6)
        self.m_x0 = int(MOON_X) - m_pad
        self.m_y0 = int(MOON_Y) - m_pad
        m_sz = m_pad * 2 + 1
        my, mx = np.mgrid[0 : m_sz * s, 0 : m_sz * s].astype(np.float32)
        mx = mx / s + self.m_x0 - MOON_X
        my = my / s + self.m_y0 - MOON_Y
        mr = np.hypot(mx, my)
        disc_a = np.clip((MOON_R - mr) * 1.65 + 0.5, 0.0, 1.0)

        # 月海斑驳肌理（真实月面暗斑，不是纯白圆饼）
        rng_m = np.random.default_rng(19690720)
        maria_raw = rng_m.normal(0.0, 1.0, size=(m_sz * s, m_sz * s)).astype(np.float32)
        maria = gaussian_filter(maria_raw, sigma=6.5) * 0.6 + gaussian_filter(maria_raw, sigma=2.8) * 0.4
        maria = (maria - maria.mean()) / (maria.std() + 1e-6)
        # 球面边缘略微压暗（limb darkening）+ 极微妙的 92% 盈凸月阴影侧
        nx_m = np.clip(mx / MOON_R, -1.0, 1.0)
        ny_m = np.clip(my / MOON_R, -1.0, 1.0)
        nz_m = np.sqrt(np.clip(1.0 - nx_m * nx_m - ny_m * ny_m, 0.0, 1.0))
        limb = 0.80 + 0.20 * (nz_m ** 0.55)
        phase_shade = np.clip(0.88 + 0.26 * (nx_m * 0.85 - ny_m * 0.3), 0.72, 1.05)
        surface = np.clip((0.90 + 0.095 * maria) * limb * phase_shade, 0.62, 1.04)

        # 清冷微暖象牙月白 (234, 240, 248) 压实不死白
        moon_rgb_hr = np.stack(
            [surface * 234.0, surface * 241.0, surface * 250.0],
            axis=-1,
        )
        moon_pm_hr = moon_rgb_hr * disc_a[:, :, None]
        self.moon_pm = moon_pm_hr.reshape(m_sz, s, m_sz, s, 3).mean(axis=(1, 3))
        self.moon_a = disc_a.reshape(m_sz, s, m_sz, s, 1).mean(axis=(1, 3))
        self.m_sz = m_sz

        # --- 极克制微弱星点（仅 16 颗，暗淡静谧，被云遮挡） ---
        rng_s = np.random.default_rng(4207)
        self.stars: List[Tuple[int, int, float, float]] = []
        for _ in range(18):
            sx = int(rng_s.integers(10, W - 10))
            sy = int(rng_s.integers(6, int(H * 0.34)))
            if math.hypot(sx - MOON_X, sy - MOON_Y) < 42.0:
                continue
            bri = float(rng_s.uniform(22.0, 52.0))
            twinkle_phase = float(rng_s.uniform(0.0, math.tau))
            self.stars.append((sx, sy, bri, twinkle_phase))

        # --- 双层无缝水平循环夜云纹理（只在天空上半区 0..136 行有效） ---
        self.sky_h = 142
        # 云层 1（高层较薄、略快）：10 秒正好水平滚过整整 W 像素（32 px/s? 太快！）
        # 宁静夜云要慢！但要无缝循环：把纹理宽度设为 160px 或让纹理自身以周期 320px 慢移：
        # 为了 10 秒无缝循环且飘得优雅从容，直接把循环周期设为 160px -> 10 秒正好飘 160px（16 px/s）太快，
        # 设为 80px 周期容易显重复；更好办法：云图宽度 320px，10 秒主层飘过 1 个宽太快，
        # 可以用 2 层相干淡入淡出或 10 秒飘 106px？等等！如果云图自身用 sin/cos 时间相位调制，
        # 还是用 160px 宽做无缝平铺 + 纵向慢波，实际观感 16 px/s 在 320px 宽屏上 = 20 秒横穿全屏，
        # 对夜晚微风高云来说“20秒跨屏（16 px/s）”其实刚刚好能一眼看出云在流动、又不急躁！
        # 第二层低云设为 80px? 不，第二层用 106.6px 不好平铺，直接用 320px 宽的云在 10 秒移动 160px（若纹理周期 160px）或两层 160px 错开相位，
        # 实测 160px 在 320px 宽度内只要和云层 2（周期 107px? 用 320/3=106.7 -> 整数 160 和 128 不公约? W=320:
        # 任何宽度的周期纹理都可以直接 tile 到 320，10 秒刚好移 1 个 tile 宽度就是严格无缝循环！
        # 选：主薄云周期 120px（12 px/s，约 26 秒跨满屏，舒缓优雅！），
        #     高层细云周期 84px（8.4 px/s，约 38 秒跨满屏，深沉微动！），
        # 两层互质，合在一起 320px 内完全看不出重复，而且 10.0 秒严格首尾无缝循环！
        self.c1_w = 120
        self.c2_w = 84
        self.cloud1_tile = seamless_fbm_cloud_tile(self.sky_h, self.c1_w, seed=501)
        self.cloud2_tile = seamless_fbm_cloud_tile(self.sky_h, self.c2_w, seed=509)

        # 纵向柔和衰减（地平线以下和天顶最边缘平滑淡出，云带集中在天空上部与月亮附近）
        cy = np.arange(self.sky_h, dtype=np.float32)[:, None] / float(self.sky_h)
        self.cloud_v_mask = np.clip(np.sin(np.clip(cy, 0.0, 1.0) * math.pi) ** 0.75, 0.0, 1.0)
        # 在月亮高度附近稍微多留一点优雅云丝，让“云过明月”成为视觉亮点
        self.cloud_v_mask *= (0.72 + 0.38 * np.exp(-(((cy - 0.34) / 0.24) ** 2)))

    def _sample_tile_shifted(self, tile: np.ndarray, shift_x: float) -> np.ndarray:
        """亚像素平滑采样无缝循环云块，输出 [sky_h, W]。"""
        tw = tile.shape[1]
        xs = (np.arange(W, dtype=np.float32) - shift_x) % tw
        x0 = np.floor(xs).astype(np.int32)
        x1 = (x0 + 1) % tw
        frac = (xs - x0)[None, :]
        return tile[:, x0] * (1.0 - frac) + tile[:, x1] * frac

    def render(self, t: float) -> Tuple[np.ndarray, float]:
        """渲染 t 时刻的夜空+星+月+流动双层云，同时返回当前月亮被薄云透射后的亮度因子(0.75..1.0)。"""
        u = (t % DURATION_SEC) / DURATION_SEC  # 0..1 严格无缝循环

        # 1. 双层夜云采样（严格无缝：u 从 0->1 正好移完一个 tile 周期）
        c1 = self._sample_tile_shifted(self.cloud1_tile, shift_x=u * self.c1_w)
        c2 = self._sample_tile_shifted(self.cloud2_tile, shift_x=u * self.c2_w * 1.0)

        # 云密度塑形：聚成舒展分明的片状夜云，留出清澈黑夜空隙，让“流动的云”在整片天空都清晰可感
        d1 = np.clip((c1 - 0.34) / 0.62, 0.0, 1.0) ** 1.55 * self.cloud_v_mask
        d2 = np.clip((c2 - 0.40) / 0.56, 0.0, 1.0) ** 1.60 * self.cloud_v_mask * 0.78
        cloud_density = np.clip(d1 * 0.92 + d2 * 0.65, 0.0, 0.94)

        # 测算月亮中心此刻被云遮挡的厚度，让月光随云过柔和呼吸
        my_i = int(round(MOON_Y))
        mx_i = int(round(MOON_X))
        moon_cloud_cover = float(cloud_density[my_i - 3 : my_i + 4, mx_i - 3 : mx_i + 4].mean())
        moon_visibility = float(np.clip(1.0 - moon_cloud_cover * 0.48, 0.52, 1.0))

        # 2. 夜空底色 + 随云呼吸的清冷月晕
        frame = self.base_sky.copy()
        glow_scale = 0.74 + 0.26 * moon_visibility
        frame[:, :, 0] += self.sky_moon_glow * 0.66 * glow_scale
        frame[:, :, 1] += self.sky_moon_glow * 0.84 * glow_scale
        frame[:, :, 2] += self.sky_moon_glow * 1.15 * glow_scale

        # 3. 暗淡微星（只出现在云缝处）
        for sx, sy, bri, ph in self.stars:
            c_occ = float(cloud_density[sy, sx]) if sy < self.sky_h else 0.0
            vis = max(0.0, 1.0 - c_occ * 2.2)
            tw = 0.82 + 0.18 * math.sin(u * math.tau * 2.0 + ph)
            val = bri * vis * tw
            if val > 1.5:
                frame[sy, sx, 0] += val * 0.85
                frame[sy, sx, 1] += val * 0.94
                frame[sy, sx, 2] += val * 1.08

        # 4. 叠画写实月亮盘面
        x0, y0, sz = self.m_x0, self.m_y0, self.m_sz
        sub = frame[y0 : y0 + sz, x0 : x0 + sz, :]
        frame[y0 : y0 + sz, x0 : x0 + sz, :] = sub * (1.0 - self.moon_a) + self.moon_pm

        # 5. 叠画流动夜云（左半夜空也有淡淡的月照冷青云缘，近月处则透出明亮清冷银边）
        dist_sky = self.moon_dist[: self.sky_h, :]
        near_moon = np.exp(-((dist_sky / 66.0) ** 1.32))
        very_near = np.exp(-((dist_sky / 25.0) ** 1.42))
        translucency = np.clip(1.0 - cloud_density * 0.50, 0.34, 1.0)
        # 模拟云朵顶部/右侧朝向月亮的立体明暗（利用云密度梯度给出柔和的云缘高光）
        grad_x = np.roll(cloud_density, -2, axis=1) - cloud_density
        grad_y = cloud_density - np.roll(cloud_density, 2, axis=0)
        cloud_rim = np.clip((grad_x * 0.65 + grad_y * 0.45) * 2.2, 0.0, 1.0)

        cloud_col = np.zeros((self.sky_h, W, 3), dtype=np.float32)
        base_r = 16.0 + 18.0 * (1.0 - cloud_density * 0.45) + cloud_rim * 14.0
        base_g = 25.0 + 25.0 * (1.0 - cloud_density * 0.45) + cloud_rim * 21.0
        base_b = 43.0 + 36.0 * (1.0 - cloud_density * 0.45) + cloud_rim * 32.0

        silver = (near_moon * 68.0 + very_near * 94.0) * translucency
        cloud_col[:, :, 0] = base_r + silver * 0.86
        cloud_col[:, :, 1] = base_g + silver * 0.96
        cloud_col[:, :, 2] = base_b + silver * 1.12

        cloud_alpha = np.clip(cloud_density * (0.78 - 0.24 * very_near), 0.0, 0.82)[:, :, None]
        frame[: self.sky_h, :, :] = (
            frame[: self.sky_h, :, :] * (1.0 - cloud_alpha) + cloud_col * cloud_alpha
        )

        veil = (np.exp(-((dist_sky / 30.0) ** 1.5)) * (11.0 + 18.0 * cloud_density))[:, :, None]
        frame[: self.sky_h, :, :] += veil * np.array([0.82, 0.92, 1.08], dtype=np.float32)[None, None, :]

        return np.clip(frame, 0.0, 255.0), moon_visibility


# ---------------------------------------------------------------------------
# 3. 远景失焦树线 & 分层摇摆中景草地
# ---------------------------------------------------------------------------

def sample_cubic_bezier(p0, p1, p2, p3, n: int) -> np.ndarray:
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
    segments: int = 12,
    alpha: int = 255,
) -> None:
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
    widths = base_width * ((1.0 - t_vals) ** 0.78) + tip_width * (t_vals ** 0.78)
    widths[-1] = max(0.35, tip_width * 0.4)

    left_edge = pts + normals * (widths[:, None] * 0.5)
    right_edge = pts - normals * (widths[:, None] * 0.5)

    for i in range(segments):
        tm = (t_vals[i] + t_vals[i + 1]) * 0.5
        tip_mix = tm ** 1.3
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

        if rim_color is not None and rim_strength > 0.0 and tm > 0.28:
            # 月亮在右上方：偏向朝上或朝右的叶面承接清冷银蓝月光微边
            score_l = -normals[i, 1] * 0.8 + normals[i, 0] * 0.45
            upper_edge = left_edge if score_l >= 0 else right_edge
            lit = float(np.clip(abs(score_l) * 0.85 + 0.25, 0.25, 1.0))
            rim_a = int(np.clip(alpha * rim_strength * lit * ((tm - 0.28) / 0.72) ** 1.05, 0, 255))
            if rim_a > 5:
                draw.line(
                    [
                        (float(upper_edge[i, 0]), float(upper_edge[i, 1])),
                        (float(upper_edge[i + 1, 0]), float(upper_edge[i + 1, 1])),
                    ],
                    fill=(rim_color[0], rim_color[1], rim_color[2], rim_a),
                    width=max(1, int(round(widths[i] * 0.24))),
                )


def build_treeline_and_ground_layers() -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """
    预渲染 320x240 的：
      - tree_pm, tree_a: 远景失焦暗树线 + 月光微勾脊线 + 林脚草坡底 (静态)
      - mid_grass_pm, mid_grass_a: 中景密草海基础层 (运行时施加行进晚风悬臂摇摆形变！)
    """
    yy, xx = np.mgrid[0:SRH, 0:SRW].astype(np.float32)
    nx_1d = np.linspace(0.0, 1.0, SRW, dtype=np.float32)

    # --- 远景失焦树线（略压低到 40%-52%，把更多寂静夜空留给月亮和流动云！） ---
    macro_slope = 0.455 - 0.058 * np.cos(nx_1d * math.pi * 1.12) + 0.028 * np.sin(nx_1d * math.pi * 2.05)
    canopy_low = value_noise_1d(SRW, scale=115.0, seed=601) * 0.068
    canopy_mid = value_noise_1d(SRW, scale=38.0, seed=602) * 0.032
    canopy_hi = value_noise_1d(SRW, scale=14.0, seed=603) * 0.014
    treeline_y = (macro_slope - canopy_low - canopy_mid - canopy_hi) * SRH

    rng = np.random.default_rng(610)
    foliage_n = gaussian_filter(rng.normal(0.0, 1.0, size=(SRH, SRW)).astype(np.float32), sigma=5.0)
    foliage_n /= float(np.std(foliage_n)) + 1e-6

    tree_mask = (yy >= treeline_y[None, :]).astype(np.float32)
    edge_band = np.exp(-(((yy - treeline_y[None, :]) / 9.5) ** 2))
    tree_mask = np.clip(tree_mask + edge_band * foliage_n * 0.24, 0.0, 1.0)
    tree_mask = gaussian_filter(tree_mask, sigma=4.2)

    # 树林更沉静深邃（黑夜感！），但右侧面向月亮的树冠顶缘带一丝极微妙的清冷月华银边
    tree_depth = np.clip((yy - treeline_y[None, :]) / 110.0, 0.0, 1.0)
    tree_tex = gaussian_filter(rng.normal(0.0, 1.0, size=(SRH, SRW)).astype(np.float32), sigma=13.0)
    tree_tex /= float(np.std(tree_tex)) + 1e-6

    # 月光沿水平方向照亮右侧树冠顶脊
    moon_side = np.exp(-(((nx_1d - (MOON_X / W)) / 0.36) ** 2))[None, :]
    ridge_rim = np.exp(-(((yy - (treeline_y[None, :] + 3.0)) / 9.0) ** 2)) * (0.35 + 0.65 * moon_side)

    tree_col = np.zeros((SRH, SRW, 3), dtype=np.float32)
    tree_col[:, :, 0] = 9.0 - 3.5 * tree_depth + tree_tex * 1.3 + ridge_rim * 11.0
    tree_col[:, :, 1] = 15.0 - 5.5 * tree_depth + tree_tex * 1.8 + ridge_rim * 16.5
    tree_col[:, :, 2] = 24.0 - 9.5 * tree_depth + tree_tex * 2.1 + ridge_rim * 24.0

    # 林脚草地基底（y >= 54%）
    meadow_horizon = (0.545 + 0.018 * np.sin(nx_1d * math.pi * 1.5 - 0.2)) * SRH
    ground_mask = gaussian_filter(np.clip((yy - meadow_horizon[None, :]) / 22.0, 0.0, 1.0), sigma=3.5)
    g_depth = np.clip((yy - meadow_horizon[None, :]) / (SRH - meadow_horizon[None, :] + 1.0), 0.0, 1.0)
    g_macro = gaussian_filter(rng.normal(0.0, 1.0, size=(SRH, SRW)).astype(np.float32), sigma=26.0)
    g_macro /= float(np.std(g_macro)) + 1e-6

    ground_col = np.zeros((SRH, SRW, 3), dtype=np.float32)
    # 静谧月夜暗草坡：深墨青绿带微弱月光坡面过渡，保留层次绝不死黑
    moon_slope = (0.6 + 0.55 * moon_side) * (1.0 - 0.65 * g_depth)
    ground_col[:, :, 0] = 8.0 + 6.0 * moon_slope - 3.5 * g_depth + g_macro * 1.6
    ground_col[:, :, 1] = 16.0 + 10.5 * moon_slope - 6.5 * g_depth + g_macro * 2.4
    ground_col[:, :, 2] = 19.0 + 12.0 * moon_slope - 9.0 * g_depth + g_macro * 2.0

    base_rgb = tree_col * (1.0 - ground_mask[:, :, None]) + ground_col * ground_mask[:, :, None]
    base_a = np.clip(np.maximum(tree_mask, ground_mask), 0.0, 1.0)[:, :, None]

    # 降采样远景树线+地面底到 320x240
    base_pm_320 = (base_rgb * base_a).reshape(H, STATIC_SCALE, W, STATIC_SCALE, 3).mean(axis=(1, 3))
    base_a_320 = base_a.reshape(H, STATIC_SCALE, W, STATIC_SCALE, 1).mean(axis=(1, 3))

    # --- 中景草海基础层（预渲染于 960x720 -> 320x240，运行时按悬臂风浪轻摇！） ---
    grass_img = Image.new("RGBA", (SRW, SRH), (0, 0, 0, 0))
    rng_g = np.random.default_rng(20261209)

    def env_h(x_norm: float) -> float:
        e = 0.90 + 0.18 * math.exp(-(((x_norm - 0.16) / 0.22) ** 2))
        e -= 0.22 * math.exp(-(((x_norm - 0.66) / 0.20) ** 2))
        e += 0.14 * math.exp(-(((x_norm - 0.95) / 0.14) ** 2))
        return float(np.clip(e, 0.60, 1.15))

    # 两档中景基础密草（远中稍柔 + 中景主体），留出空间给逐帧动态摇摆的高草尖和前景大草叶
    layers_cfg = [
        (260, (0.59, 0.76), (52, 125), (2.4, 4.6), 1.6, (8, 16, 17), (20, 35, 38), (52, 74, 92), 0.42),
        (300, (0.72, 1.04), (82, 195), (3.4, 6.4), 0.55, (6, 13, 12), (18, 34, 32), (60, 86, 102), 0.56),
    ]
    comp_pm = np.zeros((SRH, SRW, 3), dtype=np.float32)
    comp_a = np.zeros((SRH, SRW, 1), dtype=np.float32)

    for cnt, y_rng, h_rng, w_rng, sigma, bc0, tc0, rc0, r_str in layers_cfg:
        l_img = Image.new("RGBA", (SRW, SRH), (0, 0, 0, 0))
        n_clumps = max(14, cnt // 12)
        cxs = rng_g.uniform(-0.04, 1.04, size=n_clumps) * SRW
        cys = rng_g.uniform(y_rng[0], y_rng[1], size=n_clumps) * SRH
        for _ in range(cnt):
            if rng_g.random() < 0.72:
                cid = int(rng_g.integers(0, n_clumps))
                x0 = float(cxs[cid] + rng_g.normal(0.0, 26.0))
                y0 = float(cys[cid] + rng_g.normal(0.0, 14.0))
            else:
                x0 = float(rng_g.uniform(-20.0, SRW + 20.0))
                y0 = float(rng_g.uniform(y_rng[0] * SRH, y_rng[1] * SRH))

            xn = x0 / SRW
            bh = float(rng_g.uniform(h_rng[0], h_rng[1]) * env_h(xn))
            # 顺着轻柔晚风（略微偏右）+ 自然弯弧
            dir_s = 1.0 if rng_g.random() < 0.68 else -1.0
            if rng_g.random() < 0.42:
                lean = dir_s * bh * float(rng_g.uniform(0.35, 0.72))
                p0 = (x0, y0)
                p1 = (x0 + lean * 0.18, y0 - bh * 0.54)
                p2 = (x0 + lean * 0.62, y0 - bh * 1.00)
                p3 = (x0 + lean, y0 - bh * float(rng_g.uniform(0.76, 0.94)))
            else:
                lean = dir_s * bh * float(rng_g.uniform(0.08, 0.34))
                p0 = (x0, y0)
                p1 = (x0 + lean * 0.24, y0 - bh * 0.38)
                p2 = (x0 + lean * 0.64, y0 - bh * 0.74)
                p3 = (x0 + lean, y0 - bh)

            bw = float(rng_g.uniform(w_rng[0], w_rng[1]))
            tw = bw * float(rng_g.uniform(0.09, 0.18))
            tj = float(rng_g.uniform(0.82, 1.22))
            # 越靠近月亮水平位置，草尖受月光余光略强
            moon_lit = 0.78 + 0.45 * math.exp(-(((xn - MOON_X / W) / 0.42) ** 2))
            bc = tuple(int(np.clip(c * tj, 3, 255)) for c in bc0)
            tc = tuple(int(np.clip(c * tj * moon_lit, 6, 255)) for c in tc0)
            draw_blade_rgba(
                l_img, p0, p1, p2, p3, bw, tw, bc, tc,
                rim_color=rc0, rim_strength=r_str * moon_lit * float(rng_g.uniform(0.6, 1.15)),
                segments=12, alpha=248,
            )

        arr = np.asarray(l_img, dtype=np.float32)
        la = arr[:, :, 3:4] / 255.0
        lpm = arr[:, :, :3] * la
        if sigma > 0.05:
            lpm = gaussian_filter(lpm, sigma=(sigma, sigma, 0.0))
            la = gaussian_filter(la, sigma=(sigma, sigma, 0.0))
        la = np.clip(la, 0.0, 1.0)
        comp_pm = comp_pm * (1.0 - la) + lpm
        comp_a = np.clip(comp_a * (1.0 - la) + la, 0.0, 1.0)

    mid_pm_320 = comp_pm.reshape(H, STATIC_SCALE, W, STATIC_SCALE, 3).mean(axis=(1, 3))
    mid_a_320 = comp_a.reshape(H, STATIC_SCALE, W, STATIC_SCALE, 1).mean(axis=(1, 3))
    return base_pm_320, base_a_320, mid_pm_320, mid_a_320


# ---------------------------------------------------------------------------
# 4. 逐帧真实风摆：物理晚风波浪 + 独立动态高草尖 + 独立动态前景软焦遮挡草
# ---------------------------------------------------------------------------

def wind_field(x_320: float, t: float) -> float:
    """
    10 秒严格无缝循环的阵阵晚风场（行进波从左向右轻柔掠过草地，带一阵轻风增强与回落）：
    返回归一化风力 (-0.45 .. +1.15)。
    """
    phase = (t % DURATION_SEC) / DURATION_SEC * math.tau  # 10s 周期
    # 阵风强弱包络：10 秒内有一阵温柔清风掠过，随后微静回弹
    gust = 0.55 + 0.45 * math.sin(phase - 0.8)
    # 主行进风浪（波长 ~180px，10 秒走 2 个波周期）
    wave1 = math.sin(2.0 * phase - x_320 * 0.032)
    # 细微次级微风波动（10 秒 3 个周期）
    wave2 = 0.38 * math.sin(3.0 * phase - x_320 * 0.055 + 1.1)
    return float(0.22 + gust * (0.68 * wave1 + wave2))


def warp_mid_grass_by_wind(mid_pm: np.ndarray, mid_a: np.ndarray, t: float) -> Tuple[np.ndarray, np.ndarray]:
    """对 320x240 中景草海施加悬臂式行进晚风摇曳（草根 y=239 钉死不动，草尖随风柔和起伏）。"""
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    phase = (t % DURATION_SEC) / DURATION_SEC * math.tau
    gust = 0.55 + 0.45 * math.sin(phase - 0.8)
    wave = (
        0.22
        + gust
        * (
            0.68 * np.sin(2.0 * phase - xx * 0.032)
            + 0.36 * np.sin(3.0 * phase - xx * 0.055 + 1.1)
        )
    )
    # 悬臂柔度：越往上（y 越小）摆动幅度越大，y=240 地面根部严格为 0
    h_frac = np.clip((240.0 - yy) / 118.0, 0.0, 1.15)
    bend = (h_frac ** 1.85) * 4.8 * wave
    # 顺风弯倒时草尖会伴随极轻微的纵向低头下沉（弧长守恒物理感！）
    dip_y = np.abs(bend) * 0.16 * h_frac

    src_x = np.clip(xx - bend, 0.0, W - 1.0)
    src_y = np.clip(yy - dip_y, 0.0, H - 1.0)

    out_pm = np.empty_like(mid_pm)
    for c in range(3):
        out_pm[:, :, c] = map_coordinates(mid_pm[:, :, c], [src_y, src_x], order=1, mode="nearest")
    out_a = map_coordinates(mid_a[:, :, 0], [src_y, src_x], order=1, mode="nearest")[:, :, None]
    return out_pm, np.clip(out_a, 0.0, 1.0)


@dataclass
class DynamicBlade:
    x0: float
    y0: float
    height: float
    rest_lean: float
    arch_drop: float  # 草尖自然弯垂量
    base_w: float
    tip_w: float
    base_col: Tuple[int, int, int]
    tip_col: Tuple[int, int, int]
    rim_col: Tuple[int, int, int]
    rim_str: float
    flex: float       # 随风柔度系数
    freq_mult: int    # 独立固有微颤频率 (整数保证 10s 无缝循环)
    phase_off: float
    is_very_near: bool = False


def create_dynamic_mid_blades() -> List[DynamicBlade]:
    """创建 72 根清晰、带清冷月光叶缘的中景突出长草，逐帧真实贝塞尔弯摆！"""
    rng = np.random.default_rng(20261210)
    blades: List[DynamicBlade] = []
    for _ in range(74):
        x0 = float(rng.uniform(-6.0, W + 6.0))
        y0 = float(rng.uniform(194.0, 248.0))
        xn = x0 / W
        h_env = 0.95 + 0.16 * math.exp(-(((xn - 0.18) / 0.22) ** 2)) - 0.18 * math.exp(-(((xn - 0.68) / 0.22) ** 2))
        bh = float(rng.uniform(52.0, 108.0) * h_env)
        dir_s = 1.0 if rng.random() < 0.70 else -1.0
        lean = dir_s * bh * float(rng.uniform(0.14, 0.56))
        drop = bh * float(rng.uniform(0.0, 0.22)) if rng.random() < 0.45 else 0.0
        bw = float(rng.uniform(1.6, 3.0))
        moon_lit = 0.78 + 0.48 * math.exp(-(((xn - MOON_X / W) / 0.42) ** 2))
        blades.append(
            DynamicBlade(
                x0=x0,
                y0=y0,
                height=bh,
                rest_lean=lean,
                arch_drop=drop,
                base_w=bw,
                tip_w=bw * 0.14,
                base_col=(6, 13, 12),
                tip_col=(
                    int(np.clip(20 * moon_lit, 8, 255)),
                    int(np.clip(37 * moon_lit, 14, 255)),
                    int(np.clip(38 * moon_lit, 14, 255)),
                ),
                rim_col=(74, 102, 122),
                rim_str=0.55 * moon_lit * float(rng.uniform(0.65, 1.15)),
                flex=float(rng.uniform(7.5, 13.5)),
                freq_mult=int(rng.choice([2, 3, 4])),
                phase_off=float(rng.uniform(0.0, math.tau)),
            )
        )
    return blades


def create_dynamic_fg_blades() -> List[DynamicBlade]:
    """创建 11 片贴镜软焦前景遮挡草叶，随晚风优雅摇摆并实时截断萤火虫光核！"""
    specs = [
        # (x0, y0, h, lean, drop, bw, flex, freq, phase, very_near)
        (48, 248, 114, 24, 6, 9.8, 12.0, 2, 0.2, False),    # 左下核心叶片 1
        (94, 248, 152, 42, 8, 14.5, 16.5, 2, 0.7, True),    # 中左核心主遮挡宽草叶 2
        (152, 248, 134, -22, 6, 10.6, 13.5, 3, 1.4, False), # 中偏左叶片 3
        (16, 248, 102, 26, 8, 9.0, 11.0, 2, 2.1, False),
        (-4, 248, 136, 36, 6, 14.2, 15.0, 2, 2.7, True),
        (184, 248, 84, 18, 4, 7.6, 9.5, 3, 0.9, False),
        (224, 248, 76, -14, 4, 7.2, 8.8, 3, 1.9, False),
        (268, 248, 112, -22, 7, 9.4, 11.5, 2, 3.1, False),
        (296, 248, 126, 22, 5, 10.4, 13.0, 2, 3.8, False),
        (306, 248, 140, -34, 8, 13.5, 15.5, 2, 4.4, True),
        (72, 248, 78, -14, 5, 7.4, 9.0, 3, 5.0, False),
    ]
    blades: List[DynamicBlade] = []
    for x0, y0, h, lean, drop, bw, flex, fm, ph, vn in specs:
        xn = x0 / W
        moon_lit = 0.75 + 0.45 * math.exp(-(((xn - MOON_X / W) / 0.42) ** 2))
        blades.append(
            DynamicBlade(
                x0=float(x0),
                y0=float(y0),
                height=float(h),
                rest_lean=float(lean),
                arch_drop=float(drop),
                base_w=float(bw),
                tip_w=float(bw * 0.11),
                base_col=(3, 7, 8) if vn else (5, 10, 11),
                tip_col=(8, 15, 17) if vn else (12, 22, 24),
                rim_col=(46, 66, 84) if vn else (56, 78, 96),
                rim_str=(0.34 if vn else 0.44) * moon_lit,
                flex=float(flex),
                freq_mult=fm,
                phase_off=float(ph),
                is_very_near=vn,
            )
        )
    return blades


def blade_bezier_at_time(b: DynamicBlade, t: float) -> Tuple[Tuple[float, float], ...]:
    """计算 t 时刻单根草叶受行进晚风 + 自身微颤后的贝塞尔控制点（坐标在 2x 超采样画布上）。"""
    phase = (t % DURATION_SEC) / DURATION_SEC * math.tau
    w = wind_field(b.x0, t)
    # 独立柔韧微颤（自然不同步）
    flutter = 0.18 * math.sin(b.freq_mult * phase + b.phase_off)
    sway = (w + flutter) * b.flex
    # 顺风大角度弯曲时，叶尖微微压低（模拟真实叶片弧长守恒）
    tip_drop = b.arch_drop + abs(sway) * 0.24

    s = SCALE
    p0 = (b.x0 * s, b.y0 * s)
    p1 = ((b.x0 + b.rest_lean * 0.20 + sway * 0.16) * s, (b.y0 - b.height * 0.40) * s)
    p2 = ((b.x0 + b.rest_lean * 0.62 + sway * 0.56) * s, (b.y0 - b.height * 0.80 + tip_drop * 0.28) * s)
    p3 = ((b.x0 + b.rest_lean + sway) * s, (b.y0 - b.height + tip_drop) * s)
    return p0, p1, p2, p3


def render_dynamic_mid_blades(blades: List[DynamicBlade], t: float) -> Tuple[np.ndarray, np.ndarray]:
    img = Image.new("RGBA", (RW, RH), (0, 0, 0, 0))
    for b in blades:
        p0, p1, p2, p3 = blade_bezier_at_time(b, t)
        draw_blade_rgba(
            img, p0, p1, p2, p3,
            base_width=b.base_w * SCALE,
            tip_width=b.tip_w * SCALE,
            base_color=b.base_col,
            tip_color=b.tip_col,
            rim_color=b.rim_col,
            rim_strength=b.rim_str,
            segments=10,
            alpha=250,
        )
    arr = np.asarray(img, dtype=np.float32)
    a = arr[:, :, 3:4] / 255.0
    pm = arr[:, :, :3] * a
    pm_320 = pm.reshape(H, SCALE, W, SCALE, 3).mean(axis=(1, 3))
    a_320 = a.reshape(H, SCALE, W, SCALE, 1).mean(axis=(1, 3))
    return pm_320, np.clip(a_320, 0.0, 1.0)


def render_dynamic_fg_blades(blades: List[DynamicBlade], t: float) -> Tuple[np.ndarray, np.ndarray]:
    mid_near = Image.new("RGBA", (RW, RH), (0, 0, 0, 0))
    very_near = Image.new("RGBA", (RW, RH), (0, 0, 0, 0))
    for b in blades:
        p0, p1, p2, p3 = blade_bezier_at_time(b, t)
        target = very_near if b.is_very_near else mid_near
        draw_blade_rgba(
            target, p0, p1, p2, p3,
            base_width=b.base_w * SCALE,
            tip_width=b.tip_w * SCALE,
            base_color=b.base_col,
            tip_color=b.tip_col,
            rim_color=b.rim_col,
            rim_strength=b.rim_str,
            segments=12,
            alpha=255,
        )

    def blur_down(im: Image.Image, sigma_hr: float) -> Tuple[np.ndarray, np.ndarray]:
        arr = np.asarray(im, dtype=np.float32)
        a = arr[:, :, 3:4] / 255.0
        pm = arr[:, :, :3] * a
        pm = gaussian_filter(pm, sigma=(sigma_hr, sigma_hr, 0.0))
        a = gaussian_filter(a, sigma=(sigma_hr, sigma_hr, 0.0))
        pm_320 = pm.reshape(H, SCALE, W, SCALE, 3).mean(axis=(1, 3))
        a_320 = a.reshape(H, SCALE, W, SCALE, 1).mean(axis=(1, 3))
        return pm_320, np.clip(a_320, 0.0, 1.0)

    pm1, a1 = blur_down(mid_near, sigma_hr=2.1)
    pm2, a2 = blur_down(very_near, sigma_hr=3.6)
    out_pm = pm1 * (1.0 - a2) + pm2
    out_a = np.clip(a1 * (1.0 - a2) + a2, 0.0, 1.0)
    return out_pm, out_a


# ---------------------------------------------------------------------------
# 5. 灵动而克制的 16 只三层景深萤火虫（10 秒无缝循环，同屏常亮 2-5 只）
# ---------------------------------------------------------------------------

def flash_envelope(dt_since_start: float, rise: float = 0.09, hold: float = 0.07, decay: float = 0.36) -> float:
    if dt_since_start < 0.0:
        return 0.0
    if dt_since_start < rise:
        u = dt_since_start / rise
        return float(u * u * (3.0 - 2.0 * u))
    dt1 = dt_since_start - rise
    if dt1 < hold:
        return 1.0
    dt2 = dt1 - hold
    val = math.exp(-dt2 / (decay * 0.44))
    return float(val) if val > 0.012 else 0.0


def cyclic_dt(t: float, t0: float, period: float = DURATION_SEC) -> float:
    return (t - t0) % period


@dataclass
class LoopingFirefly:
    tier: str           # 'far' | 'mid' | 'near'
    cx: float
    cy: float
    ax: float           # 10s 闭环轨迹振幅 x
    ay: float           # 10s 闭环轨迹振幅 y
    fx: int             # 周期谐波 (整数保无缝循环)
    fy: int
    px: float
    py: float
    flash_times: Tuple[float, ...]
    rise: float
    hold: float
    decay: float
    peak: float


def create_moonlit_fireflies() -> List[LoopingFirefly]:
    """
    16 只萤火虫（远景 5 只 + 中景 9 只 + 近景 2 只）：
      - 全部保持暗期继续沿平滑弧线游弋（上挑、缓降、盘旋），且 10 秒严格闭环；
      - 特别安排 2 只中景主角虫在 t≈2.8s 和 t≈6.5s 掠过左侧摇摆前景宽草叶背面，
        直观展现“随风摇摆的草叶动态遮挡萤火虫光核”！
      - 其余个体非同步错落闪烁，同屏始终维持 2-5 只灵动微光，绝不成灯串。
    """
    bugs: List[LoopingFirefly] = [
        # 主角 1 (中景)：左下方草间缓缓右上挑飞，t≈2.5~3.2s 掠过摇摆的前景大草叶 2 背面！
        LoopingFirefly("mid", 104.0, 156.0, 34.0, 16.0, 1, 2, -1.85, 0.3, (0.55, 2.55, 6.90), 0.085, 0.32, 0.42, 1.00),
        # 主角 2 (中景)：中左偏上草尖游弋，t≈6.1~6.8s 掠过叶片 2/3 间
        LoopingFirefly("mid", 136.0, 146.0, 28.0, 14.0, 1, 1, 1.2, 2.4, (1.85, 6.10), 0.09, 0.24, 0.40, 0.96),
        # 中景其余 7 只：错落分布全草地
        LoopingFirefly("mid", 52.0, 168.0, 22.0, 15.0, 1, 2, 0.4, 1.1, (1.10, 5.20, 8.95), 0.08, 0.09, 0.36, 0.92),
        LoopingFirefly("mid", 192.0, 152.0, 30.0, 16.0, 1, 2, 2.3, 0.6, (0.20, 3.85, 7.65), 0.09, 0.11, 0.38, 0.94),
        LoopingFirefly("mid", 242.0, 162.0, 26.0, 15.0, 1, 1, 3.7, 1.9, (2.15, 5.85, 9.20), 0.085, 0.10, 0.35, 0.90),
        LoopingFirefly("mid", 282.0, 154.0, 20.0, 13.0, 1, 2, 5.1, 0.2, (1.45, 4.95, 8.20), 0.09, 0.08, 0.34, 0.88),
        LoopingFirefly("mid", 166.0, 178.0, 24.0, 11.0, 1, 2, 4.2, 2.8, (3.20, 7.35), 0.085, 0.09, 0.36, 0.92),
        LoopingFirefly("mid", 78.0, 188.0, 20.0, 12.0, 1, 1, 0.9, 4.0, (4.35, 8.60), 0.08, 0.08, 0.34, 0.86),
        LoopingFirefly("mid", 214.0, 138.0, 22.0, 10.0, 1, 2, 2.8, 3.4, (0.85, 4.65, 8.05), 0.09, 0.09, 0.35, 0.88),
        # 远景深处 5 只（林脚与远草坡之间低飞，弱小幽微）
        LoopingFirefly("far", 66.0, 134.0, 18.0, 7.0, 1, 1, 0.6, 1.5, (0.40, 4.20, 7.90), 0.10, 0.08, 0.36, 0.64),
        LoopingFirefly("far", 148.0, 128.0, 20.0, 6.0, 1, 2, 2.1, 0.4, (2.75, 6.45), 0.10, 0.09, 0.38, 0.62),
        LoopingFirefly("far", 210.0, 126.0, 18.0, 7.0, 1, 1, 3.9, 2.2, (1.55, 5.40, 9.10), 0.10, 0.08, 0.36, 0.66),
        LoopingFirefly("far", 268.0, 132.0, 16.0, 6.0, 1, 2, 5.0, 1.0, (3.45, 7.15), 0.10, 0.09, 0.36, 0.60),
        LoopingFirefly("far", 118.0, 136.0, 15.0, 6.0, 1, 1, 1.7, 3.8, (5.80, 9.45), 0.10, 0.08, 0.34, 0.58),
        # 偶现近景 2 只（低掠过前景草前，柔和微晕，极克制不刺眼）
        LoopingFirefly("near", 174.0, 196.0, 38.0, 14.0, 1, 2, 1.0, 0.8, (3.60, 8.75), 0.095, 0.12, 0.42, 0.92),
        LoopingFirefly("near", 74.0, 204.0, 32.0, 12.0, 1, 1, 4.1, 2.5, (1.25, 6.55), 0.095, 0.10, 0.40, 0.88),
    ]
    return bugs


def eval_fireflies_at_time(bugs: List[LoopingFirefly], t: float) -> List[Tuple[float, float, float, str]]:
    phase = (t % DURATION_SEC) / DURATION_SEC * math.tau
    active: List[Tuple[float, float, float, str]] = []
    for b in bugs:
        inten = 0.0
        for ft in b.flash_times:
            dt = cyclic_dt(t, ft, DURATION_SEC)
            if dt < 1.6:
                val = flash_envelope(dt, b.rise, b.hold, b.decay) * b.peak
                if val > inten:
                    inten = val
        if inten > 0.015:
            # 加入随晚风的极轻微漂移感，让虫子和风同处于一片空气里
            x = b.cx + b.ax * math.cos(b.fx * phase + b.px) + 2.2 * math.sin(2.0 * phase)
            y = b.cy + b.ay * math.sin(b.fy * phase + b.py)
            active.append((x, y, inten, b.tier))
    return active


def render_firefly_glow(frame: np.ndarray, x: float, y: float, intensity: float, tier: str) -> None:
    if intensity <= 0.015:
        return
    if tier == "far":
        core_sigma, halo_sigma = 0.78, 2.20
        core_gain, halo_gain = 205.0 * intensity, 30.0 * intensity
        radius = 8
    elif tier == "near":
        core_sigma, halo_sigma = 1.42, 4.50
        core_gain, halo_gain = 265.0 * intensity, 58.0 * intensity
        radius = 16
    else:
        core_sigma, halo_sigma = 1.02, 3.00
        core_gain, halo_gain = 258.0 * intensity, 46.0 * intensity
        radius = 12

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

    # 暖淡黄绿生物冷光，与清冷银蓝月夜形成自然柔和的冷暖对比
    core_col = np.array([0.96, 1.00, 0.58], dtype=np.float32)
    halo_col = np.array([0.74, 0.88, 0.30], dtype=np.float32)

    add = (core[:, :, None] * core_gain) * core_col[None, None, :] + (
        halo[:, :, None] * halo_gain
    ) * halo_col[None, None, :]

    patch = frame[y0:y1, x0:x1, :] + add
    frame[y0:y1, x0:x1, :] = np.where(patch > 224.0, 224.0 + (patch - 224.0) * 0.35, patch)
    frame[y0:y1, x0:x1, :] = np.clip(frame[y0:y1, x0:x1, :], 0.0, 255.0)


# ---------------------------------------------------------------------------
# 6. 单帧合成与预览图导出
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


def upscale_nearest(arr_u8: np.ndarray, factor: int) -> Image.Image:
    im = Image.fromarray(arr_u8, mode="RGB")
    return im.resize((im.width * factor, im.height * factor), Image.Resampling.NEAREST)


def main() -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    print("1/4 Preparing moonlit sky, drifting clouds, treeline & meadow layers...")
    sky_renderer = MoonlitSkyRenderer()
    tree_pm, tree_a, mid_pm_base, mid_a_base = build_treeline_and_ground_layers()
    dyn_mid_blades = create_dynamic_mid_blades()
    dyn_fg_blades = create_dynamic_fg_blades()
    fireflies = create_moonlit_fireflies()

    # 极轻微的自然镜头暗角（增强黑夜静谧聚合感）
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    vx = (xx / W - 0.5) * 2.0
    vy = (yy / H - 0.5) * 2.0
    vignette = (1.0 - 0.16 * np.clip(vx * vx * 0.65 + vy * vy * 0.80, 0.0, 1.5))[:, :, None]

    def render_full_frame_float(t: float) -> Tuple[np.ndarray, int]:
        # 1. 夜空 + 微星 + 月亮 + 流动双层云
        frame, moon_vis = sky_renderer.render(t)

        # 2. 远景失焦暗树线 + 地面底（亮度略随云遮月柔和微呼吸）
        ground_lit = 0.90 + 0.10 * moon_vis
        frame = frame * (1.0 - tree_a) + tree_pm * ground_lit

        # 3. 远景虫（在远树与中景草之间闪烁）
        active_bugs = eval_fireflies_at_time(fireflies, t)
        for bx, by, bi, bt in active_bugs:
            if bt == "far":
                render_firefly_glow(frame, bx, by, bi, bt)

        # 4. 中景随风摇摆草海 + 逐帧真实弯曲的高草尖
        w_mid_pm, w_mid_a = warp_mid_grass_by_wind(mid_pm_base, mid_a_base, t)
        frame = frame * (1.0 - w_mid_a) + w_mid_pm * ground_lit

        dm_pm, dm_a = render_dynamic_mid_blades(dyn_mid_blades, t)
        frame = frame * (1.0 - dm_a) + dm_pm * ground_lit

        # 5. 中景萤火虫（位于中景草前、前景大草叶后）
        for bx, by, bi, bt in active_bugs:
            if bt == "mid":
                render_firefly_glow(frame, bx, by, bi, bt)

        # 6. 前景贴镜软焦草叶（随风摇摆并实时截断中景萤火虫光核！）
        fg_pm, fg_a = render_dynamic_fg_blades(dyn_fg_blades, t)
        frame = frame * (1.0 - fg_a) + fg_pm

        # 7. 极少数近景虫（飞在前景草前）
        for bx, by, bi, bt in active_bugs:
            if bt == "near":
                render_firefly_glow(frame, bx, by, bi, bt)

        frame *= vignette
        return np.clip(frame, 0.0, 255.0), len(active_bugs)

    print(f"2/4 Rendering {N_FRAMES} frames ({DURATION_SEC:.0f}s @ {FPS} FPS seamless loop)...")
    frames_2x: List[Image.Image] = []
    cached_key: dict[int, Tuple[np.ndarray, np.ndarray, int]] = {}
    key_indices = {12, 54, 72, 118, 146, 174}  # 对应 0.6s, 2.7s, 3.6s, 5.9s, 7.3s, 8.7s

    for i in range(N_FRAMES):
        t = i / float(FPS)
        f_float, cnt = render_full_frame_float(t)
        q = quantize_rgb565_preview(f_float, dither=True)
        frames_2x.append(upscale_nearest(q, 2))
        if i in key_indices:
            cached_key[i] = (f_float, q, cnt)

    print("3/4 Exporting 10s seamless animations (WebP + GIF)...")
    webp_path = OUT_DIR / "02_moonlit_motion_10s.webp"
    frames_2x[0].save(
        webp_path,
        save_all=True,
        append_images=frames_2x[1:],
        duration=int(round(1000.0 / FPS)),
        loop=0,
        lossless=True,
        method=4,
    )
    gif_path = OUT_DIR / "02_moonlit_motion_10s.gif"
    gif_frames = frames_2x[::2]  # 10 FPS 轻量化 GIF，无损 20 FPS 请看 WebP
    gif_frames[0].save(
        gif_path,
        save_all=True,
        append_images=gif_frames[1:],
        duration=int(round(1000.0 / (FPS // 2))),
        loop=0,
        optimize=True,
    )
    print(f"   Saved {webp_path.name} ({webp_path.stat().st_size // 1024} KB), "
          f"{gif_path.name} ({gif_path.stat().st_size // 1024} KB)")

    print("4/4 Exporting Hero Still, Sequence Strip & RGB565 Moon-Halo QC Board...")
    # 静帧代表图选 t=5.9s (4 只远/中/近错落萤火 + 流云过月银边 + 晚风草浪)
    hero_float, hero_q, _ = cached_key[118]
    Image.fromarray(hero_q, mode="RGB").save(OUT_DIR / "01_moonlit_hero_320x240.png")
    upscale_nearest(hero_q, 3).save(OUT_DIR / "01_moonlit_hero_still.png")

    # 6 帧动态序列 + 3 处局部 4x 特写评审板
    pad = 16
    hdr = 42
    cap_h = 26
    cols, rows = 3, 2
    crop_w, crop_h = 68, 52
    zoom = 4
    zw, zh = crop_w * zoom, crop_h * zoom

    total_w = pad * (cols + 1) + W * cols
    top_h = hdr + rows * (H + cap_h + pad)
    bot_hdr = 34
    total_h = top_h + bot_hdr + zh + cap_h + pad * 2

    board = Image.new("RGB", (total_w, total_h), (10, 12, 17))
    draw = ImageDraw.Draw(board)
    f_title = load_font(18)
    f_sub = load_font(13)
    draw.text(
        (pad, 10),
        "《草间微光·月夜风动版》10 秒循环关键帧总览（月亮 + 流云 + 风摆草浪 + 三层萤火，RGB565）",
        fill=(218, 228, 238),
        font=f_title,
    )

    seq_items = [
        (12, "t=0.6s | 静谧月夜·左下与中景初闪"),
        (54, "t=2.7s | 阵风轻吹·主角虫掠过摇摆前景草背"),
        (72, "t=3.6s | 薄云过月银边·远中近错落微光"),
        (118, "t=5.9s | 云纱舒展·草浪回弹与深处弱光"),
        (146, "t=7.3s | 中右侧萤火微挑·夜色沉静"),
        (174, "t=8.7s | 新一波晚风掠草·近景柔光轻闪"),
    ]
    for idx, (fi, label) in enumerate(seq_items):
        _, q, cnt = cached_key[fi]
        r, c = idx // cols, idx % cols
        ox = pad + c * (W + pad)
        oy = hdr + r * (H + cap_h + pad)
        board.paste(Image.fromarray(q, mode="RGB"), (ox, oy))
        draw.rectangle([ox - 1, oy - 1, ox + W, oy + H], outline=(42, 50, 64), width=1)
        draw.text((ox + 2, oy + H + 5), f"{label} ({cnt}只)", fill=(176, 188, 202), font=f_sub)

    draw.text(
        (pad, top_h + 6),
        "局部 4× 细节特写：过月流云银边 / 晚风草尖月光 / 摇摆前景草叶遮挡光核",
        fill=(202, 216, 226),
        font=f_sub,
    )

    # 动态定位 t=8.7s 时近景/最亮萤火虫作为特写 3 的中心，保证精准入框！
    bugs_87 = eval_fireflies_at_time(fireflies, 174 / float(FPS))
    near_87 = [b for b in bugs_87 if b[3] == "near"] or sorted(bugs_87, key=lambda b: -b[2])
    nx3, ny3 = (near_87[0][0], near_87[0][1]) if near_87 else (96.0, 196.0)
    cx3 = int(np.clip(round(nx3 - crop_w * 0.5), 0, W - crop_w))
    cy3 = int(np.clip(round(ny3 - crop_h * 0.5), 0, H - crop_h))

    zoom_specs = [
        (118, (206, 16), "特写 1 (t=5.9s)：写实月面肌理 + 过月流云银边"),
        (54, (78, 128), "特写 2 (t=2.7s)：摇摆前景软焦草实时遮挡光核"),
        (174, (cx3, cy3), "特写 3 (t=8.7s)：暖黄绿近景柔光 vs 冷月草浪"),
    ]
    z_gap = (total_w - pad * 2 - zw * 3) // 2
    zy = top_h + bot_hdr
    for i, (fi, (cx0, cy0), zcap) in enumerate(zoom_specs):
        _, q, _ = cached_key[fi]
        crop = q[cy0 : cy0 + crop_h, cx0 : cx0 + crop_w, :]
        z_im = upscale_nearest(crop, zoom)
        zx = pad + i * (zw + z_gap)
        board.paste(z_im, (zx, zy))
        draw.rectangle([zx - 1, zy - 1, zx + zw, zy + zh], outline=(56, 68, 84), width=1)
        draw.text((zx + 2, zy + zh + 5), zcap, fill=(176, 188, 202), font=f_sub)

    board.save(OUT_DIR / "03_moonlit_sequence_strip.png")

    # RGB565 月晕与暗部抖动质检对比板
    qc_w = pad * 4 + W * 3
    qc_h = hdr + H + cap_h + pad
    qc = Image.new("RGB", (qc_w, qc_h), (10, 12, 17))
    qd = ImageDraw.Draw(qc)
    qd.text(
        (pad, 10),
        "月夜 RGB565 质检：蓝噪声固定抖动彻底消除月晕同心圆断层与暗部色带",
        fill=(218, 228, 238),
        font=load_font(16),
    )
    qc_panels = [
        (np.clip(hero_float, 0, 255).astype(np.uint8), "1) 24-bit 原始浮点渲染"),
        (quantize_rgb565_preview(hero_float, dither=False), "2) 直接转 RGB565（无抖动：月晕出现同心圆环）"),
        (hero_q, "3) 离线静态蓝噪声固定抖动 RGB565（上板形态）"),
    ]
    for i, (arr, cap) in enumerate(qc_panels):
        ox = pad + i * (W + pad)
        oy = hdr
        qc.paste(Image.fromarray(arr, mode="RGB"), (ox, oy))
        qd.rectangle([ox - 1, oy - 1, ox + W, oy + H], outline=(42, 50, 64), width=1)
        qd.text((ox + 2, oy + H + 5), cap, fill=(176, 188, 202), font=load_font(12))
    qc.save(OUT_DIR / "04_moonlit_rgb565_qc.png")

    print("Done! All moonlit previews saved to:", OUT_DIR)


if __name__ == "__main__":
    main()
