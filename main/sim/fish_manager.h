#pragma once

#include "gfx/canvas.h"
#include "sim/fish_species.h"
#include "sim/tank_scene.h"

#include <cstdint>

namespace sim {

class FishManager {
public:
    void Init(int width, int height);
    void Update(float dt_sec, TankScene& scene);
    void Render(gfx::Canvas& canvas) const;

    // 轻互动：触摸屏幕惊动附近鱼群（河豚充气，其余轻快游开）
    void OnTouch(int x, int y);

    // BOOT 短按：立刻用赛博全息光束随机空降一条新鱼
    void SummonRandomFish(bool boost_rarity = true);

    int ActiveCount() const;

private:
    enum class FishState : uint8_t {
        kInactive = 0,
        kSpawningBeam,  // 赛博全息传送入场中
        kSwimming,      // 缸内自然巡游
        kLeaving,       // 寿命到期，优雅游出屏幕
    };

    struct Fish {
        FishState state = FishState::kInactive;
        SpeciesId species = SpeciesId::kNeonTetra;
        FishPalette palette = {};

        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float target_x = 160.0f;
        float target_y = 120.0f;
        float cruise_speed = 30.0f;
        bool facing_right = true;

        float age_sec = 0.0f;
        float max_life_sec = 40.0f;
        float anim_phase = 0.0f;
        float wander_timer = 0.0f;
        float dash_timer = 0.0f;
        float puff_timer = 0.0f;
        float spawn_progress = 1.0f;   // 0.0 -> 1.0 传送实体化进度
        float trail_accum = 0.0f;
        float bubble_timer = 4.0f;
        float hue_offset = 0.0f;       // 传说鱼流光色相偏移
        bool leave_right = true;
    };

    struct TrailParticle {
        bool active = false;
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float life = 0.0f;
        float max_life = 0.6f;
        uint16_t color = 0;
        uint8_t size = 1;
    };

    struct SpawnBeam {
        bool active = false;
        int x = 0;
        int y = 0;
        int half_w = 14;
        float age = 0.0f;
        float duration = 0.75f;
        uint16_t color = 0;
    };

    int AllocFishSlot();
    void SpawnSpecies(SpeciesId id, bool teleport_in, float override_y = -1.0f, int force_dir = 0);
    void EmitTrail(float x, float y, float vx, float vy, uint16_t color, uint8_t size, float life);
    void TriggerBeam(int x, int y, int half_w, uint16_t color);
    void PickNewWanderTarget(Fish& f) const;

    static constexpr int kMaxFish = 12;
    static constexpr int kMinTargetFish = 6;
    static constexpr int kMaxAutoFish = 10;
    static constexpr int kMaxTrails = 64;
    static constexpr int kMaxBeams = 4;

    int width_ = 320;
    int height_ = 240;
    float elapsed_sec_ = 0.0f;
    float spawn_cooldown_ = 4.0f;

    Fish fish_[kMaxFish] = {};
    TrailParticle trails_[kMaxTrails] = {};
    SpawnBeam beams_[kMaxBeams] = {};
};

}  // namespace sim
