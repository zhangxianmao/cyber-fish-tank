#include "canvas.h"
#include "board_config.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_log.h>

namespace gfx {

namespace {
constexpr const char* kTag = "Canvas";

// 256 项快速正弦查表（全局静态初始化，双核无锁只读，避免每帧数百次浮点 sinf）
struct SinLut {
    float table[256];
    SinLut() {
        for (int i = 0; i < 256; ++i) {
            table[i] = std::sinf(static_cast<float>(i) * (6.2831853f / 256.0f));
        }
    }
};

const SinLut kSineLut;

/*
 * 函数名称：SampleSineTable
 * 输入参数：rad，弧度角
 * 返回参数：线性插值的正弦值
 * 功能介绍：从 256 项周期表采样
 * 使用说明：供画布热路径及水体效果共用
 */
inline __attribute__((always_inline)) float SampleSineTable(float rad)
{
    constexpr float kScale = 256.0f / 6.2831853f;
    const float pos = rad * kScale;
    const int i0 = static_cast<int>(std::floorf(pos));
    const float frac = pos - static_cast<float>(i0);
    const int idx0 = i0 & 255;
    const int idx1 = (idx0 + 1) & 255;
    return kSineLut.table[idx0] + (kSineLut.table[idx1] - kSineLut.table[idx0]) * frac;
}

struct FishSample {
    uint32_t color;
    uint8_t alpha;
};

struct FishColumn {
    int y_offset;
    uint16_t block_x;
    uint16_t left;
    uint16_t right;
    uint16_t fraction;
};

inline uint32_t PackFishAlpha(unsigned top_left, unsigned top_right,
                              unsigned bottom_left, unsigned bottom_right) {
    return top_left | (top_right << 8) | (bottom_left << 16) | (bottom_right << 24);
}

inline uint32_t ReadFishAlpha(const uint8_t* alpha, int sw, int sh, const FishColumn& col, int sy) {
    const uint8_t* top = sy >= 0 ? alpha + sy * sw : nullptr;
    const uint8_t* bottom = sy + 1 < sh ? alpha + (sy + 1) * sw : nullptr;
    const bool has_left = col.block_x > 0;
    const bool has_right = col.block_x < sw;
    return PackFishAlpha(top && has_left ? top[col.left] : 0,
                         top && has_right ? top[col.right] : 0,
                         bottom && has_left ? bottom[col.left] : 0,
                         bottom && has_right ? bottom[col.right] : 0);
}

inline FishSample FilterFishSamples(FishSample a, FishSample b, unsigned fraction) {
    if (a.alpha == b.alpha) {
        if (a.alpha == 0 || a.color == b.color) return a;
        return {detail::BlendExpandedRgb565(a.color, b.color, (fraction + 4) >> 3), a.alpha};
    }
    const unsigned weight_a = a.alpha * (256 - fraction);
    const unsigned weight_b = b.alpha * fraction;
    const unsigned weight = weight_a + weight_b;
    const auto alpha = static_cast<uint8_t>((weight + 128) >> 8);
    if (weight_a == 0) return {b.color, alpha};
    if (weight_b == 0 || a.color == b.color) return {a.color, alpha};

    // 透明边缘的颜色按覆盖度加权，避免透明像素的黑色渗入轮廓。
    const unsigned color_fraction = (weight_b << 8) / weight;
    return {detail::BlendExpandedRgb565(a.color, b.color, (color_fraction + 4) >> 3), alpha};
}

inline uint32_t ReadFishColor(uint16_t color) {
    return detail::ExpandRgb565(color);
}

inline uint32_t ReadFishColor(uint32_t color) {
    return color;
}

template <typename Color>
inline uint32_t SampleFishColor(const Color* row, const FishColumn& col, unsigned fraction) {
    return detail::BlendExpandedRgb565(ReadFishColor(row[col.left]), ReadFishColor(row[col.right]),
                                       (fraction + 4) >> 3);
}

constexpr uint8_t kSharpWeightY[33] = {
    0, 0, 0, 0, 1, 2, 4, 5, 6, 7, 9, 10, 11, 12, 14, 15, 16,
    17, 18, 20, 21, 22, 23, 25, 26, 27, 28, 30, 31, 32, 32, 32, 32,
};

template <bool kTurning, typename Color>
inline FishSample SampleFish(const Color* rgb, uint32_t alpha, int sw,
                             const FishColumn& col, int sy, uint8_t fy) {
    if (alpha == 0) return {};
    const unsigned fx = col.fraction;
    if (alpha == UINT32_MAX) {
        const unsigned wy = kSharpWeightY[(fy + 4) >> 3];
        if (wy == 0) return {SampleFishColor(rgb + sy * sw, col, fx), 255};
        if (wy >= 32) return {SampleFishColor(rgb + (sy + 1) * sw, col, fx), 255};
        const uint32_t top_c = SampleFishColor(rgb + sy * sw, col, fx);
        const uint32_t bot_c = SampleFishColor(rgb + (sy + 1) * sw, col, fx);
        return {detail::BlendExpandedRgb565(top_c, bot_c, wy), 255};
    }

    const int a0 = alpha & 255;
    const int a1 = (alpha >> 8) & 255;
    const int a2 = (alpha >> 16) & 255;
    const int a3 = alpha >> 24;
    const int top_delta = a1 - a0;
    const int bottom_delta = a3 - a2;
    if constexpr (!kTurning) {
        // RGB565 混合权重以 8 为步长，覆盖度 >=252 时等效为完全覆盖；采用轻锐化双线性兼顾平滑与条纹锐度。
        if ((alpha & 0xfcfcfcfcU) == 0xfcfcfcfcU) {
            const unsigned wy = kSharpWeightY[(fy + 4) >> 3];
            if (wy == 0) return {SampleFishColor(rgb + sy * sw, col, fx), 255};
            if (wy >= 32) return {SampleFishColor(rgb + (sy + 1) * sw, col, fx), 255};
            const uint32_t top_c = SampleFishColor(rgb + sy * sw, col, fx);
            const uint32_t bot_c = SampleFishColor(rgb + (sy + 1) * sw, col, fx);
            return {detail::BlendExpandedRgb565(top_c, bot_c, wy), 255};
        }
    }

    const unsigned top_alpha = a0 * 256 + top_delta * static_cast<int>(fx);
    const unsigned bottom_alpha = a2 * 256 + bottom_delta * static_cast<int>(fx);
    const unsigned top_coverage = top_alpha * (256 - fy);
    const unsigned bottom_coverage = bottom_alpha * fy;
    const auto coverage = static_cast<uint8_t>((top_coverage + bottom_coverage + 32768) >> 16);
    if (coverage < (kTurning ? 1 : 4)) return {};

    // 边缘半透明像素按上下两行覆盖度加权做真 2D 双线性混合，消除身体外围一圈的波浪跳行，同时避免越界。
    const auto sample_row = [&](int r_idx, int a_left, int a_right, unsigned row_alpha_sum) -> uint32_t {
        const Color* rgb_row = rgb + r_idx * sw;
        const unsigned right = static_cast<unsigned>(a_right) * fx;
        if (right == row_alpha_sum) return ReadFishColor(rgb_row[col.right]);
        if (right == 0) return ReadFishColor(rgb_row[col.left]);
        const unsigned frac = (a_left == a_right) ? fx : (right << 8) / row_alpha_sum;
        return SampleFishColor(rgb_row, col, frac);
    };
    if (bottom_coverage == 0) {
        return {sample_row(sy, a0, a1, top_alpha), coverage};
    }
    if (top_coverage == 0) {
        return {sample_row(sy + 1, a2, a3, bottom_alpha), coverage};
    }
    const uint32_t top_c = sample_row(sy, a0, a1, top_alpha);
    const uint32_t bot_c = sample_row(sy + 1, a2, a3, bottom_alpha);
    const unsigned total_cov = top_coverage + bottom_coverage;
    const unsigned wy = (bottom_coverage * 32U + (total_cov >> 1)) / total_cov;
    return {detail::BlendExpandedRgb565(top_c, bot_c, wy), coverage};
}
struct FishLightParams {
    uint32_t tint;
    uint32_t fish_weight;
    uint32_t gb_mul;
    uint32_t r_mul;
    uint32_t tint_r;
    uint32_t tint_g;
    uint32_t tint_b;
    uint8_t reverse_mix;
};

constexpr int kFishYPrecision = 12;
constexpr int kFishYUnit = 1 << kFishYPrecision;

template <bool kLit>
inline __attribute__((always_inline)) void WriteFishSample(
    uint16_t& dst, FishSample sample, const FishLightParams& lp) {
    if (sample.alpha < 4) return;
    uint32_t color;
    if constexpr (kLit) {
        uint32_t cr = (((sample.color >> 11) & 0x1FU) * lp.r_mul + lp.tint_r) >> 5;
        uint32_t cg = (((sample.color >> 21) & 0x3FU) * lp.gb_mul + lp.tint_g) >> 5;
        uint32_t cb = ((sample.color & 0x1FU) * lp.gb_mul + lp.tint_b) >> 5;
        if (cr > 0x1FU) cr = 0x1FU;
        if (cg > 0x3FU) cg = 0x3FU;
        if (cb > 0x1FU) cb = 0x1FU;
        color = (cg << 21) | (cr << 11) | cb;
    } else {
        color = ((sample.color * lp.fish_weight + lp.tint) >> 5) & detail::kRgb565BlendMask;
    }
    const uint32_t mixed = sample.alpha >= 252
                               ? color
                               : detail::BlendExpandedRgb565(detail::ExpandRgb565(dst), color,
                                                             (sample.alpha + 4) >> 3);
    dst = detail::CollapseRgb565(mixed);
}

// 鱼身先在局部坐标摆尾和摆鳍，再按屏幕俯仰角刚体旋转。
struct FishPitchColumn {
    int swish;
    int bend;
    int fin;
};

constexpr int kMaxFishColumns = 320;
constexpr int kMaxPitchColumns = kMaxFishColumns + 4;

inline int FishFixed(float value) {
    const float scaled = value * kFishYUnit;
    return static_cast<int>(scaled + (scaled < 0.0f ? -0.5f : 0.5f));
}

template <bool kCached, typename Color>
inline FishSample SamplePitchedFish(const Color* rgb, const uint8_t* alpha,
                                    const uint32_t* alpha_blocks, int sw, int sh,
                                    int x_fp, int y_fp) {
    const int sx = x_fp >> kFishYPrecision;
    const int sy = y_fp >> kFishYPrecision;
    if (sx < -1 || sx >= sw || sy < -1 || sy >= sh) return {};
    const uint16_t fx = (x_fp >> (kFishYPrecision - 8)) & 255;
    const uint8_t fy = (y_fp >> (kFishYPrecision - 8)) & 255;
    const FishColumn col{0, static_cast<uint16_t>(sx + 1),
                         static_cast<uint16_t>(std::max(sx, 0)),
                         static_cast<uint16_t>(std::min(sx + 1, sw - 1)), fx};
    const uint32_t packed = kCached ? alpha_blocks[(sy + 1) * (sw + 1) + col.block_x]
                                    : ReadFishAlpha(alpha, sw, sh, col, sy);
    return SampleFish<false>(rgb, packed, sw, col, sy, fy);
}

struct FishPitchRaster {
    float cx, cy, cos_pitch, sin_pitch;
    float hx, hy, inv_scale_x, inv_scale_y;
    int table_half, source_cx, source_cy;
    int y0, y1;
};

template <bool kCached, typename Color>
void IRAM_ATTR __attribute__((noinline)) DrawFishPitchRows(uint16_t* pixels, int canvas_width, const Color* rgb,
                                 const uint8_t* alpha, const uint32_t* alpha_blocks,
                                 int sw, int sh, const FishPitchColumn* offsets,
                                 const FishPitchRaster& r, const FishLightParams& lp) {
    const float inv_cos = 1.0f / r.cos_pitch;
    const float inv_sin = 1.0f / std::fabs(r.sin_pitch);
    const float y_x_ratio = r.sin_pitch < 0.0f ? -1.0f : 1.0f;
    const int x_step = FishFixed(r.cos_pitch);
    const int sx_step = FishFixed(r.cos_pitch * r.inv_scale_x);
    const int sy_step = FishFixed(-r.sin_pitch * r.inv_scale_y);
    const int min_table = -r.table_half;
    const int max_table = r.table_half;
    // 用旋转后的矩形与扫描线求交，避免透明包围盒角落进热循环。
    for (int y = r.y0; y < r.y1; ++y) {
        const float dy = static_cast<float>(y) - r.cy;
        const float a_center = -r.sin_pitch * dy * inv_cos;
        const float b_center = r.cos_pitch * dy * inv_sin * y_x_ratio;
        const float a_half = r.hx * inv_cos;
        const float b_half = r.hy * inv_sin;
        const int x0 = std::max(0, static_cast<int>(std::ceil(r.cx + std::max(a_center - a_half, b_center - b_half))));
        const int x1 = std::min(canvas_width, static_cast<int>(std::ceil(r.cx + std::min(a_center + a_half, b_center + b_half))));
        if (x0 >= x1) continue;
        const float dx = static_cast<float>(x0) - r.cx;
        const float u = r.cos_pitch * dx + r.sin_pitch * dy;
        const float v = -r.sin_pitch * dx + r.cos_pitch * dy;
        int local_x = FishFixed(u);
        int sx = FishFixed(u * r.inv_scale_x);
        int sy = FishFixed(v * r.inv_scale_y);
        uint16_t* dst = pixels + y * canvas_width + x0;
        for (int x = x0; x < x1; ++x, ++dst, local_x += x_step, sx += sx_step, sy += sy_step) {
            const int i = std::clamp((local_x + kFishYUnit / 2) >> kFishYPrecision, min_table, max_table);
            const auto& d = offsets[i + r.table_half];
            const int warped_y = r.source_cy + sy - d.bend - (sy >= 0 ? d.fin : 0);
            FishSample sample = SamplePitchedFish<kCached>(
                rgb, alpha, alpha_blocks, sw, sh, r.source_cx + sx - d.swish, warped_y);
            if (lp.reverse_mix) {
                const auto& opposite = offsets[-i + r.table_half];
                const int opp_y = r.source_cy + sy - opposite.bend - (sy >= 0 ? opposite.fin : 0);
                const auto other = SamplePitchedFish<kCached>(
                    rgb, alpha, alpha_blocks, sw, sh, r.source_cx - sx - opposite.swish, opp_y);
                sample = FilterFishSamples(sample, other, lp.reverse_mix);
            }
            WriteFishSample<true>(*dst, sample, lp);
        }
    }
}

// 将最热的鱼体像素内循环放入 IRAM，消除双核并发光栅时的 Flash 32KB I-Cache 抖动。
template <bool kCached, bool kTurning, bool kLit, typename Color>
void IRAM_ATTR DrawFishRows(uint16_t* pixels, int canvas_width, const Color* colors,
                            const uint8_t* alpha, const uint32_t* alpha_blocks,
                            const FishColumn* columns, int sw, int sh,
                            int draw_x, int count, int first_row, int end_row,
                            int row_source_y, int y_step, const FishLightParams& lp) {
    for (int y = first_row; y < end_row; ++y, row_source_y += y_step) {
        uint16_t* dst = pixels + y * canvas_width + draw_x;
        for (int x = 0; x < count; ++x) {
            const FishColumn& col = columns[x];
            const int sy_fp = row_source_y + col.y_offset;
            const int sy = sy_fp >> kFishYPrecision;
            if (sy < -1 || sy >= sh) continue;
            const auto fy = static_cast<uint8_t>((sy_fp >> (kFishYPrecision - 8)) & 255);
            const uint32_t* blocks = nullptr;
            if constexpr (kCached) blocks = alpha_blocks + (sy + 1) * (sw + 1);
            const uint32_t packed = kCached ? blocks[col.block_x] : ReadFishAlpha(alpha, sw, sh, col, sy);
            FishSample sample = SampleFish<kTurning>(colors, packed, sw, col, sy, fy);
            if constexpr (kTurning) {
                const FishColumn& mirrored = columns[count + x];
                const uint32_t opposite = kCached ? blocks[mirrored.block_x]
                                                  : ReadFishAlpha(alpha, sw, sh, mirrored, sy);
                sample = FilterFishSamples(sample, SampleFish<true>(colors, opposite, sw, mirrored, sy, fy),
                                           lp.reverse_mix);
            }
            WriteFishSample<kLit>(dst[x], sample, lp);
        }
    }
}
}

/*
 * 函数名称：FastSin
 * 输入参数：rad，弧度角
 * 返回参数：线性插值的正弦值
 * 功能介绍：对画布外的渲染路径公开正弦查表
 * 使用说明：用于实时水体效果
 */
float FastSin(float rad)
{
    return SampleSineTable(rad);
}

void BuildFishTextureCache(uint32_t* alpha_blocks, uint32_t* expanded_colors,
                           const uint16_t* rgb, const uint8_t* alpha, int width, int height) {
    const size_t pixel_count = static_cast<size_t>(width) * height;
    for (size_t i = 0; i < pixel_count; ++i) expanded_colors[i] = detail::ExpandRgb565(rgb[i]);
    for (int y = -1; y < height; ++y) {
        const uint8_t* top = y >= 0 ? alpha + y * width : nullptr;
        const uint8_t* bottom = y + 1 < height ? alpha + (y + 1) * width : nullptr;
        unsigned top_left = 0;
        unsigned bottom_left = 0;
        for (int x = 0; x <= width; ++x) {
            const unsigned top_right = top && x < width ? top[x] : 0;
            const unsigned bottom_right = bottom && x < width ? bottom[x] : 0;
            *alpha_blocks++ = PackFishAlpha(top_left, top_right, bottom_left, bottom_right);
            top_left = top_right;
            bottom_left = bottom_right;
        }
    }
}

uint16_t HsvToRgb565(uint16_t h, uint8_t s, uint8_t v) {
    h %= 360;
    if (s == 0) return Rgb565(v, v, v);
    const uint8_t region = static_cast<uint8_t>(h / 60);
    const uint16_t rem = (h % 60) * 255 / 60;
    const uint8_t p = static_cast<uint8_t>((v * (255 - s)) >> 8);
    const uint8_t q = static_cast<uint8_t>((v * (255 - ((s * rem) >> 8))) >> 8);
    const uint8_t t = static_cast<uint8_t>((v * (255 - ((s * (255 - rem)) >> 8))) >> 8);
    switch (region) {
        case 0: return Rgb565(v, t, p);
        case 1: return Rgb565(q, v, p);
        case 2: return Rgb565(p, v, t);
        case 3: return Rgb565(p, q, v);
        case 4: return Rgb565(t, p, v);
        default: return Rgb565(v, p, q);
    }
}

Canvas::~Canvas() {
    if (pixels_) {
        heap_caps_free(pixels_);
        pixels_ = nullptr;
    }
}

bool Canvas::Allocate(int width, int height) {
    if (pixels_) {
        heap_caps_free(pixels_);
        pixels_ = nullptr;
    }
    width_ = width;
    height_ = height;
    const size_t bytes = static_cast<size_t>(width) * height * sizeof(uint16_t);

    pixels_ = static_cast<uint16_t*>(
        heap_caps_aligned_alloc(kFrameCopyAlignment, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (pixels_) {
        ESP_LOGI(kTag, "Canvas %dx%d allocated in internal SRAM (%u B)",
                 width, height, static_cast<unsigned>(bytes));
        return true;
    }

    pixels_ = static_cast<uint16_t*>(
        heap_caps_aligned_alloc(kFrameCopyAlignment, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (pixels_) {
        ESP_LOGI(kTag, "Canvas %dx%d allocated in PSRAM (%u B)",
                 width, height, static_cast<unsigned>(bytes));
        return true;
    }

    ESP_LOGE(kTag, "Failed to allocate %u bytes for canvas", static_cast<unsigned>(bytes));
    return false;
}

void Canvas::Clear(uint16_t color) {
    const int n = width_ * height_;
    for (int i = 0; i < n; ++i) pixels_[i] = color;
}

void Canvas::CopyFrom(const uint16_t* src_rgb565) {
    if (!src_rgb565 || !pixels_) return;
    std::memcpy(pixels_, src_rgb565, static_cast<size_t>(width_) * height_ * sizeof(uint16_t));
}

void Canvas::FillVerticalGradient(uint16_t top_color, uint16_t bottom_color) {
    const int r0 = (top_color >> 11) & 0x1F;
    const int g0 = (top_color >> 5) & 0x3F;
    const int b0 = top_color & 0x1F;
    const int r1 = (bottom_color >> 11) & 0x1F;
    const int g1 = (bottom_color >> 5) & 0x3F;
    const int b1 = bottom_color & 0x1F;
    const int denom = std::max(1, height_ - 1);

    for (int y = 0; y < height_; ++y) {
        const int r = r0 + ((r1 - r0) * y) / denom;
        const int g = g0 + ((g1 - g0) * y) / denom;
        const int b = b0 + ((b1 - b0) * y) / denom;
        const uint16_t c = static_cast<uint16_t>((r << 11) | (g << 5) | b);
        uint16_t* row = pixels_ + y * width_;
        for (int x = 0; x < width_; ++x) row[x] = c;
    }
}

void Canvas::PutPixel(int x, int y, uint16_t color) {
    if (static_cast<unsigned>(x) < static_cast<unsigned>(width_) &&
        static_cast<unsigned>(y) < static_cast<unsigned>(height_)) {
        pixels_[y * width_ + x] = color;
    }
}

void Canvas::BlendPixel(int x, int y, uint16_t color, uint8_t alpha) {
    if (static_cast<unsigned>(x) < static_cast<unsigned>(width_) &&
        static_cast<unsigned>(y) < static_cast<unsigned>(height_)) {
        uint16_t& dst = pixels_[y * width_ + x];
        dst = BlendRgb565(dst, color, alpha);
    }
}

void Canvas::AddPixel(int x, int y, uint16_t color, uint8_t alpha) {
    if (static_cast<unsigned>(x) < static_cast<unsigned>(width_) &&
        static_cast<unsigned>(y) < static_cast<unsigned>(height_)) {
        uint16_t& dst = pixels_[y * width_ + x];
        dst = AddRgb565(dst, color, alpha);
    }
}

void Canvas::DrawHLine(int x, int y, int len, uint16_t color, uint8_t alpha) {
    if (y < 0 || y >= height_ || len <= 0) return;
    int x0 = std::max(0, x);
    int x1 = std::min(width_, x + len);
    uint16_t* row = pixels_ + y * width_;
    if (alpha == 255) {
        for (int cx = x0; cx < x1; ++cx) row[cx] = color;
    } else {
        for (int cx = x0; cx < x1; ++cx) row[cx] = BlendRgb565(row[cx], color, alpha);
    }
}

void Canvas::DrawVLine(int x, int y, int len, uint16_t color, uint8_t alpha) {
    if (x < 0 || x >= width_ || len <= 0) return;
    int y0 = std::max(0, y);
    int y1 = std::min(height_, y + len);
    if (alpha == 255) {
        for (int cy = y0; cy < y1; ++cy) pixels_[cy * width_ + x] = color;
    } else {
        for (int cy = y0; cy < y1; ++cy) {
            uint16_t& dst = pixels_[cy * width_ + x];
            dst = BlendRgb565(dst, color, alpha);
        }
    }
}

void Canvas::DrawLine(int x0, int y0, int x1, int y1, uint16_t color, uint8_t alpha) {
    int dx = std::abs(x1 - x0);
    int sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0);
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        BlendPixel(x0, y0, color, alpha);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void Canvas::FillRect(int x, int y, int w, int h, uint16_t color, uint8_t alpha) {
    if (w <= 0 || h <= 0) return;
    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(width_, x + w);
    int y1 = std::min(height_, y + h);
    for (int cy = y0; cy < y1; ++cy) {
        uint16_t* row = pixels_ + cy * width_;
        if (alpha == 255) {
            for (int cx = x0; cx < x1; ++cx) row[cx] = color;
        } else {
            for (int cx = x0; cx < x1; ++cx) row[cx] = BlendRgb565(row[cx], color, alpha);
        }
    }
}

void Canvas::DrawCircle(int cx, int cy, int r, uint16_t color, uint8_t alpha) {
    if (r <= 0) { BlendPixel(cx, cy, color, alpha); return; }
    int x = r, y = 0, err = 1 - x;
    while (x >= y) {
        BlendPixel(cx + x, cy + y, color, alpha);
        BlendPixel(cx + y, cy + x, color, alpha);
        BlendPixel(cx - y, cy + x, color, alpha);
        BlendPixel(cx - x, cy + y, color, alpha);
        BlendPixel(cx - x, cy - y, color, alpha);
        BlendPixel(cx - y, cy - x, color, alpha);
        BlendPixel(cx + y, cy - x, color, alpha);
        BlendPixel(cx + x, cy - y, color, alpha);
        ++y;
        if (err < 0) err += 2 * y + 1;
        else { --x; err += 2 * (y - x + 1); }
    }
}

void Canvas::FillCircle(int cx, int cy, int r, uint16_t color, uint8_t alpha) {
    if (r <= 0) { BlendPixel(cx, cy, color, alpha); return; }
    for (int dy = -r; dy <= r; ++dy) {
        const int py = cy + dy;
        if (py < 0 || py >= height_) continue;
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) ++dx;
        DrawHLine(cx - dx, py, dx * 2 + 1, color, alpha);
    }
}

void Canvas::DrawGlow(int cx, int cy, int radius, uint16_t color, uint8_t peak_alpha) {
    if (radius <= 0 || peak_alpha == 0) return;
    const int r2 = radius * radius;
    const int y0 = std::max(0, cy - radius);
    const int y1 = std::min(height_ - 1, cy + radius);
    const int x0 = std::max(0, cx - radius);
    const int x1 = std::min(width_ - 1, cx + radius);
    for (int py = y0; py <= y1; ++py) {
        const int dy = py - cy;
        const int dy2 = dy * dy;
        uint16_t* row = pixels_ + py * width_;
        for (int px = x0; px <= x1; ++px) {
            const int dx = px - cx;
            const int d2 = dx * dx + dy2;
            if (d2 >= r2) continue;
            const int inv = r2 - d2;
            const uint32_t ratio = (static_cast<uint32_t>(inv) * inv) /
                                   (static_cast<uint32_t>(r2) * r2 / 255U + 1U);
            const uint8_t a = static_cast<uint8_t>((ratio * peak_alpha) >> 8);
            if (a > 2) row[px] = AddRgb565(row[px], color, a);
        }
    }
}

void Canvas::BlitIndexedSprite(const uint8_t* sprite, int sw, int sh,
                               const uint16_t* palette,
                               int dx, int dy,
                               bool flip_x, int scale, uint8_t alpha, int glitch_offset) {
    if (!sprite || !palette || scale < 1 || alpha == 0) return;
    for (int sy = 0; sy < sh; ++sy) {
        const uint8_t* row = sprite + sy * sw;
        const int row_shift = (glitch_offset != 0 && ((sy & 1) == 0)) ? glitch_offset : 0;
        const int py_base = dy + sy * scale;
        if (py_base + scale <= 0 || py_base >= height_) continue;
        for (int sx = 0; sx < sw; ++sx) {
            const uint8_t idx = row[flip_x ? (sw - 1 - sx) : sx];
            if (idx == 0) continue;
            const uint16_t color = palette[idx];
            const int px_base = dx + sx * scale + row_shift;
            if (scale == 1) {
                if (alpha == 255) PutPixel(px_base, py_base, color);
                else BlendPixel(px_base, py_base, color, alpha);
            } else {
                FillRect(px_base, py_base, scale, scale, color, alpha);
            }
        }
    }
}

void Canvas::BlitRgba565(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                         int dx, int dy, bool flip_x, uint8_t global_alpha) {
    if (!rgb || !alpha || global_alpha == 0) return;

    const int y0 = std::max(0, -dy);
    const int y1 = std::min(sh, height_ - dy);
    const int x0 = std::max(0, -dx);
    const int x1 = std::min(sw, width_ - dx);
    if (x0 >= x1 || y0 >= y1) return;

    for (int sy = y0; sy < y1; ++sy) {
        uint16_t* dst_row = pixels_ + (dy + sy) * width_;
        const uint16_t* src_rgb = rgb + sy * sw;
        const uint8_t* src_a = alpha + sy * sw;
        for (int sx = x0; sx < x1; ++sx) {
            const int s_idx = flip_x ? (sw - 1 - sx) : sx;
            uint8_t a = src_a[s_idx];
            if (a < 8) continue;
            if (global_alpha < 255) a = static_cast<uint8_t>((a * global_alpha) >> 8);
            uint16_t& dst = dst_row[dx + sx];
            if (a >= 248) dst = src_rgb[s_idx];
            else dst = BlendRgb565(dst, src_rgb[s_idx], a);
        }
    }
}

/*
 * 函数名称：Canvas::BlitFish
 * 输入参数：鱼体纹理、投影位置、朝向、摆尾参数、雾色及可选纹理缓存
 * 返回参数：无
 * 功能介绍：以水平收放与轻微纵弯绘制侧视鱼体，掉头时插值两面
 * 使用说明：在软件渲染任务中调用，tail_swish_amp 为纹理长度的比例
 */
void IRAM_ATTR Canvas::BlitFish(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                                float center_x, float center_y, float turn_side,
                                float wave_phase, float wave_amp, float scale_x, float scale_y,
                                uint16_t haze_color, uint8_t haze_amount, float screen_pitch,
                                const uint32_t* alpha_blocks, const uint32_t* expanded_colors,
                                float tail_swish_amp, float fin_phase, float fin_amp,
                                uint8_t light, uint8_t red_gain,
                                int clip_y0, int clip_y1, bool rigid_pitch)
{
    if (!rgb || !alpha || sw <= 0 || sh <= 0 || scale_x <= 0.1f || scale_y <= 0.1f) return;

    const int min_y = std::max(0, clip_y0);
    const int max_y = (clip_y1 < 0) ? height_ : std::min(height_, clip_y1);
    if (min_y >= max_y) return;

    constexpr int kMaxColumns = kMaxFishColumns;
    scale_x = std::min(scale_x, (kMaxColumns - 1) / static_cast<float>(sw + 1));
    // 掉头最窄时让两个侧面逐渐交接，避免单帧镜像跳变。
    const float side_weight = std::min(1.0f, std::fabs(turn_side) / 0.40f);
    const float mix_side_weight = rigid_pitch ? std::min(1.0f, std::fabs(turn_side) / 0.22f)
                                              : side_weight;
    const auto reverse_mix = static_cast<uint8_t>((1.0f - mix_side_weight) * 128.0f + 0.5f);
    constexpr float kHalfPi = 1.5707963f;
    const float swish = (0.5f - 0.5f * SampleSineTable(wave_phase * 2.0f + kHalfPi)) *
                        tail_swish_amp * side_weight * (sw - 1);
    const float head_recoil = -0.25f * SampleSineTable(wave_phase) * side_weight;
    const float recoil = turn_side < 0.0f ? -head_recoil : head_recoil;
    wave_amp *= 0.30f * side_weight;
    const float source_cx = (sw - 1) * 0.5f;
    const float source_cy = (sh - 1) * 0.5f;
    union {
        FishColumn columns[kMaxColumns];
        FishPitchColumn pitch_columns[kMaxPitchColumns];
    } scratch;
    // 在插值、雾化和写屏混合之间保持每个 RGB565 通道展开，最后才压回 16 位。
    const uint32_t haze_weight = (haze_amount + 4) >> 3;
    const uint32_t fish_weight = 32 - haze_weight;
    const bool lit = (light != 128) || (red_gain != 128);
    const FishLightParams lp = {
        detail::ExpandRgb565(haze_color) * haze_weight,
        fish_weight,
        (fish_weight * light + 64U) >> 7,
        (fish_weight * light * red_gain + 8192U) >> 14,
        ((haze_color >> 11) & 0x1FU) * haze_weight,
        ((haze_color >> 5) & 0x3FU) * haze_weight,
        (haze_color & 0x1FU) * haze_weight,
        reverse_mix,
    };

    // 小于约 1° 或正在双面交叉渐变掉头(reverse_mix > 0)时走原列渲染路径，避免远景斜游掉头丢失双面过渡。
    if (rigid_pitch && reverse_mix == 0 && std::fabs(screen_pitch) >= 0.018f) {
        const float cos_pitch = 1.0f / std::sqrt(1.0f + screen_pitch * screen_pitch);
        const float sin_pitch = screen_pitch * cos_pitch;
        center_x += cos_pitch * recoil;
        center_y += sin_pitch * recoil;
        const float hx = (source_cx + 1.0f) * scale_x;
        const float hy = (source_cy + 1.0f) * scale_y + std::fabs(wave_amp) + std::fabs(fin_amp);
        const float extent_y = std::fabs(sin_pitch) * hx + cos_pitch * hy;
        const int y0 = std::max(min_y, static_cast<int>(std::ceil(center_y - extent_y)));
        const int y1 = std::min(max_y, static_cast<int>(std::ceil(center_y + extent_y)));
        if (y0 >= y1) return;
        const int half_table = std::min((kMaxPitchColumns - 1) / 2,
                                        static_cast<int>(std::ceil(hx)));
        const float inv_x = (turn_side < 0.0f ? -1.0f : 1.0f) / scale_x;
        const float inv_y = 1.0f / scale_y;
        const float inv_tail_length = 1.0f / static_cast<float>(std::max(1, sw - 1));
        const float fin_motion = fin_amp > 0.0f ? fin_amp * SampleSineTable(fin_phase) : 0.0f;
        for (int i = -half_table; i <= half_table; ++i) {
            const float source_x = source_cx + i * inv_x;
            const float tail_weight = std::max(0.0f, 1.0f - 2.0f * source_x * inv_tail_length);
            const float x_warp = swish * tail_weight * tail_weight;
            const float toward_tail = 1.0f - std::clamp((source_x - x_warp) * inv_tail_length, 0.0f, 1.0f);
            const float flex = std::max(0.0f, (toward_tail - 0.30f) / 0.70f);
            const float bend = SampleSineTable(wave_phase - toward_tail * 4.2f) * wave_amp * flex * flex;
            const float fin_weight = std::max(0.0f, 1.0f - 10.0f * std::fabs(toward_tail - 0.35f));
            scratch.pitch_columns[i + half_table] = {
                FishFixed(x_warp), FishFixed(bend * inv_y), FishFixed(fin_motion * fin_weight * inv_y)};
        }
        const FishPitchRaster raster{center_x, center_y, cos_pitch, sin_pitch, hx, hy, inv_x, inv_y,
                                     half_table, FishFixed(source_cx), FishFixed(source_cy), y0, y1};
        // 俯仰路径合用一套逐通道光照，避免为未受光的贴图扩大 IRAM 代码体积。
        if (alpha_blocks && expanded_colors) {
            DrawFishPitchRows<true>(pixels_, width_, expanded_colors, alpha, alpha_blocks,
                                   sw, sh, scratch.pitch_columns, raster, lp);
        } else {
            DrawFishPitchRows<false>(pixels_, width_, rgb, alpha, alpha_blocks,
                                    sw, sh, scratch.pitch_columns, raster, lp);
        }
        return;
    }

    center_x += recoil;
    if (rigid_pitch) screen_pitch = 0.0f;
    const float half_width = (source_cx + 1.0f) * scale_x;
    const float half_height = (source_cy + 1.0f) * scale_y + wave_amp + fin_amp +
                              std::fabs(screen_pitch) * half_width;
    const int x0 = std::max(0, static_cast<int>(std::ceil(center_x - half_width)));
    const int x1 = std::min(width_, static_cast<int>(std::ceil(center_x + half_width)));
    const int y0 = std::max(min_y, static_cast<int>(std::ceil(center_y - half_height)));
    const int y1 = std::min(max_y, static_cast<int>(std::ceil(center_y + half_height)));
    if (x0 >= x1 || y0 >= y1) return;

    auto* columns = scratch.columns;
    const float inv_scale_x = (turn_side < 0.0f ? -1.0f : 1.0f) / scale_x;
    const float inv_scale_y = kFishYUnit / scale_y;
    const int y_step = static_cast<int>(inv_scale_y + 0.5f);
    const float inv_tail_length = 1.0f / static_cast<float>(std::max(1, sw - 1));
    const auto make_column = [&](float local_x, float source_x, float fin_motion) {
        const float tail_weight = std::max(0.0f, 1.0f - 2.0f * source_x * inv_tail_length);
        const float sx = source_x - swish * tail_weight * tail_weight;
        const int sx_fp = std::clamp(static_cast<int>((sx + 1.0f) * 256.0f + 0.5f) - 256,
                                     -256, sw * 256 - 1);
        const float toward_tail = 1.0f - std::clamp(sx * inv_tail_length, 0.0f, 1.0f);
        const float tail_flex = std::max(0.0f, (toward_tail - 0.30f) / 0.70f);
        const float bend = SampleSineTable(wave_phase - toward_tail * 4.2f) *
                           wave_amp * tail_flex * tail_flex;
        const float fin_weight = std::max(0.0f, 1.0f - 10.0f * std::fabs(toward_tail - 0.35f));
        const float dy = local_x * screen_pitch + bend + fin_motion * fin_weight;
        const int texel = sx_fp >> 8;
        const int fx = sx_fp & 255;
        return FishColumn{static_cast<int>(-dy * inv_scale_y),
                          static_cast<uint16_t>(texel + 1),
                          static_cast<uint16_t>(std::max(texel, 0)),
                          static_cast<uint16_t>(std::min(texel + 1, sw - 1)),
                          static_cast<uint16_t>(fx)};
    };

    // 掉头时每段并排存储两个面的列参数，维持原来的栈缓冲尺寸。
    const int chunk_width = reverse_mix ? kMaxColumns / 2 : kMaxColumns;
    const int fin_row = std::clamp(static_cast<int>(std::ceil(center_y)), y0, y1);
    const float fin_motion = fin_amp > 0.0f ? fin_amp * SampleSineTable(fin_phase) : 0.0f;
    for (int left = x0; left < x1; left += chunk_width)
    {
        const int count = std::min(chunk_width, x1 - left);
        const auto render_rows = [&](int first_row, int end_row, float motion) {
            for (int x = 0; x < count; ++x)
            {
                const float local_x = left + x - center_x;
                const float source_span = local_x * inv_scale_x;
                columns[x] = make_column(local_x, source_cx + source_span, motion);
            }
            if (reverse_mix)
            {
                for (int x = 0; x < count; ++x)
                {
                    const float local_x = left + x - center_x;
                    columns[count + x] = make_column(local_x, source_cx - local_x * inv_scale_x, motion);
                }
            }
            const int row_source_y = static_cast<int>(source_cy * kFishYUnit + (first_row - center_y) * inv_scale_y);
            if (alpha_blocks && expanded_colors)
            {
                if (lit) {
                    if (reverse_mix) DrawFishRows<true, true, true>(pixels_, width_, expanded_colors, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                    else DrawFishRows<true, false, true>(pixels_, width_, expanded_colors, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                } else {
                    if (reverse_mix) DrawFishRows<true, true, false>(pixels_, width_, expanded_colors, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                    else DrawFishRows<true, false, false>(pixels_, width_, expanded_colors, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                }
            }
            else
            {
                if (lit) {
                    if (reverse_mix) DrawFishRows<false, true, true>(pixels_, width_, rgb, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                    else DrawFishRows<false, false, true>(pixels_, width_, rgb, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                } else {
                    if (reverse_mix) DrawFishRows<false, true, false>(pixels_, width_, rgb, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                    else DrawFishRows<false, false, false>(pixels_, width_, rgb, alpha, alpha_blocks, columns, sw, sh, left, count, first_row, end_row, row_source_y, y_step, lp);
                }
            }
        };
        if (fin_motion != 0.0f && fin_row < y1)
        {
            if (y0 < fin_row) render_rows(y0, fin_row, 0.0f);
            render_rows(fin_row, y1, fin_motion);
        }
        else
        {
            render_rows(y0, y1, 0.0f);
        }
    }
}

void Canvas::BlitFishFin(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                         float cx, float cy, float c, float s,
                         float scale_x, float scale_y, bool mirror,
                         uint16_t haze_color, uint8_t haze_amount, uint8_t light, uint8_t red_gain,
                         int clip_y0, int clip_y1)
{
    if (!rgb || !alpha || sw <= 0 || sh <= 0 || scale_x < 0.10f || scale_y < 0.10f) return;
    const float hx = (sw+1)*0.5f*scale_x, hy = (sh+1)*0.5f*scale_y;
    const float ex = std::fabs(c)*hx + std::fabs(s)*hy;
    const float ey = std::fabs(s)*hx + std::fabs(c)*hy;
    const int x0 = std::max(0, static_cast<int>(std::ceil(cx-ex)));
    const int x1 = std::min(width_, static_cast<int>(std::ceil(cx+ex)));
    const int y0 = std::max(std::max(0,clip_y0), static_cast<int>(std::ceil(cy-ey)));
    const int y1 = std::min(clip_y1<0 ? height_ : std::min(height_,clip_y1),
                            static_cast<int>(std::ceil(cy+ey)));
    if (x0 >= x1 || y0 >= y1) return;

    const uint32_t haze_weight = (haze_amount+4u)>>3;
    const uint32_t fish_weight = 32u-haze_weight;
    const FishLightParams lp = {
        0, fish_weight,
        (fish_weight*light+64u)>>7, (fish_weight*light*red_gain+8192u)>>14,
        ((haze_color>>11)&31u)*haze_weight, ((haze_color>>5)&63u)*haze_weight,
        (haze_color&31u)*haze_weight, 0,
    };
    const float inv_x = (mirror ? -1.0f : 1.0f)/scale_x;
    const float inv_y = 1.0f/scale_y;
    const float uh = (sw-1)*0.5f, vh = (sh-1)*0.5f;
    const float dx = static_cast<float>(x0)-cx;
    const int sx_step = FishFixed(c*inv_x), sy_step = FishFixed(-s*inv_y);
    for (int y=y0; y<y1; ++y) {
        const float dy = static_cast<float>(y)-cy;
        int sx = FishFixed(uh+(c*dx+s*dy)*inv_x);
        int sy = FishFixed(vh+(-s*dx+c*dy)*inv_y);
        auto* dst = pixels_+y*width_+x0;
        for (int x=x0; x<x1; ++x,++dst,sx+=sx_step,sy+=sy_step) {
            WriteFishSample<true>(*dst,SamplePitchedFish<false>(rgb,alpha,nullptr,sw,sh,sx,sy),lp);
        }
    }
}

void Canvas::BlitSwimWave(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                          int center_x, int center_y, bool flip_x,
                          float wave_phase, float wave_amp,
                          float scale_x, float scale_y,
                          uint16_t haze_color, uint8_t haze_amount,
                          float pitch_slope,
                          bool full_body_wave,
                          int clip_y0, int clip_y1) {
    if (!rgb || !alpha || sw <= 0 || sh <= 0 || scale_x <= 0.1f || scale_y <= 0.1f) return;

    const int min_y = std::max(0, clip_y0);
    const int max_y = (clip_y1 < 0) ? height_ : std::min(height_, clip_y1);
    if (min_y >= max_y) return;

    const int dw = std::clamp(static_cast<int>(sw * scale_x + 0.5f), 2, 300);
    const int dh = std::max(2, static_cast<int>(sh * scale_y + 0.5f));
    const int x_start = center_x - dw / 2;
    const int y_start = center_y - dh / 2;
    const int y_margin = static_cast<int>(std::ceil(wave_amp + std::fabs(pitch_slope) * (dw * 0.5f))) + 2;
    if (y_start + dh + y_margin <= min_y || y_start - y_margin >= max_y) return;

    const int cx0 = std::max(0, -x_start);
    const int cx1 = std::min(dw, width_ - x_start);
    if (cx0 >= cx1) return;

    const float half_dw = dw * 0.5f;
    const float inv_sw = 1.0f / static_cast<float>(sw);
    const float inv_dw = 1.0f / static_cast<float>(dw);
    const uint32_t step_y_fp = static_cast<uint32_t>((static_cast<uint64_t>(sh) << 16) / dh);

    // 预计算每列的：
    // 1) 带侧面“左右摆尾透视伸缩”的源列索引 col_sx（真鱼侧面看摆尾时，尾鳍随左右摆动呈现柔和水平收放！）
    // 2) 精确亚像素垂直偏移：整像素 col_y_base + 亚像素权重 col_y_frac (0..255)，彻底消除鱼鳍 1px 上下割裂！
    uint16_t col_sx[300];
    int16_t col_y_base[300];
    uint8_t col_y_frac[300];
    const bool has_wave = (wave_amp > 0.05f);
    const bool has_pitch = (std::fabs(pitch_slope) > 0.005f);

    // 尾鳍水平呼吸微伸缩（模拟真鱼尾鳍向镜头内外左右划水的侧面透视感，幅度柔和 ~7%）
    const float tail_swish = has_wave ? (0.5f - 0.5f * SampleSineTable(wave_phase * 2.0f)) * 0.085f : 0.0f;

    for (int ox = cx0; ox < cx1; ++ox) {
        // 归一化屏幕列 u_norm (0=左 .. 1=右)，转换到鱼身局部坐标 u_head (0=鱼头 .. 1=鱼尾)
        const float u_screen = (static_cast<float>(ox) + 0.5f) * inv_dw;
        float u_tail = flip_x ? u_screen : (1.0f - u_screen);  // 0=鱼头 .. 1=鱼尾

        // 仅对后半段尾柄/尾鳍施加细腻的侧面透视压缩，头部保持 100% 稳定清晰
        if (has_wave && u_tail > 0.45f) {
            const float wt = (u_tail - 0.45f) / 0.55f;
            u_tail = std::min(0.999f, u_tail + tail_swish * wt * wt);
        }

        // 原始贴图全部面向右侧（sx=sw-1 为鱼头，sx=0 为鱼尾）
        const int sx = std::clamp(static_cast<int>((1.0f - u_tail) * sw), 0, sw - 1);
        col_sx[ox] = static_cast<uint16_t>(sx);

        float dy_f = 0.0f;
        if (has_wave) {
            if (full_body_wave) {
                const float env = 0.22f + 0.78f * u_tail;
                dy_f += SampleSineTable(wave_phase - u_tail * 3.1f) * wave_amp * env;
            } else {
                // 细腻柔和的鱼尾 S 型波浪（从躯干中后部平滑起波，幅度细腻不僵硬）
                const float env = u_tail * u_tail * u_tail;
                dy_f += SampleSineTable(wave_phase - u_tail * 4.8f) * wave_amp * env;
            }
        }
        if (has_pitch) {
            const float rel_x = static_cast<float>(ox) - half_dw;
            dy_f += (flip_x ? -rel_x : rel_x) * pitch_slope;
        }

        const int dy_floor = static_cast<int>(std::floorf(dy_f));
        col_y_base[ox] = static_cast<int16_t>(y_start + dy_floor);
        col_y_frac[ox] = static_cast<uint8_t>((dy_f - static_cast<float>(dy_floor)) * 255.0f);
    }

    // 行优先遍历 + 垂直亚像素抗锯齿插值（仅当该列存在亚像素偏移时混合相邻行，兼顾极致细腻与 50 鱼高帧率！）
    uint32_t sy_fp = 0;
    const int sh_max = sh - 1;
    for (int oy = 0; oy < dh; ++oy, sy_fp += step_y_fp) {
        const int sy1 = std::min(sh_max, static_cast<int>(sy_fp >> 16));
        const int sy0 = (sy1 > 0) ? (sy1 - 1) : 0;
        const uint16_t* rgb1 = rgb + sy1 * sw;
        const uint8_t* a1_row = alpha + sy1 * sw;
        const uint16_t* rgb0 = rgb + sy0 * sw;
        const uint8_t* a0_row = alpha + sy0 * sw;

        for (int ox = cx0; ox < cx1; ++ox) {
            const int py = col_y_base[ox] + oy;
            if (py < min_y || py >= max_y) continue;

            const uint16_t sx = col_sx[ox];
            const uint8_t fy = col_y_frac[ox];
            uint8_t a;
            uint16_t src;

            if (fy <= 14 || sy0 == sy1) {
                a = a1_row[sx];
                if (a < 10) continue;
                src = rgb1[sx];
            } else if (fy >= 241) {
                a = a0_row[sx];
                if (a < 10) continue;
                src = rgb0[sx];
            } else {
                const uint8_t a_cur = a1_row[sx];
                const uint8_t a_prev = a0_row[sx];
                a = static_cast<uint8_t>((a_prev * fy + a_cur * (255U - fy)) >> 8);
                if (a < 10) continue;
                if (a_prev < 10) src = rgb1[sx];
                else if (a_cur < 10) src = rgb0[sx];
                else src = BlendRgb565(rgb1[sx], rgb0[sx], fy);
            }

            if (haze_amount > 0) {
                src = BlendRgb565(src, haze_color, haze_amount);
            }
            uint16_t& dst = pixels_[py * width_ + x_start + ox];
            if (a >= 246) dst = src;
            else dst = BlendRgb565(dst, src, a);
        }
    }
    (void)inv_sw;
}

void Canvas::BlitPlantSway(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                           int dx, int dy, float sway_phase, float sway_amp,
                           uint16_t tint_color, uint8_t tint_amount,
                           int clip_y0, int clip_y1) {
    if (!rgb || !alpha || sw <= 0 || sh <= 0) return;
    const int min_y = std::max(0, clip_y0);
    const int max_y = (clip_y1 < 0) ? height_ : std::min(height_, clip_y1);
    const int y0 = std::max(0, min_y - dy);
    const int y1 = std::min(sh, max_y - dy);
    if (y0 >= y1) return;

    const float inv_sh = 1.0f / static_cast<float>(sh);
    for (int sy = y0; sy < y1; ++sy) {
        // 底部固定 (frac=0)，顶部以柔和单弧曲线随水流亚像素平滑摆动 (frac=1)
        const float frac = 1.0f - static_cast<float>(sy) * inv_sh;
        const float shift_f = SampleSineTable(sway_phase - frac * 0.95f) * sway_amp * (frac * frac);
        const int ix = static_cast<int>(std::floorf(shift_f));
        const uint32_t w_prev = static_cast<uint32_t>((shift_f - static_cast<float>(ix)) * 256.0f);
        const uint32_t w_cur = 256U - w_prev;

        const int row_x = dx + ix;
        // 多延展 1 列以容纳右边缘亚像素羽化
        const int x0 = std::max(0, -row_x);
        const int x1 = std::min(sw + 1, width_ - row_x);
        if (x0 >= x1) continue;

        const int dist_from_bottom = sh - 1 - sy;
        const uint8_t base_shade = (dist_from_bottom < 8)
                                       ? static_cast<uint8_t>((8 - dist_from_bottom) * 14)
                                       : 0;

        uint16_t* dst_row = pixels_ + (dy + sy) * width_;
        const uint16_t* src_rgb = rgb + sy * sw;
        const uint8_t* src_a = alpha + sy * sw;

        for (int sx = x0; sx < x1; ++sx) {
            const uint8_t a_prev = (sx > 0) ? src_a[sx - 1] : 0;
            const uint8_t a_cur = (sx < sw) ? src_a[sx] : 0;
            uint8_t a = static_cast<uint8_t>((a_prev * w_prev + a_cur * w_cur) >> 8);
            if (a < 8) continue;

            // 亚像素水平颜色插值（跳过透明侧，绝不向叶缘渗黑）
            uint16_t c;
            if (a_prev < 8) {
                c = src_rgb[sx];
            } else if (a_cur < 8) {
                c = src_rgb[sx - 1];
            } else if (w_prev <= 4) {
                c = src_rgb[sx];
            } else if (w_prev >= 252) {
                c = src_rgb[sx - 1];
            } else {
                c = BlendRgb565(src_rgb[sx], src_rgb[sx - 1], static_cast<uint8_t>(w_prev));
            }

            if (dist_from_bottom < 4) {
                a = static_cast<uint8_t>((a * (dist_from_bottom + 2)) / 6);
            }
            if (tint_amount > 0) {
                c = BlendRgb565(c, tint_color, tint_amount);
            }
            if (base_shade > 0) {
                c = BlendRgb565(c, 0x0000, base_shade);
            }
            uint16_t& dst = dst_row[row_x + sx];
            if (a >= 246) dst = c;
            else dst = BlendRgb565(dst, c, a);
        }
    }
}

void Canvas::BlitAdditiveWave(const uint16_t* rgb, int sw, int sh,
                              int center_x, int center_y,
                              float wave_phase, float wave_amp,
                              uint8_t intensity, float scale,
                              int clip_y0, int clip_y1) {
    if (!rgb || sw <= 0 || sh <= 0 || intensity == 0 || scale <= 0.1f) return;

    const int min_y = std::max(0, clip_y0);
    const int max_y = (clip_y1 < 0) ? height_ : std::min(height_, clip_y1);
    if (min_y >= max_y) return;

    // 水母伞盖自然呼吸舒张（收缩推进时略窄高、舒展漂浮时略宽扁）
    const float pulse = SampleSineTable(wave_phase);
    const float sx_scale = scale * (1.0f - pulse * 0.075f);
    const float sy_scale = scale * (1.0f + pulse * 0.045f);

    const int dw = std::max(2, static_cast<int>(sw * sx_scale + 0.5f));
    const int dh = std::max(2, static_cast<int>(sh * sy_scale + 0.5f));
    const int dx = center_x - dw / 2;
    const int dy = center_y - dh / 2;
    const int y0 = std::max(0, min_y - dy);
    const int y1 = std::min(dh, max_y - dy);
    if (y0 >= y1) return;

    const float inv_dh = 1.0f / static_cast<float>(dh);
    const float step_x = static_cast<float>(sw - 1) / static_cast<float>(std::max(1, dw - 1));
    const uint32_t step_y_fp = static_cast<uint32_t>((static_cast<uint64_t>(sh) << 16) / dh);

    for (int oy = y0; oy < y1; ++oy) {
        const float frac = static_cast<float>(oy) * inv_dh;
        // 上部伞盖平稳，下部触手以平滑连续亚像素波浪飘逸摆动
        float shift_f = 0.0f;
        if (frac > 0.28f) {
            const float tf = (frac - 0.28f) / 0.72f;
            shift_f = SampleSineTable(wave_phase - tf * 2.4f) * wave_amp * (tf * tf);
        }

        const int ix = static_cast<int>(std::floorf(shift_f));
        const float sub_x = shift_f - static_cast<float>(ix);
        const int row_x = dx + ix;
        const int x0 = std::max(0, -row_x);
        const int x1 = std::min(dw, width_ - row_x);
        if (x0 >= x1) continue;

        const int sy = std::min(sh - 1, static_cast<int>((static_cast<uint32_t>(oy) * step_y_fp) >> 16));
        uint16_t* dst_row = pixels_ + (dy + oy) * width_;
        const uint16_t* src_rgb = rgb + sy * sw;

        // 亚像素线性采样，彻底消除水母触手水平错位割裂感
        float src_x = (static_cast<float>(x0) - sub_x) * step_x;
        for (int ox = x0; ox < x1; ++ox, src_x += step_x) {
            if (src_x < 0.0f || src_x >= static_cast<float>(sw - 1)) continue;
            const int s0 = static_cast<int>(src_x);
            const uint8_t fx = static_cast<uint8_t>((src_x - static_cast<float>(s0)) * 255.0f);
            const uint16_t c0 = src_rgb[s0];
            const uint16_t c1 = src_rgb[s0 + 1];
            if (c0 == 0 && c1 == 0) continue;
            const uint16_t c = (fx <= 4) ? c0 : ((fx >= 251) ? c1 : BlendRgb565(c0, c1, fx));
            if (c == 0) continue;
            uint16_t& dst = dst_row[row_x + ox];
            dst = AddRgb565(dst, c, intensity);
        }
    }
}

void Canvas::DrawSoftEllipseShadow(int cx, int cy, int rx, int ry,
                                   uint16_t shadow_color, uint8_t peak_alpha,
                                   int clip_y0, int clip_y1) {
    if (rx <= 1 || ry <= 1 || peak_alpha < 4) return;
    const int min_y = std::max(0, clip_y0);
    const int max_y = (clip_y1 < 0) ? height_ : std::min(height_, clip_y1);
    const int y0 = std::max(min_y, cy - ry);
    const int y1 = std::min(max_y - 1, cy + ry);
    const int x0 = std::max(0, cx - rx);
    const int x1 = std::min(width_ - 1, cx + rx);
    if (x0 > x1 || y0 > y1) return;

    // 纯整数定点运算消除椭圆投影的浮点开销
    const uint32_t inv_rx2_fp = (1U << 16) / static_cast<uint32_t>(rx * rx);
    const uint32_t inv_ry2_fp = (1U << 16) / static_cast<uint32_t>(ry * ry);
    for (int y = y0; y <= y1; ++y) {
        const int dy = y - cy;
        const uint32_t ny2_fp = static_cast<uint32_t>(dy * dy) * inv_ry2_fp;
        if (ny2_fp >= (1U << 16)) continue;
        uint16_t* row = pixels_ + y * width_;
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - cx;
            const uint32_t d2_fp = static_cast<uint32_t>(dx * dx) * inv_rx2_fp + ny2_fp;
            if (d2_fp >= (1U << 16)) continue;
            const uint8_t a = static_cast<uint8_t>((peak_alpha * ((1U << 16) - d2_fp)) >> 16);
            if (a > 3) {
                row[x] = BlendRgb565(row[x], shadow_color, a);
            }
        }
    }
}

}  // namespace gfx
