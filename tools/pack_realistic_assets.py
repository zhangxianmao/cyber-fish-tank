#!/usr/bin/env python3
"""
自动切图、边缘泛白消除、Lanczos 缩放并打包为 ESP32-S3 高速二进制资源包 (aquarium.pak)。
同时输出抠图质检预览图，确保在深色水底上无白边、无穿帮。
"""

import os
import struct
import subprocess
import tempfile
from collections import deque
import numpy as np

ROOT = "/Users/xianmao/Desktop/项目/esp32 烧录器/cyber_fish_tank"
RAW_DIR = os.path.join(ROOT, "assets_realistic", "raw")
OUT_SPIFFS_DIR = os.path.join(ROOT, "spiffs_assets")
OUT_PAK = os.path.join(OUT_SPIFFS_DIR, "aquarium.pak")
PREVIEW_DIR = os.path.join(ROOT, "assets_realistic", "preview")

FMT_RGB565 = 0
FMT_RGB565_A8 = 1
FMT_RGB565_ADD = 2


def load_rgb(path: str, *, include_alpha: bool = False) -> np.ndarray:
    """用 ImageMagick 读取图片为 RGB 或 RGBA 的 uint8 数组。"""
    dims = subprocess.check_output(
        ["magick", "identify", "-format", "%w %h", path], text=True
    ).strip().split()
    w, h = int(dims[0]), int(dims[1])
    pixel_format = "rgba" if include_alpha else "rgb"
    raw = subprocess.check_output(
        ["magick", path, "-colorspace", "sRGB", "-depth", "8", f"{pixel_format}:-"]
    )
    return np.frombuffer(raw, dtype=np.uint8).reshape((h, w, len(pixel_format)))


def save_rgb(arr: np.ndarray, path: str) -> None:
    h, w, _ = arr.shape
    os.makedirs(os.path.dirname(path), exist_ok=True)
    proc = subprocess.Popen(
        ["magick", "-size", f"{w}x{h}", "-depth", "8", "rgb:-", path],
        stdin=subprocess.PIPE,
    )
    proc.communicate(arr.astype(np.uint8).tobytes())


def resize_rgba_lanczos(rgba: np.ndarray, target_w: int, target_h: int, *,
                        native_alpha: bool = False) -> np.ndarray:
    """缩放 RGBA。普通鱼直接用 ImageMagick 的 Alpha 加权，其余素材沿用原打包结果。"""
    h, w, _ = rgba.shape
    source = rgba
    if not native_alpha:
        # 保留旧资源的边缘输出。新鱼素材交给 ImageMagick 加权，避免额外反预乘抬亮半透明像素。
        rgb = rgba[:, :, :3].astype(np.float32)
        a = rgba[:, :, 3:4].astype(np.float32) / 255.0
        source = rgba.copy()
        source[:, :, :3] = (rgb * a).astype(np.uint8)

    result = subprocess.run(
        [
            "magick",
            "-size", f"{w}x{h}", "-depth", "8", "rgba:-",
            "-filter", "Lanczos",
            "-resize", f"{target_w}x{target_h}!",
            "-depth", "8", "rgba:-",
        ],
        input=source.tobytes(),
        stdout=subprocess.PIPE,
        check=True,
    )
    res = np.frombuffer(result.stdout, dtype=np.uint8).reshape((target_h, target_w, 4)).copy()

    if not native_alpha:
        ra = res[:, :, 3:4].astype(np.float32) / 255.0
        rrgb = res[:, :, :3].astype(np.float32)
        mask = ra[:, :, 0] > (4.0 / 255.0)
        unpremul = np.zeros_like(rrgb)
        unpremul[mask] = np.clip(rrgb[mask] / ra[mask], 0, 255)
        res[:, :, :3] = unpremul.astype(np.uint8)
    # 清除极低噪声 alpha
    res[res[:, :, 3] < 8, 3] = 0
    return res


def sharpen_fish_details(rgba: np.ndarray) -> np.ndarray:
    """在最终贴图尺寸增强鱼身局部明暗对比，并保留透明轮廓。"""
    rgb = rgba[:, :, :3].astype(np.float32)
    alpha = rgba[:, :, 3].astype(np.float32) / 255.0
    height, width = alpha.shape
    luma = rgb @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)

    # 3×3 加权模糊排除透明背景的颜色，避免轮廓附近产生白边或黑边。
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
    interior = np.clip((alpha - 0.84) / 0.16, 0.0, 1.0)
    detail = np.clip((luma - blurred) * 0.85, -24.0, 24.0) * interior
    sharpened = rgba.copy()
    sharpened[:, :, :3] = np.rint(np.clip(rgb + detail[:, :, None], 0, 255)).astype(np.uint8)
    return sharpened


