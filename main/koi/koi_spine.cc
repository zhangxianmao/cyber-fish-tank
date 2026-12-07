#include "koi_spine.h"
#include "gfx/canvas.h"

#include <algorithm>
#include <cmath>

namespace koi {

namespace {

constexpr float kSpriteLengthPx = 108.0f;  // 112px 贴图内鼻尖到尾梢有效长度
constexpr float kTwoPi = 6.2831853f;
constexpr float kWaveNumber = 5.85f;       // 约 0.93 个完整身体波长（亚鲹科式）
constexpr float kBaseAngAmp = 0.52f;       // 标定后在 L≈57px、beat_amp=1.0 时尾梢单侧摆幅 ~5.3 px
constexpr float kMaxJointRad = 0.38f;      // 单节最大关节夹角（约 21.8°，全身累计弯曲充分自然）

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

}  // namespace

void InitKoiSpine(KoiFish& fish, float x, float y, float heading, float scale, float depth) {
    fish.heading = WrapAngle(heading);
    fish.scale = scale;
    fish.depth = depth;
    fish.target_depth = depth;
    fish.pitch_scale = 1.0f;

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

void StepKoiSpine(KoiFish& fish, float dt_sec) {
    // 1. 深度平顺浮沉 + 上浮/下潜透视微缩
    const float depth_err = fish.target_depth - fish.depth;
    fish.depth += depth_err * std::min(1.0f, dt_sec * 1.15f);
    const float target_pitch = (std::fabs(depth_err) > 0.08f) ? 0.94f : 1.0f;
    fish.pitch_scale += (target_pitch - fish.pitch_scale) * std::min(1.0f, dt_sec * 3.5f);

    const float eff_scale = fish.scale * (1.0f - fish.depth * 0.13f);
    const float seg_len = (kSpriteLengthPx * eff_scale * fish.pitch_scale) / static_cast<float>(kSpineNodes - 1);

    // 2. 头部按 heading / speed 推进
    fish.heading = WrapAngle(fish.heading + fish.turn_rate * dt_sec);
    fish.node_x[0] += std::cosf(fish.heading) * fish.speed * dt_sec;
    fish.node_y[0] += std::sinf(fish.heading) * fish.speed * dt_sec;

    // 3. 跟随路径（follow-the-leader）+ 关节角度钳制 + 温和回直弹性
    //    转弯时身体沿实际走过的弧线弯成饱满 C 形，转弯结束后约 1~1.5 s 内顺滑拉直
    const float straighten = std::max(0.0f, 1.0f - dt_sec * (4.5f + 0.08f * fish.speed));
    float prev_ang = fish.heading;
    float base_ang[kSpineNodes];
    base_ang[0] = fish.heading;

    for (int i = 1; i < kSpineNodes; ++i) {
        const float dx = fish.node_x[i - 1] - fish.node_x[i];
        const float dy = fish.node_y[i - 1] - fish.node_y[i];
        float seg_ang = (dx * dx + dy * dy > 1e-5f) ? std::atan2f(dy, dx) : prev_ang;
        float diff = WrapAngle(seg_ang - prev_ang);
        diff = std::clamp(diff, -kMaxJointRad, kMaxJointRad);
        diff *= straighten;
        seg_ang = WrapAngle(prev_ang + diff);
        base_ang[i] = seg_ang;
        fish.node_x[i] = fish.node_x[i - 1] - std::cosf(seg_ang) * seg_len;
        fish.node_y[i] = fish.node_y[i - 1] - std::sinf(seg_ang) * seg_len;
        prev_ang = seg_ang;
    }

    // 4. 摆尾幅度与频率低通平滑（保证状态切换时相位连续、不抽搐）
    if (!fish.custom_wave_drive) {
        const float spd_ratio = std::clamp(fish.speed / 20.0f, 0.25f, 1.75f);
        const float turn_boost = 1.0f + std::min(0.35f, std::fabs(fish.turn_rate) * 0.28f);
        fish.target_beat_amp = (0.72f + 0.34f * spd_ratio) * turn_boost;
        fish.target_beat_hz = std::clamp(0.65f + 0.52f * spd_ratio, 0.55f, 2.20f);
    }
    const float wave_alpha = std::min(1.0f, dt_sec * 2.8f);  // τ ≈ 0.36 s
    fish.beat_amp += (fish.target_beat_amp - fish.beat_amp) * wave_alpha;
    fish.beat_hz += (fish.target_beat_hz - fish.beat_hz) * wave_alpha;

    fish.wave_phase += dt_sec * kTwoPi * fish.beat_hz;
    if (fish.wave_phase >= kTwoPi) fish.wave_phase -= kTwoPi;

    const float fin_hz = (fish.state == KoiState::kHover) ? 1.45f : (0.85f + 0.35f * fish.beat_hz);
    fish.fin_phase += dt_sec * kTwoPi * fin_hz;
    if (fish.fin_phase >= kTwoPi) fish.fin_phase -= kTwoPi;

    // 5. 关节角度行波重建 render 脊柱（节间距严格恒定为 seg_len，零拉伸）
    //    尾柄/尾鳍末端 (s > 0.80) 带 0.48 rad 相位滞后与 1.22x 柔顺放大
    const float amp_rad = kBaseAngAmp * fish.beat_amp;
    fish.render_x[0] = fish.node_x[0];
    fish.render_y[0] = fish.node_y[0];

    for (int i = 1; i < kSpineNodes; ++i) {
        const float s = (static_cast<float>(i) - 0.5f) / static_cast<float>(kSpineNodes - 1);
        const float env = WaveEnvelope(s);
        const float extra_lag = (s > 0.80f) ? 0.48f : 0.0f;
        const float tail_gain = (s > 0.80f) ? 1.22f : 1.0f;
        const float phi = amp_rad * env * tail_gain * gfx::FastSin(fish.wave_phase - kWaveNumber * s - extra_lag);
        const float seg_ang = base_ang[i] + phi;
        fish.render_x[i] = fish.render_x[i - 1] - std::cosf(seg_ang) * seg_len;
        fish.render_y[i] = fish.render_y[i - 1] - std::sinf(seg_ang) * seg_len;
    }

    // 6. 将约 0.3 L 质心点（node[2] 与 node[3] 之间）回正到路径脊柱上，
    //    使鼻尖呈现约 1%~2% L 的自然反向微摆，而鱼身中心稳稳沿轨迹前进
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
}

}  // namespace koi
