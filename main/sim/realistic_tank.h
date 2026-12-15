#pragma once

#include "assets/asset_store.h"
#include "gfx/band_worker.h"
#include "gfx/canvas.h"

#include <cstddef>
#include <cstdint>

namespace sim {

enum class BiomeMode : uint8_t {
    kMarineReef = 0,       // 海水珊瑚礁 3D 缸（默认）
    kFreshwaterPlanted,    // 淡水自然水草 3D 缸
};

class RealisticTank {
public:
    RealisticTank() = default;
    ~RealisticTank();

    bool Init(int width, int height, gfx::BandWorker* worker = nullptr);
    void Update(float dt_sec);
    void Render(gfx::Canvas& canvas, bool background_ready = false) const;
    const uint16_t* BackgroundPixels() const { return baked_bg_; }

    // 轻触屏幕：激起水波纹并惊散附近小鱼与螃蟹
    void OnTouch(int x, int y);

    // BOOT 短按：海水缸召唤大白鲨（在场时补鱼），淡水缸补鱼。
    void TriggerSharkOrSpawn();

    // BOOT 长按：在海水礁缸和淡水草缸之间切换。
    void NextBiome();
    void SetBiome(BiomeMode mode);

    int EdibleFishCount() const;
    static constexpr int MaxEdibleFish() { return kMaxEdibleFish; }
    int BenthicCount() const;
    bool IsReplenishing() const { return replenishing_; }
    bool IsSharkActive() const { return shark_.state != SharkState::kHidden; }
    bool IsWhalePairActive() const { return whale_pair_.active; }
    const char* CurrentBiomeName() const;
    uint32_t RenderWorkerStackFreeBytes() const;

private:
    enum class SharkState : uint8_t {
        kHidden = 0,
        kEntering,
        kCruising,
        kStalking,
        kLunging,
        kBiting,
        kShaking,
        kMissed,
        kSated,
        kLeaving,
    };

    enum class BenthicKind : uint8_t {
        kCrab = 0,
        kConch,
        kClam,
        kStarfish,
    };

    enum class FishSpawn : uint8_t {
        kVisible,
        kScattered,
        kFromEdge,
    };

    // 3D 投影结果
    struct Projected {
        int sx;
        int sy;
        float subpixel_x;
        float subpixel_y;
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
        float cur_speed_mult = 1.0f;  // 实时变速倍率（0.22 悬停 / 1.0 巡航 / 1.45 轻窜）
        float mood_timer = 2.0f;      // 变速状态切换倒计时
        float base_scale = 1.0f;
        float pitch_slope = 0.0f;
        float yaw_squash = 1.0f;
        float tail_drive = 1.0f;
        float propulsion_speed = 36.0f;
        float propulsion_timer = 0.0f;
        float fin_phase = 0.0f;
        float fin_amp = 0.0f;
        float pectoral_phase = 0.0f;
        float pectoral_amp = 0.18f;
        float bob_freq = 2.0f;
        float bob_phase = 0.0f;
        bool gliding = false;
        bool use_hires = false;
        bool seeking_food = false;
        float food_aim_pitch = 0.0f;
        float turn_side = 1.0f;
        float turn_origin = 1.0f;
        float turn_timer = 0.0f;
        float turn_duration = 0.5f;
        float turn_cooldown = 0.0f;
        float turn_speed = 0.0f;
        float turn_angle = 0.0f;  // 0..pi, shared by trajectory and sprite views
        float turn_entry_width = 1.0f;
        bool turn_use_views = false;
        bool turned_in_view = false;  // 单次进入屏幕仅允许屏内翻转一次，游出屏幕外后才重置
        float turn_depth_velocity = 0.0f;
        float turn_depth_direction = 1.0f;
        bool facing_right = true;
        bool being_eaten = false;

        float wave_phase = 0.0f;
        float wander_timer = 0.0f;
        int8_t vertical_dir = 0;          // 自由游动当前上下方向：-1 向下，0 平游，+1 向上
        float vertical_lock_timer = 0.0f; // 自由游动上下方向保持倒计时（>= 1s 内不反向）
        int8_t depth_dir = 0;             // 自由游动当前纵深方向：-1 向近景，0 保持，+1 向远景
        float depth_lock_timer = 0.0f;    // 自由游动纵深方向保持倒计时（>= 1s 内不反向）
        float panic_timer = 0.0f;
        float shark_alert = 0.0f;
        float regroup_timer = 0.0f;
        float panic_spread_timer = 0.0f;
        uint8_t panic_depth = 2;
        float bubble_timer = 6.0f;
        float life_sec = 0.0f;
        float max_life_sec = 90.0f;
        bool leaving = false;
        float wake_previous_speed = -1.0f;
        float wake_accel = 0.0f;
        float wake_cooldown = 0.0f;
        bool wake_was_panicked = false;
        bool wake_in_burst = false;
    };

    struct WorldPoint {
        float x;
        float y;
        float z;
    };

