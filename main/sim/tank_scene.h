#pragma once

#include "gfx/canvas.h"
#include <cstdint>

namespace sim {

struct TankTheme {
    const char* name;
    uint16_t water_top;
    uint16_t water_bottom;
    uint16_t grid_color;
    uint16_t ray_color;
    uint16_t surface_color;
    uint16_t floor_fill;
    uint16_t floor_line;
    uint16_t floor_node;
    uint16_t kelp_stem;
    uint16_t kelp_glow_a;
    uint16_t kelp_glow_b;
    uint16_t coral_color;
};

class TankScene {
public:
    static constexpr int kThemeCount = 3;

    void Init(int width, int height);
    void NextTheme();
    const char* CurrentThemeName() const;

    void Update(float dt_sec);

    // 绘制远景与中景（在鱼群之后绘制）
    void RenderBackground(gfx::Canvas& canvas) const;
    // 绘制前景水草与气泡（在鱼群之前叠层，增强空间纵深）
    void RenderForeground(gfx::Canvas& canvas) const;

    // 鱼嘴呼出气泡接口
    void EmitBubble(float x, float y, int radius = 2);

private:
    struct Kelp {
        int base_x;
        int segments;
        float seg_len;
        float phase;
        float sway_amp;
        bool foreground;
        bool alt_color;
    };

    struct Bubble {
        bool active;
        float x;
        float y;
        float vy;
        float phase;
        int radius;
        bool from_vent;
    };

    struct Plankton {
        float x;
        float y;
        float vx;
        float vy;
        float phase;
        bool alt_color;
    };

    void RebuildGradientLut();
    void DrawKelpGroup(gfx::Canvas& canvas, bool foreground) const;

    static constexpr int kKelpCount = 8;
    static constexpr int kBubbleCount = 24;
    static constexpr int kPlanktonCount = 18;
    static constexpr int kMaxHeight = 240;

    int width_ = 320;
    int height_ = 240;
    int theme_idx_ = 0;
    float elapsed_sec_ = 0.0f;

    uint16_t bg_lut_[kMaxHeight] = {};
    Kelp kelps_[kKelpCount] = {};
    Bubble bubbles_[kBubbleCount] = {};
    Plankton planktons_[kPlanktonCount] = {};
};

}  // namespace sim
