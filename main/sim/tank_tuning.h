#ifndef TANK_TUNING_H
#define TANK_TUNING_H

namespace sim::tuning {

inline constexpr int kTargetFps = 30;
inline constexpr float kRayUpdateHz = 6.0f;
inline constexpr float kGlintUpdateHz = 10.0f;
inline constexpr float kCausticUpdateHz = 8.0f;

inline constexpr float kWakeCooldownSec = 0.82f;
inline constexpr float kWakeSurfaceMinY = 60.0f;
inline constexpr int kWakeMaxBurstsPerStep = 2;

inline constexpr float kTurnMinSec = 0.4f;
inline constexpr float kTurnMaxSec = 0.7f;
inline constexpr float kTurnBackHalfMinZ = 327.5f;    // 仅允许鱼缸后半纵深 [327.5..480] 内屏内转身（抢食除外）
inline constexpr float kTurnMaxVisibleWidth = 29.0f;  // 屏幕投影宽度超过此值禁止转身，鱼越大需越靠后（抢食除外）
inline constexpr float kTurnMaxVisibleHeight = 25.0f; // 屏幕投影高度超过此值禁止转身，限制高身大鱼靠前转身（抢食除外）
inline constexpr float kFreeSwimDirHoldSec = 1.05f;   // 自由游动改变上下/纵深方向后至少保持 1 秒不反向，抑制来回点头

inline constexpr float kSharkCruiseMin = 60.0f;
inline constexpr float kSharkCruiseMax = 80.0f;
inline constexpr float kSharkLungeSpeed = 190.0f;
inline constexpr float kSharkBaseSuccess = 0.45f;

}  // namespace sim::tuning

#endif
