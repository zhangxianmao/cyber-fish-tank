#pragma once

#include "gfx/band_worker.h"
#include "gfx/canvas.h"
#include "koi_assets.h"
#include "koi_spine.h"
#include "koi_water_surface.h"

#include <cstdint>

namespace koi {

class KoiPondScene {
public:
    KoiPondScene() = default;

    bool Init(int width, int height, gfx::BandWorker* worker);
    void Update(float dt_sec);
    void Render(gfx::Canvas& canvas, bool background_ready = false) const;

    const uint16_t* BackgroundPixels() const;
    const char* SceneName() const { return "ChineseKoiPond"; }

    // 轻触水面：激起水波并撒下浮水锦鲤粮，吸引周围锦鲤上浮抢食
    void OnTouch(int x, int y);

    // 短按 BOOT：触发诗意小事件（落红枫叶或庭院细雨涟漪）
    void TriggerZenEvent();

    int ActiveKoiCount() const;
    static constexpr int MaxKoi() { return kMaxKoi; }

private:
    static constexpr int kMaxKoi = 12;
    static constexpr int kInitialKoi = 12;
    static constexpr int kMaxPellets = 18;
    static constexpr int kMaxLeaves = 3;
    static constexpr int kMaxLotus = 8;
    static constexpr int kMaxSparkles = 20;
    static constexpr int kSurfaceTileSize = KoiWaterSurface::kCell;
    static constexpr int kSurfaceCols = KoiWaterSurface::kCols;
    static constexpr int kSurfaceRows = KoiWaterSurface::kRows;

    enum class SurfaceTile : uint8_t { kLand, kShore, kWater };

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
        int16_t surface_alpha[kSurfaceRows + 1][kSurfaceCols + 1] = {};
    };

    struct FishAvoidance {
        float turn = 0.0f;
        float brake = 0.0f;
    };

    void SpawnInitialKoi();
    void InitLotusCove();
    void InitSurfaceTiles(const KoiAssetStore& store);
    void EmitRipple(float x, float y, uint8_t alpha, bool strong = false);
    void EmitSplashSparkles(float x, float y);
    void SpawnDriftingLeaf(bool from_edge);
    void PickOpenWaterPoint(float& out_x, float& out_y, float min_shore_dist = 16.0f) const;
    void MeasureFishAvoidance(FishAvoidance (&avoidance)[kMaxKoi]) const;

    void RenderBand(const RenderSnapshot& snap, int clip_y0, int clip_y1) const;
    void PrepareWaterSurface(RenderSnapshot& snap) const;
    void RenderWaterSurfaceBand(const RenderSnapshot& snap, const KoiAssetStore& store,
                                int clip_y0, int clip_y1) const;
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
    KoiWaterSurface water_surface_;
    FloatingLotus lotus_[kMaxLotus] = {};
    DriftingLeaf leaves_[kMaxLeaves] = {};
    Sparkle sparkles_[kMaxSparkles] = {};
    SurfaceTile surface_tiles_[kSurfaceRows][kSurfaceCols] = {};

    mutable RenderSnapshot snapshot_ = {};
};

}  // namespace koi
