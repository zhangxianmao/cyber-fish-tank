#pragma once

#include "assets/asset_store.h"
#include "gfx/canvas.h"

#include <cstdint>

namespace sim {

enum class BiomeMode : uint8_t {
    kMarineReef = 0,       // 海水珊瑚礁 3D 缸（默认）
    kFreshwaterPlanted,    // 淡水自然水草 3D 缸
    kAllSpeciesMix,        // 全物种大混养 3D 缸
    kCount
};

class RealisticTank {
public:
    RealisticTank() = default;
    ~RealisticTank();

    bool Init(int width, int height);
    void Update(float dt_sec);
    void Render(gfx::Canvas& canvas) const;

    // 轻触屏幕：激起水波纹并惊散附近小鱼与螃蟹
    void OnTouch(int x, int y);

    // BOOT 短按：立刻召唤大白鲨 3D 突袭（若已在场则补一条鱼）
    void TriggerSharkOrSpawn();

    // BOOT 长按：切换 海水礁缸 / 淡水草缸 / 全物种混养缸
    void NextBiome();

    int EdibleFishCount() const;
    int BenthicCount() const;
    bool IsReplenishing() const { return replenishing_; }
    bool IsSharkActive() const { return shark_.state != SharkState::kHidden; }
    const char* CurrentBiomeName() const;

private:
    enum class SharkState : uint8_t {
        kHidden = 0,
        kStalking,   // 3D 闭嘴潜行逼近（可从深海雾气中浮现或侧方潜入）
        kLunge,      // 3D 闭嘴猛甩尾加速冲刺
        kSnapBite,   // 贴脸瞬间张口吞入 -> 合嘴咬合甩头
        kLeaving,    // 饱餐 3D 游离
    };

    enum class BenthicKind : uint8_t {
        kCrab = 0,
        kConch,
        kClam,
        kStarfish,
    };

    // 3D 投影结果
    struct Projected {
        int sx;
        int sy;
        float scale;
        uint8_t haze;
    };

    struct Swimmer {
        bool active = false;
        assets::AssetId asset_id = assets::AssetId::kFishClownfish;
        bool is_jelly = false;
        bool is_edible_fish = true;  // 仅 true 可被鲨鱼捕食；水母/水晶虾免疫
        bool is_bottom = false;

        // 真 3D 世界坐标：wx 左右 [-290..290], wy 高度 [-75..92], wz 纵深 [170..480]
        float wx = 0.0f;
        float wy = 0.0f;
        float wz = 300.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float vz = 0.0f;
        float tx = 0.0f;
        float ty = 0.0f;
        float tz = 300.0f;

        float cruise_speed = 36.0f;
        float base_scale = 1.0f;
        float pitch_slope = 0.0f;
        float yaw_squash = 1.0f;     // 3D 转向透视水平缩扁系数 (0.50..1.0)
        bool facing_right = true;
        bool being_eaten = false;

        float wave_phase = 0.0f;
        float wander_timer = 0.0f;
        float panic_timer = 0.0f;
        float bubble_timer = 6.0f;
    };

    struct Shark {
        SharkState state = SharkState::kHidden;
        float wx = -320.0f;
        float wy = 10.0f;
        float wz = 320.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float vz = 0.0f;
        float pitch_slope = 0.0f;
        float yaw_squash = 1.0f;
        bool facing_right = true;
        bool jaws_open = false;
        bool prey_consumed = false;
        int prey_idx = -1;
        float cooldown_sec = 10.0f;
        float state_timer = 0.0f;
        float hunt_total_sec = 0.0f;
        float wave_phase = 0.0f;
        bool leave_right = true;
    };

