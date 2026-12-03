#!/usr/bin/env python3
"""
从 Wikimedia Commons 实拍高清侧视鲸鲨照片 (Dharavandhoo Thila - Whale Shark.jpg)
进行水平镜像（朝右）、微调水平泳姿（顺时针旋转 7°）、纯蓝海水色度泛洪抠图与柔边处理，
生成纯白底高清资产并输出深海蓝底质检预览图。
"""

import os
import subprocess
from collections import deque
import numpy as np

ROOT = "/Users/xianmao/Desktop/项目/esp32 烧录器/cyber_fish_tank"
SRC_PHOTO = "/Users/xianmao/.gemini/antigravity/brain/df19f2df-33bf-44c1-991e-9b540fde0f63/scratch/ws3/c_0.jpg"
OUT_RAW = os.path.join(ROOT, "assets_realistic", "raw", "whale_shark.jpg")
OUT_PREVIEW = os.path.join(ROOT, "assets_realistic", "preview", "whale_shark_preview.png")
TMP_ALIGNED = "/Users/xianmao/.gemini/antigravity/brain/df19f2df-33bf-44c1-991e-9b540fde0f63/scratch/ws3/ws_aligned.png"


def load_rgb(path: str) -> np.ndarray:
    dims = subprocess.check_output(
        ["magick", "identify", "-format", "%w %h", path], text=True
    ).strip().split()
    w, h = int(dims[0]), int(dims[1])
    raw = subprocess.check_output(
        ["magick", path, "-colorspace", "sRGB", "-depth", "8", "rgb:-"]
    )
    return np.frombuffer(raw, dtype=np.uint8).reshape((h, w, 3))


def save_rgb(arr: np.ndarray, path: str) -> None:
    h, w, _ = arr.shape
    os.makedirs(os.path.dirname(path), exist_ok=True)
    proc = subprocess.Popen(
        ["magick", "-size", f"{w}x{h}", "-depth", "8", "rgb:-", path],
        stdin=subprocess.PIPE,
    )
    proc.communicate(np.clip(arr, 0, 255).astype(np.uint8).tobytes())


def main():
    # 1. 水平镜像使鲸鲨朝右，并逆时针轻旋 12 度使躯干完全水平！（背景填充典型海洋蓝）
    subprocess.check_call([
        "magick", SRC_PHOTO,
        "-flop",
        "-background", "rgb(18,76,160)",
        "-rotate", "-12",
        TMP_ALIGNED,
    ])

    rgb = load_rgb(TMP_ALIGNED)
    h, w, _ = rgb.shape
    r = rgb[:, :, 0].astype(np.float32)
    g = rgb[:, :, 1].astype(np.float32)
    b = rgb[:, :, 2].astype(np.float32)

    # 2. 精确海水蓝背景判别（清理下颌下方淡蓝反光毛边，完整保留鲸鲨主体与斑点）
    b_minus_r = b - r
    b_minus_g = b - g
    is_water = (
        ((b_minus_r > 24.0) & (b_minus_g > 10.0) & (b > 68.0))
        | ((b_minus_r > 16.0) & (b > 160.0) & (g > 140.0))
    )

    # 从四条边框做外部 BFS 泛洪，保护鲸鲨内部（如淡蓝反光腹部）不被误扣！
    visited = np.zeros((h, w), dtype=bool)
    q = deque()
    for x in range(w):
        for y in (0, h - 1):
            if is_water[y, x] and not visited[y, x]:
                visited[y, x] = True
                q.append((y, x))
    for y in range(h):
        for x in (0, w - 1):
            if is_water[y, x] and not visited[y, x]:
                visited[y, x] = True
                q.append((y, x))

    while q:
        cy, cx = q.popleft()
        for ny, nx in ((cy - 1, cx), (cy + 1, cx), (cy, cx - 1), (cy, cx + 1)):
            if 0 <= ny < h and 0 <= nx < w and not visited[ny, nx] and is_water[ny, nx]:
                visited[ny, nx] = True
                q.append((ny, nx))

    fg = ~visited

    # 只保留最大连通域（鲸鲨主体），自动清除背景中零星飘浮的水花/反光噪点！
    comp_id = np.zeros((h, w), dtype=np.int32)
    best_id = 0
    best_cnt = 0
    cur_id = 0
    for y in range(h):
        for x in range(w):
            if fg[y, x] and comp_id[y, x] == 0:
                cur_id += 1
                cq = deque([(y, x)])
                comp_id[y, x] = cur_id
                cnt = 0
                while cq:
                    py, px = cq.popleft()
                    cnt += 1
                    for ny, nx in ((py - 1, px), (py + 1, px), (py, px - 1), (py, px + 1)):
                        if 0 <= ny < h and 0 <= nx < w and fg[ny, nx] and comp_id[ny, nx] == 0:
                            comp_id[ny, nx] = cur_id
                            cq.append((ny, nx))
                if cnt > best_cnt:
                    best_cnt = cnt
                    best_id = cur_id

    mask = (comp_id == best_id).astype(np.float32)

    # 3. 边缘 2px 柔化（3x3 盒滤波平滑边缘抗锯齿）+ 轻度去蓝溢出
    pad = np.pad(mask, 1, mode="edge")
    soft_alpha = (
        pad[:-2, :-2] + pad[:-2, 1:-1] + pad[:-2, 2:]
        + pad[1:-1, :-2] + pad[1:-1, 1:-1] * 2.0 + pad[1:-1, 2:]
        + pad[2:, :-2] + pad[2:, 1:-1] + pad[2:, 2:]
    ) / 10.0
    # 收缩 1px 边缘蓝边
    soft_alpha = np.clip((soft_alpha - 0.18) / 0.82, 0.0, 1.0)

    # 裁剪紧致边界并留足白边
    ys, xs = np.where(soft_alpha > 0.05)
    y0, y1 = max(0, int(ys.min()) - 24), min(h, int(ys.max()) + 25)
    x0, x1 = max(0, int(xs.min()) - 24), min(w, int(xs.max()) + 25)

    crop_rgb = rgb[y0:y1, x0:x1].astype(np.float32)
    crop_a = soft_alpha[y0:y1, x0:x1]

    # 略微提亮暗部细节 + 平衡色温，让鲸鲨的经典斑点与深海蓝灰质感更通透自然
    crop_rgb = np.clip(crop_rgb * 1.08 + 6.0, 0.0, 255.0)

    # 合成纯白底（供 pack_realistic_assets.py 统一抠图）
    white_bg = np.full_like(crop_rgb, 255.0)
    out_white = crop_rgb * crop_a[:, :, None] + white_bg * (1.0 - crop_a[:, :, None])
    save_rgb(out_white, OUT_RAW)

    # 合成深蓝水底质检预览图
    ch, cw, _ = crop_rgb.shape
    yn = np.linspace(0.0, 1.0, ch, dtype=np.float32)[:, None]
    ocean_bg = np.zeros_like(crop_rgb)
    ocean_bg[:, :, 0] = 10.0
    ocean_bg[:, :, 1] = 52.0 + (1.0 - yn) * 45.0
    ocean_bg[:, :, 2] = 98.0 + (1.0 - yn) * 65.0
    out_ocean = crop_rgb * crop_a[:, :, None] + ocean_bg * (1.0 - crop_a[:, :, None])
    save_rgb(out_ocean, OUT_PREVIEW)
    print(f"Extracted real Whale Shark photo ({cw}x{ch}, pixels={best_cnt}) -> {OUT_RAW}")


if __name__ == "__main__":
    main()
