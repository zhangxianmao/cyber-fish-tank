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

// 256 点整数正弦查表（幅值 -127..+127），用于 IRAM 双核实时三波干涉活水层
constexpr int8_t kWaveSin256[256] = {
       0,    3,    6,    9,   12,   16,   19,   22,   25,   28,   31,   34,   37,   40,   43,   46,
      49,   51,   54,   57,   60,   63,   65,   68,   71,   73,   76,   78,   81,   83,   85,   88,
      90,   92,   94,   96,   98,  100,  102,  104,  106,  107,  109,  111,  112,  113,  115,  116,
     117,  118,  120,  121,  122,  122,  123,  124,  125,  125,  126,  126,  126,  127,  127,  127,
     127,  127,  127,  127,  126,  126,  126,  125,  125,  124,  123,  122,  122,  121,  120,  118,
     117,  116,  115,  113,  112,  111,  109,  107,  106,  104,  102,  100,   98,   96,   94,   92,
      90,   88,   85,   83,   81,   78,   76,   73,   71,   68,   65,   63,   60,   57,   54,   51,
      49,   46,   43,   40,   37,   34,   31,   28,   25,   22,   19,   16,   12,    9,    6,    3,
       0,   -3,   -6,   -9,  -12,  -16,  -19,  -22,  -25,  -28,  -31,  -34,  -37,  -40,  -43,  -46,
     -49,  -51,  -54,  -57,  -60,  -63,  -65,  -68,  -71,  -73,  -76,  -78,  -81,  -83,  -85,  -88,
     -90,  -92,  -94,  -96,  -98, -100, -102, -104, -106, -107, -109, -111, -112, -113, -115, -116,
    -117, -118, -120, -121, -122, -122, -123, -124, -125, -125, -126, -126, -126, -127, -127, -127,
    -127, -127, -127, -127, -126, -126, -126, -125, -125, -124, -123, -122, -122, -121, -120, -118,
    -117, -116, -115, -113, -112, -111, -109, -107, -106, -104, -102, -100,  -98,  -96,  -94,  -92,
     -90,  -88,  -85,  -83,  -81,  -78,  -76,  -73,  -71,  -68,  -65,  -63,  -60,  -57,  -54,  -51,
     -49,  -46,  -43,  -40,  -37,  -34,  -31,  -28,  -25,  -22,  -19,  -16,  -12,   -9,   -6,   -3,
};

constexpr int32_t kWaveDx1 = 920;    // 主风向细长波纹 X 步进
constexpr int32_t kWaveDy1 = 4200;
constexpr int32_t kWaveDx2 = -1680;  // 35° 斜交细长波纹 X 步进
constexpr int32_t kWaveDy2 = 3150;
constexpr int32_t kWaveDxW = 760;    // 慢速相位弯曲调制波
constexpr int32_t kWaveDyW = -520;