def resize_rgb_cover(rgb: np.ndarray, target_w: int, target_h: int) -> np.ndarray:
    h, w, _ = rgb.shape
    proc = subprocess.Popen(
        [
            "magick",
            "-size", f"{w}x{h}", "-depth", "8", "rgb:-",
            "-filter", "Lanczos",
            "-resize", f"{target_w}x{target_h}^",
            "-gravity", "center",
            "-extent", f"{target_w}x{target_h}",
            "-depth", "8", "rgb:-",
        ],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
    )
    out, _ = proc.communicate(rgb.tobytes())
    return np.frombuffer(out, dtype=np.uint8).reshape((target_h, target_w, 3))


def bleed_edge_colors(rgba: np.ndarray, solid_thresh: int = 235, iters: int = 4) -> np.ndarray:
    """用可靠不透明内部像素颜色向外回填半透明边缘与透明背景 RGB，消除缩放与双线性采样白边。"""
    out = rgba.copy()
    rgb = out[:, :, :3].astype(np.float32)
    alpha = out[:, :, 3]
    valid = alpha >= solid_thresh
    if not np.any(valid):
        return out

    filled_rgb = np.where(valid[:, :, None], rgb, 0.0)
    filled_mask = valid.copy()
    for _ in range(iters):
        need = ~filled_mask
        if not np.any(need):
            break
        acc = np.zeros_like(filled_rgb)
        cnt = np.zeros(alpha.shape, dtype=np.float32)
        p_rgb = np.pad(filled_rgb, ((1, 1), (1, 1), (0, 0)), mode="edge")
        p_msk = np.pad(filled_mask.astype(np.float32), ((1, 1), (1, 1)), mode="constant")
        h, w = alpha.shape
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

    # 对低/中半透明像素和透明像素全面替换为回填色，杜绝白底残留。
    replace = (~valid) & filled_mask
    out[:, :, :3][replace] = np.clip(np.rint(filled_rgb[replace]), 0, 255).astype(np.uint8)
    return out


def cutout_white_bg(cell_rgb: np.ndarray, white_thresh: int = 232, sat_thresh: int = 24,
                    remove_interior_white: bool = False, erode_px: int = 0,
                    fringe_px: int = 2, bleed_rgb: bool = False, *, trim: bool = True) -> np.ndarray:
    """
    从四周边缘向内 BFS 泛洪消除纯白背景，保护鱼体内部的白色花纹/腹部（如鲨鱼白腹、小丑鱼白条纹）。
    对枝叶/沉木等镂空物体可开启 remove_interior_white 同步抠除内部封闭纯白洞口。
    并对交界处做柔化去白边（color decontamination）与可选的边缘色回填。
    """
    h, w, _ = cell_rgb.shape
    r = cell_rgb[:, :, 0].astype(np.int16)
    g = cell_rgb[:, :, 1].astype(np.int16)
    b = cell_rgb[:, :, 2].astype(np.int16)
    lum = (r + g + b) // 3
    sat = np.maximum(np.maximum(r, g), b) - np.minimum(np.minimum(r, g), b)

    is_bg_candidate = (lum >= white_thresh) & (sat <= sat_thresh)
    visited = np.zeros((h, w), dtype=bool)
    q = deque()

    # 四条边框作为泛洪种子
    for x in range(w):
        for y in (0, h - 1):
            if is_bg_candidate[y, x] and not visited[y, x]:
                visited[y, x] = True
                q.append((y, x))
    for y in range(h):
        for x in (0, w - 1):
            if is_bg_candidate[y, x] and not visited[y, x]:
                visited[y, x] = True
                q.append((y, x))

    while q:
        cy, cx = q.popleft()
        for ny, nx in ((cy - 1, cx), (cy + 1, cx), (cy, cx - 1), (cy, cx + 1)):
            if 0 <= ny < h and 0 <= nx < w and not visited[ny, nx] and is_bg_candidate[ny, nx]:
                visited[ny, nx] = True
                q.append((ny, nx))

    if remove_interior_white:
        visited = visited | ((lum >= 240) & (sat <= 14))

    # 对高分辨率 JPEG 白底原图可轻微腐蚀 1~2px，切掉压缩产生的亮白外沿振铃。
    for _ in range(erode_px):
        up = np.pad(visited[:-1, :], ((1, 0), (0, 0)), constant_values=True)
        dn = np.pad(visited[1:, :], ((0, 1), (0, 0)), constant_values=True)
        lt = np.pad(visited[:, :-1], ((0, 0), (1, 0)), constant_values=True)
        rt = np.pad(visited[:, 1:], ((0, 0), (0, 1)), constant_values=True)
        visited = visited | up | dn | lt | rt

    alpha = np.where(visited, 0, 255).astype(np.uint8)

    # 寻找紧贴背景的过渡边缘，抑制残留白边
    bg_dilated = visited.copy()
    for _ in range(fringe_px):
        up = np.pad(bg_dilated[:-1, :], ((1, 0), (0, 0)), constant_values=True)
        dn = np.pad(bg_dilated[1:, :], ((0, 1), (0, 0)), constant_values=True)
        lt = np.pad(bg_dilated[:, :-1], ((0, 0), (1, 0)), constant_values=True)
        rt = np.pad(bg_dilated[:, 1:], ((0, 0), (0, 1)), constant_values=True)
        bg_dilated = bg_dilated | up | dn | lt | rt

    fringe = bg_dilated & (~visited)
    out_rgb = cell_rgb.copy().astype(np.float32)

    # 对边缘高亮度低饱和度像素，按与白色距离做柔和半透明 + 色彩反混
    dist_white = np.sqrt(((255.0 - out_rgb) ** 2).sum(axis=2))  # 0..441
    edge_soft = fringe & (dist_white < 95.0)
    if np.any(edge_soft):
        a_f = np.clip((dist_white[edge_soft] - 12.0) / 83.0, 0.0, 1.0)
        alpha[edge_soft] = (a_f * 255.0).astype(np.uint8)
        # 反解纯白混合：C_fg = (C_obs - (1 - a)*255) / max(a, 0.25)
        a_safe = np.maximum(a_f, 0.25)[:, None]
        out_rgb[edge_soft] = np.clip(
            (out_rgb[edge_soft] - (1.0 - a_f[:, None]) * 255.0) / a_safe, 0.0, 255.0
        )

    rgba = np.dstack([out_rgb.astype(np.uint8), alpha])
    if trim:
        rgba = trim_rgba(rgba)
    if bleed_rgb:
        rgba = bleed_edge_colors(rgba, solid_thresh=240, iters=max(4, fringe_px + 2))
    return rgba


