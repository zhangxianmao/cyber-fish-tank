#!/usr/bin/env python3
"""
高精度 4x 超采样写实鲸鲨 (Rhincodon typus) 数字资产生成器 v2。
采用 Catmull-Rom 平滑样条鳍形、厚实新月尾鳍、柔和自然 3D 体积光照与有机生物斑点纹路。
"""

import os
import subprocess
import numpy as np

ROOT = "/Users/xianmao/Desktop/项目/esp32 烧录器/cyber_fish_tank"
OUT_RAW = os.path.join(ROOT, "assets_realistic", "raw", "whale_shark.jpg")
OUT_PREVIEW = os.path.join(ROOT, "assets_realistic", "preview", "whale_shark_preview.png")


def save_rgb(arr: np.ndarray, path: str) -> None:
    h, w, _ = arr.shape
    os.makedirs(os.path.dirname(path), exist_ok=True)
    proc = subprocess.Popen(
        ["magick", "-size", f"{w}x{h}", "-depth", "8", "rgb:-", path],
        stdin=subprocess.PIPE,
    )
    proc.communicate(np.clip(arr, 0, 255).astype(np.uint8).tobytes())


def smoothstep(edge0, edge1, x):
    t = np.clip((x - edge0) / (edge1 - edge0 + 1e-6), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def catmull_rom_closed(ctrl_pts, samples_per_seg=8):
    """将控制点平滑插值为闭合高密样条多边形，消除任何生硬折角。"""
    pts = np.asarray(ctrl_pts, dtype=np.float32)
    n = len(pts)
    out = []
    for i in range(n):
        p0 = pts[(i - 1) % n]
        p1 = pts[i]
        p2 = pts[(i + 1) % n]
        p3 = pts[(i + 2) % n]
        for s in range(samples_per_seg):
            t = s / samples_per_seg
            t2 = t * t
            t3 = t2 * t
            pt = 0.5 * (
                (2.0 * p1)
                + (-p0 + p2) * t
                + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2
                + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3
            )
            out.append((float(pt[0]), float(pt[1])))
    return out


def polygon_sdf(X, Y, pts):
    n = len(pts)
    min_d2 = np.full_like(X, 1e12, dtype=np.float32)
    inside = np.zeros_like(X, dtype=bool)
    for i in range(n):
        x1, y1 = pts[i]
        x2, y2 = pts[(i + 1) % n]
        dx, dy = x2 - x1, y2 - y1
        l2 = dx * dx + dy * dy + 1e-8
        t = np.clip(((X - x1) * dx + (Y - y1) * dy) / l2, 0.0, 1.0)
        px = x1 + t * dx
        py = y1 + t * dy
        d2 = (X - px) ** 2 + (Y - py) ** 2
        min_d2 = np.minimum(min_d2, d2)
        cond = ((y1 > Y) != (y2 > Y)) & (X < (x2 - x1) * (Y - y1) / (y2 - y1 + 1e-8) + x1)
        inside ^= cond
    d = np.sqrt(min_d2)
    return np.where(inside, -d, d)


def main():
    W, H = 1104, 440
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xn = xx / W
    yn = yy / H

    # 1. 平滑样条完整躯干（宽钝平头 + 浑厚背部 + 流线尾柄）
    body_ctrl = [
        (0.205 * W, 0.500 * H),
        (0.280 * W, 0.460 * H),
        (0.390 * W, 0.400 * H),
        (0.530 * W, 0.352 * H),
        (0.680 * W, 0.342 * H),
        (0.810 * W, 0.368 * H),
        (0.905 * W, 0.415 * H),
        (0.946 * W, 0.462 * H),
        (0.950 * W, 0.502 * H),
        (0.925 * W, 0.548 * H),
        (0.840 * W, 0.598 * H),
        (0.710 * W, 0.628 * H),
        (0.560 * W, 0.625 * H),
        (0.410 * W, 0.592 * H),
        (0.285 * W, 0.556 * H),
        (0.205 * W, 0.532 * H),
    ]
    body_pts = catmull_rom_closed(body_ctrl, 8)
    body_dist = polygon_sdf(xx, yy, body_pts)

    # 精确躯干上下参考曲线，用于计算法线与花纹 UV
    body_xs = np.array([0.20, 0.28, 0.39, 0.53, 0.68, 0.81, 0.905, 0.950])
    top_ys  = np.array([0.500, 0.460, 0.400, 0.352, 0.342, 0.368, 0.415, 0.482])
    bot_ys  = np.array([0.532, 0.556, 0.592, 0.625, 0.628, 0.598, 0.552, 0.502])
    top_y = np.interp(xn, body_xs, top_ys)
    bot_y = np.interp(xn, body_xs, bot_ys)
    mid_y = 0.5 * (top_y + bot_y)
    half_h = np.maximum(0.012, 0.5 * (bot_y - top_y))
    v_body = np.clip((yn - mid_y) / half_h, -1.0, 1.0)

    # 2. 平滑样条各鱼鳍（重点加厚肌肉感新月尾鳍！）
    dorsal1_pts = catmull_rom_closed([
        (0.448 * W, 0.405 * H), (0.485 * W, 0.305 * H), (0.525 * W, 0.202 * H),
        (0.556 * W, 0.205 * H), (0.576 * W, 0.285 * H), (0.592 * W, 0.375 * H),
        (0.530 * W, 0.410 * H),
    ], 8)
    dorsal2_pts = catmull_rom_closed([
        (0.322 * W, 0.460 * H), (0.348 * W, 0.392 * H), (0.372 * W, 0.386 * H),
        (0.390 * W, 0.448 * H),
    ], 6)
    pectoral_pts = catmull_rom_closed([
        (0.748 * W, 0.555 * H), (0.695 * W, 0.675 * H), (0.618 * W, 0.798 * H),
        (0.558 * W, 0.842 * H), (0.538 * W, 0.818 * H), (0.575 * W, 0.710 * H),
        (0.642 * W, 0.585 * H), (0.690 * W, 0.548 * H),
    ], 8)
    pectoral_far_pts = catmull_rom_closed([
        (0.778 * W, 0.582 * H), (0.745 * W, 0.675 * H), (0.706 * W, 0.720 * H),
        (0.692 * W, 0.698 * H), (0.715 * W, 0.615 * H),
    ], 6)
    pelvic_pts = catmull_rom_closed([
        (0.474 * W, 0.585 * H), (0.445 * W, 0.662 * H), (0.415 * W, 0.668 * H),
        (0.422 * W, 0.585 * H),
    ], 6)
    anal_pts = catmull_rom_closed([
        (0.354 * W, 0.545 * H), (0.335 * W, 0.608 * H), (0.312 * W, 0.608 * H),
        (0.322 * W, 0.540 * H),
    ], 6)
    # 宽厚有力的新月尾鳍（上叶厚实高挑、下叶健硕平衡）
    tail_pts = catmull_rom_closed([
        (0.245 * W, 0.492 * H),
        (0.190 * W, 0.418 * H),
        (0.128 * W, 0.258 * H),
        (0.078 * W, 0.125 * H),
        (0.062 * W, 0.138 * H),
        (0.095 * W, 0.295 * H),
        (0.145 * W, 0.455 * H),
        (0.158 * W, 0.518 * H),
        (0.135 * W, 0.605 * H),
        (0.098 * W, 0.722 * H),
        (0.114 * W, 0.745 * H),
        (0.168 * W, 0.655 * H),
        (0.215 * W, 0.562 * H),
        (0.245 * W, 0.538 * H),
    ], 8)

    d_d1 = polygon_sdf(xx, yy, dorsal1_pts)
    d_d2 = polygon_sdf(xx, yy, dorsal2_pts)
    d_pf = polygon_sdf(xx, yy, pectoral_pts)
    d_pb = polygon_sdf(xx, yy, pectoral_far_pts)
    d_pel = polygon_sdf(xx, yy, pelvic_pts)
    d_an = polygon_sdf(xx, yy, anal_pts)
    d_tl = polygon_sdf(xx, yy, tail_pts)

    all_dist = np.minimum.reduce([body_dist, d_d1, d_d2, d_pf, d_pb, d_pel, d_an, d_tl])
    alpha = smoothstep(1.6, -1.6, all_dist)

    # 3. 连续细腻水下 3D 体积光照（完全消除块状像素噪点）
    skin_tex = (
        0.018 * np.sin(xn * 65.0 + yn * 23.0)
        + 0.012 * np.cos(xn * 120.0 - yn * 48.0)
        + 0.008 * np.sin(xn * 210.0 + yn * 95.0)
    )

    ny = v_body
    nz = np.sqrt(np.maximum(0.03, 1.0 - ny * ny))
    ndotl = np.clip(-ny * 0.76 + nz * 0.63 + 0.10, 0.0, 1.0)
    spec = np.power(np.clip(-ny * 0.88 + nz * 0.48, 0.0, 1.0), 12.0) * 0.22

    # 自然柔和的反荫蔽腹部过渡
    belly_line = 0.44 + 0.06 * np.sin(xn * 10.0) + 0.12 * smoothstep(0.42, 0.24, xn)
    belly_mask = smoothstep(belly_line - 0.22, belly_line + 0.22, ny)

    dorsal_dark = np.array([34.0, 56.0, 82.0], dtype=np.float32)
    dorsal_lit  = np.array([76.0, 114.0, 144.0], dtype=np.float32)
    belly_shade = np.array([128.0, 158.0, 182.0], dtype=np.float32)
    belly_lit   = np.array([224.0, 234.0, 240.0], dtype=np.float32)

    dorsal_col = dorsal_dark[None, None, :] + (dorsal_lit - dorsal_dark)[None, None, :] * ndotl[:, :, None]
    belly_col  = belly_shade[None, None, :] + (belly_lit - belly_shade)[None, None, :] * (0.35 + 0.65 * nz[:, :, None])
    col = dorsal_col * (1.0 - belly_mask[:, :, None]) + belly_col * belly_mask[:, :, None]

    # 4. 三条柔和纵向皮嵴立体感
    for ridge_v in (-0.34, -0.04, 0.22):
        r_mask = smoothstep(0.28, 0.36, xn) * smoothstep(0.86, 0.78, xn)
        ridge_d = ny - ridge_v
        ridge_hi = np.exp(-((ridge_d + 0.028) / 0.028) ** 2) * 12.0
        ridge_lo = np.exp(-((ridge_d - 0.028) / 0.032) ** 2) * 14.0
        col += (r_mask * (ridge_hi - ridge_lo))[:, :, None]

    # 5. 有机柔和的鲸鲨棋盘格淡奶油白斑点 + 微弱纵横条纹
    # 加入轻微空间有机扰动，让斑点呈自然生物分布而非死板网格
    warp_u = 0.08 * np.sin(yn * 18.0 + xn * 7.0)
    warp_v = 0.06 * np.cos(xn * 22.0 - yn * 9.0)
    u_grid = xn * 30.0 + warp_u
    v_grid = np.arcsin(np.clip(ny, -0.97, 0.97)) * 5.6 + warp_v

    # 隐约淡纵横线（低对比，写真实鲸鲨的浅纹）
    v_stripe = np.power(0.5 + 0.5 * np.cos(u_grid * 3.14159), 16.0) * 0.18
    h_stripe = np.power(0.5 + 0.5 * np.cos(v_grid * 3.14159), 20.0) * 0.10

    # 主斑点 + 交错次级斑点（圆润自然、头部更细密）
    du1 = ((u_grid + 0.5) % 1.0) - 0.5
    dv1 = ((v_grid + 0.5) % 1.0) - 0.5
    r_scale = np.where(xn > 0.78, 0.78, 1.0)
    # 修正纵横比使斑点在屏幕上呈圆润椭圆
    spots1 = smoothstep(0.21 * r_scale, 0.08 * r_scale, np.sqrt((du1 * 1.15) ** 2 + (dv1 * 1.05) ** 2))

    du2 = ((u_grid + 0.0) % 1.0) - 0.5
    dv2 = ((v_grid + 0.0) % 1.0) - 0.5
    spots2 = smoothstep(0.15 * r_scale, 0.05 * r_scale, np.sqrt((du2 * 1.15) ** 2 + (dv2 * 1.05) ** 2)) * 0.65

    pat_raw = np.clip(spots1 * 0.85 + spots2 * 0.55 + v_stripe + h_stripe, 0.0, 1.0)
    pat_zone = (1.0 - smoothstep(belly_line - 0.28, belly_line + 0.04, ny)) * smoothstep(0.20, 0.28, xn)
    pattern = pat_raw * pat_zone

    spot_col = np.array([228.0, 238.0, 242.0], dtype=np.float32) * (0.62 + 0.38 * ndotl[:, :, None])
    col = col * (1.0 - pattern[:, :, None] * 0.72) + spot_col * (pattern[:, :, None] * 0.72)

    # 6. 写实鱼鳍渲染（柔和边缘明暗 + 稀疏自然斑点）
    fu = (xn * 34.0 + 0.1 * np.sin(yn * 20.0)) % 1.0 - 0.5
    fv = (yn * 16.0 + 0.1 * np.cos(xn * 25.0)) % 1.0 - 0.5
    fin_spots = smoothstep(0.18, 0.06, np.sqrt(fu ** 2 + fv ** 2))

    # 远侧胸鳍（深色）
    is_pb = (d_pb < 0.0) & (body_dist > 0.0) & (d_pf > 0.0)
    col = np.where(is_pb[:, :, None], np.array([22.0, 40.0, 62.0], dtype=np.float32), col)

    # 背鳍、尾鳍、腹鳍、臀鳍
    for d_fin, shade, has_spots in (
        (d_d1, 1.00, True),
        (d_d2, 0.90, True),
        (d_tl, 0.94, True),
        (d_pel, 0.80, False),
        (d_an, 0.80, False),
    ):
        mask_f = (d_fin < 0.0) & (body_dist > -1.5)
        f_grad = smoothstep(-28.0, 0.0, d_fin)
        f_col = (np.array([34.0, 56.0, 82.0], dtype=np.float32) * shade)[None, None, :] + \
                np.array([26.0, 34.0, 40.0], dtype=np.float32)[None, None, :] * (1.0 - f_grad)[:, :, None]
        if has_spots:
            sp_w = fin_spots * 0.50 * (1.0 - smoothstep(0.60, 0.74, yn))
            f_col = f_col * (1.0 - sp_w[:, :, None]) + np.array([214.0, 228.0, 236.0], dtype=np.float32) * sp_w[:, :, None]
        col = np.where(mask_f[:, :, None], f_col, col)

    # 前侧大胸鳍 + 柔和体表投影
    pec_shadow = smoothstep(16.0, 0.0, d_pf) * ((d_pf > 0.0) & (body_dist < 0.0))
    col = col * (1.0 - pec_shadow[:, :, None] * 0.28)

    is_pf = d_pf < 0.0
    pf_grad = smoothstep(0.84, 0.56, yn)
    pf_col = (np.array([34.0, 56.0, 82.0], dtype=np.float32) +
              np.array([34.0, 44.0, 50.0], dtype=np.float32) * pf_grad[:, :, None])
    pf_sp = fin_spots * 0.48
    pf_col = pf_col * (1.0 - pf_sp[:, :, None]) + np.array([218.0, 232.0, 238.0], dtype=np.float32) * pf_sp[:, :, None]
    pf_blend = smoothstep(0.555, 0.615, yn)
    col = np.where(is_pf[:, :, None], col * (1.0 - pf_blend[:, :, None]) + pf_col * pf_blend[:, :, None], col)

    # 7. 五道清晰鳃裂
    for g_idx in range(5):
        gx = 0.762 + g_idx * 0.015
        gy_top = 0.456 + g_idx * 0.004
        gy_bot = 0.552 - g_idx * 0.004
        curve_x = gx - 0.005 * np.sin(np.clip((yn - gy_top) / (gy_bot - gy_top + 1e-6), 0.0, 1.0) * 3.14159)
        in_gy = (yn >= gy_top) & (yn <= gy_bot)
        gd = np.abs(xn - curve_x) * W
        gill = in_gy & (gd < 2.0)
        gill_hi = in_gy & (gd >= 2.0) & (gd < 4.2) & (xn > curve_x)
        col = np.where(gill[:, :, None], col * 0.38, col)
        col = np.where(gill_hi[:, :, None], col + 10.0, col)

    # 8. 宽扁吻部嘴缝与小巧精致黑眼
    mouth_y = 0.506 - (xn - 0.90) * 0.18
    mouth_mask = (xn > 0.902) & (xn < 0.948) & (np.abs(yn - mouth_y) * H < 2.0)
    col = np.where(mouth_mask[:, :, None], col * 0.35, col)

    eye_x, eye_y = 0.896 * W, 0.478 * H
    eye_r = np.sqrt((xx - eye_x) ** 2 + (yy - eye_y) ** 2)
    col = np.where((eye_r < 7.0)[:, :, None], col * 0.72, col)
    col = np.where((eye_r < 4.2)[:, :, None], np.array([12.0, 18.0, 26.0], dtype=np.float32), col)
    hi_r = np.sqrt((xx - (eye_x + 1.3)) ** 2 + (yy - (eye_y - 1.3)) ** 2)
    col = np.where((hi_r < 1.5)[:, :, None], np.array([245.0, 250.0, 255.0], dtype=np.float32), col)

    # 9. 水下背部水波高光 + 细腻皮肤质感 + 轮廓柔边暗部
    caustic = (0.5 + 0.5 * np.sin(xn * 20.0 + yn * 7.0)) * smoothstep(-0.05, -0.85, ny) * 14.0
    col = col * (1.0 + skin_tex[:, :, None]) + spec[:, :, None] * 105.0 + caustic[:, :, None]
    col = np.clip(col, 0.0, 255.0)

    white_bg = np.full((H, W, 3), 255.0, dtype=np.float32)
    out_white = col * alpha[:, :, None] + white_bg * (1.0 - alpha[:, :, None])
    save_rgb(out_white, OUT_RAW)

    ocean_bg = np.zeros((H, W, 3), dtype=np.float32)
    ocean_bg[:, :, 0] = 10.0
    ocean_bg[:, :, 1] = 48.0 + (1.0 - yn) * 42.0
    ocean_bg[:, :, 2] = 92.0 + (1.0 - yn) * 65.0
    out_ocean = col * alpha[:, :, None] + ocean_bg * (1.0 - alpha[:, :, None])
    save_rgb(out_ocean, OUT_PREVIEW)
    print(f"Generated Whale Shark v2 -> {OUT_RAW} & {OUT_PREVIEW}")


if __name__ == "__main__":
    main()