    struct Shark {
        SharkState state = SharkState::kHidden;
        float wx = -320.0f;
        float wy = 10.0f;
        float wz = 320.0f;
        float vx = 0.0f;
        float sprite_scale = 1.0f;
        bool facing_right = true;
        int prey_idx = -1;
        float cooldown_sec = 10.0f;
        float vy = 0.0f;
        float vz = 0.0f;
        float speed = 70.0f;
        float target_speed = 70.0f;
        float pitch = 0.0f;
        float jaw_open = 0.0f;
        float state_timer = 0.0f;
        float route_timer = 0.0f;
        float route_y = 10.0f;
        float route_z = 320.0f;
        float hunger = 0.55f;
        float turn_side = 1.0f;
        unsigned misses = 0;
        bool approach_from_depth = false;
        bool use_hires = false;
        float wave_phase = 0.0f;
    };

    // 巨型鲸鲨母子深海巡游（温顺滤食巨兽，定时悠然横穿 3D 远景，绝不吃鱼）
    struct WhalePair {
        bool active = false;
        float cooldown_sec = 14.0f;
        bool facing_right = true;
        // 鲸鲨妈妈
        float mom_wx = -460.0f;
        float mom_wy = 34.0f;
        float mom_wz = 385.0f;
        float mom_speed = 28.0f;
        float mom_wave = 0.0f;
        // 小鲸鲨宝宝（温柔依偎在妈妈身侧后方伴游）
        float calf_wx = -520.0f;
        float calf_wy = 18.0f;
        float calf_wz = 355.0f;
        float calf_wave = 0.0f;
        float phase = 0.0f;
    };

    // 3D 水体浮游阳光微尘（增强立体水体通透感）
    struct MarineDust {
        float wx;
        float wy;
        float wz;
        float vx;
        float vy;
        float phase;
    };

    enum class ClamPhase : uint8_t { kClosed, kOpening, kOpen, kClosing };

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
        float crab_gait_phase = 0.0f;
        float crab_escape_timer = 0.0f;
        float life_sec = 0.0f;
        float max_life_sec = 60.0f;
        ClamPhase clam_phase = ClamPhase::kClosed;
        uint8_t clam_frame = 0;
        bool use_hires = false;
        bool resting = false;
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
        float start_y = 224.0f;
        float vy = 25.0f;
        float phase = 0.0f;
        float base_radius = 1.5f;
        bool ambient = false;
    };

    struct WakeParticle {
        float wx = 0.0f;
        float wy = 0.0f;
        float wz = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float vz = 0.0f;
        float life = 0.0f;
        float duration = 0.0f;
        bool bubble = false;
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

    struct FoodPellet {
        bool active = false;
        float wx = 0.0f;
        float wy = 0.0f;
        float wz = 270.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float phase = 0.0f;
        float age = 0.0f;
        bool on_sand = false;
        uint16_t color = 0;
    };

    struct BubbleSprite {
        int size = 0;
        uint16_t rgb[9 * 9] = {};
        uint8_t alpha[9 * 9] = {};
    };

    enum class RenderKind : uint8_t {
        kPlant = 0,
        kBenthic,
        kSwimmer,
        kShark,
        kWhaleMom,
        kWhaleCalf,
    };

    struct RenderItem {
        RenderKind kind;
        uint8_t index;
        float wz;
    };

    // 初始 30 条鱼，上限 40 条（一边寿终离场一边随机边缘刷新；<=15 条触发加速补鱼）+ 预留 4 个非鱼槽位
    static constexpr int kInitialEdibleFish = 30;
    static constexpr int kMaxEdibleFish = 40;
    static constexpr int kMaxSwimmers = 44;
    static constexpr int kMaxBenthic = 8;
    static constexpr int kMaxPlants = 8;
    static constexpr int kMaxRenderItems = kMaxSwimmers + kMaxBenthic + kMaxPlants + 3;

    struct RenderJob {
        gfx::Canvas* canvas = nullptr;
        RenderItem items[kMaxRenderItems] = {};
        int item_cnt = 0;
        uint16_t ray_col = 0;
        float ray_base_x[3] = {};
        float ray_breath[3] = {};
        float t_glint = 0.0f;
        float t_caustic = 0.0f;
        int split_y = 112;
    };

    void BuildBubbleSprites();
    void RenderBand(const RenderJob& job, int clip_y0, int clip_y1) const;
    void RenderSmallElements(gfx::Canvas& canvas) const;
    static void BandWorkerEntry(void* ctx, int clip_y0, int clip_y1);

    struct CachedSpriteTexture {
        uint32_t* alpha_blocks = nullptr;
        const uint32_t* expanded_colors = nullptr;
    };

    // 真 3D 透视投影与沙滩高度映射
    Projected Project3D(float wx, float wy, float wz) const;
    uint8_t DepthHaze(float wz) const;
    int SandFloorScreenY(float wz) const;

