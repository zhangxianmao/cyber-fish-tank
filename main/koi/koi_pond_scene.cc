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
constexpr float kFoodNoticePx = 210.0f;
constexpr float kFoodCompetitionPx = 26.0f;
constexpr float kTapStartlePx = 18.0f;
constexpr float kBiteRadiusPx = 11.0f;
constexpr float kFoodBrakePx = 22.0f;
constexpr float kFoodFullBoostPx = 50.0f;
constexpr float kFoodThrustBoost = 0.24f;
constexpr float kFeedStartSeconds = 0.55f;
constexpr float kFoodStartThrustBoost = 0.08f;
constexpr float kFoodStartTailBoost = 0.18f;

constexpr float kShoreFadePx = 6.0f;
constexpr float kMistShoreFadePx = 12.0f;
constexpr uint16_t kSurfaceColor = gfx::Rgb565(144, 173, 170);
constexpr int kSurfaceAlphaFraction = 16;
constexpr int kSurfaceBlendScale = 256 * kSurfaceAlphaFraction;

float SoftPatch(float x, float y, float rx, float ry) {
    const float nx = x / rx;
    const float ny = y / ry;
    const float edge = std::max(0.0f, 1.0f - nx * nx - ny * ny);
    return edge * edge;
}

inline uint16_t BlendSurfacePixel(uint16_t pixel, unsigned alpha, unsigned dither) {
    const unsigned dst_weight = kSurfaceBlendScale - alpha;
    const unsigned green_dither = kSurfaceBlendScale - 1 - dither;
    const unsigned r = (((pixel >> 11) & 31) * dst_weight + (kSurfaceColor >> 11) * alpha + dither) / kSurfaceBlendScale;
    const unsigned g = (((pixel >> 5) & 63) * dst_weight + ((kSurfaceColor >> 5) & 63) * alpha + green_dither) / kSurfaceBlendScale;
    const unsigned b = ((pixel & 31) * dst_weight + (kSurfaceColor & 31) * alpha + dither) / kSurfaceBlendScale;
    return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

inline unsigned SurfaceDither(unsigned x, unsigned y) {
    // 每 2×2 像素各取一个阈值区间，按屏幕坐标打散位置和区间内取值。
    const unsigned pixel = (x & 1) + ((y & 1) << 1);
    uint32_t hash = (x >> 1) * 0x9E3779B9U ^ (y >> 1) * 0x85EBCA6BU;
    hash = (hash ^ (hash >> 16)) * 0x7FEB352DU;
    hash ^= hash >> 16;
    const unsigned bin = pixel ^ (hash >> 30);
    const unsigned offset = (hash >> (pixel * 6)) & 63;
    return (bin * 64 + offset) * kSurfaceAlphaFraction + kSurfaceAlphaFraction / 2;
}

inline float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

inline float WrapAngle(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

// 局部涟漪以定向天光描出波峰和波谷，每个像素独立合成。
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

        for (int x = min_x; x <= max_x; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) - cx;
            const float d2 = dx * dx + dy2;
            if (d2 < r_in2 || d2 > r_out2) continue;

            const float d = std::sqrtf(d2);
            const float rel = d - radius;
            const float u = 1.0f - std::fabs(rel) * inv_hw;
            const float env = u * u * amp_scale;
            if (env < 0.025f) continue;
            const float shore = store.SamplePixelShoreDistance(x, y);
            if (shore <= 0.0f) continue;

            const float wave = gfx::FastSin(rel * wave_freq);
            const float inv_d = 1.0f / d;
            const float nx = dx * inv_d;
            const float ny = dy * inv_d;

            // 定向庭院天光高光 + 背光波谷阴影
            const float sky_dot = (nx * 0.52f - ny * 0.85f);
            const float water = std::min(1.0f, shore / kShoreFadePx);
            const float shade = wave * (0.28f + 0.72f * sky_dot) * env * water;

            if (shade > 0.02f) {
                const uint8_t a = static_cast<uint8_t>(std::min(62.0f, shade * 128.0f));
                if (a >= 4) row[x] = gfx::AddRgb565(row[x], crest_col, a);
            } else if (shade < -0.02f) {
                const uint8_t a = static_cast<uint8_t>(std::min(46.0f, (-shade) * 100.0f));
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

    auto& store = KoiAssetStore::GetInstance();
    if (store.Init() != ESP_OK) {
        ESP_LOGE(kTag, "KoiAssetStore init failed");
        return false;
    }

    elapsed_sec_ = 0.0f;
    snapshot_.surface_tick = -1;
    InitSurfaceTiles(store);
    ambient_drop_timer_ = RandF(4.5f, 8.5f);
    drizzle_timer_ = 0.0f;
    drizzle_drops_left_ = 0;

    for (auto& p : pellets_) p.active = false;
    for (auto& r : ripples_) r.active = false;
    for (auto& s : sparkles_) s.active = false;
    for (auto& l : leaves_) l.active = false;

    SpawnInitialKoi();
    InitLotusCove();
    // 保留 1 片从右下红枫自然飘落的小红枫叶点缀水面
    SpawnDriftingLeaf(false);

    ESP_LOGI(kTag, "Chinese Koi Pond (Square 4-Corner Garden Pond) ready | Koi=%d/%d | Lotus=%d | DualRender=%s",
             ActiveKoiCount(), kMaxKoi, kMaxLotus, (worker_ && worker_->IsRunning()) ? "CPU0+CPU1" : "CPU0-only");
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

void KoiPondScene::PickOpenWaterPoint(float& out_x, float& out_y, float min_shore_dist) const {
    const auto& store = KoiAssetStore::GetInstance();
    for (int tries = 0; tries < 40; ++tries) {
        const float x = RandF(20.0f, static_cast<float>(width_ - 20));
        const float y = RandF(18.0f, static_cast<float>(height_ - 18));
        if (store.SampleShoreDistance(x, y) >= min_shore_dist) {
            out_x = x;
            out_y = y;
            return;
        }
    }
    out_x = 160.0f + RandF(-28.0f, 28.0f);
    out_y = 120.0f + RandF(-22.0f, 22.0f);
}

void KoiPondScene::InitLotusCove() {
    struct LotusPreset {
        KoiAssetId asset;
        float x;
        float y;
        float scale;
        float freq;
        float rot;
    };
    // 右上角与左下角假山旁的荷花与荷叶（远离池心主要投喂区域，鱼可从花叶下游过）
    static constexpr LotusPreset kPresets[kMaxLotus] = {
        {KoiAssetId::kLotusLarge,  232.0f,  46.0f, 0.90f, 0.07f,  0.4f},
        {KoiAssetId::kWaterLily,   252.0f,  34.0f, 0.84f, 0.11f,  0.9f},
        {KoiAssetId::kLotusSmall,  206.0f,  30.0f, 0.86f, 0.13f,  2.7f},
        {KoiAssetId::kLotusMedium, 264.0f,  66.0f, 0.86f, 0.10f,  1.9f},
        {KoiAssetId::kWaterLily,   282.0f,  92.0f, 0.78f, 0.12f,  1.4f},
        {KoiAssetId::kWaterLily,    62.0f, 178.0f, 0.84f, 0.10f, -0.6f},
        {KoiAssetId::kLotusSmall,   82.0f, 198.0f, 0.88f, 0.12f,  1.2f},
        {KoiAssetId::kLotusMedium, 104.0f, 214.0f, 0.82f, 0.08f, -1.8f},
    };
    for (int i = 0; i < kMaxLotus; ++i) {
        auto& l = lotus_[i];
        l.active = true;
        l.asset = kPresets[i].asset;
        l.base_x = kPresets[i].x;
        l.base_y = kPresets[i].y;
        l.x = l.base_x;
        l.y = l.base_y;
        l.base_rot = kPresets[i].rot;
        l.rot = l.base_rot;
        l.scale = kPresets[i].scale;
        l.phase = RandF(0.0f, kTwoPi);
        l.freq = kPresets[i].freq;
        l.kick_amp = 0.0f;
        l.kick_phase = 0.0f;
    }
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
        1,  // 大正三色（新增花色锦鲤，镜像斑纹）
        2,  // 昭和三色（新增花色锦鲤，镜像斑纹）
        0,  // 红白（新增花色锦鲤，镜像斑纹）
        1,  // 灵动小三色（新增花色锦鲤）
    };
    static constexpr float kInitialScale[kInitialKoi] = {
        0.58f, 0.56f, 0.54f, 0.53f, 0.52f, 0.50f, 0.52f, 0.54f,
        0.57f, 0.55f, 0.50f, 0.46f,
    };
    static constexpr float kInitialDepth[kInitialKoi] = {
        0.16f, 0.22f, 0.28f, 0.36f, 0.18f, 0.46f, 0.68f, 0.76f,
        0.14f, 0.20f, 0.24f, 0.30f,
    };
    static constexpr bool kInitialMirrorV[kInitialKoi] = {
        false, false, false, false, false, false, false, false,
        true, true, true, false,
    };

    const auto& store = KoiAssetStore::GetInstance();
    for (int i = 0; i < kMaxKoi; ++i) {
        koi_[i].active = false;
    }

    for (int i = 0; i < kInitialKoi; ++i) {
        auto& f = koi_[i];
        f.active = true;
        f.species = kInitialSpecies[i];
        f.mirror_v = kInitialMirrorV[i];
        float sx = 174.0f;
        float sy = 124.0f;
        float best_min_d2 = -1.0f;
        for (int tries = 0; tries < 48; ++tries) {
            float cx = 160.0f;
            float cy = 120.0f;
            PickOpenWaterPoint(cx, cy, 24.0f);
            float min_d2 = 1e9f;
            for (int j = 0; j < i; ++j) {
                const float dx = cx - koi_[j].node_x[0];
                const float dy = cy - koi_[j].node_y[0];
                const float d2 = dx * dx + dy * dy;
                if (d2 < min_d2) min_d2 = d2;
            }
            if (min_d2 >= 28.0f * 28.0f) {
                sx = cx;
                sy = cy;
                break;
            }
            if (min_d2 > best_min_d2) {
                best_min_d2 = min_d2;
                sx = cx;
                sy = cy;
            }
        }

        const float body_len = 108.0f * kInitialScale[i];
        float heading = RandF(-kPi, kPi);
        for (int tries = 0; tries < 12; ++tries) {
            const float tx = sx - std::cosf(heading) * body_len;
            const float ty = sy - std::sinf(heading) * body_len;
            if (store.SampleShoreDistance(tx, ty) >= 8.0f) break;
            heading = WrapAngle(heading + 0.55f);
        }

        const float local_depth = store.SamplePondDepth(sx, sy);
        const float init_depth = std::min(kInitialDepth[i], std::max(0.10f, local_depth * 0.90f));
        InitKoiSpine(f, sx, sy, heading, kInitialScale[i], init_depth);
        f.custom_wave_drive = true;
        f.state = (i % 4 == 3) ? KoiState::kGlide : KoiState::kCruise;
        f.state_timer = RandF(2.5f, 7.0f);
        f.base_speed = RandF(16.0f, 21.0f) * (1.12f - f.scale * 0.25f);
        f.speed = f.base_speed;
        f.target_speed = f.base_speed;
        f.target_beat_amp = (f.state == KoiState::kGlide) ? 0.08f : RandF(0.85f, 1.06f);
        f.target_beat_hz = RandF(0.95f, 1.30f);
        f.beat_amp = f.target_beat_amp;
        f.beat_hz = f.target_beat_hz;
        f.fin_left_ang = 0.52f;
        f.fin_right_ang = 0.52f;
        f.wave_phase = RandF(0.0f, kTwoPi);
        f.fin_phase = RandF(0.0f, kTwoPi);
        f.wander_angle = RandF(-1.0f, 1.0f);
        f.leader_idx = -1;
        f.leader_timer = 0.0f;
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
        PickOpenWaterPoint(lf.x, lf.y, 18.0f);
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
    for (int step = 0; step < 6; ++step) {
        const float d = store.SampleShoreDistance(fx, fy);
        if (d >= 10.0f) break;
        float gx = 0.0f, gy = 0.0f;
        store.SampleShoreGradient(fx, fy, gx, gy);
        const float push = std::max(6.0f, 12.0f - d);
        fx = std::clamp(fx + gx * push, 16.0f, static_cast<float>(width_ - 16));
        fy = std::clamp(fy + gy * push, 16.0f, static_cast<float>(height_ - 16));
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
        const float dist = RandF(3.0f, 15.0f);
        float px = std::clamp(fx + std::cosf(ang) * dist, 14.0f, static_cast<float>(width_ - 14));
        float py = std::clamp(fy + std::sinf(ang) * dist, 14.0f, static_cast<float>(height_ - 14));
        if (store.SampleShoreDistance(px, py) < 6.0f) {
            px = fx;
            py = fy;
        }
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
        const float d2 = dx * dx + dy * dy;
        if (d2 < kTapStartlePx * kTapStartlePx) {
            // 点到鱼头附近才短暂惊游，周围的鱼可立即追食。
            f.state = KoiState::kBurst;
            f.state_timer = RandF(0.40f, 0.60f);
            f.spook_timer = f.state_timer;
        } else if (d2 < kFoodNoticePx * kFoodNoticePx) {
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

void KoiPondScene::MeasureFishAvoidance(FishAvoidance (&avoidance)[kMaxKoi]) const {
    float forward_x[kMaxKoi] = {};
    float forward_y[kMaxKoi] = {};
    for (int i = 0; i < kMaxKoi; ++i) {
        if (!koi_[i].active) continue;
        forward_x[i] = std::cosf(koi_[i].heading);
        forward_y[i] = std::sinf(koi_[i].heading);
    }

    // 从全体鱼的帧初姿态探测头到鱼身的交汇，考虑两条鱼都在前进。
    constexpr int kBodyProbes[] = {0, 2, 4, 6, 8, kSpineNodes - 1};
    for (int i = 0; i < kMaxKoi; ++i) {
        const auto& fish = koi_[i];
        if (!fish.active) continue;
        const float fx = forward_x[i];
        const float fy = forward_y[i];
        const float look = 15.0f + fish.speed * 0.68f;
        for (int j = 0; j < kMaxKoi; ++j) {
            const auto& other = koi_[j];
            if (j == i || !other.active) continue;
            const float depth_delta = std::fabs(fish.depth - other.depth);
            if (depth_delta >= 0.17f) continue;
            const float ox = other.node_x[3] - fish.node_x[0];
            const float oy = other.node_y[3] - fish.node_y[0];
            const float broad_radius = look + 65.0f;
            if (ox * ox + oy * oy >= broad_radius * broad_radius) continue;

            const float dx = fx * look - forward_x[j] * other.speed * 0.45f;
            const float dy = fy * look - forward_y[j] * other.speed * 0.45f;
            const float inv_look2 = 1.0f / std::max(1.0f, dx * dx + dy * dy);
            const float radius = 8.0f + (fish.scale + other.scale) * 11.0f;
            const float radius2 = radius * radius;
            const float depth_weight = std::min(1.0f, (0.17f - depth_delta) / 0.09f);
            for (int node : kBodyProbes) {
                const float px = other.render_x[node] - fish.node_x[0];
                const float py = other.render_y[node] - fish.node_y[0];
                const float ahead = px * fx + py * fy;
                if (ahead < -3.0f) continue;
                const float t = std::clamp((px * dx + py * dy) * inv_look2, 0.0f, 1.0f);
                const float ex = px - dx * t;
                const float ey = py - dy * t;
                const float gap2 = ex * ex + ey * ey;
                if (gap2 >= radius2) continue;
                const float risk = (1.0f - gap2 / radius2) * (1.0f - 0.45f * t) * depth_weight;
                const float side = fx * py - fy * px;
                if (risk > std::fabs(avoidance[i].turn)) {
                    avoidance[i].turn = side > 2.0f ? -risk : risk;
                }
                const float near = std::clamp(1.0f - ahead / (look + radius * 0.5f), 0.0f, 1.0f);
                avoidance[i].brake = std::max(avoidance[i].brake, risk * near);
            }
        }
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
        PickOpenWaterPoint(rx, ry, 16.0f);
        EmitRipple(rx, ry, RandF(26.0f, 40.0f), RandF(19.0f, 25.0f), 145, true);
    }

    if (drizzle_drops_left_ > 0) {
        drizzle_timer_ -= dt_sec;
        if (drizzle_timer_ <= 0.0f) {
            drizzle_timer_ = RandF(0.22f, 0.48f);
            --drizzle_drops_left_;
            float rx = 160.0f, ry = 120.0f;
            PickOpenWaterPoint(rx, ry, 12.0f);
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

    // 4. 从帧初姿态探测避让，以及已经贴近每粒饵料的鱼。
    FishAvoidance avoidance[kMaxKoi] = {};
    MeasureFishAvoidance(avoidance);
    int food_competitors[kMaxPellets] = {};
    if (has_food) {
        for (int p = 0; p < kMaxPellets; ++p) {
            const auto& food = pellets_[p];
            if (!food.active) continue;
            for (const auto& fish : koi_) {
                if (!fish.active || fish.spook_timer > dt_sec) continue;
                const float dx = food.x - fish.node_x[0];
                const float dy = food.y - fish.node_y[0];
                if (dx * dx + dy * dy < kFoodCompetitionPx * kFoodCompetitionPx) ++food_competitors[p];
            }
        }
    }

    for (int i = 0; i < kMaxKoi; ++i) {
        auto& f = koi_[i];
        if (!f.active) continue;

        const float hx = f.node_x[0];
        const float hy = f.node_y[0];

        // 所有察觉饵料的鱼都可追食，只在近处轻微偏向竞争较少的颗粒。
        f.spook_timer = std::max(0.0f, f.spook_timer - dt_sec);
        int food_idx = -1;
        float best_d2 = 0.0f;
        float best_score = kFoodNoticePx * kFoodNoticePx;
        if (has_food && f.spook_timer <= 0.0f) {
            for (int p = 0; p < kMaxPellets; ++p) {
                const auto& food = pellets_[p];
                if (!food.active) continue;
                const float dx = food.x - hx;
                const float dy = food.y - hy;
                const float d2 = dx * dx + dy * dy;
                float score = d2;
                if (d2 >= kBiteRadiusPx * kBiteRadiusPx && d2 < 46.0f * 46.0f) {
                    const int others = food_competitors[p] - (d2 < kFoodCompetitionPx * kFoodCompetitionPx);
                    score += 55.0f * std::max(0, others);
                }
                if (score < best_score) {
                    food_idx = p;
                    best_d2 = d2;
                    best_score = score;
                }
            }
        }

        // 4.2 局部池深约束与深浅浮沉 + 行为状态机
        const float local_depth = store.SamplePondDepth(hx, hy);
        f.depth_timer -= dt_sec;
        if (food_idx >= 0) {
            // 上浮途中保留少量深度差，接近饵料才收敛到同一水面。
            const float approach_depth = std::clamp((best_d2 - 16.0f * 16.0f) / (40.0f * 40.0f), 0.0f, 1.0f);
            f.target_depth = 0.07f + (i % 3) * 0.05f * approach_depth;
        } else if (f.depth_timer <= 0.0f) {
            f.depth_timer = RandF(7.0f, 16.0f);
            const bool prefers_deep = (f.species == 6 || f.species == 7);
            f.target_depth = prefers_deep ? RandF(0.42f, 0.84f) : RandF(0.14f, 0.52f);
        }
        // 浅水卵石区限制不能深潜
        f.target_depth = std::min(f.target_depth, std::max(0.08f, local_depth * 0.92f));
        const bool depth_changing = std::fabs(f.target_depth - f.depth) > 0.10f;

        if (food_idx >= 0) {
            if (f.state != KoiState::kFeed) {
                f.state = KoiState::kFeed;
                f.state_timer = kFeedStartSeconds;
            }
        } else if (f.state == KoiState::kFeed) {
            f.state = KoiState::kHover;
            f.state_timer = RandF(1.6f, 3.2f);
        }

        f.state_timer -= dt_sec;
        if (f.state != KoiState::kFeed && f.state_timer <= 0.0f) {
            if (f.state == KoiState::kCruise) {
                const uint32_t roll = esp_random() % 100;
                if (roll < 42) {
                    f.state = KoiState::kGlide;
                    f.state_timer = RandF(1.2f, 2.8f);
                } else if (roll < 58 && f.avoid_dir == 0) {
                    f.state = KoiState::kHover;
                    f.state_timer = RandF(2.2f, 4.8f);
                } else if (roll < 68) {
                    f.state = KoiState::kBurst;
                    f.state_timer = RandF(0.8f, 1.35f);
                } else {
                    f.state = KoiState::kCruise;
                    f.state_timer = RandF(3.2f, 7.2f);
                }
            } else if (f.state == KoiState::kHover) {
                if (f.avoid_dir == 0 && (esp_random() % 100) < 30) {
                    f.state = KoiState::kTurn;
                    f.state_timer = RandF(1.1f, 1.6f);
                    f.turn_bias_dir = ((esp_random() & 1U) == 0) ? 1.0f : -1.0f;
                } else {
                    f.state = KoiState::kCruise;
                    f.state_timer = RandF(3.5f, 7.5f);
                }
            } else {
                f.state = KoiState::kCruise;
                f.state_timer = RandF(3.5f, 7.5f);
            }
        }

        // 4.4 目标航向：连续游荡转向（Reynolds Wander）+ 松散结伴跟随 + 觅食
        const float body_len = 108.0f * f.scale * (1.0f - f.depth * 0.13f);
        float desired_ang = f.heading;
        bool braking_for_food = false;
        float food_approach = 0.0f;

        if (food_idx >= 0) {
            auto& food = pellets_[food_idx];
            const float dx = food.x - hx;
            const float dy = food.y - hy;
            if (best_d2 < kBiteRadiusPx * kBiteRadiusPx) {
                food.active = false;
                EmitRipple(food.x, food.y, 36.0f, 26.0f, 185, true);
                EmitSplashSparkles(food.x, food.y);
                // 吃完进入短暂悬停或滑行品味，再决定下一方向
                f.state = ((esp_random() & 1U) == 0) ? KoiState::kHover : KoiState::kGlide;
                f.state_timer = RandF(1.4f, 2.6f);
                f.wander_angle = RandF(-0.9f, 0.9f);
            } else {
                desired_ang = std::atan2f(dy, dx);
                braking_for_food = best_d2 < kFoodBrakePx * kFoodBrakePx;
                if (best_d2 < 52.0f * 52.0f) {
                    food_approach = 1.0f - std::sqrtf(best_d2) / 52.0f;
                }
            }
        } else {
            // 松散结伴跟随：约 22% 概率跟随附近同深度领头鱼尾后 0.6 L
            if (f.leader_idx >= 0) {
                f.leader_timer -= dt_sec;
                const auto& ld = koi_[f.leader_idx];
                if (f.leader_timer <= 0.0f || !ld.active || std::fabs(ld.depth - f.depth) > 0.25f) {
                    f.leader_idx = -1;
                }
            } else if (f.state == KoiState::kCruise && (esp_random() % 240) == 0) {
                for (int j = 0; j < kMaxKoi; ++j) {
                    if (j == i || !koi_[j].active) continue;
                    if (std::fabs(koi_[j].depth - f.depth) > 0.22f) continue;
                    const float dx = koi_[j].node_x[0] - hx;
                    const float dy = koi_[j].node_y[0] - hy;
                    const float d2 = dx * dx + dy * dy;
                    if (d2 > 36.0f * 36.0f && d2 < 110.0f * 110.0f) {
                        f.leader_idx = static_cast<int8_t>(j);
                        f.leader_timer = RandF(5.5f, 13.0f);
                        break;
                    }
                }
            }

            if (f.leader_idx >= 0) {
                const auto& ld = koi_[f.leader_idx];
                const float tail_x = ld.node_x[kSpineNodes - 1] - std::cosf(ld.heading) * (0.45f * body_len);
                const float tail_y = ld.node_y[kSpineNodes - 1] - std::sinf(ld.heading) * (0.45f * body_len);
                desired_ang = std::atan2f(tail_y - hy, tail_x - hx);
            } else if (f.state == KoiState::kTurn) {
                desired_ang = WrapAngle(f.heading + f.turn_bias_dir * 1.65f);
            } else {
                // Reynolds Wander：在前方 1.5 L 处半径 0.6 L 的圆上平滑连续游荡（去掉死区！）
                f.wander_angle += RandF(-1.45f, 1.45f) * dt_sec;
                f.wander_angle *= std::max(0.0f, 1.0f - dt_sec * 0.45f);
                f.wander_angle = std::clamp(f.wander_angle, -1.35f, 1.35f);
                const float cx = hx + std::cosf(f.heading) * (1.5f * body_len);
                const float cy = hy + std::sinf(f.heading) * (1.5f * body_len);
                const float wx = cx + std::cosf(f.heading + f.wander_angle) * (0.6f * body_len);
                const float wy = cy + std::sinf(f.heading + f.wander_angle) * (0.6f * body_len);
                desired_ang = std::atan2f(wy - hy, wx - hx);
            }
        }

        float desired_turn = WrapAngle(desired_ang - f.heading) * 1.65f;

        // 抢食保持朝向食物，近身交会时才明显让位。
        const auto& avoid = avoidance[i];
        const bool feeding = f.state == KoiState::kFeed;
        const float urgency = std::clamp((avoid.brake - 0.16f) / 0.60f, 0.0f, 1.0f);
        const float yield_turn = avoid.turn * (feeding ? 0.40f + 0.60f * urgency : 1.0f);
        desired_turn = desired_turn * (1.0f - std::fabs(yield_turn)) + 1.7f * yield_turn;

        // 4.6 单向锁定施密特回差 SDF 避岸转向（消除边角左右横跳抽搐与急拧麻花）
        const float ca_h = std::cosf(f.heading);
        const float sa_h = std::sinf(f.heading);
        const float mid_probe = 0.48f * body_len;
        const float probe_dist = 0.90f * body_len;
        const float probe_x = hx + ca_h * probe_dist;
        const float probe_y = hy + sa_h * probe_dist;
        const float d_head = store.SampleShoreDistance(hx, hy);
        const float d_mid = store.SampleShoreDistance(hx + ca_h * mid_probe, hy + sa_h * mid_probe);
        const float d_probe = store.SampleShoreDistance(probe_x, probe_y);
        const float d_eff = std::min({d_probe, d_mid + 3.0f, d_head + 6.0f});
        const float safe_dist = 0.92f * body_len;

        if (d_eff > safe_dist + 10.0f) {
            f.avoid_dir = 0;
        } else if (d_eff < safe_dist) {
            // 仅在首次进入近岸区时锁定顺/逆时针单向转向侧，离开前绝不翻转符号
            if (f.avoid_dir == 0) {
                const float cx_vec = 160.0f - hx;
                const float cy_vec = 120.0f - hy;
                const float cross_center = ca_h * cy_vec - sa_h * cx_vec;
                f.avoid_dir = (cross_center >= 0.0f) ? 1 : -1;
            }

            // 近岸低速时切回平稳巡游，保持大圆弧游过弯道，不在边角停滞打摆子
            if (f.state == KoiState::kHover || f.state == KoiState::kTurn ||
                (f.state == KoiState::kGlide && f.speed < 12.0f)) {
                f.state = KoiState::kCruise;
                f.state_timer = RandF(3.0f, 5.5f);
            }

            // 连续融合头部梯度、前探点梯度与向心单位向量，完全消除墙角梯度 90° 跳变
            float gx_h = 0.0f, gy_h = 0.0f;
            float gx_p = 0.0f, gy_p = 0.0f;
            store.SampleShoreGradient(hx, hy, gx_h, gy_h);
            store.SampleShoreGradient(probe_x, probe_y, gx_p, gy_p);
            const float cx_vec = 160.0f - hx;
            const float cy_vec = 120.0f - hy;
            const float c_inv = 1.0f / std::max(1.0f, std::sqrtf(cx_vec * cx_vec + cy_vec * cy_vec));
            float gx = gx_h * 0.40f + gx_p * 0.35f + (cx_vec * c_inv) * 0.25f;
            float gy = gy_h * 0.40f + gy_p * 0.35f + (cy_vec * c_inv) * 0.25f;
            const float g_len = std::sqrtf(gx * gx + gy * gy);
            if (g_len > 1e-4f) {
                gx /= g_len;
                gy /= g_len;
            }

            // 由锁定的避障方向唯一确定切线方向（避免点积正负切线在 90° 迎岸时震荡）
            const float ad = static_cast<float>(f.avoid_dir);
            const float tx = ad * gy;
            const float ty = -ad * gx;

            const float w = std::clamp(1.0f - d_eff / safe_dist, 0.0f, 1.0f);
            const float head_dot_g = ca_h * gx + sa_h * gy;
            // 若头部已充分转朝开阔池心，平顺归并向法线驶离岸边
            const float tang_fade = std::clamp((0.72f - head_dot_g) / 0.35f, 0.0f, 1.0f);
            const float tang_w = (1.0f - w * w) * tang_fade;
            const float grad_w = (0.30f * w + 0.70f * w * w) + (1.0f - tang_fade) * 0.65f;
            const float dir_x = tx * tang_w + gx * grad_w;
            const float dir_y = ty * tang_w + gy * grad_w;
            const float dir_len = std::sqrtf(dir_x * dir_x + dir_y * dir_y);
            if (dir_len > 1e-4f) {
                const float shore_ang = std::atan2f(dir_y, dir_x);
                float err = WrapAngle(shore_ang - f.heading);
                // 靠近 ±π 背面切口时锁定按 avoid_dir 单侧转出，杜绝来回反跳
                if (std::fabs(err) > 2.05f && tang_fade > 0.15f) {
                    err = ad * std::fabs(err);
                }
                const float shore_turn = err * (1.40f + 0.75f * w);
                // 饵料在浅滩时，临近入口允许更贴岸；实际全身边界约束仍生效。
                const float headroom = std::clamp((d_head - 8.0f) / 6.0f, 0.0f, 1.0f);
                const float steer_w = w * (1.0f - 0.80f * food_approach * headroom);
                desired_turn = desired_turn * (1.0f - steer_w) + shore_turn * steer_w;
                if (w > 0.25f) {
                    f.wander_angle *= (1.0f - w * 0.55f);
                }
            }
        }

        // 4.7 严格速度受限最小转弯半径（r_min = 0.62 L，所有状态一致生效，杜绝原地急拧麻花）
        const float r_min = 0.62f * body_len;
        const bool turning_to_food = feeding && f.avoid_dir == 0;
        const float turn_rate_cap = turning_to_food ? 1.20f : 1.05f;
        const float turn_response = turning_to_food ? 4.2f : 3.2f;
        const float max_turn_rate = std::clamp(f.speed / std::max(20.0f, r_min), 0.18f, turn_rate_cap);
        desired_turn = std::clamp(desired_turn, -max_turn_rate, max_turn_rate);
        f.turn_rate += (desired_turn - f.turn_rate) * std::min(1.0f, dt_sec * turn_response);

        // 4.8 状态驱动的摆尾频率/幅度、推力-阻力速度耦合、胸鳍目标张角
        float tgt_fin_l = 0.52f;
        float tgt_fin_r = 0.52f;
        switch (f.state) {
            case KoiState::kCruise:
                f.target_beat_amp = 0.96f;
                f.target_beat_hz = 1.15f;
                tgt_fin_l = 0.50f + gfx::FastSin(f.fin_phase) * 0.06f;
                tgt_fin_r = 0.50f + gfx::FastSin(f.fin_phase) * 0.06f;
                break;
            case KoiState::kGlide:
                f.target_beat_amp = 0.08f;
                f.target_beat_hz = 1.05f;
                tgt_fin_l = 0.88f;
                tgt_fin_r = 0.88f;
                break;
            case KoiState::kBurst:
                f.target_beat_amp = 1.48f;
                f.target_beat_hz = 2.05f;
                tgt_fin_l = 0.22f;
                tgt_fin_r = 0.22f;
                break;
            case KoiState::kHover: {
                f.target_beat_amp = 0.24f;
                f.target_beat_hz = 0.48f;
                // 悬停时左右胸鳍交替划水（相位差 π，40°~60°）
                const float paddle = gfx::FastSin(f.fin_phase) * 0.18f;
                tgt_fin_l = 0.86f + paddle;
                tgt_fin_r = 0.86f - paddle;
                break;
            }
            case KoiState::kTurn:
                f.target_beat_amp = 0.85f;
                f.target_beat_hz = 1.05f;
                if (f.turn_rate >= 0.0f) {
                    // 右转：右鳍内侧张开刹车，左鳍外侧收起
                    tgt_fin_r = 1.14f;
                    tgt_fin_l = 0.26f;
                } else {
                    tgt_fin_l = 1.14f;
                    tgt_fin_r = 0.26f;
                }
                break;
            case KoiState::kFeed:
                if (braking_for_food) {
                    f.target_beat_amp = 0.42f;
                    f.target_beat_hz = 0.85f;
                    tgt_fin_l = 1.24f;
                    tgt_fin_r = 1.24f;
                } else {
                    f.target_beat_amp = 1.22f;
                    f.target_beat_hz = 1.65f;
                    tgt_fin_l = 0.34f;
                    tgt_fin_r = 0.34f;
                }
                break;
        }

        if (depth_changing) {
            f.target_beat_amp *= 1.12f;
        }
        // 转弯叠加内侧胸鳍微微张开辅助转向
        if (f.state == KoiState::kCruise || f.state == KoiState::kGlide) {
            if (f.turn_rate > 0.25f) {
                tgt_fin_r = std::max(tgt_fin_r, 0.96f);
                tgt_fin_l = std::min(tgt_fin_l, 0.36f);
            } else if (f.turn_rate < -0.25f) {
                tgt_fin_l = std::max(tgt_fin_l, 0.96f);
                tgt_fin_r = std::min(tgt_fin_r, 0.36f);
            }
        }

        const float fin_alpha = std::min(1.0f, dt_sec * 5.2f);
        f.fin_left_ang += (tgt_fin_l - f.fin_left_ang) * fin_alpha;
        f.fin_right_ang += (tgt_fin_r - f.fin_right_ang) * fin_alpha;

        const float brake = feeding ? std::clamp((avoid.brake - 0.33f) / 0.55f, 0.0f, 1.0f) : avoid.brake;
        constexpr float kBoostStart2 = kFoodBrakePx * kFoodBrakePx;
        constexpr float kBoostRange2 = kFoodFullBoostPx * kFoodFullBoostPx - kBoostStart2;
        const float pursuit = feeding ? std::clamp((best_d2 - kBoostStart2) / kBoostRange2, 0.0f, 1.0f) : 0.0f;
        // 起步的推力和摆尾增量一起淡出，近食或避让时提前收力。
        const float boost = pursuit * (1.0f - brake);
        const float start_boost = boost * std::max(0.0f, f.state_timer / kFeedStartSeconds);
        f.target_beat_amp += kFoodStartTailBoost * start_boost;

        // 推力-阻力速度模型：摆尾强推力大，滑行时推力消失自然减速
        const float size_factor = 1.12f - f.scale * 0.25f;
        const float c_thrust = 24.6f * size_factor;
        constexpr float c_drag = 1.45f;
        const float thrust_gain = kFoodThrustBoost * boost + kFoodStartThrustBoost * start_boost;
        const float thrust = c_thrust * f.beat_amp * f.beat_hz * (1.0f + thrust_gain);
        f.speed = std::max(1.4f, f.speed + (thrust - c_drag * f.speed) * dt_sec);
        const float speed_limit = brake > 0.0f ? 48.0f - 41.0f * brake : f.speed;
        if (f.speed > speed_limit) {
            f.speed += (speed_limit - f.speed) * std::min(1.0f, 5.0f * dt_sec);
        }

        // 推进骨骼并在物理脊柱与渲染脊柱的全 10 个节点上执行 SDF 防穿模约束（绝不甩尾穿岸）
        StepKoiSpine(f, dt_sec, &store);

        // 4.9 浅层锦鲤游动与冲刺分水尾波互动
        f.wake_timer -= dt_sec;
        if (f.wake_timer <= 0.0f) {
            const bool bursting = (f.state == KoiState::kBurst);
            f.wake_timer = bursting ? RandF(0.45f, 0.75f) : RandF(0.95f, 1.75f);
            const float tx = f.render_x[kSpineNodes - 2];
            const float ty = f.render_y[kSpineNodes - 2];
            if (f.depth < 0.36f && f.speed > 13.5f &&
                store.SampleShoreDistance(tx, ty) > 10.0f) {
                if (bursting) {
                    EmitRipple(tx, ty, 28.0f, 20.0f, 112, false);
                } else {
                    EmitRipple(tx, ty, RandF(18.0f, 26.0f), RandF(14.0f, 18.0f), 78, false);
                }
            }
        }
    }

    // 4.11 更新荷叶/睡莲微风轻摇与鱼掠过微晃动
    for (auto& l : lotus_) {
        if (!l.active) continue;
        l.phase += dt_sec * kTwoPi * l.freq;
        if (l.phase >= kTwoPi) l.phase -= kTwoPi;

        if (l.kick_amp > 0.01f) {
            l.kick_amp *= std::max(0.0f, 1.0f - dt_sec * 1.4f);
            l.kick_phase += dt_sec * kTwoPi * 1.15f;
        } else {
            l.kick_amp = 0.0f;
        }

        for (auto& f : koi_) {
            if (!f.active || f.depth > 0.36f) continue;
            const float dx = f.node_x[0] - l.base_x;
            const float dy = f.node_y[0] - l.base_y;
            if (dx * dx + dy * dy < 19.0f * 19.0f) {
                if (f.speed > 14.0f) {
                    l.kick_amp = std::max(l.kick_amp, 1.0f);
                } else if (f.state == KoiState::kCruise && (esp_random() % 180) == 0) {
                    f.state = KoiState::kHover;
                    f.state_timer = RandF(2.0f, 4.2f);
                }
            }
        }

        const float kick_off = l.kick_amp * gfx::FastSin(l.kick_phase);
        l.x = l.base_x + gfx::FastSin(l.phase) * 1.35f + kick_off * 1.1f;
        l.y = l.base_y + gfx::FastSin(l.phase + 1.57f) * 1.15f + kick_off * 0.7f;
        l.rot = l.base_rot + gfx::FastSin(l.phase * 0.8f + 0.5f) * 0.055f + kick_off * 0.04f;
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

void KoiPondScene::InitSurfaceTiles(const KoiAssetStore& store) {
    // 只在有岸线或浅水过渡的格子内逐像素采样 SDF。
    for (int row = 0; row < kSurfaceRows; ++row) {
        for (int col = 0; col < kSurfaceCols; ++col) {
            float min_dist = kMistShoreFadePx;
            float max_dist = 0.0f;
            for (int dy = 0; dy < kSurfaceTileSize; ++dy) {
                for (int dx = 0; dx < kSurfaceTileSize; ++dx) {
                    const int x = col * kSurfaceTileSize + dx;
                    const int y = row * kSurfaceTileSize + dy;
                    const float dist = store.SamplePixelShoreDistance(x, y);
                    min_dist = std::min(min_dist, dist);
                    max_dist = std::max(max_dist, dist);
                }
            }
            surface_tiles_[row][col] = max_dist <= 0.0f ? SurfaceTile::kLand
                : min_dist >= kMistShoreFadePx ? SurfaceTile::kWater : SurfaceTile::kShore;
        }
    }
}

void KoiPondScene::PrepareWaterSurface(RenderSnapshot& snap) const {
    constexpr float kSurfaceHz = 8.0f;
    const int tick = static_cast<int>(elapsed_sec_ * kSurfaceHz);
    if (snap.surface_tick == tick) return;
    snap.surface_tick = tick;
    const float t = tick / kSurfaceHz;

    const float mist_x0 = 70.0f + 7.0f * gfx::FastSin(t * 0.16f);
    const float mist_x1 = 269.0f + 6.0f * gfx::FastSin(t * 0.14f + 1.2f);
    const float mist_y0 = 44.0f + 2.5f * gfx::FastSin(t * 0.21f);
    const float mist_y1 = 35.0f + 2.0f * gfx::FastSin(t * 0.19f + 0.8f);
    const float sky_x = 155.0f + 8.0f * gfx::FastSin(t * 0.23f);
    const float sky_alpha = 4.5f + 1.0f * gfx::FastSin(t * 0.37f + 0.6f);

    for (int col = 0; col <= kSurfaceCols; ++col) {
        const float x = col * kSurfaceTileSize;
        const float dx0 = x - mist_x0;
        const float dx1 = x - mist_x1;
        const float drift_y0 = mist_y0 + dx0 * 0.12f + 5.0f * gfx::FastSin(dx0 * 0.065f - t * 0.29f);
        const float drift_y1 = mist_y1 - dx1 * 0.14f + 4.0f * gfx::FastSin(dx1 * 0.081f + t * 0.25f);
        const float wisps0 = 0.80f + 0.20f * gfx::FastSin(x * 0.079f - t * 0.33f);
        const float wisps1 = 0.82f + 0.18f * gfx::FastSin(x * 0.096f + t * 0.28f);
        for (int row = 0; row <= kSurfaceRows; ++row) {
            const float y = row * kSurfaceTileSize;
            const float sky = sky_alpha * SoftPatch(x - sky_x, y - 24.0f - (x - sky_x) * 0.08f, 142.0f, 84.0f);
            const float mist = 24.0f * wisps0 * SoftPatch(dx0, y - drift_y0, 70.0f, 30.0f)
                             + 21.0f * wisps1 * SoftPatch(dx1, y - drift_y1, 51.0f, 26.0f);
            const float alpha = sky + mist * (1.0f - sky / 256.0f);
            snap.surface_alpha[row][col] = static_cast<uint16_t>(alpha * kSurfaceAlphaFraction + 0.5f);
        }
    }
}

IRAM_ATTR void KoiPondScene::RenderWaterSurfaceBand(const RenderSnapshot& snap,
                                                  const KoiAssetStore& store,
                                                  int clip_y0, int clip_y1) const {
    auto& canvas = *snap.canvas;
    const int width = canvas.width();
    const int x_limit = std::min(width, kSurfaceCols * kSurfaceTileSize);
    const int y_limit = std::min({clip_y1, canvas.height(), kSurfaceRows * kSurfaceTileSize});
    uint16_t* const pixels = canvas.data();
    for (int y = std::max(0, clip_y0); y < y_limit; ++y) {
        uint16_t* const row = pixels + y * width;
        const int grid_y = y / kSurfaceTileSize;
        const int fy = y % kSurfaceTileSize;
        const auto& a0 = snap.surface_alpha[grid_y];
        const auto& a1 = snap.surface_alpha[grid_y + 1];
        for (int col = 0; col * kSurfaceTileSize < x_limit; ++col) {
            const SurfaceTile tile = surface_tiles_[grid_y][col];
            if (tile == SurfaceTile::kLand) continue;
            const int left = a0[col] * (kSurfaceTileSize - fy) + a1[col] * fy;
            const int right = a0[col + 1] * (kSurfaceTileSize - fy) + a1[col + 1] * fy;
            if ((left | right) == 0) continue;
            const int x0 = col * kSurfaceTileSize;
            const int x1 = std::min(x0 + kSurfaceTileSize, x_limit);
            int alpha_acc = left * kSurfaceTileSize;
            constexpr int kBilinearScale = kSurfaceTileSize * kSurfaceTileSize;
            for (int x = x0; x < x1; ++x, alpha_acc += right - left) {
                int alpha = (alpha_acc + kBilinearScale / 2) / kBilinearScale;
                if (tile == SurfaceTile::kShore && alpha > 0) {
                    const float dist = store.SamplePixelShoreDistance(x, y);
                    const float water = std::clamp(dist / kMistShoreFadePx, 0.0f, 1.0f);
                    const float fade = water * water * (3.0f - 2.0f * water);
                    alpha = static_cast<int>(alpha * fade + 0.5f);
                }
                if (alpha > 0) {
                    row[x] = BlendSurfacePixel(row[x], alpha, SurfaceDither(x, y));
                }
            }
        }
    }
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

    // 2. 局部涟漪上方叠加柔和天光与岸边薄雾。
    RenderRipplesBand(canvas, clip_y0, clip_y1);
    RenderWaterSurfaceBand(snap, store, clip_y0, clip_y1);
    RenderPelletsAndSparklesBand(canvas, clip_y0, clip_y1);

    // 4. 荷叶与睡莲（位于鱼与水波之上、前景假山之下，锦鲤可从叶底游过）
    for (const auto& l : lotus_) {
        if (!l.active) continue;
        const auto* sp = store.Get(l.asset);
        if (!sp) continue;
        RenderBotanicalBand(canvas, *sp, l.x, l.y, l.rot, l.scale, true, 255, clip_y0, clip_y1);
    }

    // 5. 从右下红枫偶落水面的零星飘叶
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

    // 6. 四角前景假山悬檐与右下红枫枝叶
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

    PrepareWaterSurface(snapshot_);

    // 上半区还有水面反光和薄雾，由 CPU0 绘制。CPU1 同时负责 LCD 刷屏。
    constexpr int kSplitY = 120;
    if (worker_ && worker_->IsRunning() &&
        worker_->Dispatch(BandWorkerEntry, const_cast<KoiPondScene*>(this), kSplitY, height_)) {
        RenderBand(snapshot_, 0, kSplitY);
        if (!worker_->WaitDone(1000)) {
            ESP_LOGE(kTag, "CPU1 render worker timed out on KoiPondScene!");
        }
    } else {
        RenderBand(snapshot_, 0, height_);
    }
}

}  // namespace koi
