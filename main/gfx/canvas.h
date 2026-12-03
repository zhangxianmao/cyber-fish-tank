#pragma once

#include <cstdint>

namespace gfx {

// 将 8-bit RGB 转为本地小端 RGB565
constexpr uint16_t Rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// HSV (h: 0..359, s: 0..255, v: 0..255) 转 RGB565，用于全息流光变色
uint16_t HsvToRgb565(uint16_t h, uint8_t s, uint8_t v);

// RGB565 Alpha 混合 (alpha: 0=全透明, 255=不透明)
inline uint16_t BlendRgb565(uint16_t dst, uint16_t src, uint8_t alpha) {
    if (alpha == 0) return dst;
    if (alpha == 255) return src;
    const uint32_t a = (alpha + 4) >> 3;  // 0..32
    const uint32_t ia = 32 - a;
    uint32_t d = (dst | (static_cast<uint32_t>(dst) << 16)) & 0x07E0F81FU;
    uint32_t s = (src | (static_cast<uint32_t>(src) << 16)) & 0x07E0F81FU;
    uint32_t res = ((s * a + d * ia) >> 5) & 0x07E0F81FU;
    return static_cast<uint16_t>(res | (res >> 16));
}

// RGB565 线性加色（霓虹辉光效果，自动饱和截断）
inline uint16_t AddRgb565(uint16_t dst, uint16_t src, uint8_t alpha) {
    if (alpha == 0) return dst;
    const uint32_t a = (alpha + 4) >> 3;  // 0..32
    uint32_t r = ((dst >> 11) & 0x1F) + ((((src >> 11) & 0x1F) * a) >> 5);
    uint32_t g = ((dst >> 5) & 0x3F) + ((((src >> 5) & 0x3F) * a) >> 5);
    uint32_t b = (dst & 0x1F) + (((src & 0x1F) * a) >> 5);
    if (r > 0x1F) r = 0x1F;
    if (g > 0x3F) g = 0x3F;
    if (b > 0x1F) b = 0x1F;
    return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

class Canvas {
public:
    Canvas() = default;
    ~Canvas();

    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    bool Allocate(int width, int height);

    int width() const { return width_; }
    int height() const { return height_; }
    uint16_t* data() { return pixels_; }
    const uint16_t* data() const { return pixels_; }

    void Clear(uint16_t color);
    void FillVerticalGradient(uint16_t top_color, uint16_t bottom_color);

    void PutPixel(int x, int y, uint16_t color);
    void BlendPixel(int x, int y, uint16_t color, uint8_t alpha);
    void AddPixel(int x, int y, uint16_t color, uint8_t alpha);

    void DrawHLine(int x, int y, int len, uint16_t color, uint8_t alpha = 255);
    void DrawVLine(int x, int y, int len, uint16_t color, uint8_t alpha = 255);
    void DrawLine(int x0, int y0, int x1, int y1, uint16_t color, uint8_t alpha = 255);
    void FillRect(int x, int y, int w, int h, uint16_t color, uint8_t alpha = 255);
    void DrawCircle(int cx, int cy, int r, uint16_t color, uint8_t alpha = 255);
    void FillCircle(int cx, int cy, int r, uint16_t color, uint8_t alpha = 255);

    // 柔和径向霓虹光晕（加色混合，适合灯笼鱼诱饵、发光水母、传送光束）
    void DrawGlow(int cx, int cy, int radius, uint16_t color, uint8_t peak_alpha);

    // 调色板索引精灵贴图（0 = 透明，支持水平镜像、整数缩放、整体透明度与赛博故障错位行）
    void BlitIndexedSprite(const uint8_t* sprite, int sw, int sh,
                           const uint16_t* palette,
                           int dx, int dy,
                           bool flip_x = false,
                           int scale = 1,
                           uint8_t alpha = 255,
                           int glitch_offset = 0);

private:
    uint16_t* pixels_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace gfx
