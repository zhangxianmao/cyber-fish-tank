#pragma once

#include <cstdint>

namespace gfx {

constexpr uint16_t Rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

uint16_t HsvToRgb565(uint16_t h, uint8_t s, uint8_t v);

// 快速正弦查表，角度单位为弧度。
float FastSin(float rad);

// 缓存展开的 RGB565 颜色和相邻 2×2 的 Alpha，纹理周围补一圈透明边。
void BuildFishTextureCache(uint32_t* alpha_blocks, uint32_t* expanded_colors,
                           const uint16_t* rgb, const uint8_t* alpha, int width, int height);

namespace detail {
constexpr uint32_t kRgb565BlendMask = 0x07E0F81FU;

inline uint32_t ExpandRgb565(uint16_t color) {
    return (color | (static_cast<uint32_t>(color) << 16)) & kRgb565BlendMask;
}

inline uint16_t CollapseRgb565(uint32_t color) {
    return static_cast<uint16_t>(color | (color >> 16));
}

inline uint32_t BlendExpandedRgb565(uint32_t dst, uint32_t src, uint32_t weight) {
    return ((src * weight + dst * (32 - weight)) >> 5) & kRgb565BlendMask;
}
}  // namespace detail

inline uint16_t BlendRgb565(uint16_t dst, uint16_t src, uint8_t alpha) {
    if (alpha == 0) return dst;
    if (alpha == 255) return src;
    return detail::CollapseRgb565(detail::BlendExpandedRgb565(detail::ExpandRgb565(dst),
                                                             detail::ExpandRgb565(src), (alpha + 4) >> 3));
}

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
    void CopyFrom(const uint16_t* src_rgb565);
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
    void DrawGlow(int cx, int cy, int radius, uint16_t color, uint8_t peak_alpha);

    void BlitIndexedSprite(const uint8_t* sprite, int sw, int sh,
                           const uint16_t* palette,
                           int dx, int dy,
                           bool flip_x = false,
                           int scale = 1,
                           uint8_t alpha = 255,
                           int glitch_offset = 0);

    // 真彩 RGB565 + 8-bit Alpha 贴图（支持水平翻转与整体透明度）
    void BlitRgba565(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                     int dx, int dy, bool flip_x = false, uint8_t global_alpha = 255);

    // 鱼体保留浮点投影；rigid_pitch 启用局部摆尾后的刚体俯仰。
    void BlitFish(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                  float center_x, float center_y, float turn_side,
                  float wave_phase, float wave_amp, float scale_x, float scale_y,
                  uint16_t haze_color, uint8_t haze_amount, float screen_pitch,
                  const uint32_t* alpha_blocks = nullptr, const uint32_t* expanded_colors = nullptr,
                  float tail_swish_amp = 0.14f, float fin_phase = 0.0f, float fin_amp = 0.0f,
                  uint8_t light = 128, uint8_t red_gain = 128,
                  int clip_y0 = 0, int clip_y1 = -1, bool rigid_pitch = false);

    // Small independently articulated fin: no per-column scratch buffer.
    void BlitFishFin(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                     float cx, float cy, float rot_cos, float rot_sin,
                     float scale_x, float scale_y, bool mirror,
                     uint16_t haze_color, uint8_t haze_amount, uint8_t light, uint8_t red_gain,
                     int clip_y0, int clip_y1);

    // 写实鱼类真 3D 透视 + 脊椎 S 型摆尾渲染（full_body_wave=true 时用于鲸鲨全身优雅波浪游动）
    void BlitSwimWave(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                      int center_x, int center_y, bool flip_x,
                      float wave_phase, float wave_amp,
                      float scale_x = 1.0f, float scale_y = 1.0f,
                      uint16_t haze_color = 0, uint8_t haze_amount = 0,
                      float pitch_slope = 0.0f,
                      bool full_body_wave = false,
                      int clip_y0 = 0, int clip_y1 = -1);

    // 写实水草底部固定、上部随水流摇曳渲染（支持水体环境色融入与根部阴影衰减）
    void BlitPlantSway(const uint16_t* rgb, const uint8_t* alpha, int sw, int sh,
                       int dx, int dy, float sway_phase, float sway_amp,
                       uint16_t tint_color = 0, uint8_t tint_amount = 0,
                       int clip_y0 = 0, int clip_y1 = -1);

    // 半透明发光水母加色透光渲染（支持 3D 景深缩放 + 触手柔顺摇摆）
    void BlitAdditiveWave(const uint16_t* rgb, int sw, int sh,
                          int center_x, int center_y,
                          float wave_phase, float wave_amp,
                          uint8_t intensity = 235, float scale = 1.0f,
                          int clip_y0 = 0, int clip_y1 = -1);

    // 3D 沙滩实时柔和投影椭圆（用于游动鱼群、鲨鱼与沙滩底栖生物的实时立体深度感）
    void DrawSoftEllipseShadow(int cx, int cy, int rx, int ry,
                               uint16_t shadow_color, uint8_t peak_alpha,
                               int clip_y0 = 0, int clip_y1 = -1);

private:
    uint16_t* pixels_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace gfx
