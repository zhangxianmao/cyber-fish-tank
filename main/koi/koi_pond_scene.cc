#include "koi_pond_scene.h"
#include "koi_renderer.h"

#include <algorithm>
#include <cmath>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>

namespace koi {

namespace {

constexpr const char* kTag = "KoiPond";
constexpr float kPi = 3.1415927f;
constexpr float kTwoPi = 6.2831853f;
constexpr float kFoodNoticePx = 210.0f;
constexpr float kFoodShoreMarginPx = 15.0f;  /* 给满尺寸鱼头和贴图鼻尖留出进食空间 */
constexpr float kFoodBehindPenaltyPx = 15.0f;
constexpr float kFoodCompetitionPx = 26.0f;
constexpr float kFoodLockRadiusPx = 12.0f;
constexpr float kTapStartlePx = 18.0f;
constexpr float kMinKoiScale = 0.45f;
constexpr float kMaxKoiScale = 1.00f;
constexpr float kFeedGrowthStep = 0.01f;
constexpr float kHungerShrinkStep = 0.01f;
constexpr float kHungerIntervalSec = 60.0f;
constexpr float kFoodBrakePx = 14.0f;
constexpr float kFoodFullBoostPx = 50.0f;
constexpr float kFoodThrustBoost = 0.24f;
constexpr float kFeedStartSeconds = 0.55f;
constexpr float kFoodStartThrustBoost = 0.08f;
constexpr float kFoodStartTailBoost = 0.18f;

constexpr float kShoreFadePx = 6.0f;
constexpr float kSurfaceShoreFadePx = 10.0f;

// 4×4 有序 Bayer 抖动表（0..15），用于 5-bit 权重平滑消色带，无噪点、无网格感。
constexpr uint8_t kBayer4[4][4] = {
    { 0,  8,  2, 10},
    {12,  4, 14,  6},
    { 3, 11,  1,  9},
    {15,  7, 13,  5},
};

inline float Smoothstep(float edge0, float edge1, float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float Hash21(int ix, int iy) {
    uint32_t h = static_cast<uint32_t>(ix) * 374761393U ^ static_cast<uint32_t>(iy) * 668265263U;
    h = (h ^ (h >> 13)) * 1274126177U;
    h ^= h >> 16;
    return static_cast<float>(h & 0xFFFFU) * (1.0f / 65535.0f);
}

inline float ValueNoise2D(float x, float y) {
    const int ix = static_cast<int>(std::floorf(x));
    const int iy = static_cast<int>(std::floorf(y));
    const float fx = x - static_cast<float>(ix);
    const float fy = y - static_cast<float>(iy);
    const float ux = fx * fx * (3.0f - 2.0f * fx);
    const float uy = fy * fy * (3.0f - 2.0f * fy);
    const float a = Hash21(ix, iy);
    const float b = Hash21(ix + 1, iy);
    const float c = Hash21(ix, iy + 1);
    const float d = Hash21(ix + 1, iy + 1);
    return a + (b - a) * ux + (c - a) * uy + (a - b - c + d) * ux * uy;
}

float FbmNoise(float x, float y, int octaves) {
    float sum = 0.0f;
    float amp = 0.5f;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * ValueNoise2D(x, y);
        const float nx = 1.6f * x + 1.2f * y + 17.1f;
        const float ny = -1.2f * x + 1.6f * y + 9.2f;
        x = nx;
        y = ny;
        amp *= 0.5f;
    }
    return sum;
}

inline float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

inline float WrapAngle(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

// 计算画面中真实可见鼻尖前沿坐标及单位前向向量（贴图鼻尖前缘有 3 源像素透明留白）。
inline void ComputeKoiNoseTip(const KoiFish& fish, float& tip_x, float& tip_y,
                              float& fwd_x, float& fwd_y, float& out_eff_scale) {
    out_eff_scale = fish.scale * (1.0f - fish.depth * 0.13f);
    float fx = fish.render_x[0] - fish.render_x[1];
    float fy = fish.render_y[0] - fish.render_y[1];
    const float seg_d = std::sqrtf(fx * fx + fy * fy);
    if (seg_d > 1e-3f) {
        fx /= seg_d;
        fy /= seg_d;
    } else {
        fx = std::cosf(fish.heading);
        fy = std::sinf(fish.heading);
    }
    fwd_x = fx;
    fwd_y = fy;
    const float nose_pad = 3.0f * out_eff_scale;
    tip_x = fish.render_x[0] - fx * nose_pad;
    tip_y = fish.render_y[0] - fy * nose_pad;
}

// 判断食物是否与真实鱼嘴/鱼头区域碰撞：
// 正前方严格限制在 2.2 px 内（食物半径 1.5 px，杜绝隔空吞食），横向与纵深贴合真实鱼头轮廓。
inline bool IsPelletTouchingMouth(float tip_x, float tip_y, float fwd_x, float fwd_y,
                                  float eff_scale, float px, float py) {
    const float dx = px - tip_x;
    const float dy = py - tip_y;
    const float along = dx * fwd_x + dy * fwd_y;
    const float lat = std::fabs(dx * (-fwd_y) + dy * fwd_x);
    const float max_front = 2.2f;
    const float max_back = 9.0f * eff_scale;
    const float max_lat = 2.2f + 4.8f * eff_scale;
    return along <= max_front && along >= -max_back && lat <= max_lat;
}

/*
 * 函数名称：DrawPhysicalRippleBand
 * 输入参数：画布、水域、可选天光贴图及宽高、圆心与半径像素、强度、单双环和行区间
 * 返回参数：无
 * 功能介绍：按光照方向绘制涟漪的亮边、暗槽和碎光
 * 使用说明：仅修改当前分带内的水面像素
 */
IRAM_ATTR void DrawPhysicalRippleBand(gfx::Canvas& canvas, const KoiAssetStore& store,
                                      const uint8_t* ov_bytes, int ov_w, int ov_h,
                                      float cx, float cy, float radius, float max_radius,
                                      uint8_t peak_alpha, bool double_ring,
                                      int clip_y0, int clip_y1)
{
    if (radius < 3.0f || peak_alpha < 8) return;
    const float prog = std::clamp(radius / std::max(1.0f, max_radius), 0.0f, 1.0f);
    const float fade = std::min(1.0f, prog * 5.0f) * (1.0f - prog) * (1.0f - prog * 0.35f);
    if (fade < 0.04f) return;

    const float half_w = double_ring ? (6.2f + prog * 3.2f) : (4.5f + prog * 2.2f);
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
    const uint16_t crest_col = gfx::Rgb565(132, 178, 198);
    const uint16_t glint_col = gfx::Rgb565(255, 244, 208);
    const uint16_t trough_col = gfx::Rgb565(2, 8, 12);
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
            const float env = u * (1.5f - 0.5f * u) * amp_scale;
            if (env < 0.025f) continue;
            const float shore = store.SamplePixelShoreDistance(x, y);
            if (shore <= 0.0f) continue;

            const float wave = gfx::FastSin(rel * wave_freq);
            const float inv_d = 1.0f / d;
            const float nx = dx * inv_d;
            const float ny = dy * inv_d;

            // 太阳来自右上方 (0.76, -0.65)，仅在波峰肩部描出清脆亮线与暗槽。
            const float sky_dot = (nx * 0.76f - ny * 0.65f);
            const float water = std::min(1.0f, shore / kShoreFadePx);
            const float shade = wave * (0.42f + 0.58f * sky_dot) * env * water;

            if (shade > 0.035f) {
                const float shoulder = shade * (1.12f - 0.35f * shade);
                const uint8_t a = static_cast<uint8_t>(std::min(86.0f, shoulder * 188.0f));
                if (a >= 4) row[x] = gfx::AddRgb565(row[x], crest_col, a);
                if (ov_bytes && sky_dot > 0.72f && wave > 0.60f) {
                    const int ox = std::min(ov_w - 1, (x * ov_w) / w);
                    const int oy = std::min(ov_h - 1, (y * ov_h) / h);
                    const uint8_t sun4 = ov_bytes[(oy * ov_w + ox) * 2 + 1] & 0x0FU;
                    if (sun4 >= 4) {
                        const float sp = (sky_dot - 0.72f) * (wave - 0.60f) * env * water * (static_cast<float>(sun4) * (1.0f / 15.0f));
                        const uint8_t ga = static_cast<uint8_t>(std::min(155.0f, sp * 1150.0f));
                        if (ga >= 12) row[x] = gfx::AddRgb565(row[x], glint_col, ga);
                    }
                }
            } else if (shade < -0.025f) {
                const uint8_t a = static_cast<uint8_t>(std::min(42.0f, (-shade) * 80.0f));
                if (a >= 4) row[x] = gfx::BlendRgb565(row[x], trough_col, a);
            }
        }
    }
}

}  // namespace

