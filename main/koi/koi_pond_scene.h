#pragma once

#include "gfx/band_worker.h"
#include "gfx/canvas.h"
#include "koi_assets.h"
#include "koi_spine.h"

#include <cstdint>

namespace koi {

class KoiPondScene {
public:
    KoiPondScene() = default;
    ~KoiPondScene();

    KoiPondScene(const KoiPondScene&) = delete;
    KoiPondScene& operator=(const KoiPondScene&) = delete;

    bool Init(int width, int height, gfx::BandWorker* worker);
    void Update(float dt_sec);
    void Render(gfx::Canvas& canvas, bool background_ready = false) const;

    const uint16_t* BackgroundPixels() const;
    const char* SceneName() const { return "ChineseKoiPond"; }

    // 轻触水面：激起双圈涟漪并撒下浮水锦鲤粮，吸引周围锦鲤上浮抢食
    void OnTouch(int x, int y);

    // 短按 BOOT：触发诗意小事件（落红枫叶或庭院细雨涟漪）
    void TriggerZenEvent();

    int ActiveKoiCount() const;
    static constexpr int MaxKoi() { return kMaxKoi; }

private:
    static constexpr int kMaxKoi = 12;
    static constexpr int kInitialKoi = 12;
    static constexpr int kMaxPellets = 18;
    static constexpr int kMaxRipples = 28;
    static constexpr int kMaxLeaves = 3;
    static constexpr int kMaxLotus = 8;
    static constexpr int kMaxSparkles = 20;
    static constexpr int kSurfaceTileSize = 8;
    static constexpr int kSurfaceCols = 320 / kSurfaceTileSize;
    static constexpr int kSurfaceRows = 240 / kSurfaceTileSize;
    static constexpr int kOverheadWidth = 160;
    static constexpr int kOverheadHeight = 120;
    static constexpr int kNoiseSize = 64;

    enum class SurfaceTile : uint8_t { kLand, kShore, kWater };

    // 1 字节紧凑环境贴图（160×120 = 19.2 KB 常驻内部 SRAM）：
    // 高 5 位 sky_open (0..31): 0=浓密树影, 31=清透天窗（含云影层次与岸边收暗）
    // 低 3 位 sun      (0..7) : 树冠缝隙漏下的阳光斑块强度
    using OverheadTexel = uint8_t;

    // 有机非周期水波法线坡度图（64×64×2 B = 8 KB 常驻内部 SRAM，无缝平铺）
    struct NoiseSlope {
        int8_t gx;
        int8_t gy;
    };

    struct Pellet {
        bool active = false;
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float age = 0.0f;
        float phase = 0.0f;
        uint16_t color = 0;
    };

    struct Ripple {
        bool active = false;
        float x = 0.0f;
        float y = 0.0f;
        float radius = 2.0f;
        float max_radius = 36.0f;
        float speed = 26.0f;
        uint8_t peak_alpha = 110;
        bool double_ring = false;
    };

    struct FloatingLotus {
        bool active = false;
        KoiAssetId asset = KoiAssetId::kLotusLarge;
        float base_x = 0.0f;
        float base_y = 0.0f;
        float x = 0.0f;
        float y = 0.0f;
        float rot = 0.0f;
        float base_rot = 0.0f;
        float scale = 1.0f;
        float phase = 0.0f;
        float freq = 0.09f;
        float kick_amp = 0.0f;
        float kick_phase = 0.0f;
    };

    struct DriftingLeaf {
        bool active = false;
        KoiAssetId asset = KoiAssetId::kMapleLeafLarge;
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float rot = 0.0f;
        float vrot = 0.0f;
        float age = 0.0f;
        float lifespan = 25.0f;
    };

    struct Sparkle {
        bool active = false;
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float ttl = 0.0f;
        float max_ttl = 0.4f;
        uint16_t color = 0;
    };

    struct RenderSnapshot {
        gfx::Canvas* canvas = nullptr;
        int sorted_koi[kMaxKoi] = {};
        int koi_count = 0;
        int surface_tick = -1;
        int wave_ox1 = 0;
        int wave_oy1 = 0;
        int wave_ox2 = 0;
        int wave_oy2 = 0;
        int breeze_dx = 0;
        int breeze_dy = 0;
        float surface_time = 0.0f;
    };

    struct FishAvoidance {
        float turn = 0.0f;
        float brake = 0.0f;
    };

    void SpawnInitialKoi();
    void InitLotusCove();
    void InitSurfaceTiles(const KoiAssetStore& store);
    void InitOverheadMap(const KoiAssetStore& store);
    void InitNoiseSlopeTile();
    void EmitRipple(float x, float y, float max_radius, float speed, uint8_t alpha, bool double_ring = false);
    void EmitSplashSparkles(float x, float y);
    void SpawnDriftingLeaf(bool from_edge);
    void PickOpenWaterPoint(float& out_x, float& out_y, float min_shore_dist = 16.0f) const;
    void MeasureFishAvoidance(FishAvoidance (&avoidance)[kMaxKoi]) const;

    void RenderBand(const RenderSnapshot& snap, int clip_y0, int clip_y1) const;
    void PrepareWaterSurface(RenderSnapshot& snap) const;
    void RenderWaterSurfaceBand(const RenderSnapshot& snap, const KoiAssetStore& store,
                                int clip_y0, int clip_y1) const;
    void RenderSunGlintsBand(const RenderSnapshot& snap, const KoiAssetStore& store,
                             int clip_y0, int clip_y1) const;
    void RenderRipplesBand(gfx::Canvas& canvas, int clip_y0, int clip_y1) const;
    void RenderPelletsAndSparklesBand(gfx::Canvas& canvas, int clip_y0, int clip_y1) const;

    static void BandWorkerEntry(void* ctx, int clip_y0, int clip_y1);

    int width_ = 320;
    int height_ = 240;
    gfx::BandWorker* worker_ = nullptr;
    float elapsed_sec_ = 0.0f;
    float ambient_drop_timer_ = 4.0f;
    float drizzle_timer_ = 0.0f;
    int drizzle_drops_left_ = 0;

    KoiFish koi_[kMaxKoi] = {};
    Pellet pellets_[kMaxPellets] = {};
    Ripple ripples_[kMaxRipples] = {};
    FloatingLotus lotus_[kMaxLotus] = {};
    DriftingLeaf leaves_[kMaxLeaves] = {};
    Sparkle sparkles_[kMaxSparkles] = {};
    SurfaceTile surface_tiles_[kSurfaceRows][kSurfaceCols] = {};
    OverheadTexel* overhead_map_ = nullptr;
    NoiseSlope* noise_slope_ = nullptr;

    mutable RenderSnapshot snapshot_ = {};
};

}  // namespace koi
