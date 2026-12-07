#pragma once

#include <cstdint>

namespace koi {

constexpr int kSpineNodes = 8;

struct KoiFish {
    bool active = false;
    uint8_t species = 0;  // 0..7 对应 8 个经典中式品种

    // 尺寸与水深（depth: 0.0 = 贴近水面明亮清晰，1.0 = 深水幽暗略小）
    float scale = 0.56f;
    float depth = 0.25f;
    float target_depth = 0.25f;
    float depth_timer = 5.0f;

    // 运动状态
    float heading = 0.0f;       // 头部朝向弧度（0 = 向右）
    float turn_rate = 0.0f;     // 当前角速度（rad/s）
    float speed = 24.0f;        // 当前游速（px/s）
    float target_speed = 24.0f;
    float base_speed = 24.0f;
    float mood_timer = 3.0f;

    // 远距离巡航目标点
    float target_x = 160.0f;
    float target_y = 120.0f;
    float target_timer = 6.0f;

    // 摆尾与胸鳍相位
    float wave_phase = 0.0f;
    float fin_phase = 0.0f;
    float wake_timer = 0.0f;
    float spook_timer = 0.0f;

    // 弹性衰减转向曲率（随角速度平滑生灭并向尾部指数衰减，杜绝僵硬 C 字定型）
    float turn_bend[kSpineNodes] = {};

    // 8 节点脊柱坐标（node[0] = 鼻尖，node[7] = 尾梢）
    float node_x[kSpineNodes] = {};
    float node_y[kSpineNodes] = {};
    float render_x[kSpineNodes] = {};
    float render_y[kSpineNodes] = {};
};

// 初始化一条位于 (x, y) 朝向 heading 的直线舒展脊柱锦鲤
void InitKoiSpine(KoiFish& fish, float x, float y, float heading, float scale, float depth);

// 推进弹性回直转向曲率 + 全波长 S 形游动行波脊柱（数学上杜绝 C 字僵直滑行）
void StepKoiSpine(KoiFish& fish, float dt_sec);

}  // namespace koi
