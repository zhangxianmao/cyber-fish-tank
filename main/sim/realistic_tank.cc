#include "realistic_tank.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>

namespace sim {

namespace {

constexpr const char* kTag = "RealTank3D";

float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

void DrawSoftGroundShadowBuf(uint16_t* dst_buf, int dst_w, int dst_h,
                             int cx, int cy, int rx, int ry,
                             uint16_t shadow_color, uint8_t peak_alpha) {
    if (!dst_buf || rx <= 0 || ry <= 0 || peak_alpha == 0) return;
    const int y0 = std::max(0, cy - ry);
    const int y1 = std::min(dst_h - 1, cy + ry);
    const int x0 = std::max(0, cx - rx);
    const int x1 = std::min(dst_w - 1, cx + rx);
    const float inv_rx = 1.0f / static_cast<float>(rx);
    const float inv_ry = 1.0f / static_cast<float>(ry);

    for (int y = y0; y <= y1; ++y) {
        const float ny = (y - cy) * inv_ry;
        const float ny2 = ny * ny;
        uint16_t* row = dst_buf + y * dst_w;
        for (int x = x0; x <= x1; ++x) {
            const float nx = (x - cx) * inv_rx;
            const float d2 = nx * nx + ny2;
            if (d2 >= 1.0f) continue;
            const float falloff = (1.0f - d2) * (1.0f - d2);
            const uint8_t a = static_cast<uint8_t>(peak_alpha * falloff);
            if (a > 2) {
                row[x] = gfx::BlendRgb565(row[x], shadow_color, a);
            }
        }
    }
}

void CompositeSubmergedHardscape(uint16_t* dst_buf, int dst_w, int dst_h,
                                 const assets::Asset* asset,
                                 int dx, int dy, bool flip_x,
                                 uint16_t water_tint, uint8_t tint_strength,
                                 uint16_t shadow_color, uint8_t shadow_alpha,
                                 bool bury_bottom = true) {
    if (!dst_buf || !asset || !asset->rgb565 || !asset->alpha) return;
    const int sw = asset->width;
    const int sh = asset->height;

    const int foot_cx = dx + sw / 2 + 2;
    const int foot_cy = dy + sh - 5;
    DrawSoftGroundShadowBuf(dst_buf, dst_w, dst_h, foot_cx, foot_cy + 2,
                            sw * 54 / 100, std::max(7, sh / 5),
                            shadow_color, static_cast<uint8_t>(shadow_alpha * 6 / 10));
    DrawSoftGroundShadowBuf(dst_buf, dst_w, dst_h, foot_cx, foot_cy,
                            sw * 42 / 100, std::max(5, sh / 8),
                            shadow_color, shadow_alpha);

    const int y0 = std::max(0, -dy);
    const int y1 = std::min(sh, dst_h - dy);
    const int x0 = std::max(0, -dx);
    const int x1 = std::min(sw, dst_w - dx);
    const uint16_t caustic_hi = gfx::Rgb565(180, 240, 255);

    for (int sy = y0; sy < y1; ++sy) {
        uint16_t* row = dst_buf + (dy + sy) * dst_w;
        const uint16_t* srgb = asset->rgb565 + sy * sw;
        const uint8_t* sa = asset->alpha + sy * sw;
        const float v = static_cast<float>(sy) / static_cast<float>(std::max(1, sh - 1));
        const uint8_t bottom_ao = (v > 0.62f)
                                      ? static_cast<uint8_t>(((v - 0.62f) / 0.38f) * 95.0f)
                                      : 0;
        const uint8_t top_rim = (v < 0.24f)
                                    ? static_cast<uint8_t>(((0.24f - v) / 0.24f) * 38.0f)
                                    : 0;

        for (int sx = x0; sx < x1; ++sx) {
            const int idx = flip_x ? (sw - 1 - sx) : sx;
            uint8_t a = sa[idx];
            if (a < 8) continue;

            if (bury_bottom) {
                const float sand_wave = 5.5f + std::sinf((dx + sx) * 0.16f) * 2.5f;
                const float dist_bot = static_cast<float>(sh - 1 - sy);
                if (dist_bot < sand_wave) {
                    const float keep = std::clamp(dist_bot / sand_wave, 0.0f, 1.0f);
                    a = static_cast<uint8_t>(a * keep * keep);
                    if (a < 6) continue;
                }
            }

            uint16_t c = gfx::BlendRgb565(srgb[idx], water_tint, tint_strength);
            if (top_rim > 0) c = gfx::AddRgb565(c, caustic_hi, top_rim);
            if (bottom_ao > 0) c = gfx::BlendRgb565(c, shadow_color, bottom_ao);

            uint16_t& d = row[dx + sx];
            if (a >= 248) d = c;
            else d = gfx::BlendRgb565(d, c, a);
        }
    }
}

enum class RenderKind : uint8_t {
    kPlant = 0,
    kBenthic,
    kSwimmer,
    kShark,
};

struct RenderItem {
    RenderKind kind;
    uint8_t index;
    float wz;
};

}  // namespace

RealisticTank::~RealisticTank() {
    if (baked_bg_) {
        heap_caps_free(baked_bg_);
        baked_bg_ = nullptr;
    }
}

RealisticTank::Projected RealisticTank::Project3D(float wx, float wy, float wz) const {
    const float z = std::max(115.0f, wz);
    const float persp = kFocalLen / z;
    Projected p;
    p.sx = static_cast<int>(width_ * 0.5f + wx * persp);
    p.sy = static_cast<int>(112.0f - wy * persp);
    p.scale = persp * 1.12f;  // z=175 -> 1.66x, z=300 -> 0.97x, z=480 -> 0.61x
    const float depth_t = std::clamp((z - 210.0f) / (kFarZ - 210.0f), 0.0f, 1.0f);
    p.haze = static_cast<uint8_t>(depth_t * 112.0f);
    return p;
}

int RealisticTank::SandFloorScreenY(float wz) const {
    const float t = std::clamp((kFarZ - wz) / (kFarZ - kNearZ), 0.0f, 1.0f);
    return static_cast<int>(184.0f + t * 42.0f);  // 远沙 184 -> 近沙 226
}

bool RealisticTank::Init(int width, int height) {
    width_ = width;
    height_ = height;
    elapsed_sec_ = 0.0f;
    biome_ = BiomeMode::kMarineReef;

    const size_t bg_bytes = static_cast<size_t>(width_) * height_ * sizeof(uint16_t);
    baked_bg_ = static_cast<uint16_t*>(
        heap_caps_malloc(bg_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!baked_bg_) {
        ESP_LOGE(kTag, "Failed to alloc baked_bg in PSRAM");
        return false;
    }

    for (int i = 0; i < kMaxBubbles; ++i) {
        if (i < 16) {
            const bool left = (i % 2) == 0;
            bubbles_[i] = {
                true,
                left ? RandF(20.0f, 48.0f) : RandF(272.0f, 300.0f),
                RandF(18.0f, static_cast<float>(height_ - 20)),
                RandF(16.0f, 36.0f),
                RandF(0.0f, 6.28f),
                1 + static_cast<int>(esp_random() % 2),
                true
            };
        } else {
            bubbles_[i].active = false;
        }
    }

    RebuildSceneBackdrop();
    PopulateInitialEcosystem();

    shark_ = {};
    shark_.state = SharkState::kHidden;
    shark_.cooldown_sec = RandF(kSharkMinCooldownSec, kSharkMaxCooldownSec);
    replenishing_ = false;
    replenish_timer_ = 0.0f;
    benthic_refresh_timer_ = RandF(18.0f, 30.0f);

    ESP_LOGI(kTag, "3D Aquarium ready | Biome=%s | Fish=%d | Benthic=%d | Shark in %.1fs",
             CurrentBiomeName(), EdibleFishCount(), BenthicCount(), shark_.cooldown_sec);
    return true;
}

const char* RealisticTank::CurrentBiomeName() const {
    switch (biome_) {
        case BiomeMode::kMarineReef: return "MarineCoralReef3D";
        case BiomeMode::kFreshwaterPlanted: return "FreshwaterPlanted3D";
        case BiomeMode::kAllSpeciesMix: return "AllSpeciesMix3D";
        default: return "Unknown";
    }
}

void RealisticTank::NextBiome() {
    biome_ = static_cast<BiomeMode>((static_cast<int>(biome_) + 1) %
                                    static_cast<int>(BiomeMode::kCount));
    RebuildSceneBackdrop();
    PopulateInitialEcosystem();
    shark_.state = SharkState::kHidden;
    shark_.cooldown_sec = RandF(kSharkMinCooldownSec, kSharkMaxCooldownSec);
    replenishing_ = false;
    ESP_LOGI(kTag, "Switched 3D biome -> %s (Fish=%d, Benthic=%d)",
             CurrentBiomeName(), EdibleFishCount(), BenthicCount());
}

void RealisticTank::RebuildSceneBackdrop() {
    auto& store = assets::AssetStore::GetInstance();
    const assets::AssetId bg_id = (biome_ == BiomeMode::kFreshwaterPlanted)
                                      ? assets::AssetId::kBgPlantedTank
                                      : assets::AssetId::kBgCoralReef;
    const auto* bg = store.Get(bg_id);
    if (bg && bg->rgb565) {
        std::memcpy(baked_bg_, bg->rgb565, static_cast<size_t>(width_) * height_ * sizeof(uint16_t));
    } else {
        std::memset(baked_bg_, 0, static_cast<size_t>(width_) * height_ * sizeof(uint16_t));
    }

    plant_count_ = 0;

    if (biome_ == BiomeMode::kMarineReef || biome_ == BiomeMode::kAllSpeciesMix) {
        water_haze_color_ = gfx::Rgb565(12, 82, 138);
        floor_shadow_color_ = gfx::Rgb565(5, 34, 68);

        // 留出宽阔明亮的 3D 中景白沙滩供螃蟹/海螺/贝壳活动，硬景自然嵌在左右两侧
        CompositeSubmergedHardscape(baked_bg_, width_, height_,
                                    store.Get(assets::AssetId::kRockReef),
                                    -14, 174, false,
                                    water_haze_color_, 58, floor_shadow_color_, 155, true);
        CompositeSubmergedHardscape(baked_bg_, width_, height_,
                                    store.Get(assets::AssetId::kRockArch),
                                    254, 184, false,
                                    water_haze_color_, 68, floor_shadow_color_, 165, true);

        DrawSoftGroundShadowBuf(baked_bg_, width_, height_, 292, 198, 22, 6, floor_shadow_color_, 105);
        DrawSoftGroundShadowBuf(baked_bg_, width_, height_, 38, 206, 22, 6, floor_shadow_color_, 115);

        // 赋予水草真实 3D 深度 wz，鱼可穿梭于水草前后！
        plants_[plant_count_++] = {assets::AssetId::kPlantVallisneria, 274, 126, 385.0f, 0.4f, 3.6f};
        plants_[plant_count_++] = {assets::AssetId::kPlantAnemone, 12, 166, 315.0f, 1.2f, 2.4f};
        plants_[plant_count_++] = {assets::AssetId::kPlantAnemone, 232, 190, 210.0f, 2.7f, 2.1f};
        if (biome_ == BiomeMode::kAllSpeciesMix) {
            plants_[plant_count_++] = {assets::AssetId::kPlantRedRotala, 54, 166, 360.0f, 0.9f, 3.0f};
        }
    } else {
        water_haze_color_ = gfx::Rgb565(26, 86, 88);
        floor_shadow_color_ = gfx::Rgb565(8, 34, 34);

        CompositeSubmergedHardscape(baked_bg_, width_, height_,
                                    store.Get(assets::AssetId::kRockSeiryu),
                                    -10, 162, false,
                                    water_haze_color_, 54, floor_shadow_color_, 150, true);
        CompositeSubmergedHardscape(baked_bg_, width_, height_,
                                    store.Get(assets::AssetId::kRockDriftwood),
                                    246, 150, false,
                                    water_haze_color_, 46, floor_shadow_color_, 140, false);

        DrawSoftGroundShadowBuf(baked_bg_, width_, height_, 294, 196, 20, 6, floor_shadow_color_, 105);
        DrawSoftGroundShadowBuf(baked_bg_, width_, height_, 60, 208, 20, 6, floor_shadow_color_, 110);
        DrawSoftGroundShadowBuf(baked_bg_, width_, height_, 28, 222, 22, 6, floor_shadow_color_, 115);

        plants_[plant_count_++] = {assets::AssetId::kPlantVallisneria, 274, 118, 390.0f, 0.3f, 4.0f};
        plants_[plant_count_++] = {assets::AssetId::kPlantRedRotala, 40, 160, 340.0f, 1.5f, 3.2f};
        plants_[plant_count_++] = {assets::AssetId::kPlantAnubias, 4, 194, 205.0f, 0.9f, 1.8f};
        plants_[plant_count_++] = {assets::AssetId::kPlantJavaFern, 254, 190, 215.0f, 2.9f, 2.4f};
    }
}

assets::AssetId RealisticTank::PickEdibleFishAsset() const {
    static const assets::AssetId kMarineFish[] = {
        assets::AssetId::kFishClownfish,
        assets::AssetId::kFishClownfish,
        assets::AssetId::kFishBlueTang,
        assets::AssetId::kFishYellowTang,
        assets::AssetId::kFishButterflyfish,
        assets::AssetId::kFishBoxfish,
        assets::AssetId::kFishCardinalfish,
    };
    static const assets::AssetId kFreshFish[] = {
        assets::AssetId::kFishNeonTetra,
        assets::AssetId::kFishNeonTetra,
        assets::AssetId::kFishAngelfish,
        assets::AssetId::kFishDiscus,
        assets::AssetId::kFishGoldfish,
        assets::AssetId::kFishGuppy,
        assets::AssetId::kFishGuppy,
        assets::AssetId::kFishCorydoras,
    };
    static const assets::AssetId kAllFish[] = {
        assets::AssetId::kFishClownfish,
        assets::AssetId::kFishBlueTang,
        assets::AssetId::kFishYellowTang,
        assets::AssetId::kFishButterflyfish,
        assets::AssetId::kFishBoxfish,
        assets::AssetId::kFishCardinalfish,
        assets::AssetId::kFishNeonTetra,
        assets::AssetId::kFishAngelfish,
        assets::AssetId::kFishDiscus,
        assets::AssetId::kFishGoldfish,
        assets::AssetId::kFishGuppy,
        assets::AssetId::kFishCorydoras,
    };

    const uint32_t r = esp_random();
    if (biome_ == BiomeMode::kMarineReef) {
        return kMarineFish[r % (sizeof(kMarineFish) / sizeof(kMarineFish[0]))];
    } else if (biome_ == BiomeMode::kFreshwaterPlanted) {
        return kFreshFish[r % (sizeof(kFreshFish) / sizeof(kFreshFish[0]))];
    }
    return kAllFish[r % (sizeof(kAllFish) / sizeof(kAllFish[0]))];
}

void RealisticTank::PopulateInitialEcosystem() {
    for (auto& s : swimmers_) s.active = false;

    // 1. 初始 12 条可捕食写实鱼分布在真 3D 水体各深度
    for (int i = 0; i < 12; ++i) {
        SpawnEdibleFish(false);
    }

    // 2. 独立点缀非鱼类海洋生物（鲨鱼绝不捕食！）
    if (biome_ == BiomeMode::kMarineReef || biome_ == BiomeMode::kAllSpeciesMix) {
        SpawnAmbientCreature(assets::AssetId::kCreatureMoonJelly, false);
        SpawnAmbientCreature(assets::AssetId::kCreatureSeaNettle, false);
    } else {
        SpawnAmbientCreature(assets::AssetId::kCreatureRedShrimp, false);
    }

    // 3. 沙滩底栖生物（螃蟹、海螺、贝壳、海星）
    PopulateInitialBenthic();
}

bool RealisticTank::SpawnEdibleFish(bool from_edge) {
    if (EdibleFishCount() >= kMaxEdibleFish) return false;

    int slot = -1;
    for (int i = 0; i < kMaxSwimmers; ++i) {
        if (!swimmers_[i].active) { slot = i; break; }
    }
    if (slot < 0) return false;

    auto& f = swimmers_[slot];
    f.active = true;
    f.asset_id = PickEdibleFishAsset();
    f.is_jelly = false;
    f.is_edible_fish = true;
    f.is_bottom = (f.asset_id == assets::AssetId::kFishCorydoras);

    f.wz = RandF(205.0f, 445.0f);
    f.base_scale = RandF(0.90f, 1.08f);
    f.facing_right = (esp_random() & 1U) == 0;
    f.cruise_speed = f.is_bottom ? RandF(26.0f, 40.0f) : RandF(34.0f, 62.0f);

    const float min_wy = f.is_bottom ? -66.0f : -48.0f;
    const float max_wy = f.is_bottom ? -36.0f : 72.0f;
    f.wy = RandF(min_wy, max_wy);

    const float half_vis_x = (width_ * 0.5f) * (f.wz / kFocalLen);
    if (from_edge) {
        f.wx = f.facing_right ? (-half_vis_x - 36.0f) : (half_vis_x + 36.0f);
    } else {
        f.wx = RandF(-half_vis_x * 0.85f, half_vis_x * 0.85f);
    }

    f.vx = f.facing_right ? f.cruise_speed : -f.cruise_speed;
    f.vy = RandF(-6.0f, 6.0f);
    f.vz = RandF(-14.0f, 14.0f);
    f.pitch_slope = 0.0f;
    f.yaw_squash = 1.0f;
    f.being_eaten = false;
    f.wave_phase = RandF(0.0f, 6.28f);
    f.panic_timer = 0.0f;
    f.bubble_timer = RandF(5.0f, 15.0f);
    PickNewSwimmerTarget(f);
    return true;
}

bool RealisticTank::SpawnAmbientCreature(assets::AssetId id, bool from_edge) {
    int slot = -1;
    for (int i = 0; i < kMaxSwimmers; ++i) {
        if (!swimmers_[i].active) { slot = i; break; }
    }
    if (slot < 0) return false;

    auto& f = swimmers_[slot];
    f.active = true;
    f.asset_id = id;
    f.is_jelly = (id == assets::AssetId::kCreatureMoonJelly ||
                  id == assets::AssetId::kCreatureSeaNettle);
    f.is_edible_fish = false;  // 绝对不被鲨鱼吃！
    f.is_bottom = (id == assets::AssetId::kCreatureRedShrimp);

    f.wz = RandF(220.0f, 420.0f);
    f.base_scale = 1.0f;
    f.facing_right = (esp_random() & 1U) == 0;
    f.cruise_speed = f.is_jelly ? RandF(10.0f, 18.0f) : RandF(18.0f, 28.0f);
    f.wy = f.is_bottom ? RandF(-72.0f, -52.0f) : RandF(-15.0f, 64.0f);

    const float half_vis_x = (width_ * 0.5f) * (f.wz / kFocalLen);
    f.wx = from_edge ? (f.facing_right ? -half_vis_x - 28.0f : half_vis_x + 28.0f)
                     : RandF(-half_vis_x * 0.75f, half_vis_x * 0.75f);
    f.vx = f.facing_right ? f.cruise_speed : -f.cruise_speed;
    f.vy = 0.0f;
    f.vz = RandF(-8.0f, 8.0f);
    f.pitch_slope = 0.0f;
    f.yaw_squash = 1.0f;
    f.being_eaten = false;
    f.wave_phase = RandF(0.0f, 6.28f);
    f.panic_timer = 0.0f;
    f.bubble_timer = 10.0f;
    PickNewSwimmerTarget(f);
    return true;
}

void RealisticTank::PickNewSwimmerTarget(Swimmer& f) const {
    // 真 3D 立体漫游：随机挑选新的 (tx, ty, tz)，允许横向游出屏幕边界再自然游回
    f.tz = RandF(195.0f, 455.0f);
    const float half_vis_at_tz = (width_ * 0.5f) * (f.tz / kFocalLen);
    const float max_x = half_vis_at_tz + 85.0f;

    if (f.wx < -half_vis_at_tz) {
        // 已游到左屏幕外，下一次目标自然游回屏内或右侧
        f.tx = RandF(-half_vis_at_tz * 0.2f, half_vis_at_tz + 45.0f);
    } else if (f.wx > half_vis_at_tz) {
        // 已游到右屏幕外，游回屏内或左侧
        f.tx = RandF(-half_vis_at_tz - 45.0f, half_vis_at_tz * 0.2f);
    } else {
        f.tx = RandF(-max_x, max_x);
        if (std::fabs(f.tx - f.wx) < 80.0f) {
            f.tx = (f.wx < 0.0f) ? RandF(40.0f, max_x) : RandF(-max_x, -40.0f);
        }
    }

    const float min_wy = f.is_bottom ? -68.0f : -50.0f;
    const float max_wy = f.is_bottom ? -36.0f : (f.is_jelly ? 68.0f : 76.0f);
    f.ty = RandF(min_wy, max_wy);
    f.wander_timer = RandF(3.5f, 8.0f);
}

void RealisticTank::PopulateInitialBenthic() {
    for (auto& b : benthic_) b.active = false;
    // 在 3D 白沙滩上布置：2 只螃蟹 + 2 只海螺 + 2 只开合贝壳 + 1 只海星
    SpawnBenthic(BenthicKind::kCrab, false);
    SpawnBenthic(BenthicKind::kCrab, false);
    SpawnBenthic(BenthicKind::kConch, false);
    SpawnBenthic(BenthicKind::kClam, false);
    SpawnBenthic(BenthicKind::kClam, false);
    SpawnBenthic(BenthicKind::kStarfish, false);
}

bool RealisticTank::SpawnBenthic(BenthicKind kind, bool from_edge) {
    int slot = -1;
    for (int i = 0; i < kMaxBenthic; ++i) {
        if (!benthic_[i].active) { slot = i; break; }
    }
    if (slot < 0) return false;

    auto& b = benthic_[slot];
    b = {};
    b.active = true;
    b.kind = kind;
    b.wz = RandF(215.0f, 400.0f);
    b.facing_right = (esp_random() & 1U) == 0;
    const float half_vis = (width_ * 0.5f) * (b.wz / kFocalLen);

    if (from_edge) {
        b.wx = b.facing_right ? (-half_vis - 24.0f) : (half_vis + 24.0f);
    } else {
        // 避开左右最角落的大石头，主要在中景白沙滩上活动
        b.wx = RandF(-half_vis * 0.72f, half_vis * 0.72f);
    }

    switch (kind) {
        case BenthicKind::kCrab:
            b.move_speed = RandF(14.0f, 24.0f);  // 螃蟹碎步横向爬行
            b.max_life_sec = RandF(45.0f, 85.0f);
            b.action_timer = RandF(1.5f, 4.0f);
            b.resting = false;
            break;
        case BenthicKind::kConch:
            b.move_speed = RandF(2.2f, 4.5f);    // 海螺极缓慢滑行
            b.max_life_sec = RandF(70.0f, 120.0f);
            b.action_timer = RandF(4.0f, 9.0f);
            b.resting = (esp_random() & 1U) == 0;
            break;
        case BenthicKind::kClam:
            b.move_speed = RandF(0.6f, 1.4f);    // 贝壳几乎静伏，极缓慢微挪并定时开合吐泡
            b.max_life_sec = RandF(90.0f, 150.0f);
            b.action_timer = RandF(5.0f, 13.0f);
            b.resting = true;
            b.clam_open = false;
            break;
        case BenthicKind::kStarfish:
            b.move_speed = RandF(0.8f, 1.6f);    // 海星极缓慢挪动
            b.max_life_sec = RandF(100.0f, 180.0f);
            b.action_timer = RandF(6.0f, 14.0f);
            b.resting = true;
            break;
    }

    b.tx = RandF(-half_vis * 0.78f, half_vis * 0.78f);
    b.tz = RandF(215.0f, 400.0f);
    b.anim_phase = RandF(0.0f, 6.28f);
    return true;
}

void RealisticTank::UpdateBenthic(float dt_sec) {
    // 定期在沙滩上轮换/刷新新的螃蟹、海螺、贝壳
    benthic_refresh_timer_ -= dt_sec;
    if (benthic_refresh_timer_ <= 0.0f) {
        benthic_refresh_timer_ = RandF(16.0f, 32.0f);
        if (BenthicCount() < 7) {
            const uint32_t r = esp_random() % 10;
            BenthicKind k = BenthicKind::kCrab;
            if (r < 4) k = BenthicKind::kCrab;
            else if (r < 7) k = BenthicKind::kConch;
            else if (r < 9) k = BenthicKind::kClam;
            else k = BenthicKind::kStarfish;
            SpawnBenthic(k, true);
        }
    }

    for (auto& b : benthic_) {
        if (!b.active) continue;
        b.life_sec += dt_sec;
        b.action_timer -= dt_sec;

        const float half_vis = (width_ * 0.5f) * (b.wz / kFocalLen);

        // 到寿后螃蟹/海螺自然爬出沙床边缘，腾出位置给新刷的生物
        if (!b.leaving && b.life_sec > b.max_life_sec &&
            (b.kind == BenthicKind::kCrab || b.kind == BenthicKind::kConch) &&
            BenthicCount() > 5) {
            b.leaving = true;
            b.resting = false;
            b.tx = (b.wx >= 0.0f) ? (half_vis + 48.0f) : (-half_vis - 48.0f);
            b.tz = b.wz;
        }

        if (b.kind == BenthicKind::kClam) {
            // 贝壳周期性缓慢张开翡翠唇吐泡泡，再缓缓闭合
            if (b.action_timer <= 0.0f) {
                b.clam_open = !b.clam_open;
                if (b.clam_open) {
                    b.action_timer = RandF(2.2f, 3.6f);
                    const auto proj = Project3D(b.wx, -80.0f, b.wz);
                    const int sy = SandFloorScreenY(b.wz) - 6;
                    EmitBubble(static_cast<float>(proj.sx), static_cast<float>(sy), 1);
                    EmitBubble(static_cast<float>(proj.sx + 2), static_cast<float>(sy - 3), 2);
                } else {
                    b.action_timer = RandF(7.0f, 16.0f);
                    // 极缓慢微调一点沙床位置
                    b.wx += RandF(-4.0f, 4.0f);
                }
            }
            continue;
        }

        // 螃蟹若感知到大白鲨低空掠过，机警横向快跑躲开（鲨鱼不吃螃蟹）
        if (b.kind == BenthicKind::kCrab && shark_.state != SharkState::kHidden && shark_.wy < -15.0f) {
            const float dx = b.wx - shark_.wx;
            const float dz = b.wz - shark_.wz;
            if (dx * dx + dz * dz < 110.0f * 110.0f) {
                b.resting = false;
                b.tx = b.wx + (dx >= 0.0f ? 90.0f : -90.0f);
                b.action_timer = 1.6f;
            }
        }

        if (!b.leaving && b.action_timer <= 0.0f) {
            b.resting = !b.resting;
            if (b.resting) {
                b.action_timer = (b.kind == BenthicKind::kCrab) ? RandF(1.6f, 4.2f)
                                                                : RandF(4.0f, 10.0f);
                b.vx *= 0.2f;
                b.vz *= 0.2f;
            } else {
                b.action_timer = (b.kind == BenthicKind::kCrab) ? RandF(2.0f, 4.5f)
                                                                : RandF(6.0f, 14.0f);
                b.tz = RandF(210.0f, 405.0f);
                const float hv = (width_ * 0.5f) * (b.tz / kFocalLen);
                b.tx = RandF(-hv * 0.78f, hv * 0.78f);
            }
        }

        if (!b.resting) {
            const float dx = b.tx - b.wx;
            const float dz = b.tz - b.wz;
            const float dist = std::sqrt(dx * dx + dz * dz);
            if (dist > 3.0f) {
                const float inv_d = 1.0f / dist;
                b.vx = dx * inv_d * b.move_speed;
                b.vz = dz * inv_d * (b.move_speed * 0.65f);
                b.wx += b.vx * dt_sec;
                b.wz = std::clamp(b.wz + b.vz * dt_sec, 200.0f, 415.0f);
                if (std::fabs(b.vx) > 0.4f) {
                    b.facing_right = (b.vx > 0.0f);
                }
                if (b.kind == BenthicKind::kCrab) {
                    b.anim_phase += dt_sec * 12.0f;  // 螃蟹腿部碎步交替
                }
            } else {
                if (b.leaving) {
                    b.active = false;
                } else {
                    b.resting = true;
                    b.action_timer = RandF(2.5f, 6.0f);
                }
            }
        }
    }
}

int RealisticTank::EdibleFishCount() const {
    int c = 0;
    for (const auto& f : swimmers_) {
        if (f.active && f.is_edible_fish) ++c;
    }
    return c;
}

int RealisticTank::BenthicCount() const {
    int c = 0;
    for (const auto& b : benthic_) {
        if (b.active) ++c;
    }
    return c;
}

void RealisticTank::EmitBubble(float x, float y, int radius) {
    for (int i = 16; i < kMaxBubbles; ++i) {
        if (!bubbles_[i].active) {
            bubbles_[i] = {true, x, y, RandF(22.0f, 42.0f), RandF(0.0f, 6.28f), radius, false};
            return;
        }
    }
}

void RealisticTank::EmitBiteBurst(float x, float y) {
    for (int i = 0; i < 8; ++i) {
        EmitBubble(x + RandF(-10.0f, 10.0f), y + RandF(-8.0f, 8.0f),
                   1 + static_cast<int>(esp_random() % 3));
    }
    int emitted = 0;
    for (auto& p : flashes_) {
        if (!p.active) {
            const float ang = RandF(0.0f, 6.283f);
            const float spd = RandF(18.0f, 64.0f);
            p = {
                true,
                x + RandF(-4.0f, 4.0f),
                y + RandF(-4.0f, 4.0f),
                std::cosf(ang) * spd,
                std::sinf(ang) * spd,
                RandF(0.35f, 0.72f),
                0.72f,
                (emitted % 3 == 0) ? gfx::Rgb565(255, 195, 195)
                                   : gfx::Rgb565(220, 248, 255)
            };
            if (++emitted >= 12) break;
        }
    }
}

int RealisticTank::PickEdiblePrey(float swx, float swy, float swz) const {
    int best = -1;
    float best_d2 = 1e12f;
    // 严格只选 is_edible_fish == true（绝不吃水母、螃蟹、海螺、贝壳、虾！）
    for (int i = 0; i < kMaxSwimmers; ++i) {
        const auto& f = swimmers_[i];
        if (!f.active || !f.is_edible_fish) continue;
        const auto proj = Project3D(f.wx, f.wy, f.wz);
        // 优先锁定在屏幕可见范围内的小鱼，确保捕食戏在观众眼前上演
        if (proj.sx < 22 || proj.sx > width_ - 22) continue;
        const float dx = f.wx - swx;
        const float dy = f.wy - swy;
        const float dz = f.wz - swz;
        const float d2 = dx * dx + dy * dy + dz * dz * 0.5f;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = i;
        }
    }
    if (best < 0) {
        for (int i = 0; i < kMaxSwimmers; ++i) {
            if (swimmers_[i].active && swimmers_[i].is_edible_fish) return i;
        }
    }
    return best;
}

void RealisticTank::StartSharkRaid() {
    if (EdibleFishCount() <= 0) {
        shark_.cooldown_sec = 2.0f;
        return;
    }

    const bool from_deep = (esp_random() % 100) < 35;  // 35% 概率从深蓝远景 3D 浮现！
    const bool from_left = (esp_random() & 1U) == 0;

    shark_.state = SharkState::kStalking;
    shark_.facing_right = from_left;
    shark_.jaws_open = false;
    shark_.prey_consumed = false;
    shark_.pitch_slope = 0.0f;
    shark_.yaw_squash = 1.0f;
    shark_.state_timer = 0.0f;
    shark_.hunt_total_sec = 0.0f;
    shark_.leave_right = from_left;

    if (from_deep) {
        shark_.wz = 475.0f;
        shark_.wx = from_left ? -180.0f : 180.0f;
        shark_.wy = RandF(-10.0f, 38.0f);
        shark_.vx = from_left ? 68.0f : -68.0f;
        shark_.vy = 0.0f;
        shark_.vz = -75.0f;
    } else {
        shark_.wz = RandF(245.0f, 360.0f);
        const float half_vis = (width_ * 0.5f) * (shark_.wz / kFocalLen);
        shark_.wx = from_left ? (-half_vis - 88.0f) : (half_vis + 88.0f);
        shark_.wy = RandF(-20.0f, 44.0f);
        shark_.vx = from_left ? 85.0f : -85.0f;
        shark_.vy = 0.0f;
        shark_.vz = 0.0f;
    }

    shark_.prey_idx = PickEdiblePrey(shark_.wx, shark_.wy, shark_.wz);
    ESP_LOGI(kTag, "3D SHARK RAID (%s)! Prey=%d | EdibleFish=%d",
             from_deep ? "DEEP-3D" : (from_left ? "LEFT" : "RIGHT"),
             shark_.prey_idx, EdibleFishCount());
}

void RealisticTank::TriggerSharkOrSpawn() {
    if (shark_.state == SharkState::kHidden && EdibleFishCount() > 0) {
        StartSharkRaid();
    } else {
        if (SpawnEdibleFish(true)) {
            ESP_LOGI(kTag, "Manual spawn edible fish -> %d/%d", EdibleFishCount(), kMaxEdibleFish);
        }
    }
}

void RealisticTank::OnTouch(int x, int y) {
    ripple_ = {true, x, y, 4.0f};
    for (auto& f : swimmers_) {
        if (!f.active || f.being_eaten) continue;
        const auto proj = Project3D(f.wx, f.wy, f.wz);
        const float dx = static_cast<float>(proj.sx - x);
        const float dy = static_cast<float>(proj.sy - y);
        const float d2 = dx * dx + dy * dy;
        if (d2 < 85.0f * 85.0f) {
            const float d = std::sqrt(d2) + 1.0f;
            const float spd = f.is_jelly ? 32.0f : 105.0f;
            f.vx = (dx / d) * spd;
            f.vy = (-dy / d) * (spd * 0.65f);
            f.vz = RandF(-55.0f, 65.0f);  // 受惊时也会向 3D 深处或浅处四散！
            f.panic_timer = 0.9f;
            if (!f.is_jelly) f.facing_right = f.vx >= 0.0f;
            PickNewSwimmerTarget(f);
        }
    }
    // 触摸沙滩附近惊动螃蟹横跑
    for (auto& b : benthic_) {
        if (!b.active || b.kind != BenthicKind::kCrab) continue;
        const auto proj = Project3D(b.wx, -80.0f, b.wz);
        const int sy = SandFloorScreenY(b.wz);
        const float dx = static_cast<float>(proj.sx - x);
        const float dy = static_cast<float>(sy - y);
        if (dx * dx + dy * dy < 70.0f * 70.0f) {
            b.resting = false;
            b.tx = b.wx + (dx >= 0.0f ? 85.0f : -85.0f);
            b.action_timer = 1.8f;
        }
    }
}

void RealisticTank::UpdateShark(float dt_sec) {
    float tail_freq = 6.2f;
    if (shark_.state == SharkState::kStalking) tail_freq = 8.0f;
    else if (shark_.state == SharkState::kLunge) tail_freq = 15.5f;
    else if (shark_.state == SharkState::kSnapBite) tail_freq = 13.0f;
    shark_.wave_phase += dt_sec * tail_freq;

    if (shark_.state == SharkState::kHidden) {
        shark_.cooldown_sec -= dt_sec;
        if (shark_.cooldown_sec <= 0.0f) {
            StartSharkRaid();
        }
        return;
    }

    shark_.state_timer += dt_sec;
    shark_.hunt_total_sec += dt_sec;

    auto get_mouth_3d = [this](float& mx, float& my, float& mz) {
        const float fwd = 44.0f * shark_.yaw_squash;
        mx = shark_.wx + (shark_.facing_right ? fwd : -fwd);
        my = shark_.wy - 3.0f - shark_.pitch_slope * 30.0f;
        mz = shark_.wz;
    };

    if (shark_.state == SharkState::kStalking || shark_.state == SharkState::kLunge) {
        shark_.jaws_open = false;

        if (shark_.prey_idx < 0 || shark_.prey_idx >= kMaxSwimmers ||
            !swimmers_[shark_.prey_idx].active || !swimmers_[shark_.prey_idx].is_edible_fish) {
            shark_.prey_idx = PickEdiblePrey(shark_.wx, shark_.wy, shark_.wz);
            if (shark_.prey_idx < 0) {
                shark_.state = SharkState::kLeaving;
                shark_.leave_right = shark_.facing_right;
                return;
            }
        }

        auto& prey = swimmers_[shark_.prey_idx];
        float mx = 0.0f, my = 0.0f, mz = 0.0f;
        get_mouth_3d(mx, my, mz);

        const float dx = prey.wx - mx;
        const float dy = prey.wy - my;
        const float dz = prey.wz - mz;
        const float dist3d = std::sqrt(dx * dx + dy * dy + dz * dz);
        const bool prey_in_front = shark_.facing_right ? (prey.wx >= shark_.wx - 8.0f)
                                                       : (prey.wx <= shark_.wx + 8.0f);

        if (shark_.state == SharkState::kStalking && dist3d < 85.0f && prey_in_front) {
            shark_.state = SharkState::kLunge;
            shark_.state_timer = 0.0f;
        } else if (shark_.state == SharkState::kLunge && (dist3d > 125.0f || !prey_in_front)) {
            shark_.state = SharkState::kStalking;
            shark_.state_timer = 0.0f;
        }

        const float base_spd = (shark_.state == SharkState::kLunge)
                                   ? std::min(210.0f, 165.0f + shark_.hunt_total_sec * 8.0f)
                                   : std::min(130.0f, 92.0f + shark_.hunt_total_sec * 6.0f);
        const float inv_d = 1.0f / (dist3d + 0.001f);
        const float des_vx = dx * inv_d * base_spd;
        const float des_vy = dy * inv_d * (base_spd * 0.80f);
        const float des_vz = dz * inv_d * (base_spd * 0.90f);

        const float steer = std::min(1.0f, dt_sec * (shark_.state == SharkState::kLunge ? 6.8f : 3.8f));
        shark_.vx += (des_vx - shark_.vx) * steer;
        shark_.vy += (des_vy - shark_.vy) * steer;
        shark_.vz += (des_vz - shark_.vz) * steer;

        shark_.wx += shark_.vx * dt_sec;
        shark_.wy = std::clamp(shark_.wy + shark_.vy * dt_sec, -48.0f, 66.0f);
        shark_.wz = std::clamp(shark_.wz + shark_.vz * dt_sec, 195.0f, 475.0f);

        const float body_dx = prey.wx - shark_.wx;
        if (shark_.facing_right && body_dx < -40.0f && shark_.vx < -16.0f) {
            shark_.facing_right = false;
        } else if (!shark_.facing_right && body_dx > 40.0f && shark_.vx > 16.0f) {
            shark_.facing_right = true;
        }

        // 3D 俯仰与偏航缩扁
        const float h_spd = std::sqrt(shark_.vx * shark_.vx + shark_.vz * shark_.vz) + 0.001f;
        const float cos_yaw = std::fabs(shark_.vx) / h_spd;
        const float target_squash = 0.56f + 0.44f * cos_yaw;
        shark_.yaw_squash += (target_squash - shark_.yaw_squash) * std::min(1.0f, dt_sec * 6.0f);

        const float target_pitch = std::clamp((-shark_.vy) / std::max(38.0f, h_spd) * 0.34f, -0.24f, 0.24f);
        shark_.pitch_slope += (target_pitch - shark_.pitch_slope) * std::min(1.0f, dt_sec * 6.0f);

        // 贴脸瞬间（3D 嘴距 < 30）才猛然张口扑咬！
        if (dist3d < 30.0f && prey_in_front) {
            shark_.state = SharkState::kSnapBite;
            shark_.state_timer = 0.0f;
            shark_.jaws_open = true;
            shark_.prey_consumed = false;
            shark_.leave_right = shark_.facing_right;
            prey.being_eaten = true;
            shark_.vx = (shark_.facing_right ? 1.0f : -1.0f) * std::max(110.0f, std::fabs(shark_.vx));
            return;
        }

        if (shark_.hunt_total_sec > 15.0f) {
            shark_.state = SharkState::kLeaving;
            shark_.jaws_open = false;
            shark_.leave_right = shark_.facing_right;
        }
    } else if (shark_.state == SharkState::kSnapBite) {
        constexpr float kOpenDuration = 0.14f;
        constexpr float kTotalBiteDuration = 0.44f;

        shark_.vx *= std::powf(0.18f, dt_sec);
        shark_.vy *= std::powf(0.08f, dt_sec);
        shark_.vz *= std::powf(0.12f, dt_sec);
        shark_.wx += shark_.vx * dt_sec;
        shark_.wy = std::clamp(shark_.wy + shark_.vy * dt_sec, -48.0f, 66.0f);
        shark_.wz = std::clamp(shark_.wz + shark_.vz * dt_sec, 195.0f, 475.0f);

        float mx = 0.0f, my = 0.0f, mz = 0.0f;
        get_mouth_3d(mx, my, mz);

        if (shark_.state_timer < kOpenDuration) {
            shark_.jaws_open = true;
            shark_.pitch_slope += (-0.10f - shark_.pitch_slope) * std::min(1.0f, dt_sec * 16.0f);
            if (shark_.prey_idx >= 0 && shark_.prey_idx < kMaxSwimmers && swimmers_[shark_.prey_idx].active) {
                auto& prey = swimmers_[shark_.prey_idx];
                const float pull = std::min(1.0f, dt_sec * 24.0f);
                prey.wx += (mx - prey.wx) * pull;
                prey.wy += (my - prey.wy) * pull;
                prey.wz += (mz - prey.wz) * pull;
                prey.base_scale = std::max(0.30f, prey.base_scale * (1.0f - dt_sec * 4.8f));
            }
        } else {
            shark_.jaws_open = false;
            if (!shark_.prey_consumed) {
                shark_.prey_consumed = true;
                if (shark_.prey_idx >= 0 && shark_.prey_idx < kMaxSwimmers && swimmers_[shark_.prey_idx].active) {
                    swimmers_[shark_.prey_idx].active = false;
                    swimmers_[shark_.prey_idx].being_eaten = false;
                }
                const auto mp = Project3D(mx, my, mz);
                EmitBiteBurst(static_cast<float>(mp.sx), static_cast<float>(mp.sy));

                const int rem = EdibleFishCount();
                ESP_LOGI(kTag, "CHOMP! 3D Shark ate 1 fish! Remaining edible fish=%d", rem);

                if (rem <= kReplenishTriggerCount && !replenishing_) {
                    replenishing_ = true;
                    replenish_timer_ = kReplenishIntervalSec;
                    ESP_LOGI(kTag, "Fish <= %d! Auto-replenishing (+1 every %.0fs up to %d)",
                             kReplenishTriggerCount, kReplenishIntervalSec, kMaxEdibleFish);
                }
            }
            const float swallow_t = shark_.state_timer - kOpenDuration;
            shark_.pitch_slope = std::sinf(swallow_t * 28.0f) * 0.09f * std::max(0.0f, 1.0f - swallow_t * 3.2f);
        }

        if (shark_.state_timer >= kTotalBiteDuration) {
            shark_.jaws_open = false;
            shark_.state = SharkState::kLeaving;
            shark_.state_timer = 0.0f;
        }
    } else if (shark_.state == SharkState::kLeaving) {
        shark_.jaws_open = false;
        const float exit_vx = shark_.leave_right ? 118.0f : -118.0f;
        shark_.vx += (exit_vx - shark_.vx) * std::min(1.0f, dt_sec * 3.0f);
        shark_.vy *= 0.92f;
        shark_.vz += (32.0f - shark_.vz) * std::min(1.0f, dt_sec * 2.0f);  // 优雅退回深水
        shark_.facing_right = shark_.leave_right;
        shark_.pitch_slope += (0.0f - shark_.pitch_slope) * std::min(1.0f, dt_sec * 5.0f);
        shark_.yaw_squash += (0.95f - shark_.yaw_squash) * std::min(1.0f, dt_sec * 4.0f);
        shark_.wx += shark_.vx * dt_sec;
        shark_.wy += shark_.vy * dt_sec;
        shark_.wz = std::min(510.0f, shark_.wz + shark_.vz * dt_sec);

        const float half_vis = (width_ * 0.5f) * (shark_.wz / kFocalLen);
        if (shark_.wx < -half_vis - 105.0f || shark_.wx > half_vis + 105.0f || shark_.wz >= 505.0f) {
            shark_.state = SharkState::kHidden;
            shark_.jaws_open = false;
            shark_.cooldown_sec = RandF(kSharkMinCooldownSec, kSharkMaxCooldownSec);
            ESP_LOGI(kTag, "3D Shark vanished into the deep. Next ambush in %.1fs", shark_.cooldown_sec);
        }
    }
}

void RealisticTank::Update(float dt_sec) {
    elapsed_sec_ += dt_sec;

    // 1. 可捕食鱼群自动补鱼循环（<=2 条触发，每 2 秒加 1 条，最多 30 条）
    const int cur_fish = EdibleFishCount();
    if (cur_fish <= kReplenishTriggerCount && !replenishing_) {
        replenishing_ = true;
        replenish_timer_ = kReplenishIntervalSec;
        ESP_LOGI(kTag, "Edible fish=%d (<=%d), starting 2s replenish up to %d",
                 cur_fish, kReplenishTriggerCount, kMaxEdibleFish);
    }

    if (replenishing_) {
        if (cur_fish >= kMaxEdibleFish) {
            replenishing_ = false;
            ESP_LOGI(kTag, "Replenish complete: reached %d edible fish!", cur_fish);
        } else {
            replenish_timer_ -= dt_sec;
            if (replenish_timer_ <= 0.0f) {
                replenish_timer_ += kReplenishIntervalSec;
                if (SpawnEdibleFish(true)) {
                    const int now_cnt = EdibleFishCount();
                    ESP_LOGI(kTag, "Replenished +1 fish (now %d/%d)", now_cnt, kMaxEdibleFish);
                    if (now_cnt >= kMaxEdibleFish) replenishing_ = false;
                }
            }
        }
    }

    // 2. 更新 3D 大白鲨与沙滩底栖生物
    UpdateShark(dt_sec);
    UpdateBenthic(dt_sec);

    // 3. 更新 3D 鱼群与水母游动物理
    const bool shark_present = (shark_.state == SharkState::kStalking ||
                                shark_.state == SharkState::kLunge ||
                                shark_.state == SharkState::kSnapBite);

    for (int i = 0; i < kMaxSwimmers; ++i) {
        auto& f = swimmers_[i];
        if (!f.active) continue;
        if (f.being_eaten) {
            f.wave_phase += dt_sec * 22.0f;
            continue;
        }
        if (f.panic_timer > 0.0f) f.panic_timer -= dt_sec;

        // 仅鱼类对鲨鱼产生 3D 惊慌逃散；水母淡定漂浮不受惊吓
        if (shark_present && f.is_edible_fish) {
            const float sdx = f.wx - shark_.wx;
            const float sdy = f.wy - shark_.wy;
            const float sdz = f.wz - shark_.wz;
            const float sd2 = sdx * sdx + sdy * sdy + sdz * sdz;
            if (sd2 < 105.0f * 105.0f && sd2 > 1.0f) {
                const float sd = std::sqrt(sd2);
                const float flee_spd = 96.0f;
                const float k = std::min(1.0f, dt_sec * 5.2f);
                f.vx += ((sdx / sd) * flee_spd - f.vx) * k;
                f.vy += ((sdy / sd) * (flee_spd * 0.65f) - f.vy) * k;
                f.vz += ((sdz / sd) * (flee_spd * 0.8f) - f.vz) * k;
                f.panic_timer = 0.65f;
            }
        }

        const float speed_mag = std::sqrt(f.vx * f.vx + f.vy * f.vy + f.vz * f.vz);
        f.wave_phase += dt_sec * (f.is_jelly ? 2.5f : (5.0f + speed_mag * 0.11f));

        if (f.is_jelly) {
            // 水母 3D 脉冲缓慢浮沉与深浅漂移
            const float pulse = std::sinf(f.wave_phase);
            const float des_vy = (pulse > 0.3f) ? 18.0f : -7.5f;
            const float des_vx = std::sinf(elapsed_sec_ * 0.45f + i * 1.3f) * 10.0f;
            const float des_vz = std::cosf(elapsed_sec_ * 0.32f + i * 1.9f) * 14.0f;
            f.vx += (des_vx - f.vx) * std::min(1.0f, dt_sec * 1.4f);
            f.vy += (des_vy - f.vy) * std::min(1.0f, dt_sec * 2.4f);
            f.vz += (des_vz - f.vz) * std::min(1.0f, dt_sec * 1.2f);
            if (f.wy > 68.0f) f.vy -= 20.0f * dt_sec;
            if (f.wy < -28.0f) f.vy += 24.0f * dt_sec;
            if (f.wz < 210.0f) f.vz += 18.0f * dt_sec;
            if (f.wz > 430.0f) f.vz -= 18.0f * dt_sec;
        } else {
            f.wander_timer -= dt_sec;
            const float dx = f.tx - f.wx;
            const float dy = f.ty - f.wy;
            const float dz = f.tz - f.wz;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (f.wander_timer <= 0.0f || dist < 24.0f) {
                PickNewSwimmerTarget(f);
            }

            if (f.panic_timer <= 0.0f) {
                const float inv_d = 1.0f / (dist + 0.001f);
                float des_vx = dx * inv_d * f.cruise_speed;
                float des_vy = dy * inv_d * (f.cruise_speed * 0.50f) +
                               std::sinf(elapsed_sec_ * 2.0f + i * 1.7f) * 4.0f;
                float des_vz = dz * inv_d * (f.cruise_speed * 0.85f);

                // 3D 防重叠与同种鱼轻度群游
                for (int j = 0; j < kMaxSwimmers; ++j) {
                    if (i == j || !swimmers_[j].active) continue;
                    const float rx = f.wx - swimmers_[j].wx;
                    const float ry = f.wy - swimmers_[j].wy;
                    const float rz = f.wz - swimmers_[j].wz;
                    const float r2 = rx * rx + ry * ry + rz * rz;
                    if (r2 > 1.0f && r2 < 32.0f * 32.0f) {
                        const float push = (32.0f - std::sqrt(r2)) * 0.55f;
                        des_vx += (rx > 0 ? push : -push);
                        des_vy += (ry > 0 ? push : -push) * 0.45f;
                        des_vz += (rz > 0 ? push : -push) * 0.65f;
                    } else if (f.asset_id == swimmers_[j].asset_id && r2 < 85.0f * 85.0f) {
                        des_vx += swimmers_[j].vx * 0.08f;
                        des_vy += swimmers_[j].vy * 0.05f;
                        des_vz += swimmers_[j].vz * 0.07f;
                    }
                }

                const float steer = std::min(1.0f, dt_sec * 2.4f);
                f.vx += (des_vx - f.vx) * steer;
                f.vy += (des_vy - f.vy) * steer;
                f.vz += (des_vz - f.vz) * steer;
            }

            if (f.vx > 3.5f) f.facing_right = true;
            else if (f.vx < -3.5f) f.facing_right = false;

            // 3D 空间边界柔顺折返（横向宽出屏外，深度在 185..470 之间游弋）
            const float min_wy = f.is_bottom ? -70.0f : -56.0f;
            const float max_wy = f.is_bottom ? -34.0f : 78.0f;
            if (f.wy < min_wy) f.vy = std::fabs(f.vy) * 0.5f + 8.0f;
            if (f.wy > max_wy) f.vy = -std::fabs(f.vy) * 0.5f - 8.0f;
            if (f.wz < 185.0f && f.vz < 0.0f) { f.vz = std::fabs(f.vz) * 0.6f + 10.0f; PickNewSwimmerTarget(f); }
            if (f.wz > 468.0f && f.vz > 0.0f) { f.vz = -std::fabs(f.vz) * 0.6f - 10.0f; PickNewSwimmerTarget(f); }

            const float max_wx = (width_ * 0.5f) * (f.wz / kFocalLen) + 105.0f;
            if (f.wx < -max_wx && f.vx < 0.0f) { f.vx = std::fabs(f.vx); PickNewSwimmerTarget(f); }
            if (f.wx > max_wx && f.vx > 0.0f) { f.vx = -std::fabs(f.vx); PickNewSwimmerTarget(f); }
        }

        f.wx += f.vx * dt_sec;
        f.wy += f.vy * dt_sec;
        f.wz = std::clamp(f.wz + f.vz * dt_sec, kNearZ, kFarZ);

        // 实时计算 3D 偏航透视缩扁 & 俯仰倾角
        if (!f.is_jelly) {
            const float h_spd = std::sqrt(f.vx * f.vx + f.vz * f.vz) + 0.001f;
            const float cos_yaw = std::fabs(f.vx) / h_spd;
            const float target_sq = 0.52f + 0.48f * cos_yaw;
            f.yaw_squash += (target_sq - f.yaw_squash) * std::min(1.0f, dt_sec * 6.0f);

            const float target_p = std::clamp((-f.vy) / std::max(22.0f, h_spd) * 0.28f, -0.22f, 0.22f);
            f.pitch_slope += (target_p - f.pitch_slope) * std::min(1.0f, dt_sec * 6.0f);
        }

        f.bubble_timer -= dt_sec;
        if (f.bubble_timer <= 0.0f) {
            f.bubble_timer = RandF(7.0f, 18.0f);
            if (!f.is_jelly) {
                const auto proj = Project3D(f.wx, f.wy, f.wz);
                if (proj.sx > 12 && proj.sx < width_ - 12) {
                    EmitBubble(static_cast<float>(proj.sx + (f.facing_right ? 8 : -8)),
                               static_cast<float>(proj.sy - 2), 1);
                }
            }
        }
    }

    // 4. 更新气泡、水花、波纹
    for (auto& b : bubbles_) {
        if (!b.active) continue;
        b.y -= b.vy * dt_sec;
        b.x += std::sinf(elapsed_sec_ * 3.1f + b.phase) * 5.5f * dt_sec;
        if (b.y < 14.0f) {
            if (b.ambient) {
                const bool left = b.x < (width_ * 0.5f);
                b.x = left ? RandF(20.0f, 48.0f) : RandF(272.0f, 300.0f);
                b.y = static_cast<float>(height_ - 16);
                b.vy = RandF(16.0f, 36.0f);
            } else {
                b.active = false;
            }
        }
    }

    for (auto& p : flashes_) {
        if (!p.active) continue;
        p.life -= dt_sec;
        if (p.life <= 0.0f) { p.active = false; continue; }
        p.x += p.vx * dt_sec;
        p.y += p.vy * dt_sec;
        p.vx *= 0.92f;
        p.vy = p.vy * 0.92f - 6.0f * dt_sec;
    }

    if (ripple_.active) {
        ripple_.radius += 88.0f * dt_sec;
        if (ripple_.radius > 40.0f) ripple_.active = false;
    }
}

void RealisticTank::Render(gfx::Canvas& canvas) const {
    auto& store = assets::AssetStore::GetInstance();

    // 1. 拷贝预烘焙实景底图 + 静态水下石景
    canvas.CopyFrom(baked_bg_);

    // 2. 顶部柔和水面动态微光
    const uint16_t glint_col = gfx::Rgb565(180, 240, 255);
    for (int x = 0; x < width_; x += 2) {
        const float wv = std::sinf(x * 0.045f + elapsed_sec_ * 2.4f) +
                         std::cosf(x * 0.09f - elapsed_sec_ * 1.7f);
        if (wv > 0.85f) {
            const int wy = 8 + static_cast<int>(wv * 4.0f);
            canvas.AddPixel(x, wy, glint_col, 70);
            canvas.AddPixel(x + 1, wy, glint_col, 45);
        }
    }

    // 3. 在 3D 白沙滩上实时投射鱼群、鲨鱼与底栖生物的柔和阴影（强化立体空间感）
    for (int i = 0; i < kMaxSwimmers; ++i) {
        const auto& f = swimmers_[i];
        if (!f.active || f.is_jelly) continue;
        // 越靠近底砂阴影越清晰，越靠近水面阴影越柔和淡出
        const float alt = (f.wy + 72.0f) / 145.0f;  // 0 贴底 .. 1 水面
        if (alt > 0.82f) continue;
        const auto proj = Project3D(f.wx, f.wy, f.wz);
        if (proj.sx < -24 || proj.sx > width_ + 24) continue;
        const int sy = SandFloorScreenY(f.wz);
        const int rx = std::max(4, static_cast<int>(13.0f * proj.scale * f.yaw_squash * (1.0f + alt * 0.4f)));
        const int ry = std::max(2, static_cast<int>(3.5f * proj.scale));
        const uint8_t alpha = static_cast<uint8_t>((1.0f - alt) * 72.0f);
        canvas.DrawSoftEllipseShadow(proj.sx, sy, rx, ry, floor_shadow_color_, alpha);
    }

    if (shark_.state != SharkState::kHidden) {
        const auto sp = Project3D(shark_.wx, shark_.wy, shark_.wz);
        const int sy = SandFloorScreenY(shark_.wz);
        const float alt = std::clamp((shark_.wy + 72.0f) / 145.0f, 0.0f, 1.0f);
        const int rx = std::max(10, static_cast<int>(44.0f * sp.scale * shark_.yaw_squash));
        const int ry = std::max(4, static_cast<int>(9.0f * sp.scale));
        const uint8_t alpha = static_cast<uint8_t>((1.0f - alt * 0.55f) * 95.0f);
        canvas.DrawSoftEllipseShadow(sp.sx, sy, rx, ry, floor_shadow_color_, alpha);
    }

    // 4. 收集全部 3D 实体（水草 + 沙滩底栖生物 + 鱼群 + 大白鲨）按深度 wz 由远到近精确排序 (Painter 算法)
    RenderItem items[kMaxSwimmers + kMaxBenthic + kMaxPlants + 1];
    int item_cnt = 0;

    for (int i = 0; i < plant_count_; ++i) {
        items[item_cnt++] = {RenderKind::kPlant, static_cast<uint8_t>(i), plants_[i].wz};
    }
    for (int i = 0; i < kMaxBenthic; ++i) {
        if (benthic_[i].active) {
            items[item_cnt++] = {RenderKind::kBenthic, static_cast<uint8_t>(i), benthic_[i].wz};
        }
    }
    for (int i = 0; i < kMaxSwimmers; ++i) {
        if (swimmers_[i].active) {
            items[item_cnt++] = {RenderKind::kSwimmer, static_cast<uint8_t>(i), swimmers_[i].wz};
        }
    }
    if (shark_.state != SharkState::kHidden) {
        items[item_cnt++] = {RenderKind::kShark, 0, shark_.wz};
    }

    std::sort(items, items + item_cnt,
              [](const RenderItem& a, const RenderItem& b) { return a.wz > b.wz; });

    // 5. 由远及近绘制全部 3D 实体
    for (int k = 0; k < item_cnt; ++k) {
        const auto& it = items[k];
        if (it.kind == RenderKind::kPlant) {
            const auto& pl = plants_[it.index];
            const auto* a = store.Get(pl.asset_id);
            if (a && a->rgb565 && a->alpha) {
                const uint8_t tint = (pl.wz > 300.0f) ? 44 : 24;
                canvas.BlitPlantSway(a->rgb565, a->alpha, a->width, a->height,
                                     pl.x, pl.y, elapsed_sec_ * 1.55f + pl.phase, pl.sway_amp,
                                     water_haze_color_, tint);
            }
        } else if (it.kind == RenderKind::kBenthic) {
            const auto& b = benthic_[it.index];
            const auto proj = Project3D(b.wx, -80.0f, b.wz);
            const int sy = SandFloorScreenY(b.wz);

            assets::AssetId aid = assets::AssetId::kBenthicCrab0;
            bool flip = false;
            float b_scale = proj.scale * 0.92f;
            if (b.kind == BenthicKind::kCrab) {
                const bool step1 = (!b.resting) && (std::sinf(b.anim_phase) > 0.0f);
                aid = step1 ? assets::AssetId::kBenthicCrab1 : assets::AssetId::kBenthicCrab0;
                flip = !b.facing_right;
            } else if (b.kind == BenthicKind::kConch) {
                aid = assets::AssetId::kBenthicConch;
                flip = !b.facing_right;
            } else if (b.kind == BenthicKind::kClam) {
                aid = b.clam_open ? assets::AssetId::kBenthicClamOpen : assets::AssetId::kBenthicClamClosed;
            } else {
                aid = assets::AssetId::kBenthicStarfish;
            }

            const auto* a = store.Get(aid);
            if (a && a->rgb565 && a->alpha) {
                // 底栖生物紧贴沙滩的小接触阴影
                const int srx = std::max(5, static_cast<int>(a->width * b_scale * 0.45f));
                const int sry = std::max(2, static_cast<int>(3.5f * b_scale));
                canvas.DrawSoftEllipseShadow(proj.sx, sy + 2, srx, sry, floor_shadow_color_, 120);

                // 绘制在沙床上，轻微水体雾化
                const uint8_t haze = static_cast<uint8_t>(std::min(90, proj.haze + 20));
                const int center_y = sy - static_cast<int>(a->height * b_scale * 0.36f);
                canvas.BlitSwimWave(a->rgb565, a->alpha, a->width, a->height,
                                    proj.sx, center_y, flip, 0.0f, 0.0f,
                                    b_scale, b_scale, water_haze_color_, haze, 0.0f);
            }
        } else if (it.kind == RenderKind::kSwimmer) {
            const auto& f = swimmers_[it.index];
            const auto* a = store.Get(f.asset_id);
            if (!a || !a->rgb565) continue;
            const auto proj = Project3D(f.wx, f.wy, f.wz);
            const float sc = proj.scale * f.base_scale;

            if (a->format == assets::PixelFormat::kRgb565Add) {
                const uint8_t inten = static_cast<uint8_t>(std::clamp(245 - proj.haze, 120, 245));
                canvas.BlitAdditiveWave(a->rgb565, a->width, a->height,
                                        proj.sx, proj.sy, f.wave_phase, 3.2f, inten, sc);
            } else if (a->alpha) {
                const float wave_amp = (f.panic_timer > 0.0f ? 3.4f : 2.1f) * sc;
                canvas.BlitSwimWave(a->rgb565, a->alpha, a->width, a->height,
                                    proj.sx, proj.sy, !f.facing_right, f.wave_phase, wave_amp,
                                    sc * f.yaw_squash, sc, water_haze_color_, proj.haze,
                                    f.pitch_slope);
            }
        } else if (it.kind == RenderKind::kShark) {
            const auto* sa = store.Get(shark_.jaws_open ? assets::AssetId::kSharkBite
                                                        : assets::AssetId::kSharkCruise);
            if (sa && sa->rgb565 && sa->alpha) {
                const auto proj = Project3D(shark_.wx, shark_.wy, shark_.wz);
                const float sc = std::clamp(proj.scale * 0.96f, 0.52f, 1.38f);
                float amp = 2.8f;
                if (shark_.state == SharkState::kLunge) amp = 5.2f;
                else if (shark_.state == SharkState::kSnapBite) amp = 4.4f;
                else if (shark_.state == SharkState::kStalking) amp = 3.2f;
                canvas.BlitSwimWave(sa->rgb565, sa->alpha, sa->width, sa->height,
                                    proj.sx, proj.sy, !shark_.facing_right, shark_.wave_phase,
                                    amp * sc, sc * shark_.yaw_squash, sc,
                                    water_haze_color_, proj.haze, shark_.pitch_slope);
            }
        }
    }

    // 6. 咬合闪光鳞片粒子
    for (const auto& p : flashes_) {
        if (!p.active) continue;
        const uint8_t a = static_cast<uint8_t>(220.0f * (p.life / p.max_life));
        canvas.FillRect(static_cast<int>(p.x), static_cast<int>(p.y), 2, 2, p.color, a);
    }

    // 7. 通透水泡
    const uint16_t b_rim = gfx::Rgb565(195, 240, 255);
    const uint16_t b_hi = gfx::Rgb565(250, 255, 255);
    for (const auto& b : bubbles_) {
        if (!b.active) continue;
        const int bx = static_cast<int>(b.x);
        const int by = static_cast<int>(b.y);
        if (b.radius <= 1) {
            canvas.BlendPixel(bx, by, b_rim, 140);
        } else {
            canvas.DrawCircle(bx, by, b.radius, b_rim, 130);
            canvas.PutPixel(bx - 1, by - 1, b_hi);
        }
    }

    // 8. 轻触水面波纹
    if (ripple_.active) {
        const int r = static_cast<int>(ripple_.radius);
        const uint8_t a = static_cast<uint8_t>(180.0f * (1.0f - ripple_.radius / 40.0f));
        canvas.DrawCircle(ripple_.x, ripple_.y, r, gfx::Rgb565(215, 248, 255), a);
        if (r > 6) {
            canvas.DrawCircle(ripple_.x, ripple_.y, r - 6, gfx::Rgb565(150, 225, 255), a / 2);
        }
    }
}

}  // namespace sim