def cutout_black_bg(cell_rgb: np.ndarray, black_thresh: int = 20) -> np.ndarray:
    """从四周泛洪消除纯黑背景（用于黑底水晶虾等不透明生物）。"""
    h, w, _ = cell_rgb.shape
    max_c = cell_rgb.max(axis=2)
    is_bg_candidate = max_c <= black_thresh
    visited = np.zeros((h, w), dtype=bool)
    q = deque()
    for x in range(w):
        for y in (0, h - 1):
            if is_bg_candidate[y, x] and not visited[y, x]:
                visited[y, x] = True
                q.append((y, x))
    for y in range(h):
        for x in (0, w - 1):
            if is_bg_candidate[y, x] and not visited[y, x]:
                visited[y, x] = True
                q.append((y, x))
    while q:
        cy, cx = q.popleft()
        for ny, nx in ((cy - 1, cx), (cy + 1, cx), (cy, cx - 1), (cy, cx + 1)):
            if 0 <= ny < h and 0 <= nx < w and not visited[ny, nx] and is_bg_candidate[ny, nx]:
                visited[ny, nx] = True
                q.append((ny, nx))
    alpha = np.where(visited, 0, 255).astype(np.uint8)
    # 边缘平滑
    soft = (~visited) & (max_c < 45)
    alpha[soft] = np.clip((max_c[soft].astype(np.float32) / 45.0) * 255.0, 0, 255).astype(np.uint8)
    rgba = np.dstack([cell_rgb, alpha])
    return trim_rgba(rgba)


def trim_rgba(rgba: np.ndarray, pad: int = 2) -> np.ndarray:
    ys, xs = np.where(rgba[:, :, 3] > 16)
    if len(xs) == 0:
        return rgba
    y0 = max(0, int(ys.min()) - pad)
    y1 = min(rgba.shape[0], int(ys.max()) + 1 + pad)
    x0 = max(0, int(xs.min()) - pad)
    x1 = min(rgba.shape[1], int(xs.max()) + 1 + pad)
    return rgba[y0:y1, x0:x1]


def trim_black_additive(rgb: np.ndarray, thresh: int = 12, pad: int = 2) -> np.ndarray:
    mask = rgb.max(axis=2) > thresh
    ys, xs = np.where(mask)
    if len(xs) == 0:
        return rgb
    y0 = max(0, int(ys.min()) - pad)
    y1 = min(rgb.shape[0], int(ys.max()) + 1 + pad)
    x0 = max(0, int(xs.min()) - pad)
    x1 = min(rgb.shape[1], int(xs.max()) + 1 + pad)
    out = rgb[y0:y1, x0:x1].copy()
    # 压黑底噪，保证加色叠加背景干净
    out[out.max(axis=2) <= thresh] = 0
    return out


