#include "canvas.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>

namespace gfx {

namespace {
constexpr const char* kTag = "Canvas";
}

uint16_t HsvToRgb565(uint16_t h, uint8_t s, uint8_t v) {
    h %= 360;
    if (s == 0) {
        return Rgb565(v, v, v);
    }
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
        heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (pixels_) {
        ESP_LOGI(kTag, "Canvas %dx%d allocated in internal SRAM (%u B)",
                 width, height, static_cast<unsigned>(bytes));
        return true;
    }

    pixels_ = static_cast<uint16_t*>(
        heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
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
    for (int i = 0; i < n; ++i) {
        pixels_[i] = color;
    }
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
        for (int x = 0; x < width_; ++x) {
            row[x] = c;
        }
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
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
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
    if (r <= 0) {
        BlendPixel(cx, cy, color, alpha);
        return;
    }
    int x = r;
    int y = 0;
    int err = 1 - x;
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
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            --x;
            err += 2 * (y - x + 1);
        }
    }
}

void Canvas::FillCircle(int cx, int cy, int r, uint16_t color, uint8_t alpha) {
    if (r <= 0) {
        BlendPixel(cx, cy, color, alpha);
        return;
    }
    for (int dy = -r; dy <= r; ++dy) {
        const int py = cy + dy;
        if (py < 0 || py >= height_) continue;
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) {
            ++dx;
        }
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
            // 二次衰减让光晕中心聚光、边缘柔和
            const int inv = r2 - d2;
            const uint32_t ratio = (static_cast<uint32_t>(inv) * inv) /
                                   (static_cast<uint32_t>(r2) * r2 / 255U + 1U);
            const uint8_t a = static_cast<uint8_t>((ratio * peak_alpha) >> 8);
            if (a > 2) {
                row[px] = AddRgb565(row[px], color, a);
            }
        }
    }
}

void Canvas::BlitIndexedSprite(const uint8_t* sprite, int sw, int sh,
                               const uint16_t* palette,
                               int dx, int dy,
                               bool flip_x,
                               int scale,
                               uint8_t alpha,
                               int glitch_offset) {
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
                if (alpha == 255) {
                    PutPixel(px_base, py_base, color);
                } else {
                    BlendPixel(px_base, py_base, color, alpha);
                }
            } else {
                FillRect(px_base, py_base, scale, scale, color, alpha);
            }
        }
    }
}

}  // namespace gfx