    void RebuildSceneBackdrop();
    void ClearSpriteTextureCache();
    void CacheSceneTextures();
    size_t CacheSpriteTexture(const assets::Asset* asset, CachedSpriteTexture& dst, uint32_t memory_caps);
    void PopulateInitialEcosystem();
    bool SpawnEdibleFish(assets::AssetId id, FishSpawn spawn);
    bool SpawnAmbientCreature(assets::AssetId id, bool from_edge);
    assets::AssetId PickEdibleFishAsset() const;
    void PickNewSwimmerTarget(Swimmer& f) const;
    void TurnFishOutsideView(Swimmer& fish) const;
    float MinFishTurnZ(const Swimmer& fish, const assets::Asset& asset) const;
    bool CanFishTurnInView(const Swimmer& fish, bool ignore_depth_size_limit = false) const;
    void TryStartFishTurn(Swimmer& fish, bool shark_head_on, bool for_food = false) const;
    void UpdateFishTurn(Swimmer& fish, float dt_sec) const;
    void UpdateFishPose(Swimmer& f, float dt_sec);
    void UpdateFishPropulsion(Swimmer& fish, float requested_speed, float dt_sec);
    void UpdateFishWake(Swimmer& fish, float dt_sec, int& burst_budget);
    bool EmitFishWake(const Swimmer& fish, float speed);
    void UpdateWakeParticles(float dt_sec);

    void PopulateInitialBenthic();
    bool SpawnBenthic(BenthicKind kind, bool from_edge);
    void UpdateBenthic(float dt_sec);
    static float BenthicScale(float wz);
    void UpdateClam(Benthic& clam);
    void StartCrabEscape(Benthic& crab, float dx, float duration);
    void UpdateCrabMotion(Benthic& crab, float dt_sec);

    void UpdateShark(float dt_sec);
    void StartSharkRaid();
    WorldPoint SharkMouthPosition() const;
    int FindSharkTarget(const WorldPoint& mouth) const;
    void SetSharkState(SharkState state, float distance = 0.0f);
    void MissSharkAttack(float distance);
    void UpdateSharkThreats(float dt_sec);
    void StartSharkPanic(Swimmer& fish, float duration, uint8_t depth);
    float SharkCooldown() const;
    void TriggerBiteShockwave(float bx, float by, float bz);

    void UpdateWhalePair(float dt_sec);
    void StartWhalePass();

    void EmitBubble(float x, float y, int radius);
    void EmitBiteBurst(float x, float y);
    void DropFoodAt(int screen_x, int screen_y);
    void UpdateFood(float dt_sec);
    void EmitFoodNibble(float x, float y, uint16_t color);

    // 最多 50 条可捕食鱼（<=15 条触发每 2 秒自动补鱼至 50）+ 预留 4 个槽位给水母/水晶虾
    static constexpr int kReplenishTriggerCount = 15;
    static constexpr float kReplenishIntervalSec = 2.0f;
    static constexpr bool kEnableWhalePair = false;  // 鲸鲨资产与代码保留，当前暂停出场
    static constexpr bool kEnableJellyfish = false;  // 水母资产与代码保留，当前暂停出场

    static constexpr int kMaxBubbles = 36;
    static constexpr int kMaxFlashes = 28;
    static constexpr int kMaxWakeParticles = 32;
    static constexpr int kMaxDust = 24;
    static constexpr int kMaxFoodPellets = 28;

    // 3D 透视相机常数
    static constexpr float kFocalLen = 260.0f;
    static constexpr float kNearZ = 175.0f;
    static constexpr float kFarZ = 480.0f;

    int width_ = 320;
    int height_ = 240;
    BiomeMode biome_ = BiomeMode::kMarineReef;
    float elapsed_sec_ = 0.0f;

    uint16_t* baked_bg_ = nullptr;
    CachedSpriteTexture sprite_textures_[static_cast<int>(assets::AssetId::kCount)] = {};
    CachedSpriteTexture sprite_hires_textures_[static_cast<int>(assets::AssetId::kCount)] = {};
    uint16_t water_haze_color_ = 0;
    uint16_t floor_shadow_color_ = 0;

    PlantPlacement plants_[kMaxPlants] = {};
    int plant_count_ = 0;

    Swimmer swimmers_[kMaxSwimmers] = {};
    Shark shark_ = {};
    WhalePair whale_pair_ = {};
    Benthic benthic_[kMaxBenthic] = {};
    float benthic_refresh_timer_ = 16.0f;

    bool replenishing_ = false;
    float replenish_timer_ = 0.0f;
    float ambient_spawn_timer_ = 3.0f;

    Bubble bubbles_[kMaxBubbles] = {};
    BubbleSprite bubble_sprites_[4] = {};
    FlashParticle flashes_[kMaxFlashes] = {};
    WakeParticle wake_particles_[kMaxWakeParticles] = {};
    float wake_bubble_cooldown_ = 0.0f;
    unsigned wake_surface_pulses_ = 0;
    MarineDust dust_[kMaxDust] = {};
    FoodPellet food_[kMaxFoodPellets] = {};
    Ripple ripple_ = {};

    // 双核并行水平分带渲染（复用 TankApp 统一管理的 CPU1 工作线程）
    gfx::BandWorker* worker_ = nullptr;
    mutable RenderJob render_job_ = {};
};

}  // namespace sim
