#include "fish_manager.h"

#include <algorithm>
#include <cmath>
#include <esp_log.h>
#include <esp_random.h>

namespace sim {

namespace {

constexpr const char* kTag = "FishMgr";

float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

int RandInt(int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(esp_random() % static_cast<uint32_t>(hi - lo + 1));
}

}  // namespace

void FishManager::Init(int width, int height) {
    width_ = width;
    height_ = height;
    elapsed_sec_ = 0.0f;
    spawn_cooldown_ = 6.5f;

    for (auto& f : fish_) f.state = FishState::kInactive;
    for (auto& t : trails_) t.active = false;
    for (auto& b : beams_) b.active = false;

    // 开机立刻布置 7 条错落多样的赛博鱼群，点亮即满屏生机
    const SpeciesId starter[] = {
        SpeciesId::kNeonTetra,
        SpeciesId::kNeonTetra,
        SpeciesId::kCyberKoi,
        SpeciesId::kHoloAngel,
        SpeciesId::kCyberJelly,
        SpeciesId::kPulsePuffer,
        PickRandomSpecies(esp_random()),
    };

    for (const auto sp : starter) {
        const int slot = AllocFishSlot();
        if (slot < 0) break;
        const auto& spec = GetSpeciesSpec(sp);
        auto& f = fish_[slot];
        f.state = FishState::kSwimming;
        f.species = sp;
        f.palette = PickRandomPalette(sp, esp_random());
        f.x = RandF(36.0f, static_cast<float>(width_ - 56));
        f.y = RandF(height_ * spec.min_y_ratio, height_ * spec.max_y_ratio);
        f.facing_right = (esp_random() & 1U) == 0;
        f.cruise_speed = RandF(spec.min_speed, spec.max_speed);
        f.vx = f.facing_right ? f.cruise_speed : -f.cruise_speed;
        f.vy = RandF(-5.0f, 5.0f);
        f.age_sec = RandF(0.0f, 15.0f);
        f.max_life_sec = RandF(32.0f, 65.0f);
        f.anim_phase = RandF(0.0f, 6.28f);
        f.wander_timer = RandF(1.0f, 4.0f);
        f.dash_timer = 0.0f;
        f.puff_timer = 0.0f;
        f.spawn_progress = 1.0f;
        f.bubble_timer = RandF(3.0f, 11.0f);
        f.hue_offset = RandF(0.0f, 360.0f);
        PickNewWanderTarget(f);
    }

    ESP_LOGI(kTag, "Initialized cyber tank with %d starter fish", ActiveCount());
}

int FishManager::ActiveCount() const {
    int cnt = 0;
    for (const auto& f : fish_) {
        if (f.state != FishState::kInactive) ++cnt;
    }
    return cnt;
}

int FishManager::AllocFishSlot() {
    for (int i = 0; i < kMaxFish; ++i) {
        if (fish_[i].state == FishState::kInactive) return i;
    }
    return -1;
}

void FishManager::TriggerBeam(int x, int y, int half_w, uint16_t color) {
    for (auto& b : beams_) {
        if (!b.active) {
            b = {true, x, y, half_w, 0.0f, 0.78f, color};
            return;
        }
    }
}

void FishManager::EmitTrail(float x, float y, float vx, float vy,
                            uint16_t color, uint8_t size, float life) {
    for (auto& t : trails_) {
        if (!t.active) {
            t = {true, x, y, vx, vy, life, life, color, size};
            return;
        }
    }
}

void FishManager::PickNewWanderTarget(Fish& f) const {
    const auto& spec = GetSpeciesSpec(f.species);
    const float margin_x = 26.0f;
    const float min_y = std::max(22.0f, height_ * spec.min_y_ratio);
    const float max_y = std::min(static_cast<float>(height_ - 34), height_ * spec.max_y_ratio);

    // 倾向选择距离当前位置较远的新目标点，让鱼游得舒展
    float tx = RandF(margin_x, static_cast<float>(width_) - margin_x);
    if (std::fabs(tx - f.x) < 60.0f) {
        tx = (f.x < width_ * 0.5f) ? RandF(width_ * 0.55f, width_ - margin_x)
                                   : RandF(margin_x, width_ * 0.45f);
    }
    f.target_x = tx;
    f.target_y = RandF(min_y, std::max(min_y + 10.0f, max_y));
    f.wander_timer = RandF(2.8f, 6.5f);
}

void FishManager::SpawnSpecies(SpeciesId id, bool teleport_in, float override_y, int force_dir) {
    const int slot = AllocFishSlot();
    if (slot < 0) return;

    const auto& spec = GetSpeciesSpec(id);
    auto& f = fish_[slot];
    f.species = id;
    f.palette = PickRandomPalette(id, esp_random());
    f.cruise_speed = RandF(spec.min_speed, spec.max_speed);
    f.age_sec = 0.0f;
    f.max_life_sec = (spec.rarity == Rarity::kLegendary) ? RandF(45.0f, 70.0f)
                                                         : RandF(28.0f, 62.0f);
    f.anim_phase = RandF(0.0f, 6.28f);
    f.dash_timer = 0.0f;
    f.puff_timer = 0.0f;
    f.trail_accum = 0.0f;
    f.bubble_timer = RandF(4.0f, 12.0f);
    f.hue_offset = RandF(0.0f, 360.0f);

    const float min_y = std::max(24.0f, height_ * spec.min_y_ratio);
    const float max_y = std::min(static_cast<float>(height_ - 36), height_ * spec.max_y_ratio);
    const float spawn_y = (override_y > 0.0f)
                              ? std::clamp(override_y, min_y, max_y)
                              : RandF(min_y, std::max(min_y + 10.0f, max_y));

    const bool from_left = (force_dir != 0) ? (force_dir > 0) : ((esp_random() & 1U) == 0);
    f.facing_right = from_left;

    if (teleport_in) {
        f.state = FishState::kSpawningBeam;
        f.x = RandF(52.0f, static_cast<float>(width_ - 52));
        f.y = spawn_y;
        f.vx = f.facing_right ? (f.cruise_speed * 0.4f) : (-f.cruise_speed * 0.4f);
        f.vy = 0.0f;
        f.spawn_progress = 0.0f;
        TriggerBeam(static_cast<int>(f.x), static_cast<int>(f.y),
                    (spec.sprite_w * spec.render_scale) / 2 + 4, f.palette.glow_color);
    } else {
        f.state = FishState::kSwimming;
        const float half_w = (spec.sprite_w * spec.render_scale) * 0.5f + 8.0f;
        f.x = from_left ? -half_w : (static_cast<float>(width_) + half_w);
        f.y = spawn_y;
        f.vx = from_left ? f.cruise_speed : -f.cruise_speed;
        f.vy = RandF(-4.0f, 4.0f);
        f.spawn_progress = 1.0f;
    }

    PickNewWanderTarget(f);
    ESP_LOGI(kTag, "Spawned %s (%s) at (%.0f, %.0f)",
             spec.name, teleport_in ? "beam" : "edge", f.x, f.y);
}

void FishManager::SummonRandomFish(bool boost_rarity) {
    // 如果鱼缸已满，优雅让最老的一条先离场，腾出槽位
    if (AllocFishSlot() < 0) {
        int oldest_idx = -1;
        float oldest_age = -1.0f;
        for (int i = 0; i < kMaxFish; ++i) {
            if (fish_[i].state == FishState::kSwimming && fish_[i].age_sec > oldest_age) {
                oldest_age = fish_[i].age_sec;
                oldest_idx = i;
            }
        }
        if (oldest_idx >= 0) {
            fish_[oldest_idx].state = FishState::kLeaving;
            fish_[oldest_idx].leave_right = fish_[oldest_idx].x >= (width_ * 0.5f);
        }
        return;
    }

    SpeciesId sp = PickRandomSpecies(esp_random());
    if (boost_rarity) {
        // 手动按 BOOT 抽鱼时，提高稀有/少见鱼出现率，更有盲盒惊喜感
        const uint32_t roll = esp_random() % 100;
        if (roll < 20) {
            sp = SpeciesId::kHoloArowana;
        } else if (roll < 42) {
            sp = SpeciesId::kNeonManta;
        } else if (roll < 62) {
            sp = SpeciesId::kAbyssAngler;
        } else if (roll < 80) {
            sp = (esp_random() & 1U) ? SpeciesId::kCyberJelly : SpeciesId::kPulsePuffer;
        }
    }
    SpawnSpecies(sp, true);
}

void FishManager::OnTouch(int x, int y) {
    for (auto& f : fish_) {
        if (f.state != FishState::kSwimming) continue;
        const float dx = f.x - static_cast<float>(x);
        const float dy = f.y - static_cast<float>(y);
        const float dist2 = dx * dx + dy * dy;
        if (dist2 < 85.0f * 85.0f) {
            const auto& spec = GetSpeciesSpec(f.species);
            if (spec.can_puff) {
                f.puff_timer = 3.2f;
            }
            const float dist = std::sqrt(dist2) + 1.0f;
            const float boost = spec.is_jellyfish ? 45.0f : 95.0f;
            f.vx = (dx / dist) * boost;
            f.vy = (dy / dist) * (boost * 0.65f);
            f.dash_timer = 0.85f;
            if (!spec.is_jellyfish && std::fabs(f.vx) > 2.0f) {
                f.facing_right = f.vx > 0.0f;
            }
            PickNewWanderTarget(f);
        }
    }
}

void FishManager::Update(float dt_sec, TankScene& scene) {
    elapsed_sec_ += dt_sec;

    // 1. 更新传送光束
    for (auto& b : beams_) {
        if (!b.active) continue;
        b.age += dt_sec;
        if (b.age >= b.duration) {
            b.active = false;
        }
    }

    // 2. 更新尾迹发光粒子
    for (auto& t : trails_) {
        if (!t.active) continue;
        t.life -= dt_sec;
        if (t.life <= 0.0f) {
            t.active = false;
            continue;
        }
        t.x += t.vx * dt_sec;
        t.y += t.vy * dt_sec;
        t.vx *= 0.94f;
        t.vy -= 4.0f * dt_sec;  // 微微上浮消散
    }

    // 3. 定时随机刷鱼调度
    spawn_cooldown_ -= dt_sec;
    const int active = ActiveCount();
    if (spawn_cooldown_ <= 0.0f && active < kMaxAutoFish) {
        const SpeciesId sp = PickRandomSpecies(esp_random());
        const auto& spec = GetSpeciesSpec(sp);

        if (sp == SpeciesId::kNeonTetra && active <= kMaxAutoFish - 2) {
            // 霓虹灯鱼成群结伴游入 (2~3 条)
            const int group = std::min(RandInt(2, 3), kMaxAutoFish - active);
            const float base_y = RandF(50.0f, 165.0f);
            const int dir = (esp_random() & 1U) ? 1 : -1;
            for (int g = 0; g < group; ++g) {
                SpawnSpecies(sp, false, base_y + (g - 1) * 16.0f, dir);
            }
        } else {
            // 稀有/传说鱼 65% 概率通过赛博全息光束传送入场，其余自然游入
            const bool beam = (spec.rarity == Rarity::kLegendary) ||
                              (spec.rarity == Rarity::kRare && (esp_random() % 100) < 65) ||
                              ((esp_random() % 100) < 18);
            SpawnSpecies(sp, beam);
        }

        // 缸里鱼较少时刷得快些，鱼较多时悠闲更替
        spawn_cooldown_ = (active < kMinTargetFish) ? RandF(2.5f, 4.5f) : RandF(6.5f, 13.0f);
    }

    // 4. 更新每一条鱼的物理、游动 AI 与动画
    for (int i = 0; i < kMaxFish; ++i) {
        auto& f = fish_[i];
        if (f.state == FishState::kInactive) continue;

        const auto& spec = GetSpeciesSpec(f.species);
        f.age_sec += dt_sec;
        f.anim_phase += dt_sec * spec.anim_hz * (f.dash_timer > 0.0f ? 2.0f : 1.0f);
        if (f.dash_timer > 0.0f) f.dash_timer -= dt_sec;
        if (f.puff_timer > 0.0f) f.puff_timer -= dt_sec;

        // 传送实体化阶段
        if (f.state == FishState::kSpawningBeam) {
            f.spawn_progress += dt_sec * 1.65f;
            if (f.spawn_progress >= 1.0f) {
                f.spawn_progress = 1.0f;
                f.state = FishState::kSwimming;
            }
            continue;
        }

        // 寿命到期且缸内鱼足够时，优雅游离屏幕
        if (f.state == FishState::kSwimming &&
            f.age_sec >= f.max_life_sec &&
            active > kMinTargetFish) {
            f.state = FishState::kLeaving;
            f.leave_right = f.x >= (width_ * 0.5f);
        }

        if (f.state == FishState::kLeaving) {
            const float desired_vx = f.leave_right ? (f.cruise_speed * 1.15f)
                                                   : (-f.cruise_speed * 1.15f);
            f.vx += (desired_vx - f.vx) * std::min(1.0f, dt_sec * 3.0f);
            f.vy *= 0.96f;
            if (!spec.is_jellyfish) {
                f.facing_right = f.leave_right;
            }
            f.x += f.vx * dt_sec;
            f.y += f.vy * dt_sec;

            const float out_margin = (spec.sprite_w * spec.render_scale) * 0.6f + 16.0f;
            if (f.x < -out_margin || f.x > width_ + out_margin) {
                f.state = FishState::kInactive;
            }
            continue;
        }

        // === 缸内自然巡游 AI ===
        if (spec.is_jellyfish) {
            // 水母专属物理：周期收缩脉冲向上推进，舒展时缓慢漂浮下沉
            const float pulse = std::sinf(f.anim_phase);
            const float thrust_y = (pulse > 0.35f) ? -22.0f : 7.5f;
            f.vy += (thrust_y - f.vy) * std::min(1.0f, dt_sec * 3.2f);
            const float drift_x = std::sinf(elapsed_sec_ * 0.55f + f.hue_offset) * 10.0f;
            f.vx += (drift_x - f.vx) * std::min(1.0f, dt_sec * 1.5f);

            // 边界柔和回拉
            if (f.y < 32.0f) f.vy += 28.0f * dt_sec;
            if (f.y > height_ - 52.0f) f.vy -= 36.0f * dt_sec;
            if (f.x < 24.0f) f.vx += 24.0f * dt_sec;
            if (f.x > width_ - 24.0f) f.vx -= 24.0f * dt_sec;
        } else {
            f.wander_timer -= dt_sec;
            const float dx = f.target_x - f.x;
            const float dy = f.target_y - f.y;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (f.wander_timer <= 0.0f || dist < 18.0f) {
                PickNewWanderTarget(f);
            }

            const float desired_spd = (f.dash_timer > 0.0f) ? (f.cruise_speed * 2.1f)
                                                            : f.cruise_speed;
            const float inv_d = 1.0f / (dist + 0.001f);
            float desired_vx = dx * inv_d * desired_spd;
            float desired_vy = dy * inv_d * (desired_spd * 0.52f) +
                               std::sinf(elapsed_sec_ * 2.4f + f.hue_offset) * 5.0f;

            // 温和排斥：防止两条鱼完全重叠
            for (int j = 0; j < kMaxFish; ++j) {
                if (i == j || fish_[j].state != FishState::kSwimming) continue;
                const float rx = f.x - fish_[j].x;
                const float ry = f.y - fish_[j].y;
                const float r2 = rx * rx + ry * ry;
                if (r2 > 1.0f && r2 < 34.0f * 34.0f) {
                    const float push = (34.0f - std::sqrt(r2)) * 0.55f;
                    desired_vx += (rx > 0 ? push : -push);
                    desired_vy += (ry > 0 ? push : -push) * 0.6f;
                }
            }

            const float steer = std::min(1.0f, dt_sec * (f.dash_timer > 0.0f ? 4.5f : 2.2f));
            f.vx += (desired_vx - f.vx) * steer;
            f.vy += (desired_vy - f.vy) * steer;

            if (f.vx > 3.5f) f.facing_right = true;
            else if (f.vx < -3.5f) f.facing_right = false;

            // 垂直安全游层限制（不撞水面和砂床）
            const float half_h = (spec.sprite_h * spec.render_scale) * 0.5f;
            if (f.y < 18.0f + half_h) f.vy = std::fabs(f.vy) * 0.6f + 6.0f;
            if (f.y > height_ - 22.0f - half_h) f.vy = -std::fabs(f.vy) * 0.6f - 6.0f;
        }

        f.x += f.vx * dt_sec;
        f.y += f.vy * dt_sec;

        // 偶尔吐一颗小气泡
        f.bubble_timer -= dt_sec;
        if (f.bubble_timer <= 0.0f) {
            f.bubble_timer = RandF(5.0f, 14.0f);
            if (!spec.is_jellyfish && f.x > 16.0f && f.x < width_ - 16.0f) {
                const float mouth_x = f.x + (f.facing_right ? 12.0f : -12.0f);
                scene.EmitBubble(mouth_x, f.y - 2.0f, 1);
            }
        }

        // 霓虹粒子尾迹发射
        if (spec.emits_trail || f.dash_timer > 0.0f) {
            f.trail_accum += dt_sec;
            const float interval = spec.rainbow_shift ? 0.055f : (f.dash_timer > 0.0f ? 0.06f : 0.14f);
            if (f.trail_accum >= interval) {
                f.trail_accum = 0.0f;
                const float half_w = (spec.sprite_w * spec.render_scale) * 0.45f;
                const float tail_x = spec.is_jellyfish
                                         ? (f.x + RandF(-6.0f, 6.0f))
                                         : (f.x + (f.facing_right ? -half_w : half_w));
                const float tail_y = spec.is_jellyfish
                                         ? (f.y + 10.0f)
                                         : (f.y + RandF(-3.0f, 3.0f));
                uint16_t tc = f.palette.trail_color;
                if (spec.rainbow_shift) {
                    const uint16_t hue = static_cast<uint16_t>(
                        static_cast<int>(elapsed_sec_ * 120.0f + f.hue_offset) % 360);
                    tc = gfx::HsvToRgb565(hue, 235, 255);
                }
                EmitTrail(tail_x, tail_y, -f.vx * 0.15f, RandF(-6.0f, 6.0f),
                          tc, spec.rainbow_shift ? 2 : 1,
                          spec.rainbow_shift ? 0.85f : 0.55f);
            }
        }
    }
}

void FishManager::Render(gfx::Canvas& canvas) const {
    // 1. 霓虹尾迹粒子
    for (const auto& t : trails_) {
        if (!t.active) continue;
        const uint8_t alpha = static_cast<uint8_t>(220.0f * (t.life / t.max_life));
        const int px = static_cast<int>(t.x);
        const int py = static_cast<int>(t.y);
        if (t.size <= 1) {
            canvas.AddPixel(px, py, t.color, alpha);
        } else {
            canvas.FillRect(px, py, 2, 2, t.color, alpha);
        }
    }

    // 2. 赛博全息传送扫描光柱
    for (const auto& b : beams_) {
        if (!b.active) continue;
        const float prog = b.age / b.duration;
        const float env = (prog < 0.3f) ? (prog / 0.3f) : (1.0f - (prog - 0.3f) / 0.7f);
        const uint8_t alpha = static_cast<uint8_t>(120.0f * std::clamp(env, 0.0f, 1.0f));
        const int cur_hw = std::max(2, static_cast<int>(b.half_w * (1.1f - prog * 0.5f)));
        canvas.FillRect(b.x - cur_hw, 14, cur_hw * 2, height_ - 32, b.color, alpha / 3);
        canvas.DrawVLine(b.x - cur_hw, 14, height_ - 32, b.color, alpha);
        canvas.DrawVLine(b.x + cur_hw, 14, height_ - 32, b.color, alpha);
        const int scan_y = 14 + static_cast<int>(prog * (height_ - 36));
        canvas.DrawHLine(b.x - cur_hw - 4, scan_y, (cur_hw + 4) * 2,
                         gfx::Rgb565(240, 255, 255), alpha);
    }

    // 3. 绘制所有赛博海洋生物
    for (const auto& f : fish_) {
        if (f.state == FishState::kInactive) continue;

        const auto& spec = GetSpeciesSpec(f.species);
        const int draw_w = spec.sprite_w * spec.render_scale;
        const int draw_h = spec.sprite_h * spec.render_scale;
        const int dx = static_cast<int>(f.x) - draw_w / 2;
        const int dy = static_cast<int>(f.y) - draw_h / 2;
        const bool flip_x = spec.is_jellyfish ? false : !f.facing_right;

        // 动态选择帧
        bool use_frame1 = false;
        if (spec.can_puff) {
            use_frame1 = (f.puff_timer > 0.0f);
        } else if (spec.is_jellyfish) {
            use_frame1 = std::sinf(f.anim_phase) > 0.35f;
        } else {
            use_frame1 = std::sinf(f.anim_phase) >= 0.0f;
        }
        const uint8_t* frame = use_frame1 ? spec.frame1 : spec.frame0;

        // 构造当前帧调色板（传说龙鱼实时 HSV 流光变色）
        uint16_t pal[7];
        for (int c = 0; c < 7; ++c) pal[c] = f.palette.colors[c];
        if (spec.rainbow_shift) {
            const uint16_t h1 = static_cast<uint16_t>(
                static_cast<int>(elapsed_sec_ * 95.0f + f.hue_offset) % 360);
            const uint16_t h2 = (h1 + 85) % 360;
            pal[4] = gfx::HsvToRgb565(h1, 240, 255);
            pal[5] = gfx::HsvToRgb565(h2, 240, 255);
        }

        // 专属霓虹光晕（绘制在本体下方/关键部位）
        if (spec.is_jellyfish) {
            const float glow_p = 0.65f + 0.35f * std::sinf(f.anim_phase);
            canvas.DrawGlow(static_cast<int>(f.x), dy + 8, 16,
                            f.palette.glow_color, static_cast<uint8_t>(105.0f * glow_p));
        } else if (spec.can_puff && f.puff_timer > 0.0f) {
            const float blink = 0.55f + 0.45f * std::sinf(elapsed_sec_ * 14.0f);
            canvas.DrawGlow(static_cast<int>(f.x), static_cast<int>(f.y), 18,
                            f.palette.glow_color, static_cast<uint8_t>(115.0f * blink));
        } else if (spec.rainbow_shift) {
            canvas.DrawGlow(static_cast<int>(f.x), static_cast<int>(f.y), 18,
                            pal[4], 65);
        }

        // 传送入场阶段加入赛博故障错位 + 淡入
        const uint8_t alpha = (f.state == FishState::kSpawningBeam)
                                  ? static_cast<uint8_t>(255.0f * f.spawn_progress)
                                  : 255;
        const int glitch = (f.state == FishState::kSpawningBeam)
                               ? static_cast<int>((1.0f - f.spawn_progress) * 10.0f) *
                                     ((static_cast<int>(elapsed_sec_ * 30.0f) & 1) ? 1 : -1)
                               : 0;

        canvas.BlitIndexedSprite(frame, spec.sprite_w, spec.sprite_h, pal,
                                 dx, dy, flip_x, spec.render_scale, alpha, glitch);

        // 深海灯笼鱼诱饵高亮探照灯（叠加在精灵前端）
        if (spec.has_lure_glow) {
            const int lure_x = flip_x ? (dx + 2 * spec.render_scale)
                                      : (dx + (spec.sprite_w - 2) * spec.render_scale);
            const int lure_y = dy + 2 * spec.render_scale + 1;
            const float pulse = 0.72f + 0.28f * std::sinf(elapsed_sec_ * 5.0f + f.hue_offset);
            canvas.DrawGlow(lure_x, lure_y, 13, f.palette.glow_color,
                            static_cast<uint8_t>(170.0f * pulse));
        }
    }
}

}  // namespace sim