KoiPondScene::~KoiPondScene() {
    if (overhead_map_) {
        heap_caps_free(overhead_map_);
        overhead_map_ = nullptr;
    }
}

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
    InitSurfaceTiles(store);
    InitOverheadMap(store);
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

/*
 * 函数名称：OnTouch
 * 输入参数：x、y 为屏幕触点的像素坐标
 * 返回参数：无
 * 功能介绍：将落点修正到可觅食水域，撒粮并激起涟漪
 * 使用说明：锦鲤池初始化完成后响应点按
 */
void KoiPondScene::OnTouch(int x, int y)
{
    const auto& store = KoiAssetStore::GetInstance();
    float fx = static_cast<float>(x);
    float fy = static_cast<float>(y);
    for (int step = 0; step < 6; ++step)
    {
        const float d = store.SampleShoreDistance(fx, fy);
        if (d >= kFoodShoreMarginPx)
        {
            break;
        }
        float gx = 0.0f;
        float gy = 0.0f;
        store.SampleShoreGradient(fx, fy, gx, gy);
        const float push = std::max(6.0f, kFoodShoreMarginPx + 2.0f - d);
        fx = std::clamp(fx + gx * push, 16.0f, static_cast<float>(width_ - 16));
        fy = std::clamp(fy + gy * push, 16.0f, static_cast<float>(height_ - 16));
    }

    /* 假山边缘的梯度可能指向屏外，受限后仍在岸上时沿触点到池心搜寻。 */
    if (store.SampleShoreDistance(fx, fy) < kFoodShoreMarginPx)
    {
        constexpr int steps = 32;
        for (int step = 1; step <= steps; ++step)
        {
            const float t = static_cast<float>(step) / steps;
            fx = x + (0.5f * width_ - x) * t;
            fy = y + (0.5f * height_ - y) * t;
            if (store.SampleShoreDistance(fx, fy) >= kFoodShoreMarginPx)
            {
                break;
            }
        }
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
        if (store.SampleShoreDistance(px, py) < kFoodShoreMarginPx)
        {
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
            const float broad_radius = look + 40.0f + other.scale * 55.0f;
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

/*
 * 函数名称：Update
 * 输入参数：dt_sec 为本帧经过的秒数，范围 0 到 0.1
 * 返回参数：无
 * 功能介绍：更新锦鲤的游动、追食、成长和水面事件
 * 使用说明：主循环在渲染前调用，按帧初姿态估算避让
 */
void KoiPondScene::Update(float dt_sec)
{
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
        const float px = p.x + (p.vx + gfx::FastSin(elapsed_sec_ * 1.7f + p.phase) * 1.3f) * dt_sec;
        const float py = p.y + (p.vy + gfx::FastSin(elapsed_sec_ * 1.4f + p.phase + 1.3f)) * dt_sec;
        if (store.SampleShoreDistance(px, py) >= kFoodShoreMarginPx)
        {
            p.x = px;
            p.y = py;
        }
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
        float prev_tip_x = hx;
        float prev_tip_y = hy;
        float prev_fwd_x = std::cosf(f.heading);
        float prev_fwd_y = std::sinf(f.heading);
        float prev_eff_scale = f.scale;
        ComputeKoiNoseTip(f, prev_tip_x, prev_tip_y, prev_fwd_x, prev_fwd_y, prev_eff_scale);

        // 连续 1 分钟未吃到食物则回落 0.01 体型，最低不低于 kMinKoiScale
        f.hunger_timer += dt_sec;
        while (f.hunger_timer >= kHungerIntervalSec) {
            f.hunger_timer -= kHungerIntervalSec;
            f.target_scale = std::max(kMinKoiScale, f.target_scale - kHungerShrinkStep);
        }

        /* 视野内同时考虑距离、鱼嘴朝向和近处竞争。 */
        f.spook_timer = std::max(0.0f, f.spook_timer - dt_sec);
        int food_idx = -1;
        float best_d2 = 0.0f;
        float best_score = 0.0f;
        if (has_food && f.spook_timer <= 0.0f) {
            for (int p = 0; p < kMaxPellets; ++p) {
                const auto& food = pellets_[p];
                if (!food.active) continue;
                const float dx = food.x - prev_tip_x;
                const float dy = food.y - prev_tip_y;
                const float d2 = dx * dx + dy * dy;
                /* 距离接近时优先选择嘴前的颗粒，避免为身后略近的一粒反复掉头。 */
                const float ahead = dx * prev_fwd_x + dy * prev_fwd_y;
                const float behind = std::max(0.0f, -ahead);
                float score = d2 + std::min(kFoodBehindPenaltyPx * kFoodBehindPenaltyPx,
                                            behind * behind);
                if (d2 >= kFoodLockRadiusPx * kFoodLockRadiusPx && d2 < 46.0f * 46.0f) {
                    const int others = food_competitors[p] - (d2 < kFoodCompetitionPx * kFoodCompetitionPx);
                    score += 55.0f * std::max(0, others);
                }
                if (d2 < kFoodNoticePx * kFoodNoticePx && (food_idx < 0 || score < best_score))
                {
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
        float food_dist = 0.0f;

        if (food_idx >= 0) {
            const auto& food = pellets_[food_idx];
            const float dx = food.x - prev_tip_x;
            const float dy = food.y - prev_tip_y;
            desired_ang = std::atan2f(dy, dx);
            food_dist = std::sqrtf(best_d2);
            braking_for_food = food_dist < kFoodBrakePx;
        } else {
            // 松散结伴跟随：约 22% 概率跟随附近同深度领头鱼尾后 0.6 L
            if (f.state == KoiState::kTurn)
            {
                f.leader_idx = -1;
            }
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

        const bool feeding = f.state == KoiState::kFeed;
        const float close_fade = feeding ? Smoothstep(8.0f, 30.0f, food_dist) : 1.0f;
        float aim_err = WrapAngle(desired_ang - f.heading);
        /* 正后方目标跨过 ±π 时延续已开始的转向，避免左右反复切换。 */
        if (feeding && std::fabs(aim_err) > 2.80f && std::fabs(f.turn_rate) > 0.4f)
        {
            aim_err = std::copysign(std::fabs(aim_err), f.turn_rate);
        }
        const float aim_gain = feeding ? 6.0f - 2.5f * close_fade : 1.65f;
        float desired_turn = aim_err * aim_gain;

        // 抢食保持朝向食物，临门咬食阶段淡出鱼间避让防止同伴挤偏嘴位。
        const auto& avoid = avoidance[i];
        const float urgency = std::clamp((avoid.brake - 0.16f) / 0.60f, 0.0f, 1.0f);
        const float yield_turn = avoid.turn *
            (feeding ? (0.23f + 0.38f * urgency) * close_fade : 1.0f);
        desired_turn = desired_turn * (1.0f - std::fabs(yield_turn)) + 1.7f * yield_turn;

        // 4.6 单向锁定施密特回差 SDF 避岸转向（消除边角左右横跳抽搐与急拧麻花）
        // 池塘 SDF 最大饱和距离为 63.5 px，对大体型鱼封顶探测/安全距离确保在池心仍能正常解锁转向。
        const float ca_h = std::cosf(f.heading);
        const float sa_h = std::sinf(f.heading);
        /* 追食按当前速度预判，避免远探点越过饵料后把浅滩误判为必须绕开的障碍。 */
        const float probe_dist = feeding
            ? std::min(12.0f + 0.55f * f.speed, food_dist)
            : std::min(62.0f, 0.90f * body_len);
        const float mid_probe = feeding ? 0.5f * probe_dist : std::min(34.0f, 0.48f * body_len);
        const float probe_x = hx + ca_h * probe_dist;
        const float probe_y = hy + sa_h * probe_dist;
        const float d_head = store.SampleShoreDistance(hx, hy);
        const float d_mid = store.SampleShoreDistance(hx + ca_h * mid_probe, hy + sa_h * mid_probe);
        const float d_probe = store.SampleShoreDistance(probe_x, probe_y);
        const float d_eff = std::min({d_probe, d_mid + 3.0f, d_head + 6.0f});
        const float safe_dist = feeding ? 12.0f + 8.0f * f.scale
                                        : std::min(50.0f, 0.92f * body_len);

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
                const float steer_w = feeding ? w * close_fade : w;
                desired_turn = desired_turn * (1.0f - steer_w) + shore_turn * steer_w;
                if (w > 0.25f) {
                    f.wander_angle *= (1.0f - w * 0.55f);
                }
            }
        }

        /* 4.7 巡游按弧线跟随，掉头和抢食由胸鳍辅助，低速也能转过身。 */
        const float small_ratio = std::clamp(
            (kMaxKoiScale - f.scale) / (kMaxKoiScale - kMinKoiScale), 0.0f, 1.0f);
        const bool pivot = f.state == KoiState::kTurn;
        const float cruise_radius = std::min(35.0f, 0.57f * body_len);
        float max_turn_rate = std::clamp(f.speed / cruise_radius, 0.32f, 1.35f);
        float turn_response = 4.2f;
        if (feeding)
        {
            max_turn_rate = 2.55f + 0.45f * small_ratio + 0.55f * (1.0f - close_fade);
            turn_response = 9.0f + 3.0f * (1.0f - close_fade);
        }
        else if (pivot)
        {
            max_turn_rate = 2.15f;
            turn_response = 7.0f;
        }
        desired_turn = std::clamp(desired_turn, -max_turn_rate, max_turn_rate);
        f.turn_rate += (desired_turn - f.turn_rate) * std::min(1.0f, dt_sec * turn_response);

        /* 侧后方先刹车弯身，对准后才恢复冲刺。近嘴时更早收力。 */
        const float turn_brake = feeding
            ? Smoothstep(0.24f, 1.48f, std::fabs(aim_err) + 0.35f * (1.0f - close_fade))
            : 0.0f;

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
                    // 体型越小追食摆尾越急促灵动，体型越大越沉稳从容
                    f.target_beat_amp = 1.12f + 0.14f * small_ratio;
                    f.target_beat_hz = 1.60f + 0.22f * small_ratio;
                    tgt_fin_l = 0.34f;
                    tgt_fin_r = 0.34f;
                }
                break;
        }

        if (feeding)
        {
            const float rudder = Smoothstep(0.35f, 2.0f, std::fabs(f.turn_rate));
            const float inner = 1.16f * rudder;
            const float outer = 0.30f * rudder;
            tgt_fin_l = tgt_fin_l * (1.0f - rudder) + (f.turn_rate > 0.0f ? outer : inner);
            tgt_fin_r = tgt_fin_r * (1.0f - rudder) + (f.turn_rate > 0.0f ? inner : outer);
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

        const float brake = feeding ? std::clamp((avoid.brake - 0.33f) / 0.55f, 0.0f, 1.0f) * close_fade : avoid.brake;
        constexpr float kBoostStart2 = kFoodBrakePx * kFoodBrakePx;
        constexpr float kBoostRange2 = kFoodFullBoostPx * kFoodFullBoostPx - kBoostStart2;
        const float pursuit = feeding ? std::clamp((best_d2 - kBoostStart2) / kBoostRange2, 0.0f, 1.0f) : 0.0f;
        // 起步的推力和摆尾增量一起淡出，近食或避让时提前收力。
        const float boost = pursuit * (1.0f - brake) * (1.0f - turn_brake);
        const float start_boost = boost * std::max(0.0f, f.state_timer / kFeedStartSeconds);
        f.target_beat_amp += kFoodStartTailBoost * start_boost;

        // 推力-阻力速度模型：摆尾强推力大，滑行时推力消失自然减速；追食时体型越小推进越快
        const float size_factor = 1.12f - f.scale * 0.25f;
        const float feed_size_scale = (feeding && !braking_for_food) ? (1.03f + 0.05f * small_ratio) : 1.0f;
        const float c_thrust = 24.6f * size_factor * feed_size_scale;
        constexpr float c_drag = 1.45f;
        const float thrust_gain = kFoodThrustBoost * boost + kFoodStartThrustBoost * start_boost;
        const float thrust = c_thrust * f.beat_amp * f.beat_hz * (1.0f + thrust_gain);
        f.speed = std::max(1.4f, f.speed + (thrust - c_drag * f.speed) * dt_sec);
        const float speed_limit = brake > 0.0f ? 54.0f - 47.0f * brake : f.speed;
        if (f.speed > speed_limit) {
            f.speed += (speed_limit - f.speed) * std::min(1.0f, 5.0f * dt_sec);
        }

        if (feeding)
        {
            const float approach_limit = 6.0f + 1.45f * food_dist;
            const float corner_limit = 54.0f - 48.0f * turn_brake;
            const float limit = std::min(approach_limit, corner_limit);
            f.speed -= std::max(0.0f, f.speed - limit) * std::min(1.0f, 9.0f * dt_sec);
        }

        // 推进骨骼并在物理脊柱与渲染脊柱的全 10 个节点上执行 SDF 防穿模约束（绝不甩尾穿岸）
        StepKoiSpine(f, dt_sec, &store);

        // 4.85 真实鱼嘴-食物碰撞判定（含近嘴口微弱吸食水流，既紧贴鱼嘴绝不隔空吞食又精准吃光）
        if (has_food && f.spook_timer <= 0.0f) {
            float tip_x = f.render_x[0];
            float tip_y = f.render_y[0];
            float fwd_x = std::cosf(f.heading);
            float fwd_y = std::sinf(f.heading);
            float cur_eff_scale = f.scale;
            ComputeKoiNoseTip(f, tip_x, tip_y, fwd_x, fwd_y, cur_eff_scale);
            const float mid_tip_x = 0.5f * (prev_tip_x + tip_x);
            const float mid_tip_y = 0.5f * (prev_tip_y + tip_y);

            for (int p = 0; p < kMaxPellets; ++p) {
                auto& food = pellets_[p];
                if (!food.active) continue;

                // 嘴部正前方极近处（<= 10 px）产生微弱吸食水流，模拟锦鲤张口吸粮
                if (feeding) {
                    const float dx = food.x - tip_x;
                    const float dy = food.y - tip_y;
                    const float along = dx * fwd_x + dy * fwd_y;
                    const float lat = std::fabs(dx * (-fwd_y) + dy * fwd_x);
                    if (along > 1.0f && along < 10.0f && lat < 6.5f) {
                        const float d = std::max(1.0f, std::sqrtf(dx * dx + dy * dy));
                        const float pull = std::min(d, 26.0f * dt_sec);
                        food.x -= (dx / d) * pull;
                        food.y -= (dy / d) * pull;
                    }
                }

                if (IsPelletTouchingMouth(tip_x, tip_y, fwd_x, fwd_y, cur_eff_scale, food.x, food.y) ||
                    IsPelletTouchingMouth(mid_tip_x, mid_tip_y, fwd_x, fwd_y, cur_eff_scale, food.x, food.y)) {
                    food.active = false;
                    f.hunger_timer = 0.0f;
                    f.target_scale = std::min(kMaxKoiScale, f.target_scale + kFeedGrowthStep);
                    EmitRipple(food.x, food.y, 36.0f, 26.0f, 185, true);
                    EmitSplashSparkles(food.x, food.y);
                    // 吃完进入短暂悬停或滑行品味，再决定下一方向
                    f.state = ((esp_random() & 1U) == 0) ? KoiState::kHover : KoiState::kGlide;
                    f.state_timer = RandF(1.4f, 2.6f);
                    f.wander_angle = RandF(-0.9f, 0.9f);
                    break;
                }
            }
        }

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
    // 覆盖全池 320×240 水域，只在跨岸线过渡格内逐像素采样 SDF。
    for (int row = 0; row < kSurfaceRows; ++row) {
        for (int col = 0; col < kSurfaceCols; ++col) {
            float min_dist = kSurfaceShoreFadePx;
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
                : min_dist >= kSurfaceShoreFadePx ? SurfaceTile::kWater : SurfaceTile::kShore;
        }
    }
}

/*
 * 函数名称：InitOverheadMap
 * 输入参数：store 提供池岸距离场
 * 返回参数：无
 * 功能介绍：生成树冠、天空及阳光分布贴图
 * 使用说明：场景初始化时调用，分配失败时跳过水面倒影
 */
void KoiPondScene::InitOverheadMap(const KoiAssetStore& store)
{
    const size_t bytes = static_cast<size_t>(kOverheadWidth) * kOverheadHeight * sizeof(OverheadTexel);
    if (!overhead_map_) {
        // 120×90×2 = 21.6 KB 常驻内部 SRAM：保留清透晴空天窗与幽绿树冠双色层次且零 PSRAM 访问。
        overhead_map_ = static_cast<OverheadTexel*>(heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!overhead_map_) {
            overhead_map_ = static_cast<OverheadTexel*>(heap_caps_malloc(bytes, MALLOC_CAP_8BIT));
        }
    }
    if (!overhead_map_) {
        ESP_LOGW(kTag, "Failed to allocate OverheadMap (%u B), surface reflections disabled",
                 static_cast<unsigned>(bytes));
        return;
    }

    // 参考 deskworlds OVERHEAD_FRAG / SUN_FRAG：
    // 强化“浓密幽绿树荫 vs 清透蔚蓝天窗”对比，让头顶庭院枝叶倒影轮廓更鲜明自然。
    for (int oy = 0; oy < kOverheadHeight; ++oy) {
        const int sy = (oy * 240 + 120) / kOverheadHeight;
        const float py = (static_cast<float>(oy) / static_cast<float>(kOverheadHeight) - 0.5f) * 2.2f;
        for (int ox = 0; ox < kOverheadWidth; ++ox) {
            const int sx = (ox * 320 + 160) / kOverheadWidth;
            const float px = (static_cast<float>(ox) / static_cast<float>(kOverheadWidth) - 0.5f) * 2.93f;

            // 双层有机域扭曲，模拟微风枝叶错落轮廓
            const float wx = px + 0.28f * (FbmNoise(px * 1.1f + 1.3f, py * 1.1f + 4.7f, 2) - 0.5f);
            const float wy = py + 0.28f * (FbmNoise(px * 1.1f + 8.2f, py * 1.1f + 2.1f, 2) - 0.5f);

            const float canopy_n = FbmNoise(wx * 0.74f + 3.7f, wy * 0.74f + 1.9f, 4);
            const float open = 1.0f - Smoothstep(0.35f, 0.52f, canopy_n);
            const float rx = 0.6f * wx - 0.8f * wy;
            const float ry = 0.8f * wx + 0.6f * wy;
            const float holes = FbmNoise(rx * 3.1f + 7.0f, ry * 3.1f + 7.0f, 3)
                              + 0.22f * (ValueNoise2D(wx * 11.0f + 2.0f, wy * 11.0f + 2.0f) - 0.5f);
            /* 保留树荫，扩大池心能映出天空的过渡带。 */
            float leaf = Smoothstep(0.42f, 0.68f, holes + (1.0f - open) * 0.36f);

            // 池岸与四角垂荫自然收暗（hush），池心留出清亮天窗
            const float shore = store.SamplePixelShoreDistance(sx, sy);
            const float shore_hush = 1.0f - Smoothstep(2.0f, 26.0f, shore);
            const float edge_hush = std::max(Smoothstep(0.64f, 0.94f, std::fabs(px / 1.465f)),
                                             Smoothstep(0.62f, 0.94f, std::fabs(py / 1.1f)));
            const float hush = std::max(shore_hush * 0.92f, edge_hush * 0.80f);
            leaf = std::max(leaf, hush);

            // 天空云影层次与阳光穿透斑块
            const float sky = FbmNoise(px * 0.95f + 3.0f, py * 0.95f + 3.0f, 3);
            const float qx = wx + 0.36f;
            const float qy = wy - 0.28f;
            const float sx_rot = (0.8f * qx + 0.6f * qy) * 0.74f + 3.7f;
            const float sy_rot = (-0.6f * qx + 0.8f * qy) * 0.74f + 1.9f;
            const float sun_n = FbmNoise(sx_rot, sy_rot, 3);
            const float sun = (1.0f - Smoothstep(0.32f, 0.50f, sun_n)) * (1.0f - hush * 0.86f);

            const uint8_t sky4 = static_cast<uint8_t>(std::clamp(sky * 15.0f + 0.5f, 0.0f, 15.0f));
            const uint8_t sun4 = static_cast<uint8_t>(std::clamp(sun * 15.0f + 0.5f, 0.0f, 15.0f));
            overhead_map_[oy * kOverheadWidth + ox] = {
                static_cast<uint8_t>(std::clamp(leaf * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8_t>((sky4 << 4) | sun4),
            };
        }
    }
}

/*
 * 函数名称：PrepareWaterSurface
 * 输入参数：snap 用于保存本帧时间、微风偏移和坡度网格
 * 返回参数：无
 * 功能介绍：合成风浪与贴近水面的锦鲤引起的分水波
 * 使用说明：分带渲染开始前调用一次，随后双核只读
 */
void KoiPondScene::PrepareWaterSurface(RenderSnapshot& snap) const
{
    /* 微风偏移保留 6 位小数，与波面斜率合并后再取整，避免整片树影同步跳动。 */
    const float t = elapsed_sec_;
    snap.surface_time = t;
    snap.breeze_dx = static_cast<int>(std::lroundf(1.6f * 64.0f * gfx::FastSin(t * 0.29f)));
    snap.breeze_dy = static_cast<int>(std::lroundf(1.3f * 64.0f * gfx::FastSin(t * 0.24f + 1.57f)));

    /* 四组不同方向的行波和缓慢移动的阵风。 */
    for (int row = 0; row <= kSurfaceRows; ++row) {
        const float py = (static_cast<float>(row * kSurfaceTileSize) / 240.0f - 0.5f) * 2.2f;
        for (int col = 0; col <= kSurfaceCols; ++col) {
            const float px = (static_cast<float>(col * kSurfaceTileSize) / 320.0f - 0.5f) * 2.93f;

            const float wx = px + 0.24f * gfx::FastSin(py * 2.1f + t * 0.34f)
                                + 0.11f * gfx::FastSin(px * 3.4f - py * 2.7f - t * 0.41f);
            const float wy = py + 0.24f * gfx::FastSin(px * 1.9f - t * 0.28f + 1.3f)
                                + 0.11f * gfx::FastSin(px * 3.0f + py * 3.5f + t * 0.36f);

            const float w0 = gfx::FastSin((wx * 0.92f + wy * 0.39f) * 10.8f - t * 1.95f);
            const float w1 = gfx::FastSin((wx * -0.50f + wy * 0.87f) * 14.6f - t * 2.45f + 1.3f);
            const float w2 = gfx::FastSin((wx * 0.26f - wy * 0.97f) * 18.8f - t * 2.95f + 4.1f);
            const float w3 = gfx::FastSin((wx * 0.71f + wy * 0.71f) * 5.4f - t * 1.20f + 0.7f);

            const float gx = 0.92f * 0.34f * w0 - 0.50f * 0.28f * w1 + 0.26f * 0.20f * w2 + 0.71f * 0.44f * w3;
            const float gy = 0.39f * 0.34f * w0 + 0.87f * 0.28f * w1 - 0.97f * 0.20f * w2 + 0.71f * 0.44f * w3;

            const float g_wave = 0.5f + 0.5f * gfx::FastSin(px * 1.35f + py * 0.85f - t * 0.38f)
                                             * gfx::FastSin(px * 0.75f - py * 1.45f + t * 0.27f + 0.9f);
            const float gust = 0.48f + 1.12f * g_wave;

            snap.slope_x[row][col] = static_cast<int16_t>(std::clamp(gx * gust * 144.0f, -224.0f, 224.0f));
            snap.slope_y[row][col] = static_cast<int16_t>(std::clamp(gy * gust * 144.0f, -224.0f, 224.0f));
        }
    }

    /* 浅水鱼从两肩向后分水，局部改变倒影和碎光，共用双核渲染前的坡度网格。 */
    for (const auto& fish : koi_)
    {
        if (!fish.active || fish.depth >= 0.40f || fish.speed <= 10.0f)
        {
            continue;
        }
        const float strength = Smoothstep(10.0f, 36.0f, fish.speed) *
            (1.0f - Smoothstep(0.08f, 0.40f, fish.depth));
        const float hx = fish.render_x[0];
        const float hy = fish.render_y[0];
        const float fx = std::cosf(fish.heading);
        const float fy = std::sinf(fish.heading);
        const float length = 26.0f + 24.0f * fish.scale;
        const float reach = length + 12.0f;
        const int left = std::max(0, static_cast<int>((hx - reach) / kSurfaceTileSize));
        const int right = std::min(kSurfaceCols, static_cast<int>((hx + reach) / kSurfaceTileSize));
        const int top = std::max(0, static_cast<int>((hy - reach) / kSurfaceTileSize));
        const int bottom = std::min(kSurfaceRows, static_cast<int>((hy + reach) / kSurfaceTileSize));
        for (int row = top; row <= bottom; ++row)
        {
            for (int col = left; col <= right; ++col)
            {
                const float dx = col * kSurfaceTileSize - hx;
                const float dy = row * kSurfaceTileSize - hy;
                const float back = -(dx * fx + dy * fy);
                if (back <= -12.0f || back >= length)
                {
                    continue;
                }
                const float side = dy * fx - dx * fy;
                const float edge = std::fabs(side) - (9.0f * fish.scale + 0.45f * back);
                const float ridge = std::max(0.0f, 1.0f - std::fabs(edge) / 15.0f);
                const float envelope = Smoothstep(-12.0f, 4.0f, back) * (1.0f - back / length);
                const float slope = 105.0f * strength * ridge * envelope;
                const float lateral = slope * std::clamp(side * 0.125f, -1.0f, 1.0f);
                auto& sx = snap.slope_x[row][col];
                auto& sy = snap.slope_y[row][col];
                sx = std::clamp(sx + static_cast<int>(0.45f * fx * slope - fy * lateral), -224, 224);
                sy = std::clamp(sy + static_cast<int>(0.45f * fy * slope + fx * lateral), -224, 224);
            }
        }
    }
}

/*
 * 函数名称：RenderWaterSurfaceBand
 * 输入参数：snap 为帧快照，store 为资源库，行范围左闭右开
 * 返回参数：无
 * 功能介绍：根据波面斜率采样树影和天光，合成水面倒影
 * 使用说明：鱼体绘制后调用，按水平相邻两像素混色
 */
IRAM_ATTR void KoiPondScene::RenderWaterSurfaceBand(const RenderSnapshot& snap,
                                                  const KoiAssetStore& store,
                                                  int clip_y0, int clip_y1) const
{
    if (!overhead_map_) return;
    auto& canvas = *snap.canvas;
    const int width = canvas.width();
    const int x_limit = std::min(width, kSurfaceCols * kSurfaceTileSize);
    const int y_limit = std::min({clip_y1, canvas.height(), kSurfaceRows * kSurfaceTileSize});
    uint16_t* const pixels = canvas.data();
    const OverheadTexel* const overhead = overhead_map_;
    const int breeze_dx = snap.breeze_dx;
    const int breeze_dy = snap.breeze_dy;

    for (int y = std::max(0, clip_y0); y < y_limit; ++y) {
        uint16_t* const row = pixels + y * width;
        uint32_t* const row32 = reinterpret_cast<uint32_t*>(row);
        const int grid_y = y >> 4;
        const int fy = y & 15;
        const int inv_fy = 16 - fy;
        const auto& sx0_row = snap.slope_x[grid_y];
        const auto& sx1_row = snap.slope_x[grid_y + 1];
        const auto& sy0_row = snap.slope_y[grid_y];
        const auto& sy1_row = snap.slope_y[grid_y + 1];
        const uint8_t* const bayer_row = kBayer4[y & 3];
        // 映射到 120×90 贴图纵坐标: y * 90 / 240 = y * 3 / 8
        const int base_oy = y * 24 + breeze_dy;

        for (int col = 0; (col << 4) < x_limit; ++col) {
            const SurfaceTile tile = surface_tiles_[grid_y][col];
            if (tile == SurfaceTile::kLand) continue;

            const int sx_l = sx0_row[col] * inv_fy + sx1_row[col] * fy;
            const int sx_r = sx0_row[col + 1] * inv_fy + sx1_row[col + 1] * fy;
            const int sy_l = sy0_row[col] * inv_fy + sy1_row[col] * fy;
            const int sy_r = sy0_row[col + 1] * inv_fy + sy1_row[col + 1] * fy;

            const int x0 = col << 4;
            const int x1 = std::min(x0 + kSurfaceTileSize, x_limit);
            int sx_acc = sx_l << 4;
            int sy_acc = sy_l << 4;
            const int dsx2 = (sx_r - sx_l) * 2;
            const int dsy2 = (sy_r - sy_l) * 2;
            const bool is_shore = (tile == SurfaceTile::kShore);

            // 水平 2 像素成对查表 + 32-bit 一次读写 PSRAM：总线事务减半，画质零网格无损丝滑。
            for (int x = x0; x < x1; x += 2, sx_acc += dsx2, sy_acc += dsy2) {
                const int nx = sx_acc >> 8;
                const int ny = sy_acc >> 8;

                // 1. 连续坡度流畅扭曲采样 120×90 头顶“晴空天窗 + 幽绿树影”贴图
                int ox = (x * 24 + nx * 3 + breeze_dx) >> 6;
                int oy = (base_oy + ny * 3) >> 6;
                if (ox < 0) ox = 0; else if (ox >= kOverheadWidth) ox = kOverheadWidth - 1;
                if (oy < 0) oy = 0; else if (oy >= kOverheadHeight) oy = kOverheadHeight - 1;
                const OverheadTexel ov = overhead[oy * kOverheadWidth + ox];
                const int leaf = ov.leaf;

                // 迎光面投影（太阳在右上方）
                const int sun_dot = -((nx * 200 - ny * 158) >> 8);
                // 浓密树荫且波面背光平静时，仅在可能有浅水亮鱼经过时才进微压暗；否则跳过 PSRAM 读写。
                const bool deep_shade = (leaf > 224 && sun_dot < 18);

                int shore_weight = 256;
                if (is_shore) {
                    const float dist = store.SamplePixelShoreDistance(x, y);
                    if (dist <= 0.0f) continue;
                    if (dist < kSurfaceShoreFadePx) {
                        const int u8 = static_cast<int>(dist * (256.0f / kSurfaceShoreFadePx));
                        // 整数 smoothstep 近似: u^2 * (3 - 2u)
                        shore_weight = (u8 * u8 * (768 - 2 * u8)) >> 16;
                        if (shore_weight <= 8) continue;
                    }
                }

                // 2. 基础菲涅耳权重与清透双色倒影（迎光波峰带银青光泽，背光波谷微沉）
                const int inv_leaf = 255 - leaf;
                const int slope2 = (nx * nx + ny * ny) >> 10;  // 0..~48
                const int open_factor = 64 + ((inv_leaf * 12) >> 4);
                int base_fresnel = (16 + std::min(48, slope2)) * open_factor >> 8;
                if (sun_dot > 10) {
                    // 迎光波面肩部光泽强化，拉开流动立体起伏感
                    base_fresnel += ((sun_dot - 10) * (open_factor + 48)) >> 9;
                    /* 光斑内的迎光波峰更亮，与星点共用同一太阳方向。 */
                    const int sun4 = ov.sky_sun & 15;
                    base_fresnel += (std::max(0, sun_dot - 36) * sun4) >> 5;
                } else if (sun_dot < -12) {
                    // 背光波谷轻微收敛，对比更清透
                    base_fresnel -= ((-sun_dot - 12) * open_factor) >> 11;
                }
                if (base_fresnel < 0) base_fresnel = 0;
                else if (base_fresnel > 68) base_fresnel = 68;
                if (shore_weight < 256) {
                    base_fresnel = (base_fresnel * shore_weight) >> 8;
                }
                if (deep_shade && base_fresnel < 4) continue;

                int sky_boost = 156 + 2 * sun_dot;
                if (sky_boost < 78) sky_boost = 78;
                else if (sky_boost > 280) sky_boost = 280;

                const int sky4 = ov.sky_sun >> 4;
                const int sky_lum = ((126 + sky4 * 9) * sky_boost) >> 8;
                // 清澈晴空淡蓝 -> 迎光微银青，拒绝灰白与过曝
                int sky_r = (sky_lum * 15) >> 8;
                int sky_g = (sky_lum * 44) >> 8;
                int sky_b = (sky_lum * 28) >> 8;
                /* 波峰穿过树隙时映出一线银光，保留背光面的松绿色。 */
                const int silver = (std::clamp(sun_dot - 48, 0, 48) * (ov.sky_sun & 15)) >> 6;
                sky_r = std::min(31, sky_r + silver);
                sky_g = std::min(63, sky_g + silver);
                sky_b = std::min(31, sky_b + silver);

                // 幽深松绿树冠倒影色
                const int fol_r = 1 + (sky4 >> 3);
                const int fol_g = 5 + ((sky4 * 6) >> 4);
                const int fol_b = 2 + (sky4 >> 3);

                const int ref_r = (sky_r * inv_leaf + fol_r * leaf) >> 8;
                const int ref_g = (sky_g * inv_leaf + fol_g * leaf) >> 8;
                const int ref_b = (sky_b * inv_leaf + fol_b * leaf) >> 8;
                const uint32_t ref_exp = gfx::detail::ExpandRgb565(
                    static_cast<uint16_t>((ref_r << 11) | (ref_g << 5) | ref_b));

                // 3. 单次 32-bit 读取一对 RGB565 像素，分别施加水膜/树影与 4×4 Bayer 展开混色
                const uint32_t pair = row32[x >> 1];
                uint16_t p0 = static_cast<uint16_t>(pair & 0xFFFFU);
                uint16_t p1 = static_cast<uint16_t>(pair >> 16);
                bool dirty_pair = false;

                auto shade_pixel = [&](uint16_t dst, int px_idx) -> uint16_t {
                    int fresnel = base_fresnel;
                    const int luma = ((dst >> 11) & 31) + ((dst >> 6) & 31) + (dst & 31);
                    if (luma > 26) {
                        const int bright = luma - 26;
                        if (leaf > 170) {
                            // 浅水亮鱼游经树荫区时，鱼背被枝叶暗影极其轻柔地罩暗 ~6%
                            const uint32_t dim_w = (bright > 24 && shore_weight > 160) ? 2U : 1U;
                            dst = gfx::detail::CollapseRgb565(
                                gfx::detail::BlendExpandedRgb565(gfx::detail::ExpandRgb565(dst), 0U, dim_w));
                            dirty_pair = true;
                        } else {
                            // 游经天窗区时，清透淡蓝水膜滑过鱼背
                            fresnel += (bright * open_factor) >> 9;
                            if (fresnel > 80) fresnel = 80;
                        }
                    }
                    if (fresnel < 3) return dst;
                    const int dith = bayer_row[px_idx & 3] >> 1;  // 0..7
                    uint32_t w5 = static_cast<uint32_t>((fresnel + dith) >> 3);
                    if (w5 == 0U) return dst;
                    if (w5 > 32U) w5 = 32U;
                    dirty_pair = true;
                    return gfx::detail::CollapseRgb565(
                        gfx::detail::BlendExpandedRgb565(gfx::detail::ExpandRgb565(dst), ref_exp, w5));
                };

                p0 = shade_pixel(p0, x);
                p1 = shade_pixel(p1, x + 1);
                if (dirty_pair) {
                    row32[x >> 1] = static_cast<uint32_t>(p0) | (static_cast<uint32_t>(p1) << 16);
                }
            }
        }
    }
}

/*
 * 函数名称：RenderSunGlintsBand
 * 输入参数：snap 为帧快照，store 为资源库，行范围左闭右开
 * 返回参数：无
 * 功能介绍：在迎光的波面和涟漪上叠加碎光
 * 使用说明：水面倒影完成后调用，仅写入当前分带
 */
IRAM_ATTR void KoiPondScene::RenderSunGlintsBand(const RenderSnapshot& snap,
                                                 const KoiAssetStore& store,
                                                 int clip_y0, int clip_y1) const
{
    if (!overhead_map_) return;
    auto& canvas = *snap.canvas;
    const int w = canvas.width();
    const int h = canvas.height();
    uint16_t* const pixels = canvas.data();
    const OverheadTexel* const overhead = overhead_map_;

    // 稀疏有机波光粼粼：读取 16×16 连续行波法线并叠加活跃涟漪的径向坡度，
    // 让暖金碎光顺着微风波浪与游鱼涟漪自然亮起、划过、渐隐，绝无网格感。
    constexpr int kCellW = 13;
    constexpr int kCellH = 11;
    const float t = snap.surface_time;

    constexpr int kTargetNx = -60;
    constexpr int kTargetNy = 44;
    constexpr int kGlintWin2 = 1550;
    const uint16_t core_col = gfx::Rgb565(255, 250, 226);
    const uint16_t halo_col = gfx::Rgb565(220, 232, 214);

    const int row0 = std::max(0, (clip_y0 - 2) / kCellH);
    const int row1 = std::min((h - 1) / kCellH, (clip_y1 + 1) / kCellH);
    const int cols = w / kCellW;

    for (int cy = row0; cy <= row1; ++cy) {
        for (int cx = 0; cx < cols; ++cx) {
            uint32_t hsh = static_cast<uint32_t>(cx) * 0x9E3779B9U ^ static_cast<uint32_t>(cy) * 0x85EBCA6BU;
            hsh = (hsh ^ (hsh >> 16)) * 0x7FEB352DU;
            hsh ^= hsh >> 16;

            const float phase = static_cast<float>(hsh & 255U) * (kTwoPi / 256.0f);
            const int px = cx * kCellW + 2 + static_cast<int>((hsh >> 8) % (kCellW - 4))
                         + static_cast<int>(std::lroundf(2.0f * gfx::FastSin(t * 0.65f + phase)));
            const int py = cy * kCellH + 2 + static_cast<int>((hsh >> 16) % (kCellH - 4))
                         + static_cast<int>(std::lroundf(1.6f * gfx::FastSin(t * 0.52f + phase * 1.3f)));
            if (px < 2 || px >= w - 2 || py < clip_y0 || py >= clip_y1) continue;

            const int ox = std::min(kOverheadWidth - 1, (px * 3) >> 3);
            const int oy = std::min(kOverheadHeight - 1, (py * 3) >> 3);
            const int sun4 = overhead[oy * kOverheadWidth + ox].sky_sun & 0x0F;
            if (sun4 < 4) continue;

            const float shore = store.SamplePixelShoreDistance(px, py);
            if (shore < 6.0f) continue;

            // 16×16 双线性插值读取当前连续水波坡度
            const int gx_i = px >> 4;
            const int gy_i = py >> 4;
            const int fx = px & 15;
            const int fy = py & 15;
            const int ifx = 16 - fx;
            const int ify = 16 - fy;
            int nx = (snap.slope_x[gy_i][gx_i] * ifx * ify
                    + snap.slope_x[gy_i][gx_i + 1] * fx * ify
                    + snap.slope_x[gy_i + 1][gx_i] * ifx * fy
                    + snap.slope_x[gy_i + 1][gx_i + 1] * fx * fy) >> 8;
            int ny = (snap.slope_y[gy_i][gx_i] * ifx * ify
                    + snap.slope_y[gy_i][gx_i + 1] * fx * ify
                    + snap.slope_y[gy_i + 1][gx_i] * ifx * fy
                    + snap.slope_y[gy_i + 1][gx_i + 1] * fx * fy) >> 8;

            // 联动游鱼与点屏涟漪：涟漪弧线掠过阳光斑块时叠加局部波峰倾角，激起晶莹星芒
            for (const auto& r : ripples_) {
                if (!r.active || r.radius < 4.0f) continue;
                const float rdx = static_cast<float>(px) - r.x;
                const float rdy = static_cast<float>(py) - r.y;
                const float d2 = rdx * rdx + rdy * rdy;
                const float band_in = std::max(0.0f, r.radius - 6.0f);
                const float band_out = r.radius + 6.0f;
                if (d2 < band_in * band_in || d2 > band_out * band_out) continue;
                const float d = std::sqrtf(d2);
                const float env = 1.0f - std::fabs(d - r.radius) * (1.0f / 6.0f);
                const float fade = 1.0f - std::clamp(r.radius / std::max(1.0f, r.max_radius), 0.0f, 1.0f);
                const float gain = 58.0f * env * fade / std::max(1.0f, d);
                nx += static_cast<int>(rdx * gain);
                ny += static_cast<int>(rdy * gain);
            }

            const int jx = static_cast<int>((hsh >> 22) & 31U) - 16;
            const int jy = static_cast<int>((hsh >> 27) & 31U) - 16;
            const int dx = (nx + jx) - kTargetNx;
            const int dy = (ny + jy) - kTargetNy;
            const int d2 = dx * dx + dy * dy;
            if (d2 >= kGlintWin2) continue;

            const float u = 1.0f - static_cast<float>(d2) * (1.0f / static_cast<float>(kGlintWin2));
            const float pulse = 0.64f + 0.36f * gfx::FastSin(t * (2.3f + (hsh & 7U) * 0.32f) + phase);
            const float peak = u * u * u * pulse * (static_cast<float>(sun4) * (1.0f / 15.0f));
            const int core_a = static_cast<int>(std::min(235.0f, peak * 410.0f));
            if (core_a < 26) continue;

            pixels[py * w + px] = gfx::AddRgb565(pixels[py * w + px], core_col, static_cast<uint8_t>(core_a));
            if (core_a > 92) {
                const uint8_t ha = static_cast<uint8_t>((core_a - 64) >> 1);
                pixels[py * w + (px - 1)] = gfx::AddRgb565(pixels[py * w + (px - 1)], halo_col, ha);
                pixels[py * w + (px + 1)] = gfx::AddRgb565(pixels[py * w + (px + 1)], halo_col, ha);
                if (py - 1 >= clip_y0) {
                    pixels[(py - 1) * w + px] = gfx::AddRgb565(pixels[(py - 1) * w + px], halo_col, ha);
                }
                if (py + 1 < clip_y1) {
                    pixels[(py + 1) * w + px] = gfx::AddRgb565(pixels[(py + 1) * w + px], halo_col, ha);
                }
            }
        }
    }
}

void KoiPondScene::RenderRipplesBand(gfx::Canvas& canvas, int clip_y0, int clip_y1) const {
    const auto& store = KoiAssetStore::GetInstance();
    const auto* sun_base = reinterpret_cast<const uint8_t*>(overhead_map_);
    for (const auto& r : ripples_) {
        if (!r.active) continue;
        DrawPhysicalRippleBand(canvas, store, sun_base, kOverheadWidth, kOverheadHeight,
                               r.x, r.y, r.radius, r.max_radius,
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

    // 2. 全池水面光学合成（树冠天窗有机水波倒影 + 稀疏阳光星芒 + 物理涟漪）。
    RenderWaterSurfaceBand(snap, store, clip_y0, clip_y1);
    RenderSunGlintsBand(snap, store, clip_y0, clip_y1);
    RenderRipplesBand(canvas, clip_y0, clip_y1);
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

    // 全池水面双核分带并行：CPU1 需兼顾 SPI LCD 刷屏，略微多分配 12 行给 CPU0 平衡耗时。
    constexpr int kSplitY = 132;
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
