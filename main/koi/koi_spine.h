#pragma once

#include <cstdint>

namespace koi {

class KoiAssetStore;

constexpr int kSpineNodes = 10;

enum class KoiState : uint8_t {
    kCruise = 0,
    kGlide,
    kBurst,
    kHover,
    kTurn,
    kFeed,
};

struct KoiFish {
    bool active = false;
    uint8_t species = 0;  // 0..7 对应 8 个经典中式品种
    bool mirror_v = false;
    KoiState state = KoiState::kCruise;

    // 尺寸与水深（depth: 0.0 = 贴近水面明亮清晰，1.0 = 深水幽暗略小）
    float scale = 0.56f;
    float target_scale = 0.56f;
    float hunger_timer = 0.0f;  // 距上次吃到食物的累计时长（秒）
    float depth = 0.25f;
    float target_depth = 0.25f;
    float depth_timer = 5.0f;
    float pitch_scale = 1.0f;  // 上浮/下潜时的透视微缩系数

    // 运动状态
    float heading = 0.0f;       // 头部朝向弧度（0 = 向右）
    float turn_rate = 0.0f;     // 当前角速度（rad/s）
    float speed = 20.0f;        // 当前游速（px/s）
    float target_speed = 20.0f;
    float base_speed = 20.0f;
    float mood_timer = 3.0f;
    float state_timer = 4.0f;

    // 远距离巡航 / 游荡与跟随目标
    float target_x = 160.0f;
    float target_y = 120.0f;
    float target_timer = 6.0f;
    float wander_angle = 0.0f;
    int8_t leader_idx = -1;
    float leader_timer = 0.0f;

    // 摆尾与胸鳍驱动（支持低通平滑过渡）
    bool custom_wave_drive = false;  // true 时由行为状态机直接驱动 target_beat_amp / target_beat_hz
    float wave_phase = 0.0f;
    float fin_phase = 0.0f;
    float beat_amp = 1.0f;
    float target_beat_amp = 1.0f;
    float beat_hz = 1.15f;
    float target_beat_hz = 1.15f;
    float fin_left_ang = 0.52f;   // 左胸鳍相对鱼体张开角（rad）
    float fin_right_ang = 0.52f;  // 右胸鳍相对鱼体张开角（rad）
    float wake_timer = 0.0f;
    float spook_timer = 0.0f;
    float turn_bias_dir = 1.0f;   // 原地掉头方向（+1 / -1）
    int8_t avoid_dir = 0;         // 避岸施密特方向锁（+1 顺时针 / -1 逆时针 / 0 未锁定）

    // 10 节点脊柱坐标（node[0] = 鼻尖，node[9] = 尾梢）
    float node_x[kSpineNodes] = {};
    float node_y[kSpineNodes] = {};
    float render_x[kSpineNodes] = {};
    float render_y[kSpineNodes] = {};
};

// 初始化一条位于 (x, y) 朝向 heading 的直线舒展脊柱锦鲤
void InitKoiSpine(KoiFish& fish, float x, float y, float heading, float scale, float depth);

// 推进跟随路径（follow-the-leader）约束脊柱 + 亚鲹科关节角度行波 + 全身 SDF 防穿模约束
void StepKoiSpine(KoiFish& fish, float dt_sec, const KoiAssetStore* store = nullptr);

}  // namespace koi
