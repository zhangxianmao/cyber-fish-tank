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

inline constexpr float kSharkCruiseMin = 60.0f;
inline constexpr float kSharkCruiseMax = 80.0f;
inline constexpr float kSharkLungeSpeed = 190.0f;
inline constexpr float kSharkBaseSuccess = 0.45f;

}  // namespace sim::tuning

#endif
