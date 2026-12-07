#include "koi_pond_scene.h"
#include "koi_renderer.h"

#include <algorithm>
#include <cmath>
#include <esp_attr.h>
#include <esp_log.h>
#include <esp_random.h>

namespace koi {

namespace {

constexpr const char* kTag = "KoiPond";
constexpr float kPi = 3.1415927f;
constexpr float kTwoPi = 6.2831853f;

inline float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

inline float WrapAngle(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

// 物理感立体水波渲染：波峰朝向天光侧柔和泛亮、背光侧波谷微暗、并叠加水下像素微折射位移
IRAM_ATTR void DrawPhysicalRippleBand(gfx::Canvas& canvas, const KoiAssetStore& store,
                                      float cx, float cy, float radius, float max_radius,
                                      uint8_t peak_alpha, bool double_ring,
                                      int clip_y0, int clip_y1) {
    if (radius < 3.0f || peak_alpha < 8) return;
    const float prog = std::clamp(radius / std::max(1.0f, max_radius), 0.0f, 1.0f);
    const float fade = std::min(1.0f, prog * 5.0f) * (1.0f - prog) * (1.0f - prog * 0.35f);
    if (fade < 0.04f) return;

    const float half_w = double_ring ? (6.5f + prog * 3.5f) : (4.8f + prog * 2.5f);
    const float r_in = std::max(1.5f, radius - half_w);
    const float r_out = radius + half_w;
    const float r_in2 = r_in * r_in;
    const float r_out2 = r_out * r_out;

    const int h = canvas.height();
    const int min_y = std::max(std::max(2, clip_y0), static_cast<int>(std::floorf(cy - r_out)));
    const int max_y = std::min(std::min(h - 3, clip_y1 - 1), static_cast<int>(std::ceilf(cy + r_out)));
    if (min_y > max_y) return;

    const int w = canvas.width();
    const int min_x = std::max(2, static_cast<int>(std::floorf(cx - r_out)));
    const int max_x = std::min(w - 3, static_cast<int>(std::ceilf(cx + r_out)));
    if (min_x > max_x) return;

    const float inv_hw = 1.0f / half_w;
    const float wave_freq = double_ring ? (kTwoPi / half_w) : (kPi / half_w);
    const float amp_scale = (static_cast<float>(peak_alpha) * (1.0f / 255.0f)) * fade;
    const uint16_t crest_col = gfx::Rgb565(138, 168, 178);
    const uint16_t trough_col = gfx::Rgb565(3, 10, 14);
    uint16_t* pixels = canvas.data();

    for (int y = min_y; y <= max_y; ++y) {
        const float dy = (static_cast<float>(y) + 0.5f) - cy;
        const float dy2 = dy * dy;
        uint16_t* row = pixels + y * w;
        const float fy = static_cast<float>(y);

        for (int x = min_x; x <= max_x; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) - cx;
            const float d2 = dx * dx + dy2;
            if (d2 < r_in2 || d2 > r_out2) continue;
            if (store.SampleWaterOpenness(static_cast<float>(x), fy) < 16) continue;

            const float d = std::sqrtf(d2);
            const float rel = d - radius;
            const float u = 1.0f - std::fabs(rel) * inv_hw;
            const float env = u * u * amp_scale;
            if (env < 0.025f) continue;

            const float wave = gfx::FastSin(rel * wave_freq);
            const float inv_d = 1.0f / d;
            const float nx = dx * inv_d;
            const float ny = dy * inv_d;

            // 定向庭院天光高光 + 背光波谷阴影
            const float sky_dot = (nx * 0.52f - ny * 0.85f);
            const float shade = wave * (0.28f + 0.72f * sky_dot) * env;

            const float disp = wave * env * 2.2f;
            if (std::fabs(disp) > 0.25f) {
                const int ox = (nx * disp > 0.25f) ? 1 : ((nx * disp < -0.25f) ? -1 : 0);
                const int oy = (ny * disp > 0.25f) ? 1 : ((ny * disp < -0.25f) ? -1 : 0);
                const int sy = std::clamp(y + oy, clip_y0, clip_y1 - 1);
                const int sx = std::clamp(x + ox, 0, w - 1);
                row[x] = gfx::BlendRgb565(row[x], pixels[sy * w + sx], 96);
            }

            if (shade > 0.02f) {
                const uint8_t a = static_cast<uint8_t>(std::min(95.0f, shade * 175.0f));
                if (a >= 4) row[x] = gfx::AddRgb565(row[x], crest_col, a);
            } else if (shade < -0.02f) {
                const uint8_t a = static_cast<uint8_t>(std::min(88.0f, (-shade) * 165.0f));
                if (a >= 4) row[x] = gfx::BlendRgb565(row[x], trough_col, a);
            }
        }
    }
}

}  // namespace

bool KoiPondScene::Init(int width, int height, gfx::BandWorker* worker) {
    width_ = width;
    height_ = height;
    worker_ = worker;

    if (KoiAssetStore::GetInstance().Init() != ESP_OK) {
        ESP_LOGE(kTag, "KoiAssetStore init failed");
        return false;
    }

    elapsed_sec_ = 0.0f;
    ambient_drop_timer_ = RandF(4.5f, 8.5f);
    drizzle_timer_ = 0.0f;
    drizzle_drops_left_ = 0;

    for (auto& p : pellets_) p.active = false;
    for (auto& r : ripples_) r.active = false;
    for (auto& s : sparkles_) s.active = false;
    for (auto& l : leaves_) l.active = false;

    SpawnInitialKoi();
    // 保留 1 片从右下红枫自然飘落的小红枫叶点缀水面
    SpawnDriftingLeaf(false);

    ESP_LOGI(kTag, "Chinese Koi Pond (Irregular Corner-Rock) ready | Koi=%d/%d | DualRender=%s",
             ActiveKoiCount(), kMaxKoi, (worker_ && worker_->IsRunning()) ? "CPU0+CPU1" : "CPU0-only");
    return true;
}

const uint16_t* KoiPondScene::BackgroundPixels() const {
    const auto* bg = KoiAssetStore::GetInstance().Get(KoiAssetId::kPondBg);
    return bg ? bg->rgb565 : nullptr;
}

int KoiPondScene::ActiveKoiCount() const {
    int cnt = 0;
    for (const auto& k : koi_) {
        if (k.active) ++cnt;
    }
    return cnt;
}

void KoiPondScene::PickOpenWaterPoint(float& out_x, float& out_y, uint8_t min_openness) const {
    const auto& store = KoiAssetStore::GetInstance();
    for (int tries = 0; tries < 24; ++tries) {
        const float x = RandF(24.0f, static_cast<float>(width_ - 24));
        const float y = RandF(24.0f, static_cast<float>(height_ - 24));
        if (store.SampleWaterOpenness(x, y) >= min_openness) {
            out_x = x;
            out_y = y;
            return;
        }
    }
    out_x = 160.0f + RandF(-40.0f, 40.0f);
    out_y = 128.0f + RandF(-30.0f, 30.0f);
}

void KoiPondScene::RespawnKoiFromEdge(KoiFish& f) {
    // 从四面开阔水边（避开左上太湖石、右上小苔石、右下红枫石角）优雅游入，
    // 朝向池子另一侧的远距离直线航向，保证在屏内主要做舒展直游！
    const uint32_t edge = esp_random() % 4;
    float sx = 0.0f, sy = 0.0f, heading = 0.0f;
    float tx = 160.0f, ty = 120.0f;

    if (edge == 0) {
        // 左侧中下水域（避开左上太湖石 y < 86）游向右方
        sx = -42.0f;
        sy = RandF(96.0f, static_cast<float>(height_ - 24));
        tx = static_cast<float>(width_) + 70.0f;
        ty = RandF(44.0f, 168.0f);
    } else if (edge == 1) {
        // 右侧中段水域（避开右上 y < 38 与右下红枫 y > 165）游向左方
        sx = static_cast<float>(width_) + 42.0f;
        sy = RandF(46.0f, 158.0f);
        tx = -70.0f;
        ty = RandF(94.0f, static_cast<float>(height_ - 24));
    } else if (edge == 2) {
        // 顶部中段水域（x ∈ [106, 232]）斜向游向下/左下
        sx = RandF(108.0f, 230.0f);
        sy = -40.0f;
        tx = RandF(40.0f, 226.0f);
        ty = static_cast<float>(height_) + 70.0f;
    } else {
        // 底部开阔水域（x ∈ [24, 236]）斜向游向上/右上
        sx = RandF(28.0f, 234.0f);
        sy = static_cast<float>(height_) + 40.0f;
        tx = RandF(108.0f, 240.0f);
        ty = -70.0f;
    }

    heading = std::atan2f(ty - sy, tx - sx);
    InitKoiSpine(f, sx, sy, heading, f.scale, f.depth);
    f.turn_rate = 0.0f;
    f.target_x = tx;
    f.target_y = ty;
    f.target_timer = RandF(7.0f, 13.0f);
}

void KoiPondScene::SpawnInitialKoi() {
    static constexpr uint8_t kInitialSpecies[kInitialKoi] = {
        0,  // 红白（主景大鱼）
        4,  // 黄金
        1,  // 大正三色
        2,  // 昭和三色
        3,  // 丹顶
        5,  // 白金
        6,  // 浅黄（偏深水层）
        7,  // 金鳞墨鲤（深水层）
        0,  // 红白（中鱼）
        1,  // 大正三色
    };
    static constexpr float kInitialScale[kInitialKoi] = {
        0.60f, 0.58f, 0.56f, 0.55f, 0.54f,
        0.52f, 0.54f, 0.55f, 0.49f, 0.48f,
    };
    static constexpr float kInitialDepth[kInitialKoi] = {
        0.16f, 0.22f, 0.28f, 0.36f, 0.18f,
        0.46f, 0.68f, 0.78f, 0.38f, 0.56f,
    };

    for (int i = 0; i < kMaxKoi; ++i) {
        koi_[i].active = false;
    }

    for (int i = 0; i < kInitialKoi; ++i) {
        auto& f = koi_[i];
        f.active = true;
        f.species = kInitialSpecies[i];
        float sx = 160.0f;
        float sy = 128.0f;
        PickOpenWaterPoint(sx, sy, 135);
        // 初始舒展直线航向（贯穿无界大池，避免原地兜圈）
        const float heading = RandF(-kPi, kPi);
        InitKoiSpine(f, sx, sy, heading, kInitialScale[i], kInitialDepth[i]);
        f.base_speed = RandF(16.0f, 22.0f) * (1.12f - f.scale * 0.28f);
        f.speed = f.base_speed;
        f.target_speed = f.base_speed;
        f.wave_phase = RandF(0.0f, kTwoPi);
        f.fin_phase = RandF(0.0f, kTwoPi);
        f.depth_timer = RandF(6.0f, 14.0f);
        f.mood_timer = RandF(4.0f, 9.0f);
        f.wake_timer = RandF(1.2f, 2.8f);
        f.target_timer = RandF(6.0f, 12.0f);
        f.target_x = sx + std::cosf(heading) * 260.0f;
        f.target_y = sy + std::sinf(heading) * 260.0f;
    }
}

void KoiPondScene::EmitRipple(float x, float y, float max_radius, float speed,
                              uint8_t alpha, bool double_ring) {
    int slot = -1;
    float max_progress = -1.0f;
    int oldest = 0;
    for (int i = 0; i < kMaxRipples; ++i) {
        if (!ripples_[i].active) {
            slot = i;
            break;
        }
        const float prog = ripples_[i].radius / std::max(1.0f, ripples_[i].max_radius);
        if (prog > max_progress) {
            max_progress = prog;
            oldest = i;
        }
    }
    if (slot < 0) slot = oldest;

    ripples_[slot] = {true, x, y, 3.0f, max_radius, speed, alpha, double_ring};
}

void KoiPondScene::EmitSplashSparkles(float x, float y) {
    int emitted = 0;
    for (auto& sp : sparkles_) {
        if (!sp.active) {
            const float ang = RandF(0.0f, kTwoPi);
            const float spd = RandF(9.0f, 22.0f);
            sp = {true, x, y, std::cosf(ang) * spd, std::sinf(ang) * spd,
                  RandF(0.22f, 0.42f), 0.42f, gfx::Rgb565(215, 240, 244)};
            if (++emitted >= 4) break;
        }
    }
}

void KoiPondScene::SpawnDriftingLeaf(bool from_edge) {
    int slot = -1;
    for (int i = 0; i < kMaxLeaves; ++i) {
        if (!leaves_[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) slot = 0;

    auto& lf = leaves_[slot];
    lf.active = true;
    lf.asset = ((esp_random() & 1U) == 0) ? KoiAssetId::kMapleLeafLarge : KoiAssetId::kMapleLeafSmall;
    if (from_edge) {
        // 从右下角红枫枝头轻落水面，缓缓飘向池心/左上方
        lf.x = RandF(248.0f, 294.0f);
        lf.y = RandF(168.0f, 206.0f);
        EmitRipple(lf.x, lf.y, 26.0f, 20.0f, 130, false);
    } else {
        PickOpenWaterPoint(lf.x, lf.y, 120);
    }
    lf.vx = RandF(-4.2f, -1.8f);
    lf.vy = RandF(-2.0f, 0.6f);
    lf.rot = RandF(0.0f, kTwoPi);
    lf.vrot = RandF(-0.18f, 0.18f);
    lf.age = 0.0f;
    lf.lifespan = RandF(28.0f, 44.0f);
}

void KoiPondScene::OnTouch(int x, int y) {
    const auto& store = KoiAssetStore::GetInstance();
    float fx = static_cast<float>(x);
    float fy = static_cast<float>(y);
    if (store.SampleWaterOpenness(fx, fy) < 28) {
        fx += (160.0f - fx) * 0.25f;
        fy += (120.0f - fy) * 0.25f;
    }

    EmitRipple(fx, fy, 48.0f, 30.0f, 205, true);

    static constexpr uint16_t kKoiPelletColors[3] = {
        gfx::Rgb565(228, 166, 68),
        gfx::Rgb565(242, 194, 96),
        gfx::Rgb565(198, 134, 52),
    };

    const int drop_cnt = 5;
    for (int k = 0; k < drop_cnt; ++k) {
        int slot = -1;
        float oldest_age = -1.0f;
        int oldest_idx = 0;
        for (int i = 0; i < kMaxPellets; ++i) {
            if (!pellets_[i].active) {
                slot = i;
                break;
            }
            if (pellets_[i].age > oldest_age) {
                oldest_age = pellets_[i].age;
                oldest_idx = i;
            }
        }
        if (slot < 0) slot = oldest_idx;

        const float ang = RandF(0.0f, kTwoPi);
        const float dist = RandF(3.0f, 16.0f);
        const float px = std::clamp(fx + std::cosf(ang) * dist, 14.0f, static_cast<float>(width_ - 14));
        const float py = std::clamp(fy + std::sinf(ang) * dist, 14.0f, static_cast<float>(height_ - 14));
        pellets_[slot] = {
            true, px, py,
            std::cosf(ang) * RandF(4.0f, 10.0f),
            std::sinf(ang) * RandF(4.0f, 10.0f),
            0.0f, RandF(0.0f, kTwoPi),
            kKoiPelletColors[esp_random() % 3],
        };
    }

    for (auto& f : koi_) {
        if (!f.active) continue;
        const float dx = fx - f.node_x[0];
        const float dy = fy - f.node_y[0];
        if (dx * dx + dy * dy < 200.0f * 200.0f) {
            f.target_depth = RandF(0.04f, 0.14f);
            f.depth_timer = RandF(4.5f, 7.5f);
        }
    }
}

void KoiPondScene::TriggerZenEvent() {
    if ((esp_random() & 1U) == 0) {
        SpawnDriftingLeaf(true);
        ESP_LOGI(kTag, "Zen event: crimson maple leaf drifting from bottom-right");
    } else {
        drizzle_drops_left_ = 5;
        drizzle_timer_ = 0.05f;
        ESP_LOGI(kTag, "Zen event: courtyard light drizzle");
    }
}

void KoiPondScene::Update(float dt_sec) {
    elapsed_sec_ += dt_sec;
    const auto& store = KoiAssetStore::GetInstance();

    // 1. 偶尔轻落一滴静水涟漪
    ambient_drop_timer_ -= dt_sec;
    if (ambient_drop_timer_ <= 0.0f) {
        ambient_drop_timer_ = RandF(6.5f, 12.0f);
        float rx = 160.0f, ry = 120.0f;
        PickOpenWaterPoint(rx, ry, 100);
        EmitRipple(rx, ry, RandF(26.0f, 40.0f), RandF(19.0f, 25.0f), 145, true);
    }

    if (drizzle_drops_left_ > 0) {
        drizzle_timer_ -= dt_sec;
        if (drizzle_timer_ <= 0.0f) {
            drizzle_timer_ = RandF(0.22f, 0.48f);
            --drizzle_drops_left_;
            float rx = 160.0f, ry = 120.0f;
            PickOpenWaterPoint(rx, ry, 80);
            EmitRipple(rx, ry, RandF(28.0f, 42.0f), RandF(22.0f, 29.0f), 175, true);
        }
    }

    // 2. 飘落红枫叶
    int active_leaves = 0;
    for (auto& lf : leaves_) {
        if (!lf.active) continue;
        lf.age += dt_sec;
        lf.x += (lf.vx + gfx::FastSin(elapsed_sec_ * 0.65f + lf.rot) * 0.9f) * dt_sec;
        lf.y += (lf.vy + gfx::FastSin(elapsed_sec_ * 0.45f + lf.age) * 0.7f) * dt_sec;
        lf.rot += lf.vrot * dt_sec;
        if (lf.age >= lf.lifespan || lf.x < -18.0f || lf.x > width_ + 18.0f ||
            lf.y < -18.0f || lf.y > height_ + 18.0f) {
            lf.active = false;
            continue;
        }
        ++active_leaves;
    }
    if (active_leaves < 1 && (esp_random() % 540) == 0) {
        SpawnDriftingLeaf(true);
    }

    // 3. 浮水锦鲤粮
    bool has_food = false;
    const float pellet_drag = std::exp(-2.6f * dt_sec);
    for (auto& p : pellets_) {
        if (!p.active) continue;
        p.age += dt_sec;
        if (p.age > 22.0f) {
            p.active = false;
            continue;
        }
        p.vx *= pellet_drag;
        p.vy *= pellet_drag;
        p.x += (p.vx + gfx::FastSin(elapsed_sec_ * 1.7f + p.phase) * 1.3f) * dt_sec;
        p.y += (p.vy + gfx::FastSin(elapsed_sec_ * 1.4f + p.phase + 1.3f) * 1.0f) * dt_sec;
        has_food = true;
    }

    // 4. 四面无界大池直游导航 + 仅三处边角假山自然避让
    for (int i = 0; i < kMaxKoi; ++i) {
        auto& f = koi_[i];
        if (!f.active) continue;

        const float hx = f.node_x[0];
        const float hy = f.node_y[0];

        // 4.1 整条鱼完全游出四面任意屏幕边界外 -> 从另一侧开阔水边自然游入
        if (hx < -72.0f || hx > static_cast<float>(width_) + 72.0f ||
            hy < -72.0f || hy > static_cast<float>(height_) + 72.0f) {
            RespawnKoiFromEdge(f);
            continue;
        }

        // 4.2 觅食优先
        int food_idx = -1;
        float best_food_d2 = 210.0f * 210.0f;
        if (has_food) {
            for (int p = 0; p < kMaxPellets; ++p) {
                if (!pellets_[p].active) continue;
                const float dx = pellets_[p].x - hx;
                const float dy = pellets_[p].y - hy;
                const float d2 = dx * dx + dy * dy;
                if (d2 < best_food_d2) {
                    best_food_d2 = d2;
                    food_idx = p;
                }
            }
        }

        // 4.3 深浅浮沉与舒缓巡航节奏
        f.depth_timer -= dt_sec;
        if (food_idx >= 0) {
            f.target_depth = 0.08f;
        } else if (f.depth_timer <= 0.0f) {
            f.depth_timer = RandF(7.0f, 16.0f);
            const bool prefers_deep = (f.species == 6 || f.species == 7);
            f.target_depth = prefers_deep ? RandF(0.42f, 0.84f) : RandF(0.16f, 0.62f);
        }

        f.mood_timer -= dt_sec;
        if (food_idx >= 0) {
            f.target_speed = f.base_speed * 1.50f;
        } else if (f.mood_timer <= 0.0f) {
            f.mood_timer = RandF(4.0f, 9.0f);
            f.target_speed = f.base_speed * RandF(0.78f, 1.18f);
        }

        // 4.4 目标航向：屏内几乎走平滑直线，偶尔缓慢微调航向
        float desired_turn = 0.0f;
        if (food_idx >= 0) {
            const float fx = pellets_[food_idx].x;
            const float fy = pellets_[food_idx].y;
            if (best_food_d2 < 11.0f * 11.0f) {
                pellets_[food_idx].active = false;
                EmitRipple(fx, fy, 36.0f, 26.0f, 185, true);
                EmitSplashSparkles(fx, fy);
                f.target_speed = f.base_speed * 0.90f;
                // 吃完后继续沿当前朝向直游舒展，不原地打转
                f.target_x = hx + std::cosf(f.heading) * 260.0f;
                f.target_y = hy + std::sinf(f.heading) * 260.0f;
            } else {
                const float ang = std::atan2f(fy - hy, fx - hx);
                desired_turn = std::clamp(WrapAngle(ang - f.heading) * 1.45f, -1.25f, 1.25f);
            }
        } else {
            f.target_timer -= dt_sec;
            const float gx = f.target_x - hx;
            const float gy = f.target_y - hy;
            if (f.target_timer <= 0.0f || gx * gx + gy * gy < 32.0f * 32.0f) {
                f.target_timer = RandF(6.5f, 13.0f);
                // 沿大致前进方向加小幅优雅偏转，让锦鲤持续舒展远游
                const float next_ang = WrapAngle(f.heading + RandF(-0.45f, 0.45f));
                f.target_x = hx + std::cosf(next_ang) * 280.0f;
                f.target_y = hy + std::sinf(next_ang) * 280.0f;
            }
            const float ang = std::atan2f(f.target_y - hy, f.target_x - hx);
            const float err = WrapAngle(ang - f.heading);
            // 航向偏差很小时置 0，确保直游期角速度严格归零、鱼身完全舒展平直！
            if (std::fabs(err) > 0.06f) {
                desired_turn = std::clamp(err * 1.05f, -0.82f, 0.82f);
            }
        }

        // 4.5 同深度轻柔避让
        float sep_x = 0.0f;
        float sep_y = 0.0f;
        for (int j = 0; j < kMaxKoi; ++j) {
            if (j == i || !koi_[j].active) continue;
            if (std::fabs(f.depth - koi_[j].depth) > 0.25f) continue;
            const float dx = hx - koi_[j].node_x[1];
            const float dy = hy - koi_[j].node_y[1];
            const float d2 = dx * dx + dy * dy;
            if (d2 > 1.0f && d2 < 24.0f * 24.0f) {
                const float inv_d = 1.0f / std::sqrtf(d2);
                const float w = (24.0f - std::sqrtf(d2)) / 24.0f;
                sep_x += dx * inv_d * w;
                sep_y += dy * inv_d * w;
            }
        }
        if (sep_x * sep_x + sep_y * sep_y > 0.08f) {
            const float sep_ang = std::atan2f(sep_y, sep_x);
            desired_turn += std::clamp(WrapAngle(sep_ang - f.heading) * 0.65f, -0.45f, 0.45f);
        }

        // 4.6 仅在屏幕内探测 3 处边角实体假山（左上太湖石/右上小苔石/右下石尖），平滑绕开后即刻拉直
        if (hx >= 0.0f && hx < static_cast<float>(width_) &&
            hy >= 0.0f && hy < static_cast<float>(height_)) {
            const float probe = 24.0f;
            const float fx = hx + std::cosf(f.heading) * probe;
            const float fy = hy + std::sinf(f.heading) * probe;
            if (fx >= 0.0f && fx < static_cast<float>(width_) &&
                fy >= 0.0f && fy < static_cast<float>(height_)) {
                const uint8_t open_fwd = store.SampleWaterOpenness(fx, fy);
                if (open_fwd < 90) {
                    const float l_ang = f.heading - 0.60f;
                    const float r_ang = f.heading + 0.60f;
                    const uint8_t open_l = store.SampleWaterOpenness(
                        hx + std::cosf(l_ang) * (probe + 6.0f),
                        hy + std::sinf(l_ang) * (probe + 6.0f));
                    const uint8_t open_r = store.SampleWaterOpenness(
                        hx + std::cosf(r_ang) * (probe + 6.0f),
                        hy + std::sinf(r_ang) * (probe + 6.0f));
                    const float urg = std::clamp((96.0f - static_cast<float>(open_fwd)) / 80.0f, 0.25f, 1.0f);
                    desired_turn = (open_l >= open_r ? -1.15f : 1.15f) * urg;
                    // 同步顺势偏转远目标，绕过石角后立即恢复直游！
                    const float steer_ang = WrapAngle(f.heading + (open_l >= open_r ? -0.55f : 0.55f));
                    f.target_x = hx + std::cosf(steer_ang) * 260.0f;
                    f.target_y = hy + std::sinf(steer_ang) * 260.0f;
                }
            }
        }

        f.turn_rate += (std::clamp(desired_turn, -1.25f, 1.25f) - f.turn_rate) * std::min(1.0f, dt_sec * 4.2f);
        f.speed += (f.target_speed - f.speed) * std::min(1.0f, dt_sec * 2.5f);

        StepKoiSpine(f, dt_sec);

        // 4.7 浅层锦鲤偶尔轻拖一圈极柔和尾波
        f.wake_timer -= dt_sec;
        if (f.wake_timer <= 0.0f) {
            f.wake_timer = RandF(2.4f, 4.4f);
            if (f.depth < 0.22f && f.speed > 21.0f &&
                f.render_x[6] > 18.0f && f.render_x[6] < width_ - 18.0f &&
                f.render_y[6] > 18.0f && f.render_y[6] < height_ - 18.0f) {
                EmitRipple(f.render_x[6], f.render_y[6], 20.0f, 15.0f, 92, false);
            }
        }
    }

    // 5. 更新水波涟漪
    for (auto& r : ripples_) {
        if (!r.active) continue;
        r.radius += r.speed * dt_sec;
        if (r.radius >= r.max_radius) {
            r.active = false;
        }
    }

    // 6. 更新水花微光
    for (auto& sp : sparkles_) {
        if (!sp.active) continue;
        sp.ttl -= dt_sec;
        if (sp.ttl <= 0.0f) {
            sp.active = false;
            continue;
        }
        sp.x += sp.vx * dt_sec;
        sp.y += sp.vy * dt_sec;
        sp.vx *= 0.92f;
        sp.vy *= 0.92f;
    }
}

void KoiPondScene::BandWorkerEntry(void* ctx, int clip_y0, int clip_y1) {
    const auto* self = static_cast<const KoiPondScene*>(ctx);
    self->RenderBand(self->snapshot_, clip_y0, clip_y1);
}

void KoiPondScene::RenderRipplesBand(gfx::Canvas& canvas, int clip_y0, int clip_y1) const {
    const auto& store = KoiAssetStore::GetInstance();
    for (const auto& r : ripples_) {
        if (!r.active) continue;
        DrawPhysicalRippleBand(canvas, store, r.x, r.y, r.radius, r.max_radius,
                               r.peak_alpha, r.double_ring, clip_y0, clip_y1);
    }
}

void KoiPondScene::RenderPelletsAndSparklesBand(gfx::Canvas& canvas, int clip_y0, int clip_y1) const {
    const int w = canvas.width();
    uint16_t* pixels = canvas.data();

    for (const auto& p : pellets_) {
        if (!p.active) continue;
        const int px = static_cast<int>(p.x);
        const int py = static_cast<int>(p.y);
        if (py + 2 < clip_y0 || py - 2 >= clip_y1 || px < 2 || px >= w - 2) continue;

        if (py + 1 >= clip_y0 && py + 1 < clip_y1) {
            pixels[(py + 1) * w + (px + 1)] = gfx::BlendRgb565(
                pixels[(py + 1) * w + (px + 1)], gfx::Rgb565(6, 14, 16), 140);
        }
        for (int dy = -1; dy <= 1; ++dy) {
            const int yy = py + dy;
            if (yy < clip_y0 || yy >= clip_y1) continue;
            for (int dx = -1; dx <= 1; ++dx) {
                if (std::abs(dx) + std::abs(dy) > 1) continue;
                const uint16_t c = (dx == 0 && dy == -1) ? gfx::Rgb565(255, 232, 168) : p.color;
                pixels[yy * w + (px + dx)] = c;
            }
        }
    }

    for (const auto& sp : sparkles_) {
        if (!sp.active) continue;
        const int px = static_cast<int>(sp.x);
        const int py = static_cast<int>(sp.y);
        if (py < clip_y0 || py >= clip_y1 || px < 0 || px >= w) continue;
        const uint8_t a = static_cast<uint8_t>(std::clamp(sp.ttl / sp.max_ttl, 0.0f, 1.0f) * 200.0f);
        pixels[py * w + px] = gfx::AddRgb565(pixels[py * w + px], sp.color, a);
    }
}

void KoiPondScene::RenderBand(const RenderSnapshot& snap, int clip_y0, int clip_y1) const {
    const auto& store = KoiAssetStore::GetInstance();
    auto& canvas = *snap.canvas;

    // 1. 由深到浅绘制全部锦鲤（真实弯曲剪影阴影 -> 双胸鳍 -> 零白边 S 弧躯干）
    for (int k = 0; k < snap.koi_count; ++k) {
        RenderKoiBand(canvas, koi_[snap.sorted_koi[k]], store, clip_y0, clip_y1);
    }

    // 2. 物理明暗折射水波 + 浮水锦鲤粮与水花
    RenderRipplesBand(canvas, clip_y0, clip_y1);
    RenderPelletsAndSparklesBand(canvas, clip_y0, clip_y1);

    // 3. 从右下红枫偶落水面的零星飘叶
    for (const auto& lf : leaves_) {
        if (!lf.active) continue;
        const auto* sp = store.Get(lf.asset);
        if (!sp) continue;
        float fade = 1.0f;
        if (lf.age < 1.0f) fade = lf.age;
        else if (lf.lifespan - lf.age < 2.0f) fade = std::max(0.0f, (lf.lifespan - lf.age) * 0.5f);
        RenderBotanicalBand(canvas, *sp, lf.x, lf.y, lf.rot, 1.0f, true,
                            static_cast<uint8_t>(fade * 240.0f), clip_y0, clip_y1);
    }

    // 4. 三处边角前景遮挡层（左上太湖石、右上苔石、右下红枫枝叶）
    RenderPondForegroundBand(canvas, store, clip_y0, clip_y1);
}

void KoiPondScene::Render(gfx::Canvas& canvas, bool background_ready) const {
    const auto* bg = BackgroundPixels();
    if (!background_ready && bg) {
        canvas.CopyFrom(bg);
    }

    snapshot_.canvas = &canvas;
    int cnt = 0;
    for (int i = 0; i < kMaxKoi; ++i) {
        if (koi_[i].active) {
            snapshot_.sorted_koi[cnt++] = i;
        }
    }
    for (int i = 1; i < cnt; ++i) {
        const int key = snapshot_.sorted_koi[i];
        const float key_depth = koi_[key].depth;
        int j = i - 1;
        while (j >= 0 && koi_[snapshot_.sorted_koi[j]].depth < key_depth) {
            snapshot_.sorted_koi[j + 1] = snapshot_.sorted_koi[j];
            --j;
        }
        snapshot_.sorted_koi[j + 1] = key;
    }
    snapshot_.koi_count = cnt;

    // 无界全屏大池，双核按中线 y=120 完美均分
    constexpr int kSplitY = 120;
    if (worker_ && worker_->IsRunning() &&
        worker_->Dispatch(BandWorkerEntry, const_cast<KoiPondScene*>(this), 0, kSplitY)) {
        RenderBand(snapshot_, kSplitY, height_);
        if (!worker_->WaitDone(1000)) {
            ESP_LOGE(kTag, "CPU1 render worker timed out on KoiPondScene!");
        }
    } else {
        RenderBand(snapshot_, 0, height_);
    }
}

}  // namespace koi
