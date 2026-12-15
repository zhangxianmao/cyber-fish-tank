#include "koi_spine.h"
#include "gfx/canvas.h"
#include "koi_assets.h"

#include <algorithm>
#include <cmath>

namespace koi {

namespace {

constexpr float kSpriteLengthPx = 108.0f;  // 112px 贴图内鼻尖到尾梢有效长度
constexpr float kTwoPi = 6.2831853f;
constexpr float kWaveNumber = 5.85f;       // 约 0.93 个完整身体波长（亚鲹科式）
constexpr float kBaseAngAmp = 0.52f;       // 标定后在 L≈57px、beat_amp=1.0 时尾梢单侧摆幅 ~5.3 px
constexpr float kMaxJointRad = 0.17f;      // 巡游时单节最大路径夹角
constexpr float kMaxRenderJointRad = 0.22f; // 巡游叠加行波后的单节夹角上限

inline float WrapAngle(float a) {
    while (a > 3.1415927f) a -= kTwoPi;
    while (a < -3.1415927f) a += kTwoPi;
    return a;
}

inline float WaveEnvelope(float s) {
    // 亚鲹科身体包络：头部略有反摆 (0.14)，0.14L 附近最稳 (0.055)，向尾部平滑放大至 1.0
    const float e = 0.14f - 0.34f * s + 1.20f * s * s;
    return std::max(0.055f, e);
}

inline float NodeSafeRadius(int idx, float scale_ratio) {
    // 涵盖鱼体实际半宽与尾鳍分叉，保证整条鱼任何部位不穿入假山与池边
    if (idx == 0) return 6.0f * scale_ratio;
    if (idx <= 6) return 7.2f * scale_ratio;
    return 6.5f * scale_ratio;
}

// 整鱼刚体平移边界保护：
// 找出渗透最深的节点并用同一位移向量刚体平移全部 node 与 render 脊柱，
// 100% 保持关节角度与节段长度不变，从数学上杜绝局部推挤导致的脊柱麻花！
void ApplyRigidPondBoundary(KoiFish& fish, float scale_ratio, const KoiAssetStore& store) {
    for (int pass = 0; pass < 2; ++pass) {
        int worst_idx = -1;
        float max_pen = 0.0f;
        for (int i = 0; i < kSpineNodes; ++i) {
            const float ri = NodeSafeRadius(i, scale_ratio);
            const float di = store.SampleShoreDistance(fish.render_x[i], fish.render_y[i]);
            const float pen = ri - di;
            if (pen > max_pen) {
                max_pen = pen;
                worst_idx = i;
            }
        }
        if (worst_idx < 0 || max_pen <= 0.05f) break;

        float gx = 0.0f, gy = 0.0f;
        store.SampleShoreGradient(fish.render_x[worst_idx], fish.render_y[worst_idx], gx, gy);
        const float px = gx * max_pen;
        const float py = gy * max_pen;
        for (int i = 0; i < kSpineNodes; ++i) {
            fish.node_x[i] += px;
            fish.node_y[i] += py;
            fish.render_x[i] += px;
            fish.render_y[i] += py;
        }
    }
}

}  // namespace

void InitKoiSpine(KoiFish& fish, float x, float y, float heading, float scale, float depth) {
    fish.heading = WrapAngle(heading);
    fish.scale = scale;
    fish.target_scale = scale;
    fish.hunger_timer = 0.0f;
    fish.depth = depth;
    fish.target_depth = depth;
    fish.pitch_scale = 1.0f;
    fish.avoid_dir = 0;

    const float eff_scale = scale * (1.0f - depth * 0.13f);
    const float seg_len = (kSpriteLengthPx * eff_scale) / static_cast<float>(kSpineNodes - 1);
    const float ca = std::cosf(fish.heading);
    const float sa = std::sinf(fish.heading);

    for (int i = 0; i < kSpineNodes; ++i) {
        fish.node_x[i] = x - ca * (seg_len * static_cast<float>(i));
        fish.node_y[i] = y - sa * (seg_len * static_cast<float>(i));
        fish.render_x[i] = fish.node_x[i];
        fish.render_y[i] = fish.node_y[i];
    }
}

/*
 * 函数名称：StepKoiSpine
 * 输入参数：fish 为待更新的锦鲤，dt_sec 为帧间隔秒数，store 可为空
 * 返回参数：无
 * 功能介绍：按转速调节脊柱曲率，叠加摆尾并修正岸边位置
 * 使用说明：完成航向控制后调用，保留每段长度和鱼嘴位置供碰撞检测
 */
void StepKoiSpine(KoiFish& fish, float dt_sec, const KoiAssetStore* store)
{
    // 1. 体型平滑成长/回落 + 深度平顺浮沉 + 上浮/下潜透视微缩
    const float scale_err = fish.target_scale - fish.scale;
    if (std::fabs(scale_err) > 1e-4f) {
        fish.scale += scale_err * std::min(1.0f, dt_sec * 2.5f);
    } else {
        fish.scale = fish.target_scale;
    }

    const float depth_err = fish.target_depth - fish.depth;
    fish.depth += depth_err * std::min(1.0f, dt_sec * 1.15f);
    const float target_pitch = (std::fabs(depth_err) > 0.08f) ? 0.94f : 1.0f;
    fish.pitch_scale += (target_pitch - fish.pitch_scale) * std::min(1.0f, dt_sec * 3.5f);

    const float eff_scale = fish.scale * (1.0f - fish.depth * 0.13f);
    const float seg_len = (kSpriteLengthPx * eff_scale * fish.pitch_scale) / static_cast<float>(kSpineNodes - 1);
    const float scale_ratio = eff_scale / 0.55f;

    /* 2. 急转时支点从鼻尖向胸鳍移动，让鱼头主动划弧，减小尾部横扫。 */
    const float curl = std::clamp((std::fabs(fish.turn_rate) - 0.65f) * 0.60f, 0.0f, 1.0f);
    const float pivot_px = seg_len * curl;
    const float yaw = fish.turn_rate * dt_sec;
    const float mid_heading = fish.heading + 0.5f * yaw;
    const float ca = std::cosf(mid_heading);
    const float sa = std::sinf(mid_heading);
    fish.heading = WrapAngle(fish.heading + yaw);
    fish.node_x[0] += ca * fish.speed * dt_sec - sa * pivot_px * yaw;
    fish.node_y[0] += sa * fish.speed * dt_sec + ca * pivot_px * yaw;

    /* 3. 急转时放宽中后段曲率，保留颈部限幅。 */
    const float straighten = std::max(0.0f, 1.0f - dt_sec * (1.6f + 0.09f * fish.speed));
    const float body_limit = kMaxJointRad + 0.105f * curl;
    float prev_ang = fish.heading;
    float joint_diff[kSpineNodes] = {};

    for (int i = 1; i < kSpineNodes; ++i) {
        const float dx = fish.node_x[i - 1] - fish.node_x[i];
        const float dy = fish.node_y[i - 1] - fish.node_y[i];
        const float seg_ang = (dx * dx + dy * dy > 1e-5f) ? std::atan2f(dy, dx) : prev_ang;
        float diff = WrapAngle(seg_ang - prev_ang);
        const float limit = (i <= 2) ? kMaxJointRad : body_limit;
        diff = std::clamp(diff, -limit, limit) * straighten;
        joint_diff[i] = diff;
        prev_ang = WrapAngle(prev_ang + diff);
    }

    /* 胸部先弯，尾柄稍后跟上。回正仍由跟随路径逐节完成。 */
    const float bend = -std::copysign(body_limit, fish.turn_rate);
    for (int i = 3; i < kSpineNodes; ++i)
    {
        const float response = 10.0f - 0.75f * static_cast<float>(i);
        joint_diff[i] += (bend - joint_diff[i]) * std::min(1.0f, dt_sec * curl * response);
    }

    // 轻量相邻曲率低通平滑，消除 S/Z 形残余拧折，重建舒展物理脊柱
    for (int i = 2; i < kSpineNodes; ++i) {
        joint_diff[i] = std::clamp(0.75f * joint_diff[i] + 0.25f * joint_diff[i - 1],
                                   -body_limit, body_limit);
    }

    float base_ang[kSpineNodes];
    base_ang[0] = fish.heading;
    float mean_abs_bend = 0.0f;
    for (int i = 1; i < kSpineNodes; ++i) {
        base_ang[i] = WrapAngle(base_ang[i - 1] + joint_diff[i]);
        fish.node_x[i] = fish.node_x[i - 1] - std::cosf(base_ang[i]) * seg_len;
        fish.node_y[i] = fish.node_y[i - 1] - std::sinf(base_ang[i]) * seg_len;
        mean_abs_bend += std::fabs(joint_diff[i]);
    }
    mean_abs_bend /= static_cast<float>(kSpineNodes - 1);

    // 4. 摆尾幅度与频率低通平滑（大弧转弯时柔和收敛行波振幅，保持干净 C 形弧）
    if (!fish.custom_wave_drive) {
        const float spd_ratio = std::clamp(fish.speed / 20.0f, 0.25f, 1.75f);
        const float turn_boost = 1.0f + std::min(0.35f, std::fabs(fish.turn_rate) * 0.28f);
        fish.target_beat_amp = (0.72f + 0.34f * spd_ratio) * turn_boost;
        fish.target_beat_hz = std::clamp(0.65f + 0.52f * spd_ratio, 0.55f, 2.20f);
    }
    const float wave_response = (fish.state == KoiState::kFeed) ? 5.0f : 2.8f;
    const float wave_alpha = std::min(1.0f, dt_sec * wave_response);
    fish.beat_amp += (fish.target_beat_amp - fish.beat_amp) * wave_alpha;
    fish.beat_hz += (fish.target_beat_hz - fish.beat_hz) * wave_alpha;

    fish.wave_phase += dt_sec * kTwoPi * fish.beat_hz;
    if (fish.wave_phase >= kTwoPi) fish.wave_phase -= kTwoPi;

    const float fin_hz = (fish.state == KoiState::kHover) ? 1.45f : (0.85f + 0.35f * fish.beat_hz);
    fish.fin_phase += dt_sec * kTwoPi * fin_hz;
    if (fish.fin_phase >= kTwoPi) fish.fin_phase -= kTwoPi;

    const float turn_wave_scale = 1.0f / (1.0f + 2.4f * (mean_abs_bend / kMaxJointRad));
    float shore_amp_scale = 1.0f;
    if (store) {
        const float d_mid = store->SampleShoreDistance(fish.node_x[kSpineNodes / 2], fish.node_y[kSpineNodes / 2]);
        const float d_tail = store->SampleShoreDistance(fish.node_x[kSpineNodes - 2], fish.node_y[kSpineNodes - 2]);
        const float d_min = std::min(d_mid, d_tail);
        const float shore_margin = 16.0f * std::max(1.0f, scale_ratio);
        const float shore_floor = 5.0f * std::max(1.0f, scale_ratio);
        if (d_min < shore_margin) {
            shore_amp_scale = std::clamp((d_min - shore_floor) / (shore_margin - shore_floor), 0.35f, 1.0f);
        }
    }

    // 5. 关节角度行波重建 render 脊柱 + 最终单节总弯角硬钳制
    const float amp_rad = kBaseAngAmp * fish.beat_amp * turn_wave_scale * shore_amp_scale;
    fish.render_x[0] = fish.node_x[0];
    fish.render_y[0] = fish.node_y[0];
    float prev_render_ang = fish.heading;

    for (int i = 1; i < kSpineNodes; ++i) {
        const float s = (static_cast<float>(i) - 0.5f) / static_cast<float>(kSpineNodes - 1);
        const float env = WaveEnvelope(s);
        const float extra_lag = (s > 0.80f) ? 0.48f : 0.0f;
        const float tail_gain = (s > 0.80f) ? 1.22f : 1.0f;
        const float phi = amp_rad * env * tail_gain * gfx::FastSin(fish.wave_phase - kWaveNumber * s - extra_lag);
        const float raw_ang = WrapAngle(base_ang[i] + phi);
        float rel_ang = WrapAngle(raw_ang - prev_render_ang);
        const float limit = (i <= 2) ? kMaxRenderJointRad : kMaxRenderJointRad + 0.09f * curl;
        rel_ang = std::clamp(rel_ang, -limit, limit);
        const float seg_ang = WrapAngle(prev_render_ang + rel_ang);
        prev_render_ang = seg_ang;
        fish.render_x[i] = fish.render_x[i - 1] - std::cosf(seg_ang) * seg_len;
        fish.render_y[i] = fish.render_y[i - 1] - std::sinf(seg_ang) * seg_len;
    }

    // 6. 将约 0.3 L 质心点回正到路径脊柱上，保留头部自然轻微反摆
    const float piv_rx = fish.render_x[2] * 0.3f + fish.render_x[3] * 0.7f;
    const float piv_ry = fish.render_y[2] * 0.3f + fish.render_y[3] * 0.7f;
    const float piv_nx = fish.node_x[2] * 0.3f + fish.node_x[3] * 0.7f;
    const float piv_ny = fish.node_y[2] * 0.3f + fish.node_y[3] * 0.7f;
    const float corr_x = piv_nx - piv_rx;
    const float corr_y = piv_ny - piv_ry;
    for (int i = 0; i < kSpineNodes; ++i) {
        fish.render_x[i] += corr_x;
        fish.render_y[i] += corr_y;
    }

    // 7. 整鱼刚体平移边界保护（保持脊柱形态零变形的同时确保头/躯干/尾梢全部在安全水距内）
    if (store) {
        ApplyRigidPondBoundary(fish, scale_ratio, *store);
    }
}

}  // namespace koi