    // 沙滩 3D 底栖生物（螃蟹、海螺、开合贝壳、海星，均不被鲨鱼捕食）
    struct Benthic {
        bool active = false;
        BenthicKind kind = BenthicKind::kCrab;
        float wx = 0.0f;
        float wz = 260.0f;  // 落在 3D 沙滩深度 [195..410]
        float vx = 0.0f;
        float vz = 0.0f;
        float tx = 0.0f;
        float tz = 260.0f;
        bool facing_right = true;
        float move_speed = 4.0f;
        float action_timer = 3.0f;
        float anim_phase = 0.0f;
        float life_sec = 0.0f;
        float max_life_sec = 60.0f;
        bool resting = false;
        bool clam_open = false;
        bool leaving = false;
    };

    struct PlantPlacement {
        assets::AssetId asset_id;
        int x;
        int y;
        float wz;  // 用于真 3D Painter Z 排序，让鱼群穿梭于水草前后！
        float phase;
        float sway_amp;
    };

    struct Bubble {
        bool active = false;
        float x = 0.0f;
        float y = 0.0f;
        float vy = 25.0f;
        float phase = 0.0f;
        int radius = 2;
        bool ambient = false;
    };

    struct FlashParticle {
        bool active = false;
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float life = 0.0f;
        float max_life = 0.6f;
        uint16_t color = 0xFFFF;
    };

    struct Ripple {
        bool active = false;
        int x = 0;
        int y = 0;
        float radius = 0.0f;
    };

    // 真 3D 透视投影与沙滩高度映射
    Projected Project3D(float wx, float wy, float wz) const;
    int SandFloorScreenY(float wz) const;

    void RebuildSceneBackdrop();
    void PopulateInitialEcosystem();
    bool SpawnEdibleFish(bool from_edge);
    bool SpawnAmbientCreature(assets::AssetId id, bool from_edge);
    assets::AssetId PickEdibleFishAsset() const;
    void PickNewSwimmerTarget(Swimmer& f) const;

    void PopulateInitialBenthic();
    bool SpawnBenthic(BenthicKind kind, bool from_edge);
    void UpdateBenthic(float dt_sec);

    void UpdateShark(float dt_sec);
    void StartSharkRaid();
    int PickEdiblePrey(float swx, float swy, float swz) const;

    void EmitBubble(float x, float y, int radius);
    void EmitBiteBurst(float x, float y);

    // 最多 30 条可捕食鱼 + 预留 4 个槽位给水母/水晶虾（不挤占 30 条鱼上限）
    static constexpr int kMaxEdibleFish = 30;
    static constexpr int kMaxSwimmers = 34;
    static constexpr int kReplenishTriggerCount = 2;
    static constexpr float kReplenishIntervalSec = 2.0f;
    static constexpr float kSharkMinCooldownSec = 5.0f;
    static constexpr float kSharkMaxCooldownSec = 30.0f;

    static constexpr int kMaxBenthic = 8;
    static constexpr int kMaxPlants = 8;
    static constexpr int kMaxBubbles = 36;
    static constexpr int kMaxFlashes = 28;

    // 3D 透视相机常数
    static constexpr float kFocalLen = 260.0f;
    static constexpr float kNearZ = 175.0f;
    static constexpr float kFarZ = 480.0f;

    int width_ = 320;
    int height_ = 240;
    BiomeMode biome_ = BiomeMode::kMarineReef;
    float elapsed_sec_ = 0.0f;

    uint16_t* baked_bg_ = nullptr;
    uint16_t water_haze_color_ = 0;
    uint16_t floor_shadow_color_ = 0;

    PlantPlacement plants_[kMaxPlants] = {};
    int plant_count_ = 0;

    Swimmer swimmers_[kMaxSwimmers] = {};
    Shark shark_ = {};
    Benthic benthic_[kMaxBenthic] = {};
    float benthic_refresh_timer_ = 16.0f;

    bool replenishing_ = false;
    float replenish_timer_ = 0.0f;

    Bubble bubbles_[kMaxBubbles] = {};
    FlashParticle flashes_[kMaxFlashes] = {};
    Ripple ripple_ = {};
};

}  // namespace sim
