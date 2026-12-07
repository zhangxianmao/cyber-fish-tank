#include "koi_spine.h"
#include "gfx/canvas.h"

#include <algorithm>
#include <cmath>

namespace koi {

namespace {

constexpr float kSpriteLengthPx = 108.0f;  // 112px 贴图内鼻尖到尾梢有效长度
constexpr float kTwoPi = 6.2831853f;

inline float WrapAngle(float a) {
    while (a > 3.1415927f) a -= kTwoPi;
    while (a < -3.1415927f) a += kTwoPi;
    return a;
}

}  // namespace

void InitKoiSpine(KoiFish& fish, float x, float y, float heading, float scale, float depth) {
    fish.heading = WrapAngle(heading);
    fish.scale = scale;
    fish.depth = depth;
    fish.target_depth = depth;
    for (int i = 0; i < kSpineNodes; ++i) {
        fish.turn_bend[i] = 0.0f;
    }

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
    // 1. 深度缓慢平顺浮沉
    fish.depth += (fish.target_depth - fish.depth) * std::min(1.0f, dt_sec * 1.0f);
    const float eff_scale = fish.scale * (1.0f - fish.depth * 0.13f);
    const float seg_len = (kSpriteLengthPx * eff_scale) / static_cast<float>(kSpineNodes - 1);

    // 2. 头部匀速悠然前进
    fish.heading = WrapAngle(fish.heading + fish.turn_rate * dt_sec);
    fish.node_x[0] += std::cosf(fish.heading) * fish.speed * dt_sec;
    fish.node_y[0] += std::sinf(fish.heading) * fish.speed * dt_sec;

    // 3. 悠闲舒缓的锦鲤摆尾节拍（0.85 ~ 1.75 Hz，端庄从容、绝不急促扭动）
    const float speed_ratio = std::clamp(fish.speed / 26.0f, 0.40f, 1.65f);
    const float beat_hz = std::min(1.85f, 0.78f + 0.52f * speed_ratio);
    fish.wave_phase += dt_sec * kTwoPi * beat_hz;
    if (fish.wave_phase >= kTwoPi) fish.wave_phase -= kTwoPi;

    const float fin_hz = 0.85f + 0.42f * speed_ratio;
    fish.fin_phase += dt_sec * kTwoPi * fin_hz;
    if (fish.fin_phase >= kTwoPi) fish.fin_phase -= kTwoPi;

    // 4. 仅在转弯瞬间产生的弹性回直弧度（直行时迅速回正为 0，绝不卡死成 C 字！）
    const float neck_target = std::clamp(-fish.turn_rate * 0.115f, -0.12f, 0.12f);
    const float neck_alpha = std::min(1.0f, dt_sec * 5.8f);
    fish.turn_bend[1] += (neck_target - fish.turn_bend[1]) * neck_alpha;

    const float prop_alpha = std::min(1.0f, dt_sec * 7.2f);
    for (int i = kSpineNodes - 1; i >= 2; --i) {
        const float decayed_parent = fish.turn_bend[i - 1] * 0.68f;
        fish.turn_bend[i] += (decayed_parent - fish.turn_bend[i]) * prop_alpha;
    }

    // 5. 先用弹性回直转弯弧度构建端正挺拔的基准脊柱（直行时完全平直，转弯时顺滑微弧、转完立刻回直）
    float seg_ang = fish.heading;
    for (int i = 1; i < kSpineNodes; ++i) {
        seg_ang = WrapAngle(seg_ang + fish.turn_bend[i]);
        fish.node_x[i] = fish.node_x[i - 1] - std::cosf(seg_ang) * seg_len;
        fish.node_y[i] = fish.node_y[i - 1] - std::sinf(seg_ang) * seg_len;
    }

    // 6. 恢复直行最自然的“前半身端正稳重 + 仅尾部轻柔慢摆”效果：
    //    节点 0..3（头至中背）几乎零侧摆，仅节点 4..7（尾柄与尾鳍）做极柔和的三次包络轻曳！
    const float turn_boost = 1.0f + std::min(0.45f, std::fabs(fish.turn_rate) * 0.40f);
    const float tail_amp = (1.15f + 1.05f * std::min(1.3f, speed_ratio)) * eff_scale * turn_boost;
    fish.render_x[0] = fish.node_x[0];
    fish.render_y[0] = fish.node_y[0];

    for (int i = 1; i < kSpineNodes; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSpineNodes - 1);
        // 四次尾部包络：i=1..3 几乎为 0（0.0004..0.03），仅尾柄与分叉尾鳍优雅轻扫！
        const float env = t * t * t * t;
        if (env < 0.01f) {
            fish.render_x[i] = fish.node_x[i];
            fish.render_y[i] = fish.node_y[i];
            continue;
        }
        const float dx = fish.node_x[i - 1] - fish.node_x[i];
        const float dy = fish.node_y[i - 1] - fish.node_y[i];
        const float inv_l = 1.0f / std::max(0.01f, std::sqrtf(dx * dx + dy * dy));
        const float nx = -dy * inv_l;
        const float ny = dx * inv_l;
        const float offset = gfx::FastSin(fish.wave_phase - t * 2.8f) * tail_amp * env;
        fish.render_x[i] = fish.node_x[i] + nx * offset;
        fish.render_y[i] = fish.node_y[i] + ny * offset;
    }
}

}  // namespace koi
