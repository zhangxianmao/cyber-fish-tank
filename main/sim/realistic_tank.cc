#include "realistic_tank.h"
#include "tank_tuning.h"
#include "board_config.h"
#include "gfx/fish_turn_atlas.h"
#include "gfx/fish_pectoral_rigs.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>

namespace sim {

namespace {

constexpr const char* kTag = "RealTank3D";
constexpr float kSharkSpriteHalfWidth = 56.0f;
constexpr float kMinFishForwardSpeed = 2.4f;
constexpr float kFishTurnPi = 3.14159265359f;
constexpr float kSpriteProjectionScale = 1.12f;
constexpr float kBenthicSpriteScale = 0.92f;
constexpr assets::AssetId kCrabFrames[] = {
    assets::AssetId::kBenthicCrabIdle,
    assets::AssetId::kBenthicCrabStep0, assets::AssetId::kBenthicCrabStep1,
    assets::AssetId::kBenthicCrabStep2, assets::AssetId::kBenthicCrabStep3,
};
constexpr assets::AssetId kClamFrames[] = {
    assets::AssetId::kBenthicClamBreath0, assets::AssetId::kBenthicClamBreath1,
    assets::AssetId::kBenthicClamBreath2, assets::AssetId::kBenthicClamBreath3,
    assets::AssetId::kBenthicClamBreath4, assets::AssetId::kBenthicClamBreath5,
};
constexpr int kCrabStepCount = std::size(kCrabFrames) - 1;
constexpr int kClamLastFrame = std::size(kClamFrames) - 1;
constexpr float kCrabStride = 8.0f;
constexpr float kCrabPatrolDepthRange = 30.0f;
constexpr float kClamOpeningSec = 0.95f;
constexpr float kClamClosingSec = 1.20f;

bool UseHiResSprite(bool use_hires, float scale) {
    // 配合真 2D 双线性采样，中前景及时切入 2x L0 高清贴图可显著提升细纹鱼种的锐度。
    return use_hires ? scale >= 0.88f : scale > 1.04f;
}

/*
 * 函数名称：QuantizeEffectTime
 * 输入参数：elapsed_sec，模拟时间；update_hz，效果更新频率
 * 返回参数：当前更新周期的起点时间（秒）
 * 功能介绍：让同一个周期内的背景效果产生相同像素
 * 使用说明：绘制前对每种效果计算一次
 */
float QuantizeEffectTime(float elapsed_sec, float update_hz)
{
    return std::floor(elapsed_sec * update_hz) / update_hz;
}

std::span<const assets::AssetId> EdibleFishSpecies(BiomeMode biome) {
    using assets::AssetId;
    static constexpr AssetId kFreshwaterFish[] = {
        AssetId::kFishNeonTetra, AssetId::kFishAngelfish, AssetId::kFishDiscus,
        AssetId::kFishGoldfish, AssetId::kFishGuppy, AssetId::kFishCorydoras,
    };
    static constexpr AssetId kMarineFish[] = {
        AssetId::kFishClownfish, AssetId::kFishBlueTang, AssetId::kFishYellowTang,
        AssetId::kFishButterflyfish, AssetId::kFishBoxfish, AssetId::kFishCardinalfish,
        AssetId::kFishEmperorAngelfish, AssetId::kFishRoyalGramma,
        AssetId::kFishPurpleFirefish, AssetId::kFishFlameHawkfish,
    };
    if (biome == BiomeMode::kFreshwaterPlanted) return kFreshwaterFish;

    const std::span<const AssetId> marine = kMarineFish;
    constexpr size_t kOriginalMarineCount = 6;
    const auto added = marine.subspan(kOriginalMarineCount);
    const auto& store = assets::AssetStore::GetInstance();
    const bool have_added_fish = std::all_of(added.begin(), added.end(), [&](AssetId id) {
        const auto* asset = store.Get(id);
        return asset && asset->alpha;
    });
    return have_added_fish ? marine : marine.first(kOriginalMarineCount);
}

float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

struct SpeciesTraits {
    float speed_min;
    float speed_max;
    bool hover_prone;
    float beat_hz;
    float swish_amp;
    float glide_ratio;
    uint8_t school;
    float life_min;
    float life_max;
};

/*
 * 函数名称：GetSpeciesTraits
 * 输入参数：id，鱼类素材 ID
 * 返回参数：品种的速度、尾鳍、滑行、群游与寿命参数
 * 功能介绍：集中维护品种之间的运动与寿命差异（约 1~2 分钟）
 * 使用说明：鱼群初始化、模拟和绘制使用同一份参数
 */
SpeciesTraits GetSpeciesTraits(assets::AssetId id)
{
    using assets::AssetId;
    switch (id)
    {
        case AssetId::kFishBoxfish:           return {13, 26, true,  1.50f, 0.09f, 0.24f, 0,  82.0f, 112.0f};
        case AssetId::kFishCardinalfish:      return {14, 29, true,  1.70f, 0.12f, 0.34f, 2,  68.0f,  95.0f};
        case AssetId::kFishFlameHawkfish:     return {15, 29, true,  1.65f, 0.11f, 0.22f, 0,  75.0f, 102.0f};
        case AssetId::kFishDiscus:            return {16, 31, true,  1.25f, 0.08f, 0.20f, 0,  96.0f, 124.0f};
        case AssetId::kFishPurpleFirefish:    return {17, 32, true,  2.25f, 0.14f, 0.38f, 1,  62.0f,  88.0f};
        case AssetId::kFishAngelfish:        return {17, 33, true,  1.25f, 0.08f, 0.20f, 0,  92.0f, 120.0f};
        case AssetId::kFishGoldfish:         return {19, 36, false, 1.70f, 0.12f, 0.30f, 1,  90.0f, 118.0f};
        case AssetId::kFishRoyalGramma:      return {20, 37, true,  1.95f, 0.12f, 0.32f, 1,  65.0f,  92.0f};
        case AssetId::kFishClownfish:        return {23, 45, false, 2.00f, 0.13f, 0.28f, 1,  78.0f, 106.0f};
        case AssetId::kFishEmperorAngelfish: return {25, 44, false, 1.25f, 0.08f, 0.20f, 0, 100.0f, 128.0f};
        case AssetId::kFishButterflyfish:    return {25, 46, true,  1.30f, 0.08f, 0.23f, 1,  80.0f, 108.0f};
        case AssetId::kFishCorydoras:        return {22, 42, false, 1.90f, 0.12f, 0.30f, 1,  72.0f,  98.0f};
        case AssetId::kFishYellowTang:       return {34, 60, false, 2.05f, 0.12f, 0.45f, 1,  95.0f, 122.0f};
        case AssetId::kFishGuppy:            return {36, 66, false, 2.45f, 0.14f, 0.40f, 2,  58.0f,  82.0f};
        case AssetId::kFishBlueTang:         return {42, 76, false, 2.15f, 0.13f, 0.45f, 2,  98.0f, 125.0f};
        case AssetId::kFishNeonTetra:        return {45, 80, false, 2.55f, 0.14f, 0.45f, 2,  55.0f,  78.0f};
        default:                            return {26, 50, false, 1.85f, 0.12f, 0.30f, 1,  75.0f, 105.0f};
    }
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

}  // namespace

RealisticTank::~RealisticTank() {
    ClearSpriteTextureCache();
    if (baked_bg_) {
        heap_caps_free(baked_bg_);
        baked_bg_ = nullptr;
    }
}

RealisticTank::Projected RealisticTank::Project3D(float wx, float wy, float wz) const {
    const float z = std::max(115.0f, wz);
    const float persp = kFocalLen / z;
    Projected p;
    p.subpixel_x = width_ * 0.5f + wx * persp;
    p.subpixel_y = 112.0f - wy * persp;
    p.sx = static_cast<int>(p.subpixel_x);
    p.sy = static_cast<int>(p.subpixel_y);
    p.scale = persp * kSpriteProjectionScale;  // z=175 -> 1.66x, z=300 -> 0.97x, z=480 -> 0.61x
    p.haze = DepthHaze(z);
    return p;
}

uint8_t RealisticTank::DepthHaze(float wz) const {
    constexpr float kHazeStartZ = 245.0f;
    const float t = std::clamp((wz - kHazeStartZ) / (kFarZ - kHazeStartZ), 0.0f, 1.0f);
    return static_cast<uint8_t>(t * 68.0f);
}

int RealisticTank::SandFloorScreenY(float wz) const {
    const float t = std::clamp((kFarZ - wz) / (kFarZ - kNearZ), 0.0f, 1.0f);
    return static_cast<int>(184.0f + t * 42.0f);  // 远沙 184 -> 近沙 226
}

bool RealisticTank::Init(int width, int height, gfx::BandWorker* worker) {
    width_ = width;
    height_ = height;
    worker_ = worker;
    elapsed_sec_ = 0.0f;
    biome_ = BiomeMode::kMarineReef;

    const size_t bg_bytes = static_cast<size_t>(width_) * height_ * sizeof(uint16_t);
    baked_bg_ = static_cast<uint16_t*>(
        heap_caps_aligned_alloc(kFrameCopyAlignment, bg_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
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
                static_cast<float>(height_ - 16),
                RandF(16.0f, 36.0f),
                RandF(0.0f, 6.28f),
                RandF(1.0f, 2.1f),
                true
            };
        } else {
            bubbles_[i].active = false;
        }
    }
    BuildBubbleSprites();

    RebuildSceneBackdrop();
    PopulateInitialEcosystem();

    shark_ = {};
    shark_.state = SharkState::kHidden;
    shark_.cooldown_sec = SharkCooldown();
    replenishing_ = false;
    replenish_timer_ = 0.0f;
    ambient_spawn_timer_ = RandF(2.2f, 4.0f);
    benthic_refresh_timer_ = RandF(18.0f, 30.0f);

    // 鲸鲨母子：开机后 10~15 秒首次优雅现身，之后每随机 28~55 秒游过一次
    whale_pair_ = {};
    whale_pair_.active = false;
    whale_pair_.cooldown_sec = RandF(10.0f, 15.0f);

    // 初始化 24 颗 3D 浮游微尘
    for (int i = 0; i < kMaxDust; ++i) {
        const float wz = RandF(190.0f, 460.0f);
        const float hv = (width_ * 0.5f) * (wz / kFocalLen);
        dust_[i] = {
            RandF(-hv, hv),
            RandF(-62.0f, 82.0f),
            wz,
            RandF(-4.5f, 4.5f),
            RandF(-2.0f, 3.0f),
            RandF(0.0f, 6.28f),
        };
    }

