#include "koi_renderer.h"

#include <algorithm>
#include <cmath>
#include <esp_attr.h>

namespace koi {

namespace {

// 深潭墨青水雾基色（用于深水层锦鲤颜色衰减）
constexpr uint16_t kDeepPondHazeColor = gfx::Rgb565(10, 26, 32);
constexpr uint16_t kBottomShadowColor = gfx::Rgb565(3, 9, 12);

// 8 种锦鲤对应的半透明胸鳍主色调
constexpr uint16_t kSpeciesFinTint[8] = {
    gfx::Rgb565(238, 242, 246),  // 0 红白：珍珠白
    gfx::Rgb565(232, 236, 240),  // 1 大正三色：雪白银灰
    gfx::Rgb565(176, 182, 188),  // 2 昭和三色：烟墨银
    gfx::Rgb565(242, 244, 248),  // 3 丹顶：玉白
    gfx::Rgb565(242, 204, 76),   // 4 黄金：流光金
    gfx::Rgb565(242, 244, 248),  // 5 白金：银白
    gfx::Rgb565(230, 170, 124),  // 6 浅黄：淡柿橙白
    gfx::Rgb565(138, 118, 88),   // 7 金鳞墨鲤：古铜烟灰
};

// 沿脊柱 10 节点的暂态半宽（Commit 2 将替换为贴图测量表 + 16 点插值）
constexpr float kNodeHalfV[kSpineNodes] = {
    10.5f, 14.5f, 17.5f, 18.0f, 17.0f, 14.5f, 11.5f, 13.0f, 16.0f, 18.0f,
};

struct TriVertex {
    float x;
    float y;
    float u;
    float v;
};

// 2D 双线性采样（配合离线 bleed_edge_colors 边缘色外扩，彻底杜绝黑/白边晕）
IRAM_ATTR inline void SampleKoiBilinear(const uint32_t* exp_rgb, const uint8_t* alpha,
                                        int sw, int sh, int32_t u_fp, int32_t v_fp,
                                        uint32_t& out_exp_rgb, uint8_t& out_alpha) {
    const int x0 = u_fp >> 16;
    const int y0 = v_fp >> 16;
    if (static_cast<unsigned>(x0) >= static_cast<unsigned>(sw - 1) ||
        static_cast<unsigned>(y0) >= static_cast<unsigned>(sh - 1)) {
        if (static_cast<unsigned>(x0) >= static_cast<unsigned>(sw) ||
            static_cast<unsigned>(y0) >= static_cast<unsigned>(sh)) {
            out_alpha = 0;
            out_exp_rgb = 0;
            return;
        }
        const int idx = y0 * sw + x0;
        out_alpha = alpha[idx];
        out_exp_rgb = exp_rgb[idx];
        return;
    }

    const uint32_t fx = static_cast<uint32_t>((u_fp >> 11) & 31);  // 0..31
    const uint32_t fy = static_cast<uint32_t>((v_fp >> 11) & 31);  // 0..31
    const uint32_t ix = 32 - fx;
    const uint32_t iy = 32 - fy;

    const int idx00 = y0 * sw + x0;
    const int idx10 = idx00 + 1;
    const int idx01 = idx00 + sw;
    const int idx11 = idx01 + 1;

    const uint32_t a00 = alpha[idx00];
    const uint32_t a10 = alpha[idx10];
    const uint32_t a01 = alpha[idx01];
    const uint32_t a11 = alpha[idx11];
    if ((a00 | a10 | a01 | a11) == 0) {
        out_alpha = 0;
        out_exp_rgb = 0;
        return;
    }

    const uint32_t a_sum = a00 * (ix * iy) + a10 * (fx * iy) + a01 * (ix * fy) + a11 * (fx * fy);
    out_alpha = static_cast<uint8_t>((a_sum + 512) >> 10);
    if (out_alpha <= 6) {
        out_alpha = 0;
        out_exp_rgb = 0;
        return;
    }

    // 离线已做过 bleed_edge_colors 边缘外扩，直接 2D 双线性插值即纯净无白边
    const uint32_t c0 = ((exp_rgb[idx00] * ix + exp_rgb[idx10] * fx) >> 5) & gfx::detail::kRgb565BlendMask;
    const uint32_t c1 = ((exp_rgb[idx01] * ix + exp_rgb[idx11] * fx) >> 5) & gfx::detail::kRgb565BlendMask;
    out_exp_rgb = ((c0 * iy + c1 * fy) >> 5) & gfx::detail::kRgb565BlendMask;
}

// 严格无缝（半开像素中心）连续鱼身剪影阴影光栅化：用真实弯曲鱼形投射池底柔影，彻底消除圆圈感
IRAM_ATTR void RasterizeKoiShadowTriangle(uint16_t* dst, int dst_w,
                                          const TriVertex& v0, const TriVertex& v1, const TriVertex& v2,
                                          const uint8_t* alpha, int sw, int sh,
                                          uint32_t shadow_exp, uint32_t shadow_strength,
                                          int clip_y0, int clip_y1) {
    const float det = (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    if (std::fabs(det) < 1e-3f) return;
    const float inv_det = 1.0f / det;

    const float du_dx = ((v1.u - v0.u) * (v2.y - v0.y) - (v2.u - v0.u) * (v1.y - v0.y)) * inv_det;
    const float du_dy = ((v2.u - v0.u) * (v1.x - v0.x) - (v1.u - v0.u) * (v2.x - v0.x)) * inv_det;
    const float dv_dx = ((v1.v - v0.v) * (v2.y - v0.y) - (v2.v - v0.v) * (v1.y - v0.y)) * inv_det;
    const float dv_dy = ((v2.v - v0.v) * (v1.x - v0.x) - (v1.v - v0.v) * (v2.x - v0.x)) * inv_det;

    const int32_t du_fp = static_cast<int32_t>(du_dx * 65536.0f);
    const int32_t dv_fp = static_cast<int32_t>(dv_dx * 65536.0f);

    const float min_y = std::min({v0.y, v1.y, v2.y});
    const float max_y = std::max({v0.y, v1.y, v2.y});
    const int y_start = std::max(clip_y0, static_cast<int>(std::ceilf(min_y - 0.5f)));
    const int y_end = std::min(clip_y1, static_cast<int>(std::ceilf(max_y - 0.5f)));
    if (y_start >= y_end) return;

    const TriVertex* verts[3] = {&v0, &v1, &v2};

    for (int y = y_start; y < y_end; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        float x_hits[2];
        int hit_cnt = 0;

        for (int e = 0; e < 3; ++e) {
            const auto& a = *verts[e];
            const auto& b = *verts[(e + 1) % 3];
            if ((a.y <= py && py < b.y) || (b.y <= py && py < a.y)) {
                const float t = (py - a.y) / (b.y - a.y);
                x_hits[hit_cnt++] = a.x + t * (b.x - a.x);
                if (hit_cnt == 2) break;
            }
        }
        if (hit_cnt < 2) continue;

        float xl = x_hits[0];
        float xr = x_hits[1];
        if (xl > xr) std::swap(xl, xr);

        const int x_start = std::max(0, static_cast<int>(std::ceilf(xl - 0.5f)));
        const int x_end = std::min(dst_w, static_cast<int>(std::ceilf(xr - 0.5f)));
        if (x_start >= x_end) continue;

        const float dx0 = (static_cast<float>(x_start) + 0.5f) - v0.x;
        const float dy0 = py - v0.y;
        int32_t u_fp = static_cast<int32_t>((v0.u + dx0 * du_dx + dy0 * du_dy) * 65536.0f);
        int32_t v_fp = static_cast<int32_t>((v0.v + dx0 * dv_dx + dy0 * dv_dy) * 65536.0f);

        uint16_t* row = dst + y * dst_w;
        for (int x = x_start; x < x_end; ++x) {
            const int sx = u_fp >> 16;
            const int sy = v_fp >> 16;
            u_fp += du_fp;
            v_fp += dv_fp;
            if (static_cast<unsigned>(sx) >= static_cast<unsigned>(sw - 1) ||
                static_cast<unsigned>(sy) >= static_cast<unsigned>(sh - 1)) continue;

            // 2x2 柔边均值采样 alpha，让水底鱼影边缘如真实水下散射般柔和自然
            const int idx = sy * sw + sx;
            const uint32_t a4 = static_cast<uint32_t>(alpha[idx]) + alpha[idx + 1] +
                                alpha[idx + sw] + alpha[idx + sw + 1];
            if (a4 < 32) continue;
            // a4 ∈ [0..1020], shadow_strength ∈ [0..32] -> w ∈ [0..32]
            const uint32_t w = (a4 * shadow_strength) >> 10;
            if (w == 0) continue;

            const uint32_t dst_exp = gfx::detail::ExpandRgb565(row[x]);
            row[x] = gfx::detail::CollapseRgb565(
                gfx::detail::BlendExpandedRgb565(dst_exp, shadow_exp, w));
        }
    }
}

// 严格无缝（半开像素中心）仿射纹理三角形光栅化（含物理菲涅尔水面覆膜反光，让锦鲤真实浸润在水面之下）
IRAM_ATTR void RasterizeKoiTriangle(uint16_t* dst, const uint16_t* pond_bg, int dst_w,
                                    const TriVertex& v0, const TriVertex& v1, const TriVertex& v2,
                                    const uint32_t* exp_rgb, const uint8_t* alpha, int sw, int sh,
                                    uint32_t haze_exp, uint32_t haze_w, uint32_t surface_veil_w,
                                    int clip_y0, int clip_y1) {
    const float det = (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    if (std::fabs(det) < 1e-3f) return;
    const float inv_det = 1.0f / det;

    const float du_dx = ((v1.u - v0.u) * (v2.y - v0.y) - (v2.u - v0.u) * (v1.y - v0.y)) * inv_det;
    const float du_dy = ((v2.u - v0.u) * (v1.x - v0.x) - (v1.u - v0.u) * (v2.x - v0.x)) * inv_det;
    const float dv_dx = ((v1.v - v0.v) * (v2.y - v0.y) - (v2.v - v0.v) * (v1.y - v0.y)) * inv_det;
    const float dv_dy = ((v2.v - v0.v) * (v1.x - v0.x) - (v1.v - v0.v) * (v2.x - v0.x)) * inv_det;

    const int32_t du_fp = static_cast<int32_t>(du_dx * 65536.0f);
    const int32_t dv_fp = static_cast<int32_t>(dv_dx * 65536.0f);

    const float min_y = std::min({v0.y, v1.y, v2.y});
    const float max_y = std::max({v0.y, v1.y, v2.y});
    const int y_start = std::max(clip_y0, static_cast<int>(std::ceilf(min_y - 0.5f)));
    const int y_end = std::min(clip_y1, static_cast<int>(std::ceilf(max_y - 0.5f)));
    if (y_start >= y_end) return;

    const TriVertex* verts[3] = {&v0, &v1, &v2};

    for (int y = y_start; y < y_end; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        float x_hits[2];
        int hit_cnt = 0;

        for (int e = 0; e < 3; ++e) {
            const auto& a = *verts[e];
            const auto& b = *verts[(e + 1) % 3];
            if ((a.y <= py && py < b.y) || (b.y <= py && py < a.y)) {
                const float t = (py - a.y) / (b.y - a.y);
                x_hits[hit_cnt++] = a.x + t * (b.x - a.x);
                if (hit_cnt == 2) break;
            }
        }
        if (hit_cnt < 2) continue;

        float xl = x_hits[0];
        float xr = x_hits[1];
        if (xl > xr) std::swap(xl, xr);

        const int x_start = std::max(0, static_cast<int>(std::ceilf(xl - 0.5f)));
        const int x_end = std::min(dst_w, static_cast<int>(std::ceilf(xr - 0.5f)));
        if (x_start >= x_end) continue;

        const float dx0 = (static_cast<float>(x_start) + 0.5f) - v0.x;
        const float dy0 = py - v0.y;
        int32_t u_fp = static_cast<int32_t>((v0.u + dx0 * du_dx + dy0 * du_dy) * 65536.0f);
        int32_t v_fp = static_cast<int32_t>((v0.v + dx0 * dv_dx + dy0 * dv_dy) * 65536.0f);

        uint16_t* row = dst + y * dst_w;
        const uint16_t* bg_row = pond_bg ? (pond_bg + y * dst_w) : nullptr;
        for (int x = x_start; x < x_end; ++x) {
            uint32_t src_exp = 0;
            uint8_t a = 0;
            SampleKoiBilinear(exp_rgb, alpha, sw, sh, u_fp, v_fp, src_exp, a);
            u_fp += du_fp;
            v_fp += dv_fp;
            if (a == 0) continue;

            // 1) 水下吸收：所有鱼均带基础青潭浸水感，越深越融入墨青深水
            if (haze_w > 0) {
                src_exp = gfx::detail::BlendExpandedRgb565(src_exp, haze_exp, haze_w);
            }

            // 2) 水面菲涅尔表层反光覆膜：保留原池水表层的柔和天光水纹在鱼背之上！
            //    这样鱼看起来是真正“沉在水面之下”，而绝非干巴巴浮在水面之上的贴纸。
            if (bg_row && surface_veil_w > 0) {
                const uint16_t bg_c = bg_row[x];
                // 根据该处水面本身的天光反光明度动态提高覆膜权重（天光越亮处，水镜反光越透在鱼背上）
                const uint32_t bg_lum = ((bg_c >> 5) & 0x3F);  // 0..63
                uint32_t vw = surface_veil_w + (bg_lum > 14 ? ((bg_lum - 14) >> 2) : 0);
                if (vw > 11) vw = 11;  // 最高约 34%，既清晰看见鱼身花纹又极具真实水镜覆膜感
                src_exp = gfx::detail::BlendExpandedRgb565(src_exp, gfx::detail::ExpandRgb565(bg_c), vw);
            }

            if (a >= 250) {
                row[x] = gfx::detail::CollapseRgb565(src_exp);
            } else {
                const uint32_t dst_exp = gfx::detail::ExpandRgb565(row[x]);
                row[x] = gfx::detail::CollapseRgb565(
                    gfx::detail::BlendExpandedRgb565(dst_exp, src_exp, (a + 4) >> 3));
            }
        }
    }
}

// 绘制单侧可旋转着色半透明胸鳍（定点 DDA）
IRAM_ATTR void BlitPectoralFin(gfx::Canvas& canvas, const KoiAsset& fin,
                               float pivot_x, float pivot_y, float angle_rad,
                               float scale, bool mirror_y,
                               uint16_t tint_color, uint32_t haze_exp, uint32_t haze_w,
                               uint8_t alpha_scale, int clip_y0, int clip_y1) {
    if (!fin.rgb565 || !fin.alpha) return;
    const float ca = std::cosf(angle_rad);
    const float sa = std::sinf(angle_rad);
    const float inv_s = 1.0f / std::max(0.15f, scale);

    const float src_ox = 15.8f;
    const float src_oy = 2.0f;
    const float rad = 20.0f * scale;
    const int x0 = std::max(0, static_cast<int>(std::floorf(pivot_x - rad)));
    const int x1 = std::min(canvas.width() - 1, static_cast<int>(std::ceilf(pivot_x + rad)));
    const int y0 = std::max(clip_y0, static_cast<int>(std::floorf(pivot_y - rad)));
    const int y1 = std::min(clip_y1 - 1, static_cast<int>(std::ceilf(pivot_y + rad)));
    if (x0 > x1 || y0 > y1) return;

    const int sw = fin.width;
    const int sh = fin.height;
    const uint32_t tint_r = (tint_color >> 11) & 0x1F;
    const uint32_t tint_g = (tint_color >> 5) & 0x3F;
    const uint32_t tint_b = tint_color & 0x1F;
    uint16_t* pixels = canvas.data();
    const int dst_w = canvas.width();

    const float du_dx = ca * inv_s;
    const float du_dy = sa * inv_s;
    const float dv_dx = (mirror_y ? sa : -sa) * inv_s;
    const float dv_dy = (mirror_y ? -ca : ca) * inv_s;
    const int32_t du_fp = static_cast<int32_t>(du_dx * 65536.0f);
    const int32_t dv_fp = static_cast<int32_t>(dv_dx * 65536.0f);

    for (int y = y0; y <= y1; ++y) {
        const float dy = (static_cast<float>(y) + 0.5f) - pivot_y;
        const float dx0 = (static_cast<float>(x0) + 0.5f) - pivot_x;
        int32_t u_fp = static_cast<int32_t>((src_ox + dx0 * du_dx + dy * du_dy) * 65536.0f);
        int32_t v_fp = static_cast<int32_t>((src_oy + dx0 * dv_dx + dy * dv_dy) * 65536.0f);
        uint16_t* row = pixels + y * dst_w;
        for (int x = x0; x <= x1; ++x) {
            const int sx = u_fp >> 16;
            const int sy = v_fp >> 16;
            u_fp += du_fp;
            v_fp += dv_fp;
            if (static_cast<unsigned>(sx) >= static_cast<unsigned>(sw) ||
                static_cast<unsigned>(sy) >= static_cast<unsigned>(sh)) continue;

            const int idx = sy * sw + sx;
            const uint8_t raw_a = fin.alpha[idx];
            if (raw_a < 10) continue;

            const uint8_t a = static_cast<uint8_t>((static_cast<uint32_t>(raw_a) * alpha_scale) >> 8);
            if (a < 6) continue;

            const uint16_t p = fin.rgb565[idx];
            const uint32_t lum = ((p >> 5) & 0x3F);
            const uint32_t r = (tint_r * lum) >> 6;
            const uint32_t g = (tint_g * lum) >> 6;
            const uint32_t b = (tint_b * lum) >> 6;
            uint32_t col_exp = gfx::detail::ExpandRgb565(
                static_cast<uint16_t>((r << 11) | (g << 5) | b));
            if (haze_w > 0) {
                col_exp = gfx::detail::BlendExpandedRgb565(col_exp, haze_exp, haze_w);
            }
            const uint32_t dst_exp = gfx::detail::ExpandRgb565(row[x]);
            row[x] = gfx::detail::CollapseRgb565(
                gfx::detail::BlendExpandedRgb565(dst_exp, col_exp, (a + 4) >> 3));
        }
    }
}

}  // namespace

void RenderKoiBand(gfx::Canvas& canvas, const KoiFish& fish, const KoiAssetStore& store,
                   int clip_y0, int clip_y1) {
    if (!fish.active || clip_y0 >= clip_y1) return;

    const int species = static_cast<int>(fish.species) & 7;
    const auto* sprite = store.Get(static_cast<KoiAssetId>(static_cast<int>(KoiAssetId::kKoiKohaku) + species));
    const uint32_t* exp_rgb = store.ExpandedKoiColors(species);
    if (!sprite || !sprite->alpha || !exp_rgb) return;

    const float eff_scale = fish.scale * (1.0f - fish.depth * 0.13f);

    // 预计算每个脊柱节点的单位切向与法向
    float nx[kSpineNodes];
    float ny[kSpineNodes];
    for (int i = 0; i < kSpineNodes; ++i) {
        float tx = 0.0f;
        float ty = 0.0f;
        if (i > 0) {
            const float dx = fish.render_x[i - 1] - fish.render_x[i];
            const float dy = fish.render_y[i - 1] - fish.render_y[i];
            const float inv = 1.0f / std::max(0.01f, std::sqrtf(dx * dx + dy * dy));
            tx += dx * inv;
            ty += dy * inv;
        }
        if (i < kSpineNodes - 1) {
            const float dx = fish.render_x[i] - fish.render_x[i + 1];
            const float dy = fish.render_y[i] - fish.render_y[i + 1];
            const float inv = 1.0f / std::max(0.01f, std::sqrtf(dx * dx + dy * dy));
            tx += dx * inv;
            ty += dy * inv;
        }
        const float inv_t = 1.0f / std::max(0.01f, std::sqrtf(tx * tx + ty * ty));
        tx *= inv_t;
        ty *= inv_t;
        nx[i] = -ty;
        ny[i] = tx;
    }

    const float sw_f = static_cast<float>(sprite->width - 1);
    const float mid_v = static_cast<float>(sprite->height) * 0.5f;
    TriVertex top_v[kSpineNodes];
    TriVertex bot_v[kSpineNodes];
    for (int i = 0; i < kSpineNodes; ++i) {
        const float u = sw_f * (1.0f - static_cast<float>(i) / static_cast<float>(kSpineNodes - 1));
        const float hv = kNodeHalfV[i];
        const float hw = hv * eff_scale;
        top_v[i] = {fish.render_x[i] - nx[i] * hw, fish.render_y[i] - ny[i] * hw, u, mid_v - hv};
        bot_v[i] = {fish.render_x[i] + nx[i] * hw, fish.render_y[i] + ny[i] * hw, u, mid_v + hv};
    }

    uint16_t* dst = canvas.data();
    const int dst_w = canvas.width();

    // 1. 真实连贯弯曲鱼身剪影阴影（收紧偏移至 2.2~7.0 px，避免“浮在空中”的悬浮错觉，呈现沉在水体中的纵深感）
    const float sh_off = 2.2f + (1.0f - fish.depth) * 4.8f;
    const float sh_dx = sh_off * 0.72f;
    const float sh_dy = sh_off * 0.90f;
    const uint32_t shadow_exp = gfx::detail::ExpandRgb565(kBottomShadowColor);
    const uint32_t shadow_strength = static_cast<uint32_t>(
        std::clamp(11.5f * (1.0f - fish.depth * 0.55f), 3.0f, 12.0f));

    for (int s = 0; s < kSpineNodes - 1; ++s) {
        TriVertex sa = top_v[s];
        TriVertex sb = bot_v[s];
        TriVertex sc = bot_v[s + 1];
        TriVertex sd = top_v[s + 1];
        sa.x += sh_dx; sa.y += sh_dy;
        sb.x += sh_dx; sb.y += sh_dy;
        sc.x += sh_dx; sc.y += sh_dy;
        sd.x += sh_dx; sd.y += sh_dy;

        const float seg_min_y = std::min({sa.y, sb.y, sc.y, sd.y});
        const float seg_max_y = std::max({sa.y, sb.y, sc.y, sd.y});
        if (seg_max_y < static_cast<float>(clip_y0) || seg_min_y >= static_cast<float>(clip_y1)) {
            continue;
        }
        RasterizeKoiShadowTriangle(dst, dst_w, sa, sb, sc, sprite->alpha,
                                   sprite->width, sprite->height, shadow_exp, shadow_strength,
                                   clip_y0, clip_y1);
        RasterizeKoiShadowTriangle(dst, dst_w, sa, sc, sd, sprite->alpha,
                                   sprite->width, sprite->height, shadow_exp, shadow_strength,
                                   clip_y0, clip_y1);
    }

    // 深水层墨青水雾参数 + 表层水面菲涅尔反光覆膜权重：
    // 即使是最浅层巡游的锦鲤（depth ~ 0.16）也保有至少 8% 水下浸润与 12%+ 水面天光覆膜，彻底消除“浮在水面上”的贴纸感！
    const float haze_t = std::clamp(0.06f + fish.depth * 0.16f + fish.depth * fish.depth * 0.52f, 0.06f, 0.64f);
    const uint32_t haze_w = static_cast<uint32_t>(haze_t * 32.0f + 0.5f);
    const uint32_t haze_exp = gfx::detail::ExpandRgb565(kDeepPondHazeColor);
    // 浅层鱼受表层水镜覆膜约 3~4/32 (~10~13%)，越深越受水体遮蔽覆膜增至 6~7/32 (~20%)
    const uint32_t surface_veil_w = static_cast<uint32_t>(std::clamp(3.2f + fish.depth * 4.5f, 3.0f, 8.0f));
    const auto* pond_bg_asset = store.Get(KoiAssetId::kPondBg);
    const uint16_t* pond_bg_px = pond_bg_asset ? pond_bg_asset->rgb565 : nullptr;

    // 2. 独立双胸鳍（画在躯干下方，从肩部两侧优雅划水）
    if (const auto* fin = store.Get(KoiAssetId::kPectoralFin)) {
        const float sx = fish.render_x[1] * 0.58f + fish.render_x[2] * 0.42f;
        const float sy = fish.render_y[1] * 0.58f + fish.render_y[2] * 0.42f;
        const float body_ang = std::atan2f(fish.render_y[0] - fish.render_y[2],
                                           fish.render_x[0] - fish.render_x[2]);
        const float row_wave = gfx::FastSin(fish.fin_phase) * 0.18f;
        const float turn_bias = std::clamp(fish.turn_rate * 0.15f, -0.16f, 0.16f);
        const float shoulder_off = 5.6f * eff_scale;
        const float fin_scale = eff_scale * 0.86f;
        const uint8_t fin_alpha = static_cast<uint8_t>(192 - static_cast<int>(fish.depth * 68.0f));
        const uint16_t fin_tint = kSpeciesFinTint[species];

        BlitPectoralFin(canvas, *fin,
                        sx + nx[2] * shoulder_off, sy + ny[2] * shoulder_off,
                        body_ang + row_wave - turn_bias, fin_scale, false,
                        fin_tint, haze_exp, haze_w, fin_alpha, clip_y0, clip_y1);
        BlitPectoralFin(canvas, *fin,
                        sx - nx[2] * shoulder_off, sy - ny[2] * shoulder_off,
                        body_ang - row_wave - turn_bias, fin_scale, true,
                        fin_tint, haze_exp, haze_w, fin_alpha, clip_y0, clip_y1);
    }

    // 3. 7 段无缝脊柱弯曲躯干（零白边 + 菲涅尔水面覆膜真实沉水感）
    for (int s = 0; s < kSpineNodes - 1; ++s) {
        const auto& a = top_v[s];
        const auto& b = bot_v[s];
        const auto& c = bot_v[s + 1];
        const auto& d = top_v[s + 1];

        const float seg_min_y = std::min({a.y, b.y, c.y, d.y});
        const float seg_max_y = std::max({a.y, b.y, c.y, d.y});
        if (seg_max_y < static_cast<float>(clip_y0) || seg_min_y >= static_cast<float>(clip_y1)) {
            continue;
        }

        RasterizeKoiTriangle(dst, pond_bg_px, dst_w, a, b, c, exp_rgb, sprite->alpha,
                             sprite->width, sprite->height, haze_exp, haze_w, surface_veil_w,
                             clip_y0, clip_y1);
        RasterizeKoiTriangle(dst, pond_bg_px, dst_w, a, c, d, exp_rgb, sprite->alpha,
                             sprite->width, sprite->height, haze_exp, haze_w, surface_veil_w,
                             clip_y0, clip_y1);
    }
}

IRAM_ATTR void RenderPondForegroundBand(gfx::Canvas& canvas, const KoiAssetStore& store,
                                        int clip_y0, int clip_y1) {
    const auto* fg = store.Get(KoiAssetId::kPondFg);
    const auto* spans = store.FgSpans();
    if (!fg || !fg->rgb565 || !fg->alpha || !spans) return;

    const int w = std::min(canvas.width(), static_cast<int>(fg->width));
    const int y0 = std::max(0, clip_y0);
    const int y1 = std::min(std::min(canvas.height(), static_cast<int>(fg->height)), clip_y1);
    uint16_t* dst = canvas.data();
    const int dst_w = canvas.width();

    for (int y = y0; y < y1; ++y) {
        const auto& row_spans = spans[y];
        if (row_spans.count == 0) continue;

        uint16_t* drow = dst + y * dst_w;
        const uint16_t* srow = fg->rgb565 + y * fg->width;
        const uint8_t* arow = fg->alpha + y * fg->width;

        for (uint8_t s = 0; s < row_spans.count; ++s) {
            const int x_end = std::min(w, static_cast<int>(row_spans.x1[s]));
            for (int x = row_spans.x0[s]; x < x_end; ++x) {
                const uint8_t a = arow[x];
                if (a >= 250) {
                    drow[x] = srow[x];
                } else if (a > 4) {
                    drow[x] = gfx::BlendRgb565(drow[x], srow[x], a);
                }
            }
        }
    }
}

IRAM_ATTR void RenderBotanicalBand(gfx::Canvas& canvas, const KoiAsset& sprite,
                                   float cx, float cy, float rot_rad, float scale,
                                   bool draw_shadow, uint8_t global_alpha,
                                   int clip_y0, int clip_y1) {
    if (!sprite.rgb565 || !sprite.alpha || global_alpha == 0) return;

    const float half_r = static_cast<float>(std::max(sprite.width, sprite.height)) * 0.55f * scale;
    const int min_y = static_cast<int>(std::floorf(cy - half_r - 6.0f));
    const int max_y = static_cast<int>(std::ceilf(cy + half_r + 8.0f));
    if (max_y < clip_y0 || min_y >= clip_y1) return;

    if (draw_shadow) {
        const int rx = std::max(4, static_cast<int>(sprite.width * 0.44f * scale));
        const int ry = std::max(4, static_cast<int>(sprite.height * 0.44f * scale));
        canvas.DrawSoftEllipseShadow(static_cast<int>(cx + 3.0f), static_cast<int>(cy + 4.0f),
                                     rx, ry, kBottomShadowColor, 88, clip_y0, clip_y1);
    }

    const float ca = std::cosf(rot_rad);
    const float sa = std::sinf(rot_rad);
    const float inv_s = 1.0f / std::max(0.15f, scale);
    const float half_w = static_cast<float>(sprite.width) * 0.5f;
    const float half_h = static_cast<float>(sprite.height) * 0.5f;

    const int x0 = std::max(0, static_cast<int>(std::floorf(cx - half_r)));
    const int x1 = std::min(canvas.width() - 1, static_cast<int>(std::ceilf(cx + half_r)));
    const int y0 = std::max(clip_y0, static_cast<int>(std::floorf(cy - half_r)));
    const int y1 = std::min(clip_y1 - 1, static_cast<int>(std::ceilf(cy + half_r)));
    if (x0 > x1 || y0 > y1) return;

    uint16_t* pixels = canvas.data();
    const int dst_w = canvas.width();
    const int sw = sprite.width;
    const int sh = sprite.height;

    const float du_dx = ca * inv_s;
    const float du_dy = sa * inv_s;
    const float dv_dx = -sa * inv_s;
    const float dv_dy = ca * inv_s;
    const int32_t du_fp = static_cast<int32_t>(du_dx * 65536.0f);
    const int32_t dv_fp = static_cast<int32_t>(dv_dx * 65536.0f);

    for (int y = y0; y <= y1; ++y) {
        const float dy = (static_cast<float>(y) + 0.5f) - cy;
        const float dx0 = (static_cast<float>(x0) + 0.5f) - cx;
        int32_t u_fp = static_cast<int32_t>((half_w + dx0 * du_dx + dy * du_dy) * 65536.0f);
        int32_t v_fp = static_cast<int32_t>((half_h + dx0 * dv_dx + dy * dv_dy) * 65536.0f);
        uint16_t* row = pixels + y * dst_w;
        for (int x = x0; x <= x1; ++x) {
            const int ix = u_fp >> 16;
            const int iy = v_fp >> 16;
            u_fp += du_fp;
            v_fp += dv_fp;
            if (static_cast<unsigned>(ix) >= static_cast<unsigned>(sw) ||
                static_cast<unsigned>(iy) >= static_cast<unsigned>(sh)) continue;

            const int idx = iy * sw + ix;
            uint8_t a = sprite.alpha[idx];
            if (a < 8) continue;
            if (global_alpha < 255) {
                a = static_cast<uint8_t>((static_cast<uint32_t>(a) * global_alpha) >> 8);
                if (a < 6) continue;
            }
            if (a >= 250) {
                row[x] = sprite.rgb565[idx];
            } else {
                row[x] = gfx::BlendRgb565(row[x], sprite.rgb565[idx], a);
            }
        }
    }
}

}  // namespace koi
