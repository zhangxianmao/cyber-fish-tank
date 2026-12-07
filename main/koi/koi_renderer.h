#pragma once

#include "gfx/canvas.h"
#include "koi_assets.h"
#include "koi_spine.h"

#include <cstdint>

namespace koi {

// 绘制单条弯曲锦鲤的池底偏移投影、独立双胸鳍与脊柱弯曲躯干（限定在 [clip_y0, clip_y1) 水平带内）
void RenderKoiBand(gfx::Canvas& canvas, const KoiFish& fish, const KoiAssetStore& store,
                   int clip_y0, int clip_y1);

// 绘制带行活跃区间优化的前景太湖石檐、青苔、红枫、松枝与青石驳岸遮挡层
void RenderPondForegroundBand(gfx::Canvas& canvas, const KoiAssetStore& store,
                              int clip_y0, int clip_y1);

// 绘制旋转/缩放的植物前景精灵（荷叶、睡莲、飘落红枫叶）及其柔和水中投影
void RenderBotanicalBand(gfx::Canvas& canvas, const KoiAsset& sprite,
                         float cx, float cy, float rot_rad, float scale,
                         bool draw_shadow, uint8_t global_alpha,
                         int clip_y0, int clip_y1);

}  // namespace koi
