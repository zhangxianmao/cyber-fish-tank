#include "tank_scene.h"

#include <algorithm>
#include <cmath>
#include <esp_random.h>

namespace sim {

namespace {

using gfx::Rgb565;

const TankTheme kThemes[TankScene::kThemeCount] = {
    // 0: 深海霓虹青 (Cyber Abyss)
    {
        "CyberAbyss",
        Rgb565(6, 28, 62),    // water_top
        Rgb565(2, 6, 18),     // water_bottom
        Rgb565(0, 180, 220),  // grid_color
        Rgb565(0, 220, 255),  // ray_color
        Rgb565(0, 250, 255),  // surface_color
        Rgb565(8, 16, 32),    // floor_fill
        Rgb565(0, 195, 235),  // floor_line
        Rgb565(255, 50, 190), // floor_node
        Rgb565(12, 95, 115),  // kelp_stem
        Rgb565(0, 255, 220),  // kelp_glow_a
        Rgb565(255, 45, 190), // kelp_glow_b
        Rgb565(175, 45, 255), // coral_color
    },
    // 1: 霓虹东京夜紫 (Neon Tokyo)
    {
        "NeonTokyo",
        Rgb565(34, 12, 64),   // water_top
        Rgb565(7, 4, 18),     // water_bottom
        Rgb565(215, 45, 195), // grid_color
        Rgb565(255, 65, 215), // ray_color
        Rgb565(255, 95, 235), // surface_color
        Rgb565(18, 8, 30),    // floor_fill
        Rgb565(225, 45, 180), // floor_line
        Rgb565(0, 245, 255),  // floor_node
        Rgb565(92, 26, 118),  // kelp_stem
        Rgb565(255, 55, 200), // kelp_glow_a
        Rgb565(0, 245, 255),  // kelp_glow_b
        Rgb565(255, 160, 40), // coral_color
    },
    // 2: 幽冥翡翠矩阵 (Bio-Matrix)
    {
        "BioMatrix",
        Rgb565(4, 38, 42),    // water_top
        Rgb565(2, 10, 14),    // water_bottom
        Rgb565(0, 200, 140),  // grid_color
        Rgb565(40, 255, 175), // ray_color
        Rgb565(90, 255, 200), // surface_color
        Rgb565(6, 20, 22),    // floor_fill
        Rgb565(25, 225, 150), // floor_line
        Rgb565(0, 215, 255),  // floor_node
        Rgb565(14, 108, 76),  // kelp_stem
        Rgb565(60, 255, 145), // kelp_glow_a
        Rgb565(0, 225, 255),  // kelp_glow_b
        Rgb565(255, 205, 40), // coral_color
    },
};

float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

}  // namespace

void TankScene::Init(int width, int height) {
    width_ = width;
    height_ = std::min(height, kMaxHeight);
    theme_idx_ = 0;
    elapsed_sec_ = 0.0f;

    RebuildGradientLut();

    // 布置 8 株前后景错落的赛博光纤水草
    const int kelp_xs[kKelpCount] = {20, 38, 66, 118, 212, 254, 282, 302};
    const int kelp_segs[kKelpCount] = {9, 6, 8, 5, 6, 9, 7, 10};
    const bool kelp_fg[kKelpCount] = {false, true, false, false, false, false, true, false};

    for (int i = 0; i < kKelpCount; ++i) {
        kelps_[i].base_x = kelp_xs[i];
        kelps_[i].segments = kelp_segs[i];
        kelps_[i].seg_len = RandF(6.5f, 8.2f);
        kelps_[i].phase = RandF(0.0f, 6.28f);
        kelps_[i].sway_amp = RandF(3.5f, 6.5f);
        kelps_[i].foreground = kelp_fg[i];
        kelps_[i].alt_color = (i % 2) == 1;
    }

    // 气泡池：前 14 个来自底部两侧赛博气石，后 10 个留给鱼嘴呼出
    for (int i = 0; i < kBubbleCount; ++i) {
        auto& b = bubbles_[i];
        if (i < 14) {
            b.active = true;
            b.from_vent = true;
            const bool left_vent = (i % 2) == 0;
            b.x = left_vent ? RandF(44.0f, 58.0f) : RandF(262.0f, 276.0f);
            b.y = RandF(18.0f, static_cast<float>(height_ - 20));
            b.vy = RandF(20.0f, 44.0f);
            b.phase = RandF(0.0f, 6.28f);
            b.radius = 1 + static_cast<int>(esp_random() % 3);
        } else {
            b.active = false;
            b.from_vent = false;
        }
    }

    // 浮游微尘发光粒子
    for (int i = 0; i < kPlanktonCount; ++i) {
        planktons_[i] = {
            RandF(4.0f, static_cast<float>(width_ - 4)),
            RandF(20.0f, static_cast<float>(height_ - 28)),
            RandF(-5.0f, 5.0f),
            RandF(-3.0f, 3.0f),
            RandF(0.0f, 6.28f),
            (i % 3) == 0
        };
    }
}

void TankScene::NextTheme() {
    theme_idx_ = (theme_idx_ + 1) % kThemeCount;
    RebuildGradientLut();
}

const char* TankScene::CurrentThemeName() const {
    return kThemes[theme_idx_].name;
}

void TankScene::RebuildGradientLut() {
    const auto& th = kThemes[theme_idx_];
    const int r0 = (th.water_top >> 11) & 0x1F;
    const int g0 = (th.water_top >> 5) & 0x3F;
    const int b0 = th.water_top & 0x1F;
    const int r1 = (th.water_bottom >> 11) & 0x1F;
    const int g1 = (th.water_bottom >> 5) & 0x3F;
    const int b1 = th.water_bottom & 0x1F;
    const int denom = std::max(1, height_ - 1);

    for (int y = 0; y < height_; ++y) {
        const int r = r0 + ((r1 - r0) * y) / denom;
        const int g = g0 + ((g1 - g0) * y) / denom;
        const int b = b0 + ((b1 - b0) * y) / denom;
        bg_lut_[y] = static_cast<uint16_t>((r << 11) | (g << 5) | b);
    }
}

void TankScene::EmitBubble(float x, float y, int radius) {
    for (int i = 14; i < kBubbleCount; ++i) {
        if (!bubbles_[i].active) {
            bubbles_[i] = {true, x, y, RandF(24.0f, 40.0f), RandF(0.0f, 6.28f), radius, false};
            return;
        }
    }
}

void TankScene::Update(float dt_sec) {
    elapsed_sec_ += dt_sec;

    for (auto& b : bubbles_) {
        if (!b.active) continue;
        b.y -= b.vy * dt_sec;
        b.x += std::sinf(elapsed_sec_ * 3.4f + b.phase) * 7.0f * dt_sec;
        if (b.y < 14.0f) {
            if (b.from_vent) {
                const bool left_vent = b.x < (width_ * 0.5f);
                b.x = left_vent ? RandF(44.0f, 58.0f) : RandF(262.0f, 276.0f);
                b.y = static_cast<float>(height_ - 20);
                b.vy = RandF(20.0f, 46.0f);
                b.radius = 1 + static_cast<int>(esp_random() % 3);
            } else {
                b.active = false;
            }
        }
    }

    for (auto& p : planktons_) {
        p.x += p.vx * dt_sec;
        p.y += (p.vy + std::sinf(elapsed_sec_ * 1.4f + p.phase) * 2.5f) * dt_sec;
        if (p.x < 2.0f) p.x = static_cast<float>(width_ - 3);
        if (p.x > width_ - 2.0f) p.x = 3.0f;
        if (p.y < 18.0f) p.y = static_cast<float>(height_ - 28);
        if (p.y > height_ - 26.0f) p.y = 20.0f;
    }
}

void TankScene::DrawKelpGroup(gfx::Canvas& canvas, bool foreground) const {
    const auto& th = kThemes[theme_idx_];
    const int floor_y = height_ - 18;

    for (const auto& k : kelps_) {
        if (k.foreground != foreground) continue;

        float prev_x = static_cast<float>(k.base_x);
        float prev_y = static_cast<float>(floor_y);
        const uint16_t glow_c = k.alt_color ? th.kelp_glow_b : th.kelp_glow_a;
        const uint8_t stem_alpha = foreground ? 225 : 165;

        for (int s = 1; s <= k.segments; ++s) {
            const float frac = static_cast<float>(s) / static_cast<float>(k.segments);
            const float sway = std::sinf(elapsed_sec_ * 1.85f + k.phase + s * 0.48f) *
                               k.sway_amp * frac * frac;
            const float nx = static_cast<float>(k.base_x) + sway;
            const float ny = static_cast<float>(floor_y) - s * k.seg_len;

            const int x0 = static_cast<int>(prev_x);
            const int y0 = static_cast<int>(prev_y);
            const int x1 = static_cast<int>(nx);
            const int y1 = static_cast<int>(ny);

            // 主茎 + 发光侧边线
            canvas.DrawLine(x0, y0, x1, y1, th.kelp_stem, stem_alpha);
            canvas.DrawLine(x0 + 1, y0, x1 + 1, y1, glow_c, foreground ? 105 : 70);

            // 隔节发光侧芽
            if ((s & 1) == 0 && s < k.segments) {
                const int dir = ((s >> 1) & 1) ? 1 : -1;
                canvas.DrawLine(x1, y1, x1 + dir * 4, y1 - 2, glow_c, foreground ? 150 : 100);
                canvas.AddPixel(x1 + dir * 4, y1 - 2, glow_c, 160);
            }

            prev_x = nx;
            prev_y = ny;
        }

        // 顶端赛博光纤脉冲光珠
        const float pulse = 0.55f + 0.45f * std::sinf(elapsed_sec_ * 3.0f + k.phase);
        const int tip_x = static_cast<int>(prev_x);
        const int tip_y = static_cast<int>(prev_y);
        canvas.DrawGlow(tip_x, tip_y, foreground ? 6 : 5, glow_c,
                        static_cast<uint8_t>((foreground ? 140 : 95) * pulse));
        canvas.PutPixel(tip_x, tip_y, Rgb565(240, 255, 255));
    }
}

void TankScene::RenderBackground(gfx::Canvas& canvas) const {
    const auto& th = kThemes[theme_idx_];
    uint16_t* fb = canvas.data();

    // 1. 极速查表填充深海渐变（每 4 行略微压暗形成细腻赛博扫描线质感）
    for (int y = 0; y < height_; ++y) {
        uint16_t c = bg_lut_[y];
        if ((y & 3) == 0) {
            c = gfx::BlendRgb565(c, 0x0000, 28);
        }
        uint16_t* row = fb + y * width_;
        for (int x = 0; x < width_; ++x) {
            row[x] = c;
        }
    }

    // 2. 倾斜摇曳的赛博水下丁达尔光束 (3 道)
    for (int r = 0; r < 3; ++r) {
        const float base_x = 58.0f + r * 102.0f + std::sinf(elapsed_sec_ * 0.45f + r * 2.1f) * 18.0f;
        const float half_w_top = 12.0f + r * 3.0f;
        const int max_ray_y = height_ - 26;
        for (int y = 12; y < max_ray_y; y += 2) {
            const float prog = static_cast<float>(y - 12) / static_cast<float>(max_ray_y - 12);
            const int cx = static_cast<int>(base_x + prog * 28.0f);
            const int hw = static_cast<int>(half_w_top + prog * 18.0f);
            const uint8_t alpha = static_cast<uint8_t>(26.0f * (1.0f - prog));
            if (alpha < 3) break;
            const int x0 = std::max(0, cx - hw);
            const int x1 = std::min(width_ - 1, cx + hw);
            uint16_t* row0 = fb + y * width_;
            uint16_t* row1 = fb + (y + 1) * width_;
            for (int x = x0; x <= x1; ++x) {
                row0[x] = gfx::AddRgb565(row0[x], th.ray_color, alpha);
                row1[x] = gfx::AddRgb565(row1[x], th.ray_color, alpha);
            }
        }
    }

    // 3. 极淡赛博科技透视网格
    for (int y = 48; y < height_ - 20; y += 36) {
        canvas.DrawHLine(0, y, width_, th.grid_color, 18);
    }
    for (int x = 32; x < width_; x += 40) {
        canvas.DrawVLine(x, 14, height_ - 34, th.grid_color, 14);
    }

    // 4. 远景海底赛博晶柱剪影与发光珊瑚簇
    const int floor_y = height_ - 18;
    const uint16_t ridge_col = gfx::BlendRgb565(th.floor_fill, th.grid_color, 35);
    canvas.FillRect(128, floor_y - 16, 22, 16, ridge_col, 160);
    canvas.FillRect(150, floor_y - 26, 16, 26, ridge_col, 180);
    canvas.FillRect(166, floor_y - 11, 20, 11, ridge_col, 150);
    canvas.DrawHLine(150, floor_y - 26, 16, th.coral_color, 150);
    canvas.DrawHLine(128, floor_y - 16, 22, th.floor_line, 110);

    // 左侧与右侧赛博发光晶簇
    const int crystal_xs[2] = {92, 232};
    for (int c = 0; c < 2; ++c) {
        const int cx = crystal_xs[c];
        canvas.DrawLine(cx, floor_y, cx - 5, floor_y - 14, th.coral_color, 190);
        canvas.DrawLine(cx, floor_y, cx, floor_y - 19, th.kelp_glow_b, 210);
        canvas.DrawLine(cx, floor_y, cx + 6, floor_y - 12, th.coral_color, 190);
        canvas.DrawGlow(cx, floor_y - 17, 7, th.coral_color, 85);
    }

    // 5. 底部赛博电路砂床（含流动数据光点）
    canvas.FillRect(0, floor_y, width_, height_ - floor_y, th.floor_fill, 235);
    canvas.DrawHLine(0, floor_y, width_, th.floor_line, 185);
    canvas.DrawHLine(0, floor_y + 1, width_, th.floor_line, 70);

    // 底部电路纹理与数据脉冲
    canvas.DrawHLine(14, floor_y + 7, 92, th.floor_line, 55);
    canvas.DrawHLine(132, floor_y + 11, 108, th.floor_line, 55);
    canvas.DrawHLine(252, floor_y + 6, 56, th.floor_line, 55);
    const int pulse_x1 = 14 + (static_cast<int>(elapsed_sec_ * 36.0f) % 90);
    const int pulse_x2 = 238 - (static_cast<int>(elapsed_sec_ * 42.0f) % 104);
    canvas.FillRect(pulse_x1, floor_y + 6, 4, 3, th.floor_node, 210);
    canvas.FillRect(pulse_x2, floor_y + 10, 4, 3, th.kelp_glow_a, 210);

    // 两侧气石出气口发光底座
    canvas.FillRect(44, floor_y - 3, 14, 4, th.floor_line, 180);
    canvas.FillRect(262, floor_y - 3, 14, 4, th.floor_line, 180);

    // 6. 中后景光纤水草
    DrawKelpGroup(canvas, false);

    // 7. 浮游荧光微粒
    for (const auto& p : planktons_) {
        const float tw = 0.4f + 0.6f * std::sinf(elapsed_sec_ * 2.6f + p.phase);
        const uint16_t pc = p.alt_color ? th.kelp_glow_b : th.kelp_glow_a;
        canvas.AddPixel(static_cast<int>(p.x), static_cast<int>(p.y), pc,
                        static_cast<uint8_t>(145.0f * tw));
    }

    // 8. 顶部双层霓虹水面波光
    for (int x = 0; x < width_; ++x) {
        const int wy1 = 11 + static_cast<int>(std::sinf(x * 0.055f + elapsed_sec_ * 2.8f) * 2.6f);
        const int wy2 = 14 + static_cast<int>(std::sinf(x * 0.085f - elapsed_sec_ * 2.1f) * 1.8f);
        canvas.AddPixel(x, wy1, th.surface_color, 200);
        canvas.AddPixel(x, wy1 + 1, th.surface_color, 85);
        canvas.AddPixel(x, wy2, th.kelp_glow_b, 95);
    }
}

void TankScene::RenderForeground(gfx::Canvas& canvas) const {
    const auto& th = kThemes[theme_idx_];

    // 前景水草（遮挡游过的鱼形成空间纵深）
    DrawKelpGroup(canvas, true);

    // 半透明发光气泡
    const uint16_t rim = gfx::BlendRgb565(th.surface_color, Rgb565(255, 255, 255), 110);
    const uint16_t hi = Rgb565(245, 255, 255);
    for (const auto& b : bubbles_) {
        if (!b.active) continue;
        const int bx = static_cast<int>(b.x);
        const int by = static_cast<int>(b.y);
        if (b.radius <= 1) {
            canvas.BlendPixel(bx, by, rim, 165);
        } else {
            canvas.DrawCircle(bx, by, b.radius, rim, 155);
            canvas.PutPixel(bx - 1, by - 1, hi);
        }
    }
}

}  // namespace sim