inline float RandF(float lo, float hi) {
    return lo + (static_cast<float>(esp_random() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

inline float WrapAngle(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

// 物理感立体水波渲染：波峰朝向天光侧柔和泛亮、背光侧波谷微暗、并叠加水下像素微折射位移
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
        const float fy = static_cast<float>(y);

        for (int x = min_x; x <= max_x; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) - cx;
            const float d2 = dx * dx + dy2;
            if (d2 < r_in2 || d2 > r_out2) continue;
            if (store.SampleWaterOpenness(static_cast<float>(x), fy) < 16) continue;

            const float d = std::sqrtf(d2);
            const float rel = d - radius;
            const float u = 1.0f - std::fabs(rel) * inv_hw;
            const float env = u * u * amp_scale;
            if (env < 0.025f) continue;

            const float wave = gfx::FastSin(rel * wave_freq);
            const float inv_d = 1.0f / d;
            const float nx = dx * inv_d;
            const float ny = dy * inv_d;

            // 定向庭院天光高光 + 背光波谷阴影
            const float sky_dot = (nx * 0.52f - ny * 0.85f);
            const float shade = wave * (0.28f + 0.72f * sky_dot) * env;

            const float disp = wave * env * 2.2f;
            if (std::fabs(disp) > 0.25f) {
                const int ox = (nx * disp > 0.25f) ? 1 : ((nx * disp < -0.25f) ? -1 : 0);
                const int oy = (ny * disp > 0.25f) ? 1 : ((ny * disp < -0.25f) ? -1 : 0);
                const int sy = std::clamp(y + oy, clip_y0, clip_y1 - 1);
                const int sx = std::clamp(x + ox, 0, w - 1);
                row[x] = gfx::BlendRgb565(row[x], pixels[sy * w + sx], 96);
            }

            if (shade > 0.02f) {
                const uint8_t a = static_cast<uint8_t>(std::min(95.0f, shade * 175.0f));
                if (a >= 4) row[x] = gfx::AddRgb565(row[x], crest_col, a);
            } else if (shade < -0.02f) {
                const uint8_t a = static_cast<uint8_t>(std::min(88.0f, (-shade) * 165.0f));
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

    if (KoiAssetStore::GetInstance().Init() != ESP_OK) {
        ESP_LOGE(kTag, "KoiAssetStore init failed");
        return false;
    }

    elapsed_sec_ = 0.0f;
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
        if (d2 < 34.0f * 34.0f) {
            // 手指直触鱼身附近：轻惊冲刺一段再回巡游
            f.state = KoiState::kBurst;
            f.state_timer = RandF(0.8f, 1.25f);
            f.spook_timer = 1.2f;
        } else if (d2 < 210.0f * 210.0f) {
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

    // 4. 封闭园林鱼池导航（基于 160x120 有符号距离场平滑沿岸转向，取消出屏传送）
    for (int i = 0; i < kMaxKoi; ++i) {
        auto& f = koi_[i];
        if (!f.active) continue;

        const float hx = f.node_x[0];
        const float hy = f.node_y[0];

        // 4.1 觅食优先
        int food_idx = -1;
        float best_food_d2 = 210.0f * 210.0f;
        if (has_food) {
            for (int p = 0; p < kMaxPellets; ++p) {
                if (!pellets_[p].active) continue;
                const float dx = pellets_[p].x - hx;
                const float dy = pellets_[p].y - hy;
                const float d2 = dx * dx + dy * dy;
                if (d2 < best_food_d2) {
                    best_food_d2 = d2;
                    food_idx = p;
                }
            }
        }

        // 4.2 局部池深约束与深浅浮沉 + 行为状态机
        const float local_depth = store.SamplePondDepth(hx, hy);
        f.depth_timer -= dt_sec;
        if (food_idx >= 0) {
            f.target_depth = 0.08f;
        } else if (f.depth_timer <= 0.0f) {
            f.depth_timer = RandF(7.0f, 16.0f);
            const bool prefers_deep = (f.species == 6 || f.species == 7);
            f.target_depth = prefers_deep ? RandF(0.42f, 0.84f) : RandF(0.14f, 0.52f);
        }
        // 浅水卵石区限制不能深潜
        f.target_depth = std::min(f.target_depth, std::max(0.08f, local_depth * 0.92f));
        const bool depth_changing = std::fabs(f.target_depth - f.depth) > 0.10f;

        if (f.spook_timer > 0.0f) {
            f.spook_timer = std::max(0.0f, f.spook_timer - dt_sec);
        }

        if (food_idx >= 0 && f.spook_timer <= 0.0f) {
            f.state = KoiState::kFeed;
        } else if (f.state == KoiState::kFeed && food_idx < 0) {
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

        if (food_idx >= 0 && f.spook_timer <= 0.0f) {
            const float fx = pellets_[food_idx].x;
            const float fy = pellets_[food_idx].y;
            if (best_food_d2 < 11.0f * 11.0f) {
                pellets_[food_idx].active = false;
                EmitRipple(fx, fy, 36.0f, 26.0f, 185, true);
                EmitSplashSparkles(fx, fy);
                // 吃完进入短暂悬停或滑行品味，再决定下一方向
                f.state = ((esp_random() & 1U) == 0) ? KoiState::kHover : KoiState::kGlide;
                f.state_timer = RandF(1.4f, 2.6f);
                f.wander_angle = RandF(-0.9f, 0.9f);
                desired_ang = f.heading;
            } else {
                desired_ang = std::atan2f(fy - hy, fx - hx);
                if (best_food_d2 < 30.0f * 30.0f) {
                    braking_for_food = true;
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

        // 4.5 同深度轻柔避让
        float sep_x = 0.0f;
        float sep_y = 0.0f;
        for (int j = 0; j < kMaxKoi; ++j) {
            if (j == i || !koi_[j].active) continue;
            if (std::fabs(f.depth - koi_[j].depth) > 0.25f) continue;
            const float dx = hx - koi_[j].node_x[1];
            const float dy = hy - koi_[j].node_y[1];
            const float d2 = dx * dx + dy * dy;
            if (d2 > 1.0f && d2 < 24.0f * 24.0f) {
                const float inv_d = 1.0f / std::sqrtf(d2);
                const float w = (24.0f - std::sqrtf(d2)) / 24.0f;
                sep_x += dx * inv_d * w;
                sep_y += dy * inv_d * w;
            }
        }
        if (sep_x * sep_x + sep_y * sep_y > 0.08f) {
            const float sep_ang = std::atan2f(sep_y, sep_x);
            desired_turn += std::clamp(WrapAngle(sep_ang - f.heading) * 0.85f, -0.65f, 0.65f);
        }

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
                desired_turn = desired_turn * (1.0f - w) + shore_turn * w;
                if (w > 0.25f) {
                    f.wander_angle *= (1.0f - w * 0.55f);
                }
            }
        }

        // 4.7 严格速度受限最小转弯半径（r_min = 0.62 L，所有状态一致生效，杜绝原地急拧麻花）
        const float r_min = 0.62f * body_len;
        const float max_turn_rate = std::clamp(f.speed / std::max(20.0f, r_min), 0.18f, 1.05f);
        desired_turn = std::clamp(desired_turn, -max_turn_rate, max_turn_rate);
        f.turn_rate += (desired_turn - f.turn_rate) * std::min(1.0f, dt_sec * 3.2f);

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

        // 推力-阻力速度模型：摆尾强推力大，滑行时推力消失自然减速
        const float size_factor = 1.12f - f.scale * 0.25f;
        const float c_thrust = 24.6f * size_factor;
        constexpr float c_drag = 1.45f;
        const float thrust = c_thrust * f.beat_amp * f.beat_hz;
        f.speed = std::max(1.4f, f.speed + (thrust - c_drag * f.speed) * dt_sec);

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

IRAM_ATTR void KoiPondScene::RenderAmbientWaterWavesBand(const RenderSnapshot& snap,
                                                       gfx::Canvas& canvas,
                                                       int clip_y0, int clip_y1) const {
    const int w = canvas.width();
    const int y0 = std::max(0, clip_y0);
    const int y1 = std::min(canvas.height(), clip_y1);
    uint16_t* pixels = canvas.data();

    static constexpr uint8_t kDither2x2[2][2] = {{0, 6}, {4, 2}};
    constexpr int32_t kDx1_2 = kWaveDx1 * 2;
    constexpr int32_t kDx2_2 = kWaveDx2 * 2;
    constexpr int32_t kDxW_2 = kWaveDxW * 2;
    constexpr int kBandHalfW = 38;

    for (int y = y0; y < y1; ++y) {
        const int x_off = y & 1;
        uint16_t* row = pixels + y * w;
        const uint8_t* dith_row = kDither2x2[y & 1];
        const int sky_y = std::max(12, 24 - (y * 10) / 240);
        const int centers[2] = {snap.wave_band_cx0[y], snap.wave_band_cx1[y]};

        for (int b = 0; b < 2; ++b) {
            const int cx = centers[b];
            int x_start = std::max(0, cx - kBandHalfW);
            const int x_end = std::min(w - 1, cx + kBandHalfW);
            if ((x_start & 1) != x_off) ++x_start;
            if (x_start >= x_end) continue;

            uint16_t p1 = static_cast<uint16_t>(snap.wave_row_p1[y] + x_start * kWaveDx1);
            uint16_t p2 = static_cast<uint16_t>(snap.wave_row_p2[y] + x_start * kWaveDx2);
            uint16_t pw = static_cast<uint16_t>(snap.wave_row_pw[y] + x_start * kWaveDxW);

            for (int x = x_start; x < x_end; x += 2) {
                const int env = kBandHalfW - std::abs(x - cx);  // 1..38 钟形包络
                const int warp = kWaveSin256[pw >> 8];
                const uint16_t ph1 = static_cast<uint16_t>(p1 + (warp << 7));
                const uint16_t ph2 = static_cast<uint16_t>(p2 - (warp << 6));
                const int raw = kWaveSin256[ph1 >> 8] + ((kWaveSin256[ph2 >> 8] * 3) >> 2);
                const int wave = (raw * env) >> 5;  // ~[-263..263]

                p1 = static_cast<uint16_t>(p1 + kDx1_2);
                p2 = static_cast<uint16_t>(p2 + kDx2_2);
                pw = static_cast<uint16_t>(pw + kDxW_2);

                if (wave <= 64 && wave >= -76) continue;

                if (wave > 64) {
                    const int ex = wave - 64;
                    const int sky_gain = std::max(10, sky_y - (x > 180 ? ((x - 180) >> 4) : 0));
                    const int val = (ex * sky_gain) >> 6;
                    for (int dx = 0; dx < 2; ++dx) {
                        const int px_x = x + dx;
                        uint16_t px = row[px_x];
                        // 波峰核心处用 16-bit 快速半位混合实现 25% 水下微折射
                        if (ex > 52 && px_x > 1 && y > y0) {
                            const uint16_t nbr = pixels[(y - 1) * w + (px_x - 1)];
                            const uint16_t half_mix = ((px & 0xF7DEU) >> 1) + ((nbr & 0xF7DEU) >> 1);
                            px = ((px & 0xF7DEU) >> 1) + ((half_mix & 0xF7DEU) >> 1);
                        }
                        const int a = (val + dith_row[px_x & 1]) >> 2;
                        if (a > 0) {
                            uint32_t r = ((px >> 11) & 0x1FU) + static_cast<uint32_t>((a * 5) >> 4);
                            uint32_t g = ((px >> 5) & 0x3FU) + static_cast<uint32_t>((a * 8) >> 3);
                            uint32_t b_c = (px & 0x1FU) + static_cast<uint32_t>((a * 8) >> 4);
                            if (r > 0x1FU) r = 0x1FU;
                            if (g > 0x3FU) g = 0x3FU;
                            if (b_c > 0x1FU) b_c = 0x1FU;
                            row[px_x] = static_cast<uint16_t>((r << 11) | (g << 5) | b_c);
                        } else if (ex > 52) {
                            row[px_x] = px;
                        }
                    }
                } else {
                    const int ex = (-wave) - 76;
                    const int val = (ex * 11) >> 6;
                    for (int dx = 0; dx < 2; ++dx) {
                        const int px_x = x + dx;
                        const int a = (val + dith_row[px_x & 1]) >> 2;
                        if (a > 0) {
                            const uint32_t px = row[px_x];
                            int r = static_cast<int>((px >> 11) & 0x1FU) - ((a * 2) >> 4);
                            int g = static_cast<int>((px >> 5) & 0x3FU) - ((a * 4) >> 3);
                            int b_c = static_cast<int>(px & 0x1FU) - ((a * 4) >> 4);
                            if (r < 0) r = 0;
                            if (g < 0) g = 0;
                            if (b_c < 0) b_c = 0;
                            row[px_x] = static_cast<uint16_t>((r << 11) | (g << 5) | b_c);
                        }
                    }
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

    // 2. 实时三波干涉流动水纹与微折射（掠过水下锦鲤背部，彻底打破照片静态感）
    RenderAmbientWaterWavesBand(snap, canvas, clip_y0, clip_y1);

    // 3. 局部涟漪水波 + 浮水锦鲤粮与水花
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

    // 预计算斜向清风拂水微澜带相位与水平带中心（按 10 Hz 量化相位降低 SPI 脏区，稳锁 30 FPS）
    const float t_q = std::floorf(elapsed_sec_ * 10.0f) * (1.0f / 10.0f);
    const int32_t t1 = static_cast<int32_t>(t_q * -2150.0f);
    const int32_t t2 = static_cast<int32_t>(t_q * -1680.0f);
    const int32_t tw = static_cast<int32_t>(t_q * 920.0f);
    const float band_base = std::fmod(t_q * 15.0f + 60.0f, 480.0f);
    for (int y = 0; y < height_ && y < 240; ++y) {
        snapshot_.wave_row_p1[y] = static_cast<uint16_t>(t1 + y * kWaveDy1);
        snapshot_.wave_row_p2[y] = static_cast<uint16_t>(t2 + y * kWaveDy2);
        snapshot_.wave_row_pw[y] = static_cast<uint16_t>(tw + y * kWaveDyW);
        // 两条循环斜带：随时间从左上缓缓飘向右下（回绕区置于屏外 [-80, 400]，消除接缝）
        const float wob = gfx::FastSin(y * 0.032f + t_q * 0.65f) * 16.0f;
        const float cx0 = std::fmod(band_base + static_cast<float>(y) * 0.56f, 480.0f) - 80.0f;
        const float cx1 = std::fmod(band_base + 240.0f + static_cast<float>(y) * 0.56f, 480.0f) - 80.0f;
        snapshot_.wave_band_cx0[y] = static_cast<int16_t>(cx0 + wob);
        snapshot_.wave_band_cx1[y] = static_cast<int16_t>(cx1 - wob);
    }

    // 无界全屏大池，双核按中线 y=120 完美均分
    constexpr int kSplitY = 120;
    if (worker_ && worker_->IsRunning() &&
        worker_->Dispatch(BandWorkerEntry, const_cast<KoiPondScene*>(this), 0, kSplitY)) {
        RenderBand(snapshot_, kSplitY, height_);
        if (!worker_->WaitDone(1000)) {
            ESP_LOGE(kTag, "CPU1 render worker timed out on KoiPondScene!");
        }
    } else {
        RenderBand(snapshot_, 0, height_);
    }
}

}  // namespace koi