    ESP_LOGI(kTag, "3D Aquarium ready | Biome=%s | Fish=%d | Benthic=%d | Shark in %.1fs | WhalePair in %.1fs | DualRender=%s | internal_free=%u B",
             CurrentBiomeName(), EdibleFishCount(), BenthicCount(),
             shark_.cooldown_sec, whale_pair_.cooldown_sec,
             (worker_ && worker_->IsRunning()) ? "CPU0+CPU1" : "CPU0-only",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    return true;
}

const char* RealisticTank::CurrentBiomeName() const {
    return biome_ == BiomeMode::kMarineReef ? "MarineCoralReef3D" : "FreshwaterPlanted3D";
}

uint32_t RealisticTank::RenderWorkerStackFreeBytes() const {
    return worker_ ? worker_->StackFreeBytes() : 0;
}

void RealisticTank::SetBiome(BiomeMode mode) {
    if (biome_ == mode) return;
    biome_ = mode;
    RebuildSceneBackdrop();
    PopulateInitialEcosystem();
    shark_ = {};
    shark_.cooldown_sec = SharkCooldown();
    whale_pair_ = {};
    for (auto& flash : flashes_) flash.active = false;
    for (auto& pellet : food_) pellet.active = false;
    replenishing_ = false;
    ambient_spawn_timer_ = RandF(2.2f, 4.0f);
    ESP_LOGI(kTag, "Switched 3D biome -> %s (Fish=%d, Benthic=%d)",
             CurrentBiomeName(), EdibleFishCount(), BenthicCount());
}

void RealisticTank::NextBiome() {
    SetBiome(biome_ == BiomeMode::kMarineReef ? BiomeMode::kFreshwaterPlanted : BiomeMode::kMarineReef);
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

    if (biome_ == BiomeMode::kMarineReef) {
        water_haze_color_ = gfx::Rgb565(12, 82, 138);
        floor_shadow_color_ = gfx::Rgb565(5, 34, 68);

        const auto place_reef = [&](assets::AssetId id, int x, int floor_y,
                                    uint8_t tint, uint8_t shadow) {
            const auto* asset = store.Get(id);
            if (!asset) return;
            CompositeSubmergedHardscape(baked_bg_, width_, height_, asset, x, floor_y - asset->height,
                                        false, water_haze_color_, tint, floor_shadow_color_, shadow);
        };

        // 海扇、枝状珊瑚与碎礁从外侧向前景叠放，中间留作游动水域和沙滩。
        place_reef(assets::AssetId::kCoralSeaFan, 20, 193, 45, 84);
        place_reef(assets::AssetId::kCoralAcropora, 211, 207, 40, 95);
        place_reef(assets::AssetId::kRockPebbles, 58, 207, 62, 122);
        place_reef(assets::AssetId::kRockReef, -14, 223, 58, 155);
        place_reef(assets::AssetId::kRockArch, 254, 226, 68, 165);

        DrawSoftGroundShadowBuf(baked_bg_, width_, height_, 292, 198, 22, 6, floor_shadow_color_, 105);
        DrawSoftGroundShadowBuf(baked_bg_, width_, height_, 38, 206, 22, 6, floor_shadow_color_, 115);

        // 赋予水草真实 3D 深度 wz，鱼可穿梭于水草前后！
        plants_[plant_count_++] = {assets::AssetId::kPlantVallisneria, 274, 126, 385.0f, 0.4f, 3.6f};
        plants_[plant_count_++] = {assets::AssetId::kPlantAnemone, 5, 177, 315.0f, 1.2f, 2.4f};
        plants_[plant_count_++] = {assets::AssetId::kPlantAnemone, 236, 194, 210.0f, 2.7f, 2.1f};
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
    using assets::AssetId;
    const auto species = EdibleFishSpecies(biome_);
    bool present[static_cast<size_t>(AssetId::kCount)] = {};
    for (const auto& fish : swimmers_) {
        if (fish.active && fish.is_edible_fish && !fish.being_eaten) {
            present[static_cast<size_t>(fish.asset_id)] = true;
        }
    }
    for (const auto id : species) {
        if (!present[static_cast<size_t>(id)]) return id;
    }

    // 品种齐全时，按各缸权重随机选鱼。
    static constexpr AssetId kMarineBias[] = {AssetId::kFishClownfish};
    static constexpr AssetId kFreshwaterBias[] = {AssetId::kFishNeonTetra, AssetId::kFishGuppy};
    const auto bias = biome_ == BiomeMode::kMarineReef ? std::span<const AssetId>(kMarineBias)
                                                       : std::span<const AssetId>(kFreshwaterBias);
    const size_t pick = esp_random() % (species.size() + bias.size());
    return pick < species.size() ? species[pick] : bias[pick - species.size()];
}

void RealisticTank::ClearSpriteTextureCache() {
    for (auto& texture : sprite_textures_) {
        if (texture.alpha_blocks) heap_caps_free(texture.alpha_blocks);
        texture = {};
    }
    for (auto& texture : sprite_hires_textures_) {
        if (texture.alpha_blocks) heap_caps_free(texture.alpha_blocks);
        texture = {};
    }
}

/*
 * 函数名称：RealisticTank::CacheSpriteTexture
 * 输入参数：asset，待缓存纹理资源；dst，缓存槽位；memory_caps，缓存内存能力
 * 返回参数：成功分配的字节数，未缓存时为 0
 * 功能介绍：为带透明度的像素构建采样缓存
 * 使用说明：初始化或切缸时调用，调用前该槽位尚未缓存
 */
size_t RealisticTank::CacheSpriteTexture(const assets::Asset* asset, CachedSpriteTexture& dst,
                                       uint32_t memory_caps)
{
    if (!asset || !asset->alpha || asset->width == 0 || asset->height == 0)
    {
        return 0;
    }
    const size_t block_count = static_cast<size_t>(asset->width + 1) * (asset->height + 1);
    const size_t color_count = static_cast<size_t>(asset->width) * asset->height;
    const size_t texture_bytes = (block_count + color_count) * sizeof(uint32_t);
    auto* blocks = static_cast<uint32_t*>(heap_caps_malloc(texture_bytes, memory_caps | MALLOC_CAP_8BIT));
    if (!blocks)
    {
        return 0;
    }
    uint32_t* colors = blocks + block_count;
    gfx::BuildFishTextureCache(blocks, colors, asset->rgb565, asset->alpha, asset->width, asset->height);
    dst = {blocks, colors};
    return texture_bytes;
}

/*
 * 函数名称：RealisticTank::CacheSceneTextures
 * 输入参数：无
 * 返回参数：无
 * 功能介绍：刷新鱼群、鲨鱼和底栖动画的纹理采样缓存
 * 使用说明：初始化或切缸后、渲染前调用
 */
void RealisticTank::CacheSceneTextures()
{
    ClearSpriteTextureCache();
    auto& store = assets::AssetStore::GetInstance();
    const auto species = EdibleFishSpecies(biome_);
    unsigned cached_count = 0;
    size_t cached_bytes = 0;
    unsigned hires_count = 0;
    size_t hires_bytes = 0;
    for (const auto id : species)
    {
        const size_t idx = static_cast<size_t>(id);
        const size_t bytes = CacheSpriteTexture(store.Get(id), sprite_textures_[idx], MALLOC_CAP_INTERNAL);
        cached_count += bytes != 0;
        cached_bytes += bytes;

        const auto* hi = store.GetHiRes(id);
        const auto* rig = gfx::fish_pectoral_rigs::Find(static_cast<uint16_t>(id));
        assets::Asset cleaned = {};
        if (rig && hi && hi->width == rig->body_w && hi->height == rig->body_h) {
            const auto b = gfx::fish_pectoral_rigs::Body(*rig);
            if (b.alpha) {
                cleaned = {hi->width, hi->height, hi->format, b.rgb565, b.alpha};
                hi = &cleaned;
            }
        }
        const size_t hbytes = CacheSpriteTexture(hi, sprite_hires_textures_[idx], MALLOC_CAP_SPIRAM);
        hires_count += hbytes != 0;
        hires_bytes += hbytes;
    }
    ESP_LOGI(kTag, "Fish texture cache: L1 %u/%u in SRAM (%u B) | L0 %u/%u in PSRAM (%u B)",
             cached_count, static_cast<unsigned>(species.size()), static_cast<unsigned>(cached_bytes),
             hires_count, static_cast<unsigned>(species.size()), static_cast<unsigned>(hires_bytes));
    if (biome_ == BiomeMode::kMarineReef)
    {
        size_t shark_bytes = CacheSpriteTexture(
            store.Get(assets::AssetId::kSharkCruise),
            sprite_textures_[static_cast<size_t>(assets::AssetId::kSharkCruise)], MALLOC_CAP_SPIRAM);
        shark_bytes += CacheSpriteTexture(
            store.Get(assets::AssetId::kSharkBite),
            sprite_textures_[static_cast<size_t>(assets::AssetId::kSharkBite)], MALLOC_CAP_SPIRAM);
        size_t shark_hires_bytes = CacheSpriteTexture(
            store.GetHiRes(assets::AssetId::kSharkCruise),
            sprite_hires_textures_[static_cast<size_t>(assets::AssetId::kSharkCruise)], MALLOC_CAP_SPIRAM);
        shark_hires_bytes += CacheSpriteTexture(
            store.GetHiRes(assets::AssetId::kSharkBite),
            sprite_hires_textures_[static_cast<size_t>(assets::AssetId::kSharkBite)], MALLOC_CAP_SPIRAM);
        ESP_LOGI(kTag, "Shark texture cache in PSRAM: L1 %u B | L0 %u B",
                 static_cast<unsigned>(shark_bytes), static_cast<unsigned>(shark_hires_bytes));
    }

    // 底栖动画每个姿势都缓存两级，放入 PSRAM 以保留鱼群的内部 SRAM 预算。
    size_t benthic_bytes = 0;
    size_t benthic_hires_bytes = 0;
    for (const auto frames : {std::span<const assets::AssetId>{kCrabFrames},
                              std::span<const assets::AssetId>{kClamFrames}}) {
        for (const auto id : frames) {
            const auto idx = static_cast<size_t>(id);
            benthic_bytes += CacheSpriteTexture(store.Get(id), sprite_textures_[idx], MALLOC_CAP_SPIRAM);
            benthic_hires_bytes += CacheSpriteTexture(store.GetHiRes(id), sprite_hires_textures_[idx],
                                                      MALLOC_CAP_SPIRAM);
        }
    }
    ESP_LOGI(kTag, "Benthic texture cache in PSRAM: L1 %u B | L0 %u B",
             static_cast<unsigned>(benthic_bytes), static_cast<unsigned>(benthic_hires_bytes));
}

void RealisticTank::PopulateInitialEcosystem() {
    CacheSceneTextures();
    for (auto& s : swimmers_) s.active = false;
    for (auto& p : wake_particles_) p = {};
    wake_bubble_cooldown_ = 0.0f;
    wake_surface_pulses_ = 0;

    // 1. 初始开缸 30 条鱼：各鱼种先在画面内保底一条，其余完全随机抽取散布，后续随寿命新老交替。
    const auto species = EdibleFishSpecies(biome_);
    for (const auto id : species) {
        if (EdibleFishCount() >= kInitialEdibleFish) break;
        SpawnEdibleFish(id, FishSpawn::kVisible);
    }
    for (int i = EdibleFishCount(); i < kInitialEdibleFish; ++i) {
        SpawnEdibleFish(PickEdibleFishAsset(), FishSpawn::kScattered);
    }

    // 2. 独立点缀非鱼类生物（鲨鱼绝不捕食！水母由 kEnableJellyfish 控制暂停出场）
    if (biome_ == BiomeMode::kMarineReef) {
        if constexpr (kEnableJellyfish) {
            SpawnAmbientCreature(assets::AssetId::kCreatureMoonJelly, false);
            SpawnAmbientCreature(assets::AssetId::kCreatureSeaNettle, false);
        }
    } else {
        SpawnAmbientCreature(assets::AssetId::kCreatureRedShrimp, false);
    }

    // 3. 沙滩底栖生物（螃蟹、海螺、贝壳、海星）
    PopulateInitialBenthic();
}

bool RealisticTank::SpawnEdibleFish(assets::AssetId id, FishSpawn spawn) {
    if (EdibleFishCount() >= kMaxEdibleFish) return false;

    int slot = -1;
    for (int i = 0; i < kMaxSwimmers; ++i) {
        if (!swimmers_[i].active) { slot = i; break; }
    }
    if (slot < 0) return false;

    auto& f = swimmers_[slot];
    f = {};
    f.active = true;
    f.asset_id = id;
    f.is_jelly = false;
    f.is_edible_fish = true;
    f.is_bottom = (id == assets::AssetId::kFishCorydoras || id == assets::AssetId::kFishFlameHawkfish);

    f.wz = spawn == FishSpawn::kVisible ? RandF(245.0f, 345.0f) : RandF(205.0f, 445.0f);
    f.base_scale = RandF(0.88f, 1.12f);
    f.use_hires = ((kFocalLen / std::max(kNearZ, f.wz)) * f.base_scale) > 1.05f;
    f.facing_right = (esp_random() & 1U) == 0;
    f.turn_side = f.facing_right ? 1.0f : -1.0f;
    f.turn_cooldown = RandF(1.5f, 3.5f);

    // 分品种基础速度 + 强烈个体差异（同品种里也有慢吞吞的懒鱼和爱冲刺的快鱼！）
    const auto traits = GetSpeciesTraits(f.asset_id);
    const float individual_factor = RandF(0.76f, 1.32f);
    f.cruise_speed = std::clamp(RandF(traits.speed_min, traits.speed_max) * individual_factor, 11.0f, 92.0f);
    f.propulsion_speed = f.cruise_speed;
    f.propulsion_timer = RandF(1.0f, 3.0f) / traits.beat_hz;
    f.cur_speed_mult = RandF(0.85f, 1.15f);
    f.mood_timer = RandF(1.5f, 4.5f);

    const float min_wy = f.is_bottom ? -66.0f : -48.0f;
    const float max_wy = f.is_bottom ? -36.0f : 72.0f;
    f.wy = RandF(min_wy, max_wy);

    // 严格按当前深度下鱼体真实世界半宽 + 离屏安全边放置，确保从鱼缸外侧缓缓游入，绝不凭空出现。
    const float half_vis_x = (width_ * 0.5f) * (f.wz / kFocalLen);
    if (spawn == FishSpawn::kFromEdge) {
        const auto* asset = assets::AssetStore::GetInstance().Get(f.asset_id);
        const float sprite_w = asset ? static_cast<float>(asset->width + 2) : 42.0f;
        const float half_body = sprite_w * 0.5f * kSpriteProjectionScale * f.base_scale;
        const float edge_offset = half_vis_x + half_body + 10.0f * (f.wz / kFocalLen);
        f.wx = f.facing_right ? -edge_offset : edge_offset;
    } else {
        const float extent = half_vis_x * (spawn == FishSpawn::kVisible ? 0.78f : 1.25f);
        f.wx = RandF(-extent, extent);
    }

    f.vx = f.facing_right ? f.cruise_speed : -f.cruise_speed;
    f.vy = RandF(-2.5f, 2.5f);
    f.vz = RandF(-10.0f, 10.0f);
    f.pitch_slope = 0.0f;
    f.yaw_squash = 1.0f;
    f.tail_drive = 1.0f;
    f.being_eaten = false;
    f.wave_phase = RandF(0.0f, 6.28f);
    f.pectoral_phase = f.wave_phase * 0.73f + 0.41f;
    f.bob_freq = RandF(0.45f, 0.90f);
    f.bob_phase = RandF(0.0f, 6.2831853f);
    f.vertical_dir = 0;
    f.vertical_lock_timer = RandF(0.6f, 1.4f);
    f.depth_dir = 0;
    f.depth_lock_timer = RandF(0.6f, 1.4f);
    f.panic_timer = 0.0f;
    f.bubble_timer = RandF(5.0f, 15.0f);
    // 分品种差异化寿命(约 1~2 分钟)；初始缸内鱼赋予随机初始年龄以便自然错峰更替，新游入鱼从 0 岁开始。
    f.max_life_sec = RandF(traits.life_min, traits.life_max);
    f.life_sec = (spawn == FishSpawn::kFromEdge) ? 0.0f : RandF(0.0f, f.max_life_sec * 0.72f);
    f.leaving = false;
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
    f = {};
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
    f.bob_freq = RandF(1.2f, 2.6f);
    f.bob_phase = RandF(0.0f, 6.2831853f);
    f.panic_timer = 0.0f;
    f.bubble_timer = 10.0f;
    PickNewSwimmerTarget(f);
    return true;
}

void RealisticTank::PickNewSwimmerTarget(Swimmer& f) const {
    const float near_z = f.is_edible_fish ? std::clamp(f.wz - 55.0f, 195.0f, 455.0f) : 195.0f;
    const float far_z = f.is_edible_fish ? std::clamp(f.wz + 55.0f, 195.0f, 455.0f) : 455.0f;
    f.tz = RandF(near_z, far_z);
    if (f.is_edible_fish) {
        const float direction = f.facing_right ? 1.0f : -1.0f;
        f.tx = f.wx + direction * RandF(95.0f, 175.0f);
    } else {
        const float half_vis_at_tz = width_ * 0.5f * (f.tz / kFocalLen);
        const float max_x = half_vis_at_tz + 85.0f;
        if (f.wx < -half_vis_at_tz) {
            f.tx = RandF(-half_vis_at_tz * 0.2f, half_vis_at_tz + 45.0f);
        } else if (f.wx > half_vis_at_tz) {
            f.tx = RandF(-half_vis_at_tz - 45.0f, half_vis_at_tz * 0.2f);
        } else {
            f.tx = RandF(-max_x, max_x);
            if (std::fabs(f.tx - f.wx) < 80.0f) {
                f.tx = (f.wx < 0.0f) ? RandF(40.0f, max_x) : RandF(-max_x, -40.0f);
            }
        }
    }

    const float min_wy = f.is_bottom ? -66.0f : -46.0f;
    const float max_wy = f.is_bottom ? -38.0f : (f.is_jelly ? 68.0f : 68.0f);
    f.ty = RandF(min_wy, max_wy);
    f.wander_timer = RandF(3.5f, 8.0f);
}

void RealisticTank::TurnFishOutsideView(Swimmer& fish) const {
    const float direction = fish.facing_right ? 1.0f : -1.0f;
    const float forward_x = fish.wx * direction;
    const float view_edge = (width_ * 0.5f + 6.0f) * (fish.wz / kFocalLen);
    if (forward_x < view_edge) return;

    // 投影尺寸和屏幕边界转换到同一世界坐标，等整个贴图离开后再处理：
    // 若该鱼寿命到期正在离场，则在鱼缸外静默回收（避免屏内凭空消失）；否则折返游回。
    const auto* asset = assets::AssetStore::GetInstance().Get(fish.asset_id);
    const float sprite_width = asset ? asset->width + 1.0f : 41.0f;
    const float half_body = sprite_width * 0.5f * kSpriteProjectionScale * fish.base_scale;
    if (forward_x < view_edge + half_body) return;

    if (fish.leaving) {
        fish.active = false;
        return;
    }

    fish.facing_right = !fish.facing_right;
    fish.turn_side = fish.facing_right ? 1.0f : -1.0f;
    fish.turned_in_view = false;  // 彻底游出屏幕外折返后，才允许下一次入屏再次翻转一次
    fish.vx = -fish.vx;
    PickNewSwimmerTarget(fish);
}

/*
 * 函数名称：RealisticTank::MinFishTurnZ
 * 输入参数：fish，候选鱼；asset，该鱼基础贴图
 * 返回参数：允许屏内转身的最小世界纵深 wz
 * 功能介绍：结合鱼缸后半部分中线与屏幕投影宽高上限，鱼越大要求越靠后才能转身
 * 使用说明：供 CanFishTurnInView 与 TryStartFishTurn 共用，确保判定一致
 */
float RealisticTank::MinFishTurnZ(const Swimmer& fish, const assets::Asset& asset) const
{
    const float proj_k = kFocalLen * kSpriteProjectionScale * fish.base_scale;
    const float min_z_for_w = (static_cast<float>(asset.width) * proj_k) / tuning::kTurnMaxVisibleWidth;
    const float min_z_for_h = (static_cast<float>(asset.height) * proj_k) / tuning::kTurnMaxVisibleHeight;
    return std::max({tuning::kTurnBackHalfMinZ, min_z_for_w, min_z_for_h});
}

/*
 * 函数名称：RealisticTank::CanFishTurnInView
 * 输入参数：fish，候选鱼；ignore_depth_size_limit，是否放行前半缸/大体型限制（抢食时为 true）
 * 返回参数：是否满足状态与（可选）后半纵深/可视尺寸条件以启动屏内转身
 * 功能介绍：自由游动时限制仅在鱼缸后半部分且鱼身投影不过大时才允许屏内转身；抢食不受该限制
 * 使用说明：在 Update 与 TryStartFishTurn 中复用，前排大鱼平时游出屏幕后再折返
 */
bool RealisticTank::CanFishTurnInView(const Swimmer& fish, bool ignore_depth_size_limit) const
{
    if (!fish.is_edible_fish || fish.leaving || fish.turned_in_view ||
        fish.turn_timer > 0.0f || fish.turn_cooldown > 0.0f || fish.panic_timer > 0.0f) {
        return false;
    }
    if (ignore_depth_size_limit) return true;
    if (fish.wz < tuning::kTurnBackHalfMinZ) return false;
    const auto* asset = assets::AssetStore::GetInstance().Get(fish.asset_id);
    if (!asset) return false;
    return fish.wz >= MinFishTurnZ(fish, *asset);
}

/*
 * 函数名称：RealisticTank::TryStartFishTurn
 * 输入参数：fish，候选鱼；shark_head_on，鲨鱼是否从前方接近；for_food，是否为抢食触发的转身
 * 返回参数：无
 * 功能介绍：启动连续掉头（每次入屏最多翻转一次；非抢食时限制在后半缸且投影尺寸不超限）
 * 使用说明：普通鱼悬停结束、抢食或遇到迎面目标时调用
 */
void RealisticTank::TryStartFishTurn(Swimmer& fish, bool shark_head_on, bool for_food) const
{
    if (!CanFishTurnInView(fish, for_food)) return;
    const auto* asset = assets::AssetStore::GetInstance().Get(fish.asset_id);
    if (!asset) return;
    const float min_turn_z = MinFishTurnZ(fish, *asset);
    const auto p = Project3D(fish.wx, fish.wy, fish.wz);
    const float scale = p.scale * fish.base_scale;
    const float half_w = (asset->width + 3.0f) * scale * 0.5f;
    const float half_h = (asset->height + 4.0f) * scale * 0.5f;
    if (p.subpixel_x < half_w || p.subpixel_x >= width_ - half_w ||
        p.subpixel_y < half_h || p.subpixel_y >= height_ - half_h) return;

    const float size = std::clamp((asset->width * fish.base_scale - 20.0f) / 26.0f, 0.0f, 1.0f);
    fish.turn_duration = std::lerp(tuning::kTurnMinSec, tuning::kTurnMaxSec, size);
    fish.turn_timer = fish.turn_duration;
    fish.turned_in_view = true;
    fish.turn_cooldown = fish.turn_duration + RandF(2.4f, 5.0f);
    fish.turn_origin = fish.facing_right ? 1.0f : -1.0f;
    fish.turn_speed = std::max(std::fabs(fish.vx), kMinFishForwardSpeed);
    fish.turn_angle = 0.0f;
    fish.turn_entry_width = fish.yaw_squash;
    // Latch at turn entry so depth/LOD cannot swap art mid-turn.
    const float visible_width = asset->width * scale;
    fish.turn_use_views = visible_width >= 18.0f &&
        gfx::fish_turn_atlas::Find(static_cast<uint16_t>(fish.asset_id)) != nullptr;
    fish.turn_depth_velocity = fish.vz;
    if (for_food) {
        // 抢食转身优先向更深处划弧，避免前排鱼转身时贴近前壁，仅贴近后壁时略微前折。
        fish.turn_depth_direction = (fish.wz > 432.0f) ? -1.0f : 1.0f;
    } else {
        // 后半缸转身优先向更深处划弧，避免贴近中线时朝镜头前探变大；仅贴近后壁或深处躲避鲨鱼时略微前折。
        const bool room_forward = fish.wz > min_turn_z + 24.0f;
        fish.turn_depth_direction =
            (fish.wz > 432.0f || (shark_head_on && room_forward && fish.wz < shark_.wz)) ? -1.0f : 1.0f;
    }
}

/*
 * 函数名称：RealisticTank::UpdateFishTurn
 * 输入参数：fish，正在掉头的鱼；dt_sec，步长秒数
 * 返回参数：无
 * 功能介绍：平滑反转朝向和横向速度，同时走纵深弧线
 * 使用说明：在运动积分之前调用
 */
void RealisticTank::UpdateFishTurn(Swimmer& fish, float dt_sec) const
{
    fish.turn_timer = std::max(0.0f, fish.turn_timer - dt_sec);
    const float progress = 1.0f - fish.turn_timer / fish.turn_duration;
    const float eased = progress * progress * (3.0f - 2.0f * progress);
    fish.turn_angle = kFishTurnPi * std::lerp(progress, eased, 0.5f);
    const float arc_depth = std::clamp(gfx::FastSin(fish.turn_angle), 0.0f, 1.0f);
    fish.turn_side = fish.turn_timer > 0.0f
                         ? fish.turn_origin * gfx::FastSin(fish.turn_angle + kFishTurnPi * 0.5f)
                         : -fish.turn_origin;
    const bool facing_right = progress >= 0.5f ? fish.turn_origin < 0.0f : fish.turn_origin > 0.0f;
    if (fish.facing_right != facing_right)
    {
        fish.facing_right = facing_right;
        PickNewSwimmerTarget(fish);
    }
    // Same heading controls the center's arc and the pose. Give slow fish a
    // little thrust in the middle without changing their entry/exit x speed.
    const float arc_speed = std::lerp(fish.turn_speed,
        std::max(fish.turn_speed, fish.cruise_speed * 0.52f), arc_depth);
    fish.vx = fish.turn_side * arc_speed;
    if (fish.panic_timer <= 0.0f) {
        const float depth_speed = std::clamp(arc_speed * 0.78f, 7.0f, 30.0f);
        const float depth_bias = fish.turn_depth_velocity * (1.0f - progress) * (1.0f - arc_depth);
        fish.vz = depth_bias + fish.turn_depth_direction * depth_speed * arc_depth;
    }
}

/*
 * 函数名称：RealisticTank::UpdateFishPropulsion
 * 输入参数：fish，普通鱼；requested_speed，期望速度；dt_sec，步长秒数
 * 返回参数：无
 * 功能介绍：交替更新摆尾推力、阻力滑行和低速悬停
 * 使用说明：普通鱼巡航时调用，转向速度分量仍由目标方向和局部避让决定
 */
void RealisticTank::UpdateFishPropulsion(Swimmer& fish, float requested_speed, float dt_sec)
{
    const auto traits = GetSpeciesTraits(fish.asset_id);
    if (fish.cur_speed_mult < 0.4f)
    {
        fish.propulsion_speed += (requested_speed - fish.propulsion_speed) * std::min(1.0f, dt_sec * 5.0f);
        fish.propulsion_timer = 0.0f;
        fish.gliding = false;
        return;
    }

    fish.propulsion_timer -= dt_sec;
    const float min_speed = 0.70f * requested_speed;
    if (fish.propulsion_timer <= 0.0f || (fish.gliding && fish.propulsion_speed < min_speed))
    {
        if (fish.gliding || fish.propulsion_speed < min_speed)
        {
            fish.gliding = false;
            fish.propulsion_timer = std::clamp(RandF(1.0f, 2.6f) / traits.beat_hz, 0.45f, 1.8f);
        }
        else
        {
            fish.gliding = true;
            fish.propulsion_timer = std::clamp(
                (1.6f / traits.beat_hz) * traits.glide_ratio / (1.0f - traits.glide_ratio), 0.25f, 1.4f);
        }
    }
    if (fish.gliding)
    {
        fish.propulsion_speed *= std::exp(-1.2f * dt_sec);
    }
    else
    {
        fish.propulsion_speed = std::min(requested_speed * 1.25f,
                                         fish.propulsion_speed + requested_speed * 1.6f * dt_sec);
    }
}

void RealisticTank::UpdateFishPose(Swimmer& f, float dt_sec) {
    const float horizontal_sq = f.vx * f.vx + f.vz * f.vz;
    const bool fleeing = f.panic_timer > 0.0f || f.being_eaten;
    const bool hovering = !fleeing && f.cur_speed_mult < 0.4f;
    const float drive = fleeing ? 1.25f : (hovering || f.gliding ? 0.10f : 1.0f);
    const float pose_blend = std::min(1.0f, dt_sec * 6.0f);
    f.tail_drive += (drive - f.tail_drive) * pose_blend;
    constexpr float kTau = 6.2831853f;
    // 尾鳍水平收放(swish)为 wave_phase 的 2 倍频，严格限制有效频率 <= 3.2 Hz 避免 30 FPS 下高频抽搐。
    const float beat = GetSpeciesTraits(f.asset_id).beat_hz * (fleeing ? 1.35f : 1.0f);
    const float eff_beat = std::min(3.2f, beat * (0.45f + 0.55f * f.tail_drive));
    f.wave_phase += dt_sec * kTau * eff_beat;
    if (f.wave_phase >= kTau) f.wave_phase -= kTau;
    f.fin_amp += ((hovering ? 0.35f : 0.0f) - f.fin_amp) * pose_blend;
    if (f.fin_amp < 0.01f && !hovering) f.fin_amp = 0.0f;
    if (f.fin_amp > 0.0f)
    {
        f.fin_phase += dt_sec * kTau * 2.8f;
        if (f.fin_phase >= kTau) f.fin_phase -= kTau;
    }
    if (f.is_edible_fish) {
        const auto* rig = gfx::fish_pectoral_rigs::Find(static_cast<uint16_t>(f.asset_id));
        // Independent cadence: pectorals steer and hold position; the caudal
        // wave advances the fish. Tuck the fins at the start of a burst.
        const bool burst = fleeing || f.wake_in_burst ||
            (f.cur_speed_mult > 1.27f && std::fabs(f.vx) > f.cruise_speed * 0.88f);
        const bool turning = f.turn_timer > 0.0f;
        const bool slow = hovering || std::fabs(f.vx) < f.cruise_speed * 0.49f;
        const float amp = burst ? 0.035f : turning ? 0.62f :
                          slow ? 0.72f : f.gliding ? 0.36f : 0.24f;
        const float rate = burst ? 1.40f : turning ? 2.25f :
                          slow ? 2.65f : f.gliding ? 1.50f : 1.95f;
        f.pectoral_amp += (amp - f.pectoral_amp) * std::min(1.0f, dt_sec * (burst ? 12.0f : 7.5f));
        f.pectoral_phase += dt_sec * kTau * rate * (rig ? rig->rate : 1.0f);
        if (f.pectoral_phase >= kTau) f.pectoral_phase -= kTau;
    }
    // 近景/中景使用 2x L0、远景使用 1x L1；细水平条纹鱼种(皇后神仙/七彩神仙)优先启用 L0 避免 1x 糊纹。
    const float eff_scale = (kFocalLen / std::max(kNearZ, f.wz)) * f.base_scale;
    if (f.asset_id == assets::AssetId::kFishEmperorAngelfish ||
        f.asset_id == assets::AssetId::kFishDiscus) {
        f.use_hires = f.use_hires ? eff_scale >= 0.68f : eff_scale > 0.78f;
    } else {
        f.use_hires = UseHiResSprite(f.use_hires, eff_scale);
    }
    if (f.being_eaten) return;

    const float horizontal_speed = std::sqrt(horizontal_sq);
    const float cos_yaw = std::fabs(f.vx) / std::max(0.001f, horizontal_speed);
    const float target_width = 0.62f + 0.38f * cos_yaw;
    if (f.turn_timer > 0.0f) {
        const float side = std::fabs(f.turn_side);
        const float side_width = std::lerp(f.turn_entry_width, 1.0f, f.turn_angle / kFishTurnPi);
        f.yaw_squash = std::lerp(0.31f, side_width, side);
    }
    else f.yaw_squash += (target_width - f.yaw_squash) * std::min(1.0f, dt_sec * 4.0f);

    // 以鱼体真实三维垂向速度计算俯仰角，不再混入纵深透视偏移（避免 vz 切换导致顶部/底部鱼无故点头）。
    const float horiz_run = std::max({18.0f, std::fabs(f.vx), horizontal_speed * 0.85f});
    const float eff_vy = (f.seeking_food || fleeing)
                             ? f.vy
                             : std::copysign(std::max(0.0f, std::fabs(f.vy) - 2.0f), f.vy);
    const float vel_pitch = -eff_vy / horiz_run;
    float target_pitch = std::clamp(vel_pitch * (fleeing ? 0.68f : 0.50f),
                                    fleeing ? -0.44f : -0.28f,
                                    fleeing ? 0.44f : 0.28f);
    float pitch_blend = fleeing ? pose_blend : std::min(1.0f, dt_sec * 3.0f);
    if (f.turn_timer > 0.0f) {
        target_pitch *= std::fabs(f.turn_side);  // settle toward level at head/tail-on
    } else if (f.seeking_food) {
        target_pitch = std::clamp(f.food_aim_pitch * 0.55f + vel_pitch * 0.45f, -0.62f, 0.62f);
        pitch_blend = std::min(1.0f, dt_sec * 10.0f);
    } else if (hovering) {
        target_pitch = 0.0f;
    }
    f.pitch_slope += (target_pitch - f.pitch_slope) * pitch_blend;
}

// A wake belongs to the onset of propulsion, not to high cruising speed.
void RealisticTank::UpdateFishWake(Swimmer& f, float dt_sec, int& burst_budget) {
    const float speed = std::sqrt(f.vx * f.vx + f.vy * f.vy + f.vz * f.vz);
    const float accel = f.wake_previous_speed < 0.0f ? 0.0f :
                        (speed - f.wake_previous_speed) / std::max(0.008f, dt_sec);
    f.wake_previous_speed = speed;
    f.wake_cooldown = std::max(0.0f, f.wake_cooldown - dt_sec);
    const bool panicked = f.panic_timer > 0.0f;
    const bool panic_onset = panicked && !f.wake_was_panicked;
    f.wake_was_panicked = panicked;
    const bool actively_swimming = panicked || (!f.gliding && f.cur_speed_mult >= 0.4f);
    if (!actively_swimming || f.being_eaten || f.turn_timer > 0.0f) {
        f.wake_accel = 0.0f;
        f.wake_in_burst = false;
        return;
    }

    const float threshold = std::max(16.0f, f.cruise_speed * 1.12f);
    f.wake_accel += (std::clamp(accel, -2.0f * threshold, 3.0f * threshold) - f.wake_accel) *
                    std::min(1.0f, dt_sec * 14.0f);
    if (f.wake_accel < threshold * 0.46f) f.wake_in_burst = false;
    const bool sprint = panic_onset && accel >= threshold * 1.25f;
    const bool push = f.wake_accel >= threshold && accel >= threshold * 0.55f;
    if ((!sprint && !push) || speed < std::max(8.0f, f.cruise_speed * 0.76f)) return;
    if (f.wake_in_burst && !sprint) return;
    f.wake_in_burst = true;
    if (f.wake_cooldown > 0.0f || burst_budget <= 0) return;
    if (EmitFishWake(f, speed)) {
        f.wake_cooldown = tuning::kWakeCooldownSec;
        --burst_budget;
    }
}

bool RealisticTank::EmitFishWake(const Swimmer& f, float speed) {
    const auto* asset = assets::AssetStore::GetInstance().Get(f.asset_id);
    if (!asset || !asset->alpha) return false;
    const float side = f.facing_right ? 1.0f : -1.0f;
    const float inv_len = 1.0f / std::sqrt(1.0f + f.pitch_slope * f.pitch_slope);
    const float fx = side * inv_len;
    const float fy = -f.pitch_slope * inv_len;
    const float tail_dist = std::max(5.0f, asset->width * f.base_scale *
                             kSpriteProjectionScale * (0.49f + 0.03f * f.tail_drive));
    const float wx = f.wx - fx * tail_dist;
    const float wy = f.wy - fy * tail_dist;
    const float wz = std::clamp(f.wz - (f.vz / std::max(speed, 1.0f)) * tail_dist * 0.45f,
                                kNearZ, kFarZ);
    const auto tail = Project3D(wx, wy, wz);
    if (tail.sx < 1 || tail.sx >= width_ - 2 || tail.sy < 16 || tail.sy >= height_ - 2) return false;

    // Three short-lived particles, drifting backward and fanning out.
    const float backward = std::clamp(speed * 0.43f, 7.0f, 25.0f);
    const float wobble = gfx::FastSin(f.wave_phase) * 1.25f;
    int made = 0;
    for (auto& p : wake_particles_) {
        if (p.life > 0.0f) continue;
        const float fan = (static_cast<float>(made) - 1.0f);
        const float spread = fan * 8.0f + wobble;
        const float gap = 0.7f + 0.85f * made;
        const float lifetime = 0.24f + 0.042f * made;
        p = {wx - fx * gap - fy * fan, wy - fy * gap + fx * fan, wz,
             -fx * backward - fy * spread, -fy * backward + fx * spread,
             -0.18f * f.vz + fan * 3.5f, lifetime, lifetime, false};
        if (++made == 3) break;
    }
    if (made == 0) return false;

    // One occasional surface bubble, kept separate from mouth bubbles.
    // A private counter rather than RandF keeps fish motion unaffected.
    if (wy >= tuning::kWakeSurfaceMinY && wake_bubble_cooldown_ <= 0.0f &&
        (++wake_surface_pulses_ % 4u) == 0u) {
        for (auto& p : wake_particles_) {
            if (p.life > 0.0f) continue;
            p = {wx - fx * 2.0f, wy + 1.0f, wz, -fx * 4.5f, 20.0f, 0.0f,
                 0.40f, 0.40f, true};
            wake_bubble_cooldown_ = 0.85f;
            break;
        }
    }
    return true;
}

void RealisticTank::UpdateWakeParticles(float dt_sec) {
    wake_bubble_cooldown_ = std::max(0.0f, wake_bubble_cooldown_ - dt_sec);
    const float drag = std::max(0.0f, 1.0f - dt_sec * 3.8f);
    for (auto& p : wake_particles_) {
        if (p.life <= 0.0f) continue;
        p.life -= dt_sec;
        p.wx += p.vx * dt_sec;
        p.wy += p.vy * dt_sec;
        p.wz = std::clamp(p.wz + p.vz * dt_sec, kNearZ, kFarZ);
        p.vx *= drag;
        if (!p.bubble) p.vy *= drag;
        if (p.bubble && Project3D(p.wx, p.wy, p.wz).subpixel_y < 14.0f) p.life = 0.0f;
    }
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

float RealisticTank::BenthicScale(float wz) {
    return (kFocalLen / wz) * kSpriteProjectionScale * kBenthicSpriteScale;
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
    b.use_hires = BenthicScale(b.wz) > 1.05f;
    b.facing_right = (esp_random() & 1U) == 0;
    const float half_vis = (width_ * 0.5f) * (b.wz / kFocalLen);

    if (from_edge && kind != BenthicKind::kClam) {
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
            break;
        case BenthicKind::kStarfish:
            b.move_speed = RandF(0.8f, 1.6f);    // 海星极缓慢挪动
            b.max_life_sec = RandF(100.0f, 180.0f);
            b.action_timer = RandF(6.0f, 14.0f);
            b.resting = true;
            break;
    }

    b.tx = RandF(-half_vis * 0.78f, half_vis * 0.78f);
    if (kind == BenthicKind::kCrab) {
        b.tz = std::clamp(b.wz + RandF(-kCrabPatrolDepthRange, kCrabPatrolDepthRange), 210.0f, 405.0f);
        b.facing_right = b.tx >= b.wx;
    } else {
        b.tz = RandF(215.0f, 400.0f);
    }
    return true;
}

void RealisticTank::UpdateClam(Benthic& clam) {
    if (clam.action_timer <= 0.0f) {
        switch (clam.clam_phase) {
            case ClamPhase::kClosed:
                clam.clam_phase = ClamPhase::kOpening;
                clam.action_timer += kClamOpeningSec;
                break;
            case ClamPhase::kOpening: {
                clam.clam_phase = ClamPhase::kOpen;
                clam.action_timer += RandF(2.2f, 3.6f);
                const auto proj = Project3D(clam.wx, -80.0f, clam.wz);
                const float mouth_y = SandFloorScreenY(clam.wz) - 8.0f * BenthicScale(clam.wz);
                EmitBubble(proj.subpixel_x, mouth_y, 1);
                EmitBubble(proj.subpixel_x + 2.0f, mouth_y - 3.0f, 2);
                break;
            }
            case ClamPhase::kOpen:
                clam.clam_phase = ClamPhase::kClosing;
                clam.action_timer += kClamClosingSec;
                break;
            case ClamPhase::kClosing:
                clam.clam_phase = ClamPhase::kClosed;
                clam.action_timer += RandF(7.0f, 16.0f);
                break;
        }
    }

    float opening = 0.0f;
    switch (clam.clam_phase) {
        case ClamPhase::kClosed: break;
        case ClamPhase::kOpening: opening = 1.0f - clam.action_timer / kClamOpeningSec; break;
        case ClamPhase::kOpen: opening = 1.0f; break;
        case ClamPhase::kClosing: opening = clam.action_timer / kClamClosingSec; break;
    }
    opening = std::clamp(opening, 0.0f, 1.0f);
    const float eased = opening * opening * (3.0f - 2.0f * opening);
    clam.clam_frame = static_cast<uint8_t>(eased * kClamLastFrame + 0.5f);
}

void RealisticTank::StartCrabEscape(Benthic& crab, float dx, float duration) {
    if (crab.leaving) return;
    const float edge = (width_ * 0.5f) * (crab.wz / kFocalLen) + 24.0f;
    crab.tx = std::clamp(crab.wx + dx, -edge, edge);
    crab.tz = crab.wz;
    crab.resting = false;
    crab.crab_escape_timer = std::max(crab.crab_escape_timer, duration);
    crab.action_timer = crab.crab_escape_timer;
}

void RealisticTank::UpdateCrabMotion(Benthic& crab, float dt_sec) {
    const bool escaping = crab.crab_escape_timer > 0.0f;
    float target_vx = 0.0f;
    float target_vz = 0.0f;
    if (!crab.resting) {
        const float dx = crab.tx - crab.wx;
        const float dz = crab.tz - crab.wz;
        const float dist = std::sqrt(dx * dx + dz * dz);
        if (dist <= 3.0f) {
            if (crab.leaving) {
                crab.active = false;
                return;
            }
            crab.resting = true;
            crab.crab_escape_timer = 0.0f;
            crab.action_timer = RandF(2.5f, 6.0f);
        } else {
            const float speed = std::min(crab.move_speed * (escaping ? 1.85f : 1.0f), dist * 5.0f);
            target_vx = dx * (speed / dist);
            target_vz = dz * (speed / dist) * 0.45f;
        }
    }

    const float dvx = target_vx - crab.vx;
    const float dvz = target_vz - crab.vz;
    const float dv = std::sqrt(dvx * dvx + dvz * dvz);
    const float accel = escaping ? 180.0f : 95.0f;
    const float blend = dv > 0.0f ? std::min(1.0f, accel * dt_sec / dv) : 1.0f;
    crab.vx = (blend < 1.0f) ? crab.vx + dvx * blend : target_vx;
    crab.vz = (blend < 1.0f) ? crab.vz + dvz * blend : target_vz;

    const float old_z = crab.wz;
    const float step_x = crab.vx * dt_sec;
    crab.wx += step_x;
    crab.wz = std::clamp(old_z + crab.vz * dt_sec, 200.0f, 415.0f);
    crab.use_hires = UseHiResSprite(crab.use_hires, BenthicScale(crab.wz));
    if (std::fabs(crab.vx) > 1.0f) crab.facing_right = crab.vx > 0.0f;

    // 纵深移动在屏幕上的位移较小，横向支撑脚按沙面实际位移换帧。
    const float step_z = (crab.wz - old_z) * 0.28f;
    const float travel = std::sqrt(step_x * step_x + step_z * step_z);
    if (crab.vx == 0.0f && crab.vz == 0.0f) {
        crab.crab_gait_phase = 0.0f;
    } else {
        crab.crab_gait_phase += travel * (kCrabStepCount / kCrabStride);
        if (crab.crab_gait_phase >= kCrabStepCount) {
            crab.crab_gait_phase = std::fmod(crab.crab_gait_phase, static_cast<float>(kCrabStepCount));
        }
    }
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
        const bool is_crab = b.kind == BenthicKind::kCrab;
        if (is_crab) b.crab_escape_timer = std::max(0.0f, b.crab_escape_timer - dt_sec);

        const float half_vis = (width_ * 0.5f) * (b.wz / kFocalLen);

        // 到寿后螃蟹/海螺自然爬出沙床边缘，腾出位置给新刷的生物
        if (!b.leaving && b.life_sec > b.max_life_sec &&
            (b.kind == BenthicKind::kCrab || b.kind == BenthicKind::kConch) &&
            BenthicCount() > 5) {
            b.leaving = true;
            b.resting = false;
            b.crab_escape_timer = 0.0f;
            b.tx = (b.wx >= 0.0f) ? (half_vis + 48.0f) : (-half_vis - 48.0f);
            b.tz = b.wz;
        }

        if (b.kind == BenthicKind::kClam) {
            UpdateClam(b);
            continue;
        }

        // 螃蟹若感知到大白鲨贴底掠过或其地面阴影覆盖过来，机警横向快跑躲开（鲨鱼不吃螃蟹）
        if (is_crab && !b.leaving && shark_.state != SharkState::kHidden) {
            const float dx = b.wx - shark_.wx;
            const float dz = b.wz - shark_.wz;
            bool threatened = (shark_.wy < -12.0f && dx * dx + dz * dz < 120.0f * 120.0f);
            if (!threatened) {
                const auto crab_p = Project3D(b.wx, -80.0f, b.wz);
                const int crab_sy = SandFloorScreenY(b.wz);
                const auto shark_p = Project3D(shark_.wx, shark_.wy, shark_.wz);
                const int shark_sy = SandFloorScreenY(shark_.wz);
                const float alt = std::clamp((shark_.wy + 72.0f) / 145.0f, 0.0f, 1.0f);
                const float srx = std::max(10.0f, 44.0f * shark_.sprite_scale * (1.0f + alt * 0.25f)) + 20.0f;
                const float sry = std::max(4.0f, 9.0f * shark_.sprite_scale * (1.0f + alt * 0.20f)) + 12.0f;
                const float nx = (static_cast<float>(crab_p.sx - shark_p.sx)) / srx;
                const float ny = (static_cast<float>(crab_sy - shark_sy)) / sry;
                threatened = (nx * nx + ny * ny) < 1.0f;
            }
            if (threatened) {
                StartCrabEscape(b, dx >= 0.0f ? 95.0f : -95.0f, 1.6f);
            }
        }

        if (!b.leaving && b.action_timer <= 0.0f) {
            b.resting = !b.resting;
            if (b.resting) {
                b.action_timer = is_crab ? RandF(1.6f, 4.2f) : RandF(4.0f, 10.0f);
                if (!is_crab) {
                    b.vx *= 0.2f;
                    b.vz *= 0.2f;
                }
            } else {
                b.action_timer = is_crab ? RandF(2.0f, 4.5f) : RandF(6.0f, 14.0f);
                b.tz = is_crab
                    ? std::clamp(b.wz + RandF(-kCrabPatrolDepthRange, kCrabPatrolDepthRange), 210.0f, 405.0f)
                    : RandF(210.0f, 405.0f);
                const float hv = (width_ * 0.5f) * (b.tz / kFocalLen);
                b.tx = RandF(-hv * 0.78f, hv * 0.78f);
            }
        }

        if (is_crab) {
            UpdateCrabMotion(b, dt_sec);
            continue;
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

void RealisticTank::BuildBubbleSprites() {
    // 4x4 超采样程序生成 r=1..4 抗锯齿气泡精灵（带通透内腔、冰蓝边缘与左上高光）。
    for (int level = 0; level < 4; ++level) {
        const int r = level + 1;
        const int sz = r * 2 + 1;
        auto& sp = bubble_sprites_[level];
        sp.size = sz;
        const float half = static_cast<float>(r);
        const float hi_x = -0.35f * half;
        const float hi_y = -0.35f * half;
        const float hi_r = std::max(0.42f, 0.34f * half);
        for (int py = 0; py < sz; ++py) {
            for (int px = 0; px < sz; ++px) {
                float sum_a = 0.0f, sum_r = 0.0f, sum_g = 0.0f, sum_b = 0.0f;
                for (int sy = 0; sy < 4; ++sy) {
                    const float dy = (py + (sy + 0.5f) * 0.25f) - (half + 0.5f);
                    for (int sx = 0; sx < 4; ++sx) {
                        const float dx = (px + (sx + 0.5f) * 0.25f) - (half + 0.5f);
                        const float dist = std::sqrt(dx * dx + dy * dy);
                        const float rn = dist / (half + 0.15f);
                        if (rn > 1.05f) continue;

                        const float edge_aa = std::clamp((1.05f - rn) / 0.22f, 0.0f, 1.0f);
                        const float rim = std::clamp((rn - 0.55f) / 0.40f, 0.0f, 1.0f);
                        float a = (0.12f + 0.54f * rim * rim) * edge_aa;
                        float cr = 175.0f + 35.0f * rim;
                        float cg = 232.0f + 18.0f * rim;
                        float cb = 255.0f;

                        const float hdx = dx - hi_x;
                        const float hdy = dy - hi_y;
                        const float hd = std::sqrt(hdx * hdx + hdy * hdy) / hi_r;
                        if (hd < 1.0f) {
                            const float h = (1.0f - hd) * (1.0f - hd);
                            a = std::min(0.95f, a + 0.78f * h);
                            cr = cr + (255.0f - cr) * h;
                            cg = cg + (255.0f - cg) * h;
                            cb = 255.0f;
                        }
                        sum_a += a;
                        sum_r += cr * a;
                        sum_g += cg * a;
                        sum_b += cb * a;
                    }
                }
                const int idx = py * sz + px;
                const float avg_a = sum_a * (1.0f / 16.0f);
                if (avg_a < 0.02f) {
                    sp.rgb[idx] = 0;
                    sp.alpha[idx] = 0;
                } else {
                    const uint8_t ur = static_cast<uint8_t>(std::clamp(sum_r / sum_a, 0.0f, 255.0f));
                    const uint8_t ug = static_cast<uint8_t>(std::clamp(sum_g / sum_a, 0.0f, 255.0f));
                    const uint8_t ub = static_cast<uint8_t>(std::clamp(sum_b / sum_a, 0.0f, 255.0f));
                    sp.rgb[idx] = gfx::Rgb565(ur, ug, ub);
                    sp.alpha[idx] = static_cast<uint8_t>(std::clamp(avg_a * 255.0f, 0.0f, 255.0f));
                }
            }
        }
    }
}

void RealisticTank::EmitBubble(float x, float y, int radius) {
    for (int i = 16; i < kMaxBubbles; ++i) {
        if (!bubbles_[i].active) {
            bubbles_[i] = {true, x, y, y, RandF(22.0f, 42.0f), RandF(0.0f, 6.28f),
                           static_cast<float>(std::clamp(radius, 1, 3)), false};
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

void RealisticTank::TriggerBiteShockwave(float bx, float by, float bz) {
    // 鲨鱼张口吃鱼瞬间，周围一大片小鱼受惊爆发四散逃离一段距离！
    constexpr float kShockRadius = 195.0f;
    int startled = 0;
    for (auto& f : swimmers_) {
        if (!f.active || !f.is_edible_fish || f.being_eaten) continue;
        const float dx = f.wx - bx;
        const float dy = f.wy - by;
        const float dz = f.wz - bz;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= kShockRadius * kShockRadius) continue;

        const float dist = std::sqrt(d2) + 1.0f;
        const float proximity = 1.0f - (dist / kShockRadius);  // 越近逃得越猛！
        const float burst_spd = 138.0f + proximity * 78.0f;    // 138 ~ 216 爆发逃窜速度

        // 若正好重叠则随机选逃跑方向，否则沿远离咬合点的 3D 射线猛窜
        float nx = dx / dist;
        float ny = dy / dist;
        float nz = dz / dist;
        if (dist < 8.0f) {
            nx = (esp_random() & 1U) ? 0.85f : -0.85f;
            ny = RandF(-0.35f, 0.45f);
            nz = RandF(-0.35f, 0.35f);
        }
        // 给横向逃逸加权，视觉上“哗啦一下四散逃开一大段距离”更明显
        nx = (nx >= 0.0f) ? std::max(0.45f, nx) : std::min(-0.45f, nx);
        const float nlen = std::sqrt(nx * nx + ny * ny + nz * nz) + 0.001f;

        f.vx = (nx / nlen) * burst_spd;
        f.vy = (ny / nlen) * (burst_spd * 0.65f);
        f.vz = std::clamp((nz / nlen) * (burst_spd * 0.32f), -42.0f, 42.0f);
        StartSharkPanic(f, RandF(1.35f, 2.25f), 0);
        f.cur_speed_mult = 1.0f;

        // 在现有朝向的前方选择较远的漫游目标。
        const float direction = f.facing_right ? 1.0f : -1.0f;
        f.tx = f.wx + direction * (std::fabs(nx) / nlen) * RandF(140.0f, 230.0f);
        f.ty = std::clamp(f.wy + (ny / nlen) * 80.0f, -52.0f, 74.0f);
        f.tz = std::clamp(f.wz + (nz / nlen) * 90.0f, 195.0f, 455.0f);
        f.wander_timer = RandF(2.5f, 5.0f);

        // 受惊小鱼吐一颗惊慌气泡
        if (startled < 6) {
            const auto proj = Project3D(f.wx, f.wy, f.wz);
            if (proj.sx > 8 && proj.sx < width_ - 8) {
                EmitBubble(static_cast<float>(proj.sx), static_cast<float>(proj.sy), 1);
            }
        }
        ++startled;
    }

    // 沙滩上附近的螃蟹也会吓得横向快跑躲避
    for (auto& b : benthic_) {
        if (!b.active || b.kind != BenthicKind::kCrab) continue;
        const float dx = b.wx - bx;
        const float dz = b.wz - bz;
        if (dx * dx + dz * dz < 160.0f * 160.0f) {
            StartCrabEscape(b, dx >= 0.0f ? 110.0f : -110.0f, 2.0f);
        }
    }
    ESP_LOGI(kTag, "Bite shockwave startled %d nearby fish!", startled);
}

/*
 * 函数名称：RealisticTank::SharkMouthPosition
 * 输入参数：无
 * 返回参数：嘴部世界坐标
 * 功能介绍：将精灵的嘴部位置转换到当前的世界尺寸
 * 使用说明：在更新投影尺寸之后调用
 */
RealisticTank::WorldPoint RealisticTank::SharkMouthPosition() const
{
    const float scale = shark_.sprite_scale * (shark_.wz / kFocalLen);
    return {shark_.wx + shark_.turn_side * 41.0f * scale,
            shark_.wy - 3.0f * scale, shark_.wz};
}

/*
 * 函数名称：RealisticTank::FindSharkTarget
 * 输入参数：mouth，嘴部世界坐标
 * 返回参数：最佳可食用鱼的下标，找不到时返回 -1
 * 功能介绍：在视锥内按接近程度和落单情况选择目标
 * 使用说明：仅巡游阶段调用
 */
int RealisticTank::FindSharkTarget(const WorldPoint& mouth) const
{
    int target = -1;
    float best = 0.0f;
    for (int i = 0; i < kMaxSwimmers; ++i)
    {
        const auto& f = swimmers_[i];
        if (!f.active || !f.is_edible_fish || f.being_eaten || f.leaving) continue;
        const float dx = (f.wx - mouth.x) * shark_.turn_side;
        const float dy = f.wy - mouth.y;
        const float dz = f.wz - mouth.z;
        const float cone = dx * 0.7002f;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (dx <= 0.0f || d2 > 140.0f * 140.0f || std::fabs(dz) > 22.0f ||
            dy * dy + dz * dz > cone * cone) continue;
        const auto p = Project3D(f.wx, f.wy, f.wz);
        if (p.sx < 4 || p.sx >= width_ - 4 || p.sy < 4 || p.sy >= height_ - 4) continue;

        unsigned peers = 0;
        for (int j = 0; j < kMaxSwimmers && peers < 2; ++j)
        {
            const auto& other = swimmers_[j];
            if (j == i || !other.active || other.being_eaten || other.asset_id != f.asset_id) continue;
            const float x = other.wx - f.wx;
            const float y = other.wy - f.wy;
            const float z = other.wz - f.wz;
            peers += x * x + y * y + z * z < 40.0f * 40.0f;
        }
        const float score = 1.0f / std::max(1.0f, std::sqrt(d2)) + (peers < 2 ? 0.5f : 0.0f);
        if (score > best)
        {
            best = score;
            target = i;
        }
    }
    return target;
}

/*
 * 函数名称：RealisticTank::SetSharkState
 * 输入参数：state，目标状态；distance，当前目标距离
 * 返回参数：无
 * 功能介绍：切换鲨鱼阶段并记录串口事件
 * 使用说明：阶段转换时调用，会重新开始阶段计时
 */
void RealisticTank::SetSharkState(SharkState state, float distance)
{
    static constexpr const char* kStateNames[] = {
        "Hidden", "Entering", "Cruising", "Stalking", "Lunging",
        "Biting", "Shaking", "Missed", "Sated", "Leaving",
    };
    shark_.state = state;
    shark_.state_timer = 0.0f;
    ESP_LOGI(kTag, "SHARK state=%s target=#%d dist=%.0f z=%.0f scale=%.2f speed=%.0f hunger=%.2f",
             kStateNames[static_cast<unsigned>(state)], shark_.prey_idx,
             distance, shark_.wz, shark_.sprite_scale, shark_.speed, shark_.hunger);
}

/*
 * 函数名称：RealisticTank::SharkCooldown
 * 输入参数：无
 * 返回参数：由饥饿度和扰动决定的冷却秒数
 * 功能介绍：饥饿程度越高，越早开始下一趟巡游
 * 使用说明：切缸、初始化或鲨鱼出场结束时调用
 */
float RealisticTank::SharkCooldown() const
{
    return std::max(2.0f, std::lerp(30.0f, 5.0f, shark_.hunger) + RandF(-3.0f, 3.0f));
}

/*
 * 函数名称：RealisticTank::StartSharkRaid
 * 输入参数：无
 * 返回参数：无
 * 功能介绍：在随机景深平面侧向入场，并在整趟出场期间固定 Z 轴深度与体型
 * 使用说明：海水缸中鲨鱼隐藏时调用
 */
void RealisticTank::StartSharkRaid()
{
    const float hunger = shark_.hunger;
    shark_ = {};
    shark_.hunger = hunger;
    const uint32_t entry_roll = esp_random() % 100;
    shark_.approach_from_depth = false;
    shark_.facing_right = (esp_random() & 1U) == 0;
    shark_.turn_side = shark_.facing_right ? 1.0f : -1.0f;
    shark_.wave_phase = RandF(0.0f, 6.2831853f);
    // 15% 概率走贴底巡游路线，让螃蟹躲避行为可被清晰观察到。
    shark_.route_y = ((esp_random() % 100) < 15) ? RandF(-40.0f, -25.0f) : RandF(-16.0f, 44.0f);
    shark_.wy = shark_.route_y;
    shark_.route_z = entry_roll < 30 ? RandF(206.0f, 235.0f)
        : (entry_roll >= 80 ? RandF(385.0f, 430.0f) : RandF(260.0f, 340.0f));
    shark_.wz = shark_.route_z;
    shark_.vz = 0.0f;
    shark_.sprite_scale = std::clamp(Project3D(0.0f, shark_.wy, shark_.wz).scale * 1.10f,
                                     0.52f, 1.56f);
    shark_.use_hires = shark_.sprite_scale > 0.98f;
    const float margin = shark_.sprite_scale * kSharkSpriteHalfWidth + 12.0f;
    const float start_x = (width_ * 0.5f + margin) * (shark_.wz / kFocalLen);
    shark_.wx = -shark_.turn_side * start_x;
    shark_.vx = shark_.turn_side * shark_.speed;
    SetSharkState(SharkState::kEntering);
}

void RealisticTank::TriggerSharkOrSpawn() {
    if (biome_ == BiomeMode::kMarineReef && shark_.state == SharkState::kHidden) {
        StartSharkRaid();
    } else if (SpawnEdibleFish(PickEdibleFishAsset(), FishSpawn::kFromEdge)) {
        ESP_LOGI(kTag, "Manual spawn edible fish -> %d/%d", EdibleFishCount(), kMaxEdibleFish);
    }
}

void RealisticTank::EmitFoodNibble(float x, float y, uint16_t color) {
    EmitBubble(x, y - 2.0f, 1);
    int emitted = 0;
    for (auto& p : flashes_) {
        if (!p.active) {
            const float ang = RandF(0.0f, 6.283f);
            const float spd = RandF(10.0f, 32.0f);
            p = {true, x, y, std::cosf(ang) * spd, std::sinf(ang) * spd,
                 RandF(0.20f, 0.40f), 0.40f, color};
            if (++emitted >= 3) break;
        }
    }
}

void RealisticTank::DropFoodAt(int screen_x, int screen_y) {
    static constexpr uint16_t kPelletColors[] = {
        gfx::Rgb565(235, 174, 74),
        gfx::Rgb565(248, 202, 102),
        gfx::Rgb565(204, 138, 56),
    };
    const int count = 7;
    const float base_z = RandF(232.0f, 298.0f);
    for (int k = 0; k < count; ++k) {
        int slot = -1;
        float oldest_age = -1.0f;
        int oldest_idx = 0;
        for (int i = 0; i < kMaxFoodPellets; ++i) {
            if (!food_[i].active) { slot = i; break; }
            if (food_[i].age > oldest_age) {
                oldest_age = food_[i].age;
                oldest_idx = i;
            }
        }
        if (slot < 0) slot = oldest_idx;

        const float wz = std::clamp(base_z + RandF(-28.0f, 28.0f), 200.0f, 360.0f);
        const float px = static_cast<float>(screen_x) + RandF(-14.0f, 14.0f);
        const float py = static_cast<float>(screen_y) + RandF(-8.0f, 8.0f);
        const float wx = (px - width_ * 0.5f) * (wz / kFocalLen);
        const float wy = std::clamp((112.0f - py) * (wz / kFocalLen), -58.0f, 76.0f);
        food_[slot] = {
            true,
            wx,
            wy,
            wz,
            RandF(-14.0f, 14.0f),
            RandF(-8.0f, -2.0f),
            RandF(0.0f, 6.2831853f),
            0.0f,
            false,
            kPelletColors[esp_random() % 3],
        };
    }
    EmitBubble(static_cast<float>(screen_x) + RandF(-4.0f, 4.0f), static_cast<float>(screen_y), 1);
    EmitBubble(static_cast<float>(screen_x) + RandF(-6.0f, 6.0f), static_cast<float>(screen_y + 2), 2);
}

void RealisticTank::UpdateFood(float dt_sec) {
    const float drag = std::exp(-2.8f * dt_sec);
    const float sink_blend = std::min(1.0f, dt_sec * 3.0f);
    for (auto& p : food_) {
        if (!p.active) continue;
        p.age += dt_sec;
        if (p.age > 16.0f) {
            p.active = false;
            continue;
        }
        if (!p.on_sand) {
            p.vx *= drag;
            p.vy += (-13.0f - p.vy) * sink_blend;
            p.wx += (p.vx + gfx::FastSin(elapsed_sec_ * 2.4f + p.phase) * 4.0f) * dt_sec;
            p.wy += p.vy * dt_sec;
            if (p.wy <= -68.0f) {
                p.wy = -68.0f;
                p.vx = 0.0f;
                p.vy = 0.0f;
                p.on_sand = true;
            }
        }
    }
}

void RealisticTank::OnTouch(int x, int y) {
    ripple_ = {true, x, y, 4.0f};
    DropFoodAt(x, y);

    // 投食后让附近鱼群从悬停/巡航迅速响应，错落掉头聚集抢食（若正在躲避鲨鱼则优先逃命）。
    for (auto& f : swimmers_) {
        if (!f.active || f.being_eaten || f.is_jelly || f.leaving) continue;
        if (f.panic_timer > 0.0f || f.shark_alert > 0.55f) continue;
        if (f.cur_speed_mult < 1.15f) {
            f.cur_speed_mult = RandF(1.20f, 1.48f);
            f.mood_timer = RandF(2.5f, 4.5f);
        }
        if (f.is_edible_fish && f.turn_timer <= 0.0f) {
            f.turn_cooldown = std::min(f.turn_cooldown, RandF(0.05f, 0.38f));
        }
    }

    // 螃蟹也会朝投食落点方向慢悠悠聚拢捡食。
    const float food_wx = (static_cast<float>(x) - width_ * 0.5f) * (270.0f / kFocalLen);
    for (auto& b : benthic_) {
        if (!b.active || b.kind != BenthicKind::kCrab) continue;
        if (b.leaving || b.crab_escape_timer > 0.0f) continue;
        if (std::fabs(b.wx - food_wx) < 120.0f) {
            b.resting = false;
            b.tx = std::clamp(food_wx + RandF(-24.0f, 24.0f), -130.0f, 130.0f);
            b.tz = b.wz;
            b.action_timer = RandF(3.0f, 5.5f);
        }
    }
    ESP_LOGD(kTag, "Fed pellets at (%d,%d)", x, y);
}

/*
 * 函数名称：RealisticTank::MissSharkAttack
 * 输入参数：distance，冲刺结束时目标距离
 * 返回参数：无
 * 功能介绍：减速并让猎物沿高度方向闪避
 * 使用说明：冲刺未咬中或成功率判定失败时调用
 */
void RealisticTank::MissSharkAttack(float distance)
{
    ++shark_.misses;
    if (shark_.prey_idx >= 0)
    {
        auto& prey = swimmers_[shark_.prey_idx];
        if (prey.active)
        {
            StartSharkPanic(prey, 1.5f, 0);
            const bool flee_up = prey.wy < 55.0f && (prey.wy >= shark_.wy || prey.wy < -35.0f);
            prey.vy = flee_up ? 160.0f : -160.0f;
        }
    }
    SetSharkState(SharkState::kMissed, distance);
    shark_.prey_idx = -1;
}

/*
 * 函数名称：RealisticTank::UpdateShark
 * 输入参数：dt_sec，模拟时间步长（秒）
 * 返回参数：无
 * 功能介绍：更新鲨鱼入场、追踪、冲刺、咬合、甩头和退场
 * 使用说明：仅海水缸使用，每趟至多吃一条鱼、扑空两次
 */
void RealisticTank::UpdateShark(float dt_sec)
{
    auto& s = shark_;
    if (s.state == SharkState::kHidden)
    {
        s.hunger = std::min(1.0f, s.hunger + dt_sec / 40.0f);
        s.cooldown_sec -= dt_sec;
        if (s.cooldown_sec <= 0.0f) StartSharkRaid();
        return;
    }

    s.state_timer += dt_sec;
    s.route_timer += dt_sec;
    const auto previous_mouth = SharkMouthPosition();
    const float cruise_t = 0.5f + 0.5f * gfx::FastSin(s.route_timer * 0.9f);
    s.target_speed = std::lerp(tuning::kSharkCruiseMin, tuning::kSharkCruiseMax, cruise_t);
    float desired_vy = (s.route_y + gfx::FastSin(s.route_timer * 0.5f) * 12.0f - s.wy) * 1.3f;
    auto* prey = s.prey_idx >= 0 ? &swimmers_[s.prey_idx] : nullptr;
    if (prey && !prey->active) prey = nullptr;
    if (prey && (s.state == SharkState::kStalking || s.state == SharkState::kLunging))
    {
        desired_vy = std::clamp((prey->wy - previous_mouth.y) * 2.3f, -45.0f, 45.0f);
    }
    if (s.state == SharkState::kLunging) s.target_speed = tuning::kSharkLungeSpeed;
    if (s.state == SharkState::kBiting || s.state == SharkState::kShaking ||
        s.state == SharkState::kSated || s.state == SharkState::kLeaving) s.target_speed = 55.0f;
    if (s.state == SharkState::kMissed) s.target_speed = 50.0f;
    const float accel = (s.state == SharkState::kLunging ? 400.0f : 175.0f) * dt_sec;
    s.speed += std::clamp(s.target_speed - s.speed, -accel, accel);
    s.vx = s.turn_side * s.speed;
    s.vy += std::clamp(desired_vy - s.vy, -40.0f * dt_sec, 40.0f * dt_sec);
    // 鲨鱼入场后严格锁定 Z 轴，避免屏内游动或追猎时出现体型忽大忽小。
    s.vz = 0.0f;
    s.wx += s.vx * dt_sec;
    s.wy = std::clamp(s.wy + s.vy * dt_sec, -52.0f, 68.0f);
    s.wz = s.route_z;
    s.pitch = std::clamp(-s.vy / s.speed * 0.3f, -0.12f, 0.12f);
    if (s.state == SharkState::kShaking)
    {
        // 用起止归零的阻尼包络做 1.5 次沉稳低幅甩头，避免 7.5 Hz 高频全身抽搐。
        const float p = std::clamp(s.state_timer / 0.55f, 0.0f, 1.0f);
        const float env = gfx::FastSin(p * 3.1415927f) * (1.0f - 0.35f * p);
        s.pitch += 0.032f * env * gfx::FastSin(p * (1.5f * 6.2831853f));
    }
    const float beat_hz = 0.78f + 0.65f * std::clamp((s.speed - 55.0f) / 135.0f, 0.0f, 1.0f);
    s.wave_phase += dt_sec * 6.2831853f * beat_hz;
    if (s.wave_phase >= 6.2831853f) s.wave_phase -= 6.2831853f;

    const auto mouth = SharkMouthPosition();
    const auto screen_mouth = Project3D(mouth.x, mouth.y, mouth.z);
    const bool mouth_visible = screen_mouth.sx >= 6 && screen_mouth.sx < width_ - 6;
    const float world_scale = s.sprite_scale * (s.wz / kFocalLen);
    const float exit_x = width_ * 0.5f * (s.wz / kFocalLen) + (kSharkSpriteHalfWidth + 2.0f) * world_scale;
    if (s.wx * s.turn_side >= exit_x && s.state != SharkState::kBiting && s.state != SharkState::kShaking)
    {
        s.prey_idx = -1;
        s.cooldown_sec = SharkCooldown();
        SetSharkState(SharkState::kHidden);
        return;
    }

    const float dx = prey ? prey->wx - mouth.x : 0.0f;
    const float dy = prey ? prey->wy - mouth.y : 0.0f;
    const float dz = prey ? prey->wz - mouth.z : 0.0f;
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    switch (s.state)
    {
        case SharkState::kEntering:
            if (mouth_visible)
                SetSharkState(SharkState::kCruising);
            break;
        case SharkState::kCruising:
            if (mouth_visible && s.state_timer > 0.45f)
            {
                s.prey_idx = FindSharkTarget(mouth);
                if (s.prey_idx >= 0)
                {
                    const auto& target = swimmers_[s.prey_idx];
                    const float x = target.wx - mouth.x;
                    const float y = target.wy - mouth.y;
                    const float z = target.wz - mouth.z;
                    SetSharkState(SharkState::kStalking, std::sqrt(x * x + y * y + z * z));
                }
            }
            break;
        case SharkState::kStalking:
            if (!prey || distance > 180.0f || dx * s.turn_side < -25.0f || std::fabs(dz) > 30.0f)
            {
                s.prey_idx = -1;
                SetSharkState(SharkState::kCruising, distance);
            }
            else if (distance < 60.0f)
            {
                SetSharkState(SharkState::kLunging, distance);
            }
            break;
        case SharkState::kLunging:
        {
            s.jaw_open = std::min(1.0f, s.state_timer / 0.2f);
            const float x = previous_mouth.x - mouth.x;
            const float y = previous_mouth.y - mouth.y;
            const float z = previous_mouth.z - mouth.z;
            const float t = std::clamp((dx * x + dy * y + dz * z) /
                                      (x * x + y * y + z * z + 0.001f), 0.0f, 1.0f);
            const float mx = dx - t * x, my = dy - t * y, mz = dz - t * z;
            const float swept_sq = mx * mx + my * my + (mz * 0.8f) * (mz * 0.8f);
            if (prey && mouth_visible && swept_sq < 22.0f * 22.0f)
            {
                if (RandF(0.0f, 1.0f) < tuning::kSharkBaseSuccess + s.hunger * 0.3f)
                {
                    prey->being_eaten = true;
                    prey->wz = std::max(prey->wz, s.wz + 0.5f);
                    s.jaw_open = 1.0f;
                    SetSharkState(SharkState::kBiting, std::sqrt(swept_sq));
                }
                else
                {
                    MissSharkAttack(std::sqrt(swept_sq));
                }
            }
            else if (!prey || s.state_timer >= 0.50f)
            {
                MissSharkAttack(distance);
            }
            break;
        }
        case SharkState::kBiting:
            if (prey && s.state_timer < 0.12f)
            {
                const float pull = std::min(1.0f, dt_sec * 24.0f);
                prey->wx += (mouth.x - prey->wx) * pull;
                prey->wy += (mouth.y - prey->wy) * pull;
                prey->wz += ((mouth.z + 0.5f) - prey->wz) * pull;
                // 保持猎物深度严格略大于鲨鱼，防止 Z 排序把猎物画在鲨鱼脸上。
                prey->wz = std::max(prey->wz, s.wz + 0.5f);
                prey->base_scale = std::max(0.30f, prey->base_scale * (1.0f - dt_sec * 4.8f));
            }
            else
            {
                if (prey)
                {
                    prey->active = false;
                    prey->being_eaten = false;
                    EmitBiteBurst(screen_mouth.subpixel_x, screen_mouth.subpixel_y);
                    TriggerBiteShockwave(mouth.x, mouth.y, mouth.z);
                    ESP_LOGI(kTag, "CHOMP! Remaining edible fish=%d", EdibleFishCount());
                }
                s.prey_idx = -1;
                SetSharkState(SharkState::kShaking);
            }
            break;
        case SharkState::kShaking:
            s.jaw_open = std::max(0.0f, 1.0f - s.state_timer / 0.35f);
            if (s.state_timer >= 0.55f)
            {
                s.hunger = std::max(0.0f, s.hunger - 0.6f);
                SetSharkState(SharkState::kSated);
            }
            break;
        case SharkState::kMissed:
            s.jaw_open = std::max(0.0f, s.jaw_open - dt_sec * 6.0f);
            if (s.state_timer >= 0.6f)
                SetSharkState(s.misses >= 2 ? SharkState::kLeaving : SharkState::kCruising);
            break;
        case SharkState::kHidden:
        case SharkState::kSated:
        case SharkState::kLeaving:
            break;
    }
}

void RealisticTank::StartWhalePass() {
    const bool from_left = (esp_random() & 1U) == 0;
    whale_pair_.active = true;
    whale_pair_.facing_right = from_left;
    whale_pair_.mom_wz = RandF(365.0f, 415.0f);
    whale_pair_.mom_wy = RandF(18.0f, 42.0f);
    whale_pair_.mom_speed = RandF(24.0f, 32.0f);
    whale_pair_.mom_wave = 0.0f;
    whale_pair_.calf_wave = 1.6f;
    whale_pair_.phase = RandF(0.0f, 6.28f);

    const float half_vis = (width_ * 0.5f) * (whale_pair_.mom_wz / kFocalLen);
    whale_pair_.mom_wx = from_left ? (-half_vis - 210.0f) : (half_vis + 210.0f);

    const float trail_dx = from_left ? -78.0f : 78.0f;
    whale_pair_.calf_wx = whale_pair_.mom_wx + trail_dx;
    whale_pair_.calf_wy = whale_pair_.mom_wy - 22.0f;
    whale_pair_.calf_wz = whale_pair_.mom_wz - 34.0f;

    ESP_LOGI(kTag, "WHALE SHARK MOTHER & CALF gliding across from %s (wz=%.0f)!",
             from_left ? "LEFT" : "RIGHT", whale_pair_.mom_wz);
}

void RealisticTank::UpdateWhalePair(float dt_sec) {
    if (!kEnableWhalePair) {
        whale_pair_.active = false;
        return;
    }
    if (!whale_pair_.active) {
        whale_pair_.cooldown_sec -= dt_sec;
        if (whale_pair_.cooldown_sec <= 0.0f && shark_.state == SharkState::kHidden) {
            StartWhalePass();
        }
        return;
    }

    whale_pair_.phase += dt_sec;
    whale_pair_.mom_wave += dt_sec * 2.5f;
    whale_pair_.calf_wave += dt_sec * 4.2f;

    const float dir = whale_pair_.facing_right ? 1.0f : -1.0f;
    whale_pair_.mom_wx += dir * whale_pair_.mom_speed * dt_sec;
    // 舒缓的上下起伏弧线 + 远近 3D 缓弧（经过中央时略微游近镜头，更有立体巡游感）
    const float mom_vy = std::sinf(whale_pair_.phase * 0.65f) * 8.5f;
    whale_pair_.mom_wy = std::clamp(whale_pair_.mom_wy + mom_vy * dt_sec, 6.0f, 56.0f);
    const float mom_vz = std::cosf(whale_pair_.phase * 0.35f) * 10.0f;
    whale_pair_.mom_wz = std::clamp(whale_pair_.mom_wz + mom_vz * dt_sec, 310.0f, 435.0f);

    const float target_calf_x = whale_pair_.mom_wx - dir * (74.0f + std::sinf(whale_pair_.phase * 0.85f) * 14.0f);
    const float target_calf_y = whale_pair_.mom_wy - 20.0f + std::cosf(whale_pair_.phase * 1.05f) * 9.0f;
    const float target_calf_z = whale_pair_.mom_wz - 32.0f + std::sinf(whale_pair_.phase * 0.65f) * 12.0f;
    const float follow = std::min(1.0f, dt_sec * 2.1f);
    whale_pair_.calf_wx += (target_calf_x - whale_pair_.calf_wx) * follow;
    whale_pair_.calf_wy += (target_calf_y - whale_pair_.calf_wy) * follow;
    whale_pair_.calf_wz += (target_calf_z - whale_pair_.calf_wz) * follow;

    // 仅当母子双双彻底游出屏幕外才结束本次巡游
    const auto mp = Project3D(whale_pair_.mom_wx, whale_pair_.mom_wy, whale_pair_.mom_wz);
    const auto cp = Project3D(whale_pair_.calf_wx, whale_pair_.calf_wy, whale_pair_.calf_wz);
    if ((whale_pair_.facing_right && mp.sx > width_ + 160 && cp.sx > width_ + 120) ||
        (!whale_pair_.facing_right && mp.sx < -160 && cp.sx < -120)) {
        whale_pair_.active = false;
        whale_pair_.cooldown_sec = RandF(28.0f, 55.0f);
        ESP_LOGI(kTag, "Whale Shark Mother & Calf departed cleanly. Next pass in %.1fs",
                 whale_pair_.cooldown_sec);
    }
}

/*
 * 函数名称：RealisticTank::StartSharkPanic
 * 输入参数：fish，受惊鱼；duration，持续秒数；depth，已传播的跳数
 * 返回参数：无
 * 功能介绍：记录受惊和重新聚合的计时，限定传播为两跳
 * 使用说明：调用者同时设置逃逸速度
 */
void RealisticTank::StartSharkPanic(Swimmer& fish, float duration, uint8_t depth)
{
    fish.panic_timer = duration;
    fish.regroup_timer = 1.8f;
    fish.panic_depth = depth;
    fish.panic_spread_timer = depth < 2 ? 0.15f : 0.0f;
}

/*
 * 函数名称：RealisticTank::UpdateSharkThreats
 * 输入参数：dt_sec，模拟时间步长（秒）
 * 返回参数：无
 * 功能介绍：按鲨鱼体积和运动预测触发垂直、纵深避让，延时传播给同种邻鱼
 * 使用说明：鱼群运动积分之前集中调用一次
 */
void RealisticTank::UpdateSharkThreats(float dt_sec)
{
    const bool active = IsSharkActive();
    const auto mouth = SharkMouthPosition();
    const float scale = shark_.sprite_scale * (shark_.wz / kFocalLen);
    const float half_body = kSharkSpriteHalfWidth * scale;
    const float radius = 22.0f * scale;
    const float min_x = shark_.wx - half_body;
    const float max_x = shark_.wx + half_body;
    const float predicted_x = mouth.x + shark_.vx * 0.6f;
    const float predicted_y = mouth.y + shark_.vy * 0.6f;
    const float predicted_z = mouth.z + shark_.vz * 0.6f;
    for (auto& f : swimmers_)
    {
        if (!f.active || !f.is_edible_fish || f.being_eaten) continue;
        if (f.panic_timer <= 0.0f) f.regroup_timer = std::max(0.0f, f.regroup_timer - dt_sec);
        const float body_x = f.wx - std::clamp(f.wx, min_x, max_x);
        const float body_y = f.wy - shark_.wy;
        const float body_z = f.wz - shark_.wz;
        const float body_dist = body_x * body_x + body_y * body_y + body_z * body_z;
        const float px = f.wx - predicted_x;
        const float py = f.wy - predicted_y;
        const float pz = f.wz - predicted_z;
        const float ahead_dist = px * px + py * py + pz * pz;
        const bool alert = active && (body_dist < (radius + 45.0f) * (radius + 45.0f) ||
                                      ahead_dist < 68.0f * 68.0f);
        f.shark_alert = std::clamp(f.shark_alert + (alert ? 6.0f : -2.5f) * dt_sec, 0.0f, 1.0f);
        if (!active || f.panic_timer > 0.25f) continue;
        const bool body_danger = body_dist < radius * radius;
        const float mouth_gap = (f.wx - mouth.x) * shark_.turn_side;
        const bool imminent = mouth_gap > 0.0f && mouth_gap < 52.0f &&
                              ahead_dist < 50.0f * 50.0f;
        if (!body_danger && !imminent) continue;

        // 选择远离鲨鱼的一侧，并给沿上下或纵深的方向最小分量。
        const float away_y = f.wy > 64.0f ? -1.0f : (f.wy < -43.0f || body_y >= 0.0f ? 1.0f : -1.0f);
        const float away_z = f.wz > 442.0f ? -1.0f : (f.wz < 210.0f || body_z >= 0.0f ? 1.0f : -1.0f);
        const float direction = f.facing_right ? 1.0f : -1.0f;
        f.vx = direction * std::max(f.vx * direction, f.cruise_speed * 1.18f);
        const float urgency = body_danger ? 1.0f : 0.48f;
        f.vy = away_y * urgency * (60.0f + std::min(40.0f, std::fabs(body_y)) * 0.45f);
        f.vz = std::clamp(away_z * urgency * (22.0f + std::min(24.0f, std::fabs(body_z)) * 0.30f),
                          -34.0f, 34.0f);
        StartSharkPanic(f, 0.85f, 0);
    }

    for (auto& source : swimmers_)
    {
        if (!source.active || source.being_eaten || source.panic_timer <= 0.0f ||
            source.panic_spread_timer <= 0.0f) continue;
        source.panic_spread_timer -= dt_sec;
        if (source.panic_spread_timer > 0.0f) continue;
        for (auto& peer : swimmers_)
        {
            if (!peer.active || peer.being_eaten || !peer.is_edible_fish || peer.panic_timer > 0.0f ||
                peer.asset_id != source.asset_id) continue;
            const float x = peer.wx - source.wx;
            const float y = peer.wy - source.wy;
            const float z = peer.wz - source.wz;
            if (x * x + y * y + z * z >= 50.0f * 50.0f) continue;
            peer.vx = (peer.facing_right ? 1.0f : -1.0f) *
                      std::max(peer.cruise_speed, std::fabs(source.vx) * 0.6f);
            peer.vy = source.vy * 0.6f;
            peer.vz = source.vz * 0.6f;
            StartSharkPanic(peer, 0.55f, source.panic_depth + 1);
        }
    }
}

void RealisticTank::Update(float dt_sec) {
    elapsed_sec_ += dt_sec;

    // 1. 可捕食鱼群自动补鱼循环
    const int cur_fish = EdibleFishCount();
    if (cur_fish <= kReplenishTriggerCount && !replenishing_) {
        replenishing_ = true;
        replenish_timer_ = kReplenishIntervalSec;
        ESP_LOGI(kTag, "Edible fish=%d (<=%d), starting 2s replenish up to %d",
                 cur_fish, kReplenishTriggerCount, kMaxEdibleFish);
    }

    if (replenishing_) {
        if (cur_fish >= kInitialEdibleFish) {
            replenishing_ = false;
            ESP_LOGI(kTag, "Replenish complete: reached %d edible fish!", cur_fish);
        } else {
            replenish_timer_ -= dt_sec;
            if (replenish_timer_ <= 0.0f) {
                replenish_timer_ += kReplenishIntervalSec;
                if (SpawnEdibleFish(PickEdibleFishAsset(), FishSpawn::kFromEdge)) {
                    const int now_cnt = EdibleFishCount();
                    ESP_LOGI(kTag, "Replenished +1 fish (now %d/%d)", now_cnt, kMaxEdibleFish);
                    if (now_cnt >= kInitialEdibleFish) replenishing_ = false;
                }
            }
        }
    } else if (cur_fish < kMaxEdibleFish) {
        // 常态生态新老更替：一边老鱼寿终游出缸外，一边随机抽取鱼种从鱼缸外侧游入，动态维持 28~40 条上限。
        ambient_spawn_timer_ -= dt_sec;
        if (ambient_spawn_timer_ <= 0.0f) {
            int now_cnt = cur_fish;
            if (SpawnEdibleFish(PickEdibleFishAsset(), FishSpawn::kFromEdge)) {
                now_cnt = EdibleFishCount();
            }
            if (now_cnt < 28) {
                ambient_spawn_timer_ = RandF(1.5f, 2.6f);
            } else if (now_cnt < 36) {
                ambient_spawn_timer_ = RandF(2.2f, 4.2f);
            } else {
                ambient_spawn_timer_ = RandF(3.8f, 6.2f);
            }
        }
    }

    // 2. 更新 3D 大白鲨、巨型鲸鲨母子与沙滩底栖生物
    if (biome_ == BiomeMode::kMarineReef) {
        UpdateShark(dt_sec);
        UpdateWhalePair(dt_sec);
    }
    UpdateBenthic(dt_sec);
    UpdateFood(dt_sec);

    // 统计场上是否有活跃鱼食，供鱼群快速判定是否进入聚集抢食模式。
    bool has_food = false;
    for (const auto& p : food_) {
        if (p.active) { has_food = true; break; }
    }

    // 3. 更新 3D 鱼群与水母游动物理
    UpdateSharkThreats(dt_sec);
    const bool shark_present = IsSharkActive();
    const float panic_drag_fast = std::powf(0.985f, dt_sec * 30.0f);
    const float panic_drag_slow = std::powf(0.955f, dt_sec * 30.0f);
    const float panic_drag_y = std::powf(0.94f, dt_sec * 30.0f);
    const float panic_drag_z = std::powf(0.95f, dt_sec * 30.0f);

    // 按世界 X 坐标分 8 格（每格宽 90 单位，刚好等于最大群游半径），只遍历相邻桶以减少邻居扫描。
    constexpr int kBoidBuckets = 8;
    constexpr float kBucketMinX = -360.0f;
    constexpr float kBucketInvWidth = 1.0f / 90.0f;
    int8_t bucket_head[kBoidBuckets];
    int8_t bucket_next[kMaxSwimmers];
    int8_t swimmer_bucket[kMaxSwimmers];
    for (int b = 0; b < kBoidBuckets; ++b) bucket_head[b] = -1;
    for (int i = 0; i < kMaxSwimmers; ++i) {
        if (!swimmers_[i].active || swimmers_[i].being_eaten) {
            swimmer_bucket[i] = -1;
            continue;
        }
        const int b = std::clamp(static_cast<int>((swimmers_[i].wx - kBucketMinX) * kBucketInvWidth),
                                 0, kBoidBuckets - 1);
        swimmer_bucket[i] = static_cast<int8_t>(b);
        bucket_next[i] = bucket_head[b];
        bucket_head[b] = static_cast<int8_t>(i);
    }

    int wake_burst_budget = tuning::kWakeMaxBurstsPerStep;
    for (int i = 0; i < kMaxSwimmers; ++i) {
        auto& f = swimmers_[i];
        if (!f.active) continue;
        if (f.being_eaten) {
            UpdateFishPose(f, dt_sec);
            continue;
        }
        // 鱼群独立寿命计时：到期后不原地消失，转为离场状态沿当前朝向优雅游出鱼缸外再回收。
        if (f.is_edible_fish) {
            f.life_sec += dt_sec;
            if (!f.leaving && f.life_sec >= f.max_life_sec) {
                f.leaving = true;
                f.seeking_food = false;
            }
        }
        f.turn_cooldown -= dt_sec;
        // 惊吓逃离阶段：高速滑行逃出一段距离，前 0.9s 保持强爆发冲刺，随后平缓减速过渡回巡航
        if (f.panic_timer > 0.0f) {
            f.seeking_food = false;
            f.panic_timer -= dt_sec;
            f.vx *= f.panic_timer > 0.75f ? panic_drag_fast : panic_drag_slow;
            f.vy *= panic_drag_y;
            f.vz *= panic_drag_z;
        }

        const float direction = f.facing_right ? 1.0f : -1.0f;
        if (f.is_jelly) {
            f.wave_phase += dt_sec * 2.5f;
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
            if (!f.is_edible_fish) {
                const float speed = std::sqrt(f.vx * f.vx + f.vy * f.vy + f.vz * f.vz);
                const float cadence = f.panic_timer > 0.0f
                                          ? 1.75f
                                          : (0.72f + 0.28f * std::sinf(elapsed_sec_ * 1.45f + i * 2.1f));
                f.wave_phase += dt_sec * (5.4f + speed * 0.14f) * cadence;
            }

            f.wander_timer -= dt_sec;
            float dx = f.tx - f.wx;
            float dy = f.ty - f.wy;
            float dz = f.tz - f.wz;
            const bool passed_target = f.is_edible_fish && dx * direction <= 8.0f;
            if (f.wander_timer <= 0.0f || passed_target || dx * dx + dy * dy + dz * dz < 24.0f * 24.0f) {
                PickNewSwimmerTarget(f);
                dx = f.tx - f.wx;
                dy = f.ty - f.wy;
                dz = f.tz - f.wz;
            }

            if (f.panic_timer <= 0.0f) {
                // 每条鱼独立的随机变速心情：偶尔原地悬停观察、慢悠悠滑行、或轻快小窜一段
                f.mood_timer -= dt_sec;
                const bool may_turn = CanFishTurnInView(f);
                const bool may_turn_for_food = CanFishTurnInView(f, true);
                bool turn_requested = may_turn && f.mood_timer <= 0.0f && f.cur_speed_mult < 0.4f &&
                                      (esp_random() % 4 == 0);
                bool food_turn_requested = false;
                if (f.leaving) {
                    // 寿终离场鱼保持平稳向前游出最近朝向的缸外边缘，不再悬停或折返。
                    if (f.cur_speed_mult < 0.90f) f.cur_speed_mult = RandF(0.92f, 1.12f);
                    dx = direction * 180.0f;
                    dy = 0.0f;
                    dz = 0.0f;
                } else if (f.mood_timer <= 0.0f) {
                    const bool hover_prone = GetSpeciesTraits(f.asset_id).hover_prone;
                    const uint32_t roll = esp_random() % 100;
                    if (roll < (hover_prone ? 36U : 16U)) {
                        // 原地悬停/极慢观察
                        f.cur_speed_mult = RandF(0.18f, 0.38f);
                        f.mood_timer = RandF(1.4f, 3.2f);
                    } else if (roll < 78U) {
                        // 各自不同的正常巡航节奏
                        f.cur_speed_mult = RandF(0.80f, 1.18f);
                        f.mood_timer = RandF(2.5f, 5.5f);
                    } else {
                        // 突然轻快小窜一段
                        f.cur_speed_mult = RandF(1.32f, 1.68f);
                        f.mood_timer = RandF(0.8f, 1.6f);
                    }
                }

                const auto traits = GetSpeciesTraits(f.asset_id);
                // 若场上有活跃鱼食且未受鲨鱼惊吓，搜索附近最合适的鱼食颗粒聚集抢食。
                int food_idx = -1;
                f.seeking_food = false;
                f.food_aim_pitch = 0.0f;
                if (has_food && !f.leaving && f.shark_alert < 0.55f) {
                    float best_score = 220.0f * 220.0f;
                    const float mouth_x = f.wx + direction * 10.0f;
                    for (int p_idx = 0; p_idx < kMaxFoodPellets; ++p_idx) {
                        const auto& p = food_[p_idx];
                        if (!p.active) continue;
                        const float fdx = p.wx - mouth_x;
                        const float fdy = p.wy - f.wy;
                        const float fdz = p.wz - f.wz;
                        const float d2 = fdx * fdx + fdy * fdy + fdz * fdz;
                        if (d2 < 14.0f * 14.0f) {
                            // 鱼嘴触到鱼食：吃掉颗粒并冒出小气泡和金色微屑！
                            const auto fp = Project3D(p.wx, p.wy, p.wz);
                            EmitFoodNibble(fp.subpixel_x, fp.subpixel_y, p.color);
                            food_[p_idx].active = false;
                            continue;
                        }
                        // 叠加轻微个体偏好，避免 50 条鱼死盯同一颗颗粒堆叠。
                        const float pref = 1.0f + 0.18f * static_cast<float>((i + p_idx) % 3);
                        const float score = d2 * pref;
                        if (score < best_score) {
                            best_score = score;
                            food_idx = p_idx;
                        }
                    }
                    if (food_idx >= 0) {
                        const auto& target_food = food_[food_idx];
                        dx = target_food.wx - f.wx;
                        dy = target_food.wy - f.wy;
                        dz = target_food.wz - f.wz;
                        if (dx * direction > -10.0f) {
                            f.seeking_food = true;
                            const float horiz_to_food = std::max(16.0f, std::fabs(dx));
                            f.food_aim_pitch = std::clamp(-dy / horiz_to_food, -0.62f, 0.62f);
                        }
                        if (f.cur_speed_mult < 1.25f) {
                            f.cur_speed_mult = 1.35f;
                            f.mood_timer = std::max(f.mood_timer, 1.5f);
                        }
                        if (may_turn_for_food && dx * direction < -18.0f) {
                            food_turn_requested = true;
                        }
                    }
                }
                const float requested_speed = f.cruise_speed * f.cur_speed_mult *
                                              (1.0f + f.shark_alert * 0.18f + (food_idx >= 0 ? 0.28f : 0.0f));
                if (f.is_edible_fish) UpdateFishPropulsion(f, requested_speed, dt_sec);
                const float eff_speed = f.is_edible_fish ? f.propulsion_speed : requested_speed;
                const bool behind = !shark_present || (f.wx - shark_.wx) * shark_.turn_side < 0.0f;
                const uint8_t school = (f.is_edible_fish && !f.leaving) ? traits.school : 0;
                const float extra_cohesion = school == 2
                    ? std::max(f.shark_alert * 0.12f, behind && f.regroup_timer > 0.0f ? 0.20f : 0.0f)
                    : 0.0f;
                const float inv_d = 1.0f / (std::sqrt(dx * dx + dy * dy + dz * dz) + 0.001f);
                float des_vx = dx * inv_d * eff_speed;
                float des_vy = dy * inv_d * (eff_speed * (food_idx >= 0 ? 0.88f : 0.50f)) +
                               gfx::FastSin(elapsed_sec_ * f.bob_freq + f.bob_phase) * (food_idx >= 0 ? 0.8f : 0.6f);
                float des_vz = dz * inv_d * (eff_speed * (food_idx >= 0 ? 0.55f : 0.42f));
                if (food_idx >= 0 && f.is_edible_fish) {
                    // 避免垂直直上直下像电梯：保持足够的斜线前进分量，让鱼斜着扑向食物。
                    const float min_diag_x = std::max(eff_speed * 0.58f, std::fabs(des_vy) * 1.15f);
                    des_vx = direction * std::max(min_diag_x, des_vx * direction);
                }

                // 8 格分桶 Boids：全品种平滑分离，群游品种按半径 70/90 对齐与聚合，独游品种仅分离。
                constexpr float kMaxNeighborR = 90.0f;
                constexpr float kMaxNeighborR2 = kMaxNeighborR * kMaxNeighborR;
                constexpr float kAlignR2 = 70.0f * 70.0f;
                float align_vx = 0.0f, align_vy = 0.0f, align_vz = 0.0f;
                int align_cnt = 0;
                float coh_x = 0.0f, coh_y = 0.0f, coh_z = 0.0f;
                int coh_cnt = 0;
                const int my_bucket = swimmer_bucket[i];
                const int b_start = std::max(0, my_bucket - 1);
                const int b_end = std::min(kBoidBuckets - 1, my_bucket + 1);
                for (int b = b_start; b <= b_end; ++b) {
                    for (int j = bucket_head[b]; j >= 0; j = bucket_next[j]) {
                        if (i == j) continue;
                        const auto& other = swimmers_[j];
                        const float rx = f.wx - other.wx;
                        if (std::fabs(rx) > kMaxNeighborR) continue;
                        const float ry = f.wy - other.wy;
                        const float rz = f.wz - other.wz;
                        const float r2 = rx * rx + ry * ry + rz * rz;
                        if (r2 > kMaxNeighborR2) continue;

                        if (may_turn && !turn_requested && other.is_edible_fish &&
                            f.facing_right != other.facing_right)
                        {
                            const float ahead = -rx * direction;
                            turn_requested = ahead > 0.0f && ahead < 40.0f &&
                                             std::fabs(ry) < 15.0f && std::fabs(rz) < 18.0f;
                        }

                        const float sep_r = 14.0f * (f.base_scale + other.base_scale);
                        if (r2 > 0.25f && r2 < sep_r * sep_r) {
                            const float dist = std::sqrt(r2);
                            const float inv_dist = 1.0f / dist;
                            const float push = ((sep_r - dist) / sep_r) * 38.0f;
                            des_vx += rx * inv_dist * push;
                            des_vy += ry * inv_dist * (push * 0.55f);
                            des_vz += rz * inv_dist * (push * 0.75f);
                        } else if (school > 0 && f.asset_id == other.asset_id) {
                            coh_x += other.wx;
                            coh_y += other.wy;
                            coh_z += other.wz;
                            ++coh_cnt;
                            if (r2 < kAlignR2) {
                                align_vx += other.vx;
                                align_vy += other.vy;
                                align_vz += other.vz;
                                ++align_cnt;
                            }
                        }
                    }
                }

                if (align_cnt > 0) {
                    const float inv_n = 1.0f / static_cast<float>(align_cnt);
                    const float avg_vx = align_vx * inv_n;
                    const float avg_vy = align_vy * inv_n;
                    const float avg_vz = align_vz * inv_n;
                    const float align_w = (school == 2) ? 0.25f : 0.08f;
                    if (f.is_edible_fish && avg_vx * direction < -eff_speed * 0.35f) {
                        if (school == 2 && may_turn && !turn_requested && (esp_random() % 8 == 0)) {
                            turn_requested = true;
                        }
                        des_vy += (avg_vy - des_vy) * (align_w * 0.5f);
                        des_vz += (avg_vz - des_vz) * (align_w * 0.5f);
                    } else {
                        des_vx += (avg_vx - des_vx) * align_w;
                        des_vy += (avg_vy - des_vy) * align_w;
                        des_vz += (avg_vz - des_vz) * align_w;
                    }
                }
                if (coh_cnt > 0) {
                    const float inv_n = 1.0f / static_cast<float>(coh_cnt);
                    const float cx = coh_x * inv_n - f.wx;
                    const float cy = coh_y * inv_n - f.wy;
                    const float cz = coh_z * inv_n - f.wz;
                    const float c_dist = std::sqrt(cx * cx + cy * cy + cz * cz) + 0.001f;
                    const float coh_w = ((school == 2) ? 0.15f : 0.04f) + extra_cohesion;
                    const float pull = std::min(1.0f, c_dist / 45.0f) * eff_speed * coh_w;
                    if (!f.is_edible_fish || cx * direction > 0.0f) {
                        des_vx += (cx / c_dist) * pull;
                    }
                    des_vy += (cy / c_dist) * (pull * 0.70f);
                    des_vz += (cz / c_dist) * (pull * 0.85f);
                }

                const float steer = std::min(1.0f, dt_sec * (food_idx >= 0 ? 4.2f : 2.4f));
                // 巨型鲸鲨母子温顺路过时，附近小鱼会轻轻伴游一小段（绝不被吃）
                if (whale_pair_.active && f.is_edible_fish) {
                    const float wdx = whale_pair_.mom_wx - f.wx;
                    const float wdy = whale_pair_.mom_wy - f.wy;
                    const float wdz = whale_pair_.mom_wz - f.wz;
                    const float wd2 = wdx * wdx + wdy * wdy + wdz * wdz;
                    if (wd2 > 36.0f * 36.0f && wd2 < 140.0f * 140.0f) {
                        const float wdir = whale_pair_.facing_right ? 1.0f : -1.0f;
                        des_vx = des_vx * 0.65f + (wdir * whale_pair_.mom_speed * 1.15f) * 0.35f;
                        des_vy = des_vy * 0.75f + (wdy * 0.15f);
                    }
                }
                const float min_wy_bound = f.is_bottom ? -70.0f : -56.0f;
                const float max_wy_bound = f.is_bottom ? -34.0f : 78.0f;
                if (f.is_edible_fish) {
                    const float min_speed = std::max(kMinFishForwardSpeed, eff_speed * 0.22f);
                    des_vx = direction * std::max(min_speed, des_vx * direction);
                    const float max_vz = (food_idx >= 0) ? 22.0f : 18.0f;
                    des_vz = std::clamp(des_vz, -max_vz, max_vz);
                    const bool shark_head_on = may_turn && shark_present && f.shark_alert > 0.5f &&
                        f.facing_right != shark_.facing_right && (shark_.wx - f.wx) * direction > 0.0f;
                    if (food_turn_requested || turn_requested || shark_head_on) {
                        TryStartFishTurn(f, shark_head_on, food_turn_requested);
                    }

                    // 自由游动时锁定上下与纵深方向至少 1 秒，抑制 Boids 推挤或目标切换导致的来回点头。
                    const bool free_swimming = !f.leaving && food_idx < 0 && f.turn_timer <= 0.0f;
                    if (free_swimming) {
                        auto apply_axis_lock = [&](float& des_v, float pos, float min_p, float max_p,
                                                   float margin, float enter_th, float leave_th,
                                                   int8_t& dir, float& lock_timer) -> int8_t {
                            lock_timer = std::max(0.0f, lock_timer - dt_sec);
                            if (pos <= min_p + margin) {
                                if (dir < 0 || des_v < 0.0f) {
                                    dir = 1;
                                    lock_timer = tuning::kFreeSwimDirHoldSec;
                                }
                                des_v = std::max(des_v, 0.0f);
                                return 1;
                            }
                            if (pos >= max_p - margin) {
                                if (dir > 0 || des_v > 0.0f) {
                                    dir = -1;
                                    lock_timer = tuning::kFreeSwimDirHoldSec;
                                }
                                des_v = std::min(des_v, 0.0f);
                                return -1;
                            }
                            int8_t want_dir = dir;
                            if (des_v > enter_th) want_dir = 1;
                            else if (des_v < -enter_th) want_dir = -1;
                            else if (std::fabs(des_v) < leave_th) want_dir = 0;

                            if (want_dir != dir && lock_timer <= 0.0f) {
                                dir = want_dir;
                                lock_timer = tuning::kFreeSwimDirHoldSec;
                            }
                            if (dir > 0) des_v = std::max(des_v, 0.0f);
                            else if (dir < 0) des_v = std::min(des_v, 0.0f);
                            else des_v = 0.0f;
                            return 0;
                        };
                        const int8_t y_edge = apply_axis_lock(des_vy, f.wy, min_wy_bound, max_wy_bound,
                                                              6.0f, 4.0f, 1.8f,
                                                              f.vertical_dir, f.vertical_lock_timer);
                        if (y_edge > 0 && f.ty < min_wy_bound + 16.0f) {
                            f.ty = std::min(max_wy_bound - 10.0f, min_wy_bound + RandF(18.0f, 40.0f));
                        } else if (y_edge < 0 && f.ty > max_wy_bound - 16.0f) {
                            f.ty = std::max(min_wy_bound + 10.0f, max_wy_bound - RandF(18.0f, 40.0f));
                        }
                        apply_axis_lock(des_vz, f.wz, 185.0f, 468.0f,
                                        12.0f, 4.5f, 2.0f,
                                        f.depth_dir, f.depth_lock_timer);
                    } else {
                        f.vertical_lock_timer = 0.0f;
                        f.depth_lock_timer = 0.0f;
                        f.vertical_dir = (f.vy > 3.0f) ? 1 : ((f.vy < -3.0f) ? -1 : 0);
                        f.depth_dir = (f.vz > 3.5f) ? 1 : ((f.vz < -3.5f) ? -1 : 0);
                    }
                }
                f.vx += (des_vx - f.vx) * steer;
                f.vy += (des_vy - f.vy) * steer;
                f.vz += (des_vz - f.vz) * steer;
            } else if (f.is_edible_fish) {
                f.vertical_lock_timer = 0.0f;
                f.depth_lock_timer = 0.0f;
                f.vertical_dir = (f.vy > 3.0f) ? 1 : ((f.vy < -3.0f) ? -1 : 0);
                f.depth_dir = (f.vz > 3.5f) ? 1 : ((f.vz < -3.5f) ? -1 : 0);
            }

            // 高度和深度边界柔顺折返。
            const float min_wy = f.is_bottom ? -70.0f : -56.0f;
            const float max_wy = f.is_bottom ? -34.0f : 78.0f;
            if (f.wy < min_wy) {
                f.vy = std::fabs(f.vy) * 0.5f + 6.0f;
                if (f.is_edible_fish) {
                    f.vertical_dir = 1;
                    f.vertical_lock_timer = tuning::kFreeSwimDirHoldSec;
                    if (f.ty < min_wy + 16.0f) f.ty = std::min(max_wy - 10.0f, min_wy + RandF(18.0f, 40.0f));
                }
            }
            if (f.wy > max_wy) {
                f.vy = -std::fabs(f.vy) * 0.5f - 6.0f;
                if (f.is_edible_fish) {
                    f.vertical_dir = -1;
                    f.vertical_lock_timer = tuning::kFreeSwimDirHoldSec;
                    if (f.ty > max_wy - 16.0f) f.ty = std::max(min_wy + 10.0f, max_wy - RandF(18.0f, 40.0f));
                }
            }
            if (f.wz < 185.0f && f.vz < 0.0f) {
                f.vz = std::fabs(f.vz) * 0.5f + 6.0f;
                if (f.is_edible_fish) {
                    f.depth_dir = 1;
                    f.depth_lock_timer = tuning::kFreeSwimDirHoldSec;
                }
                PickNewSwimmerTarget(f);
            }
            if (f.wz > 468.0f && f.vz > 0.0f) {
                f.vz = -std::fabs(f.vz) * 0.5f - 6.0f;
                if (f.is_edible_fish) {
                    f.depth_dir = -1;
                    f.depth_lock_timer = tuning::kFreeSwimDirHoldSec;
                }
                PickNewSwimmerTarget(f);
            }

            if (f.is_edible_fish) {
                // 惊吓和避让可以改变速度与深度，鱼身继续朝前游。
                f.vx = direction * std::max(kMinFishForwardSpeed, f.vx * direction);
            } else {
                if (f.vx > 3.5f) f.facing_right = true;
                else if (f.vx < -3.5f) f.facing_right = false;

                const float max_wx = (width_ * 0.5f) * (f.wz / kFocalLen) + 105.0f;
                if (f.wx < -max_wx && f.vx < 0.0f) { f.vx = std::fabs(f.vx); PickNewSwimmerTarget(f); }
                if (f.wx > max_wx && f.vx > 0.0f) { f.vx = -std::fabs(f.vx); PickNewSwimmerTarget(f); }
            }
        }

        if (f.turn_timer > 0.0f) UpdateFishTurn(f, dt_sec);
        f.wx += f.vx * dt_sec;
        f.wy += f.vy * dt_sec;
        // 透视缩放按 1/z 反比变化，按当前深度比例缩放 dz/dt，让近远景的视觉体型变化率均匀柔和。
        const float depth_rate = f.wz * (1.0f / 340.0f);
        f.wz = std::clamp(f.wz + f.vz * depth_rate * dt_sec, kNearZ, kFarZ);

        if (f.is_edible_fish) {
            if (f.turn_timer <= 0.0f) TurnFishOutsideView(f);
            UpdateFishPose(f, dt_sec);
            UpdateFishWake(f, dt_sec, wake_burst_budget);
        } else if (!f.is_jelly) {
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
                    const float mouth_offset = f.facing_right ? 8.0f : -8.0f;
                    EmitBubble(static_cast<float>(proj.sx) + mouth_offset,
                               static_cast<float>(proj.sy - 2), 1);
                }
            }
        }
    }

    // 4. 更新气泡、水花、波纹
    UpdateWakeParticles(dt_sec);
    for (auto& b : bubbles_) {
        if (!b.active) continue;
        b.y -= b.vy * dt_sec;
        b.x += std::sinf(elapsed_sec_ * 3.1f + b.phase) * 5.5f * dt_sec;
        if (b.y < 14.0f) {
            if (b.ambient) {
                const bool left = b.x < (width_ * 0.5f);
                b.x = left ? RandF(20.0f, 48.0f) : RandF(272.0f, 300.0f);
                b.y = static_cast<float>(height_ - 16);
                b.start_y = b.y;
                b.base_radius = RandF(1.0f, 2.1f);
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

    for (auto& d : dust_) {
        d.wx += (d.vx + std::sinf(elapsed_sec_ * 0.7f + d.phase) * 3.0f) * dt_sec;
        d.wy += d.vy * dt_sec;
        const float hv = (width_ * 0.5f) * (d.wz / kFocalLen) + 12.0f;
        if (d.wx < -hv) d.wx = hv;
        if (d.wx > hv) d.wx = -hv;
        if (d.wy > 84.0f) d.wy = -62.0f;
        if (d.wy < -64.0f) d.wy = 82.0f;
    }

    if (ripple_.active) {
        ripple_.radius += 88.0f * dt_sec;
        if (ripple_.radius > 40.0f) ripple_.active = false;
    }
}

void RealisticTank::BandWorkerEntry(void* ctx, int clip_y0, int clip_y1) {
    const auto* self = static_cast<const RealisticTank*>(ctx);
    self->RenderBand(self->render_job_, clip_y0, clip_y1);
}

void RealisticTank::Render(gfx::Canvas& canvas, bool background_ready) const {
    // 1. 拷贝预烘焙实景底图 + 静态水下石景
    if (!background_ready) canvas.CopyFrom(baked_bg_);

    // 2. 准备本帧只读渲染作业快照（含水束参数与按深度排序后的 3D 实体表）
    auto& job = render_job_;
    job.canvas = &canvas;
    job.ray_col = (biome_ == BiomeMode::kFreshwaterPlanted)
                      ? gfx::Rgb565(180, 245, 225)
                      : gfx::Rgb565(145, 225, 255);
    const float t_ray = QuantizeEffectTime(elapsed_sec_, tuning::kRayUpdateHz);
    job.t_glint = QuantizeEffectTime(elapsed_sec_, tuning::kGlintUpdateHz);
    job.t_caustic = QuantizeEffectTime(elapsed_sec_, tuning::kCausticUpdateHz);
    for (int r = 0; r < 3; ++r) {
        job.ray_base_x[r] = std::round(64.0f + r * 96.0f +
                                       std::sinf(t_ray * 0.42f + r * 2.1f) * 16.0f);
        job.ray_breath[r] = 0.65f + 0.35f * std::sinf(t_ray * 0.75f + r * 1.7f);
    }

    int item_cnt = 0;
    for (int i = 0; i < plant_count_; ++i) {
        job.items[item_cnt++] = {RenderKind::kPlant, static_cast<uint8_t>(i), plants_[i].wz};
    }
    for (int i = 0; i < kMaxBenthic; ++i) {
        if (benthic_[i].active) {
            job.items[item_cnt++] = {RenderKind::kBenthic, static_cast<uint8_t>(i), benthic_[i].wz};
        }
    }
    for (int i = 0; i < kMaxSwimmers; ++i) {
        if (swimmers_[i].active) {
            job.items[item_cnt++] = {RenderKind::kSwimmer, static_cast<uint8_t>(i), swimmers_[i].wz};
        }
    }
    if (shark_.state != SharkState::kHidden) {
        job.items[item_cnt++] = {RenderKind::kShark, 0, shark_.wz};
    }
    if (whale_pair_.active) {
        job.items[item_cnt++] = {RenderKind::kWhaleMom, 0, whale_pair_.mom_wz};
        job.items[item_cnt++] = {RenderKind::kWhaleCalf, 0, whale_pair_.calf_wz};
    }
    job.item_cnt = item_cnt;

    std::sort(job.items, job.items + item_cnt,
              [](const RenderItem& a, const RenderItem& b) { return a.wz > b.wz; });

    // 3. 双核并行水平分带渲染：CPU1 绘制上半屏 [0, split_y)，CPU0 绘制下半屏 [split_y, height_)
    // CPU1 同时承担 FlushWorkerTask (~7 ms diff+pack)，实测 split_y=104 时两核耗时最均衡（均约 14.5~15.5 ms）。
    constexpr int kDualSplitY = 104;
    job.split_y = std::clamp(kDualSplitY, 0, height_);

    if (worker_ && worker_->IsRunning() &&
        worker_->Dispatch(BandWorkerEntry, const_cast<RealisticTank*>(this), 0, job.split_y)) {
        RenderBand(job, job.split_y, height_);
        if (!worker_->WaitDone(1000)) {
            ESP_LOGE(kTag, "Dual-core render worker timeout (1000 ms)");
        }
    } else {
        RenderBand(job, 0, height_);
    }

    // 5.5 ~ 8. 浮游微尘、咬合碎片、抗锯齿水泡与轻触波纹（极轻量，CPU0 收尾）
    RenderSmallElements(canvas);
}

void RealisticTank::RenderBand(const RenderJob& job, int clip_y0, int clip_y1) const {
    if (clip_y0 >= clip_y1) return;
    auto& store = assets::AssetStore::GetInstance();
    gfx::Canvas& canvas = *job.canvas;
    uint16_t* fb = canvas.data();

    // 2. 动态水下阳光体积光束（3 道柔和摇曳斜射水束）+ 顶部水面微光 + 白沙焦散微纹
    static constexpr float kBayer4[4][4] = {
        { 0.0f / 16.0f,  8.0f / 16.0f,  2.0f / 16.0f, 10.0f / 16.0f},
        {12.0f / 16.0f,  4.0f / 16.0f, 14.0f / 16.0f,  6.0f / 16.0f},
        { 3.0f / 16.0f, 11.0f / 16.0f,  1.0f / 16.0f,  9.0f / 16.0f},
        {15.0f / 16.0f,  7.0f / 16.0f, 13.0f / 16.0f,  5.0f / 16.0f},
    };
    const int ray_y0 = std::max(14, clip_y0);
    const int ray_y1 = std::min(142, clip_y1);
    if (ray_y0 < ray_y1) {
        const float ray_r5 = static_cast<float>((job.ray_col >> 11) & 0x1F) * (1.0f / 255.0f);
        const float ray_g6 = static_cast<float>((job.ray_col >> 5) & 0x3F) * (1.0f / 255.0f);
        const float ray_b5 = static_cast<float>(job.ray_col & 0x1F) * (1.0f / 255.0f);
        for (int r = 0; r < 3; ++r) {
            const float base_x = job.ray_base_x[r];
            const float breath = job.ray_breath[r];
            for (int y = ray_y0; y < ray_y1; ++y) {
                const float prog = static_cast<float>(y - 14) * (1.0f / 128.0f);
                const float base_alpha = 11.0f * breath * (1.0f - prog);
                if (base_alpha < 1.2f) break;
                const int cx = static_cast<int>(base_x + prog * 24.0f);
                const int hw = static_cast<int>(10.0f + prog * 18.0f);
                const int x0 = std::max(0, cx - hw);
                const int x1 = std::min(width_ - 1, cx + hw);
                const float fr = ray_r5 * base_alpha;
                const float fg = ray_g6 * base_alpha;
                const float fb_c = ray_b5 * base_alpha;
                const float* bayer_row = kBayer4[y & 3];
                uint8_t dr[4], dg[4], db[4];
                for (int bx = 0; bx < 4; ++bx) {
                    const float d = bayer_row[bx];
                    dr[bx] = static_cast<uint8_t>(std::max(0, static_cast<int>(fr + d)));
                    dg[bx] = static_cast<uint8_t>(std::max(0, static_cast<int>(fg + d)));
                    db[bx] = static_cast<uint8_t>(std::max(0, static_cast<int>(fb_c + d)));
                }
                uint16_t* row = fb + y * width_;
                for (int x = x0; x <= x1; ++x) {
                    const int bx = x & 3;
                    const uint32_t ar = dr[bx];
                    const uint32_t ag = dg[bx];
                    const uint32_t ab = db[bx];
                    if ((ar | ag | ab) == 0U) continue;
                    const uint32_t px = row[x];
                    uint32_t cr = ((px >> 11) & 0x1FU) + ar;
                    uint32_t cg = ((px >> 5) & 0x3FU) + ag;
                    uint32_t cb = (px & 0x1FU) + ab;
                    if (cr > 0x1FU) cr = 0x1FU;
                    if (cg > 0x3FU) cg = 0x3FU;
                    if (cb > 0x1FU) cb = 0x1FU;
                    row[x] = static_cast<uint16_t>((cr << 11) | (cg << 5) | cb);
                }
            }
        }
    }

    if (clip_y0 < 20) {
        const uint16_t glint_col = gfx::Rgb565(180, 240, 255);
        constexpr float kHalfPi = 1.5707963f;
        for (int x = 0; x < width_; x += 2) {
            const float wv = gfx::FastSin(x * 0.045f + job.t_glint * 2.4f) +
                             gfx::FastSin(x * 0.09f - job.t_glint * 1.7f + kHalfPi);
            if (wv > 0.85f) {
                const int wy = 8 + static_cast<int>(wv * 4.0f);
                if (wy >= clip_y0 && wy < clip_y1) {
                    canvas.AddPixel(x, wy, glint_col, 70);
                    canvas.AddPixel(x + 1, wy, glint_col, 45);
                }
            }
        }
    }

    // 沙滩表面柔和水波焦散微光（让白沙随水波呼吸闪耀）
    if (clip_y1 > 188) {
        for (int c = 0; c < 8; ++c) {
            const int cy = 190 + (c * 5) % 34;
            if (cy < clip_y0 || cy >= clip_y1) continue;
            const int cx = static_cast<int>(48.0f + c * 31.0f +
                                            std::sinf(job.t_caustic * 1.15f + c * 1.3f) * 14.0f);
            const float pulse = 0.5f + 0.5f * std::sinf(job.t_caustic * 2.1f + c * 1.9f);
            const uint8_t ca = static_cast<uint8_t>(28.0f * pulse);
            if (ca > 4) {
                canvas.DrawHLine(cx - 8, cy, 16, job.ray_col, ca);
            }
        }
    }

    // 计算屏幕点受 3 道体积光束的照射强度（0..1），用于实体增亮和地面阴影增强。
    const auto ray_intensity_at = [&](float sx, float sy) {
        const float prog = std::clamp((sy - 14.0f) * (1.0f / 128.0f), 0.0f, 1.0f);
        const float hw = 10.0f + prog * 18.0f + 10.0f;
        const float vert = 1.0f - prog * 0.45f;
        float best = 0.0f;
        for (int r = 0; r < 3; ++r) {
            const float cx = job.ray_base_x[r] + prog * 24.0f;
            const float dist = std::fabs(sx - cx);
            if (dist < hw) {
                best = std::max(best, job.ray_breath[r] * (1.0f - dist / hw) * vert);
            }
        }
        return std::min(1.0f, best);
    };

    // 3. 在 3D 白沙滩上实时投射鱼群、鲨鱼与底栖生物的柔和阴影（仅下半屏执行）
    if (clip_y1 > 164) {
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
            if (sy + ry < clip_y0 || sy - ry >= clip_y1) continue;
            int shadow_a = static_cast<int>((1.0f - alt) * 72.0f);
            if (ray_intensity_at(proj.subpixel_x, proj.subpixel_y) > 0.25f) {
                shadow_a = std::min(255, (shadow_a * 12) / 10);
            }
            canvas.DrawSoftEllipseShadow(proj.sx, sy, rx, ry, floor_shadow_color_,
                                         static_cast<uint8_t>(shadow_a), clip_y0, clip_y1);
        }

        if (shark_.state != SharkState::kHidden) {
            const auto sp = Project3D(shark_.wx, shark_.wy, shark_.wz);
            const float sc = shark_.sprite_scale;
            const int sy = SandFloorScreenY(shark_.wz);
            const float alt = std::clamp((shark_.wy + 72.0f) / 145.0f, 0.0f, 1.0f);
            const int rx = std::max(10, static_cast<int>(44.0f * sc * (1.0f + alt * 0.25f)));
            const int ry = std::max(4, static_cast<int>(9.0f * sc * (1.0f + alt * 0.20f)));
            int shadow_a = static_cast<int>((1.0f - alt * 0.55f) * 95.0f);
            if (ray_intensity_at(sp.subpixel_x, sp.subpixel_y) > 0.25f) {
                shadow_a = std::min(255, (shadow_a * 12) / 10);
            }
            canvas.DrawSoftEllipseShadow(sp.sx, sy, rx, ry, floor_shadow_color_,
                                         static_cast<uint8_t>(shadow_a), clip_y0, clip_y1);
        }

        // 巨型鲸鲨母子在白沙滩上投射出极具压迫感与温柔感的巨大深海投影
        if (whale_pair_.active) {
            const auto mp = Project3D(whale_pair_.mom_wx, whale_pair_.mom_wy, whale_pair_.mom_wz);
            const int msy = SandFloorScreenY(whale_pair_.mom_wz);
            const int mrx = std::max(24, static_cast<int>(92.0f * mp.scale));
            const int mry = std::max(6, static_cast<int>(13.0f * mp.scale));
            canvas.DrawSoftEllipseShadow(mp.sx, msy, mrx, mry, floor_shadow_color_, 68, clip_y0, clip_y1);

            const auto cp = Project3D(whale_pair_.calf_wx, whale_pair_.calf_wy, whale_pair_.calf_wz);
            const int csy = SandFloorScreenY(whale_pair_.calf_wz);
            const int crx = std::max(12, static_cast<int>(38.0f * cp.scale));
            const int cry = std::max(3, static_cast<int>(6.0f * cp.scale));
            canvas.DrawSoftEllipseShadow(cp.sx, csy, crx, cry, floor_shadow_color_, 56, clip_y0, clip_y1);
        }
    }

    // 5. 由远及近绘制全部 3D 实体（仅光栅化落入 [clip_y0, clip_y1) 的像素行）
    for (int k = 0; k < job.item_cnt; ++k) {
        const auto& it = job.items[k];
        if (it.kind == RenderKind::kPlant) {
            const auto& pl = plants_[it.index];
            const auto* a = store.Get(pl.asset_id);
            if (a && a->rgb565 && a->alpha) {
                if (pl.y >= clip_y1 || pl.y + a->height <= clip_y0) continue;
                const uint8_t tint = (pl.wz > 300.0f) ? 44 : 24;
                canvas.BlitPlantSway(a->rgb565, a->alpha, a->width, a->height,
                                     pl.x, pl.y, elapsed_sec_ * 1.55f + pl.phase, pl.sway_amp,
                                     water_haze_color_, tint, clip_y0, clip_y1);
            }
        } else if (it.kind == RenderKind::kBenthic) {
            if (clip_y1 <= 145) continue;
            const auto& b = benthic_[it.index];
            const auto proj = Project3D(b.wx, -80.0f, b.wz);
            const int sy = SandFloorScreenY(b.wz);

            assets::AssetId aid = assets::AssetId::kBenthicCrab0;
            assets::AssetId aligned_aid = assets::AssetId::kCount;
            bool flip = false;
            const float b_scale = proj.scale * kBenthicSpriteScale;
            if (b.kind == BenthicKind::kCrab) {
                const bool moving = b.vx != 0.0f || b.vz != 0.0f;
                const int step = static_cast<int>(b.crab_gait_phase);
                aligned_aid = kCrabFrames[moving ? step + 1 : 0];
                aid = moving && step >= kCrabStepCount / 2 ? assets::AssetId::kBenthicCrab1
                                                           : assets::AssetId::kBenthicCrab0;
                flip = !b.facing_right;
            } else if (b.kind == BenthicKind::kConch) {
                aid = assets::AssetId::kBenthicConch;
                flip = !b.facing_right;
            } else if (b.kind == BenthicKind::kClam) {
                aligned_aid = kClamFrames[b.clam_frame];
                aid = b.clam_frame > kClamLastFrame / 2 ? assets::AssetId::kBenthicClamOpen
                                                       : assets::AssetId::kBenthicClamClosed;
            } else {
                aid = assets::AssetId::kBenthicStarfish;
            }

            const auto* aligned = store.Get(aligned_aid);
            const bool ground_aligned = aligned && aligned->alpha;
            const auto* a = ground_aligned ? aligned : store.Get(aid);
            if (a && a->rgb565 && a->alpha) {
                // 底栖生物紧贴沙滩的小接触阴影
                const int srx = std::max(5, static_cast<int>(a->width * b_scale * 0.45f));
                const int sry = std::max(2, static_cast<int>(3.5f * b_scale));
                canvas.DrawSoftEllipseShadow(proj.sx, sy + 2, srx, sry, floor_shadow_color_, 120,
                                             clip_y0, clip_y1);

                // 绘制在沙床上，与全场景共用统一深度雾化曲线
                const uint8_t haze = DepthHaze(b.wz);
                if (ground_aligned) {
                    const auto* hires = b.use_hires ? store.GetHiRes(aligned_aid) : nullptr;
                    const bool use_hires = hires && hires->alpha;
                    const auto* src = use_hires ? hires : a;
                    const auto idx = static_cast<size_t>(aligned_aid);
                    const auto& texture = use_hires ? sprite_hires_textures_[idx] : sprite_textures_[idx];
                    // 以原始投影大小固定画布底边，1x/2x 与动画各帧共用同一沙面锚点。
                    const float center_y = sy + 0.5f - a->height * b_scale * 0.5f;
                    const float sx = b_scale * a->width / src->width;
                    const float sy_scale = b_scale * a->height / src->height;
                    canvas.BlitFish(src->rgb565, src->alpha, src->width, src->height,
                                    proj.subpixel_x, center_y, flip ? -1.0f : 1.0f,
                                    0.0f, 0.0f, sx, sy_scale, water_haze_color_, haze, 0.0f,
                                    texture.alpha_blocks, texture.expanded_colors,
                                    0.0f, 0.0f, 0.0f, 128, 128, clip_y0, clip_y1);
                } else {
                    const int center_y = sy - static_cast<int>(a->height * b_scale * 0.36f);
                    canvas.BlitSwimWave(a->rgb565, a->alpha, a->width, a->height,
                                        proj.sx, center_y, flip, 0.0f, 0.0f,
                                        b_scale, b_scale, water_haze_color_, haze, 0.0f,
                                        false, clip_y0, clip_y1);
                }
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
                                        proj.sx, proj.sy, f.wave_phase, 3.2f, inten, sc,
                                        clip_y0, clip_y1);
            } else if (a->alpha && f.is_edible_fish) {
                // 带足量仰角/摆尾余量的 O(1) 行带粗裁剪，跳过另一半屏的鱼体预处理。
                const float max_half_h = (a->height * 0.6f + a->width * 0.45f) * sc + 12.0f;
                if (proj.subpixel_y + max_half_h < static_cast<float>(clip_y0) ||
                    proj.subpixel_y - max_half_h > static_cast<float>(clip_y1)) {
                    continue;
                }
                const float side = f.turn_side;
                const float tail_amp = a->width * 0.03f * f.tail_drive * sc;
                const uint8_t fish_haze = DepthHaze(f.wz);
                const float top_t = std::clamp((f.wy + 56.0f) * (1.0f / 134.0f), 0.0f, 1.0f);
                const float ray_t = ray_intensity_at(proj.subpixel_x, proj.subpixel_y);
                const auto light = static_cast<uint8_t>(std::clamp(128.0f + top_t * 40.0f + ray_t * 25.0f,
                                                                   96.0f, 220.0f));
                const float depth_t = std::clamp((f.wz - kNearZ) * (1.0f / (kFarZ - kNearZ)), 0.0f, 1.0f);
                const auto red_gain = static_cast<uint8_t>(std::clamp(128.0f * (1.0f - depth_t * 0.35f),
                                                                      72.0f, 128.0f));
                const size_t asset_idx = static_cast<size_t>(f.asset_id);
                const auto* hires = f.use_hires ? store.GetHiRes(f.asset_id) : nullptr;
                const auto* src = (hires && hires->rgb565 && hires->alpha) ? hires : a;
                const float mip_scale_x = (src == hires)
                                              ? (static_cast<float>(a->width) / static_cast<float>(hires->width))
                                              : 1.0f;
                const float mip_scale_y = (src == hires)
                                              ? (static_cast<float>(a->height) / static_cast<float>(hires->height))
                                              : 1.0f;
                const auto& texture = (src == hires) ? sprite_hires_textures_[asset_idx]
                                                     : sprite_textures_[asset_idx];
                const float facing = side < 0.0f ? -1.0f : 1.0f;
                // Pitch is a local forward slope. Reflect its sign, not its
                // magnitude, when mirroring the sprite in screen space.
                const float screen_pitch = f.pitch_slope * facing *
                    (f.turn_timer > 0.0f ? std::min(1.0f, std::fabs(side) * 2.5f) : 1.0f);
                namespace rigs = gfx::fish_pectoral_rigs;
                const auto* profile = rigs::Find(static_cast<uint16_t>(f.asset_id));
                // 全部 16 种普通鱼（含小丑鱼）统一走写实投影转向图集与轻量独立胸鳍管线。
                const bool generic_hires = profile && src == hires && src->width == profile->body_w &&
                                           src->height == profile->body_h;
                const bool rig = generic_hires && !f.being_eaten;
                const auto generic_body = rig ? rigs::Body(*profile) : rigs::Sprite{};
                const auto generic_fin = rig ? rigs::Fin(*profile) : rigs::Sprite{};
                const float side_root_x = rig
                    ? (profile->body_root_x - (src->width - 1) * 0.5f) * mip_scale_x : 0.0f;
                const float side_root_y = rig
                    ? (profile->body_root_y - (src->height - 1) * 0.5f) * mip_scale_y : 0.0f;
                const float axial_root = rig ? profile->axial_spread * mip_scale_x : 2.65f;
                const auto draw_pectoral = [&](float root_x, float root_y, float fin_facing,
                                                float body_facing, float fold, float phase_offset) {
                    if (fold < 0.16f || !generic_fin.alpha) return;
                    const float phase = f.pectoral_phase + phase_offset;
                    const float stroke = 0.5f + 0.5f * gfx::FastSin(phase);
                    const float swim_angle = std::atan(screen_pitch);
                    const float sweep = -0.045f - f.pectoral_amp * (0.78f * stroke - 0.22f);
                    const float angle = swim_angle + sweep * fin_facing;
                    const float rot_sin = gfx::FastSin(angle);
                    const float rot_cos = gfx::FastSin(angle + 1.5707963f);
                    const float c = 1.0f / std::sqrt(1.0f + screen_pitch * screen_pitch);
                    const float sn = c * screen_pitch;
                    const float recoil = -0.25f * gfx::FastSin(f.wave_phase) * body_facing;
                    const float anchor_x = proj.subpixel_x + c * (root_x + recoil) - sn * root_y;
                    const float anchor_y = proj.subpixel_y + sn * (root_x + recoil) + c * root_y;
                    const float sx = sc * 0.5f * fold * (0.72f + 0.28f * f.pectoral_amp);
                    const float sy = sc * 0.5f * fold * (0.60f + 0.30f * stroke * f.pectoral_amp);
                    const int fw = generic_fin.width;
                    const int fh = generic_fin.height;
                    const float pivot_x = profile->fin_root_x;
                    const float pivot_y = profile->fin_root_y;
                    const float dx = ((fw - 1) * 0.5f - pivot_x) * sx * fin_facing;
                    const float dy = ((fh - 1) * 0.5f - pivot_y) * sy;
                    const float fin_x = anchor_x + rot_cos * dx - rot_sin * dy;
                    const float fin_y = anchor_y + rot_sin * dx + rot_cos * dy;
                    canvas.BlitFishFin(generic_fin.rgb565, generic_fin.alpha, fw, fh,
                        fin_x, fin_y, rot_cos, rot_sin, sx, sy, fin_facing < 0,
                        water_haze_color_, fish_haze, light, red_gain, clip_y0, clip_y1);
                };
                if (f.turn_use_views && f.turn_timer > 0.0f && !f.being_eaten) {
                    namespace views = gfx::fish_turn_atlas;
                    const float view_deg = std::min(f.turn_angle, kFishTurnPi - f.turn_angle) *
                                           (180.0f / kFishTurnPi);
                    // 0°~24° 由原侧身图配合连续 yaw_squash 流畅承载；>=24° 切入 6 档 3D 转向图集。
                    if (view_deg >= 24.0f) {
                        const int frame = std::clamp(static_cast<int>(
                            (view_deg - views::kFirstYawDeg) / views::kYawStepDeg + 0.5f),
                            0, views::kFrameCount - 1);
                        const bool use_turn_hires = src == hires;
                        const bool toward_camera = f.turn_depth_direction < 0.0f;
                        const auto sprite = views::Get(static_cast<uint16_t>(f.asset_id),
                                                       frame, toward_camera, use_turn_hires);
                        if (sprite.alpha) {
                            const float base_turn_scale = sc * a->width / sprite.width;
                            // 在每档离散角度内叠乘连续余弦宽度微调，消除 12° 档位之间的阶梯跳变。
                            float width_interp = 1.0f;
                            if (frame < views::kFrameCount - 1) {
                                constexpr float kDegToRad = kFishTurnPi / 180.0f;
                                const float frame_deg = static_cast<float>(
                                    views::kFirstYawDeg + frame * views::kYawStepDeg);
                                const float cos_v = gfx::FastSin((90.0f - view_deg) * kDegToRad);
                                const float cos_f = std::max(0.26f, gfx::FastSin((90.0f - frame_deg) * kDegToRad));
                                width_interp = std::clamp(cos_v / cos_f, 0.91f, 1.09f);
                            }
                            const float sprite_facing = frame == views::kFrameCount - 1 ? 1.0f : facing;
                            const float turn_blend = std::clamp((view_deg - 24.0f) * (1.0f / 26.0f), 0.0f, 1.0f);
                            const float base_swish = GetSpeciesTraits(f.asset_id).swish_amp * f.tail_drive;
                            const float turn_swish = std::lerp(base_swish, 0.035f * f.tail_drive, turn_blend) *
                                                     std::fabs(side);

                            // 半侧面朝镜头(58°..86°)先在鱼体后方绘制远侧胸鳍并随角度渐展，消除 72° 突现与穿模贴脸。
                            const float far_fold = (rig && toward_camera && view_deg >= 58.0f)
                                ? std::clamp((view_deg - 58.0f) * (1.0f / 30.0f), 0.0f, 1.0f) * 0.72f
                                : 0.0f;
                            const bool draw_far_behind = far_fold >= 0.16f && view_deg < 86.0f;
                            if (draw_far_behind) {
                                draw_pectoral(-axial_root * sc * facing, (side_root_y + 0.45f) * sc,
                                              -facing, sprite_facing, far_fold, 1.44f);
                            }

                            canvas.BlitFish(sprite.rgb565, sprite.alpha, sprite.width, sprite.height,
                                proj.subpixel_x, proj.subpixel_y, sprite_facing,
                                f.wave_phase, tail_amp * std::fabs(side),
                                base_turn_scale * width_interp, base_turn_scale,
                                water_haze_color_, fish_haze, screen_pitch,
                                nullptr, nullptr, turn_swish,
                                0.0f, 0.0f, light, red_gain, clip_y0, clip_y1, true);

                            if (rig) {
                                if (toward_camera && view_deg >= 86.0f) {
                                    draw_pectoral(-axial_root * sc, (side_root_y + 0.45f) * sc,
                                                   1.0f, sprite_facing, 0.72f, 0.24f);
                                    draw_pectoral(axial_root * sc, (side_root_y + 0.45f) * sc,
                                                   -1.0f, sprite_facing, 0.72f, 1.44f);
                                } else {
                                    const float root = std::lerp(side_root_x * 0.92f, axial_root,
                                                                 view_deg / 90.0f);
                                    const float near_fold = toward_camera
                                        ? std::lerp(0.92f, 0.74f, std::clamp((view_deg - 54.0f) / 36.0f, 0.0f, 1.0f))
                                        : std::clamp((75.0f - view_deg) * (1.0f / 35.0f), 0.0f, 0.88f);
                                    draw_pectoral(root * sc * facing, (side_root_y + 0.4f) * sc,
                                                  facing, sprite_facing, near_fold, 0.24f);
                                }
                            }
                            continue;
                        }
                    }
                }
                const bool cached_matches = !generic_hires || rig;
                const auto* body_rgb = rig ? generic_body.rgb565 : src->rgb565;
                const auto* body_alpha = rig ? generic_body.alpha : src->alpha;
                canvas.BlitFish(body_rgb, body_alpha, src->width, src->height,
                                proj.subpixel_x, proj.subpixel_y, side,
                                f.wave_phase, tail_amp, sc * mip_scale_x * f.yaw_squash,
                                sc * mip_scale_y, water_haze_color_, fish_haze, screen_pitch,
                                cached_matches ? texture.alpha_blocks : nullptr,
                                cached_matches ? texture.expanded_colors : nullptr,
                                GetSpeciesTraits(f.asset_id).swish_amp * f.tail_drive,
                                f.fin_phase, rig ? 0.0f : f.fin_amp, light, red_gain, clip_y0, clip_y1, true);
                if (rig) {
                    draw_pectoral(side_root_x * f.yaw_squash * sc * facing, side_root_y * sc,
                                  facing, facing, 1.0f, 0.0f);
                }
            } else if (a->alpha) {
                const float glide_mod = 0.65f + 0.35f * std::sinf(elapsed_sec_ * 1.45f + it.index * 2.1f);
                const float wave_amp = (f.panic_timer > 0.0f ? 2.6f : (1.55f * glide_mod)) * sc;
                canvas.BlitSwimWave(a->rgb565, a->alpha, a->width, a->height,
                                    proj.sx, proj.sy, !f.facing_right, f.wave_phase, wave_amp,
                                    sc * f.yaw_squash, sc, water_haze_color_, DepthHaze(f.wz),
                                    f.pitch_slope, false, clip_y0, clip_y1);
            }
        } else if (it.kind == RenderKind::kShark) {
            const bool biting = shark_.jaw_open >= 0.5f;
            const auto id = biting ? assets::AssetId::kSharkBite : assets::AssetId::kSharkCruise;
            const auto* sa = store.Get(id);
            if (sa && sa->rgb565 && sa->alpha) {
                const auto proj = Project3D(shark_.wx, shark_.wy, shark_.wz);
                const float sc = shark_.sprite_scale;
                const float side = shark_.turn_side;
                // 实测巡游帧(112×40)与咬合帧(112×44)的躯干中线差约 1.5 个源像素。
                const float center_y = proj.subpixel_y + (biting ? 1.5f * sc : 0.0f);
                const size_t asset_idx = static_cast<size_t>(id);
                const auto* hires = shark_.use_hires ? store.GetHiRes(id) : nullptr;
                const auto* src = (hires && hires->rgb565 && hires->alpha) ? hires : sa;
                const float mip_scale_x = (src == hires)
                                              ? (static_cast<float>(sa->width) / static_cast<float>(hires->width))
                                              : 1.0f;
                const float mip_scale_y = (src == hires)
                                              ? (static_cast<float>(sa->height) / static_cast<float>(hires->height))
                                              : 1.0f;
                const auto& texture = (src == hires) ? sprite_hires_textures_[asset_idx]
                                                     : sprite_textures_[asset_idx];
                float tail_amp = 0.8f;
                float swish_amp = 0.12f;
                if (shark_.state == SharkState::kShaking) {
                    const float p = std::clamp(shark_.state_timer / 0.55f, 0.0f, 1.0f);
                    const float env = gfx::FastSin(p * 3.1415927f) * (1.0f - 0.35f * p);
                    tail_amp *= (1.0f + 0.45f * env);
                    swish_amp += 0.06f * env;
                } else if (shark_.state == SharkState::kSated) {
                    const float calm = std::clamp(shark_.state_timer / 0.5f, 0.0f, 1.0f);
                    tail_amp *= (1.0f - 0.35f * calm);
                }
                const float top_t = std::clamp((shark_.wy + 56.0f) * (1.0f / 134.0f), 0.0f, 1.0f);
                const float ray_t = ray_intensity_at(proj.subpixel_x, center_y);
                const auto light = static_cast<uint8_t>(std::clamp(128.0f + top_t * 40.0f + ray_t * 25.0f,
                                                                   96.0f, 220.0f));
                const float depth_t = std::clamp((shark_.wz - kNearZ) * (1.0f / (kFarZ - kNearZ)), 0.0f, 1.0f);
                const auto red_gain = static_cast<uint8_t>(std::clamp(128.0f * (1.0f - depth_t * 0.35f),
                                                                      72.0f, 128.0f));
                canvas.BlitFish(src->rgb565, src->alpha, src->width, src->height,
                                proj.subpixel_x, center_y, side, shark_.wave_phase, tail_amp * sc,
                                sc * mip_scale_x, sc * mip_scale_y, water_haze_color_, DepthHaze(shark_.wz),
                                shark_.pitch * side, texture.alpha_blocks, texture.expanded_colors,
                                swish_amp, 0.0f, 0.0f, light, red_gain, clip_y0, clip_y1, true);
            }
        } else if (it.kind == RenderKind::kWhaleMom) {
            const auto* wa = store.Get(assets::AssetId::kWhaleShark);
            if (wa && wa->rgb565 && wa->alpha) {
                const auto proj = Project3D(whale_pair_.mom_wx, whale_pair_.mom_wy, whale_pair_.mom_wz);
                const float sc = std::clamp(proj.scale * 1.65f, 0.95f, 1.58f);
                const uint8_t haze = static_cast<uint8_t>(std::min(115, proj.haze + 12));
                // 随起伏弧线自然微倾 + 全身波浪模式 (full_body_wave = true)
                const float mom_pitch = -std::sinf(whale_pair_.phase * 0.65f) * 0.08f;
                canvas.BlitSwimWave(wa->rgb565, wa->alpha, wa->width, wa->height,
                                    proj.sx, proj.sy, !whale_pair_.facing_right,
                                    whale_pair_.mom_wave, 4.4f * sc,
                                    sc, sc, water_haze_color_, haze, mom_pitch, true,
                                    clip_y0, clip_y1);
            }
        } else if (it.kind == RenderKind::kWhaleCalf) {
            const auto* wa = store.Get(assets::AssetId::kWhaleShark);
            if (wa && wa->rgb565 && wa->alpha) {
                const auto proj = Project3D(whale_pair_.calf_wx, whale_pair_.calf_wy, whale_pair_.calf_wz);
                const float sc = std::clamp(proj.scale * 0.68f, 0.36f, 0.68f);
                const uint8_t haze = static_cast<uint8_t>(std::min(100, proj.haze + 8));
                const float calf_pitch = std::sinf(whale_pair_.phase * 1.05f) * 0.11f;
                canvas.BlitSwimWave(wa->rgb565, wa->alpha, wa->width, wa->height,
                                    proj.sx, proj.sy, !whale_pair_.facing_right,
                                    whale_pair_.calf_wave, 3.2f * sc,
                                    sc, sc, water_haze_color_, haze, calf_pitch, true,
                                    clip_y0, clip_y1);
            }
        }
    }
}

void RealisticTank::RenderSmallElements(gfx::Canvas& canvas) const {
    uint16_t* fb = canvas.data();

    // 5.5 3D 投食颗粒（暖金焦糖色抗锯齿小颗粒，随深度雾化）
    for (const auto& p : food_) {
        if (!p.active) continue;
        const auto fp = Project3D(p.wx, p.wy, p.wz);
        if (fp.sx < 2 || fp.sx >= width_ - 2 || fp.sy < 12 || fp.sy >= height_ - 4) continue;
        const uint8_t haze = DepthHaze(p.wz);
        const uint16_t core_col = gfx::BlendRgb565(p.color, water_haze_color_, haze);
        const uint16_t rim_col = gfx::BlendRgb565(gfx::Rgb565(132, 82, 28), water_haze_color_, haze);
        const int px = static_cast<int>(fp.subpixel_x + 0.5f);
        const int py = static_cast<int>(fp.subpixel_y + 0.5f);
        uint16_t* row = fb + py * width_;
        row[px] = core_col;
        row[px + 1] = gfx::BlendRgb565(row[px + 1], rim_col, 190);
        fb[(py + 1) * width_ + px] = gfx::BlendRgb565(fb[(py + 1) * width_ + px], rim_col, 190);
        fb[(py + 1) * width_ + px + 1] = gfx::BlendRgb565(fb[(py + 1) * width_ + px + 1], rim_col, 110);
        if (fp.scale > 1.0f) {
            fb[(py - 1) * width_ + px] = gfx::BlendRgb565(fb[(py - 1) * width_ + px], core_col, 130);
            row[px - 1] = gfx::BlendRgb565(row[px - 1], rim_col, 120);
        }
    }

    // 5.6 3D 浮游阳光微尘（2x2 双线性亚像素 splat，直接内联写帧缓冲）
    const uint16_t dust_col = gfx::Rgb565(215, 245, 255);
    const auto splat_add = [&](float sx, float sy, uint16_t col, float alpha_f) {
        const int x0 = static_cast<int>(std::floor(sx));
        const int y0 = static_cast<int>(std::floor(sy));
        if (x0 < 0 || x0 + 1 >= width_ || y0 < 0 || y0 + 1 >= height_) return;
        const float fx = sx - static_cast<float>(x0);
        const float fy = sy - static_cast<float>(y0);
        const float inv_fx = 1.0f - fx;
        const float inv_fy = 1.0f - fy;
        const auto a00 = static_cast<uint8_t>(alpha_f * inv_fx * inv_fy);
        const auto a10 = static_cast<uint8_t>(alpha_f * fx * inv_fy);
        const auto a01 = static_cast<uint8_t>(alpha_f * inv_fx * fy);
        const auto a11 = static_cast<uint8_t>(alpha_f * fx * fy);
        uint16_t* r0 = fb + y0 * width_ + x0;
        uint16_t* r1 = r0 + width_;
        if (a00 > 2) r0[0] = gfx::AddRgb565(r0[0], col, a00);
        if (a10 > 2) r0[1] = gfx::AddRgb565(r0[1], col, a10);
        if (a01 > 2) r1[0] = gfx::AddRgb565(r1[0], col, a01);
        if (a11 > 2) r1[1] = gfx::AddRgb565(r1[1], col, a11);
    };
    for (const auto& d : dust_) {
        const auto dp = Project3D(d.wx, d.wy, d.wz);
        if (dp.subpixel_x < 0.0f || dp.subpixel_x >= static_cast<float>(width_ - 1) ||
            dp.subpixel_y < 14.0f || dp.subpixel_y >= static_cast<float>(height_ - 14)) continue;
        const float tw = std::max(0.0f, 0.45f + 0.55f * gfx::FastSin(elapsed_sec_ * 1.9f + d.phase));
        const float a = (130.0f - static_cast<float>(std::min<int>(90, dp.haze))) * tw;
        if (a > 12.0f) splat_add(dp.subpixel_x, dp.subpixel_y, dust_col, a);
    }

    // 6. 咬合闪光鳞片粒子（2x2 亚像素 splat + 1 px 速度方向拖尾）
    const auto splat_blend = [&](float sx, float sy, uint16_t col, float alpha_f) {
        const int x0 = static_cast<int>(std::floor(sx));
        const int y0 = static_cast<int>(std::floor(sy));
        if (x0 < 0 || x0 + 1 >= width_ || y0 < 0 || y0 + 1 >= height_) return;
        const float fx = sx - static_cast<float>(x0);
        const float fy = sy - static_cast<float>(y0);
        const float inv_fx = 1.0f - fx;
        const float inv_fy = 1.0f - fy;
        const auto a00 = static_cast<uint8_t>(alpha_f * inv_fx * inv_fy);
        const auto a10 = static_cast<uint8_t>(alpha_f * fx * inv_fy);
        const auto a01 = static_cast<uint8_t>(alpha_f * inv_fx * fy);
        const auto a11 = static_cast<uint8_t>(alpha_f * fx * fy);
        uint16_t* r0 = fb + y0 * width_ + x0;
        uint16_t* r1 = r0 + width_;
        if (a00 > 2) r0[0] = gfx::BlendRgb565(r0[0], col, a00);
        if (a10 > 2) r0[1] = gfx::BlendRgb565(r0[1], col, a10);
        if (a01 > 2) r1[0] = gfx::BlendRgb565(r1[0], col, a01);
        if (a11 > 2) r1[1] = gfx::BlendRgb565(r1[1], col, a11);
    };
    const uint16_t wake_col = biome_ == BiomeMode::kFreshwaterPlanted
        ? gfx::Rgb565(192, 221, 200) : gfx::Rgb565(177, 216, 235);
    for (const auto& p : wake_particles_) {
        if (p.life <= 0.0f) continue;
        const auto wp = Project3D(p.wx, p.wy, p.wz);
        const float opacity = (p.life / p.duration) *
                              std::clamp(1.0f - wp.haze * (1.0f / 115.0f), 0.28f, 1.0f);
        if (wp.sx < 1 || wp.sx >= width_ - 1 || wp.sy < 14 || wp.sy >= height_ - 2) continue;
        if (p.bubble) {
            const auto& sp = bubble_sprites_[0];
            const int half = sp.size >> 1;
            canvas.BlitRgba565(sp.rgb, sp.alpha, sp.size, sp.size, wp.sx - half, wp.sy - half,
                               false, static_cast<uint8_t>(opacity * 125.0f));
        } else {
            const float tail = 0.045f * (kFocalLen / p.wz);
            splat_blend(wp.subpixel_x - p.vx * tail, wp.subpixel_y + p.vy * tail,
                        wake_col, opacity * 42.0f);
            splat_blend(wp.subpixel_x, wp.subpixel_y, wake_col, opacity * 106.0f);
        }
    }
    for (const auto& p : flashes_) {
        if (!p.active) continue;
        const float a = 225.0f * (p.life / p.max_life);
        const float spd = std::sqrt(p.vx * p.vx + p.vy * p.vy);
        if (spd > 4.0f) {
            const float inv_spd = 1.0f / spd;
            splat_blend(p.x - p.vx * inv_spd, p.y - p.vy * inv_spd, p.color, a * 0.45f);
        }
        splat_blend(p.x, p.y, p.color, a);
    }

    // 7. 抗锯齿通透水泡（4 档预生成精灵，随上升缓慢膨胀）
    for (const auto& b : bubbles_) {
        if (!b.active) continue;
        const float rise = std::max(0.0f, b.start_y - b.y) / std::max(40.0f, b.start_y);
        const float radius = b.base_radius * (1.0f + rise * 0.40f);
        const int level = std::clamp(static_cast<int>(radius + 0.5f) - 1, 0, 3);
        const auto& sp = bubble_sprites_[level];
        const int half = sp.size >> 1;
        const int bx = static_cast<int>(b.x + 0.5f) - half;
        const int by = static_cast<int>(b.y + 0.5f) - half;
        const int sy0 = std::max(0, -by);
        const int sy1 = std::min(sp.size, height_ - by);
        const int sx0 = std::max(0, -bx);
        const int sx1 = std::min(sp.size, width_ - bx);
        for (int sy = sy0; sy < sy1; ++sy) {
            uint16_t* dst = fb + (by + sy) * width_ + bx;
            const int row_off = sy * sp.size;
            for (int sx = sx0; sx < sx1; ++sx) {
                const uint8_t a = sp.alpha[row_off + sx];
                if (a > 0) dst[sx] = gfx::BlendRgb565(dst[sx], sp.rgb[row_off + sx], a);
            }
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
