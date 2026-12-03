#pragma once

#include <cstdint>

namespace sim {

enum class SpeciesId : uint8_t {
    kNeonTetra = 0,    // 霓虹灯鱼 (常见, 集群)
    kCyberKoi,         // 赛博锦鲤 (常见)
    kHoloAngel,        // 全息神仙鱼 (常见)
    kPulsePuffer,      // 脉冲河豚 (少见, 受惊膨胀)
    kCyberJelly,       // 赛博水母 (少见, 脉冲上浮)
    kNeonManta,        // 电光蝠鲼 (稀有, 翼展滑翔)
    kAbyssAngler,      // 深海灯笼鱼 (稀有, 探照诱饵光晕)
    kHoloArowana,      // 全息量子龙鱼 (传说, 流光变色 + 星尘尾迹)
    kCount
};

enum class Rarity : uint8_t {
    kCommon = 0,
    kUncommon,
    kRare,
    kLegendary
};

// 调色板索引约定：
// 0 = 透明
// 1 = 轮廓/深金属暗部
// 2 = 机身主色
// 3 = 机身金属高光
// 4 = 主霓虹荧光
// 5 = 副霓虹光效/尾鳍发光
// 6 = 发光眼/核心高亮
struct FishPalette {
    uint16_t colors[7];
    uint16_t trail_color;  // 尾迹粒子颜色
    uint16_t glow_color;   // 光晕颜色（水母伞盖 / 灯笼鱼诱饵 / 传说光效）
};

struct SpeciesSpec {
    SpeciesId id;
    const char* name;
    Rarity rarity;
    uint8_t spawn_weight;       // 随机抽取权重
    uint8_t sprite_w;
    uint8_t sprite_h;
    uint8_t render_scale;       // 像素缩放倍数（1 或 2）
    const uint8_t* frame0;
    const uint8_t* frame1;
    float min_speed;            // px/s
    float max_speed;            // px/s
    float min_y_ratio;          // 偏好游层上界 (0.0~1.0)
    float max_y_ratio;          // 偏好游层下界 (0.0~1.0)
    float anim_hz;              // 摆尾/动画频率
    bool emits_trail;           // 是否释放霓虹粒子尾迹
    bool rainbow_shift;         // 传说鱼流光变色
    bool has_lure_glow;         // 灯笼鱼前端光晕
    bool is_jellyfish;          // 水母脉冲浮沉运动模式
    bool can_puff;              // 河豚受惊膨胀
    uint8_t palette_count;
    const FishPalette* palettes;
};

const SpeciesSpec& GetSpeciesSpec(SpeciesId id);
SpeciesId PickRandomSpecies(uint32_t rng_val);
const FishPalette& PickRandomPalette(SpeciesId id, uint32_t rng_val);

}  // namespace sim