def fit_size(w: int, h: int, max_w: int, max_h: int) -> tuple[int, int]:
    scale = min(max_w / w, max_h / h)
    return max(4, int(round(w * scale))), max(4, int(round(h * scale)))


BAYER4 = (
    np.array(
        [
            [0, 8, 2, 10],
            [12, 4, 14, 6],
            [3, 11, 1, 9],
            [15, 7, 13, 5],
        ],
        dtype=np.float32,
    )
    / 16.0
    - 0.5
)


def dither_rgb565(rgb: np.ndarray) -> np.ndarray:
    """在转 RGB565 前叠加 4x4 有序抖动（R/B 步长 8，G 步长 4），消除水体与硬景色带。"""
    h, w, _ = rgb.shape
    tile = np.tile(BAYER4, ((h + 3) // 4, (w + 3) // 4))[:h, :w]
    out = rgb.astype(np.float32)
    out[:, :, 0] += tile * 8.0
    out[:, :, 1] += tile * 4.0
    out[:, :, 2] += tile * 8.0
    return np.clip(np.rint(out), 0, 255).astype(np.uint8)


def to_rgb565_bytes(rgb: np.ndarray, *, dither: bool = False) -> bytes:
    src = dither_rgb565(rgb) if dither else rgb
    r = (src[:, :, 0].astype(np.uint16) & 0xF8) << 8
    g = (src[:, :, 1].astype(np.uint16) & 0xFC) << 3
    b = (src[:, :, 2].astype(np.uint16)) >> 3
    c = (r | g | b).astype("<u2")
    return c.tobytes()


def split_grid(img: np.ndarray, rows: int, cols: int) -> list[np.ndarray]:
    h, w, _ = img.shape
    cells = []
    for r in range(rows):
        y0 = (r * h) // rows
        y1 = ((r + 1) * h) // rows
        for c in range(cols):
            x0 = (c * w) // cols
            x1 = ((c + 1) * w) // cols
            cells.append(img[y0:y1, x0:x1])
    return cells


def crab_walk_frames(cell: np.ndarray) -> list[np.ndarray]:
    """从同一张红礁蟹原图烘焙站姿和四个向右横移的姿势。"""
    rgba = cutout_white_bg(cell, white_thresh=232, sat_thresh=22,
                           remove_interior_white=True, trim=False)
    # 坐标对应 benthic_sheet.jpg 的左上格。两侧留出腿尖横移的空间。
    source = np.pad(rgba, ((0, 0), (13, 14), (0, 0)))
    width, height = cell.shape[1], cell.shape[0]
    x, y = np.meshgrid(np.arange(-13, width + 14), np.arange(height))

    def cut_layer(points):
        inside = np.zeros(x.shape, dtype=bool)
        for (x0, y0), (x1, y1) in zip(points, points[1:] + points[:1]):
            if y0 != y1:
                crossing = x0 + (y - y0) * ((x1 - x0) / (y1 - y0))
                inside ^= ((y0 > y) != (y1 > y)) & (x < crossing)
        return np.where(inside[..., None], source, 0).astype(np.uint8)

    def sample_layer(layer, source_x, source_y):
        src_x = np.clip(np.rint(source_x + 13).astype(int), 0, source.shape[1] - 1)
        src_y = np.clip(np.rint(source_y).astype(int), 0, height - 1)
        return layer[src_y, src_x]

    body = cut_layer(((0, 0), (421, 0), (421, 213), (329, 213), (304, 218),
                      (274, 233), (248, 250), (172, 250), (150, 233), (120, 218),
                      (91, 213), (0, 213)))
    # 走动时把双钳向内收低，钳根和蟹壳留在原位；站姿沿用原图的举钳姿势。
    claw_points = ((0, 0), (181, 0), (181, 119), (170, 129), (150, 142),
                   (137, 158), (130, 174), (129, 187), (0, 189))
    moving_body = body.copy()
    tucked_claws = []
    claw_root_y = 185
    claw_y = claw_root_y + np.minimum(y - claw_root_y, 0) / 0.76 + np.maximum(y - claw_root_y, 0)
    claw_shift = 22 * np.clip((claw_root_y - claw_y) / 96, 0.0, 1.0)
    for inward in (1, -1):
        points = claw_points if inward == 1 else tuple((width - px, py) for px, py in claw_points)
        claw = cut_layer(points)
        moving_body[claw[..., 3] > 0] = 0
        tucked_claws.append(sample_layer(claw, x - inward * claw_shift, claw_y))
    for claw in tucked_claws:
        np.copyto(moving_body, claw, where=(moving_body[..., 3:4] == 0) & (claw[..., 3:4] > 0))

    # 按远到近切出左侧三条可见的步足，右侧复用同一只蟹的腿部纹理。
    legs = (
        (225, 305, ((160, 219), (130, 213), (82, 213), (48, 235), (22, 265),
                    (17, 310), (31, 311), (53, 274), (84, 238), (160, 240))),
        (238, 342, ((171, 231), (111, 225), (74, 231), (58, 253), (45, 292),
                    (47, 331), (60, 350), (71, 347), (66, 307), (88, 259),
                    (122, 253), (174, 248))),
        (239, 341, ((179, 228), (147, 229), (113, 241), (103, 250), (101, 282),
                    (107, 310), (135, 343), (154, 347), (158, 339), (129, 310),
                    (126, 278), (127, 260), (157, 256), (180, 242))),
    )
    layers = [(root_y, tip_y, cut_layer(points)) for root_y, tip_y, points in legs]
    # 支撑脚随身体横移相对向后扫，另一组向前抬脚；两次换重都有落地帧。
    poses = (
        ((0, 0), (0, 0)),
        ((27, 0), (-27, 0)),
        ((0, 0), (0, 34)),
        ((-27, 0), (27, 0)),
        ((0, 34), (0, 0)),
    )
    frames = []
    for index, pose in enumerate(poses):
        frame = np.zeros_like(source)
        for side in (0, 1):
            for leg_index, (root_y, tip_y, layer) in enumerate(layers):
                slide, lift = pose[(leg_index + side) % 2]
                scale_y = 1.0 - lift / (tip_y - root_y)
                source_y = root_y + np.where(y > root_y, (y - root_y) / scale_y, y - root_y)
                weight = np.clip((source_y - root_y) / (tip_y - root_y), 0.0, 1.0)
                source_x = x - slide * weight
                if side:
                    source_x = width - 1 - source_x
                leg = sample_layer(layer, source_x, source_y)
                np.copyto(frame, leg, where=leg[..., 3:4] > 0)
        pose_body = body if index == 0 else moving_body
        np.copyto(frame, pose_body, where=pose_body[..., 3:4] > 0)
        # 统一 448x280 画布，缩至 32x20 时脚端靠画布底部，以底边对齐沙面。
        frames.append(frame[70:350])
    return frames


def clam_breath_frames(cell: np.ndarray) -> list[np.ndarray]:
    """从同一只张口贝壳生成六档开合，下壳始终贴在同一位置。"""
    rgba = cutout_white_bg(cell, white_thresh=232, sat_thresh=22, trim=False)
    x = np.arange(rgba.shape[1])
    y = np.arange(rgba.shape[0])[:, None]
    # benthic_sheet.jpg 中下格的上下唇走向，嘴角处收小位移。
    lip_x = (42, 55, 82, 115, 158, 211, 262, 311, 351, 373, 380)
    upper = np.interp(x, lip_x, (214, 211, 206, 197, 188, 177, 174, 167, 164, 165, 171))
    lower = np.interp(x, lip_x, (215, 239, 239, 250, 249, 247, 236, 226, 210, 205, 174))
    gap = lower - upper
    frames = []
    for opening in np.linspace(0.0, 1.0, 6):
        shift = (1.0 - opening) * gap * 0.96
        lid = upper + shift
        # 上盖向下转，唇间随之收窄。下唇以下的像素保持原位。
        mouth_y = upper + (y - lid) / (1.0 - 0.96 * (1.0 - opening))
        source_y = np.where(y <= lid, y - shift, np.where(y >= lower, y, mouth_y))
        rows = np.clip(np.rint(source_y).astype(int), 0, rgba.shape[0] - 1)
        frames.append(rgba[rows, x][84:336, 28:392])
    return frames


def main():
    os.makedirs(OUT_SPIFFS_DIR, exist_ok=True)
    os.makedirs(PREVIEW_DIR, exist_ok=True)

    # (id, mip_level, name, width, height, fmt, payload_bytes, preview_rgba_or_rgb)
    records = []

    def add_bg(aid: int, name: str, filename: str, *, crop_top: int = 0):
        rgb = load_rgb(os.path.join(RAW_DIR, filename))[crop_top:]
        resized = resize_rgb_cover(rgb, 320, 240)
        records.append((aid, 0, name, 320, 240, FMT_RGB565, to_rgb565_bytes(resized, dither=True), resized))

    def add_sprite_rgba(aid: int, name: str, rgba: np.ndarray, max_w: int, max_h: int,
                        *, native_alpha: bool = False, sharpen: bool = False,
                        mip_level: int = 0, dither: bool = False, bleed_after: bool = False):
        tw, th = fit_size(rgba.shape[1], rgba.shape[0], max_w, max_h)
        scaled = resize_rgba_lanczos(rgba, tw, th, native_alpha=native_alpha)
        if bleed_after:
            scaled = bleed_edge_colors(scaled, solid_thresh=232, iters=3)
        if sharpen:
            scaled = sharpen_fish_details(scaled)
        payload = to_rgb565_bytes(scaled[:, :, :3], dither=dither) + scaled[:, :, 3].tobytes()
        records.append((aid, mip_level, name, tw, th, FMT_RGB565_A8, payload, scaled))

    def add_sprite_white(aid: int, name: str, cell: np.ndarray, max_w: int, max_h: int,
                         white_thresh: int = 232, sat_thresh: int = 24,
                         remove_interior_white: bool = False, *, is_fish: bool = False,
                         dither: bool = False):
        rgba = cutout_white_bg(cell, white_thresh=white_thresh, sat_thresh=sat_thresh,
                               remove_interior_white=remove_interior_white)
        add_sprite_rgba(aid, name, rgba, max_w, max_h, native_alpha=is_fish, sharpen=is_fish,
                        mip_level=0, dither=dither)
        if is_fish:
            # L0 (2x) 仅用于近景高倍缩放，跳过锐化避免产生高频噪点。
            add_sprite_rgba(aid, f"{name}_L0", rgba, max_w * 2, max_h * 2,
                            native_alpha=True, sharpen=False, mip_level=1, dither=False)

    def add_sprite_black(aid: int, name: str, cell: np.ndarray, max_w: int, max_h: int):
        rgba = cutout_black_bg(cell)
        add_sprite_rgba(aid, name, rgba, max_w, max_h)

    def add_sprite_additive(aid: int, name: str, cell: np.ndarray, max_w: int, max_h: int):
        trimmed = trim_black_additive(cell, thresh=14)
        tw, th = fit_size(trimmed.shape[1], trimmed.shape[0], max_w, max_h)
        # 用 rgba Lanczos 缩放再取 RGB
        rgba_tmp = np.dstack([trimmed, np.full((trimmed.shape[0], trimmed.shape[1], 1), 255, dtype=np.uint8)])
        scaled_rgb = resize_rgba_lanczos(rgba_tmp, tw, th)[:, :, :3]
        scaled_rgb[scaled_rgb.max(axis=2) <= 10] = 0
        payload = to_rgb565_bytes(scaled_rgb)
        records.append((aid, 0, name, tw, th, FMT_RGB565_ADD, payload, scaled_rgb))

    # 0-1: 背景
    # 从水线下方取景，让淡水缸的水面铺满画面顶部。
    add_bg(0, "BG_PLANTED_TANK", "bg_planted_tank.jpg", crop_top=38)
    add_bg(1, "BG_CORAL_REEF", "bg_coral_reef.jpg")

    # 2-7: 淡水写实鱼 (6)
    fw_cells = split_grid(load_rgb(os.path.join(RAW_DIR, "fish_freshwater_sheet.jpg")), 2, 3)
    fw_specs = [
        (2, "FISH_NEON_TETRA", 26, 15),
        (3, "FISH_ANGELFISH", 34, 38),
        (4, "FISH_DISCUS", 36, 34),
        (5, "FISH_GOLDFISH", 38, 28),
        (6, "FISH_GUPPY", 30, 18),
        (7, "FISH_CORYDORAS", 28, 16),
    ]
    for (aid, name, mw, mh), cell in zip(fw_specs, fw_cells):
        add_sprite_white(aid, name, cell, mw, mh, white_thresh=232, sat_thresh=22, is_fish=True)

    # 8-13: 海水写实鱼 (6)
    sw_cells = split_grid(load_rgb(os.path.join(RAW_DIR, "fish_marine_sheet.jpg")), 2, 3)
    sw_specs = [
        (8, "FISH_CLOWNFISH", 30, 18),
        (9, "FISH_BLUE_TANG", 38, 22),
        (10, "FISH_YELLOW_TANG", 34, 26),
        (11, "FISH_BUTTERFLYFISH", 34, 28),
        (12, "FISH_BOXFISH", 28, 18),
        (13, "FISH_CARDINALFISH", 32, 26),
    ]
    for (aid, name, mw, mh), cell in zip(sw_specs, sw_cells):
        add_sprite_white(aid, name, cell, mw, mh, white_thresh=232, sat_thresh=22, is_fish=True)

    # 14-16: 半透明发光水母 (加色) + 水晶虾 (黑底抠图)
    glow_cells = split_grid(load_rgb(os.path.join(RAW_DIR, "creatures_glow_sheet.jpg")), 1, 3)
    add_sprite_additive(14, "CREATURE_MOON_JELLY", glow_cells[0], 30, 40)
    add_sprite_additive(15, "CREATURE_SEA_NETTLE", glow_cells[1], 28, 48)
    add_sprite_black(16, "CREATURE_RED_SHRIMP", glow_cells[2], 24, 16)

    # 17-18: 掠食鲨鱼双姿态 (巡航 + 扑咬)：1x L1 + 2x L0 高清 Mip，彻底去白边并保留皮肤/鳃裂/牙齿细节
    shark_cells = split_grid(load_rgb(os.path.join(RAW_DIR, "shark_sheet.jpg")), 2, 1)
    for aid, name, cell, mw, mh in (
        (17, "SHARK_CRUISE", shark_cells[0], 112, 46),
        (18, "SHARK_BITE", shark_cells[1], 112, 48),
    ):
        rgba = cutout_white_bg(cell, white_thresh=228, sat_thresh=24,
                               erode_px=2, fringe_px=4, bleed_rgb=True)
        add_sprite_rgba(aid, name, rgba, mw, mh, native_alpha=True, sharpen=True,
                        mip_level=0, bleed_after=True)
        add_sprite_rgba(aid, f"{name}_L0", rgba, mw * 2, mh * 2, native_alpha=True, sharpen=False,
                        mip_level=1, bleed_after=True)

    # 19-24: 水草与海葵 (6)
    plant_cells = split_grid(load_rgb(os.path.join(RAW_DIR, "plants_sheet.jpg")), 2, 3)
    plant_specs = [
        (19, "PLANT_AMAZON_SWORD", 60, 52),
        (20, "PLANT_VALLISNERIA", 46, 94),
        (21, "PLANT_RED_ROTALA", 52, 64),
        (22, "PLANT_ANUBIAS", 48, 40),
        (23, "PLANT_JAVA_FERN", 58, 50),
        (24, "PLANT_ANEMONE", 52, 46),
    ]
    for (aid, name, mw, mh), cell in zip(plant_specs, plant_cells):
        add_sprite_white(aid, name, cell, mw, mh, white_thresh=232, sat_thresh=22,
                         remove_interior_white=True)

    # 25-30: 石景与沉木 (6)
    rock_cells = split_grid(load_rgb(os.path.join(RAW_DIR, "hardscape_sheet.jpg")), 2, 3)
    rock_specs = [
        (25, "ROCK_SEIRYU", 66, 62, False),
        (26, "ROCK_DRAGON", 56, 62, True),
        (27, "ROCK_DRIFTWOOD", 88, 66, True),
        (28, "ROCK_PEBBLES", 64, 34, False),
        (29, "ROCK_ARCH", 76, 44, True),
        (30, "ROCK_REEF", 72, 50, True),
    ]
    for (aid, name, mw, mh, rm_in), cell in zip(rock_specs, rock_cells):
        add_sprite_white(aid, name, cell, mw, mh, white_thresh=234, sat_thresh=20,
                         remove_interior_white=rm_in, dither=True)

    # 31-36: 沙滩底栖生物 (螃蟹双步态、海螺、闭合贝壳、张口贝壳、透视海星)
    benthic_v1 = split_grid(load_rgb(os.path.join(RAW_DIR, "benthic_sheet.jpg")), 2, 3)
    benthic_v2 = split_grid(load_rgb(os.path.join(RAW_DIR, "benthic_sheet_v2.jpg")), 2, 3)
    benthic_specs = [
        (31, "BENTHIC_CRAB_0", 28, 20, benthic_v1[0], True),
        (32, "BENTHIC_CRAB_1", 28, 20, benthic_v1[1], True),
        (33, "BENTHIC_CONCH", 24, 18, benthic_v1[2], False),
        (34, "BENTHIC_CLAM_CLOSED", 22, 18, benthic_v1[3], False),
        (35, "BENTHIC_CLAM_OPEN", 24, 18, benthic_v1[4], False),
        (36, "BENTHIC_STARFISH", 26, 16, benthic_v2[5], False),
    ]
    for aid, name, mw, mh, cell, rm_in in benthic_specs:
        add_sprite_white(aid, name, cell, mw, mh, white_thresh=232, sat_thresh=22,
                         remove_interior_white=rm_in)

    # 37: 巨型鲸鲨（母鲸鲨 1.15x 超大震撼比例，小鲸鲨 0.44x 跟随伴游）
    ws_img = load_rgb(os.path.join(RAW_DIR, "whale_shark.jpg"))
    add_sprite_white(37, "WHALE_SHARK", ws_img, 172, 64, white_thresh=238, sat_thresh=16)

    # 38-43: 带透明底的海水礁景和新增鱼种
    marine_rgba_specs = [
        (38, "CORAL_SEA_FAN", "coral_sea_fan.png", 80, 64, False),
        (39, "CORAL_ACROPORA", "coral_acropora.png", 66, 46, False),
        (40, "FISH_EMPEROR_ANGELFISH", "fish_emperor_angelfish.png", 40, 30, True),
        (41, "FISH_ROYAL_GRAMMA", "fish_royal_gramma.png", 32, 18, True),
        (42, "FISH_PURPLE_FIREFISH", "fish_purple_firefish.png", 34, 20, True),
        (43, "FISH_FLAME_HAWKFISH", "fish_flame_hawkfish.png", 30, 18, True),
    ]
    for aid, name, filename, mw, mh, is_fish in marine_rgba_specs:
        rgba = trim_rgba(load_rgb(os.path.join(RAW_DIR, filename), include_alpha=True))
        add_sprite_rgba(aid, name, rgba, mw, mh, native_alpha=True, sharpen=is_fish,
                        mip_level=0, dither=not is_fish)
        if is_fish:
            add_sprite_rgba(aid, f"{name}_L0", rgba, mw * 2, mh * 2,
                            native_alpha=True, sharpen=False, mip_level=1, dither=False)

    crab_names = ("BENTHIC_CRAB_IDLE", "BENTHIC_CRAB_STEP_0", "BENTHIC_CRAB_STEP_1",
                  "BENTHIC_CRAB_STEP_2", "BENTHIC_CRAB_STEP_3")
    for aid, (name, rgba) in enumerate(zip(crab_names, crab_walk_frames(benthic_v1[0])), start=44):
        add_sprite_rgba(aid, name, rgba, 32, 20, native_alpha=True, sharpen=True)
        add_sprite_rgba(aid, f"{name}_L0", rgba, 64, 40, native_alpha=True, mip_level=1)

    for frame, rgba in enumerate(clam_breath_frames(benthic_v1[4])):
        aid = 49 + frame
        name = f"BENTHIC_CLAM_BREATH_{frame}"
        add_sprite_rgba(aid, name, rgba, 26, 18, native_alpha=True, sharpen=True)
        add_sprite_rgba(aid, f"{name}_L0", rgba, 52, 36, native_alpha=True, mip_level=1)

    # 写入二进制包 aquarium.pak
    header_size = 8 + len(records) * 16
    offset = header_size
    table_bytes = bytearray()
    data_bytes = bytearray()

    for aid, mip, name, w, h, fmt, payload, _ in records:
        table_bytes += struct.pack("<HHHBBII", aid, w, h, fmt, mip, offset, len(payload))
        data_bytes += payload
        offset += len(payload)
        print(f"  [{aid:2d} m{mip}] {name:24s} {w:3d}x{h:3d} fmt={fmt} size={len(payload):6d} B")

    with open(OUT_PAK, "wb") as f:
        f.write(b"AQPK")
        f.write(struct.pack("<HH", 1, len(records)))
        f.write(table_bytes)
        f.write(data_bytes)

    total_kb = os.path.getsize(OUT_PAK) / 1024.0
    print(f"\nPacked {len(records)} assets -> {OUT_PAK} ({total_kb:.1f} KB)")

    # 生成一张模拟 320x240 实机效果的质检预览图（把所有抠好的精灵贴到深水背景上，放大 2x 查看无白边）
    bg = records[1][7].copy().astype(np.float32)  # 用蓝色海水缸作质检底图
    canvas = np.zeros((240 * 2, 320 * 2, 3), dtype=np.float32)
    # 铺满深海蓝做 640x480 质检板
    canvas[:, :, 0] = 14
    canvas[:, :, 1] = 48
    canvas[:, :, 2] = 92

    def blit_preview(dst: np.ndarray, img: np.ndarray, fmt: int, x: int, y: int):
        h, w = img.shape[:2]
        if y + h > dst.shape[0] or x + w > dst.shape[1]:
            return
        roi = dst[y:y + h, x:x + w]
        if fmt == FMT_RGB565_A8:
            a = img[:, :, 3:4].astype(np.float32) / 255.0
            dst[y:y + h, x:x + w] = img[:, :, :3].astype(np.float32) * a + roi * (1.0 - a)
        elif fmt == FMT_RGB565_ADD:
            dst[y:y + h, x:x + w] = np.clip(roi + img.astype(np.float32), 0, 255)

    cx, cy, row_h = 12, 12, 0
    for aid, mip, name, w, h, fmt, _, prev in records:
        if fmt == FMT_RGB565 or mip != 0:
            continue
        if cx + w + 10 > canvas.shape[1]:
            cx = 12
            cy += row_h + 12
            row_h = 0
        blit_preview(canvas, prev, fmt, cx, cy)
        cx += w + 10
        row_h = max(row_h, h)

    preview_path = os.path.join(PREVIEW_DIR, "cutout_qc_board.png")
    save_rgb(np.clip(canvas, 0, 255), preview_path)
    print(f"Saved cutout QC preview -> {preview_path}")


if __name__ == "__main__":
    main()
